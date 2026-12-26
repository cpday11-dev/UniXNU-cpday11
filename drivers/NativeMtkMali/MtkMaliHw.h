/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Coolpad CPDAY11 (MediaTek MT6789 / Helio G99) ARM Mali-G57 MC2
 * (Valhall Gen 1 JM, id 0x9093 r0p1 @ 0x13000000) bare-metal hardware
 * foundation header.
 *
 * Pure C11 / C++20 compatible, zero XNU dependencies, zero floating-point
 * arithmetic. All register addresses, bit definitions, power-domain sequences,
 * clock muxes, PMIC regulator couplings, ARMv8 64-bit LPAE MMU attributes, and
 * Valhall v9 JM WRITE_VALUE job descriptor encodings are verified directly
 * against nura/mtk_g99-mainline (Linux 7.4) and nura/repos/mali-panvk (v9.xml).
 */

#ifndef CPDAY11_MTK_MALI_HW_H
#define CPDAY11_MTK_MALI_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. MT6789 MMIO Regions & GICv3 Interrupts (mt6789.dtsi)
 * ============================================================================ */

enum MtkMaliRegion {
    MTK_MALI_REG_TOPCKGEN    = 0,  /* 0x10000000, 0x1000 */
    MTK_MALI_REG_INFRACFG_AO = 1,  /* 0x10001000, 0x1000 */
    MTK_MALI_REG_SPM         = 2,  /* 0x10006000, 0x1000 */
    MTK_MALI_REG_APMIXEDSYS  = 3,  /* 0x1000C000, 0x1000 */
    MTK_MALI_REG_MFGCFG      = 4,  /* 0x13FBF000, 0x1000 */
    MTK_MALI_REG_GPU         = 5,  /* 0x13000000, 0x4000 */
    MTK_MALI_REG_COUNT       = 6
};

#define MTK_MALI_TOPCKGEN_PHYS     UINT64_C(0x10000000)
#define MTK_MALI_TOPCKGEN_SIZE     UINT64_C(0x00001000)
#define MTK_MALI_INFRACFG_AO_PHYS  UINT64_C(0x10001000)
#define MTK_MALI_INFRACFG_AO_SIZE  UINT64_C(0x00001000)
#define MTK_MALI_SPM_PHYS          UINT64_C(0x10006000)
#define MTK_MALI_SPM_SIZE          UINT64_C(0x00001000)
#define MTK_MALI_APMIXEDSYS_PHYS   UINT64_C(0x1000C000)
#define MTK_MALI_APMIXEDSYS_SIZE   UINT64_C(0x00001000)
#define MTK_MALI_MFGCFG_PHYS       UINT64_C(0x13FBF000)
#define MTK_MALI_MFGCFG_SIZE       UINT64_C(0x00001000)
#define MTK_MALI_GPU_PHYS          UINT64_C(0x13000000)
#define MTK_MALI_GPU_SIZE          UINT64_C(0x00004000)

/* GICv3 SPIs (add 32 for GIC INTID). */
#define MTK_MALI_SPI_JOB           398u
#define MTK_MALI_SPI_MMU           397u
#define MTK_MALI_SPI_GPU           396u

/* ============================================================================
 * 2. MT6358 / MT6366 PMIC Coupled GPU Regulators (VSRAM_GPU & VGPU)
 *    Verified against mt6358-regulator.c, registers.h, cpday11.dts, and
 *    mtk-regulator-coupler.c (max_spread = 100 mV, VSRAM_GPU >= VGPU).
 * ============================================================================ */

#define MT6358_BUCK_VGPU_CON0           UINT16_C(0x1508)
#define MT6358_BUCK_VGPU_DBG0           UINT16_C(0x151E)
#define MT6358_BUCK_VGPU_DBG1           UINT16_C(0x1520)
#define MT6358_BUCK_VGPU_ELR0           UINT16_C(0x1526)

#define MT6358_LDO_VSRAM_GPU_CON0       UINT16_C(0x1BC8)
#define MT6358_LDO_VSRAM_GPU_DBG0       UINT16_C(0x1BE2)
#define MT6358_LDO_VSRAM_GPU_DBG1       UINT16_C(0x1BE4)
#define MT6358_LDO_VSRAM_CON3           UINT16_C(0x1BF4)

#define MT6358_REG_EN_BIT               UINT16_C(0x0001)
#define MT6358_REG_QI_BIT               UINT16_C(0x0001)
#define MT6358_REG_VSEL_MASK            UINT16_C(0x007F)
#define MT6358_VSRAM_DA_VSEL_SHIFT      8u

#define MT6358_GPU_MIN_UV               500000u
#define MT6358_GPU_MAX_UV               1293750u
#define MT6358_GPU_STEP_UV              6250u
#define MT6358_GPU_MAX_SPREAD_UV        100000u
#define MT6358_VGPU_SAFE_MIN_UV         675000u  /* OPP 390 MHz (sel = 28) */
#define MT6358_VSRAM_SAFE_MIN_UV        775000u  /* VGPU + 100 mV (sel = 44) */
#define MT6358_VGPU_RAMP_US             200u
#define MT6358_VSRAM_RAMP_US            240u

static inline uint16_t mtk_mali_uv_to_sel(uint32_t uv) {
    if (uv <= MT6358_GPU_MIN_UV) {
        return 0u;
    }
    if (uv >= MT6358_GPU_MAX_UV) {
        return MT6358_REG_VSEL_MASK;
    }
    return (uint16_t)((uv - MT6358_GPU_MIN_UV + MT6358_GPU_STEP_UV - 1u) /
                      MT6358_GPU_STEP_UV);
}

static inline uint32_t mtk_mali_sel_to_uv(uint16_t sel) {
    return MT6358_GPU_MIN_UV + ((uint32_t)(sel & MT6358_REG_VSEL_MASK) * MT6358_GPU_STEP_UV);
}

/* ============================================================================
 * 3. MT6789 SPM (0x10006000) MFG0..MFG3 & INFRACFG_AO (0x10001000) Bus-Prot
 *    Verified against mt6789-pm-domains.h & mtk-pm-domains.c.
 * ============================================================================ */

#define MTK_SPM_PWR_STATUS              0x016Cu
#define MTK_SPM_PWR_STATUS_2ND          0x0170u
#define MTK_SPM_MFG0_PWR_CON            0x0308u
#define MTK_SPM_MFG1_PWR_CON            0x030Cu
#define MTK_SPM_MFG2_PWR_CON            0x0310u
#define MTK_SPM_MFG3_PWR_CON            0x0314u

#define MTK_SPM_STA_MFG0                (UINT32_C(1) << 2)
#define MTK_SPM_STA_MFG1                (UINT32_C(1) << 3)
#define MTK_SPM_STA_MFG2                (UINT32_C(1) << 4)
#define MTK_SPM_STA_MFG3                (UINT32_C(1) << 5)

#define MTK_SPM_PWR_RST_B               (UINT32_C(1) << 0)
#define MTK_SPM_PWR_ISO                 (UINT32_C(1) << 1)
#define MTK_SPM_PWR_ON                  (UINT32_C(1) << 2)
#define MTK_SPM_PWR_ON_2ND              (UINT32_C(1) << 3)
#define MTK_SPM_PWR_CLK_DIS             (UINT32_C(1) << 4)
#define MTK_SPM_SRAM_PDN                (UINT32_C(1) << 8)
#define MTK_SPM_SRAM_PDN_ACK            (UINT32_C(1) << 12)

/* MFG1 4-stage INFRACFG_AO bus-prot descriptors (BUS_PROT_WR_IGN). */
typedef struct MtkMaliBusProt {
    uint32_t mask;
    uint32_t set_off;
    uint32_t clr_off;
    uint32_t sta_off;
} MtkMaliBusProt;

#define MTK_MALI_MFG1_BP_COUNT          4u

static inline void mtk_mali_get_mfg1_bus_prot(MtkMaliBusProt out[MTK_MALI_MFG1_BP_COUNT]) {
    out[0].mask = 0x00200000u; out[0].set_off = 0x2A8u; out[0].clr_off = 0x2ACu; out[0].sta_off = 0x258u;
    out[1].mask = 0x00000060u; out[1].set_off = 0x714u; out[1].clr_off = 0x718u; out[1].sta_off = 0x724u;
    out[2].mask = 0x00600000u; out[2].set_off = 0x2A0u; out[2].clr_off = 0x2A4u; out[2].sta_off = 0x228u;
    out[3].mask = 0x00000080u; out[3].set_off = 0x714u; out[3].clr_off = 0x718u; out[3].sta_off = 0x724u;
}

/* ============================================================================
 * 4. MT6789 Clocks: APMIXEDSYS (MFGPLL), TOPCKGEN (CLK_CFG_4), MFGCFG (BG3D)
 *    Verified against clk-mt6789-apmixed.c, clk-mt6789-topckgen.c,
 *    clk-mt6789-mfgcfg.c, and clk-pll.c.
 * ============================================================================ */

#define MTK_APMIXED_MAINPLL_CON0        0x0340u  /* PLL_AO presence canary */
#define MTK_APMIXED_MFGPLL_CON0         0x0268u  /* bit 0 = PLL_EN */
#define MTK_APMIXED_MFGPLL_CON1         0x026Cu  /* [21:0]=PCW, [26:24]=POSDIV, [31]=PCW_CHG */
#define MTK_APMIXED_MFGPLL_PWR_CON0     0x0274u  /* bit 0 = PWR_ON, bit 1 = ISO_EN */

#define MTK_PLL_CON0_EN                 (UINT32_C(1) << 0)
#define MTK_PLL_PWR_ON                  (UINT32_C(1) << 0)
#define MTK_PLL_ISO_EN                  (UINT32_C(1) << 1)
#define MTK_PLL_PCW_MASK                UINT32_C(0x003FFFFF)
#define MTK_PLL_POSDIV_SHIFT            24u
#define MTK_PLL_POSDIV_MASK             UINT32_C(0x07000000)
#define MTK_PLL_PCW_CHG                 (UINT32_C(1) << 31)

#define MTK_PLL_FIN_HZ                  UINT32_C(26000000)
#define MTK_PLL_FMIN_HZ                 UINT64_C(1500000000)
#define MTK_PLL_FMAX_HZ                 UINT64_C(3800000000)
#define MTK_PLL_PCW_FBITS               14u
#define MTK_MALI_SAFE_FREQ_HZ           UINT32_C(390000000)  /* Lowest OPP: 390 MHz */
#define MTK_MALI_SAFE_OPP_MHZ           390u
#define MTK_MALI_MAX_OPP_MHZ            1100u  /* Verified mt6789.dtsi opp-1100000000 @ 900 mV */

#define MTK_TOP_CLK_CFG_UPDATE          0x0004u
#define MTK_TOP_CLK_CFG_4               0x0050u
#define MTK_TOP_CLK_CFG_4_SET           0x0054u
#define MTK_TOP_CLK_CFG_4_CLR           0x0058u
#define MTK_TOP_MFG_REF_SEL_SHIFT       16u
#define MTK_TOP_MFG_REF_SEL_MASK        (UINT32_C(0x3) << 16)
#define MTK_TOP_MFG_REF_PDN_BIT         (UINT32_C(1) << 23)
#define MTK_TOP_MFG_REF_UPD_BIT         (UINT32_C(1) << 18)
#define MTK_TOP_MFG_PLL_SEL_BIT         (UINT32_C(1) << 18)  /* 0=mfg_ref_ck, 1=mfgpll_ck */

#define MTK_MFGCFG_CG_CON               0x0000u
#define MTK_MFGCFG_CG_SET               0x0004u
#define MTK_MFGCFG_CG_CLR               0x0008u
#define MTK_MFGCFG_CG_BG3D              (UINT32_C(1) << 0)
#define MTK_MFGCFG_ASYNC_CON            0x0020u
#define MTK_MFGCFG_ASYNC_CON_CG_MASK    UINT32_C(0x03C00000) /* bits 22..25 */
#define MTK_MFGCFG_ASYNC_CON_1          0x0024u
#define MTK_MFGCFG_ASYNC_CON_1_FAXI_EN  (UINT32_C(1) << 0)
#define MTK_MFGCFG_GLOBAL_CON           0x00B0u
#define MTK_MFGCFG_GLOBAL_FREE_RUN_CLR  UINT32_C(0x00000700) /* bits 8..10 */
#define MTK_MFGCFG_GLOBAL_PWR_CG_FREE   (UINT32_C(1) << 19)
#define MTK_MFGCFG_QCHANNEL_CON         0x00B4u
#define MTK_MFGCFG_QCHANNEL_ENABLE      (UINT32_C(1) << 4)
#define MTK_MFGCFG_I2M_PROT_CFG_00      0x0F60u
#define MTK_MFGCFG_I2M_GPM_ENABLE       (UINT32_C(1) << 0)

static inline void mtk_mali_calc_mfgpll(uint32_t target_hz,
                                        uint32_t *out_pcw,
                                        uint32_t *out_pd_idx,
                                        uint32_t *out_actual_hz) {
    uint64_t freq = target_hz;
    if (freq > MTK_PLL_FMAX_HZ) {
        freq = MTK_PLL_FMAX_HZ;
    }
    if (freq < (MTK_PLL_FMIN_HZ / 16u)) {
        freq = MTK_PLL_FMIN_HZ / 16u;
    }
    uint32_t pd_idx = 0u;
    for (pd_idx = 0u; pd_idx < 4u; ++pd_idx) {
        if ((freq << pd_idx) >= MTK_PLL_FMIN_HZ) {
            break;
        }
    }
    const uint64_t pcw64 = ((freq << pd_idx) << MTK_PLL_PCW_FBITS) / MTK_PLL_FIN_HZ;
    const uint32_t pcw = (uint32_t)(pcw64 & MTK_PLL_PCW_MASK);
    if (out_pcw) {
        *out_pcw = pcw;
    }
    if (out_pd_idx) {
        *out_pd_idx = pd_idx;
    }
    if (out_actual_hz) {
        const uint64_t vco = ((uint64_t)MTK_PLL_FIN_HZ * pcw) >> MTK_PLL_PCW_FBITS;
        *out_actual_hz = (uint32_t)(vco >> pd_idx);
    }
}

/* ============================================================================
 * 5. ARM Mali-G57 MC2 (Valhall Gen 1 JM, 0x9093 r0p1) GPU / MMU / JM Registers
 *    Verified against panfrost_regs.h, panfrost_gpu.c, panfrost_mmu.c,
 *    panfrost_job.c, and mali-panvk/src/panfrost/genxml/v9.xml.
 * ============================================================================ */

