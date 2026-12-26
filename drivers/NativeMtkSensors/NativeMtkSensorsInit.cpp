// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred post-IOHIDFamily startup entry point for Coolpad CPDAY11
// NativeMtkSensors (MT6789 SCP RV55 Sensorhub). Kept in a separate translation
// unit (zero __DATA,__mod_init_func) so __GLOBAL__sub_I_NativeMtkSensors.cpp runs
// strictly after com.apple.iokit.IOHIDFamily & com.apple.iokit.IOHIDEventDriver
// load, under OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...).

#include <IOKit/IOLib.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSKext.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_mtk_sensors_stage;
extern void native_mtk_sensors_start_hub(void);
extern void _GLOBAL__sub_I_NativeMtkSensors_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkSensors.cpp");
extern kern_return_t OSKextLoadKextWithIdentifier(const char *identifier);
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_mtk_sensors_hid_load_status = -1;
volatile int native_mtk_sensors_meta_status = -1;
}

namespace {
volatile uint32_t gSensorsLateProbeOnce = 0u;
}

extern "C" void native_mtk_sensors_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-sensors", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_sensors_stage = 1u;
        return;
    }
    if (__atomic_exchange_n(&gSensorsLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    const kern_return_t hidRc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
    native_mtk_sensors_hid_load_status = static_cast<int>(hidRc);
    if (hidRc != kOSReturnSuccess) {
        IOLog("NativeMtkSensors: IOHIDFamily load failed (0x%x)\n", static_cast<unsigned>(hidRc));
        return;
    }
    (void)OSKext::loadKextWithIdentifier(
        "com.apple.iokit.IOHIDEventDriver", true, false,
        kOSKextExcludeNone, kOSKextExcludeNone, nullptr);

    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkSensors_cpp);
    native_mtk_sensors_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkSensors: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    native_mtk_sensors_start_hub();
}
