// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred startup entry point for Coolpad CPDAY11 NativeMtkMali.
// Kept in a separate translation unit (zero static constructors / zero
// __DATA,__mod_init_func) from NativeMtkMali.cpp and NativeMtkMaliAccel.cpp so:
//   1. QEMU / non-MT6789 platforms cleanly skip GPU bring-up BEFORE loading
//      com.apple.iokit.IOGPUFamily, registering metaclasses, or touching
//      MFG0..3 / MFGPLL / GPU registers.
//   2. By default (mtk-mali=1, mtk-mali-accel=0), ONLY Phase-1 NativeMtkMaliService
//      registers and runs (zero dependency on com.apple.iokit.IOGPUFamily).
//   3. When opt-in mtk-mali-accel=1 is passed, com.apple.iokit.IOGPUFamily is
//      loaded, IOAcceleratorES's runtime metaclass size (136 B) is verified,
//      and deferred NativeMtkMaliAccelerator + NativeMtkMaliUserClient register
//      under OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...).

#include "MtkMaliHw.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_mtk_mali_stage;
extern volatile uint32_t native_mtk_mali_stats[16];
extern IOService *native_mtk_mali_allocate(void);
extern void _GLOBAL__sub_I_NativeMtkMali_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkMali.cpp");

extern void native_mtk_mali_accel_set_super_metaclass(const OSMetaClass *mc);
extern IOService *native_mtk_mali_accel_allocate(void);
extern void _GLOBAL__sub_I_NativeMtkMaliAccel_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkMaliAccel.cpp");

extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_mtk_mali_meta_status = -1;
volatile int native_mtk_mali_accel_meta_status = -1;
}

namespace {

volatile uint32_t gMaliLateProbeOnce = 0u;
constexpr uint32_t kExpectedIOAcceleratorESSize = 0x88u;  // 136 bytes

bool readSingleMmio32(uint64_t physBase, uint64_t size, uint32_t offset, uint32_t *outVal) {
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(physBase),
        static_cast<IOByteCount>(size),
        kIODirectionInOut);
    if (!desc) {
        return false;
    }
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    if (!map) {
        desc->release();
        return false;
    }
    volatile uint8_t *base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    bool ok = false;
    if (base && (offset & 3u) == 0u && static_cast<uint64_t>(offset) + 4u <= size) {
        *outVal = *reinterpret_cast<volatile uint32_t *>(base + offset);
        __asm__ volatile("dsb ld" ::: "memory");
        ok = true;
    }
    map->release();
    desc->release();
    return ok;
}

// Clean QEMU / non-MT6789 guard: verify SPM PWR_STATUS and APMIXEDSYS MAINPLL
// are live (never 0xFFFFFFFF and never all-zero) before touching GPU hardware.
bool probeMtkMaliSocPresent() {
    uint32_t spmSta = UINT32_C(0xFFFFFFFF);
    uint32_t spmSta2 = UINT32_C(0xFFFFFFFF);
    uint32_t mainPll = UINT32_C(0xFFFFFFFF);
    if (!readSingleMmio32(MTK_MALI_SPM_PHYS, MTK_MALI_SPM_SIZE, MTK_SPM_PWR_STATUS, &spmSta) ||
        !readSingleMmio32(MTK_MALI_SPM_PHYS, MTK_MALI_SPM_SIZE, MTK_SPM_PWR_STATUS_2ND, &spmSta2)) {
        return false;
    }
    if (spmSta == UINT32_C(0xFFFFFFFF) || spmSta2 == UINT32_C(0xFFFFFFFF) ||
        (spmSta == 0u && spmSta2 == 0u)) {
        return false;
    }
    if (!readSingleMmio32(MTK_MALI_APMIXEDSYS_PHYS, MTK_MALI_APMIXEDSYS_SIZE,
                          MTK_APMIXED_MAINPLL_CON0, &mainPll)) {
        return false;
    }
    if (mainPll == UINT32_C(0xFFFFFFFF) || (mainPll & MTK_PLL_CON0_EN) == 0u) {
        return false;
    }
    return true;
}

