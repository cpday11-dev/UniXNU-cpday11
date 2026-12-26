/*
 * Zero-constructor deferred initialization entry point for NativeMtkBluetooth.
 *
 * Compiled without static constructors (0 __DATA,__mod_init_func). Invoked late
 * in IOKit platform bring-up after boot-arg parsing:
 *   - mtk-bt=0|1      (default 1; set 0 in safe mode to skip BT bring-up)
 *   - mtk-bt-diag=0|1 (default 0; enables verbose diagnostic logging)
 *
 * Performs a strictly read-only QEMU / non-MT6789 MMIO probe on Always-On
 * infracfg_ao (0x10001000) ONLY — never reading clock-gated btif (0x1100C000)
 * pre-ungate — BEFORE registering NativeMtkBluetooth's OSMetaClass so QEMU
 * boots cleanly with zero MMIO writes and zero panics.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSAtomic.h>
#include <libkern/OSKextLib.h>
#include <libkern/OSKextLibPrivate.h>
#include <pexpert/pexpert.h>

#include "MtkBtifHci.h"

extern "C" {
extern volatile uint32_t native_mtk_bt_stage;
extern volatile int32_t  native_mtk_bt_meta_status;
extern volatile uint32_t native_mtk_bt_stats[16];

extern void __GLOBAL__sub_I_NativeMtkBluetooth_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkBluetooth.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern IOService *native_mtk_bluetooth_alloc_service(bool diag_enabled,
                                                     bool quirks_enabled,
                                                     bool coex_enabled);
}

namespace {

volatile uint32_t gBtLateProbeOnce = 0U;

struct ProbeMmioCtx {
    uintptr_t infra_va;
};

static uint32_t
probe_read32(void *ctx, uint32_t region, uint32_t offset)
{
    const auto *p = static_cast<const ProbeMmioCtx *>(ctx);
    if (region != MTK_BTIF_REG_INFRACFG || p->infra_va == 0U) {
        return 0xFFFFFFFFU;
    }
    uint32_t val = *reinterpret_cast<const volatile uint32_t *>(p->infra_va + offset);
    OSMemoryBarrier();
    return val;
}

static bool
mtk_btif_early_hardware_present(struct mtk_btif_probe_diag *diag)
{
    IOMemoryDescriptor *infra_desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_INFRACFG_AO_BASE),
        MTK_INFRACFG_AO_SIZE, kIODirectionInOut);

    if (!infra_desc) {
        return false;
    }

    IOMemoryMap *infra_map = infra_desc->map(kIOMapInhibitCache);
    bool present = false;

    if (infra_map) {
        ProbeMmioCtx ctx = {
            .infra_va = static_cast<uintptr_t>(infra_map->getVirtualAddress()),
        };
        struct mtk_btif_ops ops = {
            .read32 = &probe_read32,
            .write32 = nullptr,
            .delay_us = nullptr,
        };
        present = mtk_btif_probe_hw(&ops, &ctx, diag);
        infra_map->release();
    }

    infra_desc->release();
    return present;
}

} // namespace

extern "C" void
native_mtk_bluetooth_late_probe(void)
{
    if (!__sync_bool_compare_and_swap(&gBtLateProbeOnce, 0U, 1U)) {
        return;
    }

    uint32_t bt_enable = 1U;
    uint32_t bt_diag = 0U;
    uint32_t bt_quirks = 1U;
    uint32_t bt_coex = 1U;

    (void)PE_parse_boot_argn("mtk-bt", &bt_enable, sizeof(bt_enable));
    (void)PE_parse_boot_argn("mtk-bt-diag", &bt_diag, sizeof(bt_diag));
    (void)PE_parse_boot_argn("mtk-bt-quirks", &bt_quirks, sizeof(bt_quirks));
    (void)PE_parse_boot_argn("mtk-bt-coex", &bt_coex, sizeof(bt_coex));

    if (bt_enable == 0U) {
        native_mtk_bt_stage = 1U;
        IOLog("NativeMtkBluetooth: disabled via mtk-bt=0\n");
        return;
    }

    struct mtk_btif_probe_diag diag;
    memset(&diag, 0, sizeof(diag));
    if (!mtk_btif_early_hardware_present(&diag)) {
        native_mtk_bt_stats[0] = diag.infra_cg0_sta;
        native_mtk_bt_stats[1] = diag.infra_cg5_sta;
        native_mtk_bt_stats[2] = diag.btif_lsr;
        native_mtk_bt_stats[3] = diag.btif_fakelcr;
        native_mtk_bt_stage = 2U;
        IOLog("NativeMtkBluetooth: MT6789 BTIF unavailable (QEMU/non-MT6789), skipping\n");
        return;
    }

    native_mtk_bt_stats[0] = diag.infra_cg0_sta;
    native_mtk_bt_stats[1] = diag.infra_cg5_sta;
    native_mtk_bt_stats[2] = diag.btif_lsr;
    native_mtk_bt_stats[3] = diag.btif_fakelcr;

    OSReturn meta_rc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier, &__GLOBAL__sub_I_NativeMtkBluetooth_cpp);
    native_mtk_bt_meta_status = static_cast<int32_t>(meta_rc);
    if (meta_rc != kOSReturnSuccess) {
        native_mtk_bt_stage = 3U;
        IOLog("NativeMtkBluetooth: metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(meta_rc));
        return;
    }

    IOService *platform = IOService::getPlatform();
    if (platform == nullptr) {
        native_mtk_bt_stage = 3U;
        IOLog("NativeMtkBluetooth: platform expert unavailable\n");
        return;
    }

    IOService *svc = native_mtk_bluetooth_alloc_service(
        bt_diag != 0U, bt_quirks != 0U, bt_coex != 0U);
    if (svc == nullptr) {
        native_mtk_bt_stage = 3U;
        IOLog("NativeMtkBluetooth: failed to allocate service\n");
        return;
    }

    if (!svc->attach(platform)) {
        svc->release();
        native_mtk_bt_stage = 3U;
        IOLog("NativeMtkBluetooth: failed to attach to platform\n");
        return;
    }

    if (!svc->start(platform)) {
        svc->detach(platform);
        svc->release();
        native_mtk_bt_stage = 3U;
        IOLog("NativeMtkBluetooth: service start failed\n");
        return;
    }

    svc->release(); /* retained by platform tree */
}
