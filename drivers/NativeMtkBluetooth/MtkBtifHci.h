#ifndef MTK_BTIF_HCI_H
#define MTK_BTIF_HCI_H

/*
 * Coolpad CPDAY11 (MediaTek MT6789 / Helio G99, CONNSYS SOC2_2 + MT6631)
 * Pure C11 / C++20 BTIF + APDMA VFF + MediaTek STP + H4 HCI Protocol Core.
 *
 * Verified directly against MT6789 device tree (mt6789.dtsi), clock controller
 * (clk-mt6789-infra_ao.c), and the working Linux MT6789 CONNSYS/BTIF/STP/WMT
 * + btmtk_stp drivers:
 *   - btif@1100C000 (size 0x1000, GIC SPI 190)
 *   - apdma_btif_tx@10217B00 (SPI 184) & apdma_btif_rx@10217B80 (SPI 185)
 *   - infracfg_ao@10001000:
 *       CLK_IFRAO_BTIF         = IFRAO0 bit 31 (SET 0x80, CLR 0x84, STA 0x90)
 *       CLK_IFRAO_APDMA_PSEUDO = IFRAO0 bit 12 (SET 0x80, CLR 0x84, STA 0x90)
 *       CLK_IFRAO_AP_DMA       = IFRAO5 bit 31 (SET 0xD0, CLR 0xD4, STA 0xD8)
 *
 * IMPORTANT WIRE-PROTOCOL NOTE (verified in Linux mtk_connsys.h / mtk_stp.c):
 *   Real MT6789 CONNSYS STP channel IDs are:
 *     MTK_STP_CH_BT   = 0  (BT HCI H4 stream)
 *     MTK_STP_CH_FM   = 1
 *     MTK_STP_CH_GPS  = 2
 *     MTK_STP_CH_WIFI = 3
 *     MTK_STP_CH_WMT  = 4  (WMT power/firmware control)
 *     MTK_STP_CH_STP  = 5  (CONNSYS firmware assert reports)
 *     MTK_STP_CH_INFO = 6
 *     MTK_STP_CH_ANT  = 7
 *
 * Zero XNU headers, zero floating-point arithmetic, zero 128-bit division.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. MT6789 Physical Addresses, Clock Gates, BTIF & APDMA VFF Registers
 * ========================================================================= */

#define MTK_INFRACFG_AO_BASE           0x10001000ULL
#define MTK_INFRACFG_AO_SIZE           0x00001000U
#define MTK_INFRA_CG0_SET              0x0080U
#define MTK_INFRA_CG0_CLR              0x0084U
#define MTK_INFRA_CG0_STA              0x0090U
#define MTK_INFRA_CG0_APDMA_PSEUDO_BIT (1U << 12)
#define MTK_INFRA_CG0_BTIF_BIT         (1U << 31)

#define MTK_INFRA_CG5_SET              0x00D0U
#define MTK_INFRA_CG5_CLR              0x00D4U
#define MTK_INFRA_CG5_STA              0x00D8U
#define MTK_INFRA_CG5_AP_DMA_BIT       (1U << 31)

#define MTK_BTIF_BASE                  0x1100C000ULL
#define MTK_BTIF_SIZE                  0x00001000U
#define MTK_BTIF_GIC_SPI               190U

#define MTK_APDMA_BASE                 0x10217000ULL
#define MTK_APDMA_SIZE                 0x00001000U
#define MTK_APDMA_BTIF_TX_OFF          0x0B00U
#define MTK_APDMA_BTIF_RX_OFF          0x0B80U
#define MTK_APDMA_BTIF_TX_SPI          184U
#define MTK_APDMA_BTIF_RX_SPI          185U
#define MTK_BTIF_VFF_SIZE              8192U
#define MTK_BTIF_DMA_ADDR_MASK         0x0000000FFFFFFFFFULL /* 36-bit APDMA */

/* BTIF core registers (relative to MTK_BTIF_BASE) */
#define MTK_BTIF_RBR                   0x0000U /* RX Buffer Register (R) */
#define MTK_BTIF_THR                   0x0000U /* TX Holding Register (W) */
#define MTK_BTIF_IER                   0x0004U /* Interrupt Enable */
#define MTK_BTIF_IIR                   0x0008U /* Interrupt Identification (R) */
#define MTK_BTIF_FIFOCTRL              0x0008U /* FIFO Control (W) */
#define MTK_BTIF_FAKELCR               0x000CU /* Fake Line Control (must be 0) */
#define MTK_BTIF_LSR                   0x0014U /* Line Status */
#define MTK_BTIF_SLEEP_EN              0x0048U /* Sleep Enable */
#define MTK_BTIF_DMA_EN                0x004CU /* DMA Enable */
#define MTK_BTIF_RTOCNT                0x0054U /* RX Timeout Counter */
#define MTK_BTIF_TRI_LVL               0x0060U /* TX/RX Trigger Level */
#define MTK_BTIF_WAK                   0x0064U /* CONNSYS Wakeup */
#define MTK_BTIF_WAT_TIME              0x0068U /* Async Wait Time */
#define MTK_BTIF_HANDSHAKE             0x006CU /* Hardware Handshake */

#define MTK_BTIF_IER_RXFEN             (1U << 0)
#define MTK_BTIF_IER_TXEEN             (1U << 1)

#define MTK_BTIF_IIR_NINT              (1U << 0)
#define MTK_BTIF_IIR_TX_EMPTY          (1U << 1)
#define MTK_BTIF_IIR_RX                (1U << 2)

#define MTK_BTIF_FIFOCTRL_CLR_RX       (1U << 1)
#define MTK_BTIF_FIFOCTRL_CLR_TX       (1U << 2)

#define MTK_BTIF_LSR_DR                (1U << 0)
#define MTK_BTIF_LSR_THRE              (1U << 5)
#define MTK_BTIF_LSR_TEMT              (1U << 6)

#define MTK_BTIF_SLEEP_EN_BIT          (1U << 0)
#define MTK_BTIF_DMA_EN_RX             (1U << 0)
#define MTK_BTIF_DMA_EN_TX             (1U << 1)
#define MTK_BTIF_DMA_EN_AUTORST        (1U << 2)

#define MTK_BTIF_TRI_LVL_DEFAULT       ((8U << 0) | (1U << 4))
#define MTK_BTIF_WAK_BIT               (1U << 0)
#define MTK_BTIF_WAK_PULSE_US          150U    /* Hardware requires >= 128 us */
#define MTK_BTIF_HANDSHAKE_EN          (1U << 0)

/* APDMA VFF registers (relative to TX @ +0xB00 or RX @ +0xB80) */
#define MTK_VFF_INT_FLAG               0x0000U /* TX: W0C, RX: W1C */
#define MTK_VFF_INT_EN                 0x0004U
#define MTK_VFF_EN                     0x0008U
#define MTK_VFF_RST                    0x000CU
#define MTK_VFF_STOP                   0x0010U
#define MTK_VFF_FLUSH                  0x0014U
#define MTK_VFF_ADDR                   0x001CU
#define MTK_VFF_LEN                    0x0024U
#define MTK_VFF_THRE                   0x0028U
#define MTK_VFF_WPT                    0x002CU
#define MTK_VFF_RPT                    0x0030U
#define MTK_VFF_INT_BUF_SIZE           0x0038U
#define MTK_VFF_VALID_SIZE             0x003CU
#define MTK_VFF_LEFT_SIZE              0x0040U
#define MTK_VFF_ADDR_H                 0x0054U

#define MTK_VFF_INT_FLAG_TX_BIT        (1U << 0)
#define MTK_VFF_INT_FLAG_RX_MASK       ((1U << 0) | (1U << 1))
#define MTK_VFF_EN_BIT                 (1U << 0)
#define MTK_VFF_RST_WARM               (1U << 0)
#define MTK_VFF_RST_HARD               (1U << 1)
#define MTK_VFF_STOP_BIT               (1U << 0)
#define MTK_VFF_FLUSH_BIT              (1U << 0)
#define MTK_VFF_PTR_MASK               0x0000FFFFU
#define MTK_VFF_WRAP_BIT               (1U << 16)
#define MTK_VFF_TX_BURST_BYTES         8U
#define MTK_VFF_TX_THRE_MARGIN         7U
#define MTK_VFF_RX_THRE_DEFAULT        1U

#define MTK_BTIF_POLL_LIMIT            10000U

/* =========================================================================
 * 2. MMIO Abstraction & QEMU / Non-MT6789 Guard
 * ========================================================================= */

enum mtk_btif_reg_region {
    MTK_BTIF_REG_BTIF     = 0,
    MTK_BTIF_REG_APDMA_TX = 1,
    MTK_BTIF_REG_APDMA_RX = 2,
    MTK_BTIF_REG_INFRACFG = 3,
};

struct mtk_btif_ops {
    uint32_t (*read32)(void *ctx, uint32_t region, uint32_t offset);
    void (*write32)(void *ctx, uint32_t region, uint32_t offset, uint32_t value);
    void (*delay_us)(void *ctx, uint32_t usec);
};

struct mtk_btif_probe_diag {
    uint32_t infra_cg0_sta;
    uint32_t infra_cg5_sta;
    uint32_t btif_lsr;
    uint32_t btif_fakelcr;
};

struct mtk_btif_dev {
    struct mtk_btif_ops ops;
    void *ctx;
    bool initialized;
    bool clocks_ungated;
    bool dma_enabled;
    uint8_t *tx_ring;
    uint8_t *rx_ring;
    uint64_t tx_phys;
    uint64_t rx_phys;
    uint32_t ring_len;
    uint32_t post_ungate_lsr;
    uint32_t post_ungate_fakelcr;
    uint32_t tx_bytes;
    uint32_t rx_bytes;
    uint32_t tx_flushes;
    uint32_t tx_timeouts;
};