#define MALI_GPU_ID                     0x0000u
#define MALI_GPU_L2_FEATURES            0x0004u
#define MALI_GPU_CORE_FEATURES          0x0008u
#define MALI_GPU_TILER_FEATURES         0x000Cu
#define MALI_GPU_MEM_FEATURES           0x0010u
#define MALI_GPU_MMU_FEATURES           0x0014u
#define MALI_GPU_AS_PRESENT             0x0018u
#define MALI_GPU_JS_PRESENT             0x001Cu

#define MALI_GPU_INT_RAWSTAT            0x0020u
#define MALI_GPU_INT_CLEAR              0x0024u
#define MALI_GPU_INT_MASK               0x0028u
#define MALI_GPU_INT_STAT               0x002Cu
#define MALI_GPU_IRQ_FAULT              (UINT32_C(1) << 0)
#define MALI_GPU_IRQ_MULTIPLE_FAULT     (UINT32_C(1) << 7)
#define MALI_GPU_IRQ_RESET_COMPLETED    (UINT32_C(1) << 8)
#define MALI_GPU_IRQ_POWER_CHANGED      (UINT32_C(1) << 9)
#define MALI_GPU_IRQ_POWER_CHANGED_ALL  (UINT32_C(1) << 10)
#define MALI_GPU_IRQ_PRFCNT_DONE        (UINT32_C(1) << 16)
#define MALI_GPU_IRQ_CLEAN_CACHES_DONE  (UINT32_C(1) << 17)
#define MALI_GPU_IRQ_MASK_ALL           (MALI_GPU_IRQ_FAULT |             \
                                         MALI_GPU_IRQ_MULTIPLE_FAULT |    \
                                         MALI_GPU_IRQ_RESET_COMPLETED |   \
                                         MALI_GPU_IRQ_POWER_CHANGED |     \
                                         MALI_GPU_IRQ_POWER_CHANGED_ALL | \
                                         MALI_GPU_IRQ_PRFCNT_DONE |       \
                                         MALI_GPU_IRQ_CLEAN_CACHES_DONE)

#define MALI_GPU_CMD                    0x0030u
#define MALI_GPU_CMD_SOFT_RESET         0x01u
#define MALI_GPU_CMD_HARD_RESET         0x02u
#define MALI_GPU_CMD_CYCLE_COUNT_START  0x05u
#define MALI_GPU_CMD_CYCLE_COUNT_STOP   0x06u
#define MALI_GPU_CMD_CLEAN_CACHES       0x07u
#define MALI_GPU_CMD_CLEAN_INV_CACHES   0x08u

#define MALI_GPU_STATUS                 0x0034u
#define MALI_GPU_LATEST_FLUSH_ID        0x0038u
#define MALI_GPU_FAULT_STATUS           0x003Cu
#define MALI_GPU_FAULT_ADDRESS_LO       0x0040u
#define MALI_GPU_FAULT_ADDRESS_HI       0x0044u
#define MALI_GPU_AFBC_FEATURES          0x004Cu

#define MALI_GPU_CYCLE_COUNT_LO         0x0090u
#define MALI_GPU_CYCLE_COUNT_HI         0x0094u
#define MALI_GPU_TIMESTAMP_LO           0x0098u
#define MALI_GPU_TIMESTAMP_HI           0x009Cu

#define MALI_GPU_THREAD_MAX_THREADS     0x00A0u
#define MALI_GPU_THREAD_MAX_WG_SIZE     0x00A4u
#define MALI_GPU_THREAD_MAX_BARRIER     0x00A8u
#define MALI_GPU_THREAD_FEATURES        0x00ACu
#define MALI_GPU_JS_FEATURES(n)         (0x00C0u + ((n) * 4u))

#define MALI_GPU_SHADER_PRESENT_LO      0x0100u
#define MALI_GPU_SHADER_PRESENT_HI      0x0104u
#define MALI_GPU_TILER_PRESENT_LO       0x0110u
#define MALI_GPU_TILER_PRESENT_HI       0x0114u
#define MALI_GPU_L2_PRESENT_LO          0x0120u
#define MALI_GPU_L2_PRESENT_HI          0x0124u
#define MALI_GPU_STACK_PRESENT_LO       0x0E00u
#define MALI_GPU_STACK_PRESENT_HI       0x0E04u

#define MALI_SHADER_READY_LO            0x0140u
#define MALI_SHADER_READY_HI            0x0144u
#define MALI_TILER_READY_LO             0x0150u
#define MALI_TILER_READY_HI             0x0154u
#define MALI_L2_READY_LO                0x0160u
#define MALI_L2_READY_HI                0x0164u

#define MALI_SHADER_PWRON_LO            0x0180u
#define MALI_SHADER_PWRON_HI            0x0184u
#define MALI_TILER_PWRON_LO             0x0190u
#define MALI_TILER_PWRON_HI             0x0194u
#define MALI_L2_PWRON_LO                0x01A0u
#define MALI_L2_PWRON_HI                0x01A4u

#define MALI_SHADER_PWROFF_LO           0x01C0u
#define MALI_SHADER_PWROFF_HI           0x01C4u
#define MALI_TILER_PWROFF_LO            0x01D0u
#define MALI_TILER_PWROFF_HI            0x01D4u
#define MALI_L2_PWROFF_LO               0x01E0u
#define MALI_L2_PWROFF_HI               0x01E4u

#define MALI_SHADER_PWRTRANS_LO         0x0200u
#define MALI_SHADER_PWRTRANS_HI         0x0204u
#define MALI_TILER_PWRTRANS_LO          0x0210u
#define MALI_TILER_PWRTRANS_HI          0x0214u
#define MALI_L2_PWRTRANS_LO             0x0220u
#define MALI_L2_PWRTRANS_HI             0x0224u

#define MALI_GPU_COHERENCY_FEATURES     0x0300u
#define MALI_GPU_COHERENCY_ENABLE       0x0304u
#define MALI_COHERENCY_ACE_LITE         0u
#define MALI_COHERENCY_ACE              1u
#define MALI_COHERENCY_NONE             31u

#define MALI_GPU_JM_CONFIG              0x0F00u
#define MALI_GPU_SHADER_CONFIG          0x0F04u
#define MALI_GPU_TILER_CONFIG           0x0F08u
#define MALI_GPU_L2_MMU_CONFIG          0x0F0Cu

#define MALI_SC_VAR_ALGORITHM           (UINT32_C(1) << 29)  /* HW_ISSUE_TTRX_2968_TTRX_3162 */
#define MALI_JM_IDVS_GROUP_SIZE_DEFAULT (UINT32_C(0xF) << 16) /* HW_FEATURE_IDVS_GROUP_SIZE */

/* Mali-G57 Product IDs (panfrost_gpu.c:230-244). */
#define MALI_PRODUCT_ID_G57_STD         0x9001u
#define MALI_PRODUCT_ID_G57_MT8192      0x9003u
#define MALI_PRODUCT_ID_G57_MTK         0x9093u  /* CPDAY11 MT6789 Mali-G57 MC2 r0p1 */

/* Job Manager Control & Job Slots (JS0..JS2). */
#define MALI_JOB_INT_RAWSTAT            0x1000u
#define MALI_JOB_INT_CLEAR              0x1004u
#define MALI_JOB_INT_MASK               0x1008u
#define MALI_JOB_INT_STAT               0x100Cu
#define MALI_JOB_INT_JS_STATE           0x1010u

#define MALI_JOB_INT_DONE(j)            (UINT32_C(1) << (j))
#define MALI_JOB_INT_ERR(j)             (UINT32_C(1) << ((j) + 16u))
#define MALI_JOB_INT_JS_MASK(j)         (MALI_JOB_INT_DONE(j) | MALI_JOB_INT_ERR(j))

#define MALI_JS_BASE                    0x1800u
#define MALI_JS_STRIDE                  0x0080u
#define MALI_JS_HEAD_LO(n)              (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x00u)
#define MALI_JS_HEAD_HI(n)              (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x04u)
#define MALI_JS_TAIL_LO(n)              (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x08u)
#define MALI_JS_TAIL_HI(n)              (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x0Cu)
#define MALI_JS_AFFINITY_LO(n)          (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x10u)
#define MALI_JS_AFFINITY_HI(n)          (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x14u)
#define MALI_JS_CONFIG(n)               (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x18u)
#define MALI_JS_COMMAND(n)              (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x20u)
#define MALI_JS_STATUS(n)               (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x24u)
#define MALI_JS_HEAD_NEXT_LO(n)         (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x40u)
#define MALI_JS_HEAD_NEXT_HI(n)         (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x44u)
#define MALI_JS_AFFINITY_NEXT_LO(n)     (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x50u)
#define MALI_JS_AFFINITY_NEXT_HI(n)     (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x54u)
#define MALI_JS_CONFIG_NEXT(n)          (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x58u)
#define MALI_JS_COMMAND_NEXT(n)         (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x60u)
#define MALI_JS_FLUSH_ID_NEXT(n)        (MALI_JS_BASE + ((n) * MALI_JS_STRIDE) + 0x70u)

#define MALI_JS_CONFIG_START_FLUSH_CI   (UINT32_C(3) << 8)
#define MALI_JS_CONFIG_END_FLUSH_CI     (UINT32_C(3) << 12)
#define MALI_JS_CONFIG_THREAD_PRI(p)    ((uint32_t)(p) << 16)

#define MALI_JS_COMMAND_NOP             0x00u
#define MALI_JS_COMMAND_START           0x01u
#define MALI_JS_COMMAND_SOFT_STOP       0x02u
#define MALI_JS_COMMAND_HARD_STOP       0x03u

#define MALI_EXCEPTION_DONE             0x01u
#define MALI_EXCEPTION_STOPPED          0x03u
#define MALI_EXCEPTION_TERMINATED       0x04u
#define MALI_EXCEPTION_ACTIVE           0x08u
#define MALI_JS_STATUS_ACTIVE           MALI_EXCEPTION_ACTIVE

/* MMU Control & Address Spaces (AS0..AS7). */
#define MALI_MMU_INT_RAWSTAT            0x2000u
#define MALI_MMU_INT_CLEAR              0x2004u
#define MALI_MMU_INT_MASK               0x2008u
#define MALI_MMU_INT_STAT               0x200Cu

#define MALI_MMU_BASE                   0x2400u
#define MALI_MMU_AS(as)                 (MALI_MMU_BASE + ((as) << 6))
#define MALI_AS_TRANSTAB_LO(as)         (MALI_MMU_AS(as) + 0x00u)
#define MALI_AS_TRANSTAB_HI(as)         (MALI_MMU_AS(as) + 0x04u)
#define MALI_AS_MEMATTR_LO(as)          (MALI_MMU_AS(as) + 0x08u)
#define MALI_AS_MEMATTR_HI(as)          (MALI_MMU_AS(as) + 0x0Cu)
#define MALI_AS_LOCKADDR_LO(as)         (MALI_MMU_AS(as) + 0x10u)
#define MALI_AS_LOCKADDR_HI(as)         (MALI_MMU_AS(as) + 0x14u)
#define MALI_AS_COMMAND(as)             (MALI_MMU_AS(as) + 0x18u)
#define MALI_AS_FAULTSTATUS(as)         (MALI_MMU_AS(as) + 0x1Cu)
#define MALI_AS_FAULTADDRESS_LO(as)     (MALI_MMU_AS(as) + 0x20u)
#define MALI_AS_FAULTADDRESS_HI(as)     (MALI_MMU_AS(as) + 0x24u)
#define MALI_AS_STATUS(as)              (MALI_MMU_AS(as) + 0x28u)
#define MALI_AS_TRANSCFG_LO(as)         (MALI_MMU_AS(as) + 0x30u)
#define MALI_AS_TRANSCFG_HI(as)         (MALI_MMU_AS(as) + 0x34u)

#define MALI_AS_COMMAND_NOP             0x00u
#define MALI_AS_COMMAND_UPDATE          0x01u
#define MALI_AS_COMMAND_LOCK            0x02u
#define MALI_AS_COMMAND_UNLOCK          0x03u
#define MALI_AS_COMMAND_FLUSH_PT        0x04u
#define MALI_AS_COMMAND_FLUSH_MEM       0x05u

#define MALI_AS_STATUS_ACTIVE           UINT32_C(0x01)

#define MALI_AS_TRANSCFG_ADRMODE_UNMAPPED    UINT64_C(1)
#define MALI_AS_TRANSCFG_ADRMODE_AARCH64_4K  UINT64_C(6)
#define MALI_AS_TRANSCFG_INA_BITS(x)         ((uint64_t)(x) << 6)
#define MALI_AS_TRANSCFG_PTW_MEMATTR_WB      (UINT64_C(2) << 24)
#define MALI_AS_TRANSCFG_PTW_SH_OS           (UINT64_C(2) << 28)
#define MALI_AS_TRANSCFG_PTW_RA              (UINT64_C(1) << 30)

#define MALI_AS_MEMATTR_SH_MIDGARD_INNER     UINT8_C(0x00)
#define MALI_AS_MEMATTR_SH_CPU_INNER         UINT8_C(0x10)
#define MALI_AS_MEMATTR_INNER_OUTER_NC       UINT8_C(0x40)
#define MALI_AS_MEMATTR_INNER_OUTER_WB       UINT8_C(0x80)
#define MALI_AS_MEMATTR_INNER_ALLOC_EXPL(w, r) \
    ((uint8_t)((3u << 2) | ((w) ? 1u : 0u) | ((r) ? 2u : 0u)))

/* ============================================================================
 * 6. ARMv8 64-bit LPAE Stage-1 (4 KiB granule) GPU Page-Table Engine
 *    Verified against io-pgtable-arm.c (ARM_64_LPAE_S1) & panfrost_mmu.c.
 * ============================================================================ */

#define MALI_PAGE_SHIFT                 12u
#define MALI_PAGE_SIZE                  UINT64_C(4096)
#define MALI_PAGE_MASK                  (MALI_PAGE_SIZE - 1u)
#define MALI_LPAE_ENTRIES_PER_PAGE      512u
#define MALI_LPAE_MAX_POOL_PAGES        16u

#define MALI_PTE_TYPE_MASK              UINT64_C(0x3)
#define MALI_PTE_TYPE_TABLE             UINT64_C(0x3)
#define MALI_PTE_TYPE_PAGE              UINT64_C(0x3)
#define MALI_PTE_ADDR_MASK              UINT64_C(0x0000FFFFFFFFF000)
#define MALI_PTE_ATTRINDX_SHIFT         2u
#define MALI_PTE_AP_UNPRIV              (UINT64_C(1) << 6)
#define MALI_PTE_AP_RDONLY              (UINT64_C(1) << 7)
#define MALI_PTE_SH_OS                  (UINT64_C(2) << 8)
#define MALI_PTE_SH_IS                  (UINT64_C(3) << 8)
#define MALI_PTE_AF                     (UINT64_C(1) << 10)
#define MALI_PTE_NG                     (UINT64_C(1) << 11)
#define MALI_PTE_XN                     (UINT64_C(3) << 53)

