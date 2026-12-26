// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure C11 / C++20 hardware & storage layer for Coolpad CPDAY11 (MT6789 / Helio G99)
// NativeMtkSystem platform services:
//   1. Clean Shutdown & Reboot: ARM PSCI SYSTEM_OFF / SYSTEM_RESET + MT6789 toprgu@10007000
//      reboot-mode & SW reset fallback
//   2. MT6789 LVTS Thermal Controller (lvts@1100B000 + efuse@11C10000 + infracfg_ao@10001000)
//      13 sensors across 4 controllers (LITTLE0..3, BIG0..3, GPU0..1, SOC0..1, MD)
//      + MT6789 mtk-cpufreq-hw (0x0011BC10 LITTLE, 0x0011BD30 BIG) OPP telemetry / opt-in DVFS
//   3. MT6358/MT6366 ERM Vibrator / Haptics LDO (MT6358_LDO_VIBR_CON0 / VIBR_ANA_CON0)
//   4. Persistent multi-bank CHRP NVRAM container (MTKNV01 + IEEE CRC-32)
//
// Zero XNU kernel headers, zero floating-point arithmetic, 100% host-testable.

#ifndef NATIVE_MTK_SYSTEM_HW_H
#define NATIVE_MTK_SYSTEM_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- ARM PSCI SMC32 Function IDs (SMC #0 conduit verified in ArmCpu/ArmDTPlatform) ---- */
#define MTK_PSCI_VERSION                0x84000000u
#define MTK_PSCI_SYSTEM_OFF             0x84000008u
#define MTK_PSCI_SYSTEM_RESET           0x84000009u
#define MTK_PSCI_SYSTEM_RESET2          0x84000012u

/* ---- XNU kPE* halt/restart action values (IOKit/IOPlatformExpert.h:72-85) ---- */
#define MTK_PE_HALT_CPU                 0u
#define MTK_PE_RESTART_CPU              1u
#define MTK_PE_HANG_CPU                 2u
#define MTK_PE_UPS_DELAY_HALT_CPU       3u
#define MTK_PE_PANIC_RESTART_CPU        4u
#define MTK_PE_PANIC_SYNC               5u
#define MTK_PE_PAGING_OFF               6u
#define MTK_PE_PANIC_RESTART_NO_CALLOUT 9u

/* ---- MT6789 TOPRGU / Watchdog (toprgu@10007000, mt6789.dtsi:684, mtk_wdt.c) ---- */
#define MTK_TOPRGU_PHYS                 0x10007000ULL
#define MTK_TOPRGU_SIZE                 0x00001000ULL

#define MTK_WDT_MODE_OFF                0x0000u
#define MTK_WDT_LENGTH_OFF              0x0004u
#define MTK_WDT_MODE_EN                 (1u << 0)
#define MTK_WDT_MODE_EXRST_EN           (1u << 2)
#define MTK_WDT_MODE_IRQ_EN             (1u << 3)
#define MTK_WDT_MODE_KEY                0x22000000u

#define MTK_WDT_SWRST_OFF               0x0014u
#define MTK_WDT_SWRST_KEY               0x00001209u

#define MTK_WDT_REBOOT_MODE_OFF         0x0024u
#define MTK_WDT_REBOOT_MODE_MASK        0x0000000Fu
#define MTK_REBOOT_MODE_NORMAL          0x0u
#define MTK_REBOOT_MODE_CHARGER         0x1u
#define MTK_REBOOT_MODE_RECOVERY        0x2u
#define MTK_REBOOT_MODE_BOOTLOADER      0x3u
#define MTK_REBOOT_MODE_DM_VERITY       0x4u
#define MTK_REBOOT_MODE_KPOC            0x5u
#define MTK_REBOOT_MODE_DDR_RESERVE     0x6u
#define MTK_REBOOT_MODE_META            0x7u

/* ---- MT6789 INFRACFG_AO (0x10001000) LVTS clock & reset ---- */
#define MTK_INFRACFG_AO_PHYS            0x10001000ULL
#define MTK_INFRACFG_AO_SIZE            0x00001000ULL
#define MTK_IFRAO0_CG_SET_OFF           0x0080u
#define MTK_IFRAO0_CG_CLR_OFF           0x0084u
#define MTK_IFRAO0_CG_STA_OFF           0x0090u
#define MTK_IFRAO0_THERM_BIT            (1u << 10) /* CLK_IFRAO_THERM */
#define MTK_INFRA_RST0_SET_OFF          0x0120u
#define MTK_INFRA_RST0_CLR_OFF          0x0124u
#define MTK_INFRA_RST0_LVTS_AP_BIT      (1u << 0)  /* MT6789_INFRA_RST0_LVTS_AP_SWRST */

/* ---- MT6789 eFuse (efuse@11C10000, mt6789.dtsi:1908) ---- */
#define MTK_EFUSE_PHYS                  0x11C10000ULL
#define MTK_EFUSE_SIZE                  0x00001000ULL
#define MTK_EFUSE_LVTS_OFF              0x01A4u
#define MTK_EFUSE_LVTS_LEN              0x0034u /* 52 bytes */

/* ---- MT6789 LVTS Thermal Controller (lvts@1100B000, lvts_thermal.c) ---- */
#define MTK_LVTS_PHYS                   0x1100B000ULL
#define MTK_LVTS_SIZE                   0x00001000ULL
#define MTK_LVTS_CTRL_COUNT             4u
#define MTK_LVTS_SENSOR_MAX_PER_CTRL    4u
#define MTK_LVTS_TOTAL_SENSORS          13u

