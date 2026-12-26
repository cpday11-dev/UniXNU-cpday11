#ifndef MTK_MSDC_HW_H
#define MTK_MSDC_HW_H

/*
 * Coolpad CPDAY11 (MediaTek MT6789 / Helio G99) MSDC1 MicroSD Host Controller
 * & SD 2.0/3.0 Protocol Core — Pure C11 / C++20 (0 XNU headers, 0 FP/NEON,
 * 0 128-bit division).
 *
 * Verified directly against CPDAY11 stock_base.dts, mt6789.dtsi,
 * clk-mt6789-{topckgen,infra_ao}.c, mt6358-regulator.c, pinctrl-mt6789.c,
 * and Linux drivers/mmc/host/mtk-sd.c (mt8183_compat):
 *   - msdc1 core:       0x11240000 (size 0x1000, GIC SPI 135)
 *   - msdc1_top pad:    0x11EF0000 (size 0x1000)
 *   - topckgen:         0x10000000 (CLK_CFG_7 0x80/84/88, MSDC30_1_SEL b10:8, CG b15, upd 0x04 b29)
 *   - infracfg_ao:      0x10001000 (IFRAO1 SET 0x88, CLR 0x8C, STA 0x94:
 *                                   CLK_IFRAO_MSDC1=b4, CLK_IFRAO_MSDC1_SRC=b16)
 *   - gpio:             0x10005000 (CD=GPIO7 [DIN0 0x200 b7], CLK=GPIO71, CMD=GPIO72, DAT0..3=GPIO73..76)
 *   - PMIC MT6358/6366: VMCH (0x1CD8 en b0, 0x1E48 vsel [10:8]: 2=2.9V, 3=3.0V, 5=3.3V)
 *                       VMC  (0x1CC4 en b0, 0x1E4C vsel [11:8]: 4=1.8V, 10=2.9V, 11=3.0V, 13=3.3V)
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. MT6789 MSDC1 Physical Addresses, Clocks, GPIO & PMIC Registers
 * ========================================================================= */

#define MTK_MSDC_TOPCKGEN_BASE         0x10000000ULL
#define MTK_MSDC_INFRACFG_BASE         0x10001000ULL
#define MTK_MSDC_GPIO_BASE             0x10005000ULL
#define MTK_MSDC1_BASE                 0x11240000ULL
#define MTK_MSDC1_TOP_BASE             0x11EF0000ULL
#define MTK_MSDC_MMIO_SIZE             0x00001000U
#define MTK_MSDC1_GIC_SPI              135U

/* topckgen CLK_CFG_7 (CLK_TOP_MSDC30_1_SEL) */
#define MTK_TOP_CLK_CFG_UPD0           0x0004U
#define MTK_TOP_CLK_CFG_UPD0_MSDC30_1  (1U << 29)
#define MTK_TOP_CLK_CFG_7              0x0080U
#define MTK_TOP_CLK_CFG_7_SET          0x0084U
#define MTK_TOP_CLK_CFG_7_CLR          0x0088U
#define MTK_TOP_MSDC30_1_SEL_SHIFT     8U
#define MTK_TOP_MSDC30_1_SEL_MASK      (0x7U << 8)
#define MTK_TOP_MSDC30_1_CG_BIT        (1U << 15)
/* Parent indices for msdc30_1_parents[] in clk-mt6789-topckgen.c */
#define MTK_TOP_MSDC30_1_PARENT_26M    0U /* tck_26m_mx9_ck = 26 MHz */
#define MTK_TOP_MSDC30_1_PARENT_208M   1U /* univpll_d6_d2  = 208 MHz */
#define MTK_TOP_MSDC30_1_PARENT_182M   2U /* mainpll_d6_d2  = 182 MHz */
#define MTK_TOP_MSDC30_1_PARENT_MSDC   4U /* msdcpll_d2     = 208 MHz */

/* infracfg_ao IFRAO1 CG registers */
#define MTK_INFRA_CG1_SET              0x0088U
#define MTK_INFRA_CG1_CLR              0x008CU
#define MTK_INFRA_CG1_STA              0x0094U
#define MTK_INFRA_CG1_MSDC1_BIT        (1U << 4)  /* CLK_IFRAO_MSDC1 (hclk) */
#define MTK_INFRA_CG1_MSDC1_SRC_BIT    (1U << 16) /* CLK_IFRAO_MSDC1_SRC */

/* GPIO registers (pinctrl-mt6789.c) */
#define MTK_GPIO_DIR0                  0x0000U
#define MTK_GPIO_DIR0_CLR              0x0008U
#define MTK_GPIO_DIN0                  0x0200U
#define MTK_GPIO_MODE0                 0x0300U /* GPIO0..7   (4 bits/pin) */
#define MTK_GPIO_MODE8                 0x0380U /* GPIO64..71 (GPIO71 = [31:28]) */
#define MTK_GPIO_MODE9                 0x0390U /* GPIO72..79 (GPIO72..76 = [19:0]) */
#define MTK_MSDC1_CD_GPIO              7U

/* MT6358 / MT6366 PMIC registers for VMCH (VDD) and VMC (VDDQ) */
#define MTK_PMIC_LDO_VMC_CON0          0x1CC4U
#define MTK_PMIC_LDO_VMCH_CON0         0x1CD8U
#define MTK_PMIC_LDO_EN_BIT            0x0001U
#define MTK_PMIC_VMCH_ANA_CON0         0x1E48U
#define MTK_PMIC_VMCH_VSEL_MASK        0x0700U
#define MTK_PMIC_VMCH_VSEL_SHIFT       8U
#define MTK_PMIC_VMCH_SEL_2900MV       2U
#define MTK_PMIC_VMCH_SEL_3000MV       3U
#define MTK_PMIC_VMCH_SEL_3300MV       5U

#define MTK_PMIC_VMC_ANA_CON0          0x1E4CU
#define MTK_PMIC_VMC_VSEL_MASK         0x0F00U
#define MTK_PMIC_VMC_VSEL_SHIFT        8U
#define MTK_PMIC_VMC_SEL_1800MV        4U
#define MTK_PMIC_VMC_SEL_2900MV        10U
#define MTK_PMIC_VMC_SEL_3000MV        11U
#define MTK_PMIC_VMC_SEL_3300MV        13U

/* MSDC1 Core Registers (relative to MTK_MSDC1_BASE) */
#define MSDC_CFG                       0x0000U
#define MSDC_IOCON                     0x0004U
#define MSDC_PS                        0x0008U
#define MSDC_INT                       0x000CU
#define MSDC_INTEN                     0x0010U
#define MSDC_FIFOCS                    0x0014U
#define MSDC_TXDATA                    0x0018U
#define MSDC_RXDATA                    0x001CU
#define SDC_CFG                        0x0030U
#define SDC_CMD                        0x0034U
#define SDC_ARG                        0x0038U
#define SDC_STS                        0x003CU
#define SDC_RESP0                      0x0040U
#define SDC_RESP1                      0x0044U
#define SDC_RESP2                      0x0048U
#define SDC_RESP3                      0x004CU
#define SDC_BLK_NUM                    0x0050U
#define SDC_ADV_CFG0                   0x0064U
#define MSDC_NEW_RX_CFG                0x0068U
#define SDC_ACMD_RESP                  0x0080U
#define MSDC_DMA_SA_H4BIT              0x008CU
#define MSDC_DMA_SA                    0x0090U
#define MSDC_DMA_CTRL                  0x0098U
#define MSDC_DMA_CFG                   0x009CU
#define MSDC_DMA_LEN                   0x00A8U
#define MSDC_PATCH_BIT0                0x00B0U
#define MSDC_PATCH_BIT1                0x00B4U
#define MSDC_PATCH_BIT2                0x00B8U
#define MSDC_PAD_TUNE0                 0x00F0U
#define EMMC50_CFG0                    0x0208U
#define EMMC50_CFG2                    0x021CU
#define SDC_FIFO_CFG                   0x0228U

/* MSDC1 TOP Pad Registers (relative to MTK_MSDC1_TOP_BASE 0x11EF0000) */
#define EMMC_TOP_CONTROL               0x0000U
#define EMMC_TOP_CMD                   0x0004U

/* MSDC_CFG bits (12-bit divider on MT6789/mt8183_compat) */
#define MSDC_CFG_MODE                  (1U << 0)
#define MSDC_CFG_CKPDN                 (1U << 1)
#define MSDC_CFG_RST                   (1U << 2)
#define MSDC_CFG_PIO                   (1U << 3)
#define MSDC_CFG_CKSTB                 (1U << 7)
#define MSDC_CFG_CKDIV_EXTRA_SHIFT     8U
#define MSDC_CFG_CKDIV_EXTRA_MASK      (0xFFFU << 8)
#define MSDC_CFG_CKMOD_EXTRA_SHIFT     20U
#define MSDC_CFG_CKMOD_EXTRA_MASK      (0x3U << 20)
#define MSDC_CFG_HS400_CK_MODE_EXTRA   (1U << 22)

