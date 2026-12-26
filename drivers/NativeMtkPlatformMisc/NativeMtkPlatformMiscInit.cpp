// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred post-prelink startup entry point for Coolpad CPDAY11
// NativeMtkPlatformMisc (zero __DATA,__mod_init_func static constructors).

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "MtkMiscHw.h"

extern "C" {
extern void _GLOBAL__sub_I_NativeMtkPlatformMisc_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkPlatformMisc.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern bool native_mtk_misc_start(IOService *provider);
extern volatile int32_t native_mtk_misc_stage;

volatile int native_mtk_misc_meta_status = -1;
void native_mtk_misc_late_probe(void);
}

namespace {
volatile uint32_t gMiscLateProbeOnce = 0u;

bool probeSpmSiliconAlive(void) {
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_SPM_PHYS),
        MTK_MISC_MMIO_SIZE,
        kIODirectionIn);
    if (!desc) {
        return false;
    }
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    if (!map) {
        desc->release();
        return false;
    }
    const volatile uint32_t *base =
        reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress());
    uint32_t p1 = 0u;
    uint32_t p2 = 0u;
    if (base) {
        p1 = base[MTK_SPM_PWR_STATUS >> 2];
        p2 = base[MTK_SPM_PWR_STATUS_2ND >> 2];
        __asm__ volatile("dsb ld" ::: "memory");
    }
    map->release();
    desc->release();
    return mtk_misc_spm_alive(p1, p2);
}
}  // namespace

extern "C" void native_mtk_misc_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-misc", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        return;
    }
    if (__atomic_exchange_n(&gMiscLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }
    /* Pre-registration read-only QEMU dead-bus guard (rejects 0x00000000 & 0xFFFFFFFF). */
    if (!probeSpmSiliconAlive()) {
        native_mtk_misc_stage = -2;
        return;
    }

    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkPlatformMisc_cpp);
    native_mtk_misc_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkPlatformMisc: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkPlatformMisc: platform and IOResources unavailable\n");
        return;
    }

    if (!native_mtk_misc_start(provider)) {
        IOLog("NativeMtkPlatformMisc: start skipped/failed (stage=%d)\n",
              static_cast<int>(native_mtk_misc_stage));
    }
}