static inline void
mtk_btif_dma_barrier(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("dsb sy" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}

/*
 * Read-only hardware presence check BEFORE touching any MMIO write register.
 * Probes strictly Always-On INFRACFG_AO (CG0_STA / CG5_STA) so clock-gated
 * BTIF registers (0x1100C000) are NEVER read before CLK_IFRAO_BTIF is ungated.
 * Rejects unmapped QEMU/virt buses (0xFFFFFFFF) and dead all-zero buses.
 */
static inline bool
mtk_btif_probe_hw(const struct mtk_btif_ops *ops, void *ctx,
                  struct mtk_btif_probe_diag *diag)
{
    uint32_t cg0;
    uint32_t cg5;

    if (ops == NULL || ops->read32 == NULL) {
        return false;
    }

    cg0 = ops->read32(ctx, MTK_BTIF_REG_INFRACFG, MTK_INFRA_CG0_STA);
    cg5 = ops->read32(ctx, MTK_BTIF_REG_INFRACFG, MTK_INFRA_CG5_STA);

    if (diag != NULL) {
        diag->infra_cg0_sta = cg0;
        diag->infra_cg5_sta = cg5;
        diag->btif_lsr = 0U;
        diag->btif_fakelcr = 0U;
    }

    if (cg0 == 0xFFFFFFFFU || cg5 == 0xFFFFFFFFU) {
        return false;
    }

    if (cg0 == 0U && cg5 == 0U) {
        return false;
    }

    return true;
}

static inline void
mtk_btif_dev_reset(struct mtk_btif_dev *dev, const struct mtk_btif_ops *ops, void *ctx)
{
    if (dev == NULL) {
        return;
    }
    memset(dev, 0, sizeof(*dev));
    if (ops != NULL) {
        dev->ops = *ops;
    }
    dev->ctx = ctx;
}

static inline bool
mtk_btif_ungate_clocks(struct mtk_btif_dev *dev)
{
    uint32_t sta0;
    uint32_t sta5;

    if (dev == NULL || dev->ops.read32 == NULL || dev->ops.write32 == NULL) {
        return false;
    }

    dev->ops.write32(dev->ctx, MTK_BTIF_REG_INFRACFG, MTK_INFRA_CG0_CLR,
                     MTK_INFRA_CG0_BTIF_BIT | MTK_INFRA_CG0_APDMA_PSEUDO_BIT);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_INFRACFG, MTK_INFRA_CG5_CLR,
                     MTK_INFRA_CG5_AP_DMA_BIT);

    sta0 = dev->ops.read32(dev->ctx, MTK_BTIF_REG_INFRACFG, MTK_INFRA_CG0_STA);
    sta5 = dev->ops.read32(dev->ctx, MTK_BTIF_REG_INFRACFG, MTK_INFRA_CG5_STA);
    if (sta0 == 0xFFFFFFFFU || sta5 == 0xFFFFFFFFU) {
        return false;
    }

    dev->clocks_ungated = true;
    return true;
}

static inline void
mtk_btif_gate_clocks(struct mtk_btif_dev *dev)
{
    if (dev == NULL || !dev->clocks_ungated || dev->ops.write32 == NULL) {
        return;
    }
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_INFRACFG, MTK_INFRA_CG0_SET,
                     MTK_INFRA_CG0_BTIF_BIT | MTK_INFRA_CG0_APDMA_PSEUDO_BIT);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_INFRACFG, MTK_INFRA_CG5_SET,
                     MTK_INFRA_CG5_AP_DMA_BIT);
    dev->clocks_ungated = false;
}

/*
 * Pulse BTIF_WAK low for >= 128 us then high to wake CONNSYS from sleep.
 */
static inline bool
mtk_btif_wakeup_consys(struct mtk_btif_dev *dev)
{
    if (dev == NULL || !dev->initialized || dev->ops.write32 == NULL) {
        return false;
    }
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_WAK, 0U);
    if (dev->ops.delay_us != NULL) {
        dev->ops.delay_us(dev->ctx, MTK_BTIF_WAK_PULSE_US);
    }
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_WAK, MTK_BTIF_WAK_BIT);
    return true;
}

static inline bool
mtk_btif_init_pio(struct mtk_btif_dev *dev)
{
    uint32_t lsr;
    uint32_t fakelcr;

    if (dev == NULL || dev->ops.read32 == NULL || dev->ops.write32 == NULL) {
        return false;
    }

    if (!mtk_btif_ungate_clocks(dev)) {
        return false;
    }

    /* Post-ungate bus sanity check (BTIF core is only read after CLK_IFRAO_BTIF ungate) */
    lsr = dev->ops.read32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_LSR);
    fakelcr = dev->ops.read32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_FAKELCR);
    dev->post_ungate_lsr = lsr;
    dev->post_ungate_fakelcr = fakelcr;
    if (lsr == 0xFFFFFFFFU || fakelcr == 0xFFFFFFFFU || (lsr == 0U && fakelcr == 0U)) {
        mtk_btif_gate_clocks(dev);
        return false;
    }

    /* Reset/configure BTIF core per MT6789 mtk_btif.c */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_IER, 0U);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_FAKELCR, 0U);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_SLEEP_EN, 0U);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_HANDSHAKE,
                     MTK_BTIF_HANDSHAKE_EN);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_FIFOCTRL,
                     MTK_BTIF_FIFOCTRL_CLR_RX | MTK_BTIF_FIFOCTRL_CLR_TX);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_DMA_EN,
                     MTK_BTIF_DMA_EN_AUTORST);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_TRI_LVL,
                     MTK_BTIF_TRI_LVL_DEFAULT);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_WAK, MTK_BTIF_WAK_BIT);

    dev->dma_enabled = false;
    dev->initialized = true;
    return true;
}

static inline bool
mtk_btif_vff_wait_clear(struct mtk_btif_dev *dev, uint32_t region,
                        uint32_t reg, uint32_t mask)
{
    uint32_t i;

    for (i = 0U; i < MTK_BTIF_POLL_LIMIT; i++) {
        uint32_t val = dev->ops.read32(dev->ctx, region, reg);
        if (val == 0xFFFFFFFFU) {
            return false;
        }
        if ((val & mask) == 0U) {
            return true;
        }
        if (dev->ops.delay_us != NULL) {
            dev->ops.delay_us(dev->ctx, 1U);
        }
    }
    return false;
}

static inline bool
mtk_btif_init_dma(struct mtk_btif_dev *dev,
                  uint8_t *tx_ring, uint64_t tx_phys,
                  uint8_t *rx_ring, uint64_t rx_phys,
                  uint32_t ring_len)
{
    if (dev == NULL || !dev->initialized ||
        tx_ring == NULL || rx_ring == NULL ||
        ring_len < 64U || ring_len > 65536U || (ring_len & 7U) != 0U) {
        return false;
    }

    if (((tx_phys | rx_phys) & ~MTK_BTIF_DMA_ADDR_MASK) != 0ULL) {
        return false;
    }

    /* Ensure initial zeroed Normal Non-Cacheable ring buffers reach DRAM before VFF_EN */
    mtk_btif_dma_barrier();

    /* Hard-reset TX and RX VFF engines before programming ring addresses */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_INT_EN, 0U);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_EN, 0U);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_RST, MTK_VFF_RST_HARD);
    (void)mtk_btif_vff_wait_clear(dev, MTK_BTIF_REG_APDMA_TX, MTK_VFF_RST, MTK_VFF_RST_HARD);

    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_INT_EN, 0U);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_EN, 0U);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_RST, MTK_VFF_RST_HARD);
    (void)mtk_btif_vff_wait_clear(dev, MTK_BTIF_REG_APDMA_RX, MTK_VFF_RST, MTK_VFF_RST_HARD);

    /* Program 36-bit TX VFF ring */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_ADDR,
                     (uint32_t)(tx_phys & 0xFFFFFFFFULL));
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_ADDR_H,
                     (uint32_t)((tx_phys >> 32) & 0xFU));
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_LEN, ring_len);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_THRE,
                     ring_len - MTK_VFF_TX_THRE_MARGIN);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_WPT, 0U);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_INT_FLAG, 0U); /* W0C */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_EN, MTK_VFF_EN_BIT);

    /* Program 36-bit RX VFF ring */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_ADDR,
                     (uint32_t)(rx_phys & 0xFFFFFFFFULL));
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_ADDR_H,
                     (uint32_t)((rx_phys >> 32) & 0xFU));
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_LEN, ring_len);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_THRE,
                     MTK_VFF_RX_THRE_DEFAULT);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_RPT, 0U);
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_INT_FLAG,
                     MTK_VFF_INT_FLAG_RX_MASK); /* W1C */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_EN, MTK_VFF_EN_BIT);

    /* Enable BTIF TX+RX DMA + Auto-Reset */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_DMA_EN,
                     MTK_BTIF_DMA_EN_RX | MTK_BTIF_DMA_EN_TX | MTK_BTIF_DMA_EN_AUTORST);

    dev->tx_ring = tx_ring;
    dev->rx_ring = rx_ring;
    dev->tx_phys = tx_phys;
    dev->rx_phys = rx_phys;
    dev->ring_len = ring_len;
    dev->dma_enabled = true;
    return true;
}

static inline void
mtk_btif_shutdown(struct mtk_btif_dev *dev)
{
    if (dev == NULL || !dev->initialized) {
        return;
    }
    if (dev->ops.write32 != NULL) {
        dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_IER, 0U);
        dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_DMA_EN, 0U);
        if (dev->dma_enabled) {
            dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_INT_EN, 0U);
            dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_STOP, MTK_VFF_STOP_BIT);
            dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_EN, 0U);
            dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_INT_EN, 0U);
            dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_STOP, MTK_VFF_STOP_BIT);
            dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_EN, 0U);
        }
    }
    dev->dma_enabled = false;
    dev->initialized = false;
    mtk_btif_gate_clocks(dev);
}