/* MSDC_PS bits */
#define MSDC_PS_CDEN                   (1U << 0)
#define MSDC_PS_CDSTS                  (1U << 1)
#define MSDC_PS_DAT0                   (1U << 16)
#define MSDC_PS_WP                     (1U << 31)

/* MSDC_INT W1C status bits */
#define MSDC_INT_CDSC                  (1U << 1)
#define MSDC_INT_ACMDRDY               (1U << 3)
#define MSDC_INT_ACMDTMO               (1U << 4)
#define MSDC_INT_ACMDCRCERR            (1U << 5)
#define MSDC_INT_CMDRDY                (1U << 8)
#define MSDC_INT_CMDTMO                (1U << 9)
#define MSDC_INT_RSPCRCERR             (1U << 10)
#define MSDC_INT_XFER_COMPL            (1U << 12)
#define MSDC_INT_DXFER_DONE            (1U << 13)
#define MSDC_INT_DATTMO                (1U << 14)
#define MSDC_INT_DATCRCERR             (1U << 15)
#define MSDC_INT_DMA_BDCSERR           (1U << 17)
#define MSDC_INT_DMA_GPDCSERR          (1U << 18)
#define MSDC_INT_DMA_PROTECT           (1U << 19)

#define MSDC_INT_CMD_ERR_MASK          (MSDC_INT_CMDTMO | MSDC_INT_RSPCRCERR)
#define MSDC_INT_DAT_ERR_MASK          (MSDC_INT_DATTMO | MSDC_INT_DATCRCERR | \
                                        MSDC_INT_DMA_BDCSERR | MSDC_INT_DMA_GPDCSERR | \
                                        MSDC_INT_DMA_PROTECT)

/* MSDC_FIFOCS bits */
#define MSDC_FIFOCS_RXCNT_MASK         0x000000FFU
#define MSDC_FIFOCS_TXCNT_SHIFT        16U
#define MSDC_FIFOCS_TXCNT_MASK         0x00FF0000U
#define MSDC_FIFOCS_CLR                (1U << 31)
#define MSDC_FIFO_DEPTH_BYTES          128U

/* SDC_CFG bits */
#define SDC_CFG_INSWKUP                (1U << 1)
#define SDC_CFG_BUSWIDTH_SHIFT         16U
#define SDC_CFG_BUSWIDTH_MASK          (0x3U << 16)
#define SDC_CFG_BUSWIDTH_1BIT          0U
#define SDC_CFG_BUSWIDTH_4BIT          1U
#define SDC_CFG_DTOC_SHIFT             24U
#define SDC_CFG_DTOC_MASK              (0xFFU << 24)

/* SDC_STS bits */
#define SDC_STS_SDCBUSY                (1U << 0)
#define SDC_STS_CMDBUSY                (1U << 1)

/* SDC_CMD bitfields */
#define SDC_CMD_OPCODE_MASK            0x3FU
#define SDC_CMD_RSPTYP_SHIFT           7U
#define SDC_CMD_DTYPE_SINGLE           (1U << 11)
#define SDC_CMD_DTYPE_MULTI            (1U << 12)
#define SDC_CMD_RW_WRITE               (1U << 13)
#define SDC_CMD_STOP                   (1U << 14)
#define SDC_CMD_BLKLEN_SHIFT           16U
#define SDC_CMD_AUTOCMD12              (1U << 28)

/* MSDC response types */
#define MSDC_RESP_NONE                 0U
#define MSDC_RESP_R1                   1U
#define MSDC_RESP_R2                   2U
#define MSDC_RESP_R3                   3U
#define MSDC_RESP_R1B                  7U

/* MSDC DMA registers & 36-bit mask */
#define MSDC_DMA_ADDR_MASK             0x0000000FFFFFFFFFULL
#define MSDC_DMA_CTRL_START            (1U << 0)
#define MSDC_DMA_CTRL_STOP             (1U << 1)
#define MSDC_DMA_CTRL_RESUME           (1U << 2)
#define MSDC_DMA_CTRL_MODE_DESC        (1U << 8)
#define MSDC_DMA_CTRL_BURST_64B        (6U << 12)
#define MSDC_DMA_CFG_STS               (1U << 0)
#define MSDC_DMA_CFG_DECSEN            (1U << 1)

/* MT6789 (mt8183_compat) tuning / patch bits */
#define MSDC_PB0_DEFAULT               ((1U << 1) | (1U << 2) | (1U << 6) | \
                                        (1U << 10) | (15U << 18) | (1U << 30))
#define MSDC_PB1_DEFAULT_BASE          ((1U << 0) | (1U << 3) | (3U << 8) | \
                                        (1U << 14) | (3U << 17) | (1U << 19) | \
                                        (1U << 20) | (1U << 21) | (1U << 22) | \
                                        (1U << 23) | (0xFFU << 24))
#define MSDC_PB1_SINGLE_BURST          (1U << 16)
#define MSDC_PB2_SUPPORT_64G           (1U << 1)
#define MSDC_PB2_RESPWAIT_MASK         (0x3U << 2)
#define MSDC_PB2_RESPWAIT_3            (3U << 2)
#define MSDC_PB2_CFGRESP               (1U << 15)
#define MSDC_PB2_CFGCRCSTS             (1U << 28)
#define EMMC50_CFG0_CFCSTS_SEL         (1U << 4)
#define EMMC50_CFG2_AXI_SET_LEN_MASK   (0xFU << 24)
#define SDC_FIFO_CFG_WRVALIDSEL        (1U << 24)
#define SDC_FIFO_CFG_RDVALIDSEL        (1U << 25)
#define EMMC_TOP_CTL_PAD_DAT_RXDLY_SEL (1U << 13)
#define EMMC_TOP_CTL_DATA_K_VALUE_SEL  (1U << 14)
#define EMMC_TOP_CTL_SDC_RX_ENH_EN     (1U << 15)
#define EMMC_TOP_CMD_PAD_CMD_RXDLY_SEL (1U << 11)

/* GPD / BD Descriptor flags (mtk-sd.c:375-406) */
#define GPDMA_DESC_HWO                 (1U << 0)
#define GPDMA_DESC_BDP                 (1U << 1)
#define GPDMA_DESC_CSUM_SHIFT          8U
#define GPDMA_DESC_NEXT_H4_SHIFT       24U
#define GPDMA_DESC_PTR_H4_SHIFT        28U

#define BDMA_DESC_EOL                  (1U << 0)
#define BDMA_DESC_CSUM_SHIFT           8U
#define BDMA_DESC_PTR_H4_SHIFT         28U
#define BDMA_DESC_BUFLEN_EXT_MASK      0x00FFFFFFU

/* Standard SD 2.0/3.0 commands */
#define SD_CMD_GO_IDLE_STATE           0U
#define SD_CMD_ALL_SEND_CID            2U
#define SD_CMD_SEND_RELATIVE_ADDR      3U
#define SD_CMD_SWITCH_FUNC             6U
#define SD_CMD_SELECT_CARD             7U
#define SD_CMD_SEND_IF_COND            8U
#define SD_CMD_SEND_CSD                9U
#define SD_CMD_STOP_TRANSMISSION       12U
#define SD_CMD_SEND_STATUS             13U
#define SD_CMD_SET_BLOCKLEN            16U
#define SD_CMD_READ_SINGLE_BLOCK       17U
#define SD_CMD_READ_MULTIPLE_BLOCK     18U
#define SD_CMD_WRITE_SINGLE_BLOCK      24U
#define SD_CMD_WRITE_MULTIPLE_BLOCK    25U
#define SD_CMD_APP_CMD                 55U

#define SD_ACMD_SET_BUS_WIDTH          6U
#define SD_ACMD_SD_SEND_OP_COND        41U

#define SD_OCR_HCS                     (1U << 30)
#define SD_OCR_BUSY                    (1U << 31)
#define SD_OCR_VDD_32_33               0x00300000U
#define SD_OCR_VDD_WINDOW              0x00FF8000U

#define MTK_SD_BLOCK_SIZE              512U
#define MTK_MSDC_POLL_LIMIT            100000U

/* =========================================================================
 * 2. Hardware Abstraction & Descriptor Layouts
 * ========================================================================= */

