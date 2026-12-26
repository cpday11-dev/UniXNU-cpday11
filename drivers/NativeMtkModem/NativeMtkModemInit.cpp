// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred zero-constructor bootstrap for Coolpad CPDAY11 NativeMtkModem.
// Invoked from XNU bsd_autoconf / late-probe hook after IOPlatformExpert is up.
// Gated by boot-arg `mtk-modem=0|1` (default 1 when linked; safe read-only
// QEMU dead-bus guard aborts cleanly with zero MMIO writes when absent).

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern void native_mtk_modem_register_classes(void);
extern IOService *native_mtk_modem_alloc_service(void);
extern volatile int32_t native_mtk_modem_stage;

void native_mtk_modem_late_probe(void);
}

static bool gModemLateProbed = false;

extern "C" void native_mtk_modem_late_probe(void) {
    if (gModemLateProbed) {
        return;
    }
    gModemLateProbed = true;

    uint32_t enabled = 1u;
    (void)PE_parse_boot_argn("mtk-modem", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_modem_stage = -1;
        return;
    }

    native_mtk_modem_register_classes();

    IOService *platform = IOService::getPlatform();
    if (!platform) {
        native_mtk_modem_stage = -2;
        return;
    }

    IOService *svc = native_mtk_modem_alloc_service();
    if (!svc) {
        native_mtk_modem_stage = -3;
        return;
    }
    /* Explicit slot-21 IOService::init(OSDictionary *) dispatch (+0xA8). */
    if (!svc->init(nullptr)) {
        svc->release();
        native_mtk_modem_stage = -4;
        return;
    }
    svc->setName("NativeMtkModem");
    if (!svc->attach(platform)) {
        svc->release();
        native_mtk_modem_stage = -5;
        return;
    }
    if (!svc->start(platform)) {
        svc->detach(platform);
        svc->release();
        return;
    }
    svc->release();
}
