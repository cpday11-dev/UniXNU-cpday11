/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Coolpad CPDAY11 (MediaTek MT6789 / SOC2_2 + MT6631/MT6635) Shared CONNSYS
 * Core Protocol, Hardware Power/EMI/PMIC/A-Die Sequence, STP Framing, WMT
 * Command Builders, and Public Kernel C ABI.
 *
 * Pure C11 / C++20 header with zero XNU dependencies and zero floating-point
 * arithmetic (-mgeneral-regs-only safe) so host ASan/UBSan tests exercise every
 * register write, EMI guard, STP parser/CRC-16/ARC path, and WMT command.
 *
 * Shared by both NativeMtkWifi (Wi-Fi) and NativeMtkBluetooth (BT).
 *
 * Hardware ABI verified against Coolpad CPDAY11 Linux 7.4 mainline CONNSYS:
 *   - work/connsys_patches/0003-soc-mediatek-add-MT6789-CONNSYS-core-BTIF-STP-and-WM.patch
 *   - nura/mtk_g99-mainline/drivers/pmdomain/mediatek/mt6789-pm-domains.h (POWER_DOMAIN_CONN)
 *   - nura/mtk_g99-mainline/drivers/clk/mediatek/clk-mt6789-infra_ao.c (CCIF4_AP, BTIF)
 *   - nura/mtk_g99-mainline/include/linux/mfd/mt6358/registers.h (VCN18/28/33/VS2)
 */
#ifndef MTK_CONNSYS_H
#define MTK_CONNSYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
#define MTK_CONNSYS_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define MTK_CONNSYS_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* =========================================================================
 * MT6789 CONNSYS MMIO Physical Windows & EMI Carveouts (CPDAY11)
 * ========================================================================= */
#define MTK_CONNSYS_MCU_PHYS            0x18002000ULL /* CONN_MCU_CONFIG */
#define MTK_CONNSYS_HIF_PDMA_PHYS       0x18004000ULL /* CONN_HIF_PDMA */
#define MTK_CONNSYS_HIF_ON_PHYS         0x18007000ULL /* CONN_HIF_ON (HOST_CSR) */
#define MTK_CONNSYS_MCU_BTIF0_PHYS      0x180A2000ULL /* CONN_MCU_BTIF0 */
#define MTK_CONNSYS_TOP_MISC_OFF_PHYS   0x180B1000ULL /* CONN_TOP_MISC_OFF */
#define MTK_CONNSYS_RGU_ON_PHYS         0x180C0000ULL /* CONN_RGU_ON */
#define MTK_CONNSYS_TOP_MISC_ON_PHYS    0x180C1000ULL /* CONN_TOP_MISC_ON */
#define MTK_CONNSYS_RF_SPI_PHYS         0x180C6000ULL /* CONN_RF_SPI */

#define MTK_CONNSYS_INFRACFG_PHYS       0x10001000ULL /* INFRACFG_AO */
#define MTK_CONNSYS_PERICFG_PHYS        0x10003000ULL /* PERICFG */
#define MTK_CONNSYS_GPIO_PHYS           0x10005000ULL /* PIO / GPIO */
#define MTK_CONNSYS_SPM_PHYS            0x10006000ULL /* SPM / SCPSYS */
#define MTK_CONNSYS_TOPRGU_PHYS         0x10007000ULL /* TOPRGU / AP_RGU */
#define MTK_CONNSYS_AP_PCCIF4_PHYS      0x1024C000ULL /* AP_PCCIF4 */
#define MTK_CONNSYS_BTIF_PHYS           0x1100C000ULL /* AP BTIF (PIO fallback) */
#define MTK_CONNSYS_IOCFG_RT_PHYS       0x11EA0000ULL /* IOCFG_RT */
#define MTK_CONNSYS_MMIO_PAGE_SIZE      0x00001000ULL

/* BL31/LK EMI MPU locked carveouts on Coolpad CPDAY11:
 *   Region 27: CONNSYS shared EMI   0x7F000000 .. 0x7F500000 (5 MiB)
 *   Region 18: Wi-Fi WPDMA EMI pool 0xBE000000 .. 0xBE600000 (6 MiB) */
#define MTK_CONNSYS_EMI_PHYS            0x7F000000ULL
#define MTK_CONNSYS_EMI_SIZE            0x00500000U
#define MTK_CONNSYS_WIFI_EMI_PHYS       0xBE000000ULL
#define MTK_CONNSYS_WIFI_EMI_SIZE       0x00600000U

/* CONNSYS 5 MiB EMI layout (FW base 0xF0000000) */
#define MTK_CONNSYS_EMI_FW_BASE         0xF0000000U
#define MTK_CONNSYS_EMI_MCU_PATCH_OFF   0x000000U
#define MTK_CONNSYS_EMI_MET_OFF         0x050000U
#define MTK_CONNSYS_EMI_LOG_OFF         0x058000U
#define MTK_CONNSYS_EMI_LOG_SIZE        0x030000U
#define MTK_CONNSYS_EMI_COREDUMP_OFF    0x088000U
#define MTK_CONNSYS_EMI_COREDUMP_SIZE   0x0C8000U
#define MTK_CONNSYS_EMI_BT_PATCH_OFF    0x170000U
#define MTK_CONNSYS_EMI_WIFI_PATCH_OFF  0x2A0000U

#define MTK_CONNSYS_CONNLOG_AP_STATE    0x020U
#define MTK_CONNSYS_CONNLOG_IRQ_CNT     0x030U
#define MTK_CONNSYS_CONNLOG_READY_PAT   0x038U
#define MTK_CONNSYS_OUTBAND_ASSERT_OFF  0x030U
#define MTK_CONNSYS_OUTBAND_ASSERT_MAG  0x19B30BB1U
#define MTK_CONNSYS_BT_BUILDTIME_OFF    0x300U
#define MTK_CONNSYS_WIFI_BUILDTIME_OFF  0x310U
#define MTK_CONNSYS_MCU_BUILDTIME_OFF   0x320U

/* A-die & D-die hardware identifiers */
#define MTK_CONNSYS_ADIE_MT6631         0x6631U /* CPDAY11 stock A-die, flavor 'd' */
#define MTK_CONNSYS_ADIE_MT6635         0x6635U /* Alternate A-die, flavor 'e' */
#define MTK_CONNSYS_HW_VER_EXPECTED     0x100C0000U

/* =========================================================================
 * Register Offsets (MT6789 CONNSYS, SPM CONN PD, INFRA_AO, TOPRGU, PMIC)
 * ========================================================================= */
/* CONN_MCU_CONFIG (0x18002000) */
#define MTK_MCU_HW_VER                  0x000U
#define MTK_MCU_FW_VER                  0x004U
#define MTK_MCU_CONN2AP_SW_IRQ_CLR      0x14CU
#define MTK_MCU_CONN2AP_SW_IRQ_STA      0x150U
#define MTK_MCU_SW_DBG_CTL              0x16CU
#define MTK_MCU_BUSHANGCR               0x440U
#define MTK_MCU_BT_EMI_ENTRY_ADDR       0x504U
#define MTK_MCU_WF_EMI_ENTRY_ADDR       0x508U
#define MTK_MCU_COM_REG0                0x600U
#define MTK_MCU_COM_REG0_IDLE_MAGIC     0x00001D1EU

/* TOPRGU (0x10007000) */
#define MTK_TOPRGU_WDT_SWSYSRST         0x018U
#define MTK_TOPRGU_SWSYSRST_KEY         0x88000000U
#define MTK_TOPRGU_SWSYSRST_CONN_BIT    (1U << 12)
#define MTK_TOPRGU_SWSYSRST_MASK        (0xFF000000U | MTK_TOPRGU_SWSYSRST_CONN_BIT)