enum mtk_msdc_region {
    MTK_MSDC_REG_CORE     = 0,
    MTK_MSDC_REG_TOP      = 1,
    MTK_MSDC_REG_TOPCKGEN = 2,
    MTK_MSDC_REG_INFRACFG = 3,
    MTK_MSDC_REG_GPIO     = 4,
};

struct mtk_msdc_gpd {
    uint32_t gpd_info;
    uint32_t next;
    uint32_t ptr;
    uint32_t gpd_data_len;
    uint32_t arg;
    uint32_t blknum;
    uint32_t cmd;
};

struct mtk_msdc_bd {
    uint32_t bd_info;
    uint32_t next;
    uint32_t ptr;
    uint32_t bd_data_len;
};

struct mtk_msdc_ops {
    uint32_t (*read32)(void *ctx, uint32_t region, uint32_t offset);
    void     (*write32)(void *ctx, uint32_t region, uint32_t offset, uint32_t val);
    bool     (*pmic_read16)(void *ctx, uint16_t reg, uint16_t *out_val);
    bool     (*pmic_write16)(void *ctx, uint16_t reg, uint16_t val);
    void     (*delay_us)(void *ctx, uint32_t usec);
};

struct mtk_msdc_probe_diag {
    uint32_t infra_cg1_sta;
    uint32_t top_cfg7;
    uint32_t gpio_din0;
    uint32_t msdc_cfg;
    uint32_t msdc_ps;
};

struct mtk_sd_card_info {
    bool present;
    bool initialized;
    bool is_sdhc;
    bool high_speed;
    bool write_protected;
    uint8_t bus_width;
    uint16_t rca;
    uint32_t ocr;
    uint32_t cid[4];
    uint32_t csd[4];
    uint64_t total_blocks; /* in 512-byte sectors */
    uint8_t mid;
    char oid[3];
    char pnm[6];
    uint8_t prv_major;
    uint8_t prv_minor;
    uint32_t psn;
};

struct mtk_msdc_dev {
    struct mtk_msdc_ops ops;
    void *ctx;
    bool initialized;
    bool clocks_enabled;
    bool power_on;
    bool cd_active_low;
    uint32_t src_clk_hz;
    uint32_t bus_clk_hz;
    uint32_t probe_msdc_cfg;
    uint32_t probe_msdc_ps;

    /* Optional 36-bit GPD/BD descriptor + DMA bounce buffer */
    struct mtk_msdc_gpd *gpd; /* 2 entries: active + terminator */
    uint64_t gpd_phys;
    struct mtk_msdc_bd *bd;   /* 1 entry for contiguous bounce */
    uint64_t bd_phys;
    uint8_t *dma_buf;
    uint64_t dma_buf_phys;
    uint32_t dma_buf_size;

    struct mtk_sd_card_info card;

    /* Counters */
    uint32_t cmd_count;
    uint32_t cmd_errors;
    uint32_t data_errors;
    uint32_t dma_transfers;
    uint32_t pio_transfers;
    uint64_t blocks_read;
    uint64_t blocks_written;
};

/* =========================================================================
 * 3. Read-Only QEMU / Non-MT6789 Guard & Clock / Pinmux / PMIC Control
 * ========================================================================= */

static inline void
mtk_msdc_dma_barrier(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("dsb sy" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}

static inline bool
mtk_msdc_probe_hw(const struct mtk_msdc_ops *ops, void *ctx,
                  struct mtk_msdc_probe_diag *diag)
{
    uint32_t cg1;
    uint32_t cfg7;
    uint32_t din0;

    if (ops == NULL || ops->read32 == NULL) {
        return false;
    }

    /*
     * Probe strictly Always-On (AO) blocks before CLK_IFRAO_MSDC1 is ungated.
     * MSDC1 core registers (0x11240000) are only read after mtk_msdc_enable_clocks().
     */
    cg1  = ops->read32(ctx, MTK_MSDC_REG_INFRACFG, MTK_INFRA_CG1_STA);
    cfg7 = ops->read32(ctx, MTK_MSDC_REG_TOPCKGEN, MTK_TOP_CLK_CFG_7);
    din0 = ops->read32(ctx, MTK_MSDC_REG_GPIO,     MTK_GPIO_DIN0);

    if (diag != NULL) {
        diag->infra_cg1_sta = cg1;
        diag->top_cfg7 = cfg7;
        diag->gpio_din0 = din0;
        diag->msdc_cfg = 0U;
        diag->msdc_ps = 0U;
    }

    if (cg1 == 0xFFFFFFFFU || cfg7 == 0xFFFFFFFFU || din0 == 0xFFFFFFFFU) {
        return false;
    }

    if (cg1 == 0U && cfg7 == 0U && din0 == 0U) {
        return false;
    }

    return true;
}

static inline void
mtk_msdc_dev_reset(struct mtk_msdc_dev *dev, const struct mtk_msdc_ops *ops, void *ctx)
{
    if (dev == NULL) {
        return;
    }
    memset(dev, 0, sizeof(*dev));
    if (ops != NULL) {
        dev->ops = *ops;
    }
    dev->ctx = ctx;
    dev->src_clk_hz = 208000000U; /* univpll_d6_d2 */
}

static inline void
mtk_msdc_set_dma_resources(struct mtk_msdc_dev *dev,
                           struct mtk_msdc_gpd *gpd2, uint64_t gpd_phys,
                           struct mtk_msdc_bd *bd1, uint64_t bd_phys,
                           uint8_t *dma_buf, uint64_t dma_buf_phys,
                           uint32_t dma_buf_size)
{
    if (dev == NULL) {
        return;
    }
    if (gpd2 == NULL || bd1 == NULL || dma_buf == NULL || dma_buf_size < MTK_SD_BLOCK_SIZE ||
        ((gpd_phys | bd_phys | dma_buf_phys) & ~MSDC_DMA_ADDR_MASK) != 0ULL) {
        dev->gpd = NULL;
        dev->bd = NULL;
        dev->dma_buf = NULL;
        dev->dma_buf_size = 0U;
        return;
    }
    dev->gpd = gpd2;
    dev->gpd_phys = gpd_phys;
    dev->bd = bd1;
    dev->bd_phys = bd_phys;
    dev->dma_buf = dma_buf;
    dev->dma_buf_phys = dma_buf_phys;
    dev->dma_buf_size = dma_buf_size;
}

static inline void
mtk_msdc_set_pinmux(struct mtk_msdc_dev *dev)
{
    uint32_t v;

    if (dev == NULL || dev->ops.read32 == NULL || dev->ops.write32 == NULL) {
        return;
    }

    /* GPIO7: input mode, func 0 (Card Detect) */
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_GPIO, MTK_GPIO_DIR0_CLR,
                     (1U << MTK_MSDC1_CD_GPIO));
    v = dev->ops.read32(dev->ctx, MTK_MSDC_REG_GPIO, MTK_GPIO_MODE0);
    v &= ~(0xFU << 28);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_GPIO, MTK_GPIO_MODE0, v);

    /* GPIO71 (MSDC1_CLK): MODE8 bits [31:28] = 1 */
    v = dev->ops.read32(dev->ctx, MTK_MSDC_REG_GPIO, MTK_GPIO_MODE8);
    v = (v & ~(0xFU << 28)) | (1U << 28);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_GPIO, MTK_GPIO_MODE8, v);

    /* GPIO72..76 (CMD, DAT0..3): MODE9 bits [19:0] = 0x11111 */
    v = dev->ops.read32(dev->ctx, MTK_MSDC_REG_GPIO, MTK_GPIO_MODE9);
    v = (v & ~0x000FFFFFU) | 0x00011111U;
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_GPIO, MTK_GPIO_MODE9, v);
}

static inline bool
mtk_msdc_enable_clocks(struct mtk_msdc_dev *dev, uint32_t parent_idx, uint32_t src_hz)
{
    uint32_t sta;

    if (dev == NULL || dev->ops.read32 == NULL || dev->ops.write32 == NULL) {
        return false;
    }

    /* Clear MSDC30_1 mux + CG bit, select parent, commit via CLK_CFG_UPD0 b29 */
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_TOPCKGEN, MTK_TOP_CLK_CFG_7_CLR,
                     MTK_TOP_MSDC30_1_SEL_MASK | MTK_TOP_MSDC30_1_CG_BIT);
    if ((parent_idx & 0x7U) != 0U) {
        dev->ops.write32(dev->ctx, MTK_MSDC_REG_TOPCKGEN, MTK_TOP_CLK_CFG_7_SET,
                         (parent_idx & 0x7U) << MTK_TOP_MSDC30_1_SEL_SHIFT);
    }
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_TOPCKGEN, MTK_TOP_CLK_CFG_UPD0,
                     MTK_TOP_CLK_CFG_UPD0_MSDC30_1);

    /* Ungate IFRAO1 CLK_IFRAO_MSDC1 (hclk) & CLK_IFRAO_MSDC1_SRC */
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_INFRACFG, MTK_INFRA_CG1_CLR,
                     MTK_INFRA_CG1_MSDC1_BIT | MTK_INFRA_CG1_MSDC1_SRC_BIT);

    sta = dev->ops.read32(dev->ctx, MTK_MSDC_REG_INFRACFG, MTK_INFRA_CG1_STA);
    if (sta == 0xFFFFFFFFU) {
        return false;
    }

    dev->src_clk_hz = src_hz;
    dev->clocks_enabled = true;
    return true;
}

