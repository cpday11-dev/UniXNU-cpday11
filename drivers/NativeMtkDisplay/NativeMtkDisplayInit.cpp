// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred post-prelink startup entry point for Coolpad CPDAY11
// NativeMtkDisplay. Kept in a separate translation unit (zero
// __DATA,__mod_init_func static constructors). Runs a read-only MMSYS@14000000
// dead-bus guard BEFORE calling OSKextRegisterBoardClasses so QEMU never
// registers or starts a display hardware driver on absent MT6789 silicon.

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern void _GLOBAL__sub_I_NativeMtkDisplay_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkDisplay.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern bool native_mtk_display_probe_hw_alive(void);
extern bool native_mtk_display_start(IOService *provider);
extern volatile int32_t native_mtk_display_stage;

volatile int native_mtk_display_meta_status = -1;
void native_mtk_display_late_probe(void);
}

namespace {
volatile uint32_t gDisplayLateProbeOnce = 0u;
}

extern "C" void native_mtk_display_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-disp", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        return;
    }
    if (__atomic_exchange_n(&gDisplayLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    // Safe QEMU dead-bus guard before touching OSMetaClass or any OVL/DSI MMIO.
    if (!native_mtk_display_probe_hw_alive()) {
        native_mtk_display_meta_status = -2;
        return;
    }

    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkDisplay_cpp);
    native_mtk_display_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkDisplay: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkDisplay: platform and IOResources unavailable\n");
        return;
    }

    if (!native_mtk_display_start(provider)) {
        IOLog("NativeMtkDisplay: start failed (stage=%d)\n",
              static_cast<int>(native_mtk_display_stage));
    }
}
