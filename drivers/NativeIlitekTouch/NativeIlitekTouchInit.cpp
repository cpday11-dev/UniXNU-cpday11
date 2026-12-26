// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred post-IOHIDFamily startup entry point for Coolpad CPDAY11
// NativeIlitekTouch. Kept in a separate translation unit (zero static
// constructors) from NativeIlitekTouch.cpp so its stripped/globalized
// __GLOBAL__sub_I_NativeIlitekTouch.cpp constructor is invoked strictly after
// com.apple.iokit.IOHIDFamily loads, under OSKextRegisterBoardClasses()
// (sKextLock -> OSMetaClass lock order, preventing boot deadlocks).

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_ilitek_stage;
extern IOService *native_ilitek_touch_allocate(void);
extern void _GLOBAL__sub_I_NativeIlitekTouch_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeIlitekTouch.cpp");
extern kern_return_t OSKextLoadKextWithIdentifier(const char *identifier);
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_ilitek_hid_load_status = -1;
volatile int native_ilitek_meta_status = -1;
}

namespace {
volatile uint32_t gIlitekLateProbeOnce = 0u;
}

extern "C" void native_ilitek_touch_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("ilitek-touch", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_ilitek_stage = 1u;
        return;
    }
    if (__atomic_exchange_n(&gIlitekLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    const kern_return_t hidRc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
    native_ilitek_hid_load_status = static_cast<int>(hidRc);
    if (hidRc != kOSReturnSuccess) {
        IOLog("NativeIlitekTouch: IOHIDFamily load failed (0x%x)\n", static_cast<unsigned>(hidRc));
        return;
    }
    // Best-effort load of IOHIDEventDriver so it is ready to match our IOHIDDevice.
    (void)OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDEventDriver");

    // OSMetaClass::postModLoad() looks up the kmod name in OSKext's sKextsByID
    // table and returns kOSMetaClassNoKext for unregistered identifiers; built-in
    // board classes must register under kOSKextKernelIdentifier ("__kernel__").
    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeIlitekTouch_cpp);
    native_ilitek_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeIlitekTouch: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *resources = IOService::getResourceService();
    if (!resources) {
        IOLog("NativeIlitekTouch: IOResources unavailable\n");
        return;
    }
    IOService *device = native_ilitek_touch_allocate();
    if (!device) {
        IOLog("NativeIlitekTouch: allocation failed\n");
        return;
    }
    if (!device->attach(resources)) {
        IOLog("NativeIlitekTouch: attach(IOResources) failed\n");
        device->release();
        return;
    }
    if (!device->start(resources)) {
        device->detach(resources);
    }
    device->release();
}