bool startPhase2Accelerator(IOService *provider) {
    const OSReturn loadRc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
    if (loadRc != kOSReturnSuccess) {
        native_mtk_mali_accel_meta_status = static_cast<int>(loadRc);
        IOLog("NativeMtkMali: failed loading com.apple.iokit.IOGPUFamily (0x%x)\n",
              static_cast<unsigned>(loadRc));
        return false;
    }

    const OSSymbol *baseSym = OSSymbol::withCString("IOAcceleratorES");
    const OSMetaClass *baseMeta = baseSym ? OSMetaClass::getMetaClassWithName(baseSym) : nullptr;
    OSSafeReleaseNULL(baseSym);
    if (!baseMeta || baseMeta->getClassSize() != kExpectedIOAcceleratorESSize) {
        native_mtk_mali_accel_meta_status = -2;
        IOLog("NativeMtkMali: IOAcceleratorES metaclass mismatch ptr=%p size=%u expected=%u\n",
              baseMeta, baseMeta ? baseMeta->getClassSize() : 0u,
              static_cast<unsigned>(kExpectedIOAcceleratorESSize));
        return false;
    }

    native_mtk_mali_accel_set_super_metaclass(baseMeta);
    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkMaliAccel_cpp);
    native_mtk_mali_accel_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkMali: deferred accelerator metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return false;
    }

    IOService *accel = native_mtk_mali_accel_allocate();
    if (!accel) {
        IOLog("NativeMtkMali: NativeMtkMaliAccelerator allocation failed\n");
        return false;
    }
    if (!accel->init(static_cast<OSDictionary *>(nullptr))) {
        IOLog("NativeMtkMali: NativeMtkMaliAccelerator init failed\n");
        accel->release();
        return false;
    }
    if (!accel->attach(provider)) {
        IOLog("NativeMtkMali: NativeMtkMaliAccelerator attach failed\n");
        accel->release();
        return false;
    }
    native_mtk_mali_stage = 3u;
    native_mtk_mali_stats[0] = 3u;
    const bool started = accel->start(provider);
    if (!started) {
        accel->detach(provider);
    }
    accel->release();
    return started;
}

}  // namespace

extern "C" void native_mtk_mali_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-mali", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_mali_stage = 1u;
        native_mtk_mali_stats[0] = 1u;
        return;
    }
    if (__atomic_exchange_n(&gMaliLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    if (!probeMtkMaliSocPresent()) {
        native_mtk_mali_stage = 2u;
        native_mtk_mali_stats[0] = 2u;
        IOLog("NativeMtkMali: MT6789 SPM/APMIXEDSYS absent (QEMU), skipping GPU probe\n");
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkMali: IOPlatformExpert and IOResources unavailable\n");
        return;
    }

    // Opt-in Phase-2 IOAcceleratorES + NativeMtkMaliUserClient (default off).
    uint32_t accelEnabled = 0u;
    PE_parse_boot_argn("mtk-mali-accel", &accelEnabled, sizeof(accelEnabled));
    if (accelEnabled != 0u) {
        if (startPhase2Accelerator(provider)) {
            return;
        }
        IOLog("NativeMtkMali: falling back to Phase-1 NativeMtkMaliService\n");
    }

    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkMali_cpp);
    native_mtk_mali_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkMali: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *device = native_mtk_mali_allocate();
    if (!device) {
        IOLog("NativeMtkMali: allocation failed\n");
        return;
    }
    if (!device->init(static_cast<OSDictionary *>(nullptr))) {
        IOLog("NativeMtkMali: init failed\n");
        device->release();
        return;
    }
    if (!device->attach(provider)) {
        IOLog("NativeMtkMali: attach failed\n");
        device->release();
        return;
    }
    native_mtk_mali_stage = 3u;
    native_mtk_mali_stats[0] = 3u;
    if (!device->start(provider)) {
        device->detach(provider);
    }
    device->release();
}