static inline size_t
mtk_btif_pio_tx(struct mtk_btif_dev *dev, const uint8_t *buf, size_t len)
{
    size_t sent = 0U;

    if (dev == NULL || !dev->initialized || buf == NULL || len == 0U) {
        return 0U;
    }

    while (sent < len) {
        uint32_t spins = 0U;
        bool ready = false;
        while (spins < MTK_BTIF_POLL_LIMIT) {
            uint32_t lsr = dev->ops.read32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_LSR);
            if (lsr == 0xFFFFFFFFU) {
                dev->tx_timeouts++;
                return sent;
            }
            if ((lsr & MTK_BTIF_LSR_THRE) != 0U) {
                ready = true;
                break;
            }
            if (dev->ops.delay_us != NULL) {
                dev->ops.delay_us(dev->ctx, 1U);
            }
            spins++;
        }
        if (!ready) {
            dev->tx_timeouts++;
            return sent;
        }
        dev->ops.write32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_THR, (uint32_t)buf[sent]);
        sent++;
    }
    dev->tx_bytes += (uint32_t)sent;
    return sent;
}

static inline size_t
mtk_btif_pio_rx(struct mtk_btif_dev *dev, uint8_t *out, size_t cap)
{
    size_t got = 0U;

    if (dev == NULL || !dev->initialized || out == NULL || cap == 0U) {
        return 0U;
    }

    while (got < cap) {
        uint32_t lsr = dev->ops.read32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_LSR);
        if (lsr == 0xFFFFFFFFU || (lsr & MTK_BTIF_LSR_DR) == 0U) {
            break;
        }
        out[got] = (uint8_t)(dev->ops.read32(dev->ctx, MTK_BTIF_REG_BTIF, MTK_BTIF_RBR) & 0xFFU);
        got++;
    }
    dev->rx_bytes += (uint32_t)got;
    return got;
}

static inline size_t
mtk_btif_dma_tx(struct mtk_btif_dev *dev, const uint8_t *buf, size_t len)
{
    uint32_t left;
    uint32_t wpt_reg;
    uint32_t wpt;
    uint32_t wrap;
    uint32_t to_write;
    uint32_t first;
    uint32_t valid;

    if (dev == NULL || !dev->initialized || !dev->dma_enabled ||
        dev->tx_ring == NULL || dev->ring_len == 0U ||
        buf == NULL || len == 0U) {
        return 0U;
    }

    /* Hardware auto-clears VFF_EN upon flush completion; always re-enable. */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_EN, MTK_VFF_EN_BIT);

    left = dev->ops.read32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_LEFT_SIZE);
    if (left == 0U || left == 0xFFFFFFFFU) {
        dev->tx_timeouts++;
        return 0U;
    }
    if (left > dev->ring_len) {
        left = dev->ring_len;
    }

    to_write = (len < (size_t)left) ? (uint32_t)len : left;
    wpt_reg = dev->ops.read32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_WPT);
    if (wpt_reg == 0xFFFFFFFFU) {
        return 0U;
    }
    wpt = wpt_reg & MTK_VFF_PTR_MASK;
    wrap = wpt_reg & MTK_VFF_WRAP_BIT;
    if (wpt >= dev->ring_len) {
        wpt %= dev->ring_len;
    }

    first = dev->ring_len - wpt;
    if (first > to_write) {
        first = to_write;
    }
    memcpy(dev->tx_ring + wpt, buf, first);
    if (to_write > first) {
        memcpy(dev->tx_ring, buf + first, to_write - first);
    }
    /* Drain Write-Combine TX ring stores to DRAM before advancing APDMA VFF_WPT */
    mtk_btif_dma_barrier();

    wpt += to_write;
    if (wpt >= dev->ring_len) {
        wpt -= dev->ring_len;
        wrap ^= MTK_VFF_WRAP_BIT;
    }
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_WPT,
                     wrap | (wpt & MTK_VFF_PTR_MASK));

    /*
     * APDMA drains in 8-byte bursts. If fewer than 8 valid bytes remain in the
     * VFF ring, wait for any prior flush to clear and issue VFF_FLUSH=1.
     */
    valid = dev->ops.read32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_VALID_SIZE);
    if (valid > 0U && valid < MTK_VFF_TX_BURST_BYTES) {
        if (mtk_btif_vff_wait_clear(dev, MTK_BTIF_REG_APDMA_TX,
                                    MTK_VFF_FLUSH, MTK_VFF_FLUSH_BIT)) {
            dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_FLUSH,
                             MTK_VFF_FLUSH_BIT);
            dev->tx_flushes++;
        }
    }

    /* TX VFF_INT_FLAG is write-0-to-clear (W0C). */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_TX, MTK_VFF_INT_FLAG, 0U);
    dev->tx_bytes += to_write;
    return (size_t)to_write;
}

static inline size_t
mtk_btif_dma_rx(struct mtk_btif_dev *dev, uint8_t *out, size_t cap)
{
    uint32_t valid;
    uint32_t rpt_reg;
    uint32_t rpt;
    uint32_t wrap;
    uint32_t to_read;
    uint32_t first;

    if (dev == NULL || !dev->initialized || !dev->dma_enabled ||
        dev->rx_ring == NULL || dev->ring_len == 0U ||
        out == NULL || cap == 0U) {
        return 0U;
    }

    /* RX VFF_INT_FLAG is write-1-to-clear (W1C). */
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_INT_FLAG,
                     MTK_VFF_INT_FLAG_RX_MASK);

    valid = dev->ops.read32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_VALID_SIZE);
    if (valid == 0U || valid == 0xFFFFFFFFU) {
        return 0U;
    }
    if (valid > dev->ring_len) {
        valid = dev->ring_len;
    }

    to_read = (cap < (size_t)valid) ? (uint32_t)cap : valid;
    rpt_reg = dev->ops.read32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_RPT);
    if (rpt_reg == 0xFFFFFFFFU) {
        return 0U;
    }
    rpt = rpt_reg & MTK_VFF_PTR_MASK;
    wrap = rpt_reg & MTK_VFF_WRAP_BIT;
    if (rpt >= dev->ring_len) {
        rpt %= dev->ring_len;
    }

    first = dev->ring_len - rpt;
    if (first > to_read) {
        first = to_read;
    }
    /* Order APDMA RX ring writes to DRAM ahead of CPU reads from Normal NC memory */
    mtk_btif_dma_barrier();
    memcpy(out, dev->rx_ring + rpt, first);
    if (to_read > first) {
        memcpy(out + first, dev->rx_ring, to_read - first);
    }
    /* Complete CPU loads before advancing VFF_RPT to release slots back to APDMA */
    mtk_btif_dma_barrier();

    rpt += to_read;
    if (rpt >= dev->ring_len) {
        rpt -= dev->ring_len;
        wrap ^= MTK_VFF_WRAP_BIT;
    }
    dev->ops.write32(dev->ctx, MTK_BTIF_REG_APDMA_RX, MTK_VFF_RPT,
                     wrap | (rpt & MTK_VFF_PTR_MASK));
    dev->rx_bytes += to_read;
    return (size_t)to_read;
}

static inline size_t
mtk_btif_write(struct mtk_btif_dev *dev, const uint8_t *buf, size_t len)
{
    if (dev == NULL || !dev->initialized) {
        return 0U;
    }
    return dev->dma_enabled ? mtk_btif_dma_tx(dev, buf, len)
                            : mtk_btif_pio_tx(dev, buf, len);
}

static inline size_t
mtk_btif_read(struct mtk_btif_dev *dev, uint8_t *out, size_t cap)
{
    if (dev == NULL || !dev->initialized) {
        return 0U;
    }
    return dev->dma_enabled ? mtk_btif_dma_rx(dev, out, cap)
                            : mtk_btif_pio_rx(dev, out, cap);
}

/* =========================================================================
 * 3. MediaTek STP (Serial Transport Protocol) Framing & Sliding Window
 * ========================================================================= */

#define MTK_STP_WINSIZE          7U
#define MTK_STP_MAX_PKT_LEN      2048U
#define MTK_STP_HDR_LEN          4U
#define MTK_STP_CRC_LEN          2U
#define MTK_STP_MAX_FRAME_LEN    (MTK_STP_HDR_LEN + MTK_STP_MAX_PKT_LEN + MTK_STP_CRC_LEN)
#define MTK_STP_TX_TIMEOUT_MS    180U
#define MTK_STP_RETRY_LIMIT      10U
#define MTK_STP_RESYNC_BYTE      0x7FU

/* Real MT6789 CONNSYS STP channel assignments (mtk_connsys.h) */
enum mtk_stp_channel {
    MTK_STP_CH_BT   = 0,
    MTK_STP_CH_FM   = 1,
    MTK_STP_CH_GPS  = 2,
    MTK_STP_CH_WIFI = 3,
    MTK_STP_CH_WMT  = 4,
    MTK_STP_CH_STP  = 5,
    MTK_STP_CH_INFO = 6,
    MTK_STP_CH_ANT  = 7,
    MTK_STP_CH_MAX  = 8,
};

enum mtk_stp_mode {
    MTK_STP_MODE_DISABLED  = 0,
    MTK_STP_MODE_MANDATORY = 1, /* WMT early boot (0x08): hdr[3]=0, crc=0 */
    MTK_STP_MODE_FULL      = 2, /* Active BT+WMT (0x04): seq/ack + csum + CRC-16/ARC */
};

enum mtk_stp_parse_state {
    MTK_STP_PARSE_SYNC    = 0,
    MTK_STP_PARSE_ACK     = 1,
    MTK_STP_PARSE_LEN     = 2,
    MTK_STP_PARSE_CSUM    = 3,
    MTK_STP_PARSE_DATA    = 4,
    MTK_STP_PARSE_CRC1    = 5,
    MTK_STP_PARSE_CRC2    = 6,
    MTK_STP_PARSE_RESYNC1 = 7,
    MTK_STP_PARSE_RESYNC2 = 8,
    MTK_STP_PARSE_RESYNC3 = 9,
    MTK_STP_PARSE_RESYNC4 = 10,
};

struct mtk_stp_tx_slot {
    uint8_t frame[MTK_STP_MAX_FRAME_LEN];
    uint16_t frame_len;
    uint8_t ch;
    bool active;
};

struct mtk_stp_ctx {
    uint8_t mode;
    uint8_t txseq;
    uint8_t txack;
    uint8_t rxack;
    uint8_t winspace;
    uint8_t expected_rxseq;
    uint8_t retry_count;
    bool fw_assert_seen;

    struct mtk_stp_tx_slot tx_slots[8];