static inline void
mtk_msdc_disable_clocks(struct mtk_msdc_dev *dev)
{
    if (dev == NULL || !dev->clocks_enabled || dev->ops.write32 == NULL) {
        return;
    }
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_INFRACFG, MTK_INFRA_CG1_SET,
                     MTK_INFRA_CG1_MSDC1_BIT | MTK_INFRA_CG1_MSDC1_SRC_BIT);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_TOPCKGEN, MTK_TOP_CLK_CFG_7_SET,
                     MTK_TOP_MSDC30_1_CG_BIT);
    dev->clocks_enabled = false;
}

static inline bool
mtk_msdc_pmic_rmw16(struct mtk_msdc_dev *dev, uint16_t reg, uint16_t mask, uint16_t val)
{
    uint16_t cur = 0U;
    if (dev == NULL || dev->ops.pmic_read16 == NULL || dev->ops.pmic_write16 == NULL) {
        return false;
    }
    if (!dev->ops.pmic_read16(dev->ctx, reg, &cur)) {
        return false;
    }
    cur = (uint16_t)((cur & (uint16_t)(~mask)) | (val & mask));
    return dev->ops.pmic_write16(dev->ctx, reg, cur);
}

/*
 * Power on/off SD card rails via MT6358/MT6366 PMIC:
 *   - VMCH (card VDD): 2900 / 3000 / 3300 mV
 *   - VMC  (bus VDDQ): 1800 / 2900 / 3000 / 3300 mV
 */
static inline bool
mtk_msdc_power_rails(struct mtk_msdc_dev *dev, bool enable,
                     uint32_t vmch_mv, uint32_t vmc_mv)
{
    uint16_t vmch_sel = MTK_PMIC_VMCH_SEL_3300MV;
    uint16_t vmc_sel = MTK_PMIC_VMC_SEL_3300MV;

    if (dev == NULL) {
        return false;
    }

    if (!enable) {
        /* Safe power-down order: VMC (I/O) first, then VMCH (card VDD) */
        (void)mtk_msdc_pmic_rmw16(dev, MTK_PMIC_LDO_VMC_CON0, MTK_PMIC_LDO_EN_BIT, 0U);
        (void)mtk_msdc_pmic_rmw16(dev, MTK_PMIC_LDO_VMCH_CON0, MTK_PMIC_LDO_EN_BIT, 0U);
        dev->power_on = false;
        return true;
    }

    if (vmch_mv <= 2900U) {
        vmch_sel = MTK_PMIC_VMCH_SEL_2900MV;
    } else if (vmch_mv <= 3000U) {
        vmch_sel = MTK_PMIC_VMCH_SEL_3000MV;
    } else {
        vmch_sel = MTK_PMIC_VMCH_SEL_3300MV;
    }

    if (vmc_mv <= 1800U) {
        vmc_sel = MTK_PMIC_VMC_SEL_1800MV;
    } else if (vmc_mv <= 2900U) {
        vmc_sel = MTK_PMIC_VMC_SEL_2900MV;
    } else if (vmc_mv <= 3000U) {
        vmc_sel = MTK_PMIC_VMC_SEL_3000MV;
    } else {
        vmc_sel = MTK_PMIC_VMC_SEL_3300MV;
    }

    if (!mtk_msdc_pmic_rmw16(dev, MTK_PMIC_VMCH_ANA_CON0, MTK_PMIC_VMCH_VSEL_MASK,
                             (uint16_t)(vmch_sel << MTK_PMIC_VMCH_VSEL_SHIFT))) {
        return false;
    }
    if (!mtk_msdc_pmic_rmw16(dev, MTK_PMIC_VMC_ANA_CON0, MTK_PMIC_VMC_VSEL_MASK,
                             (uint16_t)(vmc_sel << MTK_PMIC_VMC_VSEL_SHIFT))) {
        return false;
    }
    if (!mtk_msdc_pmic_rmw16(dev, MTK_PMIC_LDO_VMCH_CON0, MTK_PMIC_LDO_EN_BIT, MTK_PMIC_LDO_EN_BIT)) {
        return false;
    }
    if (!mtk_msdc_pmic_rmw16(dev, MTK_PMIC_LDO_VMC_CON0, MTK_PMIC_LDO_EN_BIT, MTK_PMIC_LDO_EN_BIT)) {
        return false;
    }
    if (dev->ops.delay_us != NULL) {
        dev->ops.delay_us(dev->ctx, 5000U); /* 5 ms LDO settle */
    }
    dev->power_on = true;
    return true;
}

static inline bool
mtk_msdc_card_present(const struct mtk_msdc_dev *dev)
{
    uint32_t din0;
    bool high;

    if (dev == NULL || dev->ops.read32 == NULL) {
        return false;
    }
    din0 = dev->ops.read32(dev->ctx, MTK_MSDC_REG_GPIO, MTK_GPIO_DIN0);
    if (din0 == 0xFFFFFFFFU) {
        return false;
    }
    high = ((din0 & (1U << MTK_MSDC1_CD_GPIO)) != 0U);
    return dev->cd_active_low ? !high : high;
}

/* =========================================================================
 * 4. MSDC1 Core Init, Reset, Clock Divider & GPD/BD Checksum
 * ========================================================================= */

static inline bool
mtk_msdc_wait_clear(struct mtk_msdc_dev *dev, uint32_t reg, uint32_t mask)
{
    uint32_t i;
    for (i = 0U; i < MTK_MSDC_POLL_LIMIT; i++) {
        uint32_t v = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, reg);
        if (v == 0xFFFFFFFFU) {
            return false;
        }
        if ((v & mask) == 0U) {
            return true;
        }
        if (dev->ops.delay_us != NULL) {
            dev->ops.delay_us(dev->ctx, 1U);
        }
    }
    return false;
}

static inline bool
mtk_msdc_wait_set(struct mtk_msdc_dev *dev, uint32_t reg, uint32_t mask)
{
    uint32_t i;
    for (i = 0U; i < MTK_MSDC_POLL_LIMIT; i++) {
        uint32_t v = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, reg);
        if (v == 0xFFFFFFFFU) {
            return false;
        }
        if ((v & mask) != 0U) {
            return true;
        }
        if (dev->ops.delay_us != NULL) {
            dev->ops.delay_us(dev->ctx, 1U);
        }
    }
    return false;
}

static inline bool
mtk_msdc_clear_fifo(struct mtk_msdc_dev *dev)
{
    uint32_t v = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_FIFOCS);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_FIFOCS, v | MSDC_FIFOCS_CLR);
    return mtk_msdc_wait_clear(dev, MSDC_FIFOCS, MSDC_FIFOCS_CLR);
}

static inline bool
mtk_msdc_reset_hw(struct mtk_msdc_dev *dev)
{
    uint32_t v = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG, v | MSDC_CFG_RST);
    if (!mtk_msdc_wait_clear(dev, MSDC_CFG, MSDC_CFG_RST)) {
        return false;
    }
    if (!mtk_msdc_clear_fifo(dev)) {
        return false;
    }
    v = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT, v);
    return true;
}

/*
 * Exact MT6789 (mt8183_compat) hardware init sequence from Linux mtk-sd.c.
 */
