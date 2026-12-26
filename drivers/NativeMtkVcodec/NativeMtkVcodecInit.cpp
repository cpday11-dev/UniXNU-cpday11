// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred startup entry point for Coolpad CPDAY11 NativeMtkVcodec.
// Kept in a separate translation unit (zero static constructors / zero
// __DATA,__mod_init_func) so the stripped/globalized
// __GLOBAL__sub_I_NativeMtkVcodec.cpp constructor registers cleanly via
// OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...).

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_mtk_vcodec_stage;
extern volatile int32_t  native_mtk_vcodec_stats[8];
extern IOService *native_mtk_vcodec_allocate(void);
extern void _GLOBAL__sub_I_NativeMtkVcodec_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkVcodec.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_mtk_vcodec_meta_status = -1;
}

namespace {
volatile uint32_t gVcodecLateProbeOnce = 0u;
}

extern "C" void native_mtk_vcodec_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-vcodec", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_vcodec_stage = 1u;
        native_mtk_vcodec_stats[0] = 1;
        return;
    }
    if (__atomic_exchange_n(&gVcodecLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkVcodec_cpp);
    native_mtk_vcodec_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkVcodec: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkVcodec: IOPlatformExpert and IOResources unavailable\n");
        return;
    }

    IOService *vc = native_mtk_vcodec_allocate();
    if (!vc) {
        IOLog("NativeMtkVcodec: allocation failed\n");
        return;
    }
    // Dispatches IOService::init(OSDictionary * = nullptr) at vtable slot 21 (+0xA8).
    if (!vc->init(nullptr)) {
        IOLog("NativeMtkVcodec: init failed\n");
        vc->release();
        return;
    }
    if (!vc->attach(provider)) {
        IOLog("NativeMtkVcodec: attach failed\n");
        vc->release();
        return;
    }
    if (!vc->start(provider)) {
        vc->detach(provider);
    }
    vc->release();
}