#define MTK_LVTS_MONCTL0_OFF            0x0000u
#define MTK_LVTS_MONCTL1_OFF            0x0004u
#define MTK_LVTS_MONCTL2_OFF            0x0008u
#define MTK_LVTS_MONINT_OFF             0x000Cu
#define MTK_LVTS_MONINTSTS_OFF          0x0010u
#define MTK_LVTS_MSRCTL0_OFF            0x0038u
#define MTK_LVTS_TSSEL_OFF              0x0040u
#define MTK_LVTS_CALSCALE_OFF           0x0048u
#define MTK_LVTS_ID_OFF                 0x004Cu
#define MTK_LVTS_CONFIG_OFF             0x0050u
#define MTK_LVTS_EDATA00_OFF            0x0054u
#define MTK_LVTS_EDATA01_OFF            0x0058u
#define MTK_LVTS_EDATA02_OFF            0x005Cu
#define MTK_LVTS_EDATA03_OFF            0x0060u
#define MTK_LVTS_MSR0_OFF               0x0090u
#define MTK_LVTS_MSR1_OFF               0x0094u
#define MTK_LVTS_MSR2_OFF               0x0098u
#define MTK_LVTS_MSR3_OFF               0x009Cu
#define MTK_LVTS_RDATA0_OFF             0x00B0u
#define MTK_LVTS_CLKEN_OFF              0x00E4u

#define MTK_LVTS_ID_VALID_BIT           (1u << 7)
#define MTK_LVTS_CONFIG_ACCESS_BUSY     (1u << 24)
#define MTK_LVTS_CONFIG_SENSING_BUSY    (1u << 25)
#define MTK_LVTS_TSSEL_CONF             0x13121110u
#define MTK_LVTS_CALSCALE_CONF          0x00000300u

#define MTK_LVTS_CMD_READ_REG0          0xC1020000u
#define MTK_LVTS_CMD_MANUAL_RCK_V5      0xC1030E00u
#define MTK_LVTS_CMD_SELECT_RCK(id)     (0xC1030D00u | ((uint32_t)(id) & 0x3u))
#define MTK_LVTS_CMD_SENSOR_NO_RCK      0xC1030D10u
#define MTK_LVTS_CMD_SINGLE_MODE_V5     0xC10306F8u
#define MTK_LVTS_CMD_LP_SINGLE_MODE     0xC10306B8u
#define MTK_LVTS_CMD_COUNT_WIN_20US_HI  0xC1030500u
#define MTK_LVTS_CMD_COUNT_WIN_20US_LO  0xC1030420u
#define MTK_LVTS_CMD_KICK_OFF_RCK       0xC1030302u

#define MTK_LVTS_GOLDEN_TEMP_DEFAULT    50
#define MTK_LVTS_GOLDEN_TEMP_MAX        62
#define MTK_LVTS_COEFF_A                (-250460)
#define MTK_LVTS_COEFF_B                250460
#define MTK_LVTS_DEF_CALIBRATION        35000u
#define MTK_LVTS_DEF_COUNT_RC           2750u
#define MTK_LVTS_COUNT_RC_DELTA_MAX     1061u
#define MTK_LVTS_TEMP_INVALID           (-273000)

/* ---- MT6789 mtk-cpufreq-hw (mt6789.dtsi:474, mediatek-cpufreq-hw.c:261) ---- */
#define MTK_CPUFREQ_HW_PAGE_PHYS        0x0011B000ULL
#define MTK_CPUFREQ_HW_PAGE_SIZE        0x00001000ULL
#define MTK_CPUFREQ_LITTLE_OFF          0x0C10u /* 0x0011BC10, size 0x120 */
#define MTK_CPUFREQ_BIG_OFF             0x0D30u /* 0x0011BD30, size 0x120 */
#define MTK_CPUFREQ_DOMAIN_COUNT        2u
#define MTK_CPUFREQ_LUT_MAX             32u
#define MTK_CPUFREQ_LUT_FREQ_MASK       0x00000FFFu
#define MTK_CPUFREQ_REG_LUT_TABLE       0x0000u
#define MTK_CPUFREQ_REG_ENABLE          0x0084u
#define MTK_CPUFREQ_REG_PERF_STATE      0x0088u
#define MTK_CPUFREQ_REG_HW_STATE        0x008Cu
#define MTK_CPUFREQ_REG_EM_POWER_TBL    0x0090u
#define MTK_CPUFREQ_REG_LATENCY         0x0114u

/* Thermal DVFS hysteresis thresholds (millidegrees C, opt-in mtk-dvfs=1) */
#define MTK_THERMAL_THROTTLE_HIGH_MC    85000
#define MTK_THERMAL_THROTTLE_LOW_MC     78000

/* ---- MT6358 / MT6366 ERM Vibrator LDO (mt6358-regulator.c:255,610; cpday11.dts:119) ---- */
#define MTK_PMIC_LDO_VIBR_CON0          0x1D08u
#define MTK_PMIC_LDO_VIBR_EN_BIT        (1u << 0)
#define MTK_PMIC_VIBR_ANA_CON0          0x1E44u
#define MTK_PMIC_VIBR_VOSEL_MASK        0x0F00u
#define MTK_PMIC_VIBR_VOSEL_SHIFT       8u
#define MTK_VIBR_MIN_PULSE_MS           25u
#define MTK_VIBR_MAX_PULSE_MS           500u
#define MTK_VIBR_DEFAULT_MV             3000u

/* ---- Persistent NVRAM Store Container ("MTKNV01\0") ---- */
#define MTK_NVRAM_MAGIC_0               0x4E4B544Du /* "MTKN" */
#define MTK_NVRAM_MAGIC_1               0x00313056u /* "V01\0" */
#define MTK_NVRAM_VERSION               1u
#define MTK_NVRAM_MIN_BANK_SIZE         4096u
#define MTK_NVRAM_MAX_BANK_SIZE         65536u
#define MTK_NVRAM_MAX_BANK_COUNT        16u
#define MTK_NVRAM_HEADER_BYTES          32u