#define MALI_MAIR_IDX_NC                0u
#define MALI_MAIR_IDX_WB                1u
#define MALI_MAIR_IDX_DEV               2u
#define MALI_MAIR_IDX_INC_OCACHE        3u

/* Exact io-pgtable-arm.c:1069 MAIR_EL1 layout: idx0=0x44, idx1=0xFF, idx2=0x04, idx3=0xF4. */
#define MALI_ARM64_MAIR_DEFAULT \
    ((UINT64_C(0x44) << 0) | (UINT64_C(0xFF) << 8) | \
     (UINT64_C(0x04) << 16) | (UINT64_C(0xF4) << 24))

#define MALI_MAP_READ                   (UINT32_C(1) << 0)
#define MALI_MAP_WRITE                  (UINT32_C(1) << 1)
#define MALI_MAP_CACHED                 (UINT32_C(1) << 2)
#define MALI_MAP_NOEXEC                 (UINT32_C(1) << 3)

typedef struct MtkMaliLpaeTable {
    uint64_t *pool_va;
    uint64_t  pool_pa;
    uint32_t  pool_pages;
    uint32_t  used_pages;
    uint32_t  va_bits;
    uint32_t  pa_bits;
    uint32_t  start_level;  /* 0 for 4-level (40..48b VA), 1 for 3-level (32..39b VA) */
} MtkMaliLpaeTable;

/* Exact mirror of panfrost_mmu.c:30-70 mair_to_memattr(). */
static inline uint64_t mtk_mali_mair_to_memattr(uint64_t mair, bool coherent) {
    uint64_t memattr = 0u;
    for (uint32_t i = 0u; i < 8u; ++i) {
        const uint8_t in_attr = (uint8_t)((mair >> (8u * i)) & 0xFFu);
        const uint8_t outer = (uint8_t)(in_attr >> 4);
        const uint8_t inner = (uint8_t)(in_attr & 0x0Fu);
        uint8_t out_attr;
        if ((outer & 3u) == 0u || (outer & 4u) == 0u || (inner & 4u) == 0u) {
            out_attr = (uint8_t)(MALI_AS_MEMATTR_INNER_OUTER_NC |
                                 MALI_AS_MEMATTR_SH_MIDGARD_INNER |
                                 MALI_AS_MEMATTR_INNER_ALLOC_EXPL(false, false));
        } else {
            out_attr = (uint8_t)(MALI_AS_MEMATTR_INNER_OUTER_WB |
                                 MALI_AS_MEMATTR_INNER_ALLOC_EXPL((inner & 1u) != 0u,
                                                                  (inner & 2u) != 0u) |
                                 (coherent ? MALI_AS_MEMATTR_SH_CPU_INNER
                                           : MALI_AS_MEMATTR_SH_MIDGARD_INNER));
        }
        memattr |= ((uint64_t)out_attr << (8u * i));
    }
    return memattr;
}

static inline uint32_t mtk_mali_lpae_level_shift(uint32_t level) {
    /* level 0 -> 39, level 1 -> 30, level 2 -> 21, level 3 -> 12. */
    return 12u + (3u - level) * 9u;
}

static inline bool mtk_mali_lpae_init(MtkMaliLpaeTable *pt,
                                      uint64_t *pool_va,
                                      uint64_t pool_pa,
                                      uint32_t pool_pages,
                                      uint32_t va_bits,
                                      uint32_t pa_bits) {
    if (!pt || !pool_va || pool_pages < 4u || (pool_pa & MALI_PAGE_MASK) != 0u) {
        return false;
    }
    if (va_bits < 32u) {
        va_bits = 32u;
    }
    if (va_bits > 48u) {
        va_bits = 48u;
    }
    if (pa_bits < 32u || pa_bits > 48u) {
        pa_bits = 40u;
    }
    memset(pool_va, 0, (size_t)pool_pages * (size_t)MALI_PAGE_SIZE);
    pt->pool_va = pool_va;
    pt->pool_pa = pool_pa;
    pt->pool_pages = pool_pages;
    pt->used_pages = 1u;  /* Page 0 is the root PGD table. */
    pt->va_bits = va_bits;
    pt->pa_bits = pa_bits;
    pt->start_level = (va_bits > 39u) ? 0u : 1u;
    return true;
}

static inline uint64_t *mtk_mali_lpae_page_va(const MtkMaliLpaeTable *pt, uint32_t page_idx) {
    return pt->pool_va + ((size_t)page_idx * MALI_LPAE_ENTRIES_PER_PAGE);
}

static inline uint64_t mtk_mali_lpae_page_pa(const MtkMaliLpaeTable *pt, uint32_t page_idx) {
    return pt->pool_pa + ((uint64_t)page_idx * MALI_PAGE_SIZE);
}

static inline uint64_t *mtk_mali_lpae_pa_to_va(const MtkMaliLpaeTable *pt, uint64_t pa) {
    if (pa < pt->pool_pa) {
        return NULL;
    }
    const uint64_t off = pa - pt->pool_pa;
    if ((off & MALI_PAGE_MASK) != 0u) {
        return NULL;
    }
    const uint64_t idx = off >> MALI_PAGE_SHIFT;
    if (idx >= pt->used_pages) {
        return NULL;
    }
    return mtk_mali_lpae_page_va(pt, (uint32_t)idx);
}

static inline bool mtk_mali_lpae_map_page(MtkMaliLpaeTable *pt,
                                          uint64_t iova,
                                          uint64_t phys,
                                          uint32_t flags) {
    if (!pt || !pt->pool_va || (iova & MALI_PAGE_MASK) != 0u || (phys & MALI_PAGE_MASK) != 0u) {
        return false;
    }
    if (pt->va_bits < 64u && (iova >> pt->va_bits) != 0u) {
        return false;
    }
    if (pt->pa_bits < 64u && (phys >> pt->pa_bits) != 0u) {
        return false;
    }

    uint64_t *table = mtk_mali_lpae_page_va(pt, 0u);
    for (uint32_t lvl = pt->start_level; lvl < 3u; ++lvl) {
        const uint32_t idx = (uint32_t)((iova >> mtk_mali_lpae_level_shift(lvl)) & 0x1FFu);
        uint64_t entry = table[idx];
        if ((entry & MALI_PTE_TYPE_MASK) == 0u) {
            if (pt->used_pages >= pt->pool_pages) {
                return false;
            }
            const uint32_t next_idx = pt->used_pages++;
            uint64_t *next_va = mtk_mali_lpae_page_va(pt, next_idx);
            memset(next_va, 0, (size_t)MALI_PAGE_SIZE);
            const uint64_t next_pa = mtk_mali_lpae_page_pa(pt, next_idx);
            entry = (next_pa & MALI_PTE_ADDR_MASK) | MALI_PTE_TYPE_TABLE;
            table[idx] = entry;
            table = next_va;
        } else {
            if ((entry & MALI_PTE_TYPE_MASK) != MALI_PTE_TYPE_TABLE) {
                return false;
            }
            table = mtk_mali_lpae_pa_to_va(pt, entry & MALI_PTE_ADDR_MASK);
            if (!table) {
                return false;
            }
        }
    }

    const uint32_t l3_idx = (uint32_t)((iova >> MALI_PAGE_SHIFT) & 0x1FFu);
    uint64_t pte = (phys & MALI_PTE_ADDR_MASK) | MALI_PTE_TYPE_PAGE |
                   MALI_PTE_AF | MALI_PTE_NG | MALI_PTE_AP_UNPRIV;
    if ((flags & MALI_MAP_WRITE) == 0u && (flags & MALI_MAP_READ) != 0u) {
        pte |= MALI_PTE_AP_RDONLY;
    }
    if ((flags & MALI_MAP_CACHED) != 0u) {
        pte |= ((uint64_t)MALI_MAIR_IDX_WB << MALI_PTE_ATTRINDX_SHIFT) | MALI_PTE_SH_IS;
    } else {
        pte |= ((uint64_t)MALI_MAIR_IDX_NC << MALI_PTE_ATTRINDX_SHIFT) | MALI_PTE_SH_OS;
    }
    if ((flags & MALI_MAP_NOEXEC) != 0u) {
        pte |= MALI_PTE_XN;
    }
    table[l3_idx] = pte;
    return true;
}

static inline bool mtk_mali_lpae_unmap_page(MtkMaliLpaeTable *pt, uint64_t iova) {
    if (!pt || !pt->pool_va || (iova & MALI_PAGE_MASK) != 0u) {
        return false;
    }
    if (pt->va_bits < 64u && (iova >> pt->va_bits) != 0u) {
        return false;
    }
    uint64_t *table = mtk_mali_lpae_page_va(pt, 0u);
    for (uint32_t lvl = pt->start_level; lvl < 3u; ++lvl) {
        const uint32_t idx = (uint32_t)((iova >> mtk_mali_lpae_level_shift(lvl)) & 0x1FFu);
        const uint64_t entry = table[idx];
        if ((entry & MALI_PTE_TYPE_MASK) != MALI_PTE_TYPE_TABLE) {
            return false;
        }
        table = mtk_mali_lpae_pa_to_va(pt, entry & MALI_PTE_ADDR_MASK);
        if (!table) {
            return false;
        }
    }
    const uint32_t l3_idx = (uint32_t)((iova >> MALI_PAGE_SHIFT) & 0x1FFu);
    if ((table[l3_idx] & MALI_PTE_TYPE_MASK) != MALI_PTE_TYPE_PAGE) {
        return false;
    }
    table[l3_idx] = 0u;
    return true;
}

static inline bool mtk_mali_lpae_walk(const MtkMaliLpaeTable *pt,
                                      uint64_t iova,
                                      uint64_t *out_phys,
                                      uint64_t *out_pte) {
    if (!pt || !pt->pool_va) {
        return false;
    }
    if (pt->va_bits < 64u && (iova >> pt->va_bits) != 0u) {
        return false;
    }
    const uint64_t *table = mtk_mali_lpae_page_va(pt, 0u);
    for (uint32_t lvl = pt->start_level; lvl < 3u; ++lvl) {
        const uint32_t idx = (uint32_t)((iova >> mtk_mali_lpae_level_shift(lvl)) & 0x1FFu);
        const uint64_t entry = table[idx];
        if ((entry & MALI_PTE_TYPE_MASK) != MALI_PTE_TYPE_TABLE) {
            return false;
        }
        table = mtk_mali_lpae_pa_to_va(pt, entry & MALI_PTE_ADDR_MASK);
        if (!table) {
            return false;
        }
    }
    const uint32_t l3_idx = (uint32_t)((iova >> MALI_PAGE_SHIFT) & 0x1FFu);
    const uint64_t pte = table[l3_idx];
    if ((pte & MALI_PTE_TYPE_MASK) != MALI_PTE_TYPE_PAGE || (pte & MALI_PTE_AF) == 0u) {
        return false;
    }
    if (out_phys) {
        *out_phys = (pte & MALI_PTE_ADDR_MASK) | (iova & MALI_PAGE_MASK);
    }
    if (out_pte) {
        *out_pte = pte;
    }
    return true;
}

/* Map an array of scattered 4 KiB physical pages at [iova, iova + page_count * 4 KiB).
 * Atomic: on partial failure (e.g. PT pool exhaustion), unmaps every page mapped so far. */
static inline bool mtk_mali_lpae_map_pages(MtkMaliLpaeTable *pt,
                                           uint64_t iova,
                                           const uint64_t *phys_pages,
                                           uint32_t page_count,
                                           uint32_t flags) {
    if (!pt || !phys_pages || page_count == 0u || (iova & MALI_PAGE_MASK) != 0u) {
        return false;
    }
    const uint64_t span = (uint64_t)page_count * MALI_PAGE_SIZE;
    if (span > (~UINT64_C(0) - iova)) {
        return false;
    }
    for (uint32_t i = 0u; i < page_count; ++i) {
        if (!mtk_mali_lpae_map_page(pt, iova + ((uint64_t)i * MALI_PAGE_SIZE),
                                    phys_pages[i], flags)) {
            for (uint32_t j = 0u; j < i; ++j) {
                (void)mtk_mali_lpae_unmap_page(pt, iova + ((uint64_t)j * MALI_PAGE_SIZE));
            }
            return false;
        }
    }
    return true;
}

static inline uint32_t mtk_mali_lpae_unmap_pages(MtkMaliLpaeTable *pt,
                                                 uint64_t iova,
                                                 uint32_t page_count) {
    if (!pt || page_count == 0u || (iova & MALI_PAGE_MASK) != 0u) {
        return 0u;
    }
    uint32_t unmapped = 0u;
    for (uint32_t i = 0u; i < page_count; ++i) {
        if (mtk_mali_lpae_unmap_page(pt, iova + ((uint64_t)i * MALI_PAGE_SIZE))) {
            ++unmapped;
        }
    }
    return unmapped;
}