    /* Byte-stream RX parser */
    uint8_t parse_state;
    uint8_t hdr[4];
    uint8_t pkt_seq;
    uint8_t pkt_ack;
    uint8_t pkt_type;
    uint16_t pkt_len;
    uint16_t rx_pos;
    uint16_t rx_crc;
    uint8_t rx_buf[MTK_STP_MAX_PKT_LEN];

    /* Counters */
    uint32_t tx_frames;
    uint32_t rx_frames;
    uint32_t rx_acks;
    uint32_t crc_errors;
    uint32_t hdr_errors;
    uint32_t ooo_drops;
    uint32_t resync_recoveries;
    uint32_t fw_assert_count;
};

typedef void (*mtk_stp_pkt_cb_t)(void *ctx, uint8_t ch,
                                 const uint8_t *payload, size_t len);
typedef void (*mtk_stp_raw_tx_cb_t)(void *ctx, const uint8_t *bytes, size_t len);

/*
 * CRC-16/ARC (poly 0xA001 reflected, init 0x0000) — matches Linux crc16(0, buf, len).
 */
static inline uint16_t
mtk_stp_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0x0000U;
    size_t i;

    if (data == NULL) {
        return 0U;
    }

    for (i = 0U; i < len; i++) {
        uint8_t bit;
        crc ^= (uint16_t)data[i];
        for (bit = 0U; bit < 8U; bit++) {
            if ((crc & 1U) != 0U) {
                crc = (uint16_t)((crc >> 1) ^ 0xA001U);
            } else {
                crc = (uint16_t)(crc >> 1);
            }
        }
    }
    return crc;
}

static inline void
mtk_stp_init(struct mtk_stp_ctx *stp, uint8_t mode)
{
    if (stp == NULL) {
        return;
    }
    memset(stp, 0, sizeof(*stp));
    stp->mode = mode;
    stp->txseq = 0U;
    stp->txack = 7U;
    stp->rxack = 7U;
    stp->winspace = (uint8_t)MTK_STP_WINSIZE;
    stp->expected_rxseq = 0U;
    stp->parse_state = (uint8_t)MTK_STP_PARSE_SYNC;
}

static inline void
mtk_stp_set_mode(struct mtk_stp_ctx *stp, uint8_t mode)
{
    if (stp == NULL) {
        return;
    }
    mtk_stp_init(stp, mode);
}

static inline void
mtk_stp_encode_ack(uint8_t txack, uint8_t out[4])
{
    uint8_t h0 = (uint8_t)(0x80U | (txack & 0x07U));
    out[0] = h0;
    out[1] = 0x00U;
    out[2] = 0x00U;
    out[3] = h0;
}

static inline void
mtk_stp_encode_resync(uint8_t out[4])
{
    out[0] = MTK_STP_RESYNC_BYTE;
    out[1] = MTK_STP_RESYNC_BYTE;
    out[2] = MTK_STP_RESYNC_BYTE;
    out[3] = MTK_STP_RESYNC_BYTE;
}

static inline bool
mtk_stp_encode_mandatory(uint8_t ch, const uint8_t *payload, size_t len,
                         uint8_t *out, size_t out_cap, size_t *out_len)
{
    size_t total;

    if (payload == NULL || len == 0U || len > MTK_STP_MAX_PKT_LEN ||
        ch >= (uint8_t)MTK_STP_CH_MAX || out == NULL || out_len == NULL) {
        return false;
    }
    total = MTK_STP_HDR_LEN + len + MTK_STP_CRC_LEN;
    if (out_cap < total) {
        return false;
    }

    out[0] = 0x80U;
    out[1] = (uint8_t)(((ch & 0x07U) << 4) | ((len >> 8) & 0x0FU));
    out[2] = (uint8_t)(len & 0xFFU);
    out[3] = 0x00U;
    memcpy(out + MTK_STP_HDR_LEN, payload, len);
    out[MTK_STP_HDR_LEN + len] = 0x00U;
    out[MTK_STP_HDR_LEN + len + 1U] = 0x00U;
    *out_len = total;
    return true;
}

static inline bool
mtk_stp_encode_full(struct mtk_stp_ctx *stp, uint8_t ch,
                    const uint8_t *payload, size_t len,
                    uint8_t *out, size_t out_cap, size_t *out_len)
{
    size_t total;
    uint8_t seq;
    uint16_t crc;
    struct mtk_stp_tx_slot *slot;

    if (stp == NULL || stp->mode != (uint8_t)MTK_STP_MODE_FULL ||
        payload == NULL || len == 0U || len > MTK_STP_MAX_PKT_LEN ||
        ch >= (uint8_t)MTK_STP_CH_MAX || out == NULL || out_len == NULL) {
        return false;
    }

    if (stp->winspace == 0U) {
        return false;
    }

    total = MTK_STP_HDR_LEN + len + MTK_STP_CRC_LEN;
    if (out_cap < total) {
        return false;
    }

    seq = stp->txseq & 0x07U;
    crc = mtk_stp_crc16(payload, len);
    slot = &stp->tx_slots[seq];

    slot->ch = ch;
    slot->frame_len = (uint16_t)total;
    slot->active = true;
    slot->frame[0] = (uint8_t)(0x80U | ((seq & 0x07U) << 3) | (stp->txack & 0x07U));
    slot->frame[1] = (uint8_t)(((ch & 0x07U) << 4) | ((len >> 8) & 0x0FU));
    slot->frame[2] = (uint8_t)(len & 0xFFU);
    slot->frame[3] = (uint8_t)(((uint32_t)slot->frame[0] + (uint32_t)slot->frame[1] + (uint32_t)slot->frame[2]) & 0xFFU);
    memcpy(slot->frame + MTK_STP_HDR_LEN, payload, len);
    slot->frame[MTK_STP_HDR_LEN + len] = (uint8_t)(crc & 0xFFU);
    slot->frame[MTK_STP_HDR_LEN + len + 1U] = (uint8_t)((crc >> 8) & 0xFFU);

    stp->txseq = (uint8_t)((seq + 1U) & 0x07U);
    stp->winspace = (uint8_t)(stp->winspace - 1U);
    stp->tx_frames++;

    memcpy(out, slot->frame, total);
    *out_len = total;
    return true;
}

static inline uint8_t
mtk_stp_process_rxack(struct mtk_stp_ctx *stp, uint8_t ack)
{
    uint8_t last_acked;
    uint8_t unacked;
    uint8_t newly_acked;
    uint8_t i;

    if (stp == NULL) {
        return 0U;
    }

    ack &= 0x07U;
    last_acked = stp->rxack & 0x07U;
    unacked = (uint8_t)((stp->txseq - ((last_acked + 1U) & 0x07U)) & 0x07U);
    if (unacked == 0U) {
        return 0U;
    }

    newly_acked = (uint8_t)((ack - last_acked) & 0x07U);
    if (newly_acked == 0U || newly_acked > unacked) {
        return 0U;
    }

    for (i = 0U; i < newly_acked; i++) {
        uint8_t s = (uint8_t)((last_acked + 1U + i) & 0x07U);
        stp->tx_slots[s].active = false;
    }

    stp->rxack = ack;
    stp->winspace = (uint8_t)(stp->winspace + newly_acked);
    if (stp->winspace > (uint8_t)MTK_STP_WINSIZE) {
        stp->winspace = (uint8_t)MTK_STP_WINSIZE;
    }
    stp->retry_count = 0U;
    stp->rx_acks += newly_acked;
    return newly_acked;
}

static inline uint8_t
mtk_stp_retransmit_pending(struct mtk_stp_ctx *stp,
                           mtk_stp_raw_tx_cb_t raw_tx, void *tx_ctx)
{
    uint8_t seq;
    uint8_t count = 0U;

    if (stp == NULL || stp->mode != (uint8_t)MTK_STP_MODE_FULL || raw_tx == NULL) {
        return 0U;
    }

    if (stp->winspace >= (uint8_t)MTK_STP_WINSIZE) {
        return 0U;
    }

    if (stp->retry_count < (uint8_t)MTK_STP_RETRY_LIMIT) {
        stp->retry_count++;
    }

    seq = (uint8_t)((stp->rxack + 1U) & 0x07U);
    while (seq != (stp->txseq & 0x07U) && count < (uint8_t)MTK_STP_WINSIZE) {
        struct mtk_stp_tx_slot *slot = &stp->tx_slots[seq];
        if (slot->active && slot->frame_len >= MTK_STP_HDR_LEN) {
            /* Refresh piggybacked txack and header checksum before resend */
            slot->frame[0] = (uint8_t)(0x80U | ((seq & 0x07U) << 3) | (stp->txack & 0x07U));
            slot->frame[3] = (uint8_t)(((uint32_t)slot->frame[0] + (uint32_t)slot->frame[1] + (uint32_t)slot->frame[2]) & 0xFFU);
            raw_tx(tx_ctx, slot->frame, slot->frame_len);
            count++;
        }
        seq = (uint8_t)((seq + 1U) & 0x07U);
    }
    return count;
}

static inline void
mtk_stp_complete_frame(struct mtk_stp_ctx *stp,
                       mtk_stp_pkt_cb_t on_pkt,
                       mtk_stp_raw_tx_cb_t on_ack_tx,
                       void *user_ctx)
{
    uint8_t ch = stp->pkt_type;
    uint16_t len = stp->pkt_len;
    bool deliver = false;

    if (stp->mode == (uint8_t)MTK_STP_MODE_MANDATORY) {
        if (len > 0U && len <= MTK_STP_MAX_PKT_LEN) {
            stp->rx_frames++;
            if (ch == (uint8_t)MTK_STP_CH_STP) {
                stp->fw_assert_seen = true;
                stp->fw_assert_count++;
            }
            if (on_pkt != NULL) {
                on_pkt(user_ctx, ch, stp->rx_buf, (size_t)len);
            }
        }
        return;
    }

    /* Full mode: validate CRC-16/ARC over payload bytes */
    if (len > 0U) {
        uint16_t calc = mtk_stp_crc16(stp->rx_buf, (size_t)len);
        if (calc != stp->rx_crc) {
            stp->crc_errors++;
            return;
        }
    }

    (void)mtk_stp_process_rxack(stp, stp->pkt_ack);

    if (len > 0U) {
        uint8_t ack_frame[4];
        if (stp->pkt_seq == stp->expected_rxseq) {
            stp->txack = stp->expected_rxseq;
            stp->expected_rxseq = (uint8_t)((stp->expected_rxseq + 1U) & 0x07U);
            deliver = true;
        } else {
            stp->ooo_drops++;
        }
        if (on_ack_tx != NULL) {
            mtk_stp_encode_ack(stp->txack, ack_frame);
            on_ack_tx(user_ctx, ack_frame, sizeof(ack_frame));
        }
    }

    if (deliver) {
        stp->rx_frames++;
        if (ch == (uint8_t)MTK_STP_CH_STP) {
            stp->fw_assert_seen = true;
            stp->fw_assert_count++;
        }
        if (on_pkt != NULL) {
            on_pkt(user_ctx, ch, stp->rx_buf, (size_t)len);
        }
    }
}