/* SPM (0x10006000) — MT6789_POWER_DOMAIN_CONN (mt6789-pm-domains.h:35) */
#define MTK_SPM_POWERON_CONFIG_EN       0x000U
#define MTK_SPM_POWERON_CONFIG_KEY      0x0B160001U
#define MTK_SPM_POWERON_CONFIG_MASK     0xFFFF0001U
#define MTK_SPM_PWR_STATUS              0x16CU
#define MTK_SPM_PWR_STATUS_2ND          0x170U
#define MTK_SPM_CONN_PWR_CON            0x304U
#define MTK_SPM_CONN_STA_BIT            (1U << 1)
#define MTK_SPM_PWR_RST_B               (1U << 0)
#define MTK_SPM_PWR_ISO                 (1U << 1)
#define MTK_SPM_PWR_ON                  (1U << 2)
#define MTK_SPM_PWR_ON_2ND              (1U << 3)
#define MTK_SPM_PWR_CLK_DIS             (1U << 4)

/* INFRACFG_AO (0x10001000) — clocks, bus protection, EMI remap */
#define MTK_INFRA_CG0_SET               0x080U
#define MTK_INFRA_CG0_CLR               0x084U
#define MTK_INFRA_CG0_STA               0x090U
#define MTK_INFRA_CG0_BTIF_BIT          (1U << 31) /* CLK_IFRAO_BTIF */
#define MTK_INFRA_CG3_SET               0x0C0U
#define MTK_INFRA_CG3_CLR               0x0C4U
#define MTK_INFRA_CG3_STA               0x0C8U
#define MTK_INFRA_CG3_CCIF4_AP_BIT      (1U << 28) /* CLK_IFRAO_CCIF4_AP */

#define MTK_INFRA_TOPAXI_PROT0_STA1     0x228U
#define MTK_INFRA_TOPAXI_PROT1_STA1     0x258U
#define MTK_INFRA_TOPAXI_PROT0_SET      0x2A0U
#define MTK_INFRA_TOPAXI_PROT0_CLR      0x2A4U
#define MTK_INFRA_TOPAXI_PROT1_SET      0x2A8U
#define MTK_INFRA_TOPAXI_PROT1_CLR      0x2ACU
#define MTK_INFRA_CONN_PROT0_STEP1      0x00042000U
#define MTK_INFRA_CONN_PROT0_STEP2      0x00004000U
#define MTK_INFRA_CONN_PROT1_STEP3      0x00000400U

#define MTK_INFRA_EMI_MAPPING           0x380U
#define MTK_INFRA_EMI_PERI_MAPPING      0x388U
#define MTK_INFRA_EMI_AP_MD_MAPPING     0x39CU
#define MTK_INFRA_EMI_REMAP_MASK        0x000FFFFFU
#define MTK_INFRA_CON_STA_REG           0xC14U
#define MTK_INFRA_AP2CONN_OSC_EN        0xF00U

/* CONN_HIF_ON (0x18007000) */
#define MTK_HIF_ON_CLOCK_CHECK          0x000U
#define MTK_HIF_ON_CLOCK_CHECK_VAL      0x00030000U
#define MTK_HIF_ON_HCLK_BIT             (1U << 16)
#define MTK_HIF_ON_OSCCLK_BIT           (1U << 17)
#define MTK_HIF_ON_CFG_RSV              0x01CU
#define MTK_HIF_ON_CFG_RSV_CPU_RST_B    (1U << 7)
#define MTK_HIF_ON_SLEEP_CNT_CTRL       0x058U
#define MTK_HIF_ON_CPUPCR               0x104U

/* CONN_TOP_MISC_OFF (0x180B1000) */
#define MTK_TOP_MISC_OFF_CONNSYS_VER    0x010U
#define MTK_TOP_MISC_OFF_CONNSYS_CFG    0x01CU

/* CONN_TOP_MISC_ON (0x180C1000) */
#define MTK_TOP_MISC_ON_RSV             0x130U
#define MTK_TOP_MISC_ON_RSV_ADIE_6631   (1U << 8)
#define MTK_TOP_MISC_ON_EMI_SLPPROT_EN  0x168U
#define MTK_TOP_MISC_ON_OSC_CTL         0x200U
#define MTK_TOP_MISC_ON_OSC_CTL_2       0x204U
#define MTK_TOP_MISC_ON_RC_OSC_CTL_0    0x240U
#define MTK_TOP_MISC_ON_ADIE_CTL        0x500U

/* CONN_HIF_PDMA (0x18004000) */
#define MTK_HIF_PDMA_AXI_RREADY         0x154U
#define MTK_HIF_PDMA_AXI_RREADY_HIGH    (1U << 1)

/* AP_PCCIF4 (0x1024C000) */
#define MTK_AP_PCCIF4_ACK               0x014U

/* CONN_RGU_ON (0x180C0000) */
#define MTK_CONN_RGU_MCUSYS_DLY_CTL     0x284U

/* CONN_RF_SPI (0x180C6000) */
#define MTK_RF_SPI_STA                  0x000U
#define MTK_RF_SPI_TOP_ADDR             0x050U
#define MTK_RF_SPI_TOP_WDAT             0x054U
#define MTK_RF_SPI_TOP_RDAT             0x058U
#define MTK_RF_SPI_ADIE_6631_ADDR       0x0000B024U
#define MTK_RF_SPI_ADIE_6635_ADDR       0x0000B02CU

/* CONN_MCU_BTIF0 (0x180A2000) & AP BTIF PIO (0x1100C000) */
#define MTK_CONN_MCU_BTIF_WAK           0x064U
#define MTK_AP_BTIF_RBR_THR             0x000U
#define MTK_AP_BTIF_IER                 0x004U
#define MTK_AP_BTIF_FIFOCTRL            0x008U
#define MTK_AP_BTIF_LSR                 0x014U
#define MTK_AP_BTIF_LSR_DR              (1U << 0)
#define MTK_AP_BTIF_LSR_THRE            (1U << 5)
#define MTK_AP_BTIF_SLEEP_EN            0x048U
#define MTK_AP_BTIF_DMA_EN              0x04CU
#define MTK_AP_BTIF_TRI_LVL             0x060U
#define MTK_AP_BTIF_WAK                 0x064U
#define MTK_AP_BTIF_HANDSHAKE           0x06CU

/* GPIO (0x10005000) & IOCFG_RT (0x11EA0000) */
#define MTK_CONNSYS_GPIO_DIR2           0x020U
#define MTK_CONNSYS_GPIO_DIR5_SET       0x054U
#define MTK_CONNSYS_GPIO_DOUT2          0x120U
#define MTK_CONNSYS_GPIO_DOUT5_SET      0x154U
#define MTK_CONNSYS_GPIO_MODE8          0x380U
#define MTK_CONNSYS_GPIO_MODE22         0x460U
#define MTK_CONNSYS_GPIO_MODE23         0x470U
#define MTK_CONNSYS_IOCFG_RT_DRV_CFG1   0x010U

/* MT6358 / MT6366 PMIC CONNSYS regulator registers (via mtk_pwrap) */
#define MTK_PMIC_VCN18_EN               0x1C58U
#define MTK_PMIC_VCN18_OP_EN            0x1C5AU
#define MTK_PMIC_VCN18_HW0_OP_CFG       0x1C60U
#define MTK_PMIC_VCN33_EN_0             0x1D1CU
#define MTK_PMIC_VCN33_OP_EN            0x1D1EU
#define MTK_PMIC_VCN33_HW0_OP_CFG       0x1D24U
#define MTK_PMIC_VCN33_EN_1             0x1D2AU
#define MTK_PMIC_VCN28_EN               0x1D88U
#define MTK_PMIC_VCN28_OP_EN            0x1D8AU
#define MTK_PMIC_VCN28_OP_EN_SET        0x1D8CU
#define MTK_PMIC_VCN28_OP_EN_CLR        0x1D8EU
#define MTK_PMIC_VCN28_HW0_OP_CFG       0x1D90U
#define MTK_PMIC_VS2_VOSEL_SLEEP        0x170AU
#define MTK_PMIC_VS2_VOTER_EN_SET       0x1726U
#define MTK_PMIC_VS2_VOTER_EN_CLR       0x1728U
#define MTK_PMIC_VS2_VOTER_VOSEL        0x172AU
#define MTK_PMIC_VS2_VOSEL              0x172EU