static inline bool mtk_mali_lpae_map_contiguous(MtkMaliLpaeTable *pt,
                                                uint64_t iova,
                                                uint64_t phys_base,
                                                uint64_t size_bytes,
                                                uint32_t flags) {
    if (!pt || size_bytes == 0u || (size_bytes & MALI_PAGE_MASK) != 0u ||
        (iova & MALI_PAGE_MASK) != 0u || (phys_base & MALI_PAGE_MASK) != 0u) {
        return false;
    }
    if (size_bytes > (~UINT64_C(0) - iova) || size_bytes > (~UINT64_C(0) - phys_base)) {
        return false;
    }
    const uint64_t pages64 = size_bytes >> MALI_PAGE_SHIFT;
    if (pages64 > UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    const uint32_t pages = (uint32_t)pages64;
    for (uint32_t i = 0u; i < pages; ++i) {
        const uint64_t off = (uint64_t)i * MALI_PAGE_SIZE;
        if (!mtk_mali_lpae_map_page(pt, iova + off, phys_base + off, flags)) {
            for (uint32_t j = 0u; j < i; ++j) {
                (void)mtk_mali_lpae_unmap_page(pt, iova + ((uint64_t)j * MALI_PAGE_SIZE));
            }
            return false;
        }
    }
    return true;
}

static inline uint32_t mtk_mali_lpae_unmap_range(MtkMaliLpaeTable *pt,
                                                 uint64_t iova,
                                                 uint64_t size_bytes) {
    if (!pt || size_bytes == 0u || (size_bytes & MALI_PAGE_MASK) != 0u ||
        (iova & MALI_PAGE_MASK) != 0u) {
        return 0u;
    }
    const uint64_t pages64 = size_bytes >> MALI_PAGE_SHIFT;
    if (pages64 > UINT32_C(0xFFFFFFFF)) {
        return 0u;
    }
    return mtk_mali_lpae_unmap_pages(pt, iova, (uint32_t)pages64);
}

static inline uint64_t mtk_mali_encode_lockaddr(uint64_t iova, uint64_t size) {
    if (size == 0u) {
        return 0u;
    }
    if (iova == 0u && size == ~UINT64_C(0)) {
        return UINT64_C(63);  /* Full 64-bit address space lock (region_width = 63). */
    }
    const uint64_t end = (size > (~UINT64_C(0) - iova)) ? ~UINT64_C(0) : (iova + size - 1u);
    const uint64_t diff = iova ^ end;
    uint32_t fls = 0u;
    if (diff != 0u) {
        fls = 64u - (uint32_t)__builtin_clzll(diff);
    }
    /* Minimum lock size is 32 KiB (1 << 15) -> ilog2 = 15, encoded as width - 1 = 14. */
    uint32_t width = (fls > 15u) ? (fls - 1u) : 14u;
    if (width > 63u) {
        width = 63u;
    }
    const uint64_t align_mask = (width >= 63u) ? UINT64_C(0) : (~UINT64_C(0) << width);
    return (iova & align_mask) | (uint64_t)width;
}

/* ============================================================================
 * 7. Valhall Gen 1 JM (arch v9) WRITE_VALUE Job Descriptor Layout
 *    Verified against mali-panvk/src/panfrost/genxml/v9.xml:1444-1508 and
 *    src/panfrost/vulkan/jm/panvk_vX_cmd_query.c:47-66,214.
 * ============================================================================ */

#define MALI_V9_JOB_ALIGN               128u
#define MALI_V9_JOB_TYPE_NULL           1u
#define MALI_V9_JOB_TYPE_WRITE_VALUE    2u
#define MALI_V9_JOB_TYPE_CACHE_FLUSH    3u

#define MALI_V9_WRITE_VALUE_CYCLES      1u
#define MALI_V9_WRITE_VALUE_TIMESTAMP   2u
#define MALI_V9_WRITE_VALUE_ZERO        3u
#define MALI_V9_WRITE_VALUE_IMM_8       4u
#define MALI_V9_WRITE_VALUE_IMM_16      5u
#define MALI_V9_WRITE_VALUE_IMM_32      6u
#define MALI_V9_WRITE_VALUE_IMM_64      7u

#define MALI_SELFTEST_MAGIC             UINT64_C(0x4D414C4947353701) /* "MALIG57\x01" */
#define MALI_SELFTEST_SENTINEL          UINT64_C(0xDEADBEEFCAFEBABE)

/* Exact 64-byte Valhall v9 Write Value Job (must be placed at 128B alignment). */
typedef struct MtkMaliV9WriteValueJob {
    /* Job Header (bytes 0..31) */
    uint32_t exception_status;      /* +0x00: 0 on submit; GPU writes 0x01 (DONE) */
    uint32_t first_incomplete_task; /* +0x04 */
    uint64_t fault_pointer;         /* +0x08 */
    uint32_t flags_and_index;       /* +0x10: [7:1]=type, [8]=barrier, [31:16]=index (bit 0 = 0 on v9) */
    uint32_t dependencies;          /* +0x14: [15:0]=dep1, [31:16]=dep2 */
    uint64_t next;                  /* +0x18: GPU IOVA of next 128B-aligned job (or 0) */
    /* Write Value Job Payload (bytes 32..63) */
    uint64_t address;               /* +0x20: destination GPU IOVA */
    uint32_t write_type;            /* +0x28: MALI_V9_WRITE_VALUE_* */
    uint32_t reserved;              /* +0x2C */
    uint64_t immediate_value;       /* +0x30: payload for IMM_* types */
    uint64_t pad;                   /* +0x38 */
} MtkMaliV9WriteValueJob;

static inline void mtk_mali_build_write_value_job(MtkMaliV9WriteValueJob *job,
                                                  uint16_t index,
                                                  uint16_t dep1,
                                                  uint64_t next_iova,
                                                  uint64_t dst_iova,
                                                  uint32_t write_type,
                                                  uint64_t immediate_value) {
    memset(job, 0, sizeof(*job));
    /* Valhall v9 Job Header word 4: bit 0 is 0 (all v9 jobs are 64-bit),
     * bits [7:1] = Job Type, bit 8 = Barrier, bits [31:16] = Index. */
    job->flags_and_index =
        ((MALI_V9_JOB_TYPE_WRITE_VALUE & 0x7Fu) << 1) |
        (UINT32_C(1) << 8) |
        ((uint32_t)index << 16);
    job->dependencies = (uint32_t)dep1;
    job->next = next_iova;
    job->address = dst_iova;
    job->write_type = write_type;
    job->immediate_value = immediate_value;
}

/* ============================================================================
 * 8. Hardware I/O Abstraction, Status Codes, and State Structs
 * ============================================================================ */

enum MtkMaliError {
    MTK_MALI_OK                  = 0,
    MTK_MALI_ERR_BAD_ARG         = -1,
    MTK_MALI_ERR_NO_HW           = -2,   /* QEMU / 0xFFFFFFFF / absent SoC */
    MTK_MALI_ERR_PMIC            = -3,
    MTK_MALI_ERR_SPM_TIMEOUT     = -4,
    MTK_MALI_ERR_SRAM_TIMEOUT    = -5,
    MTK_MALI_ERR_BUSPROT_TIMEOUT = -6,
    MTK_MALI_ERR_GPU_ID          = -7,
    MTK_MALI_ERR_RESET_TIMEOUT   = -8,
    MTK_MALI_ERR_CORE_PWR_TIMEOUT= -9,
    MTK_MALI_ERR_MMU_TIMEOUT     = -10,
    MTK_MALI_ERR_MMU_MAP         = -11,
    MTK_MALI_ERR_JOB_TIMEOUT     = -12,
    MTK_MALI_ERR_JOB_FAULT       = -13,
    MTK_MALI_ERR_SELFTEST_VERIFY = -14
};

typedef struct MtkMaliOps {
    void *ctx;
    uint32_t (*mmio_read32)(void *ctx, uint32_t region, uint32_t offset);
    void (*mmio_write32)(void *ctx, uint32_t region, uint32_t offset, uint32_t val);
    bool (*pmic_read16)(void *ctx, uint16_t reg, uint16_t *out_val);
    bool (*pmic_write16)(void *ctx, uint16_t reg, uint16_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    uint64_t (*now_us)(void *ctx);
    void (*cache_clean)(void *ctx, uint64_t phys, uint64_t bytes);
    void (*cache_invalidate)(void *ctx, uint64_t phys, uint64_t bytes);
} MtkMaliOps;

typedef struct MtkMaliPmicState {
    bool     available;
    bool     enabled_vsram;
    bool     enabled_vgpu;
    uint32_t vsram_uv;
    uint32_t vgpu_uv;
} MtkMaliPmicState;

typedef struct MtkMaliGpuInfo {
    uint32_t gpu_id;
    uint16_t product_id;
    uint8_t  major;
    uint8_t  minor;
    uint8_t  status;
    uint32_t l2_features;
    uint32_t core_features;
    uint32_t tiler_features;
    uint32_t mem_features;
    uint32_t mmu_features;
    uint32_t va_bits;
    uint32_t pa_bits;
    uint32_t as_present;
    uint32_t js_present;
    uint32_t js_features[3];
    uint32_t max_threads;
    uint32_t max_wg_size;
    uint32_t coherency_features;
    uint64_t shader_present;
    uint64_t tiler_present;
    uint64_t l2_present;
    uint64_t stack_present;
} MtkMaliGpuInfo;

typedef struct MtkMaliSelfTestResult {
    int      rc;
    uint32_t js_slot;
    uint32_t job_rawstat;
    uint32_t mmu_rawstat;
    uint32_t gpu_rawstat;
    uint32_t js_status;
    uint32_t as_fault_status;
    uint64_t as_fault_address;
    uint32_t job1_status;
    uint32_t job2_status;
    uint64_t observed_magic;
    uint64_t observed_cycles;
    uint64_t elapsed_us;
} MtkMaliSelfTestResult;

static inline uint32_t mtk_mali_rd32(const MtkMaliOps *ops, uint32_t region, uint32_t off) {
    return ops->mmio_read32(ops->ctx, region, off);
}

static inline void mtk_mali_wr32(const MtkMaliOps *ops, uint32_t region, uint32_t off, uint32_t val) {
    ops->mmio_write32(ops->ctx, region, off, val);
}

static inline void mtk_mali_set32(const MtkMaliOps *ops, uint32_t region, uint32_t off, uint32_t bits) {
    mtk_mali_wr32(ops, region, off, mtk_mali_rd32(ops, region, off) | bits);
}

static inline void mtk_mali_clr32(const MtkMaliOps *ops, uint32_t region, uint32_t off, uint32_t bits) {
    mtk_mali_wr32(ops, region, off, mtk_mali_rd32(ops, region, off) & ~bits);
}

static inline void mtk_mali_delay(const MtkMaliOps *ops, uint32_t us) {
    if (ops && ops->delay_us && us > 0u) {
        ops->delay_us(ops->ctx, us);
    }
}

static inline uint64_t mtk_mali_now(const MtkMaliOps *ops) {
    return (ops && ops->now_us) ? ops->now_us(ops->ctx) : 0u;
}

/* ============================================================================
 * 9. QEMU / Absent-Hardware Guard
 * ============================================================================ */

static inline bool mtk_mali_check_soc_present(const MtkMaliOps *ops) {
    if (!ops || !ops->mmio_read32) {
        return false;
    }
    const uint32_t spm_sta = mtk_mali_rd32(ops, MTK_MALI_REG_SPM, MTK_SPM_PWR_STATUS);
    const uint32_t spm_sta2 = mtk_mali_rd32(ops, MTK_MALI_REG_SPM, MTK_SPM_PWR_STATUS_2ND);
    if (spm_sta == UINT32_C(0xFFFFFFFF) || spm_sta2 == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    /* On live MT6789 silicon, DISP/MD/always-on domains keep PWR_STATUS non-zero. */
    if (spm_sta == 0u && spm_sta2 == 0u) {
        return false;
    }
    const uint32_t mainpll = mtk_mali_rd32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MAINPLL_CON0);
    if (mainpll == UINT32_C(0xFFFFFFFF) || (mainpll & MTK_PLL_CON0_EN) == 0u) {
        return false;
    }
    return true;
}

/* ============================================================================
 * 10. MT6358/MT6366 Coupled VSRAM_GPU + VGPU Power-On / Power-Off
 * ============================================================================ */

static inline int mtk_mali_pmic_update16(const MtkMaliOps *ops,
                                         uint16_t reg,
                                         uint16_t mask,
                                         uint16_t val) {
    uint16_t cur = 0u;
    if (!ops->pmic_read16(ops->ctx, reg, &cur)) {
        return MTK_MALI_ERR_PMIC;
    }
    const uint16_t next = (uint16_t)((cur & (uint16_t)(~mask)) | (val & mask));
    if (next != cur && !ops->pmic_write16(ops->ctx, reg, next)) {
        return MTK_MALI_ERR_PMIC;
    }
    return MTK_MALI_OK;
}

static inline int mtk_mali_pmic_power_on(const MtkMaliOps *ops, MtkMaliPmicState *st) {
    if (!ops || !st) {
        return MTK_MALI_ERR_BAD_ARG;
    }
    memset(st, 0, sizeof(*st));
    if (!ops->pmic_read16 || !ops->pmic_write16) {
        return MTK_MALI_OK;
    }

    uint16_t vsram_con0 = 0u, vgpu_con0 = 0u;
    uint16_t vsram_vsel = 0u, vgpu_vsel = 0u;
    if (!ops->pmic_read16(ops->ctx, MT6358_LDO_VSRAM_GPU_CON0, &vsram_con0) ||
        !ops->pmic_read16(ops->ctx, MT6358_BUCK_VGPU_CON0, &vgpu_con0) ||
        !ops->pmic_read16(ops->ctx, MT6358_LDO_VSRAM_CON3, &vsram_vsel) ||
        !ops->pmic_read16(ops->ctx, MT6358_BUCK_VGPU_ELR0, &vgpu_vsel)) {
        return MTK_MALI_ERR_PMIC;
    }
    st->available = true;

    uint32_t cur_vgpu = mtk_mali_sel_to_uv(vgpu_vsel);
    uint32_t cur_vsram = mtk_mali_sel_to_uv(vsram_vsel);

    /* Ensure VGPU >= 675 mV and VSRAM_GPU >= VGPU + 100 mV (coupled spread <= 100 mV). */
    const uint32_t target_vgpu = (cur_vgpu >= MT6358_VGPU_SAFE_MIN_UV)
                                     ? cur_vgpu
                                     : MT6358_VGPU_SAFE_MIN_UV;
    uint32_t target_vsram = target_vgpu + MT6358_GPU_MAX_SPREAD_UV;
    if (target_vsram < MT6358_VSRAM_SAFE_MIN_UV) {
        target_vsram = MT6358_VSRAM_SAFE_MIN_UV;
    }
    if (target_vsram > MT6358_GPU_MAX_UV) {
        target_vsram = MT6358_GPU_MAX_UV;
    }

    /* Step voltages safely so VSRAM_GPU >= VGPU and (VSRAM_GPU - VGPU) <= 100 mV
     * at every intermediate write (max 50 mV step per iteration). */
    for (uint32_t iter = 0u; iter < 32u; ++iter) {
        if (cur_vsram == target_vsram && cur_vgpu == target_vgpu) {
            break;
        }
        /* Move VSRAM_GPU toward target first when raising, keeping <= cur_vgpu + 100 mV. */
        if (cur_vsram < target_vsram) {
            uint32_t next_vsram = cur_vsram + 50000u;
            if (next_vsram > target_vsram) {
                next_vsram = target_vsram;
            }
            if (next_vsram > cur_vgpu + MT6358_GPU_MAX_SPREAD_UV) {
                next_vsram = cur_vgpu + MT6358_GPU_MAX_SPREAD_UV;
            }
            if (next_vsram > cur_vsram) {
                const uint16_t sel = mtk_mali_uv_to_sel(next_vsram);
                if (mtk_mali_pmic_update16(ops, MT6358_LDO_VSRAM_CON3,
                                           MT6358_REG_VSEL_MASK, sel) != MTK_MALI_OK) {
                    return MTK_MALI_ERR_PMIC;
                }
                cur_vsram = mtk_mali_sel_to_uv(sel);
                mtk_mali_delay(ops, 16u);
            }
        }
        if (cur_vgpu < target_vgpu) {
            uint32_t next_vgpu = cur_vgpu + 50000u;
            if (next_vgpu > target_vgpu) {
                next_vgpu = target_vgpu;
            }
            if (next_vgpu > cur_vsram) {
                next_vgpu = cur_vsram;
            }
            if (next_vgpu > cur_vgpu) {
                const uint16_t sel = mtk_mali_uv_to_sel(next_vgpu);
                if (mtk_mali_pmic_update16(ops, MT6358_BUCK_VGPU_ELR0,
                                           MT6358_REG_VSEL_MASK, sel) != MTK_MALI_OK) {
                    return MTK_MALI_ERR_PMIC;
                }
                cur_vgpu = mtk_mali_sel_to_uv(sel);
                mtk_mali_delay(ops, 16u);
            }
        }
        if (cur_vsram > target_vsram) {
            uint32_t next_vsram = (cur_vsram > 50000u) ? (cur_vsram - 50000u) : target_vsram;
            if (next_vsram < target_vsram) {
                next_vsram = target_vsram;
            }
            if (next_vsram < cur_vgpu) {
                next_vsram = cur_vgpu;
            }
            const uint16_t sel = mtk_mali_uv_to_sel(next_vsram);
            if (mtk_mali_pmic_update16(ops, MT6358_LDO_VSRAM_CON3,
                                       MT6358_REG_VSEL_MASK, sel) != MTK_MALI_OK) {
                return MTK_MALI_ERR_PMIC;
            }
            cur_vsram = mtk_mali_sel_to_uv(sel);
            mtk_mali_delay(ops, 16u);
        }
    }

    /* Enable VSRAM_GPU first (MFG0 supply), then VGPU (MFG1 / GPU supply). */
    if ((vsram_con0 & MT6358_REG_EN_BIT) == 0u) {
        if (mtk_mali_pmic_update16(ops, MT6358_LDO_VSRAM_GPU_CON0,
                                   MT6358_REG_EN_BIT, MT6358_REG_EN_BIT) != MTK_MALI_OK) {
            return MTK_MALI_ERR_PMIC;
        }
        st->enabled_vsram = true;
        mtk_mali_delay(ops, MT6358_VSRAM_RAMP_US);
    }
    bool vsram_ok = false;
    for (uint32_t i = 0u; i < 100u; ++i) {
        uint16_t dbg1 = 0u;
        if (ops->pmic_read16(ops->ctx, MT6358_LDO_VSRAM_GPU_DBG1, &dbg1) &&
            (dbg1 & MT6358_REG_QI_BIT) != 0u) {
            vsram_ok = true;
            break;
        }
        mtk_mali_delay(ops, 10u);
    }
    if (!vsram_ok) {
        return MTK_MALI_ERR_PMIC;
    }

    if ((vgpu_con0 & MT6358_REG_EN_BIT) == 0u) {
        if (mtk_mali_pmic_update16(ops, MT6358_BUCK_VGPU_CON0,
                                   MT6358_REG_EN_BIT, MT6358_REG_EN_BIT) != MTK_MALI_OK) {
            return MTK_MALI_ERR_PMIC;
        }
        st->enabled_vgpu = true;
        mtk_mali_delay(ops, MT6358_VGPU_RAMP_US);
    }
    bool vgpu_ok = false;
    for (uint32_t i = 0u; i < 100u; ++i) {
        uint16_t dbg1 = 0u;
        if (ops->pmic_read16(ops->ctx, MT6358_BUCK_VGPU_DBG1, &dbg1) &&
            (dbg1 & MT6358_REG_QI_BIT) != 0u) {
            vgpu_ok = true;
            break;
        }
        mtk_mali_delay(ops, 10u);
    }
    if (!vgpu_ok) {
        return MTK_MALI_ERR_PMIC;
    }

    st->vsram_uv = cur_vsram;
    st->vgpu_uv = cur_vgpu;
    return MTK_MALI_OK;
}

static inline void mtk_mali_pmic_power_off(const MtkMaliOps *ops, MtkMaliPmicState *st) {
    if (!ops || !st || !st->available || !ops->pmic_read16 || !ops->pmic_write16) {
        return;
    }
    if (st->enabled_vgpu) {
        (void)mtk_mali_pmic_update16(ops, MT6358_BUCK_VGPU_CON0, MT6358_REG_EN_BIT, 0u);
        st->enabled_vgpu = false;
        mtk_mali_delay(ops, 50u);
    }
    if (st->enabled_vsram) {
        (void)mtk_mali_pmic_update16(ops, MT6358_LDO_VSRAM_GPU_CON0, MT6358_REG_EN_BIT, 0u);
        st->enabled_vsram = false;
    }
}

/* ============================================================================
 * 11. SPM Power Domains (MFG0 -> MFG1 -> MFG2 -> MFG3) & Clocks
 * ============================================================================ */

static inline bool mtk_mali_spm_is_on(const MtkMaliOps *ops, uint32_t sta_mask) {
    const uint32_t s1 = mtk_mali_rd32(ops, MTK_MALI_REG_SPM, MTK_SPM_PWR_STATUS);
    const uint32_t s2 = mtk_mali_rd32(ops, MTK_MALI_REG_SPM, MTK_SPM_PWR_STATUS_2ND);
    return ((s1 & sta_mask) != 0u) && ((s2 & sta_mask) != 0u);
}

static inline int mtk_mali_spm_domain_on(const MtkMaliOps *ops,
                                         uint32_t ctl_off,
                                         uint32_t sta_mask) {
    mtk_mali_set32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_ON);
    mtk_mali_set32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_ON_2ND);

    bool acked = false;
    for (uint32_t i = 0u; i < 1000u; ++i) {
        if (mtk_mali_spm_is_on(ops, sta_mask)) {
            acked = true;
            break;
        }
        mtk_mali_delay(ops, 10u);
    }
    if (!acked) {
        return MTK_MALI_ERR_SPM_TIMEOUT;
    }

    mtk_mali_clr32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_CLK_DIS);
    mtk_mali_clr32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_ISO);
    mtk_mali_set32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_RST_B);

    mtk_mali_clr32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_SRAM_PDN);
    bool sram_ok = false;
    for (uint32_t i = 0u; i < 1000u; ++i) {
        if ((mtk_mali_rd32(ops, MTK_MALI_REG_SPM, ctl_off) & MTK_SPM_SRAM_PDN_ACK) == 0u) {
            sram_ok = true;
            break;
        }
        mtk_mali_delay(ops, 10u);
    }
    return sram_ok ? MTK_MALI_OK : MTK_MALI_ERR_SRAM_TIMEOUT;
}