static inline void
mtk_stp_rx_feed(struct mtk_stp_ctx *stp, const uint8_t *buf, size_t len,
                mtk_stp_pkt_cb_t on_pkt, mtk_stp_raw_tx_cb_t on_ack_tx,
                void *user_ctx)
{
    size_t i;

    if (stp == NULL || buf == NULL || len == 0U ||
        stp->mode == (uint8_t)MTK_STP_MODE_DISABLED) {
        return;
    }

    for (i = 0U; i < len; i++) {
        uint8_t b = buf[i];

        switch (stp->parse_state) {
        case MTK_STP_PARSE_SYNC:
            if ((b & 0xC0U) == 0x80U) {
                stp->hdr[0] = b;
                stp->pkt_seq = (uint8_t)((b >> 3) & 0x07U);
                stp->pkt_ack = (uint8_t)(b & 0x07U);
                stp->parse_state = (uint8_t)MTK_STP_PARSE_ACK;
            } else if (b == MTK_STP_RESYNC_BYTE) {
                stp->parse_state = (uint8_t)MTK_STP_PARSE_RESYNC2;
            }
            break;

        case MTK_STP_PARSE_ACK:
            stp->hdr[1] = b;
            stp->pkt_type = (uint8_t)((b >> 4) & 0x07U);
            stp->pkt_len = (uint16_t)(((uint16_t)(b & 0x0FU)) << 8);
            stp->parse_state = (uint8_t)MTK_STP_PARSE_LEN;
            break;

        case MTK_STP_PARSE_LEN:
            stp->hdr[2] = b;
            stp->pkt_len = (uint16_t)(stp->pkt_len | (uint16_t)b);
            stp->parse_state = (uint8_t)MTK_STP_PARSE_CSUM;
            break;

        case MTK_STP_PARSE_CSUM:
            stp->hdr[3] = b;
            if (stp->mode == (uint8_t)MTK_STP_MODE_FULL) {
                uint8_t csum = (uint8_t)(((uint32_t)stp->hdr[0] + (uint32_t)stp->hdr[1] + (uint32_t)stp->hdr[2]) & 0xFFU);
                if (b != csum || stp->pkt_len > MTK_STP_MAX_PKT_LEN) {
                    stp->hdr_errors++;
                    stp->parse_state = (uint8_t)MTK_STP_PARSE_RESYNC1;
                    break;
                }
            } else if (stp->pkt_len > MTK_STP_MAX_PKT_LEN) {
                stp->hdr_errors++;
                stp->parse_state = (uint8_t)MTK_STP_PARSE_SYNC;
                break;
            }

            if (stp->pkt_len == 0U) {
                stp->parse_state = (uint8_t)MTK_STP_PARSE_SYNC;
                mtk_stp_complete_frame(stp, on_pkt, on_ack_tx, user_ctx);
            } else {
                stp->rx_pos = 0U;
                stp->parse_state = (uint8_t)MTK_STP_PARSE_DATA;
            }
            break;

        case MTK_STP_PARSE_DATA:
            stp->rx_buf[stp->rx_pos] = b;
            stp->rx_pos++;
            if (stp->rx_pos == stp->pkt_len) {
                stp->parse_state = (uint8_t)MTK_STP_PARSE_CRC1;
            }
            break;

        case MTK_STP_PARSE_CRC1:
            stp->rx_crc = (uint16_t)b;
            stp->parse_state = (uint8_t)MTK_STP_PARSE_CRC2;
            break;

        case MTK_STP_PARSE_CRC2:
            stp->rx_crc = (uint16_t)(stp->rx_crc | (uint16_t)(((uint16_t)b) << 8));
            stp->parse_state = (uint8_t)MTK_STP_PARSE_SYNC;
            mtk_stp_complete_frame(stp, on_pkt, on_ack_tx, user_ctx);
            break;

        case MTK_STP_PARSE_RESYNC1:
            stp->parse_state = (b == MTK_STP_RESYNC_BYTE)
                ? (uint8_t)MTK_STP_PARSE_RESYNC2 : (uint8_t)MTK_STP_PARSE_RESYNC1;
            break;

        case MTK_STP_PARSE_RESYNC2:
            stp->parse_state = (b == MTK_STP_RESYNC_BYTE)
                ? (uint8_t)MTK_STP_PARSE_RESYNC3 : (uint8_t)MTK_STP_PARSE_RESYNC1;
            break;

        case MTK_STP_PARSE_RESYNC3:
            stp->parse_state = (b == MTK_STP_RESYNC_BYTE)
                ? (uint8_t)MTK_STP_PARSE_RESYNC4 : (uint8_t)MTK_STP_PARSE_RESYNC1;
            break;

        case MTK_STP_PARSE_RESYNC4:
            if (b == MTK_STP_RESYNC_BYTE) {
                stp->resync_recoveries++;
                stp->parse_state = (uint8_t)MTK_STP_PARSE_SYNC;
            } else {
                stp->parse_state = (uint8_t)MTK_STP_PARSE_RESYNC1;
            }
            break;

        default:
            stp->parse_state = (uint8_t)MTK_STP_PARSE_SYNC;
            break;
        }
    }
}

/* =========================================================================
 * 4. WMT BT Control Helpers (STP Channel 4)
 * ========================================================================= */

#define MTK_WMT_PKT_CMD          0x01U
#define MTK_WMT_PKT_EVT          0x02U

#define MTK_WMT_OP_PATCH         0x01U
#define MTK_WMT_OP_WAKEUP        0x03U
#define MTK_WMT_OP_HIF           0x04U
#define MTK_WMT_OP_FUNC_CTRL     0x06U
#define MTK_WMT_OP_RESET         0x07U
#define MTK_WMT_OP_COEX          0x10U
#define MTK_WMT_OP_COEX_ASYNC    0x16U

#define MTK_CONNSYS_FUNC_BT      0U
#define MTK_CONNSYS_FUNC_WIFI    1U

static inline bool
mtk_wmt_build_cmd(uint8_t opcode, const uint8_t *params, uint16_t param_len,
                  uint8_t *out, size_t out_cap, size_t *out_len)
{
    size_t total = 4U + (size_t)param_len;

    if (out == NULL || out_len == NULL || out_cap < total) {
        return false;
    }
    if (param_len > 0U && params == NULL) {
        return false;
    }

    out[0] = MTK_WMT_PKT_CMD;
    out[1] = opcode;
    out[2] = (uint8_t)(param_len & 0xFFU);
    out[3] = (uint8_t)((param_len >> 8) & 0xFFU);
    if (param_len > 0U) {
        memcpy(out + 4U, params, (size_t)param_len);
    }
    *out_len = total;
    return true;
}

static inline bool
mtk_wmt_build_bt_func_ctrl(bool enable, uint8_t *out, size_t out_cap, size_t *out_len)
{
    uint8_t params[2];
    params[0] = (uint8_t)MTK_CONNSYS_FUNC_BT;
    params[1] = enable ? 0x01U : 0x00U;
    return mtk_wmt_build_cmd(MTK_WMT_OP_FUNC_CTRL, params, 2U, out, out_cap, out_len);
}

static inline bool
mtk_wmt_parse_evt(const uint8_t *buf, size_t len,
                  uint8_t *out_opcode, uint8_t *out_status,
                  const uint8_t **out_params, size_t *out_param_len)
{
    uint16_t plen;

    if (buf == NULL || len < 5U || buf[0] != MTK_WMT_PKT_EVT) {
        return false;
    }
    plen = (uint16_t)((uint16_t)buf[2] | (uint16_t)(((uint16_t)buf[3]) << 8));
    if (plen < 1U || (size_t)(4U + plen) > len) {
        return false;
    }

    if (out_opcode != NULL) {
        *out_opcode = buf[1];
    }
    if (out_status != NULL) {
        *out_status = buf[4];
    }
    if (out_params != NULL) {
        *out_params = (plen > 1U) ? (buf + 5U) : NULL;
    }
    if (out_param_len != NULL) {
        *out_param_len = (size_t)(plen - 1U);
    }
    return true;
}

/* =========================================================================
 * 5. Bluetooth H4 HCI Packet Framer & MTK Vendor Commands (STP Channel 0)
 * ========================================================================= */

#define MTK_HCI_PKT_CMD                0x01U
#define MTK_HCI_PKT_ACL                0x02U
#define MTK_HCI_PKT_SCO                0x03U
#define MTK_HCI_PKT_EVT                0x04U
#define MTK_HCI_PKT_ISO                0x05U

#define MTK_HCI_EVT_CMD_COMPLETE       0x0EU
#define MTK_HCI_EVT_CMD_STATUS         0x0FU

#define MTK_HCI_STATUS_SUCCESS         0x00U
#define MTK_HCI_STATUS_UNKNOWN_CMD     0x01U