/* =========================================================================
 * Subsystems, STP Wire Protocol, WMT Wire Protocol & ROM Patch Header
 * ========================================================================= */
enum {
    MTK_CONNSYS_SUBSYS_BT   = 0U,
    MTK_CONNSYS_SUBSYS_FM   = 1U,
    MTK_CONNSYS_SUBSYS_GPS  = 2U,
    MTK_CONNSYS_SUBSYS_WIFI = 3U,
    MTK_CONNSYS_SUBSYS_MAX  = 4U,
};

/* Exact MediaTek MT6789 STP channel numbers (mtk_connsys.h:27-36):
 *   BT HCI = channel 0, WMT control = channel 4, STP assert = channel 5. */
enum {
    MTK_STP_CH_BT   = 0U,
    MTK_STP_CH_FM   = 1U,
    MTK_STP_CH_GPS  = 2U,
    MTK_STP_CH_WIFI = 3U,
    MTK_STP_CH_WMT  = 4U,
    MTK_STP_CH_STP  = 5U,
    MTK_STP_CH_INFO = 6U,
    MTK_STP_CH_ANT  = 7U,
    MTK_STP_CH_MAX  = 8U,
};

enum {
    MTK_STP_MODE_DISABLED  = 0U,
    MTK_STP_MODE_MANDATORY = 1U,
    MTK_STP_MODE_FULL      = 2U,
};

#define MTK_STP_WINSIZE                 7U
#define MTK_STP_MAX_PKT_LEN             2048U
#define MTK_STP_FRAME_OVERHEAD          6U /* 4B header + 2B CRC-16/ARC */

#define MTK_WMT_PKT_TYPE_CMD            0x01U
#define MTK_WMT_PKT_TYPE_EVT            0x02U

#define MTK_WMT_OP_PATCH                0x01U
#define MTK_WMT_OP_TEST                 0x02U
#define MTK_WMT_OP_WAKEUP               0x03U
#define MTK_WMT_OP_HIF                  0x04U
#define MTK_WMT_OP_STRAP_CONF           0x05U
#define MTK_WMT_OP_FUNC_CTRL            0x06U
#define MTK_WMT_OP_RESET                0x07U
#define MTK_WMT_OP_REG_RW               0x08U
#define MTK_WMT_OP_COEX                 0x10U
#define MTK_WMT_OP_THERM                0x11U
#define MTK_WMT_OP_RF_CAL               0x14U
#define MTK_WMT_OP_DEDICATED_LOG        0xF0U

/* 48-byte (0x30) ROM patch header stripped before EMI copy */
typedef struct __attribute__((packed)) {
    uint8_t  date_time[16];
    uint8_t  plat[4];
    uint16_t hw_ver_be;
    uint16_t sw_ver_be;
    uint32_t patch_addr_be;
    uint32_t patch_type_be;
    uint32_t crc[4];
} MtkConnsysRomPatchHdr;

MTK_CONNSYS_STATIC_ASSERT(sizeof(MtkConnsysRomPatchHdr) == 48, "MtkConnsysRomPatchHdr must be 48B");

/* Default CPDAY11 WMT_SOC.cfg parameters */
typedef struct {
    uint8_t  co_clock_flag;
    uint8_t  bt_tssi_from_wifi;
    uint16_t bt_tssi_target;
    uint8_t  wifi_ant_swap_mode;
    uint8_t  wifi_main_ant_polarity;
    uint8_t  wifi_ant_swap_ant_sel_gpio;
    uint8_t  coex_bt_ctrl[3];
    uint8_t  coex_opp_ratio[3];
    uint8_t  coex_ble_ratio[3];
    uint32_t vcn33_uv;
    uint8_t  disable_deep_sleep;
} MtkConnsysWmtCfg;

static inline void mtk_connsys_wmt_cfg_defaults(MtkConnsysWmtCfg *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->co_clock_flag = 1U;
    cfg->bt_tssi_from_wifi = 3U;
    cfg->bt_tssi_target = 3776U;
    cfg->wifi_ant_swap_mode = 1U;
    cfg->wifi_main_ant_polarity = 0U;
    cfg->wifi_ant_swap_ant_sel_gpio = 2U;
    cfg->vcn33_uv = 3300000U;
}

/* =========================================================================
 * EMI Carveout / RAM Disjointness Guard & MMIO Accessors
 * ========================================================================= */
static inline int mtk_connsys_range_disjoint_from_ram(uint64_t r_base, uint64_t r_size,
                                                      uint64_t ram_base, uint64_t ram_size) {
    if (r_size == 0ULL || r_base > UINT64_MAX - r_size) return 0;
    if (ram_size == 0ULL || ram_base > UINT64_MAX - ram_size) return 0;
    const uint64_t r_end = r_base + r_size;
    const uint64_t ram_end = ram_base + ram_size;
    return (r_end <= ram_base || r_base >= ram_end) ? 1 : 0;
}

static inline int mtk_connsys_emi_disjoint_from_ram(uint64_t ram_base, uint64_t ram_size) {
    return mtk_connsys_range_disjoint_from_ram(
               MTK_CONNSYS_EMI_PHYS, MTK_CONNSYS_EMI_SIZE, ram_base, ram_size) &&
           mtk_connsys_range_disjoint_from_ram(
               MTK_CONNSYS_WIFI_EMI_PHYS, MTK_CONNSYS_WIFI_EMI_SIZE, ram_base, ram_size);
}

static inline uint32_t mtk_connsys_rd32(volatile uint8_t *base, uint32_t off) {
    const volatile uint32_t *p = (const volatile uint32_t *)(base + off);
    const uint32_t v = *p;
#if defined(__aarch64__)
    __asm__ volatile("dsb ld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static inline void mtk_connsys_wr32(volatile uint8_t *base, uint32_t off, uint32_t val) {
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    *(volatile uint32_t *)(base + off) = val;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline void mtk_connsys_rmw32(volatile uint8_t *base, uint32_t off,
                                     uint32_t mask, uint32_t val) {
    const uint32_t cur = mtk_connsys_rd32(base, off);
    mtk_connsys_wr32(base, off, (cur & ~mask) | (val & mask));
}

/* =========================================================================
 * STP Framing & Byte-Stream Parser (Mandatory Mode + Full Mode CRC-16/ARC)
 * ========================================================================= */
static inline uint16_t mtk_connsys_crc16_arc(const uint8_t *data, size_t len) {
    uint16_t crc = 0x0000U;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i];
        for (unsigned b = 0; b < 8U; ++b) {
            if (crc & 1U) {
                crc = (uint16_t)((crc >> 1) ^ 0xA001U);
            } else {
                crc = (uint16_t)(crc >> 1);
            }
        }
    }
    return crc;
}

/* Encode one STP frame into out[0..max_out). Returns total frame bytes or 0 on error. */
static inline size_t mtk_stp_encode_frame(uint8_t *out, size_t max_out,
                                          uint8_t mode, uint8_t ch,
                                          uint8_t seq, uint8_t ack,
                                          const uint8_t *payload, size_t len) {
    if (!out || ch >= MTK_STP_CH_MAX || len > MTK_STP_MAX_PKT_LEN) return 0U;
    if (len > 0U && !payload) return 0U;
    const size_t need = 4U + len + ((mode == MTK_STP_MODE_FULL) ? 2U : 0U);
    if (need > max_out) return 0U;

    if (mode == MTK_STP_MODE_MANDATORY) {
        out[0] = 0x80U;
        out[1] = (uint8_t)(((ch & 0x07U) << 4) | ((len >> 8) & 0x0FU));
        out[2] = (uint8_t)(len & 0xFFU);
        out[3] = 0x00U;
        if (len > 0U) memcpy(out + 4U, payload, len);
        return 4U + len;
    }

    if (mode == MTK_STP_MODE_FULL) {
        out[0] = (uint8_t)(0x80U | ((seq & 0x07U) << 3) | (ack & 0x07U));
        out[1] = (uint8_t)(((ch & 0x07U) << 4) | ((len >> 8) & 0x0FU));
        out[2] = (uint8_t)(len & 0xFFU);
        out[3] = (uint8_t)(((uint32_t)out[0] + (uint32_t)out[1] + (uint32_t)out[2]) & 0xFFU);
        if (len > 0U) memcpy(out + 4U, payload, len);
        const uint16_t crc = (len > 0U) ? mtk_connsys_crc16_arc(payload, len) : 0U;
        out[4U + len] = (uint8_t)(crc & 0xFFU);
        out[5U + len] = (uint8_t)((crc >> 8) & 0xFFU);
        return 6U + len;
    }
    return 0U;
}