/* ---- MMIO helpers (32-bit aligned volatile access) ---- */
static inline uint32_t mtk_sys_read32(volatile uint8_t *base, uint32_t off) {
    return *(volatile uint32_t *)(base + off);
}

static inline void mtk_sys_write32(volatile uint8_t *base, uint32_t off, uint32_t val) {
    *(volatile uint32_t *)(base + off) = val;
}

/* ---- 1. Shutdown / Reboot (PSCI + TOPRGU) ---- */
typedef int64_t (*MtkSysSmcFn)(uint32_t fn, uint64_t a1, uint64_t a2, uint64_t a3);
typedef void (*MtkSysDelayUsFn)(uint32_t us);
typedef bool (*MtkSysPwrapRead16Fn)(uint16_t reg, uint16_t *out);
typedef bool (*MtkSysPwrapWrite16Fn)(uint16_t reg, uint16_t val);

typedef struct {
    volatile uint8_t *toprgu;
    MtkSysSmcFn       smc;
    uint8_t           allow_panic_reset;
    uint8_t           toprgu_present;
} MtkResetCtx;

static inline bool mtk_sys_toprgu_probe(volatile uint8_t *toprgu) {
    if (!toprgu) return false;
    const uint32_t mode = mtk_sys_read32(toprgu, MTK_WDT_MODE_OFF);
    const uint32_t len = mtk_sys_read32(toprgu, MTK_WDT_LENGTH_OFF);
    return mode != 0xFFFFFFFFu && len != 0u && len != 0xFFFFFFFFu;
}

static inline bool mtk_sys_set_reboot_mode(volatile uint8_t *toprgu, uint32_t mode) {
    if (!mtk_sys_toprgu_probe(toprgu)) return false;
    const uint32_t cur = mtk_sys_read32(toprgu, MTK_WDT_REBOOT_MODE_OFF);
    if (cur == 0xFFFFFFFFu) return false;
    const uint32_t next = (cur & ~MTK_WDT_REBOOT_MODE_MASK) | (mode & MTK_WDT_REBOOT_MODE_MASK);
    mtk_sys_write32(toprgu, MTK_WDT_REBOOT_MODE_OFF, next);
    return true;
}

static inline bool mtk_sys_toprgu_sw_reset(volatile uint8_t *toprgu) {
    if (!mtk_sys_toprgu_probe(toprgu)) return false;
    uint32_t mode = mtk_sys_read32(toprgu, MTK_WDT_MODE_OFF);
    mode &= ~MTK_WDT_MODE_IRQ_EN;
    mtk_sys_write32(toprgu, MTK_WDT_MODE_OFF, mode | MTK_WDT_MODE_KEY);
    mtk_sys_write32(toprgu, MTK_WDT_SWRST_OFF, MTK_WDT_SWRST_KEY);
    return true;
}

/*
 * Executes XNU PE_halt_restart(type) cleanly:
 *   - kPEHaltCPU / kPEUPSDelayHaltCPU -> PSCI SYSTEM_OFF (0x84000008)
 *   - kPERestartCPU -> PSCI SYSTEM_RESET (0x84000009), fallback to TOPRGU WDT_SWRST
 *   - kPEPanicRestartCPU / kPEPanicRestartCPUNoCallouts -> only resets when allow_panic_reset != 0
 *     so panic screen (--no-reset) remains visible by default.
 * Returns 0 if an action was attempted/handled, -1 if deliberately declined (e.g. panic screen).
 */
static inline int mtk_sys_halt_restart(const MtkResetCtx *ctx, unsigned int type) {
    if (!ctx) return -1;
    switch (type) {
    case MTK_PE_HALT_CPU:
    case MTK_PE_UPS_DELAY_HALT_CPU:
        if (ctx->smc) {
            (void)ctx->smc(MTK_PSCI_SYSTEM_OFF, 0u, 0u, 0u);
            return 0;
        }
        return -1;
    case MTK_PE_RESTART_CPU:
        if (ctx->toprgu_present && ctx->toprgu) {
            (void)mtk_sys_set_reboot_mode(ctx->toprgu, MTK_REBOOT_MODE_NORMAL);
        }
        if (ctx->smc) {
            (void)ctx->smc(MTK_PSCI_SYSTEM_RESET, 0u, 0u, 0u);
        }
        if (ctx->toprgu_present && ctx->toprgu) {
            (void)mtk_sys_toprgu_sw_reset(ctx->toprgu);
        }
        return 0;
    case MTK_PE_PANIC_RESTART_CPU:
    case MTK_PE_PANIC_RESTART_NO_CALLOUT:
        if (!ctx->allow_panic_reset) {
            return -1;
        }
        if (ctx->smc) {
            (void)ctx->smc(MTK_PSCI_SYSTEM_RESET, 0u, 0u, 0u);
        }
        if (ctx->toprgu_present && ctx->toprgu) {
            (void)mtk_sys_toprgu_sw_reset(ctx->toprgu);
        }
        return 0;
    default:
        return -1;
    }
}

/* ---- 2. MT6789 LVTS Thermal Controller ---- */
typedef struct {
    uint16_t ctrl_offset;
    uint8_t  sensor_mask;
    uint8_t  count_rc_offset;
    uint8_t  cal_offsets[MTK_LVTS_SENSOR_MAX_PER_CTRL][2];
    uint8_t  sensor_ids[MTK_LVTS_SENSOR_MAX_PER_CTRL];
} MtkLvtsCtrlSpec;