static inline bool
mtk_msdc_init_hw(struct mtk_msdc_dev *dev)
{
    uint32_t cfg;
    uint32_t pb1;
    uint32_t pb2;
    uint32_t top_ctl;
    uint32_t top_cmd;
    uint32_t fifo_cfg;
    uint32_t emmc50_cfg2;

    if (dev == NULL || dev->ops.read32 == NULL || dev->ops.write32 == NULL) {
        return false;
    }

    mtk_msdc_set_pinmux(dev);
    if (!mtk_msdc_enable_clocks(dev, MTK_TOP_MSDC30_1_PARENT_208M, 208000000U)) {
        return false;
    }

    /* Configure SD/MMC mode + free-running clock, then reset (strictly post-clock-ungate) */
    cfg = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG);
    {
        uint32_t ps = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_PS);
        dev->probe_msdc_cfg = cfg;
        dev->probe_msdc_ps = ps;
        if (cfg == 0xFFFFFFFFU || ps == 0xFFFFFFFFU || (cfg == 0U && ps == 0U)) {
            mtk_msdc_disable_clocks(dev);
            return false;
        }
    }
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG,
                     cfg | MSDC_CFG_MODE | MSDC_CFG_CKPDN);
    if (!mtk_msdc_reset_hw(dev)) {
        mtk_msdc_disable_clocks(dev);
        return false;
    }

    /* Disable interrupts (polled mode) and clear any pending W1C flags */
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INTEN, 0U);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT,
                     dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT));

    /* Disable internal CD (CPDAY11 uses external GPIO7) */
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, SDC_CFG,
                     (dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, SDC_CFG) & ~SDC_CFG_INSWKUP) |
                     (0xFFU << SDC_CFG_DTOC_SHIFT));
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_PS,
                     dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_PS) & ~MSDC_PS_CDEN);

    /* Clear TOP pad control & IOCON */
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_TOP, EMMC_TOP_CONTROL, 0U);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_TOP, EMMC_TOP_CMD, 0U);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_IOCON, 0U);

    /* Program MT6789 (mt8183_compat) PATCH_BIT0 / 1 / 2 + 64G support */
    pb2 = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_PATCH_BIT2);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_PATCH_BIT0, MSDC_PB0_DEFAULT);

    pb1 = MSDC_PB1_DEFAULT_BASE;
    emmc50_cfg2 = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, EMMC50_CFG2);
    if ((emmc50_cfg2 & EMMC50_CFG2_AXI_SET_LEN_MASK) == 0U) {
        pb1 |= MSDC_PB1_SINGLE_BURST;
    }

    fifo_cfg = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, SDC_FIFO_CFG);
    fifo_cfg &= ~(SDC_FIFO_CFG_WRVALIDSEL | SDC_FIFO_CFG_RDVALIDSEL);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, SDC_FIFO_CFG, fifo_cfg);

    pb2 = (pb2 & ~(MSDC_PB2_RESPWAIT_MASK | MSDC_PB2_CFGRESP)) |
          MSDC_PB2_RESPWAIT_3 | MSDC_PB2_CFGCRCSTS | MSDC_PB2_SUPPORT_64G;

    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_PATCH_BIT1, pb1);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_PATCH_BIT2, pb2);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, EMMC50_CFG0,
                     dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, EMMC50_CFG0) |
                     EMMC50_CFG0_CFCSTS_SEL);

    /* Enhance RX + data-tune TOP pad enables (mt8183_compat) */
    top_ctl = dev->ops.read32(dev->ctx, MTK_MSDC_REG_TOP, EMMC_TOP_CONTROL);
    top_cmd = dev->ops.read32(dev->ctx, MTK_MSDC_REG_TOP, EMMC_TOP_CMD);
    top_ctl |= EMMC_TOP_CTL_SDC_RX_ENH_EN | EMMC_TOP_CTL_PAD_DAT_RXDLY_SEL;
    top_ctl &= ~EMMC_TOP_CTL_DATA_K_VALUE_SEL;
    top_cmd |= EMMC_TOP_CMD_PAD_CMD_RXDLY_SEL;
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_TOP, EMMC_TOP_CONTROL, top_ctl);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_TOP, EMMC_TOP_CMD, top_cmd);

    dev->initialized = true;
    return true;
}

static inline void
mtk_msdc_calc_clock_div(uint32_t src_hz, uint32_t target_hz,
                        uint32_t *out_mode, uint32_t *out_div, uint32_t *out_actual_hz)
{
    uint32_t mode;
    uint32_t div;
    uint32_t actual;

    if (target_hz == 0U || src_hz == 0U) {
        mode = 0U;
        div = 0xFFFU;
        actual = 0U;
    } else if (target_hz >= src_hz) {
        mode = 1U;
        div = 0U;
        actual = src_hz;
    } else if (target_hz >= (src_hz >> 1)) {
        mode = 0U;
        div = 0U;
        actual = src_hz >> 1;
    } else {
        uint64_t denom = (uint64_t)target_hz << 2;
        uint64_t q = ((uint64_t)src_hz + denom - 1ULL) / denom;
        if (q == 0ULL) {
            q = 1ULL;
        }
        if (q > 0xFFFULL) {
            q = 0xFFFULL;
        }
        mode = 0U;
        div = (uint32_t)q;
        actual = (src_hz >> 2) / div;
    }

    if (out_mode != NULL) {
        *out_mode = mode;
    }
    if (out_div != NULL) {
        *out_div = div;
    }
    if (out_actual_hz != NULL) {
        *out_actual_hz = actual;
    }
}

static inline bool
mtk_msdc_set_clock(struct mtk_msdc_dev *dev, uint32_t target_hz)
{
    uint32_t cfg;
    uint32_t mode = 0U;
    uint32_t div = 0U;
    uint32_t actual = 0U;

    if (dev == NULL || !dev->initialized) {
        return false;
    }

    cfg = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG);
    if (target_hz == 0U) {
        dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG, cfg & ~MSDC_CFG_CKPDN);
        dev->bus_clk_hz = 0U;
        return true;
    }

    mtk_msdc_calc_clock_div(dev->src_clk_hz, target_hz, &mode, &div, &actual);

    /* Gate MSDC1_SRC while changing 12-bit CKDIV_EXTRA / CKMOD_EXTRA */
    cfg &= ~(MSDC_CFG_CKPDN | MSDC_CFG_HS400_CK_MODE_EXTRA |
             MSDC_CFG_CKMOD_EXTRA_MASK | MSDC_CFG_CKDIV_EXTRA_MASK);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG, cfg);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_INFRACFG, MTK_INFRA_CG1_SET,
                     MTK_INFRA_CG1_MSDC1_SRC_BIT);

    cfg |= ((mode & 0x3U) << MSDC_CFG_CKMOD_EXTRA_SHIFT) |
           ((div & 0xFFFU) << MSDC_CFG_CKDIV_EXTRA_SHIFT);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG, cfg);

    dev->ops.write32(dev->ctx, MTK_MSDC_REG_INFRACFG, MTK_INFRA_CG1_CLR,
                     MTK_INFRA_CG1_MSDC1_SRC_BIT);

    if (!mtk_msdc_wait_set(dev, MSDC_CFG, MSDC_CFG_CKSTB)) {
        return false;
    }

    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG, cfg | MSDC_CFG_CKPDN);
    dev->bus_clk_hz = actual;
    return true;
}

static inline void
mtk_msdc_set_bus_width(struct mtk_msdc_dev *dev, uint8_t width)
{
    uint32_t sdc;
    uint32_t field = (width == 4U) ? SDC_CFG_BUSWIDTH_4BIT : SDC_CFG_BUSWIDTH_1BIT;

    if (dev == NULL || !dev->initialized) {
        return;
    }
    sdc = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, SDC_CFG);
    sdc = (sdc & ~SDC_CFG_BUSWIDTH_MASK) | (field << SDC_CFG_BUSWIDTH_SHIFT);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, SDC_CFG, sdc);
}

static inline uint8_t
mtk_msdc_dma_checksum(const void *desc, size_t len)
{
    const uint8_t *p = (const uint8_t *)desc;
    uint32_t sum = 0U;
    size_t i;

    for (i = 0U; i < len; i++) {
        sum += (uint32_t)p[i];
    }
    return (uint8_t)(0xFFU - (sum & 0xFFU));
}

/* =========================================================================
 * 5. Command Execution, PIO Transfer & 36-bit GPD/BD DMA Transfer
 * ========================================================================= */

