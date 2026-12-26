/*
 * Zero-constructor deferred initialization entry point for NativeMtkSdCard.
 *
 * Boot arguments:
 *   - mtk-sd=0|1               (default 1; set 0 in safe mode to skip MSDC1)
 *   - mtk-sd-diag=0|1          (default 0; verbose diagnostics)
 *   - mtk-sd-cd-active-low=0|1 (default 0; matches stock_base.dts <pio 7 0>)
 *   - mtk-sd-ro=0|1            (default 0; set 1 to mount MicroSD read-only)
 *
 * Performs a strictly read-only QEMU / dead-bus check on infracfg_ao, topckgen,
 * gpio, and msdc1 BEFORE registering NativeMtkSdCard's OSMetaClass so QEMU
 * skips cleanly with zero MMIO writes and zero panics.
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
#include <pexpert/pexpert.h>

#include "MtkMsdcHw.h"

extern "C" {
extern volatile uint32_t native_mtk_sd_stage;
extern volatile int32_t  native_mtk_sd_meta_status;
extern volatile uint32_t native_mtk_sd_stats[16];

extern void __GLOBAL__sub_I_NativeMtkSdCard_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkSdCard.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern IOService *native_mtk_sdcard_alloc_service(bool diag, bool cd_active_low, bool force_ro);
}

namespace {

volatile uint32_t gSdLateProbeOnce = 0U;

struct SdProbeCtx {
    uintptr_t topck_va;
    uintptr_t infra_va;
    uintptr_t gpio_va;
};

static uint32_t
sd_probe_read32(void *ctx, uint32_t region, uint32_t offset)
{
    const auto *p = static_cast<const SdProbeCtx *>(ctx);
    uintptr_t base = 0U;
    switch (region) {
    case MTK_MSDC_REG_TOPCKGEN: base = p->topck_va; break;
    case MTK_MSDC_REG_INFRACFG: base = p->infra_va; break;
    case MTK_MSDC_REG_GPIO:     base = p->gpio_va; break;
    default:                    return 0xFFFFFFFFU;
    }
    if (base == 0U) {
        return 0xFFFFFFFFU;
    }
    uint32_t val = *reinterpret_cast<const volatile uint32_t *>(base + offset);
    OSMemoryBarrier();
    return val;
}

static bool
mtk_msdc_early_hardware_present(struct mtk_msdc_probe_diag *diag)
{
    /* Map strictly Always-On blocks; never read clock-gated MSDC1 core pre-ungate. */
    IOMemoryDescriptor *topck_d = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_MSDC_TOPCKGEN_BASE), MTK_MSDC_MMIO_SIZE, kIODirectionInOut);
    IOMemoryDescriptor *infra_d = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_MSDC_INFRACFG_BASE), MTK_MSDC_MMIO_SIZE, kIODirectionInOut);
    IOMemoryDescriptor *gpio_d = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_MSDC_GPIO_BASE), MTK_MSDC_MMIO_SIZE, kIODirectionInOut);

    if (!topck_d || !infra_d || !gpio_d) {
        if (gpio_d) gpio_d->release();
        if (infra_d) infra_d->release();
        if (topck_d) topck_d->release();
        return false;
    }

    IOMemoryMap *topck_m = topck_d->map(kIOMapInhibitCache);
    IOMemoryMap *infra_m = infra_d->map(kIOMapInhibitCache);
    IOMemoryMap *gpio_m = gpio_d->map(kIOMapInhibitCache);
    bool present = false;

    if (topck_m && infra_m && gpio_m) {
        SdProbeCtx ctx = {
            .topck_va = static_cast<uintptr_t>(topck_m->getVirtualAddress()),
            .infra_va = static_cast<uintptr_t>(infra_m->getVirtualAddress()),
            .gpio_va = static_cast<uintptr_t>(gpio_m->getVirtualAddress()),
        };
        struct mtk_msdc_ops ops = {
            .read32 = &sd_probe_read32,
            .write32 = nullptr,
            .pmic_read16 = nullptr,
            .pmic_write16 = nullptr,
            .delay_us = nullptr,
        };
        present = mtk_msdc_probe_hw(&ops, &ctx, diag);
    }

    if (gpio_m) gpio_m->release();
    if (infra_m) infra_m->release();
    if (topck_m) topck_m->release();
    gpio_d->release();
    infra_d->release();
    topck_d->release();
    return present;
}

} // namespace

extern "C" void
native_mtk_sdcard_late_probe(void)
{
    if (!__sync_bool_compare_and_swap(&gSdLateProbeOnce, 0U, 1U)) {
        return;
    }

    uint32_t sd_enable = 1U;
    uint32_t sd_diag = 0U;
    uint32_t sd_cd_low = 0U;
    uint32_t sd_ro = 0U;

    (void)PE_parse_boot_argn("mtk-sd", &sd_enable, sizeof(sd_enable));
    (void)PE_parse_boot_argn("mtk-sd-diag", &sd_diag, sizeof(sd_diag));
    (void)PE_parse_boot_argn("mtk-sd-cd-active-low", &sd_cd_low, sizeof(sd_cd_low));
    (void)PE_parse_boot_argn("mtk-sd-ro", &sd_ro, sizeof(sd_ro));

    if (sd_enable == 0U) {
        native_mtk_sd_stage = 1U;
        IOLog("NativeMtkSdCard: disabled via mtk-sd=0\n");
        return;
    }

    struct mtk_msdc_probe_diag diag;
    memset(&diag, 0, sizeof(diag));
    if (!mtk_msdc_early_hardware_present(&diag)) {
        native_mtk_sd_stats[0] = diag.infra_cg1_sta;
        native_mtk_sd_stats[1] = diag.top_cfg7;
        native_mtk_sd_stats[2] = diag.msdc_cfg;
        native_mtk_sd_stats[3] = diag.msdc_ps;
        native_mtk_sd_stage = 2U;
        IOLog("NativeMtkSdCard: MT6789 MSDC1 unavailable (QEMU/non-MT6789), skipping\n");
        return;
    }

    OSReturn meta_rc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier, &__GLOBAL__sub_I_NativeMtkSdCard_cpp);
    native_mtk_sd_meta_status = static_cast<int32_t>(meta_rc);
    if (meta_rc != kOSReturnSuccess) {
        native_mtk_sd_stage = 3U;
        IOLog("NativeMtkSdCard: metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(meta_rc));
        return;
    }

    IOService *platform = IOService::getPlatform();
    if (platform == nullptr) {
        native_mtk_sd_stage = 3U;
        return;
    }

    IOService *svc = native_mtk_sdcard_alloc_service(
        sd_diag != 0U, sd_cd_low != 0U, sd_ro != 0U);
    if (svc == nullptr) {
        native_mtk_sd_stage = 3U;
        return;
    }

    if (!svc->attach(platform)) {
        svc->release();
        native_mtk_sd_stage = 3U;
        return;
    }

    if (!svc->start(platform)) {
        svc->detach(platform);
        svc->release();
        native_mtk_sd_stage = 3U;
        return;
    }

    svc->release(); /* retained by platform */
}