static inline const MtkLvtsCtrlSpec *mtk_lvts_ctrl_specs(void) {
    static const MtkLvtsCtrlSpec kSpecs[MTK_LVTS_CTRL_COUNT] = {
        { 0x000u, 0x0Fu, 32u, { { 4u, 5u }, { 6u, 7u }, { 8u, 9u }, { 10u, 11u } }, { 0u, 1u, 2u, 3u } },
        { 0x100u, 0x0Fu, 36u, { { 12u, 13u }, { 14u, 15u }, { 16u, 17u }, { 18u, 19u } }, { 4u, 5u, 6u, 7u } },
        { 0x200u, 0x0Fu, 40u, { { 20u, 21u }, { 22u, 23u }, { 24u, 25u }, { 26u, 27u } }, { 8u, 9u, 10u, 11u } },
        { 0x300u, 0x01u, 44u, { { 28u, 29u }, { 0u, 0u }, { 0u, 0u }, { 0u, 0u } }, { 12u, 0xFFu, 0xFFu, 0xFFu } },
    };
    return kSpecs;
}

typedef struct {
    volatile uint8_t *lvts;
    volatile uint8_t *efuse;
    volatile uint8_t *infracfg;
    MtkSysDelayUsFn   delay_us;

    int32_t  golden_temp;
    int32_t  golden_temp_offset;
    uint32_t calib[MTK_LVTS_CTRL_COUNT][MTK_LVTS_SENSOR_MAX_PER_CTRL];
    uint32_t count_rc[MTK_LVTS_CTRL_COUNT];
    uint8_t  ctrl_online_mask;
    uint8_t  initialized;
} MtkLvtsState;

static inline int32_t mtk_lvts_raw_to_temp_mc(uint32_t raw_msr, int32_t golden_temp_offset) {
    const int64_t raw = (int64_t)(raw_msr & 0xFFFFu);
    const int64_t scaled = (raw * (int64_t)MTK_LVTS_COEFF_A) >> 14;
    return (int32_t)(scaled + (int64_t)golden_temp_offset);
}

static inline bool mtk_lvts_decode_efuse(MtkLvtsState *st, const uint8_t *efuse_bytes, size_t len) {
    if (!st || !efuse_bytes || len < MTK_EFUSE_LVTS_LEN) return false;

    const uint32_t word0 = (uint32_t)efuse_bytes[0] |
                           ((uint32_t)efuse_bytes[1] << 8) |
                           ((uint32_t)efuse_bytes[2] << 16) |
                           ((uint32_t)efuse_bytes[3] << 24);
    const uint32_t gt_raw = (word0 >> 24) & 0xFFu;
    int32_t gt = MTK_LVTS_GOLDEN_TEMP_DEFAULT;
    if (gt_raw > 0u && gt_raw < (uint32_t)MTK_LVTS_GOLDEN_TEMP_MAX) {
        gt = (int32_t)gt_raw;
    }
    st->golden_temp = gt;
    st->golden_temp_offset = gt * 500 + MTK_LVTS_COEFF_B;

    const MtkLvtsCtrlSpec *specs = mtk_lvts_ctrl_specs();
    for (uint32_t c = 0u; c < MTK_LVTS_CTRL_COUNT; ++c) {
        for (uint32_t s = 0u; s < MTK_LVTS_SENSOR_MAX_PER_CTRL; ++s) {
            if ((specs[c].sensor_mask & (1u << s)) == 0u) {
                st->calib[c][s] = 0u;
                continue;
            }
            const uint8_t o0 = specs[c].cal_offsets[s][0];
            const uint8_t o1 = specs[c].cal_offsets[s][1];
            uint32_t cal = 0u;
            if (gt_raw != 0u) {
                cal = (uint32_t)efuse_bytes[o0] | ((uint32_t)efuse_bytes[o1] << 8);
            }
            st->calib[c][s] = (cal != 0u) ? cal : MTK_LVTS_DEF_CALIBRATION;
        }
        const uint8_t rco = specs[c].count_rc_offset;
        uint32_t rc = 0u;
        if (gt_raw != 0u && (size_t)rco + 2u < len) {
            rc = (uint32_t)efuse_bytes[rco] |
                 ((uint32_t)efuse_bytes[rco + 1u] << 8) |
                 ((uint32_t)efuse_bytes[rco + 2u] << 16);
        }
        st->count_rc[c] = (rc != 0u) ? rc : MTK_LVTS_DEF_COUNT_RC;
    }
    return true;
}

static inline void mtk_lvts_write_cmds(volatile uint8_t *ctrl_base,
                                       const uint32_t *cmds,
                                       size_t count,
                                       MtkSysDelayUsFn delay_us) {
    for (size_t i = 0u; i < count; ++i) {
        mtk_sys_write32(ctrl_base, MTK_LVTS_CONFIG_OFF, cmds[i]);
        if (delay_us) delay_us(2u);
    }
}

static inline void mtk_lvts_write_device(volatile uint8_t *ctrl_base,
                                         uint32_t cmd,
                                         MtkSysDelayUsFn delay_us) {
    mtk_sys_write32(ctrl_base, MTK_LVTS_CONFIG_OFF, cmd);
    if (delay_us) delay_us(5u);
    for (uint32_t tries = 0u; tries < 100u; ++tries) {
        const uint32_t v = mtk_sys_read32(ctrl_base, MTK_LVTS_CONFIG_OFF);
        if (v == 0xFFFFFFFFu || (v & MTK_LVTS_CONFIG_ACCESS_BUSY) == 0u) break;
        if (delay_us) delay_us(2u);
    }
}