static inline bool
mtk_msdc_send_cmd_raw(struct mtk_msdc_dev *dev, uint8_t opcode, uint32_t arg,
                      uint32_t resp_type, uint32_t extra_flags,
                      uint32_t resp_out[4])
{
    uint32_t rawcmd;
    uint32_t i;

    if (dev == NULL || !dev->initialized) {
        return false;
    }

    if (!mtk_msdc_wait_clear(dev, SDC_STS, SDC_STS_CMDBUSY | SDC_STS_SDCBUSY)) {
        dev->cmd_errors++;
        return false;
    }

    /* Clear stale command status flags */
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT,
                     MSDC_INT_CMDRDY | MSDC_INT_CMD_ERR_MASK |
                     MSDC_INT_XFER_COMPL | MSDC_INT_DAT_ERR_MASK);

    rawcmd = ((uint32_t)(opcode & SDC_CMD_OPCODE_MASK)) |
             ((resp_type & 0x7U) << SDC_CMD_RSPTYP_SHIFT) |
             extra_flags;
    if (opcode == SD_CMD_STOP_TRANSMISSION) {
        rawcmd |= SDC_CMD_STOP;
    }

    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, SDC_ARG, arg);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, SDC_CMD, rawcmd);
    dev->cmd_count++;

    for (i = 0U; i < MTK_MSDC_POLL_LIMIT; i++) {
        uint32_t intr = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT);
        if (intr == 0xFFFFFFFFU) {
            dev->cmd_errors++;
            return false;
        }
        if ((intr & MSDC_INT_CMD_ERR_MASK) != 0U) {
            dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT, intr & MSDC_INT_CMD_ERR_MASK);
            dev->cmd_errors++;
            return false;
        }
        if ((intr & MSDC_INT_CMDRDY) != 0U) {
            dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT, MSDC_INT_CMDRDY);
            if (resp_out != NULL) {
                if (resp_type == MSDC_RESP_R2) {
                    resp_out[0] = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, SDC_RESP3);
                    resp_out[1] = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, SDC_RESP2);
                    resp_out[2] = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, SDC_RESP1);
                    resp_out[3] = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, SDC_RESP0);
                } else if (resp_type != MSDC_RESP_NONE) {
                    resp_out[0] = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, SDC_RESP0);
                    resp_out[1] = 0U;
                    resp_out[2] = 0U;
                    resp_out[3] = 0U;
                }
            }
            if (resp_type == MSDC_RESP_R1B) {
                if (!mtk_msdc_wait_clear(dev, SDC_STS, SDC_STS_SDCBUSY)) {
                    dev->cmd_errors++;
                    return false;
                }
            }
            return true;
        }
        if (dev->ops.delay_us != NULL) {
            dev->ops.delay_us(dev->ctx, 1U);
        }
    }

    dev->cmd_errors++;
    return false;
}

static inline bool
mtk_msdc_pio_data_xfer(struct mtk_msdc_dev *dev, uint8_t opcode, uint32_t arg,
                       uint8_t *buf, uint32_t blocks, uint32_t blklen, bool is_write)
{
    uint32_t cfg;
    uint32_t total_bytes;
    uint32_t pos = 0U;
    uint32_t flags;
    uint32_t resp[4] = { 0U, 0U, 0U, 0U };
    uint32_t spins;

    if (dev == NULL || !dev->initialized || buf == NULL || blocks == 0U ||
        blklen == 0U || (blklen & 3U) != 0U || blklen > 4095U) {
        return false;
    }

    total_bytes = blocks * blklen;
    if (!mtk_msdc_clear_fifo(dev)) {
        return false;
    }

    cfg = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG, cfg | MSDC_CFG_PIO);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, SDC_BLK_NUM, blocks);

    flags = ((blklen & 0xFFFU) << SDC_CMD_BLKLEN_SHIFT) |
            ((blocks > 1U) ? SDC_CMD_DTYPE_MULTI : SDC_CMD_DTYPE_SINGLE) |
            (is_write ? SDC_CMD_RW_WRITE : 0U);

    if (!mtk_msdc_send_cmd_raw(dev, opcode, arg, MSDC_RESP_R1, flags, resp)) {
        return false;
    }

    spins = 0U;
    while (pos < total_bytes && spins < MTK_MSDC_POLL_LIMIT) {
        uint32_t intr = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT);
        uint32_t fifocs;
        if (intr == 0xFFFFFFFFU || (intr & MSDC_INT_DAT_ERR_MASK) != 0U) {
            dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT, intr & MSDC_INT_DAT_ERR_MASK);
            dev->data_errors++;
            (void)mtk_msdc_reset_hw(dev);
            return false;
        }
        fifocs = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_FIFOCS);
        if (!is_write) {
            uint32_t rxcnt = fifocs & MSDC_FIFOCS_RXCNT_MASK;
            if (rxcnt >= 4U) {
                uint32_t w = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_RXDATA);
                buf[pos]     = (uint8_t)(w & 0xFFU);
                buf[pos + 1U] = (uint8_t)((w >> 8) & 0xFFU);
                buf[pos + 2U] = (uint8_t)((w >> 16) & 0xFFU);
                buf[pos + 3U] = (uint8_t)((w >> 24) & 0xFFU);
                pos += 4U;
                spins = 0U;
                continue;
            }
        } else {
            uint32_t txcnt = (fifocs & MSDC_FIFOCS_TXCNT_MASK) >> MSDC_FIFOCS_TXCNT_SHIFT;
            if (txcnt + 4U <= MSDC_FIFO_DEPTH_BYTES) {
                uint32_t w = (uint32_t)buf[pos] |
                             ((uint32_t)buf[pos + 1U] << 8) |
                             ((uint32_t)buf[pos + 2U] << 16) |
                             ((uint32_t)buf[pos + 3U] << 24);
                dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_TXDATA, w);
                pos += 4U;
                spins = 0U;
                continue;
            }
        }
        if (dev->ops.delay_us != NULL) {
            dev->ops.delay_us(dev->ctx, 1U);
        }
        spins++;
    }

    if (pos != total_bytes) {
        dev->data_errors++;
        (void)mtk_msdc_reset_hw(dev);
        return false;
    }

    /* Wait for XFER_COMPL */
    for (spins = 0U; spins < MTK_MSDC_POLL_LIMIT; spins++) {
        uint32_t intr = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT);
        if ((intr & MSDC_INT_DAT_ERR_MASK) != 0U) {
            dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT, intr & MSDC_INT_DAT_ERR_MASK);
            dev->data_errors++;
            (void)mtk_msdc_reset_hw(dev);
            return false;
        }
        if ((intr & MSDC_INT_XFER_COMPL) != 0U) {
            dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT, MSDC_INT_XFER_COMPL);
            dev->pio_transfers++;
            return true;
        }
        if (dev->ops.delay_us != NULL) {
            dev->ops.delay_us(dev->ctx, 1U);
        }
    }

    dev->data_errors++;
    return false;
}

static inline void
mtk_msdc_prepare_gpd_bd(struct mtk_msdc_dev *dev, uint64_t data_phys, uint32_t data_len)
{
    uint64_t next_gpd_phys = dev->gpd_phys + (uint64_t)sizeof(struct mtk_msdc_gpd);

    /* Terminator GPD (HWO = 0) */
    memset(&dev->gpd[1], 0, sizeof(dev->gpd[1]));

    /* Single contiguous BD (EOL = 1, 36-bit ptr, 24-bit len, checksum over 16 B) */
    memset(&dev->bd[0], 0, sizeof(dev->bd[0]));
    dev->bd[0].bd_info = BDMA_DESC_EOL |
                         ((uint32_t)((data_phys >> 32) & 0xFU) << BDMA_DESC_PTR_H4_SHIFT);
    dev->bd[0].next = 0U;
    dev->bd[0].ptr = (uint32_t)(data_phys & 0xFFFFFFFFULL);
    dev->bd[0].bd_data_len = data_len & BDMA_DESC_BUFLEN_EXT_MASK;
    dev->bd[0].bd_info |= ((uint32_t)mtk_msdc_dma_checksum(&dev->bd[0], 16U) << BDMA_DESC_CSUM_SHIFT);

    /* Active GPD pointing to bd[0] with HWO=1, BDP=1, checksum over first 16 B */
    memset(&dev->gpd[0], 0, sizeof(dev->gpd[0]));
    dev->gpd[0].gpd_info = GPDMA_DESC_HWO | GPDMA_DESC_BDP |
                           ((uint32_t)((next_gpd_phys >> 32) & 0xFU) << GPDMA_DESC_NEXT_H4_SHIFT) |
                           ((uint32_t)((dev->bd_phys >> 32) & 0xFU) << GPDMA_DESC_PTR_H4_SHIFT);
    dev->gpd[0].next = (uint32_t)(next_gpd_phys & 0xFFFFFFFFULL);
    dev->gpd[0].ptr = (uint32_t)(dev->bd_phys & 0xFFFFFFFFULL);
    dev->gpd[0].gpd_info |= ((uint32_t)mtk_msdc_dma_checksum(&dev->gpd[0], 16U) << GPDMA_DESC_CSUM_SHIFT);
}

