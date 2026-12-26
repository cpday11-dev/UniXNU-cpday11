// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred post-IOHIDFamily startup entry point for Coolpad CPDAY11
// NativeIlitekTouch (+ physical Consumer Control buttons). Kept in a separate
// translation unit (zero static constructors) from NativeIlitekTouch.cpp so its
// stripped/globalized __GLOBAL__sub_I_NativeIlitekTouch.cpp constructor runs
// strictly after com.apple.iokit.IOHIDFamily & com.apple.iokit.IOHIDEventDriver
// load, under OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...)
// (sKextLock -> OSMetaClass lock order, preventing boot deadlocks).

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSKext.h>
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
volatile int native_ilitek_event_driver_load_status = -1;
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
    // Load com.apple.iokit.IOHIDEventDriver and send its personalities to IOCatalogue
    // (matches upstream UniXNU HidInputProbe.cpp:240-241) so Peppy Touch Display can
    // match NativeIlitekTouch's IOHIDInterface immediately under dk=0.
    const OSReturn drvRc = OSKext::loadKextWithIdentifier(
        "com.apple.iokit.IOHIDEventDriver", true, false,
        kOSKextExcludeNone, kOSKextExcludeNone, nullptr);
    native_ilitek_event_driver_load_status = static_cast<int>(drvRc);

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

    // Attach under IOHIDResource when published (matches upstream HidInputProbe.cpp),
    // falling back cleanly to IOResources if IOHIDResource did not appear in time.
    IOService *provider = nullptr;
    bool providerRetained = false;
    if (OSDictionary *matching = IOService::serviceMatching("IOHIDResource")) {
        provider = IOService::waitForMatchingService(matching, 5000000000ULL);
        matching->release();
        providerRetained = (provider != nullptr);
    }
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeIlitekTouch: IOHIDResource and IOResources unavailable\n");
        return;
    }

    IOService *device = native_ilitek_touch_allocate();
    if (!device) {
        IOLog("NativeIlitekTouch: allocation failed\n");
        if (providerRetained) {
            provider->release();
        }
        return;
    }
    if (!device->attach(provider)) {
        IOLog("NativeIlitekTouch: attach failed\n");
        device->release();
        if (providerRetained) {
            provider->release();
        }
        return;
    }
    if (!device->start(provider)) {
        device->detach(provider);
    }
    device->release();
    if (providerRetained) {
        provider->release();
    }
}
