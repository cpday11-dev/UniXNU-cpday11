// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred startup entry point for Coolpad CPDAY11 NativeMtkBattery.
// Kept in a separate translation unit (zero static constructors / zero
// __DATA,__mod_init_func) from NativeMtkBattery.cpp so the stripped/globalized
// __GLOBAL__sub_I_NativeMtkBattery.cpp constructor registers cleanly under
// OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...) preserving XNU's
// sKextLock -> OSMetaClass lock order, and stays a clean no-op on QEMU when
// MT6358 PMIC wrapper hardware is absent.

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_mtk_battery_stage;
extern volatile int32_t native_mtk_battery_stats[16];
extern bool mtk_pwrap_available(void);
extern IOPMPowerSource *native_mtk_battery_allocate(void);
extern void _GLOBAL__sub_I_NativeMtkBattery_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkBattery.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_mtk_battery_meta_status = -1;
}

namespace {
volatile uint32_t gBatteryLateProbeOnce = 0u;
}

extern "C" void native_mtk_battery_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-battery", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_battery_stage = 1u;
        native_mtk_battery_stats[0] = 1;
        return;
    }
    if (__atomic_exchange_n(&gBatteryLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    // Clean no-op on QEMU / platforms where MT6358 PMIC wrapper is absent.
    if (!mtk_pwrap_available()) {
        native_mtk_battery_stage = 2u;
        native_mtk_battery_stats[0] = 2;
        IOLog("NativeMtkBattery: pwrap unavailable, skipping battery probe\n");
        return;
    }

    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkBattery_cpp);
    native_mtk_battery_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkBattery: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkBattery: IOPlatformExpert and IOResources unavailable\n");
        return;
    }

    // IMPORTANT: Keep static type IOPMPowerSource* so device->init() dispatches
    // IOPMPowerSource::init(void) (vtable slot 13, +0x68) rather than
    // IOService::init(OSDictionary* = nullptr) (vtable slot 21, +0xA8), which
    // would skip allocating IOPMPowerSource::properties and all OSSymbol keys.
    IOPMPowerSource *device = native_mtk_battery_allocate();
    if (!device) {
        IOLog("NativeMtkBattery: allocation failed\n");
        return;
    }
    if (!device->init()) {
        IOLog("NativeMtkBattery: init failed\n");
        device->release();
        return;
    }
    if (!device->attach(provider)) {
        IOLog("NativeMtkBattery: attach failed\n");
        device->release();
        return;
    }
    native_mtk_battery_stage = 3u;
    native_mtk_battery_stats[0] = 3;
    if (!device->start(provider)) {
        device->detach(provider);
    }
    device->release();
}