static inline bool
mtk_msdc_dma_data_xfer(struct mtk_msdc_dev *dev, uint8_t opcode, uint32_t arg,
                       uint8_t *buf, uint32_t blocks, uint32_t blklen, bool is_write)
{
    uint32_t total_bytes;
    uint32_t cfg;
    uint32_t dma_cfg;
    uint32_t dma_ctrl;
    uint32_t flags;
    uint32_t resp[4] = { 0U, 0U, 0U, 0U };
    uint32_t spins;

    if (dev == NULL || !dev->initialized || buf == NULL || blocks == 0U ||
        dev->gpd == NULL || dev->bd == NULL || dev->dma_buf == NULL) {
        return false;
    }

    total_bytes = blocks * blklen;
    if (total_bytes > dev->dma_buf_size || total_bytes > BDMA_DESC_BUFLEN_EXT_MASK) {
        return false;
    }

    if (is_write) {
        memcpy(dev->dma_buf, buf, total_bytes);
    }

    if (!mtk_msdc_clear_fifo(dev)) {
        return false;
    }

    /* Select DMA mode (MSDC_CFG_PIO = 0) */
    cfg = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_CFG, cfg & ~MSDC_CFG_PIO);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, SDC_BLK_NUM, blocks);

    mtk_msdc_prepare_gpd_bd(dev, dev->dma_buf_phys, total_bytes);

    dma_cfg = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_CFG);
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_CFG, dma_cfg | MSDC_DMA_CFG_DECSEN);

    dma_ctrl = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_CTRL);
    dma_ctrl = (dma_ctrl & ~(MSDC_DMA_CTRL_START | MSDC_DMA_CTRL_STOP |
                             MSDC_DMA_CTRL_RESUME | (0x7U << 12) |
                             MSDC_DMA_CTRL_MODE_DESC)) |
               MSDC_DMA_CTRL_BURST_64B | MSDC_DMA_CTRL_MODE_DESC;
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_CTRL, dma_ctrl);

    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_SA_H4BIT,
                     (uint32_t)((dev->gpd_phys >> 32) & 0xFU));
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_SA,
                     (uint32_t)(dev->gpd_phys & 0xFFFFFFFFULL));

    flags = ((blklen & 0xFFFU) << SDC_CMD_BLKLEN_SHIFT) |
            ((blocks > 1U) ? SDC_CMD_DTYPE_MULTI : SDC_CMD_DTYPE_SINGLE) |
            (is_write ? SDC_CMD_RW_WRITE : 0U);

    if (!mtk_msdc_send_cmd_raw(dev, opcode, arg, MSDC_RESP_R1, flags, resp)) {
        dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_CTRL, MSDC_DMA_CTRL_STOP);
        (void)mtk_msdc_wait_clear(dev, MSDC_DMA_CFG, MSDC_DMA_CFG_STS);
        return false;
    }

    /* Drain Normal Non-Cacheable (WriteCombine) GPD/BD/TX writes before kicking DMA */
    mtk_msdc_dma_barrier();
    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_CTRL, dma_ctrl | MSDC_DMA_CTRL_START);

    for (spins = 0U; spins < MTK_MSDC_POLL_LIMIT; spins++) {
        uint32_t intr = dev->ops.read32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT);
        if (intr == 0xFFFFFFFFU || (intr & MSDC_INT_DAT_ERR_MASK) != 0U) {
            dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT, intr & MSDC_INT_DAT_ERR_MASK);
            dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_CTRL, MSDC_DMA_CTRL_STOP);
            (void)mtk_msdc_wait_clear(dev, MSDC_DMA_CFG, MSDC_DMA_CFG_STS);
            dev->data_errors++;
            (void)mtk_msdc_reset_hw(dev);
            return false;
        }
        if ((intr & MSDC_INT_XFER_COMPL) != 0U) {
            dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_INT,
                             MSDC_INT_XFER_COMPL | MSDC_INT_DXFER_DONE);
            (void)mtk_msdc_wait_clear(dev, MSDC_DMA_CFG, MSDC_DMA_CFG_STS);
            if (!is_write) {
                mtk_msdc_dma_barrier();
                memcpy(buf, dev->dma_buf, total_bytes);
            }
            dev->dma_transfers++;
            return true;
        }
        if (dev->ops.delay_us != NULL) {
            dev->ops.delay_us(dev->ctx, 1U);
        }
    }

    dev->ops.write32(dev->ctx, MTK_MSDC_REG_CORE, MSDC_DMA_CTRL, MSDC_DMA_CTRL_STOP);
    (void)mtk_msdc_wait_clear(dev, MSDC_DMA_CFG, MSDC_DMA_CFG_STS);
    dev->data_errors++;
    return false;
}

/* =========================================================================
 * 6. SD 2.0 / 3.0 Card CID/CSD Parsers, Enumeration & Block I/O
 * ========================================================================= */

static inline uint32_t
mtk_sd_extract_bits(const uint32_t r[4], uint32_t msb, uint32_t lsb)
{
    /* r[0]=bits[127:96], r[1]=bits[95:64], r[2]=bits[63:32], r[3]=bits[31:0] */
    uint32_t width = msb - lsb + 1U;
    uint32_t word_idx = 3U - (lsb >> 5);
    uint32_t bit_off = lsb & 31U;
    uint32_t val = r[word_idx] >> bit_off;

    if (bit_off + width > 32U && word_idx > 0U) {
        val |= r[word_idx - 1U] << (32U - bit_off);
    }
    if (width < 32U) {
        val &= (1U << width) - 1U;
    }
    return val;
}

static inline void
mtk_sd_parse_cid(const uint32_t cid[4], struct mtk_sd_card_info *card)
{
    uint8_t prv;
    if (cid == NULL || card == NULL) {
        return;
    }
    card->mid = (uint8_t)mtk_sd_extract_bits(cid, 127U, 120U);
    card->oid[0] = (char)mtk_sd_extract_bits(cid, 119U, 112U);
    card->oid[1] = (char)mtk_sd_extract_bits(cid, 111U, 104U);
    card->oid[2] = '\0';
    card->pnm[0] = (char)mtk_sd_extract_bits(cid, 103U, 96U);
    card->pnm[1] = (char)mtk_sd_extract_bits(cid, 95U, 88U);
    card->pnm[2] = (char)mtk_sd_extract_bits(cid, 87U, 80U);
    card->pnm[3] = (char)mtk_sd_extract_bits(cid, 79U, 72U);
    card->pnm[4] = (char)mtk_sd_extract_bits(cid, 71U, 64U);
    card->pnm[5] = '\0';
    prv = (uint8_t)mtk_sd_extract_bits(cid, 63U, 56U);
    card->prv_major = (uint8_t)((prv >> 4) & 0x0FU);
    card->prv_minor = (uint8_t)(prv & 0x0FU);
    card->psn = mtk_sd_extract_bits(cid, 55U, 24U);
}

static inline bool
mtk_sd_parse_csd(const uint32_t csd[4], struct mtk_sd_card_info *card)
{
    uint32_t csd_struct;
    uint32_t wp_bits;

    if (csd == NULL || card == NULL) {
        return false;
    }

    csd_struct = mtk_sd_extract_bits(csd, 127U, 126U);
    wp_bits = mtk_sd_extract_bits(csd, 13U, 12U);
    card->write_protected = (wp_bits != 0U);

    if (csd_struct == 1U) {
        /* CSD Version 2.0 (SDHC / SDXC): capacity = (C_SIZE + 1) * 512 KiB = (C_SIZE + 1) * 1024 blocks */
        uint64_t c_size = (uint64_t)mtk_sd_extract_bits(csd, 69U, 48U);
        card->total_blocks = (c_size + 1ULL) * 1024ULL;
        return card->total_blocks > 0ULL;
    }

    if (csd_struct == 0U) {
        /* CSD Version 1.0 (SDSC): bytes = (C_SIZE + 1) * 2^(C_SIZE_MULT + 2) * 2^(READ_BL_LEN) */
        uint64_t c_size = (uint64_t)mtk_sd_extract_bits(csd, 73U, 62U);
        uint32_t c_size_mult = mtk_sd_extract_bits(csd, 49U, 47U);
        uint32_t read_bl_len = mtk_sd_extract_bits(csd, 83U, 80U);
        uint32_t shift;
        if (read_bl_len < 9U || read_bl_len > 11U) {
            return false;
        }
        shift = (c_size_mult + 2U) + (read_bl_len - 9U);
        card->total_blocks = (c_size + 1ULL) << shift;
        return card->total_blocks > 0ULL;
    }

    return false;
}