static inline size_t mtk_stp_encode_ack(uint8_t out[4], uint8_t txack) {
    out[0] = (uint8_t)(0x80U | (txack & 0x07U));
    out[1] = 0x00U;
    out[2] = 0x00U;
    out[3] = out[0];
    return 4U;
}

enum {
    MTK_STP_PARSE_SYNC    = 0U,
    MTK_STP_PARSE_ACK     = 1U,
    MTK_STP_PARSE_LEN     = 2U,
    MTK_STP_PARSE_CSUM    = 3U,
    MTK_STP_PARSE_DATA    = 4U,
    MTK_STP_PARSE_CRC1    = 5U,
    MTK_STP_PARSE_CRC2    = 6U,
    MTK_STP_PARSE_RESYNC2 = 7U,
    MTK_STP_PARSE_RESYNC3 = 8U,
    MTK_STP_PARSE_RESYNC4 = 9U,
};

typedef void (*mtk_stp_frame_cb_t)(void *ctx, uint8_t ch, uint8_t seq, uint8_t ack,
                                   const uint8_t *payload, uint16_t len);

typedef struct {
    uint8_t  mode;
    uint8_t  state;
    uint8_t  hdr[4];
    uint8_t  pkt_seq;
    uint8_t  pkt_ack;
    uint8_t  pkt_ch;
    uint16_t pkt_len;
    uint16_t rx_pos;
    uint16_t rx_crc;
    uint32_t crc_errors;
    uint32_t csum_errors;
    uint32_t resyncs;
    uint8_t  rx_buf[MTK_STP_MAX_PKT_LEN];
} MtkStpParser;

static inline void mtk_stp_parser_init(MtkStpParser *p, uint8_t mode) {
    memset(p, 0, sizeof(*p));
    p->mode = mode;
    p->state = MTK_STP_PARSE_SYNC;
}

static inline void mtk_stp_parser_feed(MtkStpParser *p, const uint8_t *buf, size_t len,
                                       mtk_stp_frame_cb_t on_frame, void *ctx) {
    if (!p || !buf || p->mode == MTK_STP_MODE_DISABLED) return;
    for (size_t i = 0; i < len; ++i) {
        const uint8_t b = buf[i];
        switch (p->state) {
            case MTK_STP_PARSE_SYNC:
                if ((b & 0xC0U) == 0x80U) {
                    p->hdr[0] = b;
                    p->pkt_seq = (uint8_t)((b >> 3) & 0x07U);
                    p->pkt_ack = (uint8_t)(b & 0x07U);
                    p->state = MTK_STP_PARSE_ACK;
                } else if (b == 0x7FU) {
                    p->state = MTK_STP_PARSE_RESYNC2;
                }
                break;

            case MTK_STP_PARSE_ACK:
                p->hdr[1] = b;
                p->pkt_ch = (uint8_t)((b >> 4) & 0x07U);
                p->pkt_len = (uint16_t)((uint16_t)(b & 0x0FU) << 8);
                p->state = MTK_STP_PARSE_LEN;
                break;

            case MTK_STP_PARSE_LEN:
                p->hdr[2] = b;
                p->pkt_len |= (uint16_t)b;
                p->state = MTK_STP_PARSE_CSUM;
                break;

            case MTK_STP_PARSE_CSUM:
                p->hdr[3] = b;
                if (p->mode == MTK_STP_MODE_FULL) {
                    const uint8_t csum = (uint8_t)(((uint32_t)p->hdr[0] + (uint32_t)p->hdr[1] + (uint32_t)p->hdr[2]) & 0xFFU);
                    if (csum != b) {
                        p->csum_errors++;
                        p->state = MTK_STP_PARSE_SYNC;
                        break;
                    }
                }
                if (p->pkt_len > MTK_STP_MAX_PKT_LEN) {
                    p->csum_errors++;
                    p->state = MTK_STP_PARSE_SYNC;
                    break;
                }
                p->rx_pos = 0U;
                if (p->pkt_len == 0U) {
                    if (on_frame) on_frame(ctx, p->pkt_ch, p->pkt_seq, p->pkt_ack, NULL, 0U);
                    p->state = MTK_STP_PARSE_SYNC;
                } else {
                    p->state = MTK_STP_PARSE_DATA;
                }
                break;

            case MTK_STP_PARSE_DATA:
                p->rx_buf[p->rx_pos++] = b;
                if (p->rx_pos >= p->pkt_len) {
                    if (p->mode == MTK_STP_MODE_FULL) {
                        p->state = MTK_STP_PARSE_CRC1;
                    } else {
                        if (on_frame) {
                            on_frame(ctx, p->pkt_ch, p->pkt_seq, p->pkt_ack,
                                     p->rx_buf, p->pkt_len);
                        }
                        p->state = MTK_STP_PARSE_SYNC;
                    }
                }
                break;

            case MTK_STP_PARSE_CRC1:
                p->rx_crc = (uint16_t)b;
                p->state = MTK_STP_PARSE_CRC2;
                break;

            case MTK_STP_PARSE_CRC2:
                p->rx_crc |= (uint16_t)((uint16_t)b << 8);
                if (mtk_connsys_crc16_arc(p->rx_buf, p->pkt_len) == p->rx_crc) {
                    if (on_frame) {
                        on_frame(ctx, p->pkt_ch, p->pkt_seq, p->pkt_ack,
                                 p->rx_buf, p->pkt_len);
                    }
                } else {
                    p->crc_errors++;
                }
                p->state = MTK_STP_PARSE_SYNC;
                break;

            case MTK_STP_PARSE_RESYNC2:
                p->state = (b == 0x7FU) ? MTK_STP_PARSE_RESYNC3 : MTK_STP_PARSE_SYNC;
                break;
            case MTK_STP_PARSE_RESYNC3:
                p->state = (b == 0x7FU) ? MTK_STP_PARSE_RESYNC4 : MTK_STP_PARSE_SYNC;
                break;
            case MTK_STP_PARSE_RESYNC4:
                if (b == 0x7FU) p->resyncs++;
                p->state = MTK_STP_PARSE_SYNC;
                break;
            default:
                p->state = MTK_STP_PARSE_SYNC;
                break;
        }
    }
}

/* =========================================================================
 * WMT Command / Event Wire Builders & ROM Patch Validation
 * ========================================================================= */
static inline size_t mtk_wmt_build_cmd(uint8_t *out, size_t cap, uint8_t opcode,
                                       const void *param, uint16_t param_len) {
    if (!out || cap < (size_t)(4U + param_len)) return 0U;
    if (param_len > 0U && !param) return 0U;
    out[0] = MTK_WMT_PKT_TYPE_CMD;
    out[1] = opcode;
    out[2] = (uint8_t)(param_len & 0xFFU);
    out[3] = (uint8_t)((param_len >> 8) & 0xFFU);
    if (param_len > 0U) memcpy(out + 4U, param, param_len);
    return (size_t)(4U + param_len);
}