/* Standard & vendor HCI opcodes */
#define MTK_HCI_OP_RESET                0x0C03U
#define MTK_HCI_OP_READ_SYNC_TRAIN      0x0C77U /* MT6631 quirk: controller rejects */
#define MTK_HCI_OP_READ_LOCAL_VERSION   0x1001U
#define MTK_HCI_OP_READ_LOCAL_CMDS      0x1002U
#define MTK_HCI_OP_READ_LOCAL_FEATURES  0x1003U
#define MTK_HCI_OP_READ_LOCAL_EXT_FEAT  0x1004U
#define MTK_HCI_OP_READ_BUFFER_SIZE     0x1005U
#define MTK_HCI_OP_READ_BD_ADDR         0x1009U
#define MTK_HCI_OP_LE_READ_BUFFER_SIZE  0x2002U
#define MTK_HCI_OP_LE_READ_LOCAL_FEAT   0x2003U
#define MTK_HCI_OP_LE_SET_SCAN_PARAMS   0x200BU
#define MTK_HCI_OP_LE_SET_EXT_SCAN_PRM  0x2041U
#define MTK_HCI_OP_BCM_SET_BDADDR       0xFC01U /* Broadcom/Apple UART Set BD_ADDR */
#define MTK_HCI_OP_BCM_UPDATE_BAUDRATE  0xFC18U /* Broadcom UART baudrate (n/a on BTIF) */
#define MTK_HCI_OP_SET_BDADDR           0xFC1AU /* MTK 6-byte LSB-first BD_ADDR */
#define MTK_HCI_OP_BCM_WRITE_SLEEPMODE  0xFC27U /* Broadcom UART sleep mode (n/a on BTIF) */

/* Bluetooth Core Spec Extended LMP Features Page 2 byte 0 bits */
#define MTK_LMP_EXT_P2_SYNC_TRAIN_BIT   (1U << 2)
#define MTK_LMP_EXT_P2_SYNC_SCAN_BIT    (1U << 3)
#define MTK_LMP_EXT_P2_BROKEN_MASK      (MTK_LMP_EXT_P2_SYNC_TRAIN_BIT | MTK_LMP_EXT_P2_SYNC_SCAN_BIT)

/* 2.4 GHz Wi-Fi/BT coex LE scan clamping bounds (units of 0.625 ms) */
#define MTK_COEX_LE_SCAN_MIN_INTERVAL   0x0030U /* 30 ms */
#define MTK_COEX_LE_SCAN_MAX_WINDOW     0x0030U /* 30 ms cap */
#define MTK_COEX_LE_SCAN_MIN_WINDOW     0x0012U /* 11.25 ms floor */

#define MTK_HCI_H4_MAX_PKT_LEN          1056U

struct mtk_hci_h4_framer {
    uint8_t buf[MTK_HCI_H4_MAX_PKT_LEN];
    uint16_t pos;
    uint16_t expected;
    uint8_t hdr_len;
    bool synced;
    uint32_t pkts_ok;
    uint32_t unknown_types;
    uint32_t oversize_drops;
};

typedef void (*mtk_hci_pkt_cb_t)(void *ctx, const uint8_t *h4_pkt, size_t len);

struct mtk_hci_local_version {
    uint8_t hci_version;
    uint16_t hci_revision;
    uint8_t lmp_version;
    uint16_t manufacturer;
    uint16_t lmp_subversion;
};

static inline void
mtk_hci_h4_init(struct mtk_hci_h4_framer *f)
{
    if (f == NULL) {
        return;
    }
    memset(f, 0, sizeof(*f));
}

static inline uint8_t
mtk_hci_h4_hdr_len(uint8_t pkt_type)
{
    switch (pkt_type) {
    case MTK_HCI_PKT_CMD: return 3U; /* opcode[2], plen */
    case MTK_HCI_PKT_ACL: return 4U; /* handle[2], dlen[2] */
    case MTK_HCI_PKT_SCO: return 3U; /* handle[2], plen */
    case MTK_HCI_PKT_EVT: return 2U; /* evt_code, plen */
    case MTK_HCI_PKT_ISO: return 4U; /* handle[2], dlen[2] (14-bit) */
    default:              return 0U;
    }
}

static inline uint16_t
mtk_hci_h4_payload_len(const uint8_t *pkt)
{
    switch (pkt[0]) {
    case MTK_HCI_PKT_CMD:
        return (uint16_t)pkt[3];
    case MTK_HCI_PKT_ACL:
        return (uint16_t)((uint16_t)pkt[3] | (uint16_t)(((uint16_t)pkt[4]) << 8));
    case MTK_HCI_PKT_SCO:
        return (uint16_t)pkt[3];
    case MTK_HCI_PKT_EVT:
        return (uint16_t)pkt[2];
    case MTK_HCI_PKT_ISO:
        return (uint16_t)(((uint16_t)pkt[3] | (uint16_t)(((uint16_t)pkt[4]) << 8)) & 0x3FFFU);
    default:
        return 0U;
    }
}

static inline void
mtk_hci_h4_feed(struct mtk_hci_h4_framer *f, const uint8_t *data, size_t len,
                mtk_hci_pkt_cb_t on_pkt, void *user_ctx)
{
    size_t i;

    if (f == NULL || data == NULL || len == 0U) {
        return;
    }

    for (i = 0U; i < len; i++) {
        uint8_t b = data[i];

        if (!f->synced) {
            uint8_t hlen = mtk_hci_h4_hdr_len(b);
            if (hlen == 0U) {
                f->unknown_types++;
                continue;
            }
            f->buf[0] = b;
            f->pos = 1U;
            f->hdr_len = hlen;
            f->expected = (uint16_t)(1U + hlen);
            f->synced = true;
            continue;
        }

        if (f->pos < MTK_HCI_H4_MAX_PKT_LEN) {
            f->buf[f->pos] = b;
        }
        f->pos++;

        if (f->pos == (uint16_t)(1U + f->hdr_len)) {
            uint16_t plen = mtk_hci_h4_payload_len(f->buf);
            uint32_t total = 1U + (uint32_t)f->hdr_len + (uint32_t)plen;
            if (total > MTK_HCI_H4_MAX_PKT_LEN) {
                f->oversize_drops++;
                f->synced = false;
                f->pos = 0U;
                continue;
            }
            f->expected = (uint16_t)total;
        }

        if (f->pos >= f->expected) {
            uint16_t pkt_len = f->expected;
            f->synced = false;
            f->pos = 0U;
            f->pkts_ok++;
            if (on_pkt != NULL) {
                on_pkt(user_ctx, f->buf, (size_t)pkt_len);
            }
        }
    }
}

static inline bool
mtk_hci_build_cmd(uint16_t opcode, const uint8_t *params, uint8_t param_len,
                  uint8_t *out, size_t out_cap, size_t *out_len)
{
    size_t total = 4U + (size_t)param_len;

    if (out == NULL || out_len == NULL || out_cap < total) {
        return false;
    }
    if (param_len > 0U && params == NULL) {
        return false;
    }

    out[0] = MTK_HCI_PKT_CMD;
    out[1] = (uint8_t)(opcode & 0xFFU);
    out[2] = (uint8_t)((opcode >> 8) & 0xFFU);
    out[3] = param_len;
    if (param_len > 0U) {
        memcpy(out + 4U, params, (size_t)param_len);
    }
    *out_len = total;
    return true;
}

static inline bool
mtk_hci_build_reset(uint8_t *out, size_t cap, size_t *out_len)
{
    return mtk_hci_build_cmd(MTK_HCI_OP_RESET, NULL, 0U, out, cap, out_len);
}

static inline bool
mtk_hci_build_read_local_version(uint8_t *out, size_t cap, size_t *out_len)
{
    return mtk_hci_build_cmd(MTK_HCI_OP_READ_LOCAL_VERSION, NULL, 0U, out, cap, out_len);
}

static inline bool
mtk_hci_build_read_local_features(uint8_t *out, size_t cap, size_t *out_len)
{
    return mtk_hci_build_cmd(MTK_HCI_OP_READ_LOCAL_FEATURES, NULL, 0U, out, cap, out_len);
}

static inline bool
mtk_hci_build_read_bdaddr(uint8_t *out, size_t cap, size_t *out_len)
{
    return mtk_hci_build_cmd(MTK_HCI_OP_READ_BD_ADDR, NULL, 0U, out, cap, out_len);
}

static inline bool
mtk_hci_bdaddr_is_valid(const uint8_t bdaddr[6])
{
    uint8_t all_zero = 0U;
    uint8_t all_ff = 0xFFU;
    size_t i;

    if (bdaddr == NULL) {
        return false;
    }
    for (i = 0U; i < 6U; i++) {
        all_zero |= bdaddr[i];
        all_ff &= bdaddr[i];
    }
    return (all_zero != 0U) && (all_ff != 0xFFU);
}

static inline bool
mtk_hci_build_mtk_set_bdaddr(const uint8_t bdaddr_lsb[6],
                             uint8_t *out, size_t cap, size_t *out_len)
{
    if (!mtk_hci_bdaddr_is_valid(bdaddr_lsb)) {
        return false;
    }
    return mtk_hci_build_cmd(MTK_HCI_OP_SET_BDADDR, bdaddr_lsb, 6U, out, cap, out_len);
}

static inline bool
mtk_hci_is_mt6789_broken_cmd(const uint8_t *h4_pkt, size_t len)
{
    uint16_t opcode;

    if (h4_pkt == NULL || len < 4U || h4_pkt[0] != MTK_HCI_PKT_CMD) {
        return false;
    }
    opcode = (uint16_t)((uint16_t)h4_pkt[1] | (uint16_t)(((uint16_t)h4_pkt[2]) << 8));
    return opcode == MTK_HCI_OP_READ_SYNC_TRAIN;
}

static inline bool
mtk_hci_build_cmd_complete(uint16_t opcode, uint8_t status,
                           const uint8_t *extra, uint8_t extra_len,
                           uint8_t *out, size_t cap, size_t *out_len)
{
    size_t plen = 4U + (size_t)extra_len;
    size_t total = 3U + plen;

    if (out == NULL || out_len == NULL || plen > 255U || cap < total) {
        return false;
    }
    if (extra_len > 0U && extra == NULL) {
        return false;
    }

    out[0] = MTK_HCI_PKT_EVT;
    out[1] = MTK_HCI_EVT_CMD_COMPLETE;
    out[2] = (uint8_t)plen;
    out[3] = 0x01U; /* Num_HCI_Command_Packets */
    out[4] = (uint8_t)(opcode & 0xFFU);
    out[5] = (uint8_t)((opcode >> 8) & 0xFFU);
    out[6] = status;
    if (extra_len > 0U) {
        memcpy(out + 7U, extra, (size_t)extra_len);
    }
    *out_len = total;
    return true;
}