static inline int mtk_mali_spm_domain_off(const MtkMaliOps *ops,
                                          uint32_t ctl_off,
                                          uint32_t sta_mask) {
    mtk_mali_set32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_SRAM_PDN);
    bool sram_ok = false;
    for (uint32_t i = 0u; i < 1000u; ++i) {
        if ((mtk_mali_rd32(ops, MTK_MALI_REG_SPM, ctl_off) & MTK_SPM_SRAM_PDN_ACK) ==
            MTK_SPM_SRAM_PDN_ACK) {
            sram_ok = true;
            break;
        }
        mtk_mali_delay(ops, 10u);
    }
    if (!sram_ok) {
        return MTK_MALI_ERR_SRAM_TIMEOUT;
    }

    mtk_mali_set32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_ISO);
    mtk_mali_set32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_CLK_DIS);
    mtk_mali_clr32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_RST_B);
    mtk_mali_clr32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_ON_2ND);
    mtk_mali_clr32(ops, MTK_MALI_REG_SPM, ctl_off, MTK_SPM_PWR_ON);

    for (uint32_t i = 0u; i < 1000u; ++i) {
        if (!mtk_mali_spm_is_on(ops, sta_mask)) {
            return MTK_MALI_OK;
        }
        mtk_mali_delay(ops, 10u);
    }
    return MTK_MALI_ERR_SPM_TIMEOUT;
}

static inline void mtk_mali_clocks_enable(const MtkMaliOps *ops,
                                          uint32_t target_hz,
                                          uint32_t *out_actual_hz) {
    /* 1. Ungate CLK_TOP_MFG_REF_SEL (fallback/alt clock) and latch update. */
    mtk_mali_wr32(ops, MTK_MALI_REG_TOPCKGEN, MTK_TOP_CLK_CFG_4_CLR, MTK_TOP_MFG_REF_PDN_BIT);
    mtk_mali_wr32(ops, MTK_MALI_REG_TOPCKGEN, MTK_TOP_CLK_CFG_UPDATE, MTK_TOP_MFG_REF_UPD_BIT);

    /* 2. Switch mfg_pll_sel temporarily to mfg_ref_ck (0) before touching MFGPLL. */
    mtk_mali_wr32(ops, MTK_MALI_REG_TOPCKGEN, MTK_TOP_CLK_CFG_4_CLR, MTK_TOP_MFG_PLL_SEL_BIT);

    /* 3. Power on and program MFGPLL (clk-pll.c:226-258 & 101-135). */
    uint32_t pcw = 0u, pd_idx = 0u;
    mtk_mali_calc_mfgpll(target_hz, &pcw, &pd_idx, out_actual_hz);

    mtk_mali_set32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MFGPLL_PWR_CON0, MTK_PLL_PWR_ON);
    mtk_mali_delay(ops, 1u);
    mtk_mali_clr32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MFGPLL_PWR_CON0, MTK_PLL_ISO_EN);
    mtk_mali_delay(ops, 1u);

    uint32_t con1 = mtk_mali_rd32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MFGPLL_CON1);
    con1 &= ~(MTK_PLL_POSDIV_MASK | MTK_PLL_PCW_MASK);
    con1 |= ((pd_idx << MTK_PLL_POSDIV_SHIFT) & MTK_PLL_POSDIV_MASK) | (pcw & MTK_PLL_PCW_MASK);
    mtk_mali_wr32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MFGPLL_CON1, con1);
    mtk_mali_wr32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MFGPLL_CON1, con1 | MTK_PLL_PCW_CHG);
    mtk_mali_delay(ops, 20u);

    mtk_mali_set32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MFGPLL_CON0, MTK_PLL_CON0_EN);
    mtk_mali_delay(ops, 20u);

    /* 4. Switch CLK_TOP_MFG_PLL_SEL to mfgpll_ck (1). */
    mtk_mali_wr32(ops, MTK_MALI_REG_TOPCKGEN, MTK_TOP_CLK_CFG_4_SET, MTK_TOP_MFG_PLL_SEL_BIT);
}

static inline void mtk_mali_clocks_disable(const MtkMaliOps *ops) {
    /* Reparent MFG to ref clock before disabling MFGPLL. */
    mtk_mali_wr32(ops, MTK_MALI_REG_TOPCKGEN, MTK_TOP_CLK_CFG_4_CLR, MTK_TOP_MFG_PLL_SEL_BIT);

    mtk_mali_clr32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MFGPLL_CON0, MTK_PLL_CON0_EN);
    mtk_mali_set32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MFGPLL_PWR_CON0, MTK_PLL_ISO_EN);
    mtk_mali_clr32(ops, MTK_MALI_REG_APMIXEDSYS, MTK_APMIXED_MFGPLL_PWR_CON0, MTK_PLL_PWR_ON);

    mtk_mali_wr32(ops, MTK_MALI_REG_TOPCKGEN, MTK_TOP_CLK_CFG_4_SET, MTK_TOP_MFG_REF_PDN_BIT);
    mtk_mali_wr32(ops, MTK_MALI_REG_TOPCKGEN, MTK_TOP_CLK_CFG_UPDATE, MTK_TOP_MFG_REF_UPD_BIT);
}

/* Exact mirror of clk-mt6789-mfgcfg.c:59-95 (must only run while MFG1 is ON). */
static inline void mtk_mali_mfgcfg_enable(const MtkMaliOps *ops) {
    mtk_mali_wr32(ops, MTK_MALI_REG_MFGCFG, MTK_MFGCFG_CG_CLR, MTK_MFGCFG_CG_BG3D);

    mtk_mali_set32(ops, MTK_MALI_REG_MFGCFG, MTK_MFGCFG_ASYNC_CON, MTK_MFGCFG_ASYNC_CON_CG_MASK);

    uint32_t gcon = mtk_mali_rd32(ops, MTK_MALI_REG_MFGCFG, MTK_MFGCFG_GLOBAL_CON);
    gcon &= ~MTK_MFGCFG_GLOBAL_FREE_RUN_CLR;
    gcon |= MTK_MFGCFG_GLOBAL_PWR_CG_FREE;
    mtk_mali_wr32(ops, MTK_MALI_REG_MFGCFG, MTK_MFGCFG_GLOBAL_CON, gcon);

    mtk_mali_set32(ops, MTK_MALI_REG_MFGCFG, MTK_MFGCFG_QCHANNEL_CON, MTK_MFGCFG_QCHANNEL_ENABLE);
    mtk_mali_set32(ops, MTK_MALI_REG_MFGCFG, MTK_MFGCFG_ASYNC_CON_1, MTK_MFGCFG_ASYNC_CON_1_FAXI_EN);
    mtk_mali_set32(ops, MTK_MALI_REG_MFGCFG, MTK_MFGCFG_I2M_PROT_CFG_00, MTK_MFGCFG_I2M_GPM_ENABLE);
}

static inline void mtk_mali_mfgcfg_disable(const MtkMaliOps *ops) {
    mtk_mali_wr32(ops, MTK_MALI_REG_MFGCFG, MTK_MFGCFG_CG_SET, MTK_MFGCFG_CG_BG3D);
}

static inline int mtk_mali_mfg1_bus_prot_set(const MtkMaliOps *ops) {
    /* Assert INFRACFG_AO bus-prot in FORWARD order before MFG1 SRAM/MTCMOS off. */
    MtkMaliBusProt bp[MTK_MALI_MFG1_BP_COUNT];
    mtk_mali_get_mfg1_bus_prot(bp);
    int first_err = MTK_MALI_OK;
    for (uint32_t i = 0u; i < MTK_MALI_MFG1_BP_COUNT; ++i) {
        mtk_mali_wr32(ops, MTK_MALI_REG_INFRACFG_AO, bp[i].set_off, bp[i].mask);
        bool ack = false;
        for (uint32_t t = 0u; t < 1000u; ++t) {
            if ((mtk_mali_rd32(ops, MTK_MALI_REG_INFRACFG_AO, bp[i].sta_off) & bp[i].mask) ==
                bp[i].mask) {
                ack = true;
                break;
            }
            mtk_mali_delay(ops, 10u);
        }
        if (!ack && first_err == MTK_MALI_OK) {
            first_err = MTK_MALI_ERR_BUSPROT_TIMEOUT;
        }
    }
    return first_err;
}