static inline uint32_t mtk_lvts_read_device_reg0(volatile uint8_t *ctrl_base,
                                                 MtkSysDelayUsFn delay_us) {
    mtk_sys_write32(ctrl_base, MTK_LVTS_CONFIG_OFF, MTK_LVTS_CMD_READ_REG0);
    for (uint32_t tries = 0u; tries < 100u; ++tries) {
        const uint32_t v = mtk_sys_read32(ctrl_base, MTK_LVTS_CONFIG_OFF);
        if (v == 0xFFFFFFFFu || (v & MTK_LVTS_CONFIG_ACCESS_BUSY) == 0u) break;
        if (delay_us) delay_us(2u);
    }
    return mtk_sys_read32(ctrl_base, MTK_LVTS_RDATA0_OFF);
}

static inline uint32_t mtk_lvts_apply_rck(uint32_t cal, uint32_t count_rc, uint32_t rc_data) {
    uint32_t count_rc_now = count_rc;
    if (rc_data != 0u) {
        const uint32_t hi = (rc_data > count_rc) ? rc_data : count_rc;
        const uint32_t lo = (rc_data < count_rc) ? rc_data : count_rc;
        if ((uint64_t)hi * 1000ULL <= (uint64_t)lo * (uint64_t)MTK_LVTS_COUNT_RC_DELTA_MAX) {
            count_rc_now = rc_data;
        }
    }
    return (uint32_t)(((uint64_t)count_rc_now * (uint64_t)cal) >> 14);
}

/*
 * Full MT6789 LVTS bring-up (mirrors drivers/thermal/mediatek/lvts_thermal.c).
 * Safe on QEMU: checks LVTS/eFuse/infracfg for 0xFFFFFFFF BEFORE any write.
 */
static inline bool mtk_lvts_init(MtkLvtsState *st) {
    static const uint32_t kConnCmds[2] = { 0xC103FFFFu, 0xC502FC55u };
    static const uint32_t kInitCmds[8] = {
        0xC1030300u, 0xC1030420u, 0xC1030500u, 0xC10307A6u,
        0xC1030CFCu, 0xC1030A8Cu, 0xC103098Du, 0xC10308F1u
    };
    if (!st || !st->lvts || !st->efuse || !st->infracfg) return false;

    /* Dead-bus / QEMU guard: reject both 0xFFFFFFFF and all-zero VIRT_PCIE_MMIO before writing. */
    const uint32_t infSta = mtk_sys_read32(st->infracfg, MTK_IFRAO0_CG_STA_OFF);
    const uint32_t lvtsId0 = mtk_sys_read32(st->lvts, MTK_LVTS_ID_OFF);
    const uint32_t efuseW0 = mtk_sys_read32(st->efuse, MTK_EFUSE_LVTS_OFF);
    if (infSta == 0xFFFFFFFFu || lvtsId0 == 0xFFFFFFFFu || efuseW0 == 0xFFFFFFFFu ||
        (infSta == 0u && lvtsId0 == 0u && efuseW0 == 0u)) {
        st->initialized = 0u;
        st->ctrl_online_mask = 0u;
        return false;
    }

    uint8_t efuse_bytes[MTK_EFUSE_LVTS_LEN];
    for (uint32_t off = 0u; off < MTK_EFUSE_LVTS_LEN; off += 4u) {
        const uint32_t w = mtk_sys_read32(st->efuse, MTK_EFUSE_LVTS_OFF + off);
        efuse_bytes[off + 0u] = (uint8_t)(w & 0xFFu);
        efuse_bytes[off + 1u] = (uint8_t)((w >> 8) & 0xFFu);
        efuse_bytes[off + 2u] = (uint8_t)((w >> 16) & 0xFFu);
        efuse_bytes[off + 3u] = (uint8_t)((w >> 24) & 0xFFu);
    }
    if (!mtk_lvts_decode_efuse(st, efuse_bytes, sizeof(efuse_bytes))) {
        return false;
    }

    /* Ungate CLK_IFRAO_THERM and pulse LVTS_AP_SWRST. */
    mtk_sys_write32(st->infracfg, MTK_IFRAO0_CG_CLR_OFF, MTK_IFRAO0_THERM_BIT);
    mtk_sys_write32(st->infracfg, MTK_INFRA_RST0_SET_OFF, MTK_INFRA_RST0_LVTS_AP_BIT);
    if (st->delay_us) st->delay_us(10u);
    mtk_sys_write32(st->infracfg, MTK_INFRA_RST0_CLR_OFF, MTK_INFRA_RST0_LVTS_AP_BIT);
    if (st->delay_us) st->delay_us(10u);

    const MtkLvtsCtrlSpec *specs = mtk_lvts_ctrl_specs();
    uint8_t online = 0u;
    for (uint32_t c = 0u; c < MTK_LVTS_CTRL_COUNT; ++c) {
        volatile uint8_t *cb = st->lvts + specs[c].ctrl_offset;
        mtk_sys_write32(cb, MTK_LVTS_CLKEN_OFF, 1u);
        mtk_lvts_write_cmds(cb, kConnCmds, 2u, st->delay_us);
        const uint32_t id = mtk_sys_read32(cb, MTK_LVTS_ID_OFF);
        if (id == 0xFFFFFFFFu || (id & MTK_LVTS_ID_VALID_BIT) == 0u) {
            continue;
        }
        mtk_lvts_write_cmds(cb, kInitCmds, 8u, st->delay_us);

        /* Dynamic RCK calibration per valid sensing point */
        mtk_lvts_write_device(cb, MTK_LVTS_CMD_MANUAL_RCK_V5, st->delay_us);
        for (uint32_t s = 0u; s < MTK_LVTS_SENSOR_MAX_PER_CTRL; ++s) {
            if ((specs[c].sensor_mask & (1u << s)) == 0u) continue;
            mtk_lvts_write_device(cb, MTK_LVTS_CMD_SELECT_RCK(s), st->delay_us);
            mtk_lvts_write_device(cb, MTK_LVTS_CMD_SINGLE_MODE_V5, st->delay_us);
            mtk_lvts_write_device(cb, MTK_LVTS_CMD_COUNT_WIN_20US_HI, st->delay_us);
            mtk_lvts_write_device(cb, MTK_LVTS_CMD_COUNT_WIN_20US_LO, st->delay_us);
            mtk_lvts_write_device(cb, MTK_LVTS_CMD_KICK_OFF_RCK, st->delay_us);
            if (st->delay_us) st->delay_us(50u);
            for (uint32_t tries = 0u; tries < 100u; ++tries) {
                const uint32_t v = mtk_sys_read32(cb, MTK_LVTS_CONFIG_OFF);
                if (v == 0xFFFFFFFFu || (v & MTK_LVTS_CONFIG_SENSING_BUSY) == 0u) break;
                if (st->delay_us) st->delay_us(2u);
            }
            const uint32_t rc_data = mtk_lvts_read_device_reg0(cb, st->delay_us) & 0x00FFFFFFu;
            if (st->delay_us) st->delay_us(5u);
            st->calib[c][s] = mtk_lvts_apply_rck(st->calib[c][s], st->count_rc[c], rc_data);
        }
        mtk_lvts_write_device(cb, MTK_LVTS_CMD_SENSOR_NO_RCK, st->delay_us);
        mtk_lvts_write_device(cb, MTK_LVTS_CMD_LP_SINGLE_MODE, st->delay_us);

        /* Program EDATA00..03 */
        for (uint32_t s = 0u; s < MTK_LVTS_SENSOR_MAX_PER_CTRL; ++s) {
            mtk_sys_write32(cb, MTK_LVTS_EDATA00_OFF + s * 4u, st->calib[c][s]);
        }

        /* Configure filtered sensing mode (MONINT=0 -> polled, no IRQ storm) */
        mtk_sys_write32(cb, MTK_LVTS_TSSEL_OFF, MTK_LVTS_TSSEL_CONF);
        mtk_sys_write32(cb, MTK_LVTS_CALSCALE_OFF, MTK_LVTS_CALSCALE_CONF);
        mtk_sys_write32(cb, MTK_LVTS_MSRCTL0_OFF, 0u);
        mtk_sys_write32(cb, MTK_LVTS_MONCTL1_OFF, 0u);
        mtk_sys_write32(cb, MTK_LVTS_MONCTL2_OFF, 0u);
        mtk_sys_write32(cb, MTK_LVTS_MONINT_OFF, 0u);
        mtk_sys_write32(cb, MTK_LVTS_MONCTL0_OFF, (uint32_t)specs[c].sensor_mask | (1u << 9));
        online |= (uint8_t)(1u << c);
    }

    if (online != 0u && st->delay_us) {
        st->delay_us(2000u); /* MT6789 start_settle_us */
    }
    st->ctrl_online_mask = online;
    st->initialized = (online != 0u) ? 1u : 0u;
    return st->initialized != 0u;
}