static inline bool
mtk_sd_enumerate_card(struct mtk_msdc_dev *dev)
{
    uint32_t resp[4] = { 0U, 0U, 0U, 0U };
    uint32_t attempt;
    bool v2_card = false;
    bool ready = false;

    if (dev == NULL || !dev->initialized) {
        return false;
    }

    memset(&dev->card, 0, sizeof(dev->card));

    /* Power on VMCH (3.3 V) and VMC (3.3 V) if PMIC hooks are available */
    if (dev->ops.pmic_read16 != NULL && dev->ops.pmic_write16 != NULL) {
        if (!mtk_msdc_power_rails(dev, true, 3300U, 3300U)) {
            return false;
        }
    }

    mtk_msdc_set_bus_width(dev, 1U);
    if (!mtk_msdc_set_clock(dev, 400000U)) {
        return false;
    }
    if (dev->ops.delay_us != NULL) {
        dev->ops.delay_us(dev->ctx, 2000U); /* >= 74 SD clock cycles @ 400 kHz */
    }

    /* 1. CMD0: GO_IDLE_STATE */
    if (!mtk_msdc_send_cmd_raw(dev, SD_CMD_GO_IDLE_STATE, 0U, MSDC_RESP_NONE, 0U, NULL)) {
        return false;
    }

    /* 2. CMD8: SEND_IF_COND (2.7-3.6V, check pattern 0xAA) */
    if (mtk_msdc_send_cmd_raw(dev, SD_CMD_SEND_IF_COND, 0x000001AAU, MSDC_RESP_R1, 0U, resp)) {
        if ((resp[0] & 0xFFFU) == 0x1AAU) {
            v2_card = true;
        } else {
            return false;
        }
    }

    /* 3. CMD55 + ACMD41: SD_SEND_OP_COND until OCR busy bit 31 sets */
    for (attempt = 0U; attempt < 200U; attempt++) {
        uint32_t acmd_arg = SD_OCR_VDD_WINDOW | (v2_card ? SD_OCR_HCS : 0U);
        if (!mtk_msdc_send_cmd_raw(dev, SD_CMD_APP_CMD, 0U, MSDC_RESP_R1, 0U, resp)) {
            return false;
        }
        if (!mtk_msdc_send_cmd_raw(dev, SD_ACMD_SD_SEND_OP_COND, acmd_arg, MSDC_RESP_R3, 0U, resp)) {
            return false;
        }
        if ((resp[0] & SD_OCR_BUSY) != 0U) {
            dev->card.ocr = resp[0];
            dev->card.is_sdhc = ((resp[0] & SD_OCR_HCS) != 0U);
            ready = true;
            break;
        }
        if (dev->ops.delay_us != NULL) {
            dev->ops.delay_us(dev->ctx, 5000U);
        }
    }
    if (!ready) {
        return false;
    }

    /* 4. CMD2: ALL_SEND_CID (R2) */
    if (!mtk_msdc_send_cmd_raw(dev, SD_CMD_ALL_SEND_CID, 0U, MSDC_RESP_R2, 0U, dev->card.cid)) {
        return false;
    }
    mtk_sd_parse_cid(dev->card.cid, &dev->card);

    /* 5. CMD3: SEND_RELATIVE_ADDR (R6) */
    if (!mtk_msdc_send_cmd_raw(dev, SD_CMD_SEND_RELATIVE_ADDR, 0U, MSDC_RESP_R1, 0U, resp)) {
        return false;
    }
    dev->card.rca = (uint16_t)((resp[0] >> 16) & 0xFFFFU);
    if (dev->card.rca == 0U) {
        return false;
    }

    /* 6. CMD9: SEND_CSD (R2) */
    if (!mtk_msdc_send_cmd_raw(dev, SD_CMD_SEND_CSD, ((uint32_t)dev->card.rca) << 16,
                               MSDC_RESP_R2, 0U, dev->card.csd)) {
        return false;
    }
    if (!mtk_sd_parse_csd(dev->card.csd, &dev->card)) {
        return false;
    }

    /* 7. CMD7: SELECT_CARD (R1b) */
    if (!mtk_msdc_send_cmd_raw(dev, SD_CMD_SELECT_CARD, ((uint32_t)dev->card.rca) << 16,
                               MSDC_RESP_R1B, 0U, resp)) {
        return false;
    }

    /* 8. CMD55 + ACMD6: switch to 4-bit bus width */
    if (mtk_msdc_send_cmd_raw(dev, SD_CMD_APP_CMD, ((uint32_t)dev->card.rca) << 16,
                              MSDC_RESP_R1, 0U, resp) &&
        mtk_msdc_send_cmd_raw(dev, SD_ACMD_SET_BUS_WIDTH, 2U, MSDC_RESP_R1, 0U, resp)) {
        mtk_msdc_set_bus_width(dev, 4U);
        dev->card.bus_width = 4U;
    } else {
        dev->card.bus_width = 1U;
    }

    /* 9. CMD16: SET_BLOCKLEN = 512 (required for SDSC, harmless for SDHC) */
    if (!dev->card.is_sdhc) {
        if (!mtk_msdc_send_cmd_raw(dev, SD_CMD_SET_BLOCKLEN, MTK_SD_BLOCK_SIZE,
                                   MSDC_RESP_R1, 0U, resp)) {
            return false;
        }
    }

    /* 10. Raise bus clock to 25 MHz Default Speed (try CMD6 HS 50 MHz if supported) */
    (void)mtk_msdc_set_clock(dev, 25000000U);
    if (v2_card) {
        uint8_t sw_status[64];
        memset(sw_status, 0, sizeof(sw_status));
        /* CMD6 mode 1 (switch), group 1 = High Speed (1) */
        if (mtk_msdc_pio_data_xfer(dev, SD_CMD_SWITCH_FUNC, 0x80FFFFF1U,
                                   sw_status, 1U, 64U, false)) {
            if ((sw_status[16] & 0x0FU) == 0x01U) {
                if (mtk_msdc_set_clock(dev, 50000000U)) {
                    dev->card.high_speed = true;
                }
            }
        }
    }

    dev->card.present = true;
    dev->card.initialized = true;
    return true;
}

static inline void
mtk_sd_power_down_card(struct mtk_msdc_dev *dev)
{
    if (dev == NULL) {
        return;
    }
    if (dev->initialized) {
        (void)mtk_msdc_set_clock(dev, 0U);
        mtk_msdc_set_bus_width(dev, 1U);
    }
    (void)mtk_msdc_power_rails(dev, false, 0U, 0U);
    memset(&dev->card, 0, sizeof(dev->card));
}

static inline bool
mtk_sd_transfer_blocks(struct mtk_msdc_dev *dev, uint64_t lba, uint32_t count,
                       uint8_t *buf, bool is_write)
{
    uint32_t arg;
    uint8_t opcode;
    bool ok;

    if (dev == NULL || !dev->initialized || !dev->card.initialized ||
        buf == NULL || count == 0U) {
        return false;
    }
    if (is_write && dev->card.write_protected) {
        return false;
    }
    if (lba >= dev->card.total_blocks || (uint64_t)count > (dev->card.total_blocks - lba)) {
        return false;
    }
    if (!dev->card.is_sdhc) {
        if (lba > (0xFFFFFFFFULL >> 9)) {
            return false;
        }
        arg = (uint32_t)(lba << 9);
    } else {
        if (lba > 0xFFFFFFFFULL) {
            return false;
        }
        arg = (uint32_t)lba;
    }

    if (is_write) {
        opcode = (count == 1U) ? SD_CMD_WRITE_SINGLE_BLOCK : SD_CMD_WRITE_MULTIPLE_BLOCK;
    } else {
        opcode = (count == 1U) ? SD_CMD_READ_SINGLE_BLOCK : SD_CMD_READ_MULTIPLE_BLOCK;
    }

    if (dev->gpd != NULL && dev->bd != NULL && dev->dma_buf != NULL &&
        ((uint64_t)count * MTK_SD_BLOCK_SIZE) <= dev->dma_buf_size) {
        ok = mtk_msdc_dma_data_xfer(dev, opcode, arg, buf, count, MTK_SD_BLOCK_SIZE, is_write);
    } else {
        ok = mtk_msdc_pio_data_xfer(dev, opcode, arg, buf, count, MTK_SD_BLOCK_SIZE, is_write);
    }

    if (count > 1U) {
        uint32_t stop_resp[4] = { 0U, 0U, 0U, 0U };
        if (!mtk_msdc_send_cmd_raw(dev, SD_CMD_STOP_TRANSMISSION, 0U,
                                   MSDC_RESP_R1B, 0U, stop_resp)) {
            ok = false;
        }
    }

    if (ok) {
        if (is_write) {
            dev->blocks_written += count;
        } else {
            dev->blocks_read += count;
        }
    }
    return ok;
}

static inline bool
mtk_sd_read_blocks(struct mtk_msdc_dev *dev, uint64_t lba, uint32_t count, uint8_t *out)
{
    return mtk_sd_transfer_blocks(dev, lba, count, out, false);
}

static inline bool
mtk_sd_write_blocks(struct mtk_msdc_dev *dev, uint64_t lba, uint32_t count, const uint8_t *in)
{
    return mtk_sd_transfer_blocks(dev, lba, count, (uint8_t *)(uintptr_t)in, true);
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_MSDC_HW_H */