static inline bool
mtk_hci_parse_cmd_complete(const uint8_t *h4_pkt, size_t len,
                           uint8_t *out_num_pkts, uint16_t *out_opcode,
                           uint8_t *out_status,
                           const uint8_t **out_extra, size_t *out_extra_len)
{
    uint8_t plen;

    if (h4_pkt == NULL || len < 7U ||
        h4_pkt[0] != MTK_HCI_PKT_EVT ||
        h4_pkt[1] != MTK_HCI_EVT_CMD_COMPLETE) {
        return false;
    }
    plen = h4_pkt[2];
    if (plen < 4U || (size_t)(3U + plen) > len) {
        return false;
    }

    if (out_num_pkts != NULL) {
        *out_num_pkts = h4_pkt[3];
    }
    if (out_opcode != NULL) {
        *out_opcode = (uint16_t)((uint16_t)h4_pkt[4] | (uint16_t)(((uint16_t)h4_pkt[5]) << 8));
    }
    if (out_status != NULL) {
        *out_status = h4_pkt[6];
    }
    if (out_extra != NULL) {
        *out_extra = (plen > 4U) ? (h4_pkt + 7U) : NULL;
    }
    if (out_extra_len != NULL) {
        *out_extra_len = (size_t)(plen - 4U);
    }
    return true;
}

static inline bool
mtk_hci_parse_local_version(const uint8_t *extra, size_t extra_len,
                            struct mtk_hci_local_version *ver)
{
    if (extra == NULL || extra_len < 8U || ver == NULL) {
        return false;
    }
    ver->hci_version = extra[0];
    ver->hci_revision = (uint16_t)((uint16_t)extra[1] | (uint16_t)(((uint16_t)extra[2]) << 8));
    ver->lmp_version = extra[3];
    ver->manufacturer = (uint16_t)((uint16_t)extra[4] | (uint16_t)(((uint16_t)extra[5]) << 8));
    ver->lmp_subversion = (uint16_t)((uint16_t)extra[6] | (uint16_t)(((uint16_t)extra[7]) << 8));
    return true;
}

static inline bool
mtk_hci_build_read_local_commands(uint8_t *out, size_t cap, size_t *out_len)
{
    return mtk_hci_build_cmd(MTK_HCI_OP_READ_LOCAL_CMDS, NULL, 0U, out, cap, out_len);
}

static inline bool
mtk_hci_build_le_read_buffer_size(uint8_t *out, size_t cap, size_t *out_len)
{
    return mtk_hci_build_cmd(MTK_HCI_OP_LE_READ_BUFFER_SIZE, NULL, 0U, out, cap, out_len);
}

static inline bool
mtk_hci_build_le_read_local_features(uint8_t *out, size_t cap, size_t *out_len)
{
    return mtk_hci_build_cmd(MTK_HCI_OP_LE_READ_LOCAL_FEAT, NULL, 0U, out, cap, out_len);
}

static inline bool
mtk_hci_parse_le_buffer_size(const uint8_t *extra, size_t extra_len,
                             uint16_t *out_pkt_len, uint8_t *out_total_pkts)
{
    if (extra == NULL || extra_len < 3U) {
        return false;
    }
    if (out_pkt_len != NULL) {
        *out_pkt_len = (uint16_t)((uint16_t)extra[0] | (uint16_t)(((uint16_t)extra[1]) << 8));
    }
    if (out_total_pkts != NULL) {
        *out_total_pkts = extra[2];
    }
    return true;
}

static inline bool
mtk_hci_parse_bdaddr_reply(const uint8_t *extra, size_t extra_len,
                           uint8_t out_bdaddr_lsb[6])
{
    if (extra == NULL || extra_len < 6U || out_bdaddr_lsb == NULL) {
        return false;
    }
    if (!mtk_hci_bdaddr_is_valid(extra)) {
        return false;
    }
    memcpy(out_bdaddr_lsb, extra, 6U);
    return true;
}

/*
 * Convert between network/MSB order (IORegistry local-mac-address & BT_Addr
 * on disk per btmtk_stp.c) and Bluetooth HCI wire LSB-first BD_ADDR order.
 */
static inline void
mtk_hci_mac_msb_to_bdaddr_lsb(const uint8_t mac_msb[6], uint8_t bdaddr_lsb[6])
{
    size_t i;
    for (i = 0U; i < 6U; i++) {
        bdaddr_lsb[i] = mac_msb[5U - i];
    }
}

static inline void
mtk_hci_bdaddr_lsb_to_mac_msb(const uint8_t bdaddr_lsb[6], uint8_t mac_msb[6])
{
    size_t i;
    for (i = 0U; i < 6U; i++) {
        mac_msb[i] = bdaddr_lsb[5U - i];
    }
}

static inline int
mtk_hci_hex_nibble(uint8_t c)
{
    if (c >= (uint8_t)'0' && c <= (uint8_t)'9') {
        return (int)(c - (uint8_t)'0');
    }
    if (c >= (uint8_t)'a' && c <= (uint8_t)'f') {
        return 10 + (int)(c - (uint8_t)'a');
    }
    if (c >= (uint8_t)'A' && c <= (uint8_t)'F') {
        return 10 + (int)(c - (uint8_t)'A');
    }
    return -1;
}

/*
 * Parse factory BT_Addr blob into MSB-order MAC bytes:
 *   1. Short ASCII hex ("AA:BB:CC:DD:EE:FF" / "AABBCCDDEEFF", len 12..32 and
 *      100% ASCII hex/separator/whitespace bytes).
 *   2. Raw MSB-first binary nvdata file (6 bytes OR stock CPDAY11 6,138-byte
 *      /APCFG/APRDEB/BT_Addr where data[0..5] carries the factory BD_ADDR).
 */
static inline bool
mtk_hci_parse_bdaddr_file(const uint8_t *data, size_t len, uint8_t out_mac_msb[6])
{
    uint8_t parsed[6];

    if (data == NULL || out_mac_msb == NULL || len < 6U) {
        return false;
    }

    if (len >= 12U && len <= 32U) {
        size_t i;
        bool all_ascii_hex_text = true;
        for (i = 0U; i < len; i++) {
            uint8_t c = data[i];
            if (mtk_hci_hex_nibble(c) < 0 &&
                c != (uint8_t)':' && c != (uint8_t)'-' && c != (uint8_t)' ' &&
                c != (uint8_t)'\r' && c != (uint8_t)'\n' && c != (uint8_t)'\t') {
                all_ascii_hex_text = false;
                break;
            }
        }
        if (all_ascii_hex_text) {
            size_t pos = 0U;
            size_t out_idx = 0U;
            while (pos < len && out_idx < 6U) {
                uint8_t c = data[pos];
                if (c == (uint8_t)':' || c == (uint8_t)'-' || c == (uint8_t)' ' ||
                    c == (uint8_t)'\r' || c == (uint8_t)'\n' || c == (uint8_t)'\t') {
                    pos++;
                    continue;
                }
                if (pos + 1U >= len) {
                    return false;
                }
                int hi = mtk_hci_hex_nibble(data[pos]);
                int lo = mtk_hci_hex_nibble(data[pos + 1U]);
                if (hi < 0 || lo < 0) {
                    return false;
                }
                parsed[out_idx++] = (uint8_t)(((unsigned)hi << 4) | (unsigned)lo);
                pos += 2U;
            }
            if (out_idx != 6U || !mtk_hci_bdaddr_is_valid(parsed)) {
                return false;
            }
            memcpy(out_mac_msb, parsed, 6U);
            return true;
        }
    }

    /* Raw MSB-first binary nvdata BT_Addr (6 B or stock 6,138 B /APCFG/APRDEB/BT_Addr) */
    if (mtk_hci_bdaddr_is_valid(data)) {
        memcpy(out_mac_msb, data, 6U);
        return true;
    }
    return false;
}

/* =========================================================================
 * 6. Phase-2 21H461 BlueTool/bluetoothd HCI Quirk & 2.4 GHz Coex Engine
 * ========================================================================= */

enum mtk_hci_tx_action {
    MTK_HCI_TX_PASS        = 0, /* Forward original H4 packet unchanged */
    MTK_HCI_TX_REWRITTEN   = 1, /* Forward rewritten H4 packet in out_tx */
    MTK_HCI_TX_SYNTH_REPLY = 2, /* Do not send to HW; deliver out_synth_evt */
};

struct mtk_hci_controller_info {
    struct mtk_hci_local_version version;
    uint8_t bdaddr_lsb[6];
    uint16_t le_acl_pkt_len;
    uint8_t le_acl_total_pkts;
    bool version_valid;
    bool bdaddr_valid;
    bool le_buf_valid;
};

struct mtk_hci_quirk_state {
    bool quirks_enabled;
    bool wifi_coex_active;
    bool pending_bcm_bdaddr_remap;

    uint32_t sync_train_intercepts;
    uint32_t ext_feat_p2_masked;
    uint32_t bcm_bdaddr_remaps;
    uint32_t bcm_uart_emulated;
    uint32_t le_scan_clamped;
};

static inline void
mtk_hci_quirk_init(struct mtk_hci_quirk_state *q, bool quirks_enabled)
{
    if (q == NULL) {
        return;
    }
    memset(q, 0, sizeof(*q));
    q->quirks_enabled = quirks_enabled;
}

