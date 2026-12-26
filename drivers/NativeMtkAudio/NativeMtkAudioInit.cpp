// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred startup entry point for Coolpad CPDAY11 NativeMtkAudio.
// Kept in a separate translation unit (zero static constructors / zero
// __DATA,__mod_init_func) from NativeMtkAudio.cpp so:
//   1. QEMU / non-MT6789 platforms cleanly skip audio bringup BEFORE loading
//      com.apple.iokit.IOAudio2Family or touching AFE/I2C3/AW88394.
//   2. On real MT6789 hardware, IOAudio2Family is loaded, IOAudio2Device's
//      runtime metaclass size (0xe8) is verified, and the stripped/globalized
//      __GLOBAL__sub_I_NativeMtkAudio.cpp registers under
//      OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...).

#include "MtkAfeAudio.h"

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
extern volatile uint32_t native_mtk_audio_stage;
extern volatile int32_t native_mtk_audio_stats[16];
extern void native_mtk_audio_set_super_metaclass(const OSMetaClass *mc);
extern IOService *native_mtk_audio_allocate(void);
extern void _GLOBAL__sub_I_NativeMtkAudio_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkAudio.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_mtk_audio_meta_status = -1;
}

namespace {

volatile uint32_t gAudioLateProbeOnce = 0u;
constexpr uint32_t kExpectedIOAudio2DeviceSize = 0xe8u;

bool probeMtkAudioHardwarePresent() {
    IOMemoryDescriptor *spmDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_AUDIO_SPM_PHYS),
        static_cast<IOByteCount>(MTK_AUDIO_SPM_SIZE),
        kIODirectionInOut);
    if (!spmDesc) {
        return false;
    }
    IOMemoryMap *spmMap = spmDesc->map(kIOMapInhibitCache);
    if (!spmMap) {
        spmDesc->release();
        return false;
    }
    volatile uint8_t *base = reinterpret_cast<volatile uint8_t *>(spmMap->getVirtualAddress());
    uint32_t spmSta = UINT32_C(0xFFFFFFFF);
    if (base) {
        spmSta = *reinterpret_cast<volatile uint32_t *>(base + MTK_SPM_PWR_STATUS);
        __asm__ volatile("dsb ld" ::: "memory");
    }
    spmMap->release();
    spmDesc->release();
    if (spmSta == UINT32_C(0xFFFFFFFF)) {
        return false;
    }

    IOMemoryDescriptor *pioDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_AUDIO_PIO_PHYS),
        static_cast<IOByteCount>(MTK_AUDIO_PIO_SIZE),
        kIODirectionInOut);
    if (!pioDesc) {
        return false;
    }
    IOMemoryMap *pioMap = pioDesc->map(kIOMapInhibitCache);
    if (!pioMap) {
        pioDesc->release();
        return false;
    }
    volatile uint8_t *pioBase = reinterpret_cast<volatile uint8_t *>(pioMap->getVirtualAddress());
    uint32_t pioDin = UINT32_C(0xFFFFFFFF);
    if (pioBase) {
        pioDin = *reinterpret_cast<volatile uint32_t *>(pioBase + MTK_PIO_DIN0);
        __asm__ volatile("dsb ld" ::: "memory");
    }
    pioMap->release();
    pioDesc->release();
    return pioDin != UINT32_C(0xFFFFFFFF);
}

}  // namespace

extern "C" void native_mtk_audio_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-audio", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_audio_stage = 1u;
        native_mtk_audio_stats[0] = 1;
        return;
    }
    if (__atomic_exchange_n(&gAudioLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    // Clean no-op on QEMU / platforms where MT6789 SPM/PIO MMIO is absent.
    if (!probeMtkAudioHardwarePresent()) {
        native_mtk_audio_stage = 2u;
        native_mtk_audio_stats[0] = 2;
        IOLog("NativeMtkAudio: MT6789 SPM/PIO unavailable, skipping audio probe\n");
        return;
    }

    const OSReturn loadRc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOAudio2Family");
    if (loadRc != kOSReturnSuccess) {
        native_mtk_audio_meta_status = static_cast<int>(loadRc);
        IOLog("NativeMtkAudio: failed loading com.apple.iokit.IOAudio2Family (0x%x)\n",
              static_cast<unsigned>(loadRc));
        return;
    }

    const OSSymbol *baseSym = OSSymbol::withCString("IOAudio2Device");
    const OSMetaClass *baseMeta = baseSym ? OSMetaClass::getMetaClassWithName(baseSym) : nullptr;
    OSSafeReleaseNULL(baseSym);
    if (!baseMeta || baseMeta->getClassSize() != kExpectedIOAudio2DeviceSize) {
        native_mtk_audio_meta_status = -2;
        IOLog("NativeMtkAudio: IOAudio2Device metaclass mismatch ptr=%p size=%u expected=%u\n",
              baseMeta, baseMeta ? baseMeta->getClassSize() : 0u,
              static_cast<unsigned>(kExpectedIOAudio2DeviceSize));
        return;
    }

    native_mtk_audio_set_super_metaclass(baseMeta);
    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkAudio_cpp);
    native_mtk_audio_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkAudio: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkAudio: IOPlatformExpert and IOResources unavailable\n");
        return;
    }

    IOService *device = native_mtk_audio_allocate();
    if (!device) {
        IOLog("NativeMtkAudio: allocation failed\n");
        return;
    }
    if (!device->init()) {
        IOLog("NativeMtkAudio: init failed\n");
        device->release();
        return;
    }
    if (!device->attach(provider)) {
        IOLog("NativeMtkAudio: attach failed\n");
        device->release();
        return;
    }
    native_mtk_audio_stage = 3u;
    native_mtk_audio_stats[0] = 3;
    if (!device->start(provider)) {
        device->detach(provider);
    }
    device->release();
}