typedef struct {
    int32_t  temps_mc[MTK_LVTS_TOTAL_SENSORS];
    int32_t  max_temp_mc;
    uint32_t valid_mask;
} MtkLvtsSnapshot;

static inline uint32_t mtk_lvts_sample_all(const MtkLvtsState *st, MtkLvtsSnapshot *out) {
    if (!out) return 0u;
    out->max_temp_mc = MTK_LVTS_TEMP_INVALID;
    out->valid_mask = 0u;
    for (uint32_t i = 0u; i < MTK_LVTS_TOTAL_SENSORS; ++i) {
        out->temps_mc[i] = MTK_LVTS_TEMP_INVALID;
    }
    if (!st || !st->initialized || !st->lvts) return 0u;

    const MtkLvtsCtrlSpec *specs = mtk_lvts_ctrl_specs();
    uint32_t count = 0u;
    for (uint32_t c = 0u; c < MTK_LVTS_CTRL_COUNT; ++c) {
        if ((st->ctrl_online_mask & (1u << c)) == 0u) continue;
        volatile uint8_t *cb = st->lvts + specs[c].ctrl_offset;
        for (uint32_t s = 0u; s < MTK_LVTS_SENSOR_MAX_PER_CTRL; ++s) {
            if ((specs[c].sensor_mask & (1u << s)) == 0u) continue;
            const uint8_t sid = specs[c].sensor_ids[s];
            if (sid >= MTK_LVTS_TOTAL_SENSORS) continue;
            const uint32_t raw = mtk_sys_read32(cb, MTK_LVTS_MSR0_OFF + s * 4u);
            if (raw == 0u || raw == 0xFFFFFFFFu) continue; /* skip_zero_msr */
            const int32_t mc = mtk_lvts_raw_to_temp_mc(raw, st->golden_temp_offset);
            if (mc < -40000 || mc > 150000) continue;
            out->temps_mc[sid] = mc;
            out->valid_mask |= (1u << sid);
            if (out->max_temp_mc == MTK_LVTS_TEMP_INVALID || mc > out->max_temp_mc) {
                out->max_temp_mc = mc;
            }
            ++count;
        }
    }
    return count;
}

/* ---- 3. MT6789 mtk-cpufreq-hw (LITTLE 0x0011BC10, BIG 0x0011BD30) ---- */
typedef struct {
    uint32_t freq_khz[MTK_CPUFREQ_LUT_MAX];
    uint32_t nr_opp;
    uint32_t cur_opp;
    uint32_t cur_khz;
    uint8_t  hw_enabled;
    uint8_t  present;
} MtkCpuFreqDomainState;