static inline int mtk_wmt_parse_evt(const uint8_t *buf, size_t len, uint8_t expected_op,
                                    uint8_t *out_status, const uint8_t **out_body,
                                    uint16_t *out_body_len) {
    if (!buf || len < 4U) return -22;
    if (buf[0] != MTK_WMT_PKT_TYPE_EVT || buf[1] != expected_op) return -71;
    const uint16_t plen = (uint16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
    if ((size_t)(4U + plen) > len) return -71;
    if (out_status) *out_status = (plen >= 1U) ? buf[4] : 0xFFU;
    if (out_body) *out_body = (plen >= 1U) ? (buf + 4U) : NULL;
    if (out_body_len) *out_body_len = plen;
    return 0;
}

static inline int mtk_connsys_validate_rom_patch(const uint8_t *fw, size_t fw_len,
                                                 uint32_t emi_off, uint32_t emi_size,
                                                 const uint8_t **body_out, size_t *body_len_out) {
    if (!fw || fw_len <= sizeof(MtkConnsysRomPatchHdr)) return -22;
    const size_t body_len = fw_len - sizeof(MtkConnsysRomPatchHdr);
    if ((uint64_t)emi_off + (uint64_t)body_len > (uint64_t)emi_size) return -28; /* -ENOSPC */
    if (body_out) *body_out = fw + sizeof(MtkConnsysRomPatchHdr);
    if (body_len_out) *body_len_out = body_len;
    return 0;
}

/* =========================================================================
 * Bare-Metal MT6789 CONNSYS HW Controller (SPM, PMIC, EMI, A-die, MCU Boot)
 * ========================================================================= */
typedef struct {
    volatile uint8_t *mcu;          /* 0x18002000 CONN_MCU_CONFIG */
    volatile uint8_t *hif_pdma;     /* 0x18004000 CONN_HIF_PDMA */
    volatile uint8_t *hif_on;       /* 0x18007000 CONN_HIF_ON */
    volatile uint8_t *mcu_btif0;    /* 0x180A2000 CONN_MCU_BTIF0 */
    volatile uint8_t *top_misc_off; /* 0x180B1000 CONN_TOP_MISC_OFF */
    volatile uint8_t *rgu_on;       /* 0x180C0000 CONN_RGU_ON */
    volatile uint8_t *top_misc_on;  /* 0x180C1000 CONN_TOP_MISC_ON */
    volatile uint8_t *rf_spi;       /* 0x180C6000 CONN_RF_SPI */
    volatile uint8_t *infracfg;     /* 0x10001000 INFRACFG_AO */
    volatile uint8_t *gpio;         /* 0x10005000 GPIO */
    volatile uint8_t *spm;          /* 0x10006000 SPM */
    volatile uint8_t *toprgu;       /* 0x10007000 TOPRGU */
    volatile uint8_t *ap_pccif4;    /* 0x1024C000 AP_PCCIF4 */
    volatile uint8_t *iocfg_rt;     /* 0x11EA0000 IOCFG_RT */
    volatile uint8_t *emi_virt;     /* 0x7F000000 (5 MiB WC) */
    uint64_t          emi_phys;
    uint32_t          emi_size;

    uint32_t          adie_id;
    uint32_t          hw_ver;
    uint32_t          fw_ver;
    uint8_t           powered;
    uint8_t           vcn28_efuse_on;
    MtkConnsysWmtCfg  cfg;

    bool (*pmic_read16)(void *ctx, uint16_t reg, uint16_t *out_val);
    bool (*pmic_write16)(void *ctx, uint16_t reg, uint16_t val);
    void (*delay_us)(uint32_t us);
    void (*sleep_ms)(uint32_t ms);
    void *ctx;
} MtkConnsysHw;

static inline void mtk_connsys_delay_us(const MtkConnsysHw *hw, uint32_t us) {
    if (hw && hw->delay_us) hw->delay_us(us);
}

static inline void mtk_connsys_sleep_ms(const MtkConnsysHw *hw, uint32_t ms) {
    if (hw && hw->sleep_ms) hw->sleep_ms(ms);
    else if (hw && hw->delay_us) hw->delay_us(ms * 1000U);
}

static inline int mtk_connsys_poll_eq(volatile uint8_t *base, uint32_t off,
                                      uint32_t mask, uint32_t expect,
                                      const MtkConnsysHw *hw, uint32_t step_us,
                                      uint32_t tries) {
    for (uint32_t i = 0; i < tries; ++i) {
        const uint32_t v = mtk_connsys_rd32(base, off);
        if (v == 0xFFFFFFFFU) return -19;
        if ((v & mask) == expect) return 0;
        mtk_connsys_delay_us(hw, step_us);
    }
    return -110;
}

static inline void mtk_connsys_hw_set_emi_remap(MtkConnsysHw *hw) {
    mtk_connsys_rmw32(hw->infracfg, MTK_INFRA_EMI_MAPPING,
                      MTK_INFRA_EMI_REMAP_MASK, (uint32_t)(hw->emi_phys >> 16));
    mtk_connsys_rmw32(hw->infracfg, MTK_INFRA_EMI_PERI_MAPPING,
                      MTK_INFRA_EMI_REMAP_MASK, (uint32_t)(MTK_CONNSYS_PERICFG_PHYS >> 16));
}

static inline void mtk_connsys_hw_set_if_pinmux(MtkConnsysHw *hw, bool on) {
    if (!hw->gpio || !hw->iocfg_rt) return;
    if (on) {
        mtk_connsys_rmw32(hw->gpio, MTK_CONNSYS_GPIO_MODE22, 0x77777770U, 0x11111110U);
        mtk_connsys_rmw32(hw->gpio, MTK_CONNSYS_GPIO_MODE23, 0x00000077U, 0x00000011U);
        mtk_connsys_rmw32(hw->iocfg_rt, MTK_CONNSYS_IOCFG_RT_DRV_CFG1,
                          0x3FFFFFF8U, 0x00009048U);
    } else {
        mtk_connsys_rmw32(hw->gpio, MTK_CONNSYS_GPIO_MODE22, 0x77777770U, 0U);
        mtk_connsys_rmw32(hw->gpio, MTK_CONNSYS_GPIO_MODE23, 0x00000077U, 0U);
    }
}

static inline void mtk_connsys_hw_rails_ctrl(MtkConnsysHw *hw, uint32_t adie_hint, bool on) {
    if (!hw->pmic_write16) return;
    if (on) {
        (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN18_EN, 0x1U);
        (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN18_OP_EN, 0x3U);
        (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN18_HW0_OP_CFG, 0x2U);
        if (adie_hint == MTK_CONNSYS_ADIE_MT6631) {
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN33_EN_0, 0x1U);
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN33_OP_EN, 0x3U);
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN33_HW0_OP_CFG, 0x2U);
        }
        if (hw->cfg.co_clock_flag) {
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN28_OP_EN_CLR, 0x1U);
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN28_HW0_OP_CFG, 0x0U);
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN28_OP_EN, 0x3U);
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN28_EN, 0x1U);
            hw->vcn28_efuse_on = 1U;
        }
    } else {
        if (hw->vcn28_efuse_on) {
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN28_OP_EN, 0x0U);
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN28_EN, 0x0U);
            hw->vcn28_efuse_on = 0U;
        }
        if (adie_hint == MTK_CONNSYS_ADIE_MT6631) {
            (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN33_EN_0, 0x0U);
        }
        mtk_connsys_delay_us(hw, 300U);
        (void)hw->pmic_write16(hw->ctx, MTK_PMIC_VCN18_EN, 0x0U);
    }
}