static inline bool
mtk_hci_clamp_le_scan_window(uint8_t *interval_le, uint8_t *window_le, uint16_t max_interval)
{
    uint16_t interval = (uint16_t)((uint16_t)interval_le[0] | (uint16_t)(((uint16_t)interval_le[1]) << 8));
    uint16_t window = (uint16_t)((uint16_t)window_le[0] | (uint16_t)(((uint16_t)window_le[1]) << 8));
    uint16_t new_int = interval;
    uint16_t new_win = window;
    uint16_t half_int;

    if (new_int < MTK_COEX_LE_SCAN_MIN_INTERVAL) {
        new_int = MTK_COEX_LE_SCAN_MIN_INTERVAL;
    }
    if (new_int > max_interval) {
        new_int = max_interval;
    }

    half_int = (uint16_t)(new_int >> 1);
    if (new_win > half_int) {
        new_win = half_int;
    }
    if (new_win > MTK_COEX_LE_SCAN_MAX_WINDOW) {
        new_win = MTK_COEX_LE_SCAN_MAX_WINDOW;
    }
    if (new_win < MTK_COEX_LE_SCAN_MIN_WINDOW && new_int >= MTK_COEX_LE_SCAN_MIN_WINDOW) {
        new_win = MTK_COEX_LE_SCAN_MIN_WINDOW;
    }
    if (new_win > new_int) {
        new_win = new_int;
    }

    if (new_int == interval && new_win == window) {
        return false;
    }

    interval_le[0] = (uint8_t)(new_int & 0xFFU);
    interval_le[1] = (uint8_t)((new_int >> 8) & 0xFFU);
    window_le[0] = (uint8_t)(new_win & 0xFFU);
    window_le[1] = (uint8_t)((new_win >> 8) & 0xFFU);
    return true;
}

/*
 * Clamp 2.4 GHz LE scan duty cycle on H4 commands 0x200B (LE Set Scan Params)
 * and 0x2041 (LE Set Extended Scan Params) so BT scans do not starve MT6631 Wi-Fi.
 */
static inline bool
mtk_hci_clamp_le_scan_cmd(uint8_t *h4_cmd, size_t len)
{
    uint16_t opcode;
    uint8_t plen;

    if (h4_cmd == NULL || len < 4U || h4_cmd[0] != MTK_HCI_PKT_CMD) {
        return false;
    }
    opcode = (uint16_t)((uint16_t)h4_cmd[1] | (uint16_t)(((uint16_t)h4_cmd[2]) << 8));
    plen = h4_cmd[3];
    if ((size_t)(4U + plen) != len) {
        return false;
    }

    if (opcode == MTK_HCI_OP_LE_SET_SCAN_PARAMS && plen == 7U) {
        /* params: scan_type(1), interval(2), window(2), own_addr(1), filter(1) */
        return mtk_hci_clamp_le_scan_window(h4_cmd + 5U, h4_cmd + 7U, 0x4000U);
    }

    if (opcode == MTK_HCI_OP_LE_SET_EXT_SCAN_PRM && plen >= 3U) {
        /* params: own_addr(1), filter(1), scanning_phys(1), then 5 B per PHY bit */
        uint8_t phys = h4_cmd[6];
        size_t off = 7U;
        bool changed = false;
        uint8_t bit;

        if ((phys & ~0x05U) != 0U) {
            return false;
        }
        for (bit = 0U; bit < 3U; bit++) {
            if ((phys & (1U << bit)) != 0U) {
                if (off + 5U > len) {
                    return changed;
                }
                if (mtk_hci_clamp_le_scan_window(h4_cmd + off + 1U, h4_cmd + off + 3U, 0xFFFFU)) {
                    changed = true;
                }
                off += 5U;
            }
        }
        return changed;
    }

    return false;
}

static inline enum mtk_hci_tx_action
mtk_hci_filter_tx_cmd(struct mtk_hci_quirk_state *q,
                      const uint8_t *h4_pkt, size_t len,
                      uint8_t *out_tx, size_t tx_cap, size_t *out_tx_len,
                      uint8_t *out_synth_evt, size_t evt_cap, size_t *out_synth_len)
{
    uint16_t opcode;

    if (out_tx_len != NULL) {
        *out_tx_len = 0U;
    }
    if (out_synth_len != NULL) {
        *out_synth_len = 0U;
    }

    if (q == NULL || h4_pkt == NULL || len < 4U || h4_pkt[0] != MTK_HCI_PKT_CMD) {
        return MTK_HCI_TX_PASS;
    }

    opcode = (uint16_t)((uint16_t)h4_pkt[1] | (uint16_t)(((uint16_t)h4_pkt[2]) << 8));

    /* 1. Always intercept MT6789/MT6631 broken 0x0C77 (Read Sync Train Params) */
    if (opcode == MTK_HCI_OP_READ_SYNC_TRAIN) {
        if (mtk_hci_build_cmd_complete(opcode, MTK_HCI_STATUS_UNKNOWN_CMD,
                                       NULL, 0U, out_synth_evt, evt_cap, out_synth_len)) {
            q->sync_train_intercepts++;
            return MTK_HCI_TX_SYNTH_REPLY;
        }
        return MTK_HCI_TX_PASS;
    }

    if (q->quirks_enabled) {
        /* 2. Remap Broadcom/Apple Write_BD_ADDR (0xFC01) -> MTK 0xFC1A */
        if (opcode == MTK_HCI_OP_BCM_SET_BDADDR && len == 10U && h4_pkt[3] == 6U &&
            out_tx != NULL && tx_cap >= 10U && out_tx_len != NULL &&
            mtk_hci_bdaddr_is_valid(h4_pkt + 4U)) {
            memcpy(out_tx, h4_pkt, 10U);
            out_tx[1] = (uint8_t)(MTK_HCI_OP_SET_BDADDR & 0xFFU);
            out_tx[2] = (uint8_t)((MTK_HCI_OP_SET_BDADDR >> 8) & 0xFFU);
            *out_tx_len = 10U;
            q->pending_bcm_bdaddr_remap = true;
            q->bcm_bdaddr_remaps++;
            return MTK_HCI_TX_REWRITTEN;
        }

        /* 3. Emulate benign UART-only Broadcom baudrate / sleep-mode commands */
        if (opcode == MTK_HCI_OP_BCM_UPDATE_BAUDRATE ||
            opcode == MTK_HCI_OP_BCM_WRITE_SLEEPMODE) {
            if (mtk_hci_build_cmd_complete(opcode, MTK_HCI_STATUS_SUCCESS,
                                           NULL, 0U, out_synth_evt, evt_cap, out_synth_len)) {
                q->bcm_uart_emulated++;
                return MTK_HCI_TX_SYNTH_REPLY;
            }
        }
    }

    /* 4. 2.4 GHz Wi-Fi/BT coex LE scan duty-cycle clamp when Wi-Fi is active */
    if (q->wifi_coex_active &&
        (opcode == MTK_HCI_OP_LE_SET_SCAN_PARAMS || opcode == MTK_HCI_OP_LE_SET_EXT_SCAN_PRM) &&
        out_tx != NULL && tx_cap >= len && out_tx_len != NULL) {
        memcpy(out_tx, h4_pkt, len);
        if (mtk_hci_clamp_le_scan_cmd(out_tx, len)) {
            *out_tx_len = len;
            q->le_scan_clamped++;
            return MTK_HCI_TX_REWRITTEN;
        }
    }

    return MTK_HCI_TX_PASS;
}

static inline bool
mtk_hci_filter_rx_evt(struct mtk_hci_quirk_state *q,
                      struct mtk_hci_controller_info *info,
                      const uint8_t *h4_pkt, size_t len,
                      uint8_t *out_rx, size_t rx_cap, size_t *out_rx_len)
{
    uint8_t num = 0U;
    uint16_t opcode = 0U;
    uint8_t status = 0xFFU;
    const uint8_t *extra = NULL;
    size_t extra_len = 0U;

    if (h4_pkt == NULL || len == 0U || out_rx == NULL || out_rx_len == NULL || rx_cap < len) {
        return false;
    }

    memcpy(out_rx, h4_pkt, len);
    *out_rx_len = len;

    if (!mtk_hci_parse_cmd_complete(out_rx, len, &num, &opcode, &status, &extra, &extra_len)) {
        return true;
    }

    /* 1. Capture live controller metadata on successful Command Complete */
    if (info != NULL && status == MTK_HCI_STATUS_SUCCESS) {
        if (opcode == MTK_HCI_OP_READ_LOCAL_VERSION &&
            mtk_hci_parse_local_version(extra, extra_len, &info->version)) {
            info->version_valid = true;
        } else if (opcode == MTK_HCI_OP_READ_BD_ADDR &&
                   mtk_hci_parse_bdaddr_reply(extra, extra_len, info->bdaddr_lsb)) {
            info->bdaddr_valid = true;
        } else if (opcode == MTK_HCI_OP_LE_READ_BUFFER_SIZE &&
                   mtk_hci_parse_le_buffer_size(extra, extra_len,
                                                &info->le_acl_pkt_len,
                                                &info->le_acl_total_pkts)) {
            info->le_buf_valid = true;
        }
    }

    if (q == NULL) {
        return true;
    }

    /* 2. Sanitize MT6631 broken Extended Features Page 2 Sync Train bits */
    if (opcode == MTK_HCI_OP_READ_LOCAL_EXT_FEAT &&
        status == MTK_HCI_STATUS_SUCCESS &&
        extra_len >= 10U && out_rx[7] == 2U) {
        /* out_rx[7]=page(2), out_rx[8]=max_page, out_rx[9..16]=features[0..7] */
        if ((out_rx[9] & MTK_LMP_EXT_P2_BROKEN_MASK) != 0U) {
            out_rx[9] = (uint8_t)(out_rx[9] & (uint8_t)(~MTK_LMP_EXT_P2_BROKEN_MASK));
            q->ext_feat_p2_masked++;
        }
    }

    /* 3. Restore remapped Broadcom Write_BD_ADDR opcode on Command Complete */
    if (q->pending_bcm_bdaddr_remap && opcode == MTK_HCI_OP_SET_BDADDR) {
        out_rx[4] = (uint8_t)(MTK_HCI_OP_BCM_SET_BDADDR & 0xFFU);
        out_rx[5] = (uint8_t)((MTK_HCI_OP_BCM_SET_BDADDR >> 8) & 0xFFU);
        q->pending_bcm_bdaddr_remap = false;
    }

    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_BTIF_HCI_H */