static inline bool mtk_cpufreq_domain_probe(volatile uint8_t *dom_base,
                                            MtkCpuFreqDomainState *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!dom_base) return false;

    const uint32_t en = mtk_sys_read32(dom_base, MTK_CPUFREQ_REG_ENABLE);
    const uint32_t lut0 = mtk_sys_read32(dom_base, MTK_CPUFREQ_REG_LUT_TABLE);
    if (en == 0xFFFFFFFFu || lut0 == 0xFFFFFFFFu) {
        return false;
    }

    uint32_t prev_khz = 0u;
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < MTK_CPUFREQ_LUT_MAX; ++i) {
        const uint32_t entry = mtk_sys_read32(dom_base, MTK_CPUFREQ_REG_LUT_TABLE + i * 4u);
        if (entry == 0xFFFFFFFFu) break;
        const uint32_t khz = (entry & MTK_CPUFREQ_LUT_FREQ_MASK) * 1000u;
        if (khz == 0u || khz == prev_khz) break;
        out->freq_khz[n++] = khz;
        prev_khz = khz;
    }
    if (n == 0u) return false;

    out->nr_opp = n;
    out->hw_enabled = (uint8_t)(en & 1u);
    uint32_t idx = mtk_sys_read32(dom_base, MTK_CPUFREQ_REG_PERF_STATE);
    if (idx >= n) idx = n - 1u;
    out->cur_opp = idx;
    out->cur_khz = out->freq_khz[idx];
    out->present = 1u;
    return true;
}

static inline uint32_t mtk_cpufreq_read_cur_khz(volatile uint8_t *dom_base,
                                                MtkCpuFreqDomainState *st) {
    if (!dom_base || !st || !st->present || st->nr_opp == 0u) return 0u;
    uint32_t idx = mtk_sys_read32(dom_base, MTK_CPUFREQ_REG_PERF_STATE);
    if (idx == 0xFFFFFFFFu) return 0u;
    if (idx >= st->nr_opp) idx = st->nr_opp - 1u;
    st->cur_opp = idx;
    st->cur_khz = st->freq_khz[idx];
    return st->cur_khz;
}

static inline bool mtk_cpufreq_set_opp(volatile uint8_t *dom_base,
                                       MtkCpuFreqDomainState *st,
                                       uint32_t target_idx) {
    if (!dom_base || !st || !st->present || target_idx >= st->nr_opp) return false;
    if (!st->hw_enabled) return false;
    mtk_sys_write32(dom_base, MTK_CPUFREQ_REG_PERF_STATE, target_idx);
    st->cur_opp = target_idx;
    st->cur_khz = st->freq_khz[target_idx];
    return true;
}

static inline bool mtk_thermal_throttle_step(int32_t max_temp_mc, bool currently_throttled) {
    if (max_temp_mc == MTK_LVTS_TEMP_INVALID) return currently_throttled;
    if (!currently_throttled && max_temp_mc >= MTK_THERMAL_THROTTLE_HIGH_MC) return true;
    if (currently_throttled && max_temp_mc <= MTK_THERMAL_THROTTLE_LOW_MC) return false;
    return currently_throttled;
}

/* ---- 4. MT6358 / MT6366 ERM Vibrator LDO ---- */
static inline uint16_t mtk_vibr_mv_to_selector(uint32_t mv) {
    /* vibr_selectors[] = { 0, 1, 2, 4, 5, 9, 11, 13 } for {1200..3300} mV */
    static const uint16_t kMv[8]  = { 1200u, 1300u, 1500u, 1800u, 2000u, 2800u, 3000u, 3300u };
    static const uint16_t kSel[8] = { 0u, 1u, 2u, 4u, 5u, 9u, 11u, 13u };
    uint16_t best = kSel[6]; /* 3000 mV default */
    for (uint32_t i = 0u; i < 8u; ++i) {
        if (mv <= kMv[i]) {
            best = kSel[i];
            break;
        }
        best = kSel[i];
    }
    return best;
}

static inline uint32_t mtk_vibr_clamp_duration_ms(uint32_t duration_ms) {
    if (duration_ms == 0u) return 0u;
    if (duration_ms < MTK_VIBR_MIN_PULSE_MS) return MTK_VIBR_MIN_PULSE_MS;
    if (duration_ms > MTK_VIBR_MAX_PULSE_MS) return MTK_VIBR_MAX_PULSE_MS;
    return duration_ms;
}

static inline bool mtk_vibr_set_enabled(MtkSysPwrapRead16Fn rd,
                                        MtkSysPwrapWrite16Fn wr,
                                        bool enable,
                                        uint32_t mv) {
    if (!rd || !wr) return false;
    if (enable) {
        uint16_t ana = 0u;
        if (!rd(MTK_PMIC_VIBR_ANA_CON0, &ana)) return false;
        const uint16_t sel = mtk_vibr_mv_to_selector(mv);
        ana = (uint16_t)(((uint32_t)ana & ~MTK_PMIC_VIBR_VOSEL_MASK) |
                         (((uint32_t)sel << MTK_PMIC_VIBR_VOSEL_SHIFT) & MTK_PMIC_VIBR_VOSEL_MASK));
        if (!wr(MTK_PMIC_VIBR_ANA_CON0, ana)) return false;
    }
    uint16_t con0 = 0u;
    if (!rd(MTK_PMIC_LDO_VIBR_CON0, &con0)) return false;
    if (enable) {
        con0 |= MTK_PMIC_LDO_VIBR_EN_BIT;
    } else {
        con0 &= (uint16_t)~MTK_PMIC_LDO_VIBR_EN_BIT;
    }
    return wr(MTK_PMIC_LDO_VIBR_CON0, con0);
}