/* MT6789_POWER_DOMAIN_CONN power-on (mt6789-pm-domains.h:35, mtk-pm-domains.c) */
static inline int mtk_connsys_spm_conn_power_on(MtkConnsysHw *hw) {
    if (!hw || !hw->spm || !hw->infracfg) return -22;

    /* 1. EMI remap + CCIF4_AP + BTIF clocks BEFORE CONN MTCMOS power-on */
    mtk_connsys_hw_set_emi_remap(hw);
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_CG3_CLR, MTK_INFRA_CG3_CCIF4_AP_BIT);
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_CG0_CLR, MTK_INFRA_CG0_BTIF_BIT);

    /* 2. Enable SPM register writes & run scpsys_ctl_pwrseq_on on SPM_CONN_PWR_CON */
    mtk_connsys_rmw32(hw->spm, MTK_SPM_POWERON_CONFIG_EN,
                      MTK_SPM_POWERON_CONFIG_MASK, MTK_SPM_POWERON_CONFIG_KEY);
    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_ON, MTK_SPM_PWR_ON);
    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_ON_2ND, MTK_SPM_PWR_ON_2ND);

    if (mtk_connsys_poll_eq(hw->spm, MTK_SPM_PWR_STATUS,
                            MTK_SPM_CONN_STA_BIT, MTK_SPM_CONN_STA_BIT, hw, 10U, 2000U) != 0 ||
        mtk_connsys_poll_eq(hw->spm, MTK_SPM_PWR_STATUS_2ND,
                            MTK_SPM_CONN_STA_BIT, MTK_SPM_CONN_STA_BIT, hw, 10U, 2000U) != 0) {
        return -110;
    }

    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_CLK_DIS, 0U);
    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_ISO, 0U);
    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_RST_B, MTK_SPM_PWR_RST_B);

    /* 3. Release infra bus protection in exact reverse order (step3 -> step2 -> step1) */
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_TOPAXI_PROT1_CLR, MTK_INFRA_CONN_PROT1_STEP3);
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_TOPAXI_PROT0_CLR, MTK_INFRA_CONN_PROT0_STEP2);
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_TOPAXI_PROT0_CLR, MTK_INFRA_CONN_PROT0_STEP1);

    /* Keep INFRA_CON_STA_REG (0xC14) at 0 to avoid MD1 MCIF races */
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_CON_STA_REG, 0U);
    hw->powered = 1U;
    mtk_connsys_sleep_ms(hw, 5U);
    return 0;
}

static inline int mtk_connsys_spm_conn_power_off(MtkConnsysHw *hw) {
    if (!hw || !hw->spm || !hw->infracfg) return -22;
    hw->powered = 0U;
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_CON_STA_REG, 0U);

    /* Assert infra bus protection (step1 -> step2 -> step3) */
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_TOPAXI_PROT0_SET, MTK_INFRA_CONN_PROT0_STEP1);
    (void)mtk_connsys_poll_eq(hw->infracfg, MTK_INFRA_TOPAXI_PROT0_STA1,
                              MTK_INFRA_CONN_PROT0_STEP1, MTK_INFRA_CONN_PROT0_STEP1, hw, 10U, 500U);
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_TOPAXI_PROT0_SET, MTK_INFRA_CONN_PROT0_STEP2);
    (void)mtk_connsys_poll_eq(hw->infracfg, MTK_INFRA_TOPAXI_PROT0_STA1,
                              MTK_INFRA_CONN_PROT0_STEP2, MTK_INFRA_CONN_PROT0_STEP2, hw, 10U, 500U);
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_TOPAXI_PROT1_SET, MTK_INFRA_CONN_PROT1_STEP3);
    (void)mtk_connsys_poll_eq(hw->infracfg, MTK_INFRA_TOPAXI_PROT1_STA1,
                              MTK_INFRA_CONN_PROT1_STEP3, MTK_INFRA_CONN_PROT1_STEP3, hw, 10U, 500U);

    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_ISO, MTK_SPM_PWR_ISO);
    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_CLK_DIS, MTK_SPM_PWR_CLK_DIS);
    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_RST_B, 0U);
    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_ON, 0U);
    mtk_connsys_rmw32(hw->spm, MTK_SPM_CONN_PWR_CON, MTK_SPM_PWR_ON_2ND, 0U);

    mtk_connsys_delay_us(hw, 100U);
    if (hw->ap_pccif4) mtk_connsys_wr32(hw->ap_pccif4, MTK_AP_PCCIF4_ACK, 0xFFU);
    mtk_connsys_wr32(hw->infracfg, MTK_INFRA_CG3_SET, MTK_INFRA_CG3_CCIF4_AP_BIT);
    return 0;
}

static inline int mtk_connsys_hw_poll_chipid(MtkConnsysHw *hw) {
    if (!hw || !hw->top_misc_off || !hw->mcu) return -22;
    for (unsigned i = 0; i < 11U; ++i) {
        const uint32_t ver = mtk_connsys_rd32(hw->top_misc_off, MTK_TOP_MISC_OFF_CONNSYS_VER);
        if (ver == MTK_CONNSYS_HW_VER_EXPECTED) {
            hw->hw_ver = mtk_connsys_rd32(hw->mcu, MTK_MCU_HW_VER) & 0xFFFFU;
            hw->fw_ver = mtk_connsys_rd32(hw->mcu, MTK_MCU_FW_VER) & 0xFFFFU;
            return 0;
        }
        mtk_connsys_sleep_ms(hw, 20U);
    }
    return -5; /* -EIO */
}

static inline uint32_t mtk_connsys_hw_probe_adie_spi(MtkConnsysHw *hw, uint32_t candidate) {
    if (!hw || !hw->top_misc_on || !hw->rf_spi) return 0U;
    mtk_connsys_rmw32(hw->top_misc_on, MTK_TOP_MISC_ON_ADIE_CTL, 1U, 1U);
    if (mtk_connsys_poll_eq(hw->rf_spi, MTK_RF_SPI_STA, 1U, 0U, hw, 500U, 10U) != 0) {
        mtk_connsys_rmw32(hw->top_misc_on, MTK_TOP_MISC_ON_ADIE_CTL, 1U, 0U);
        return 0U;
    }
    mtk_connsys_wr32(hw->rf_spi, MTK_RF_SPI_TOP_ADDR,
                     (candidate == MTK_CONNSYS_ADIE_MT6635)
                         ? MTK_RF_SPI_ADIE_6635_ADDR
                         : MTK_RF_SPI_ADIE_6631_ADDR);
    mtk_connsys_wr32(hw->rf_spi, MTK_RF_SPI_TOP_WDAT, 0U);
    uint32_t chipid = 0U;
    if (mtk_connsys_poll_eq(hw->rf_spi, MTK_RF_SPI_STA, (1U << 5), 0U, hw, 500U, 10U) == 0) {
        chipid = mtk_connsys_rd32(hw->rf_spi, MTK_RF_SPI_TOP_RDAT) >> 16;
    }
    mtk_connsys_rmw32(hw->top_misc_on, MTK_TOP_MISC_ON_ADIE_CTL, 1U, 0U);
    return chipid;
}

static inline void mtk_connsys_hw_set_xo_osc(MtkConnsysHw *hw) {
    if (!hw || !hw->top_misc_on) return;
    mtk_connsys_rmw32(hw->top_misc_on, MTK_TOP_MISC_ON_RC_OSC_CTL_0, (1U << 7), 0U);
    if (hw->cfg.co_clock_flag) {
        mtk_connsys_rmw32(hw->top_misc_on, MTK_TOP_MISC_ON_OSC_CTL_2, 0x0000FF00U, 0x0600U);
        mtk_connsys_rmw32(hw->top_misc_on, MTK_TOP_MISC_ON_OSC_CTL, 0x0000FFFFU, 0x0708U);
        mtk_connsys_rmw32(hw->top_misc_on, MTK_TOP_MISC_ON_OSC_CTL_2, 1U, 0U);
    }
}

/* Complete MT6789 CONNSYS hardware bring-up up to MCU idle magic 0x1D1E.
 * Patches (bt/wifi/mcu) are optionally copied to EMI before reset release. */