static inline int mtk_mali_subsystem_power_on(const MtkMaliOps *ops,
                                              uint32_t target_hz,
                                              MtkMaliPmicState *pmic_state,
                                              uint32_t *out_actual_hz) {
    if (!mtk_mali_check_soc_present(ops)) {
        return MTK_MALI_ERR_NO_HW;
    }

    int rc = mtk_mali_pmic_power_on(ops, pmic_state);
    if (rc != MTK_MALI_OK) {
        return rc;
    }

    /* MFG0 (parent of MFG1, supplied by VSRAM_GPU). */
    rc = mtk_mali_spm_domain_on(ops, MTK_SPM_MFG0_PWR_CON, MTK_SPM_STA_MFG0);
    if (rc != MTK_MALI_OK) {
        mtk_mali_pmic_power_off(ops, pmic_state);
        return rc;
    }

    /* MFG1 clocks (CLK_TOP_MFG_PLL_SEL + CLK_TOP_MFG_REF_SEL + MFGPLL). */
    mtk_mali_clocks_enable(ops, target_hz, out_actual_hz);

    /* MFG1 power-on + REVERSE-order INFRACFG_AO bus-prot release (WR_IGN). */
    rc = mtk_mali_spm_domain_on(ops, MTK_SPM_MFG1_PWR_CON, MTK_SPM_STA_MFG1);
    if (rc != MTK_MALI_OK) {
        mtk_mali_clocks_disable(ops);
        (void)mtk_mali_spm_domain_off(ops, MTK_SPM_MFG0_PWR_CON, MTK_SPM_STA_MFG0);
        mtk_mali_pmic_power_off(ops, pmic_state);
        return rc;
    }

    MtkMaliBusProt bp[MTK_MALI_MFG1_BP_COUNT];
    mtk_mali_get_mfg1_bus_prot(bp);
    for (int i = (int)MTK_MALI_MFG1_BP_COUNT - 1; i >= 0; --i) {
        mtk_mali_wr32(ops, MTK_MALI_REG_INFRACFG_AO, bp[i].clr_off, bp[i].mask);
    }

    /* MFG2 (core0) & MFG3 (core1) with full rollback on timeout. */
    rc = mtk_mali_spm_domain_on(ops, MTK_SPM_MFG2_PWR_CON, MTK_SPM_STA_MFG2);
    if (rc != MTK_MALI_OK) {
        (void)mtk_mali_mfg1_bus_prot_set(ops);
        (void)mtk_mali_spm_domain_off(ops, MTK_SPM_MFG1_PWR_CON, MTK_SPM_STA_MFG1);
        mtk_mali_clocks_disable(ops);
        (void)mtk_mali_spm_domain_off(ops, MTK_SPM_MFG0_PWR_CON, MTK_SPM_STA_MFG0);
        mtk_mali_pmic_power_off(ops, pmic_state);
        return rc;
    }
    rc = mtk_mali_spm_domain_on(ops, MTK_SPM_MFG3_PWR_CON, MTK_SPM_STA_MFG3);
    if (rc != MTK_MALI_OK) {
        (void)mtk_mali_spm_domain_off(ops, MTK_SPM_MFG2_PWR_CON, MTK_SPM_STA_MFG2);
        (void)mtk_mali_mfg1_bus_prot_set(ops);
        (void)mtk_mali_spm_domain_off(ops, MTK_SPM_MFG1_PWR_CON, MTK_SPM_STA_MFG1);
        mtk_mali_clocks_disable(ops);
        (void)mtk_mali_spm_domain_off(ops, MTK_SPM_MFG0_PWR_CON, MTK_SPM_STA_MFG0);
        mtk_mali_pmic_power_off(ops, pmic_state);
        return rc;
    }

    /* Ungate BG3D and initialize MFG_TOP_CONFIG AXI/Q-channel/GPM bridges. */
    mtk_mali_mfgcfg_enable(ops);
    return MTK_MALI_OK;
}

static inline int mtk_mali_subsystem_power_off(const MtkMaliOps *ops,
                                               MtkMaliPmicState *pmic_state) {
    if (!ops || !ops->mmio_read32 || !ops->mmio_write32) {
        return MTK_MALI_ERR_BAD_ARG;
    }

    mtk_mali_mfgcfg_disable(ops);
    int first_err = MTK_MALI_OK;

    int rc = mtk_mali_spm_domain_off(ops, MTK_SPM_MFG3_PWR_CON, MTK_SPM_STA_MFG3);
    if (rc != MTK_MALI_OK && first_err == MTK_MALI_OK) {
        first_err = rc;
    }
    rc = mtk_mali_spm_domain_off(ops, MTK_SPM_MFG2_PWR_CON, MTK_SPM_STA_MFG2);
    if (rc != MTK_MALI_OK && first_err == MTK_MALI_OK) {
        first_err = rc;
    }

    rc = mtk_mali_mfg1_bus_prot_set(ops);
    if (rc != MTK_MALI_OK && first_err == MTK_MALI_OK) {
        first_err = rc;
    }

    rc = mtk_mali_spm_domain_off(ops, MTK_SPM_MFG1_PWR_CON, MTK_SPM_STA_MFG1);
    if (rc != MTK_MALI_OK && first_err == MTK_MALI_OK) {
        first_err = rc;
    }

    mtk_mali_clocks_disable(ops);

    rc = mtk_mali_spm_domain_off(ops, MTK_SPM_MFG0_PWR_CON, MTK_SPM_STA_MFG0);
    if (rc != MTK_MALI_OK && first_err == MTK_MALI_OK) {
        first_err = rc;
    }

    mtk_mali_pmic_power_off(ops, pmic_state);
    return first_err;
}

/* ============================================================================
 * 12. Mali-G57 MC2 Reset, Probe, Quirks, and Core Block Power-Up/Down
 * ============================================================================ */

static inline bool mtk_mali_is_g57_product(uint16_t product_id) {
    return product_id == MALI_PRODUCT_ID_G57_MTK ||
           product_id == MALI_PRODUCT_ID_G57_MT8192 ||
           product_id == MALI_PRODUCT_ID_G57_STD;
}

static inline int mtk_mali_gpu_soft_reset(const MtkMaliOps *ops) {
    const uint32_t raw_id = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_ID);
    if (raw_id == UINT32_C(0xFFFFFFFF) || raw_id == 0u) {
        return MTK_MALI_ERR_NO_HW;
    }

    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_MASK, 0u);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_CLEAR, MALI_GPU_IRQ_RESET_COMPLETED);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_CMD, MALI_GPU_CMD_SOFT_RESET);

    bool done = false;
    for (uint32_t i = 0u; i < 1000u; ++i) {
        if ((mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_RAWSTAT) &
             MALI_GPU_IRQ_RESET_COMPLETED) != 0u) {
            done = true;
            break;
        }
        mtk_mali_delay(ops, 10u);
    }

    if (!done) {
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_CLEAR, MALI_GPU_IRQ_RESET_COMPLETED);
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_CMD, MALI_GPU_CMD_HARD_RESET);
        for (uint32_t i = 0u; i < 1000u; ++i) {
            if ((mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_RAWSTAT) &
                 MALI_GPU_IRQ_RESET_COMPLETED) != 0u) {
                done = true;
                break;
            }
            mtk_mali_delay(ops, 10u);
        }
    }

    if (!done) {
        return MTK_MALI_ERR_RESET_TIMEOUT;
    }

    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_CLEAR, MALI_GPU_IRQ_MASK_ALL);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_MMU_INT_MASK, 0u);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_MMU_INT_CLEAR, UINT32_C(0xFFFFFFFF));
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JOB_INT_MASK, 0u);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JOB_INT_CLEAR, UINT32_C(0xFFFFFFFF));
    return MTK_MALI_OK;
}

static inline int mtk_mali_gpu_probe_info(const MtkMaliOps *ops, MtkMaliGpuInfo *info) {
    if (!ops || !info) {
        return MTK_MALI_ERR_BAD_ARG;
    }
    memset(info, 0, sizeof(*info));
    const uint32_t gpu_id = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_ID);
    if (gpu_id == UINT32_C(0xFFFFFFFF) || gpu_id == 0u) {
        return MTK_MALI_ERR_NO_HW;
    }
    info->gpu_id = gpu_id;
    info->product_id = (uint16_t)(gpu_id >> 16);
    info->major = (uint8_t)((gpu_id >> 12) & 0xFu);
    info->minor = (uint8_t)((gpu_id >> 4) & 0xFFu);
    info->status = (uint8_t)(gpu_id & 0xFu);

    if (!mtk_mali_is_g57_product(info->product_id)) {
        return MTK_MALI_ERR_GPU_ID;
    }

    info->l2_features = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_L2_FEATURES);
    info->core_features = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_CORE_FEATURES);
    info->tiler_features = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_TILER_FEATURES);
    info->mem_features = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_MEM_FEATURES);
    info->mmu_features = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_MMU_FEATURES);
    info->va_bits = info->mmu_features & 0xFFu;
    info->pa_bits = (info->mmu_features >> 8) & 0xFFu;
    info->as_present = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_AS_PRESENT);
    info->js_present = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_JS_PRESENT);
    for (uint32_t j = 0u; j < 3u; ++j) {
        if ((info->js_present & (UINT32_C(1) << j)) != 0u) {
            info->js_features[j] = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_JS_FEATURES(j));
        }
    }
    info->max_threads = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_THREAD_MAX_THREADS);
    info->max_wg_size = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_THREAD_MAX_WG_SIZE);
    info->coherency_features = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_COHERENCY_FEATURES);

    info->shader_present =
        (uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_SHADER_PRESENT_LO) |
        ((uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_SHADER_PRESENT_HI) << 32);
    info->tiler_present =
        (uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_TILER_PRESENT_LO) |
        ((uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_TILER_PRESENT_HI) << 32);
    info->l2_present =
        (uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_L2_PRESENT_LO) |
        ((uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_L2_PRESENT_HI) << 32);
    info->stack_present =
        (uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_STACK_PRESENT_LO) |
        ((uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_STACK_PRESENT_HI) << 32);
    return MTK_MALI_OK;
}

static inline int mtk_mali_gpu_power_on_cores(const MtkMaliOps *ops, const MtkMaliGpuInfo *info) {
    if (!ops || !info || info->l2_present == 0u || info->shader_present == 0u) {
        return MTK_MALI_ERR_BAD_ARG;
    }

    /* Apply Mali-G57 Valhall Gen 1 JM quirks (panfrost_gpu.c:137-169). */
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_SHADER_CONFIG, MALI_SC_VAR_ALGORITHM);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_JM_CONFIG, MALI_JM_IDVS_GROUP_SIZE_DEFAULT);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_COHERENCY_ENABLE, MALI_COHERENCY_NONE);

    /* Power on L2 -> Shader -> Tiler (exact panfrost_gpu_power_on order). */
    const uint32_t l2_lo = (uint32_t)(info->l2_present & UINT32_C(0xFFFFFFFF));
    const uint32_t l2_hi = (uint32_t)(info->l2_present >> 32);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_L2_PWRON_LO, l2_lo);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_L2_PWRON_HI, l2_hi);
    bool ok = false;
    for (uint32_t i = 0u; i < 2000u; ++i) {
        if (mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_L2_READY_LO) == l2_lo &&
            mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_L2_READY_HI) == l2_hi) {
            ok = true;
            break;
        }
        mtk_mali_delay(ops, 10u);
    }
    if (!ok) {
        return MTK_MALI_ERR_CORE_PWR_TIMEOUT;
    }

    const uint32_t sh_lo = (uint32_t)(info->shader_present & UINT32_C(0xFFFFFFFF));
    const uint32_t sh_hi = (uint32_t)(info->shader_present >> 32);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_SHADER_PWRON_LO, sh_lo);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_SHADER_PWRON_HI, sh_hi);
    ok = false;
    for (uint32_t i = 0u; i < 2000u; ++i) {
        if (mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_SHADER_READY_LO) == sh_lo &&
            mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_SHADER_READY_HI) == sh_hi) {
            ok = true;
            break;
        }
        mtk_mali_delay(ops, 10u);
    }
    if (!ok) {
        return MTK_MALI_ERR_CORE_PWR_TIMEOUT;
    }

    if (info->tiler_present != 0u) {
        const uint32_t tl_lo = (uint32_t)(info->tiler_present & UINT32_C(0xFFFFFFFF));
        const uint32_t tl_hi = (uint32_t)(info->tiler_present >> 32);
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_TILER_PWRON_LO, tl_lo);
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_TILER_PWRON_HI, tl_hi);
        ok = false;
        for (uint32_t i = 0u; i < 1000u; ++i) {
            if (mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_TILER_READY_LO) == tl_lo &&
                mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_TILER_READY_HI) == tl_hi) {
                ok = true;
                break;
            }
            mtk_mali_delay(ops, 10u);
        }
        if (!ok) {
            return MTK_MALI_ERR_CORE_PWR_TIMEOUT;
        }
    }
    return MTK_MALI_OK;
}

static inline int mtk_mali_gpu_power_off_cores(const MtkMaliOps *ops, const MtkMaliGpuInfo *info) {
    if (!ops || !info) {
        return MTK_MALI_ERR_BAD_ARG;
    }
    int first_err = MTK_MALI_OK;

    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_SHADER_PWROFF_LO, (uint32_t)info->shader_present);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_SHADER_PWROFF_HI, (uint32_t)(info->shader_present >> 32));
    bool ok = false;
    for (uint32_t i = 0u; i < 2000u; ++i) {
        if (mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_SHADER_PWRTRANS_LO) == 0u &&
            mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_SHADER_PWRTRANS_HI) == 0u) {
            ok = true;
            break;
        }
        mtk_mali_delay(ops, 1u);
    }
    if (!ok) {
        first_err = MTK_MALI_ERR_CORE_PWR_TIMEOUT;
    }

    if (info->tiler_present != 0u) {
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_TILER_PWROFF_LO, (uint32_t)info->tiler_present);
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_TILER_PWROFF_HI, (uint32_t)(info->tiler_present >> 32));
        ok = false;
        for (uint32_t i = 0u; i < 2000u; ++i) {
            if (mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_TILER_PWRTRANS_LO) == 0u &&
                mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_TILER_PWRTRANS_HI) == 0u) {
                ok = true;
                break;
            }
            mtk_mali_delay(ops, 1u);
        }
        if (!ok && first_err == MTK_MALI_OK) {
            first_err = MTK_MALI_ERR_CORE_PWR_TIMEOUT;
        }
    }

    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_L2_PWROFF_LO, (uint32_t)info->l2_present);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_L2_PWROFF_HI, (uint32_t)(info->l2_present >> 32));
    ok = false;
    for (uint32_t i = 0u; i < 2000u; ++i) {
        if (mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_L2_PWRTRANS_LO) == 0u &&
            mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_L2_PWRTRANS_HI) == 0u) {
            ok = true;
            break;
        }
        mtk_mali_delay(ops, 1u);
    }
    if (!ok && first_err == MTK_MALI_OK) {
        first_err = MTK_MALI_ERR_CORE_PWR_TIMEOUT;
    }
    return first_err;
}