/* ---- 5. Persistent Multi-Bank CHRP NVRAM Store + IEEE 802.3 CRC-32 ---- */
static inline uint32_t mtk_nvram_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (uint32_t b = 0u; b < 8u; ++b) {
            const uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

typedef struct {
    uint32_t magic0;
    uint32_t magic1;
    uint32_t version;
    uint32_t bank_size;
    uint32_t bank_count;
    uint32_t active_bank;
    uint32_t payload_crc32;
    uint32_t header_crc32;
} MtkNvramFileHeader;

typedef struct {
    uint8_t *storage; /* bank_count * bank_size bytes */
    uint32_t bank_size;
    uint32_t bank_count;
    uint32_t selected_bank;
} MtkNvramStore;

static inline bool mtk_nvram_store_init(MtkNvramStore *st,
                                        uint8_t *backing_buf,
                                        uint32_t bank_size,
                                        uint32_t bank_count,
                                        uint32_t initial_bank) {
    if (!st || !backing_buf) return false;
    if (bank_size < MTK_NVRAM_MIN_BANK_SIZE || bank_size > MTK_NVRAM_MAX_BANK_SIZE) return false;
    if (bank_count == 0u || bank_count > MTK_NVRAM_MAX_BANK_COUNT) return false;
    if (initial_bank >= bank_count) initial_bank = 0u;
    st->storage = backing_buf;
    st->bank_size = bank_size;
    st->bank_count = bank_count;
    st->selected_bank = initial_bank;
    memset(backing_buf, 0, (size_t)bank_size * (size_t)bank_count);
    return true;
}

static inline bool mtk_nvram_store_select(MtkNvramStore *st, uint32_t bank) {
    if (!st || !st->storage || bank >= st->bank_count) return false;
    st->selected_bank = bank;
    return true;
}

static inline bool mtk_nvram_store_erase_bank(MtkNvramStore *st) {
    if (!st || !st->storage || st->selected_bank >= st->bank_count) return false;
    memset(st->storage + (size_t)st->selected_bank * (size_t)st->bank_size, 0, st->bank_size);
    return true;
}

static inline bool mtk_nvram_store_read(const MtkNvramStore *st,
                                        size_t offset,
                                        uint8_t *out,
                                        size_t length) {
    if (!st || !st->storage || !out || st->selected_bank >= st->bank_count) return false;
    if (offset > st->bank_size || length > (size_t)st->bank_size - offset) return false;
    if (length > 0u) {
        memcpy(out, st->storage + (size_t)st->selected_bank * (size_t)st->bank_size + offset, length);
    }
    return true;
}

static inline bool mtk_nvram_store_write(MtkNvramStore *st,
                                         size_t offset,
                                         const uint8_t *in,
                                         size_t length) {
    if (!st || !st->storage || !in || st->selected_bank >= st->bank_count) return false;
    if (offset > st->bank_size || length > (size_t)st->bank_size - offset) return false;
    if (length > 0u) {
        memcpy(st->storage + (size_t)st->selected_bank * (size_t)st->bank_size + offset, in, length);
    }
    return true;
}

static inline size_t mtk_nvram_file_total_bytes(const MtkNvramStore *st) {
    if (!st) return 0u;
    return sizeof(MtkNvramFileHeader) + (size_t)st->bank_size * (size_t)st->bank_count;
}

static inline bool mtk_nvram_encode_file(const MtkNvramStore *st,
                                         uint8_t *out_buf,
                                         size_t out_cap,
                                         size_t *out_len) {
    if (!st || !st->storage || !out_buf || !out_len) return false;
    const size_t payload_len = (size_t)st->bank_size * (size_t)st->bank_count;
    const size_t total = sizeof(MtkNvramFileHeader) + payload_len;
    if (out_cap < total) return false;

    MtkNvramFileHeader hdr;
    hdr.magic0 = MTK_NVRAM_MAGIC_0;
    hdr.magic1 = MTK_NVRAM_MAGIC_1;
    hdr.version = MTK_NVRAM_VERSION;
    hdr.bank_size = st->bank_size;
    hdr.bank_count = st->bank_count;
    hdr.active_bank = st->selected_bank;
    hdr.payload_crc32 = mtk_nvram_crc32(st->storage, payload_len);
    hdr.header_crc32 = 0u;
    hdr.header_crc32 = mtk_nvram_crc32((const uint8_t *)&hdr, sizeof(hdr) - sizeof(uint32_t));

    memcpy(out_buf, &hdr, sizeof(hdr));
    memcpy(out_buf + sizeof(hdr), st->storage, payload_len);
    *out_len = total;
    return true;
}

static inline bool mtk_nvram_decode_file(MtkNvramStore *st,
                                         const uint8_t *in_buf,
                                         size_t in_len) {
    if (!st || !st->storage || !in_buf || in_len < sizeof(MtkNvramFileHeader)) return false;
    MtkNvramFileHeader hdr;
    memcpy(&hdr, in_buf, sizeof(hdr));
    if (hdr.magic0 != MTK_NVRAM_MAGIC_0 || hdr.magic1 != MTK_NVRAM_MAGIC_1 ||
        hdr.version != MTK_NVRAM_VERSION) {
        return false;
    }
    const uint32_t expect_hcrc = mtk_nvram_crc32((const uint8_t *)&hdr, sizeof(hdr) - sizeof(uint32_t));
    if (hdr.header_crc32 != expect_hcrc) return false;
    if (hdr.bank_size != st->bank_size || hdr.bank_count != st->bank_count) return false;
    if (hdr.active_bank >= st->bank_count) return false;

    const size_t payload_len = (size_t)st->bank_size * (size_t)st->bank_count;
    if (in_len != sizeof(MtkNvramFileHeader) + payload_len) return false;
    const uint8_t *payload = in_buf + sizeof(MtkNvramFileHeader);
    if (mtk_nvram_crc32(payload, payload_len) != hdr.payload_crc32) return false;

    memcpy(st->storage, payload, payload_len);
    st->selected_bank = hdr.active_bank;
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_MTK_SYSTEM_HW_H */