static inline int mtk_connsys_hw_boot_mcu(MtkConnsysHw *hw,
                                          const uint8_t *mcu_patch, size_t mcu_patch_len,
                                          const uint8_t *bt_patch, size_t bt_patch_len,
                                          const uint8_t *wifi_patch, size_t wifi_patch_len) {
    if (!hw || !hw->mcu || !hw->toprgu || !hw->hif_on || !hw->top_misc_on ||
        !hw->top_misc_off || !hw->spm || !hw->infracfg || !hw->emi_virt) {
        return -22;
    }
    const uint32_t adie = hw->adie_id ? hw->adie_id : MTK_CONNSYS_ADIE_MT6631;
    mtk_connsys_hw_rails_ctrl(hw, adie, true);
    mtk_connsys_hw_set_if_pinmux(hw, true);
    mtk_connsys_delay_us(hw, 150U);

    /* Assert CONNSYS CPU SW reset */
    mtk_connsys_rmw32(hw->toprgu, MTK_TOPRGU_WDT_SWSYSRST,
                      MTK_TOPRGU_SWSYSRST_MASK,
                      MTK_TOPRGU_SWSYSRST_KEY | MTK_TOPRGU_SWSYSRST_CONN_BIT);

    int rc = mtk_connsys_spm_conn_power_on(hw);
    if (rc != 0) goto err_rails;
    mtk_connsys_delay_us(hw, 10U);

    rc = mtk_connsys_hw_poll_chipid(hw);
    if (rc != 0) goto err_spm;

    /* Copy optional ROM patches into CONNSYS EMI (48B header stripped) */
    {
        const struct {
            const uint8_t *fw;
            size_t len;
            uint32_t off;
        } patches[3] = {
            { bt_patch,   bt_patch_len,   MTK_CONNSYS_EMI_BT_PATCH_OFF },
            { wifi_patch, wifi_patch_len, MTK_CONNSYS_EMI_WIFI_PATCH_OFF },
            { mcu_patch,  mcu_patch_len,  MTK_CONNSYS_EMI_MCU_PATCH_OFF },
        };
        for (unsigned i = 0; i < 3U; ++i) {
            if (!patches[i].fw || patches[i].len == 0U) continue;
            const uint8_t *body = NULL;
            size_t body_len = 0U;
            rc = mtk_connsys_validate_rom_patch(patches[i].fw, patches[i].len,
                                                patches[i].off, hw->emi_size,
                                                &body, &body_len);
            if (rc != 0) goto err_spm;
            volatile uint8_t *dst = hw->emi_virt + patches[i].off;
            for (size_t k = 0; k < body_len; ++k) dst[k] = body[k];
        }
    }

    mtk_connsys_rmw32(hw->top_misc_on, MTK_TOP_MISC_ON_EMI_SLPPROT_EN, 1U, 1U);
    mtk_connsys_wr32(hw->mcu, MTK_MCU_BT_EMI_ENTRY_ADDR,
                     MTK_CONNSYS_EMI_FW_BASE + MTK_CONNSYS_EMI_BT_PATCH_OFF);
    mtk_connsys_wr32(hw->mcu, MTK_MCU_WF_EMI_ENTRY_ADDR,
                     MTK_CONNSYS_EMI_FW_BASE + MTK_CONNSYS_EMI_WIFI_PATCH_OFF);

    mtk_connsys_hw_set_xo_osc(hw);
    mtk_connsys_rmw32(hw->top_misc_on, MTK_TOP_MISC_ON_RSV,
                      MTK_TOP_MISC_ON_RSV_ADIE_6631,
                      (adie == MTK_CONNSYS_ADIE_MT6635) ? 0U : MTK_TOP_MISC_ON_RSV_ADIE_6631);
    mtk_connsys_wr32(hw->mcu, MTK_MCU_BUSHANGCR, 0x90000002U);
    if (hw->rgu_on) {
        mtk_connsys_rmw32(hw->rgu_on, MTK_CONN_RGU_MCUSYS_DLY_CTL, 0x000F0000U, 0x00040000U);
    }

    /* Release CONNSYS CPU reset */
    mtk_connsys_rmw32(hw->toprgu, MTK_TOPRGU_WDT_SWSYSRST,
                      MTK_TOPRGU_SWSYSRST_MASK, MTK_TOPRGU_SWSYSRST_KEY);
    mtk_connsys_rmw32(hw->hif_on, MTK_HIF_ON_CFG_RSV,
                      MTK_HIF_ON_CFG_RSV_CPU_RST_B, MTK_HIF_ON_CFG_RSV_CPU_RST_B);

    /* Poll MCU idle magic 0x1D1E (up to ~260 ms) */
    rc = mtk_connsys_poll_eq(hw->mcu, MTK_MCU_COM_REG0, 0xFFFFFFFFU,
                             MTK_MCU_COM_REG0_IDLE_MAGIC, hw, 5500U, 48U);
    if (rc != 0) goto err_spm;

    hw->adie_id = adie;
    return 0;

err_spm:
    (void)mtk_connsys_spm_conn_power_off(hw);
err_rails:
    mtk_connsys_hw_set_if_pinmux(hw, false);
    mtk_connsys_hw_rails_ctrl(hw, adie, false);
    return rc;
}

/* =========================================================================
 * Self-Verifying In-Memory Firmware Bundle Format ("MTKFWPK1")
 * Delivered either via FAT32 ESP -> /chosen/memory-map/ConnsysFw or via
 * NGPUADD2 -> /private/var/ngpu/firmware/connsys/connsys-fw.bin.
 * ========================================================================= */
#define MTK_FWPK_VERSION                1U
#define MTK_FWPK_MAX_FILES              64U
#define MTK_FWPK_NAME_MAX               48U
#define MTK_FWPK_MAX_FILE_BYTES         (4U * 1024U * 1024U)
#define MTK_FWPK_MAX_TOTAL_BYTES        (16U * 1024U * 1024U)

typedef struct __attribute__((packed, aligned(4))) {
    uint8_t  magic[8];      /* "MTKFWPK1" */
    uint32_t version;       /* MTK_FWPK_VERSION (1) */
    uint32_t file_count;    /* 1 .. MTK_FWPK_MAX_FILES */
    uint32_t total_size;    /* exact total archive byte length */
    uint32_t header_crc32;  /* IEEE 802.3 CRC-32 of hdr[0..19] + entry table */
} MtkFwPackHeader;

typedef struct __attribute__((packed, aligned(4))) {
    char     name[MTK_FWPK_NAME_MAX]; /* NUL-terminated basename (no '/', no "..") */
    uint32_t data_offset;             /* byte offset from archive start */
    uint32_t data_size;               /* payload bytes (1 .. MTK_FWPK_MAX_FILE_BYTES) */
    uint32_t crc32;                   /* IEEE 802.3 CRC-32 of payload */
    uint32_t reserved;                /* 0 */
} MtkFwPackEntry;

MTK_CONNSYS_STATIC_ASSERT(sizeof(MtkFwPackHeader) == 24, "MtkFwPackHeader must be 24 bytes");
MTK_CONNSYS_STATIC_ASSERT(sizeof(MtkFwPackEntry) == 64, "MtkFwPackEntry must be 64 bytes");

/* IEEE 802.3 CRC-32 (reflected polynomial 0xEDB88320, "123456789" -> 0xCBF43926). */
static inline uint32_t mtk_connsys_crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    static const uint32_t kNib[16] = {
        0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU,
        0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
        0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU,
        0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU,
    };
    uint32_t c = crc;
    if (!buf) return c;
    for (size_t i = 0U; i < len; ++i) {
        c ^= (uint32_t)buf[i];
        c = (c >> 4) ^ kNib[c & 0x0FU];
        c = (c >> 4) ^ kNib[c & 0x0FU];
    }
    return c;
}

static inline uint32_t mtk_connsys_crc32(const uint8_t *buf, size_t len) {
    return mtk_connsys_crc32_update(0xFFFFFFFFU, buf, len) ^ 0xFFFFFFFFU;
}

static inline bool mtk_connsys_fwpk_name_valid(const char name[MTK_FWPK_NAME_MAX]) {
    if (!name || name[0] == '\0') return false;
    size_t len = 0U;
    bool nul = false;
    for (size_t i = 0U; i < MTK_FWPK_NAME_MAX; ++i) {
        const uint8_t ch = (uint8_t)name[i];
        if (ch == 0U) {
            nul = true;
            break;
        }
        if (ch < 0x21U || ch > 0x7EU || ch == (uint8_t)'/' || ch == (uint8_t)'\\') {
            return false;
        }
        if (i > 0U && ch == (uint8_t)'.' && name[i - 1U] == '.') {
            return false;
        }
        len++;
    }
    return nul && len > 0U;
}

