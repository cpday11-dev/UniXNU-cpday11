// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred startup entry point for Coolpad CPDAY11 NativeMtkSystem.
// Kept in a separate translation unit (zero static constructors / zero
// __DATA,__mod_init_func) so the stripped/globalized
// __GLOBAL__sub_I_NativeMtkSystem.cpp constructor registers cleanly under
// OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...).

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/nvram/IONVRAMController.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_mtk_system_stage;
extern volatile int32_t  native_mtk_system_stats[8];
extern IONVRAMController *native_mtk_nvram_allocate(void);
extern IOService *native_mtk_system_allocate(void);
extern void _GLOBAL__sub_I_NativeMtkSystem_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkSystem.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_mtk_system_meta_status = -1;
}

namespace {
volatile uint32_t gSystemLateProbeOnce = 0u;
}

extern "C" void native_mtk_system_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-system", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_system_stage = 1u;
        native_mtk_system_stats[0] = 1;
        return;
    }
    if (__atomic_exchange_n(&gSystemLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkSystem_cpp);
    native_mtk_system_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkSystem: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkSystem: IOPlatformExpert and IOResources unavailable\n");
        return;
    }

    // 1. Register NativeMtkNvramController first so IODTNVRAM/IONVRAMCHRPHandler gets a
    //    real backing controller (fixes "No _nvramController" / 0xe00002d8 on both QEMU & MT6789).
    uint32_t nvramEn = 1u;
    PE_parse_boot_argn("mtk-nvram", &nvramEn, sizeof(nvramEn));
    if (nvramEn != 0u) {
        IONVRAMController *nvram = native_mtk_nvram_allocate();
        if (nvram) {
            if (nvram->init(nullptr) && nvram->attach(provider)) {
                nvram->registerService();
                native_mtk_system_stats[6] = 1;
            } else {
                IOLog("NativeMtkSystem: NativeMtkNvram init/attach failed\n");
            }
            nvram->release();
        }
    }

    // 2. Start NativeMtkSystem (PE_halt_restart PSCI+TOPRGU, LVTS thermal, cpufreq-hw, VIBR).
    IOService *sys = native_mtk_system_allocate();
    if (!sys) {
        IOLog("NativeMtkSystem: allocation failed\n");
        return;
    }
    if (!sys->init(nullptr)) {
        IOLog("NativeMtkSystem: init failed\n");
        sys->release();
        return;
    }
    if (!sys->attach(provider)) {
        IOLog("NativeMtkSystem: attach failed\n");
        sys->release();
        return;
    }
    if (!sys->start(provider)) {
        sys->detach(provider);
    }
    sys->release();
}
