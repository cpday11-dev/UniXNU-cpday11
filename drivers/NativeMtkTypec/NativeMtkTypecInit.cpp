// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred startup entry point for Coolpad CPDAY11 NativeMtkTypec.
// Kept in a separate translation unit (0 __DATA,__mod_init_func) so:
//   1. Read-only QEMU / dead-bus guard (pio@10005000) runs BEFORE metaclass
//      registration (zero writes on QEMU or non-MTK platforms).
//   2. device->init(nullptr) dispatches IOService::init(OSDictionary*) at
//      vtable slot 21 (+0xA8), matching NativeMtkTypec::init(OSDictionary*).

#include "MtkTypecHw.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_mtk_typec_stage;
extern volatile int32_t  native_mtk_typec_stats[16];
extern IOService *native_mtk_typec_allocate(void);
extern void _GLOBAL__sub_I_NativeMtkTypec_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkTypec.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_mtk_typec_meta_status = -1;
}

namespace {

volatile uint32_t gTypecLateProbeOnce = 0u;

struct ProbePioCtx {
    volatile uint8_t *pio;
};

uint32_t probePioRead32(void *ctx, uint32_t offset) {
    ProbePioCtx *p = static_cast<ProbePioCtx *>(ctx);
    if (!p || !p->pio || offset >= MTK_TYPEC_PIO_SIZE) {
        return UINT32_C(0xFFFFFFFF);
    }
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(p->pio + offset);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

bool probePioReadOnly() {
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_TYPEC_PIO_PHYS),
        static_cast<IOByteCount>(MTK_TYPEC_PIO_SIZE),
        kIODirectionIn);
    if (!desc) {
        return false;
    }
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    desc->release();
    if (!map) {
        return false;
    }
    ProbePioCtx ctx = { reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress()) };
    MtkTypecOps ops = {};
    ops.ctx = &ctx;
    ops.pio_read32 = &probePioRead32;
    const bool present = mtk_typec_pio_present(&ops);
    map->release();
    return present;
}

}  // namespace

extern "C" void native_mtk_typec_late_probe(void) {
    uint32_t enabled = 0u;
    (void)PE_parse_boot_argn("mtk-typec", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_typec_stage = 1u;
        native_mtk_typec_stats[0] = 1;
        return;
    }
    if (__atomic_exchange_n(&gTypecLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    if (!probePioReadOnly()) {
        native_mtk_typec_stage = 2u;
        native_mtk_typec_stats[0] = 2;
        IOLog("NativeMtkTypec: MT6789 PIO absent at 0x%llx, skipping probe\n",
              static_cast<unsigned long long>(MTK_TYPEC_PIO_PHYS));
        return;
    }

    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkTypec_cpp);
    native_mtk_typec_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkTypec: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkTypec: IOPlatformExpert and IOResources unavailable\n");
        return;
    }

    IOService *device = native_mtk_typec_allocate();
    if (!device) {
        IOLog("NativeMtkTypec: allocation failed\n");
        return;
    }
    if (!device->init(nullptr)) {
        IOLog("NativeMtkTypec: init failed\n");
        device->release();
        return;
    }
    if (!device->attach(provider)) {
        IOLog("NativeMtkTypec: attach failed\n");
        device->release();
        return;
    }
    if (!device->start(provider)) {
        device->detach(provider);
    }
    device->release();
}