static inline int mtk_connsys_fwpk_check_header(const uint8_t *bytes, size_t len,
                                                MtkFwPackHeader *out_hdr,
                                                size_t *out_table_end) {
    if (!bytes || len < sizeof(MtkFwPackHeader) || len > MTK_FWPK_MAX_TOTAL_BYTES) {
        return -22;
    }
    MtkFwPackHeader hdr;
    memcpy(&hdr, bytes, sizeof(hdr));
    if (memcmp(hdr.magic, "MTKFWPK1", 8U) != 0 || hdr.version != MTK_FWPK_VERSION ||
        hdr.file_count == 0U || hdr.file_count > MTK_FWPK_MAX_FILES ||
        (size_t)hdr.total_size != len) {
        return -22;
    }
    const size_t table_bytes = (size_t)hdr.file_count * sizeof(MtkFwPackEntry);
    const size_t table_end = sizeof(MtkFwPackHeader) + table_bytes;
    if (table_end > len) return -22;

    uint32_t crc = 0xFFFFFFFFU;
    crc = mtk_connsys_crc32_update(crc, bytes, 20U); /* header fields before header_crc32 */
    crc = mtk_connsys_crc32_update(crc, bytes + sizeof(MtkFwPackHeader), table_bytes);
    if ((crc ^ 0xFFFFFFFFU) != hdr.header_crc32) return -74; /* -EBADMSG */

    if (out_hdr) *out_hdr = hdr;
    if (out_table_end) *out_table_end = table_end;
    return 0;
}

/* Full validation of an MTKFWPK1 archive (header CRC-32 + every entry's bounds & CRC-32). */
static inline int mtk_connsys_fwpk_validate(const void *base, size_t len) {
    const uint8_t *bytes = (const uint8_t *)base;
    MtkFwPackHeader hdr;
    size_t table_end = 0U;
    const int hrc = mtk_connsys_fwpk_check_header(bytes, len, &hdr, &table_end);
    if (hrc != 0) return hrc;

    for (uint32_t i = 0U; i < hdr.file_count; ++i) {
        MtkFwPackEntry ent;
        memcpy(&ent, bytes + sizeof(MtkFwPackHeader) + (size_t)i * sizeof(ent), sizeof(ent));
        if (!mtk_connsys_fwpk_name_valid(ent.name) || ent.reserved != 0U ||
            ent.data_size == 0U || ent.data_size > MTK_FWPK_MAX_FILE_BYTES ||
            (size_t)ent.data_offset < table_end || (size_t)ent.data_offset > len ||
            (size_t)ent.data_size > len - (size_t)ent.data_offset) {
            return -22;
        }
        const uint32_t actual_crc = mtk_connsys_crc32(bytes + ent.data_offset, ent.data_size);
        if (actual_crc != ent.crc32) return -74; /* -EBADMSG */
    }
    return 0;
}

/* Look up one file inside a validated MTKFWPK1 archive and verify its payload CRC-32. */
static inline int mtk_connsys_fwpk_find(const void *base, size_t len, const char *filename,
                                        const uint8_t **out_data, uint32_t *out_len) {
    if (!base || !filename || !out_data || !out_len) return -22;
    *out_data = NULL;
    *out_len = 0U;
    const uint8_t *bytes = (const uint8_t *)base;
    MtkFwPackHeader hdr;
    size_t table_end = 0U;
    const int hrc = mtk_connsys_fwpk_check_header(bytes, len, &hdr, &table_end);
    if (hrc != 0) return hrc;

    for (uint32_t i = 0U; i < hdr.file_count; ++i) {
        MtkFwPackEntry ent;
        memcpy(&ent, bytes + sizeof(MtkFwPackHeader) + (size_t)i * sizeof(ent), sizeof(ent));
        if (!mtk_connsys_fwpk_name_valid(ent.name) || ent.reserved != 0U) continue;
        if (strcmp(ent.name, filename) != 0) continue;
        if (ent.data_size == 0U || ent.data_size > MTK_FWPK_MAX_FILE_BYTES ||
            (size_t)ent.data_offset < table_end || (size_t)ent.data_offset > len ||
            (size_t)ent.data_size > len - (size_t)ent.data_offset) {
            return -22;
        }
        const uint32_t actual_crc = mtk_connsys_crc32(bytes + ent.data_offset, ent.data_size);
        if (actual_crc != ent.crc32) return -74;
        *out_data = bytes + ent.data_offset;
        *out_len = ent.data_size;
        return 0;
    }
    return -2; /* -ENOENT */
}

/* =========================================================================
 * Shared Runtime Kernel C ABI (exported by libNativeMtkConnsys.a)
 * Consumed by both NativeMtkWifi and NativeMtkBluetooth (weak-importable).
 * ========================================================================= */
typedef void (*mtk_connsys_stp_rx_cb_t)(void *ctx, const uint8_t *buf, uint32_t len);
typedef int  (*mtk_connsys_btif_tx_fn_t)(void *ctx, const uint8_t *buf, uint32_t len);

/* Observable diagnostic counters:
 *   [0] stage (0=uninit, 1=disabled, 2=absent/QEMU, 3=mapped, 4=powered, 5=wmt_ready)
 *   [1] detected A-die ID (0x6631 or 0x6635)
 *   [2] active subsystem bitmask (bit 0=BT, bit 3=WIFI)
 *   [3] power_on count        [4] power_off count
 *   [5] wmt_cmd ok count      [6] wmt_cmd error count
 *   [7] stp tx frames         [8] stp rx frames
 *   [9] stp crc/csum errors   [10] last error code
 *   [11] hw_ver | (fw_ver << 16) */
extern volatile int32_t native_mtk_connsys_stats[12];

bool     mtk_connsys_available(void);
int      mtk_connsys_power_on(void);
int      mtk_connsys_power_off(void);
int      mtk_connsys_subsys_on(uint32_t subsys);
int      mtk_connsys_subsys_off(uint32_t subsys);
uint32_t mtk_connsys_subsys_mask(void);

uint32_t mtk_connsys_adie_id(void);
char     mtk_connsys_fw_flavor(void);
uint64_t mtk_connsys_emi_phys(uint32_t *out_size);
uint64_t mtk_connsys_wifi_emi_phys(uint32_t *out_size);
int      mtk_connsys_emi_write(uint32_t offset, const void *buf, uint32_t len);
int      mtk_connsys_emi_read(uint32_t offset, void *buf, uint32_t len);

int      mtk_connsys_wmt_cmd(uint8_t opcode, const void *param, uint32_t param_len,
                             uint8_t *evt_buf, uint32_t evt_cap, uint32_t *evt_len_out);
int      mtk_connsys_stp_send(uint8_t ch, const void *buf, uint32_t len);
int      mtk_connsys_stp_register_rx(uint8_t ch, mtk_connsys_stp_rx_cb_t cb, void *ctx);
void     mtk_connsys_stp_unregister_rx(uint8_t ch);

/* Optional external BTIF transport hook (e.g. NativeMtkBluetooth APDMA VFF). */
void     mtk_connsys_attach_btif_transport(mtk_connsys_btif_tx_fn_t tx_fn, void *ctx);
void     mtk_connsys_btif_rx_bytes(const uint8_t *buf, uint32_t len);

/* Register an in-memory MTKFWPK1 firmware bundle (zero VFS/APFS dependency). */
int      mtk_connsys_register_fw_bundle(const void *base, size_t len);
void     mtk_connsys_unregister_fw_bundle(void);
bool     mtk_connsys_has_fw_bundle(void);

/* Read firmware blob: checks registered/DT MTKFWPK1 bundle first, then VFS MTKFWPK1
 * bundle (/private/var/{ngpu,unixnu}/firmware/connsys/connsys-fw.bin), then loose VFS. */
int      mtk_connsys_read_firmware_file(const char *filename, uint8_t **out_buf, uint32_t *out_len);
void     mtk_connsys_free_firmware_file(uint8_t *buf, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* MTK_CONNSYS_H */