/* ============================================================================
 * 13. GPU MMU Address Space Hardware Operations (AS0..AS7, AARCH64_4K)
 * ============================================================================ */

static inline int mtk_mali_mmu_wait_ready(const MtkMaliOps *ops, uint32_t as_nr) {
    for (uint32_t i = 0u; i < 10000u; ++i) {
        if ((mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_AS_STATUS(as_nr)) &
             MALI_AS_STATUS_ACTIVE) == 0u) {
            return MTK_MALI_OK;
        }
        mtk_mali_delay(ops, 10u);
    }
    return MTK_MALI_ERR_MMU_TIMEOUT;
}

static inline int mtk_mali_mmu_cmd(const MtkMaliOps *ops, uint32_t as_nr, uint32_t cmd) {
    const int rc = mtk_mali_mmu_wait_ready(ops, as_nr);
    if (rc != MTK_MALI_OK) {
        return rc;
    }
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_COMMAND(as_nr), cmd);
    return MTK_MALI_OK;
}

static inline int mtk_mali_mmu_op_region(const MtkMaliOps *ops,
                                         uint32_t as_nr,
                                         uint64_t iova,
                                         uint64_t size,
                                         uint32_t cmd) {
    if (cmd != MALI_AS_COMMAND_UNLOCK) {
        const uint64_t lockaddr = mtk_mali_encode_lockaddr(iova, size);
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_LOCKADDR_LO(as_nr),
                      (uint32_t)(lockaddr & UINT32_C(0xFFFFFFFF)));
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_LOCKADDR_HI(as_nr),
                      (uint32_t)(lockaddr >> 32));
        const int lrc = mtk_mali_mmu_cmd(ops, as_nr, MALI_AS_COMMAND_LOCK);
        if (lrc != MTK_MALI_OK) {
            return lrc;
        }
    }
    const int crc = mtk_mali_mmu_cmd(ops, as_nr, cmd);
    if (crc != MTK_MALI_OK) {
        return crc;
    }
    return mtk_mali_mmu_wait_ready(ops, as_nr);
}

static inline int mtk_mali_mmu_enable_as(const MtkMaliOps *ops,
                                         uint32_t as_nr,
                                         const MtkMaliLpaeTable *pt,
                                         bool coherent) {
    if (!ops || !pt || as_nr >= 8u || (pt->pool_pa & UINT64_C(0xF)) != 0u) {
        return MTK_MALI_ERR_BAD_ARG;
    }

    int rc = mtk_mali_mmu_op_region(ops, as_nr, 0u, ~UINT64_C(0), MALI_AS_COMMAND_FLUSH_MEM);
    if (rc != MTK_MALI_OK) {
        return rc;
    }

    const uint64_t transtab = pt->pool_pa;
    const uint64_t memattr = mtk_mali_mair_to_memattr(MALI_ARM64_MAIR_DEFAULT, coherent);
    uint64_t transcfg = MALI_AS_TRANSCFG_ADRMODE_AARCH64_4K |
                        MALI_AS_TRANSCFG_INA_BITS(55u - pt->va_bits) |
                        MALI_AS_TRANSCFG_PTW_MEMATTR_WB |
                        MALI_AS_TRANSCFG_PTW_RA;
    if (coherent) {
        transcfg |= MALI_AS_TRANSCFG_PTW_SH_OS;
    }

    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_TRANSTAB_LO(as_nr), (uint32_t)transtab);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_TRANSTAB_HI(as_nr), (uint32_t)(transtab >> 32));
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_MEMATTR_LO(as_nr), (uint32_t)memattr);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_MEMATTR_HI(as_nr), (uint32_t)(memattr >> 32));
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_TRANSCFG_LO(as_nr), (uint32_t)transcfg);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_TRANSCFG_HI(as_nr), (uint32_t)(transcfg >> 32));

    rc = mtk_mali_mmu_cmd(ops, as_nr, MALI_AS_COMMAND_UPDATE);
    if (rc != MTK_MALI_OK) {
        return rc;
    }
    return mtk_mali_mmu_wait_ready(ops, as_nr);
}

static inline int mtk_mali_mmu_disable_as(const MtkMaliOps *ops, uint32_t as_nr) {
    if (!ops || as_nr >= 8u) {
        return MTK_MALI_ERR_BAD_ARG;
    }
    int rc = mtk_mali_mmu_op_region(ops, as_nr, 0u, ~UINT64_C(0), MALI_AS_COMMAND_FLUSH_MEM);
    if (rc != MTK_MALI_OK) {
        return rc;
    }
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_TRANSTAB_LO(as_nr), 0u);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_TRANSTAB_HI(as_nr), 0u);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_MEMATTR_LO(as_nr), 0u);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_MEMATTR_HI(as_nr), 0u);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_TRANSCFG_LO(as_nr),
                  (uint32_t)MALI_AS_TRANSCFG_ADRMODE_UNMAPPED);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_AS_TRANSCFG_HI(as_nr), 0u);
    rc = mtk_mali_mmu_cmd(ops, as_nr, MALI_AS_COMMAND_UPDATE);
    if (rc != MTK_MALI_OK) {
        return rc;
    }
    return mtk_mali_mmu_wait_ready(ops, as_nr);
}

/* ============================================================================
 * 14. Valhall JM WRITE_VALUE Hardware Self-Test Job (JS1 / JS2)
 *     Maps a single 4 KiB DMA page through AS0 (AARCH64_4K LPAE), chains:
 *       Job 1 (offset 0x000, 128B aligned): WRITE_VALUE IMMEDIATE_64 -> +0x200
 *       Job 2 (offset 0x080, 128B aligned): WRITE_VALUE CYCLE_COUNTER -> +0x208
 *     Submits on JS1 (or JS2), polls JOB_INT_RAWSTAT, and verifies both header
 *     DONE status (0x01), exact 64-bit magic, and non-zero GPU cycle counter!
 * ============================================================================ */

#define MALI_SELFTEST_JOB1_OFF          0x000u
#define MALI_SELFTEST_JOB2_OFF          0x080u
#define MALI_SELFTEST_MAGIC_OFF         0x200u
#define MALI_SELFTEST_CYCLES_OFF        0x208u

static inline int mtk_mali_run_write_value_selftest(const MtkMaliOps *ops,
                                                    uint32_t as_nr,
                                                    uint32_t js_slot,
                                                    MtkMaliLpaeTable *pt,
                                                    uint8_t *dma_va,
                                                    uint64_t dma_pa,
                                                    uint64_t test_iova,
                                                    uint64_t shader_present,
                                                    MtkMaliSelfTestResult *res) {
    if (!ops || !pt || !dma_va || !res || as_nr >= 8u || js_slot < 1u || js_slot > 2u ||
        (dma_pa & MALI_PAGE_MASK) != 0u || (test_iova & MALI_PAGE_MASK) != 0u) {
        return MTK_MALI_ERR_BAD_ARG;
    }

    memset(res, 0, sizeof(*res));
    res->js_slot = js_slot;
    const uint64_t t0 = mtk_mali_now(ops);

    /* Map the 4 KiB DMA page RW + Non-Cacheable + NoExec into AS0. */
    if (!mtk_mali_lpae_map_page(pt, test_iova, dma_pa,
                                MALI_MAP_READ | MALI_MAP_WRITE | MALI_MAP_NOEXEC)) {
        res->rc = MTK_MALI_ERR_MMU_MAP;
        return res->rc;
    }

    /* Populate the 2-job chain and target sentinels inside the 4 KiB DMA page. */
    memset(dma_va, 0, (size_t)MALI_PAGE_SIZE);
    MtkMaliV9WriteValueJob job1;
    MtkMaliV9WriteValueJob job2;
    mtk_mali_build_write_value_job(&job1,
                                   1u,
                                   0u,
                                   test_iova + MALI_SELFTEST_JOB2_OFF,
                                   test_iova + MALI_SELFTEST_MAGIC_OFF,
                                   MALI_V9_WRITE_VALUE_IMM_64,
                                   MALI_SELFTEST_MAGIC);
    mtk_mali_build_write_value_job(&job2,
                                   2u,
                                   1u,
                                   0u,
                                   test_iova + MALI_SELFTEST_CYCLES_OFF,
                                   MALI_V9_WRITE_VALUE_CYCLES,
                                   0u);
    memcpy(dma_va + MALI_SELFTEST_JOB1_OFF, &job1, sizeof(job1));
    memcpy(dma_va + MALI_SELFTEST_JOB2_OFF, &job2, sizeof(job2));
    const uint64_t sentinel = MALI_SELFTEST_SENTINEL;
    const uint64_t zero64 = 0u;
    memcpy(dma_va + MALI_SELFTEST_MAGIC_OFF, &sentinel, sizeof(sentinel));
    memcpy(dma_va + MALI_SELFTEST_CYCLES_OFF, &zero64, sizeof(zero64));

    /* Clean CPU D-cache for page-table pool AND self-test DMA page. */
    if (ops->cache_clean) {
        ops->cache_clean(ops->ctx, pt->pool_pa, (uint64_t)pt->used_pages * MALI_PAGE_SIZE);
        ops->cache_clean(ops->ctx, dma_pa, MALI_PAGE_SIZE);
    }

    /* Flush GPU MMU TLB for test_iova. */
    int rc = mtk_mali_mmu_op_region(ops, as_nr, test_iova, MALI_PAGE_SIZE,
                                    MALI_AS_COMMAND_FLUSH_PT);
    if (rc != MTK_MALI_OK) {
        res->rc = rc;
        return rc;
    }

    /* Clear stale job/mmu/gpu raw interrupt bits and start GPU cycle counter. */
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JOB_INT_CLEAR, MALI_JOB_INT_JS_MASK(js_slot));
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_MMU_INT_CLEAR, UINT32_C(0xFFFFFFFF));
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_CLEAR,
                  MALI_GPU_IRQ_FAULT | MALI_GPU_IRQ_MULTIPLE_FAULT);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_CMD, MALI_GPU_CMD_CYCLE_COUNT_START);

    /* Submit job chain to JS_NEXT registers (exact panfrost_job_hw_submit sequence). */
    const uint64_t head = test_iova + MALI_SELFTEST_JOB1_OFF;
    const uint64_t affinity = (shader_present != 0u) ? shader_present : UINT64_C(1);
    const uint32_t cfg = (as_nr & 0xFu) |
                         MALI_JS_CONFIG_THREAD_PRI(8u) |
                         MALI_JS_CONFIG_START_FLUSH_CI |
                         MALI_JS_CONFIG_END_FLUSH_CI;
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_HEAD_NEXT_LO(js_slot), (uint32_t)head);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_HEAD_NEXT_HI(js_slot), (uint32_t)(head >> 32));
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_AFFINITY_NEXT_LO(js_slot), (uint32_t)affinity);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_AFFINITY_NEXT_HI(js_slot),
                  (uint32_t)(affinity >> 32));
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_CONFIG_NEXT(js_slot), cfg);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_COMMAND_NEXT(js_slot), MALI_JS_COMMAND_START);

    /* Poll JOB_INT_RAWSTAT (up to 100 ms in 10 us steps). */
    const uint32_t js_mask = MALI_JOB_INT_JS_MASK(js_slot);
    uint32_t rawstat = 0u;
    bool completed = false;
    for (uint32_t i = 0u; i < 10000u; ++i) {
        rawstat = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_JOB_INT_RAWSTAT);
        if ((rawstat & js_mask) != 0u) {
            completed = true;
            break;
        }
        mtk_mali_delay(ops, 10u);
    }

    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_CMD, MALI_GPU_CMD_CYCLE_COUNT_STOP);
    res->elapsed_us = mtk_mali_now(ops) - t0;
    res->job_rawstat = rawstat;
    res->mmu_rawstat = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_MMU_INT_RAWSTAT);
    res->gpu_rawstat = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_RAWSTAT);
    res->js_status = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_JS_STATUS(js_slot));
    res->as_fault_status = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_AS_FAULTSTATUS(as_nr));
    res->as_fault_address =
        (uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_AS_FAULTADDRESS_LO(as_nr)) |
        ((uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_AS_FAULTADDRESS_HI(as_nr)) << 32);

    if (completed) {
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JOB_INT_CLEAR, rawstat & js_mask);
    } else {
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_COMMAND(js_slot), MALI_JS_COMMAND_HARD_STOP);
    }

    if (ops->cache_invalidate) {
        ops->cache_invalidate(ops->ctx, dma_pa, MALI_PAGE_SIZE);
    }

    MtkMaliV9WriteValueJob out1;
    MtkMaliV9WriteValueJob out2;
    memcpy(&out1, dma_va + MALI_SELFTEST_JOB1_OFF, sizeof(out1));
    memcpy(&out2, dma_va + MALI_SELFTEST_JOB2_OFF, sizeof(out2));
    res->job1_status = out1.exception_status;
    res->job2_status = out2.exception_status;
    memcpy(&res->observed_magic, dma_va + MALI_SELFTEST_MAGIC_OFF, sizeof(res->observed_magic));
    memcpy(&res->observed_cycles, dma_va + MALI_SELFTEST_CYCLES_OFF, sizeof(res->observed_cycles));

    if (!completed) {
        res->rc = MTK_MALI_ERR_JOB_TIMEOUT;
        return res->rc;
    }
    if ((rawstat & MALI_JOB_INT_ERR(js_slot)) != 0u ||
        (rawstat & MALI_JOB_INT_DONE(js_slot)) == 0u ||
        res->mmu_rawstat != 0u) {
        res->rc = MTK_MALI_ERR_JOB_FAULT;
        return res->rc;
    }
    if (res->job1_status != MALI_EXCEPTION_DONE ||
        res->job2_status != MALI_EXCEPTION_DONE ||
        res->observed_magic != MALI_SELFTEST_MAGIC ||
        res->observed_cycles == 0u) {
        res->rc = MTK_MALI_ERR_SELFTEST_VERIFY;
        return res->rc;
    }

    res->rc = MTK_MALI_OK;
    return MTK_MALI_OK;
}

/* ============================================================================
 * 15. Phase-2 Multi-AS Pool, Per-Client GPU VA Allocator, 3-Slot JM Submit
 *     (JS0 Fragment / JS1 Vertex+Tiler+Compute / JS2 Compute) & Hang Recovery
 * ============================================================================ */

#define MTK_MALI_MAX_AS                 8u
#define MTK_MALI_VA_MAX_EXTENTS         256u
#define MTK_MALI_VA_MAX_ALIGN           (UINT64_C(2) * 1024u * 1024u)

typedef struct MtkMaliAsPool {
    uint32_t present_mask;   /* Bitmask of hardware-present AS slots (e.g. 0xFF) */
    uint32_t active_mask;    /* Bitmask of currently allocated AS slots */
} MtkMaliAsPool;

