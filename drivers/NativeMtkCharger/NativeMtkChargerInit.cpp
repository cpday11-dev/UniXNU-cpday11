// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred startup entry point for Coolpad CPDAY11 NativeMtkCharger.
// Kept in a separate translation unit with zero static constructors
// (0 __DATA,__mod_init_func) so the stripped/globalized
// __GLOBAL__sub_I_NativeMtkCharger.cpp constructor registers cleanly via
// OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...).

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_mtk_charger_stage;
extern volatile int32_t  native_mtk_charger_stats[8];
extern IOService *native_mtk_charger_allocate(void);
extern void _GLOBAL__sub_I_NativeMtkCharger_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkCharger.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_mtk_charger_meta_status = -1;
}

namespace {
volatile uint32_t gChargerLateProbeOnce = 0u;
}

extern "C" void native_mtk_charger_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-charger", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_charger_stage = 1u;
        native_mtk_charger_stats[0] = 1;
        return;
    }
    if (__atomic_exchange_n(&gChargerLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkCharger_cpp);
    native_mtk_charger_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkCharger: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkCharger: IOPlatformExpert and IOResources unavailable\n");
        return;
    }

    IOService *chg = native_mtk_charger_allocate();
    if (!chg) {
        IOLog("NativeMtkCharger: allocation failed\n");
        return;
    }
    // Calls IOService::init(OSDictionary * = nullptr) at vtable slot 21 (+0xA8).
    if (!chg->init(nullptr)) {
        IOLog("NativeMtkCharger: init failed\n");
        chg->release();
        return;
    }
    if (!chg->attach(provider)) {
        IOLog("NativeMtkCharger: attach failed\n");
        chg->release();
        return;
    }
    if (!chg->start(provider)) {
        chg->detach(provider);
    }
    chg->release();
}
