// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred post-prelink startup entry point for Coolpad CPDAY11
// NativeMtkBacklight. Kept in a separate translation unit (zero
// __DATA,__mod_init_func static constructors) so NativeMtkBacklight.cpp's
// stripped/globalized __GLOBAL__sub_I_NativeMtkBacklight.cpp runs strictly
// after prelinked AppleARMPlatform loads, under
// OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...).

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern void _GLOBAL__sub_I_NativeMtkBacklight_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkBacklight.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern kern_return_t OSKextLoadKextWithIdentifier(const char *identifier);
extern bool native_mtk_backlight_start(IOService *provider);
extern volatile int32_t native_mtk_backlight_stats[16];

volatile int native_mtk_backlight_meta_status = -1;
void native_mtk_backlight_late_probe(void);
}

namespace {
volatile uint32_t gBacklightLateProbeOnce = 0u;
}

extern "C" void native_mtk_backlight_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-backlight", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        return;
    }
    if (__atomic_exchange_n(&gBacklightLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    // Ensure AppleARMPlatform is loaded so AppleARMBacklight metaclass exists
    // for CoreBrightness impersonation.
    const OSSymbol *appleSym = OSSymbol::withCString("AppleARMBacklight");
    const OSMetaClass *appleMeta =
        appleSym ? OSMetaClass::getMetaClassWithName(appleSym) : nullptr;
    OSSafeReleaseNULL(appleSym);
    if (appleMeta == nullptr) {
        (void)OSKextLoadKextWithIdentifier("com.apple.driver.AppleARMPlatform");
    }

    // Register NativeMtkBacklight::gMetaClass under kOSKextKernelIdentifier
    // ("__kernel__") to satisfy sKextLock -> OSMetaClass lock ordering.
    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkBacklight_cpp);
    native_mtk_backlight_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkBacklight: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (provider == nullptr) {
        provider = IOService::getResourceService();
    }
    if (provider == nullptr) {
        IOLog("NativeMtkBacklight: platform and IOResources unavailable\n");
        return;
    }

    if (!native_mtk_backlight_start(provider)) {
        IOLog("NativeMtkBacklight: start failed (stage=%d)\n",
              static_cast<int>(native_mtk_backlight_stats[0]));
    }
}