static inline uint32_t mtk_mali_popcount32(uint32_t v) {
    uint32_t c = 0u;
    while (v != 0u) {
        c += (v & 1u);
        v >>= 1;
    }
    return c;
}

static inline void mtk_mali_as_pool_init(MtkMaliAsPool *pool, uint32_t as_present_mask) {
    if (!pool) {
        return;
    }
    pool->present_mask = as_present_mask & UINT32_C(0xFF);
    pool->active_mask = 0u;
}

static inline bool mtk_mali_as_pool_alloc(MtkMaliAsPool *pool, uint32_t *out_as) {
    if (!pool || !out_as) {
        return false;
    }
    const uint32_t avail = pool->present_mask & (~pool->active_mask);
    if (avail == 0u) {
        return false;
    }
    for (uint32_t i = 0u; i < MTK_MALI_MAX_AS; ++i) {
        const uint32_t bit = UINT32_C(1) << i;
        if ((avail & bit) != 0u) {
            pool->active_mask |= bit;
            *out_as = i;
            return true;
        }
    }
    return false;
}

static inline bool mtk_mali_as_pool_free(MtkMaliAsPool *pool, uint32_t as_nr) {
    if (!pool || as_nr >= MTK_MALI_MAX_AS) {
        return false;
    }
    const uint32_t bit = UINT32_C(1) << as_nr;
    if ((pool->active_mask & bit) == 0u) {
        return false;
    }
    pool->active_mask &= ~bit;
    return true;
}

static inline bool mtk_mali_as_pool_in_use(const MtkMaliAsPool *pool, uint32_t as_nr) {
    if (!pool || as_nr >= MTK_MALI_MAX_AS) {
        return false;
    }
    return (pool->active_mask & (UINT32_C(1) << as_nr)) != 0u;
}

static inline uint32_t mtk_mali_as_pool_count_free(const MtkMaliAsPool *pool) {
    if (!pool) {
        return 0u;
    }
    return mtk_mali_popcount32(pool->present_mask & (~pool->active_mask));
}

typedef struct MtkMaliVaExtent {
    uint64_t start;
    uint64_t size;
} MtkMaliVaExtent;

typedef struct MtkMaliVaAllocator {
    uint64_t        base;
    uint64_t        limit;        /* Exclusive end: base + total_size */
    uint64_t        used_bytes;
    uint32_t        count;
    MtkMaliVaExtent extents[MTK_MALI_VA_MAX_EXTENTS];  /* Sorted by start */
} MtkMaliVaAllocator;

static inline bool mtk_mali_va_init(MtkMaliVaAllocator *alloc, uint64_t base, uint64_t total_size) {
    if (!alloc || total_size == 0u || (base & MALI_PAGE_MASK) != 0u ||
        (total_size & MALI_PAGE_MASK) != 0u || total_size > (~UINT64_C(0) - base)) {
        return false;
    }
    memset(alloc, 0, sizeof(*alloc));
    alloc->base = base;
    alloc->limit = base + total_size;
    return true;
}

static inline bool mtk_mali_va_align_up(uint64_t val, uint64_t align, uint64_t *out) {
    if (align == 0u || (align & (align - 1u)) != 0u) {
        return false;
    }
    const uint64_t mask = align - 1u;
    if (val > (~UINT64_C(0) - mask)) {
        return false;
    }
    *out = (val + mask) & (~mask);
    return true;
}

static inline bool mtk_mali_va_alloc(MtkMaliVaAllocator *alloc,
                                     uint64_t size,
                                     uint64_t align,
                                     uint64_t *out_iova) {
    if (!alloc || !out_iova || size == 0u || (size & MALI_PAGE_MASK) != 0u ||
        alloc->count >= MTK_MALI_VA_MAX_EXTENTS) {
        return false;
    }
    if (align == 0u) {
        align = MALI_PAGE_SIZE;
    }
    if (align < MALI_PAGE_SIZE || align > MTK_MALI_VA_MAX_ALIGN ||
        (align & (align - 1u)) != 0u) {
        return false;
    }

    uint64_t cursor = alloc->base;
    for (uint32_t i = 0u; i <= alloc->count; ++i) {
        const uint64_t gap_end = (i < alloc->count) ? alloc->extents[i].start : alloc->limit;
        uint64_t cand = 0u;
        if (!mtk_mali_va_align_up(cursor, align, &cand)) {
            return false;
        }
        if (cand <= gap_end && size <= (gap_end - cand)) {
            /* Insert sorted at index i. */
            for (uint32_t j = alloc->count; j > i; --j) {
                alloc->extents[j] = alloc->extents[j - 1u];
            }
            alloc->extents[i].start = cand;
            alloc->extents[i].size = size;
            alloc->count++;
            alloc->used_bytes += size;
            *out_iova = cand;
            return true;
        }
        if (i < alloc->count) {
            cursor = alloc->extents[i].start + alloc->extents[i].size;
        }
    }
    return false;
}

static inline bool mtk_mali_va_free(MtkMaliVaAllocator *alloc, uint64_t iova, uint64_t size) {
    if (!alloc || size == 0u) {
        return false;
    }
    for (uint32_t i = 0u; i < alloc->count; ++i) {
        if (alloc->extents[i].start == iova && alloc->extents[i].size == size) {
            for (uint32_t j = i; j + 1u < alloc->count; ++j) {
                alloc->extents[j] = alloc->extents[j + 1u];
            }
            alloc->count--;
            alloc->used_bytes -= size;
            return true;
        }
    }
    return false;
}

static inline bool mtk_mali_va_contains(const MtkMaliVaAllocator *alloc,
                                        uint64_t iova,
                                        uint64_t size) {
    if (!alloc || size == 0u || size > (~UINT64_C(0) - iova)) {
        return false;
    }
    const uint64_t end = iova + size;
    for (uint32_t i = 0u; i < alloc->count; ++i) {
        const uint64_t es = alloc->extents[i].start;
        const uint64_t ee = es + alloc->extents[i].size;
        if (iova >= es && end <= ee) {
            return true;
        }
    }
    return false;
}

typedef struct MtkMaliJmResult {
    int      rc;
    uint32_t js_slot;
    uint32_t as_nr;
    uint32_t job_rawstat;
    uint32_t mmu_rawstat;
    uint32_t gpu_rawstat;
    uint32_t js_status;
    uint32_t as_fault_status;
    uint64_t as_fault_address;
    uint64_t gpu_cycles;
    uint64_t elapsed_us;
    bool     recovered;
} MtkMaliJmResult;

static inline uint64_t mtk_mali_read_cycle_count(const MtkMaliOps *ops) {
    if (!ops || !ops->mmio_read32) {
        return 0u;
    }
    uint32_t hi1 = 0u, lo = 0u, hi2 = 0u;
    for (uint32_t tries = 0u; tries < 4u; ++tries) {
        hi1 = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_CYCLE_COUNT_HI);
        lo = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_CYCLE_COUNT_LO);
        hi2 = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_CYCLE_COUNT_HI);
        if (hi1 == hi2) {
            break;
        }
    }
    return ((uint64_t)hi2 << 32) | (uint64_t)lo;
}

static inline int mtk_mali_gpu_clean_inv_caches(const MtkMaliOps *ops) {
    if (!ops) {
        return MTK_MALI_ERR_BAD_ARG;
    }
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_CLEAR, MALI_GPU_IRQ_CLEAN_CACHES_DONE);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_CMD, MALI_GPU_CMD_CLEAN_INV_CACHES);
    for (uint32_t i = 0u; i < 2000u; ++i) {
        if ((mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_RAWSTAT) &
             MALI_GPU_IRQ_CLEAN_CACHES_DONE) != 0u) {
            mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_CLEAR,
                          MALI_GPU_IRQ_CLEAN_CACHES_DONE);
            return MTK_MALI_OK;
        }
        mtk_mali_delay(ops, 5u);
    }
    return MTK_MALI_ERR_MMU_TIMEOUT;
}

/* Submit a 128B-aligned Valhall v9 JM job chain on JS0 (fragment), JS1 (vertex/tiler/compute),
 * or JS2 (compute) inside address space as_nr, and poll until completion, fault, or timeout. */
static inline int mtk_mali_jm_submit_chain(const MtkMaliOps *ops,
                                           uint32_t as_nr,
                                           uint32_t js_slot,
                                           uint64_t head_iova,
                                           uint64_t affinity,
                                           uint32_t timeout_us,
                                           bool flush_l2,
                                           MtkMaliJmResult *res) {
    if (!ops || !res || as_nr >= MTK_MALI_MAX_AS || js_slot > 2u ||
        head_iova == 0u || (head_iova & (MALI_V9_JOB_ALIGN - 1u)) != 0u) {
        return MTK_MALI_ERR_BAD_ARG;
    }

    memset(res, 0, sizeof(*res));
    res->js_slot = js_slot;
    res->as_nr = as_nr;

    const uint32_t eff_timeout = (timeout_us == 0u) ? 500000u :
                                 ((timeout_us > 2000000u) ? 2000000u : timeout_us);
    const uint64_t t0 = mtk_mali_now(ops);

    if (flush_l2) {
        (void)mtk_mali_gpu_clean_inv_caches(ops);
    }

    const uint32_t js_mask = MALI_JOB_INT_JS_MASK(js_slot);
    const uint32_t mmu_as_mask = (UINT32_C(1) << as_nr) | (UINT32_C(1) << (as_nr + 16u));

    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JOB_INT_CLEAR, js_mask);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_MMU_INT_CLEAR, mmu_as_mask);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_CLEAR,
                  MALI_GPU_IRQ_FAULT | MALI_GPU_IRQ_MULTIPLE_FAULT);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_CMD, MALI_GPU_CMD_CYCLE_COUNT_START);

    const uint64_t eff_aff = (affinity != 0u) ? affinity : UINT64_C(1);
    const uint32_t cfg = (as_nr & 0xFu) |
                         MALI_JS_CONFIG_THREAD_PRI(8u) |
                         MALI_JS_CONFIG_START_FLUSH_CI |
                         MALI_JS_CONFIG_END_FLUSH_CI;
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_HEAD_NEXT_LO(js_slot), (uint32_t)head_iova);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_HEAD_NEXT_HI(js_slot),
                  (uint32_t)(head_iova >> 32));
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_AFFINITY_NEXT_LO(js_slot), (uint32_t)eff_aff);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_AFFINITY_NEXT_HI(js_slot),
                  (uint32_t)(eff_aff >> 32));
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_CONFIG_NEXT(js_slot), cfg);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_COMMAND_NEXT(js_slot), MALI_JS_COMMAND_START);

    const uint32_t poll_step_us = 10u;
    const uint32_t max_iters = (eff_timeout + poll_step_us - 1u) / poll_step_us;
    uint32_t job_raw = 0u;
    uint32_t mmu_raw = 0u;
    bool completed = false;
    bool mmu_faulted = false;

    for (uint32_t i = 0u; i < max_iters; ++i) {
        job_raw = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_JOB_INT_RAWSTAT);
        if ((job_raw & js_mask) != 0u) {
            completed = true;
            break;
        }
        mmu_raw = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_MMU_INT_RAWSTAT);
        if ((mmu_raw & mmu_as_mask) != 0u) {
            mmu_faulted = true;
            break;
        }
        const uint64_t now = mtk_mali_now(ops);
        if (now > t0 && (now - t0) >= (uint64_t)eff_timeout) {
            break;
        }
        mtk_mali_delay(ops, poll_step_us);
    }

    res->gpu_cycles = mtk_mali_read_cycle_count(ops);
    mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_GPU_CMD, MALI_GPU_CMD_CYCLE_COUNT_STOP);

    res->elapsed_us = mtk_mali_now(ops) - t0;
    res->job_rawstat = job_raw;
    res->mmu_rawstat = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_MMU_INT_RAWSTAT);
    res->gpu_rawstat = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_GPU_INT_RAWSTAT);
    res->js_status = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_JS_STATUS(js_slot));
    res->as_fault_status = mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_AS_FAULTSTATUS(as_nr));
    res->as_fault_address =
        (uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_AS_FAULTADDRESS_LO(as_nr)) |
        ((uint64_t)mtk_mali_rd32(ops, MTK_MALI_REG_GPU, MALI_AS_FAULTADDRESS_HI(as_nr)) << 32);

    if (completed) {
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JOB_INT_CLEAR, job_raw & js_mask);
    }
    if (res->mmu_rawstat != 0u) {
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_MMU_INT_CLEAR, res->mmu_rawstat);
    }

    if (mmu_faulted || (res->mmu_rawstat & mmu_as_mask) != 0u) {
        res->rc = MTK_MALI_ERR_JOB_FAULT;
        return res->rc;
    }
    if (!completed) {
        res->rc = MTK_MALI_ERR_JOB_TIMEOUT;
        return res->rc;
    }
    if ((job_raw & MALI_JOB_INT_ERR(js_slot)) != 0u ||
        (job_raw & MALI_JOB_INT_DONE(js_slot)) == 0u) {
        res->rc = MTK_MALI_ERR_JOB_FAULT;
        return res->rc;
    }

    res->rc = MTK_MALI_OK;
    return MTK_MALI_OK;
}

/* Hang/fault recovery: issue HARD_STOP on stalled slot(s), soft-reset GPU (with
 * automatic hard-reset fallback), re-apply G57 quirks, and re-power L2/Shader/Tiler.
 * Caller must re-enable active client AS tables via mtk_mali_mmu_enable_as(). */
static inline int mtk_mali_gpu_recover_from_hang(const MtkMaliOps *ops,
                                                 const MtkMaliGpuInfo *info,
                                                 uint32_t failed_js_slot) {
    if (!ops || !info) {
        return MTK_MALI_ERR_BAD_ARG;
    }
    if (failed_js_slot <= 2u) {
        mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_COMMAND(failed_js_slot),
                      MALI_JS_COMMAND_HARD_STOP);
        for (uint32_t i = 0u; i < 500u; ++i) {
            const uint32_t st = mtk_mali_rd32(ops, MTK_MALI_REG_GPU,
                                              MALI_JS_STATUS(failed_js_slot));
            if (st != MALI_JS_STATUS_ACTIVE) {
                break;
            }
            mtk_mali_delay(ops, 10u);
        }
    } else {
        for (uint32_t j = 0u; j < 3u; ++j) {
            mtk_mali_wr32(ops, MTK_MALI_REG_GPU, MALI_JS_COMMAND(j), MALI_JS_COMMAND_HARD_STOP);
        }
        mtk_mali_delay(ops, 50u);
    }

    int rc = mtk_mali_gpu_soft_reset(ops);
    if (rc != MTK_MALI_OK) {
        return rc;
    }
    return mtk_mali_gpu_power_on_cores(ops, info);
}

#ifdef __cplusplus
}
#endif

#endif  /* CPDAY11_MTK_MALI_HW_H */
