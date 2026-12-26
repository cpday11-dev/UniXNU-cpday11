/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11/C++20 hardware driver core for Coolpad CPDAY11 (MediaTek MT6789)
 * USB 2.0 OTG Device Controller (Mentor Graphics MUSB-HDRC + MediaTek T-PHY v2).
 *
 * Verified hardware sources (nura/mtk_g99-mainline, hardware-proven on CPDAY11):
 *   - arch/arm64/boot/dts/mediatek/mt6789.dtsi:1336-1370:
 *       * usb2@11200000 (size 0x10000, GIC SPI 128 -> INTID 160)
 *       * u2phy@11f40000 (size 0x1000, V2 banks: MISC +0x000, U2FREQ +0x100, U2PHY_COM +0x300)
 *       * CPDAY11 eye tuning: eye-src=4, eye-vrt=4, eye-term=4, discth=7
 *   - drivers/clk/mediatek/clk-mt6789-{apmixed,topckgen,infra_ao}.c:
 *       * APMIXEDSYS (0x1000C000): USBPLL CON0=0x3C4, PWR_CON0=0x3CC, RST_BAR=BIT(23)
 *       * TOPCKGEN   (0x10000000): CLK_CFG_9 (0xA0/0xA4/0xA8), CLK_TOP_USB_TOP_SEL
 *         mux bits [25:24], gate bit 31, CLK_CFG_UPDATE1 (0x08) bit 8
 *       * INFRACFG_AO(0x10001000): INFRA_AO2 CG SET=0xA4/CLR=0xA8/STA=0xAC, CLK_IFRAO_SSUSB=BIT(1)
 *   - drivers/phy/mediatek/phy-mtk-tphy.c (commits f99c8092d & acf78f79f):
 *       * mt6789_pdata: version=V2, force_otg_vbus=true, sw_efuse_supported=true
 *       * Cold-boot suspend wake pulse + forced session signals:
 *         DEVICE=0x3f2f, HOST=0x3f2d, INVALID=0x3f11
 *   - drivers/usb/musb/{mediatek.c,musb_regs.h,musb_core.c,musb_gadget_ep0.c,musb_gadget.c}:
 *       * 8 hardware endpoints (EP0 + EP1..7 TX/RX), 16 KiB FIFO RAM (ram_bits=11)
 *       * MediaTek W1C interrupt status regs (INTRUSB/INTRTX/INTRRX)
 *       * L1 interrupt control (USB_L1INTS=0xA0, USB_L1INTM=0xA4)
 *       * Vendor soft reset (MTK_MUSB_SWRST=0x74: SWRST=BIT(1) | DISUSBRESET=BIT(0))
 *       * TX/RX toggle enable (MUSB_RXTOGEN=0x82, MUSB_TXTOGEN=0x86 -> 0xFFFF)
 *
 * Zero XNU/IOKit/FP dependencies; compiles cleanly as pure C11 and C++20.
 */
#ifndef NATIVE_MTK_USB_MUSB_HW_H
#define NATIVE_MTK_USB_MUSB_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- MT6789 Physical MMIO Windows & GIC Interrupt ---- */
#define MTK_USB_TOPCKGEN_PHYS       0x10000000ULL
#define MTK_USB_TOPCKGEN_SIZE       0x1000ULL
#define MTK_USB_INFRACFG_AO_PHYS    0x10001000ULL
#define MTK_USB_INFRACFG_AO_SIZE    0x1000ULL
#define MTK_USB_APMIXEDSYS_PHYS     0x1000C000ULL
#define MTK_USB_APMIXEDSYS_SIZE     0x1000ULL
#define MTK_USB_MUSB_PHYS           0x11200000ULL
#define MTK_USB_MUSB_SIZE           0x10000ULL
#define MTK_USB_TPHY_PHYS           0x11F40000ULL
#define MTK_USB_TPHY_SIZE           0x1000ULL

#define MTK_USB_GIC_SPI             128u
#define MTK_USB_GIC_INTID           (32u + MTK_USB_GIC_SPI)

enum MtkUsbRegion {
    MTK_USB_REG_TOPCKGEN = 0,
    MTK_USB_REG_INFRACFG_AO = 1,
    MTK_USB_REG_APMIXEDSYS = 2,
    MTK_USB_REG_MUSB = 3,
    MTK_USB_REG_TPHY = 4,
    MTK_USB_REG_COUNT = 5,
};

/* ---- MT6789 USB Clock Registers ---- */
/* APMIXEDSYS USBPLL (clk-mt6789-apmixed.c:86) */
#define MTK_APMIXED_USBPLL_CON0     0x3C4u
#define MTK_APMIXED_USBPLL_PWR      0x3CCu
#define MTK_PLL_CON0_EN             (1u << 0)
#define MTK_PLL_CON0_RST_BAR        (1u << 23)
#define MTK_PLL_PWR_ON              (1u << 0)
#define MTK_PLL_PWR_ISO_EN          (1u << 1)

/* TOPCKGEN CLK_CFG_9 / CLK_TOP_USB_TOP_SEL (clk-mt6789-topckgen.c:709) */
#define MTK_TOP_CLK_CFG_UPDATE1     0x008u
#define MTK_TOP_CLK_CFG_9           0x0A0u
#define MTK_TOP_CLK_CFG_9_SET       0x0A4u
#define MTK_TOP_CLK_CFG_9_CLR       0x0A8u
#define MTK_TOP_USB_SEL_SHIFT       24u
#define MTK_TOP_USB_SEL_MASK        (0x3u << 24)
#define MTK_TOP_USB_PDN_BIT         (1u << 31)
#define MTK_TOP_USB_UPD_BIT         (1u << 8)
/* usb_parents: 0=26m, 1=univpll_d5_d4 (62.4 MHz), 2=univpll_d6_d4, 3=univpll_d5_d2 */
#define MTK_TOP_USB_PARENT_UNIVPLL  1u

/* INFRACFG_AO INFRA_AO2 CG (clk-mt6789-infra_ao.c:29,150) */
#define MTK_IFRAO_CG2_SET           0x0A4u
#define MTK_IFRAO_CG2_CLR           0x0A8u
#define MTK_IFRAO_CG2_STA           0x0ACu
#define MTK_IFRAO_SSUSB_BIT         (1u << 1)

/* ---- MT6789 T-PHY v2 Registers (u2phy@11f40000, phy-mtk-tphy.c) ---- */
#define MTK_TPHY_V2_MISC_BASE       0x000u
#define MTK_TPHY_V2_U2FREQ_BASE     0x100u
#define MTK_TPHY_V2_U2COM_BASE      0x300u

#define MTK_U3P_USBPHYACR0          (MTK_TPHY_V2_U2COM_BASE + 0x000u)
#define MTK_PA0_RG_USB20_INTR_EN    (1u << 5)

#define MTK_U3P_USBPHYACR1          (MTK_TPHY_V2_U2COM_BASE + 0x004u)
#define MTK_PA1_RG_VRT_SEL_SHIFT    12u
#define MTK_PA1_RG_VRT_SEL_MASK     (0x7u << 12)
#define MTK_PA1_RG_TERM_SEL_SHIFT   8u
#define MTK_PA1_RG_TERM_SEL_MASK    (0x7u << 8)

#define MTK_U3P_USBPHYACR5          (MTK_TPHY_V2_U2COM_BASE + 0x014u)
#define MTK_PA5_RG_U2_HSTX_SRCTRL_SHIFT 12u
#define MTK_PA5_RG_U2_HSTX_SRCTRL_MASK  (0x7u << 12)
#define MTK_PA5_RG_U2_HS_100U_U3_EN (1u << 11)

#define MTK_U3P_USBPHYACR6          (MTK_TPHY_V2_U2COM_BASE + 0x018u)
#define MTK_PA6_RG_U2_BC11_SW_EN    (1u << 23)
#define MTK_PA6_RG_U2_OTG_VBUSCMP_EN (1u << 20)
#define MTK_PA6_RG_U2_DISCTH_SHIFT  4u
#define MTK_PA6_RG_U2_DISCTH_MASK   (0xFu << 4)

#define MTK_U3P_U2PHYACR4           (MTK_TPHY_V2_U2COM_BASE + 0x020u)
#define MTK_P2C_RG_USB20_GPIO_CTL   (1u << 9)
#define MTK_P2C_USB20_GPIO_MODE     (1u << 8)
#define MTK_P2C_U2_GPIO_CTR_MSK     (MTK_P2C_RG_USB20_GPIO_CTL | MTK_P2C_USB20_GPIO_MODE)

#define MTK_U3P_U2PHYDTM0           (MTK_TPHY_V2_U2COM_BASE + 0x068u)
#define MTK_P2C_FORCE_UART_EN       (1u << 26)
#define MTK_P2C_FORCE_DATAIN        (1u << 23)
#define MTK_P2C_FORCE_DM_PULLDOWN   (1u << 21)
#define MTK_P2C_FORCE_DP_PULLDOWN   (1u << 20)
#define MTK_P2C_FORCE_XCVRSEL       (1u << 19)
#define MTK_P2C_FORCE_SUSPENDM      (1u << 18)
#define MTK_P2C_FORCE_TERMSEL       (1u << 17)
#define MTK_P2C_RG_DATAIN_MASK      (0xFu << 10)
#define MTK_P2C_RG_DMPULLDOWN       (1u << 7)
#define MTK_P2C_RG_DPPULLDOWN       (1u << 6)
#define MTK_P2C_RG_XCVRSEL_MASK     (0x3u << 4)
#define MTK_P2C_RG_SUSPENDM         (1u << 3)
#define MTK_P2C_RG_TERMSEL          (1u << 2)
#define MTK_P2C_DTM0_PART_MASK      (MTK_P2C_FORCE_DATAIN | MTK_P2C_FORCE_DM_PULLDOWN | \
                                     MTK_P2C_FORCE_DP_PULLDOWN | MTK_P2C_FORCE_XCVRSEL | \
                                     MTK_P2C_FORCE_TERMSEL | MTK_P2C_RG_DMPULLDOWN | \
                                     MTK_P2C_RG_DPPULLDOWN | MTK_P2C_RG_TERMSEL)

#define MTK_U3P_U2PHYDTM1           (MTK_TPHY_V2_U2COM_BASE + 0x06Cu)
#define MTK_P2C_RG_UART_EN          (1u << 16)
#define MTK_P2C_FORCE_VBUSVALID     (1u << 13)
#define MTK_P2C_FORCE_SESSEND       (1u << 12)
#define MTK_P2C_FORCE_BVALID        (1u << 11)
#define MTK_P2C_FORCE_AVALID        (1u << 10)
#define MTK_P2C_FORCE_IDDIG         (1u << 9)
#define MTK_P2C_FORCE_IDPULLUP      (1u << 8)
#define MTK_P2C_RG_VBUSVALID        (1u << 5)
#define MTK_P2C_RG_SESSEND          (1u << 4)
#define MTK_P2C_RG_BVALID           (1u << 3)
#define MTK_P2C_RG_AVALID           (1u << 2)
#define MTK_P2C_RG_IDDIG            (1u << 1)
#define MTK_P2C_RG_IDPULLUP         (1u << 0)
#define MTK_P2C_FORCE_ALL_SESSION   (MTK_P2C_FORCE_AVALID | MTK_P2C_FORCE_VBUSVALID | \
                                     MTK_P2C_FORCE_SESSEND | MTK_P2C_FORCE_BVALID | \
                                     MTK_P2C_FORCE_IDPULLUP)

/* CPDAY11 DTS eye-tuning constants (mt6789.dtsi:1365-1368) */
#define MTK_CPDAY11_EYE_SRC         4u
#define MTK_CPDAY11_EYE_VRT         4u
#define MTK_CPDAY11_EYE_TERM        4u
#define MTK_CPDAY11_DISCTH          7u

/* ---- Mentor MUSB-HDRC + MediaTek Glue Registers (usb@11200000) ---- */
#define MTK_MUSB_FADDR              0x000u  /* 8-bit */
#define MTK_MUSB_POWER              0x001u  /* 8-bit */
#define MTK_MUSB_INTRTX             0x002u  /* 16-bit W1C on MediaTek */
#define MTK_MUSB_INTRRX             0x004u  /* 16-bit W1C on MediaTek */
#define MTK_MUSB_INTRTXE            0x006u  /* 16-bit */
#define MTK_MUSB_INTRRXE            0x008u  /* 16-bit */
#define MTK_MUSB_INTRUSB            0x00Au  /* 8-bit W1C on MediaTek */
#define MTK_MUSB_INTRUSBE           0x00Bu  /* 8-bit */
#define MTK_MUSB_FRAME              0x00Cu  /* 16-bit */
#define MTK_MUSB_INDEX              0x00Eu  /* 8-bit */
#define MTK_MUSB_TESTMODE           0x00Fu  /* 8-bit */

/* Indexed EP bank (+0x10) and Flat EP bank (+0x100 + 0x10 * ep) */
#define MTK_MUSB_EP_IDX_BASE        0x010u
#define MTK_MUSB_EP_FLAT_BASE(ep)   (0x100u + 0x10u * (uint32_t)(ep))
#define MTK_MUSB_FIFO(ep)           (0x020u + 0x04u * (uint32_t)(ep))

/* Endpoint register sub-offsets (relative to EP bank) */
#define MTK_MUSB_TXMAXP             0x00u   /* 16-bit */
#define MTK_MUSB_TXCSR              0x02u   /* 16-bit */
#define MTK_MUSB_CSR0               0x02u   /* 16-bit (EP0) */
#define MTK_MUSB_RXMAXP             0x04u   /* 16-bit */
#define MTK_MUSB_RXCSR              0x06u   /* 16-bit */
#define MTK_MUSB_RXCOUNT            0x08u   /* 16-bit */
#define MTK_MUSB_COUNT0             0x08u   /* 8/16-bit (EP0) */
#define MTK_MUSB_CONFIGDATA         0x0Fu   /* 8-bit (EP0) */

/* Additional control & MediaTek vendor registers */
#define MTK_MUSB_DEVCTL             0x060u  /* 8-bit */
#define MTK_MUSB_TXFIFOSZ           0x062u  /* 8-bit (indexed) */
#define MTK_MUSB_RXFIFOSZ           0x063u  /* 8-bit (indexed) */
#define MTK_MUSB_TXFIFOADD          0x064u  /* 16-bit (indexed, units of 8 bytes) */
#define MTK_MUSB_RXFIFOADD          0x066u  /* 16-bit (indexed, units of 8 bytes) */
#define MTK_MUSB_SWRST              0x074u  /* 16-bit MediaTek vendor reset */
#define MTK_MUSB_EPINFO             0x078u  /* 8-bit */
#define MTK_MUSB_RAMINFO            0x079u  /* 8-bit */
#define MTK_MUSB_RXTOG              0x080u  /* 16-bit */
#define MTK_MUSB_RXTOGEN            0x082u  /* 16-bit */
#define MTK_MUSB_TXTOG              0x084u  /* 16-bit */
#define MTK_MUSB_TXTOGEN            0x086u  /* 16-bit */
#define MTK_MUSB_L1INTS             0x0A0u  /* 32-bit MediaTek L1 IRQ status */
#define MTK_MUSB_L1INTM             0x0A4u  /* 32-bit MediaTek L1 IRQ mask */

/* POWER register bits */
#define MTK_MUSB_POWER_ISOUPDATE    0x80u
#define MTK_MUSB_POWER_SOFTCONN     0x40u
#define MTK_MUSB_POWER_HSENAB       0x20u
#define MTK_MUSB_POWER_HSMODE       0x10u
#define MTK_MUSB_POWER_RESET        0x08u
#define MTK_MUSB_POWER_RESUME       0x04u
#define MTK_MUSB_POWER_SUSPENDM     0x02u
#define MTK_MUSB_POWER_ENSUSPEND    0x01u

/* INTRUSB / INTRUSBE bits */
#define MTK_MUSB_INTR_SUSPEND       0x01u
#define MTK_MUSB_INTR_RESUME        0x02u
#define MTK_MUSB_INTR_RESET         0x04u
#define MTK_MUSB_INTR_SOF           0x08u
#define MTK_MUSB_INTR_CONNECT       0x10u
#define MTK_MUSB_INTR_DISCONNECT    0x20u
#define MTK_MUSB_INTR_SESSREQ       0x40u
#define MTK_MUSB_INTR_VBUSERROR     0x80u
#define MTK_MUSB_INTRUSBE_PERIPH    0xF7u /* all except SOF (0x08) */

/* DEVCTL bits */
#define MTK_MUSB_DEVCTL_BDEVICE     0x80u
#define MTK_MUSB_DEVCTL_SESSION     0x01u

/* SWRST bits */
#define MTK_MUSB_SWRST_DISUSBRESET  (1u << 0)
#define MTK_MUSB_SWRST_SWRST        (1u << 1)

/* L1INTS / L1INTM bits */
#define MTK_MUSB_L1_TX_INT          (1u << 0)
#define MTK_MUSB_L1_RX_INT          (1u << 1)
#define MTK_MUSB_L1_USBCOM_INT      (1u << 2)
#define MTK_MUSB_L1_DMA_INT         (1u << 3)
#define MTK_MUSB_L1_PERIPH_MASK     (MTK_MUSB_L1_TX_INT | MTK_MUSB_L1_RX_INT | MTK_MUSB_L1_USBCOM_INT)

/* CSR0 peripheral mode bits */
#define MTK_MUSB_CSR0_FLUSHFIFO     0x0100u
#define MTK_MUSB_CSR0_P_SVDSETUPEND 0x0080u
#define MTK_MUSB_CSR0_P_SVDRXPKTRDY 0x0040u
#define MTK_MUSB_CSR0_P_SENDSTALL   0x0020u
#define MTK_MUSB_CSR0_P_SETUPEND    0x0010u
#define MTK_MUSB_CSR0_P_DATAEND     0x0008u
#define MTK_MUSB_CSR0_P_SENTSTALL   0x0004u
#define MTK_MUSB_CSR0_TXPKTRDY      0x0002u
#define MTK_MUSB_CSR0_RXPKTRDY      0x0001u
#define MTK_MUSB_CSR0_P_WZC_BITS    MTK_MUSB_CSR0_P_SENTSTALL

/* TXCSR peripheral mode bits */
#define MTK_MUSB_TXCSR_AUTOSET      0x8000u
#define MTK_MUSB_TXCSR_P_ISO        0x4000u
#define MTK_MUSB_TXCSR_MODE         0x2000u
#define MTK_MUSB_TXCSR_DMAENAB      0x1000u
#define MTK_MUSB_TXCSR_FRCDATATOG   0x0800u
#define MTK_MUSB_TXCSR_DMAMODE      0x0400u
#define MTK_MUSB_TXCSR_P_INCOMPTX   0x0080u
#define MTK_MUSB_TXCSR_CLRDATATOG   0x0040u
#define MTK_MUSB_TXCSR_P_SENTSTALL  0x0020u
#define MTK_MUSB_TXCSR_P_SENDSTALL  0x0010u
#define MTK_MUSB_TXCSR_FLUSHFIFO    0x0008u
#define MTK_MUSB_TXCSR_P_UNDERRUN   0x0004u
#define MTK_MUSB_TXCSR_FIFONOTEMPTY 0x0002u
#define MTK_MUSB_TXCSR_TXPKTRDY     0x0001u
#define MTK_MUSB_TXCSR_P_WZC_BITS   (MTK_MUSB_TXCSR_P_INCOMPTX | MTK_MUSB_TXCSR_P_SENTSTALL | \
                                     MTK_MUSB_TXCSR_P_UNDERRUN | MTK_MUSB_TXCSR_FIFONOTEMPTY)

/* RXCSR peripheral mode bits */
#define MTK_MUSB_RXCSR_AUTOCLEAR    0x8000u
#define MTK_MUSB_RXCSR_P_ISO        0x4000u
#define MTK_MUSB_RXCSR_DMAENAB      0x2000u
#define MTK_MUSB_RXCSR_DISNYET      0x1000u
#define MTK_MUSB_RXCSR_DMAMODE      0x0800u
#define MTK_MUSB_RXCSR_INCOMPRX     0x0100u
#define MTK_MUSB_RXCSR_CLRDATATOG   0x0080u
#define MTK_MUSB_RXCSR_P_SENTSTALL  0x0040u
#define MTK_MUSB_RXCSR_P_SENDSTALL  0x0020u
#define MTK_MUSB_RXCSR_FLUSHFIFO    0x0010u
#define MTK_MUSB_RXCSR_DATAERROR    0x0008u
#define MTK_MUSB_RXCSR_P_OVERRUN    0x0004u
#define MTK_MUSB_RXCSR_FIFOFULL     0x0002u
#define MTK_MUSB_RXCSR_RXPKTRDY     0x0001u
#define MTK_MUSB_RXCSR_P_WZC_BITS   (MTK_MUSB_RXCSR_P_SENTSTALL | MTK_MUSB_RXCSR_P_OVERRUN | \
                                     MTK_MUSB_RXCSR_RXPKTRDY)

/* Hardware capacity (mediatek.c:395-419) */
#define MTK_MUSB_MAX_EP_NUM         8u      /* EP0 + EP1..EP7 */
#define MTK_MUSB_EP0_MPS            64u
#define MTK_MUSB_FIFO_RAM_BYTES     16384u  /* 2^11 * 8 B */
#define MTK_MUSB_SESSEND_WAIT_US    50000u  /* 50 ms session-end settle */

/* Apple 21H461 IOUSBDeviceController connection speed enum (verified in AppleSynopsysOTGDevice) */
#define MTK_USB_SPEED_NONE          (-1)
#define MTK_USB_SPEED_FULL          1
#define MTK_USB_SPEED_HIGH          2

/* USB endpoint transfer types (USB 2.0 bmAttributes[1:0]) */
#define MTK_USB_EP_TYPE_CONTROL     0u
#define MTK_USB_EP_TYPE_ISOC        1u
#define MTK_USB_EP_TYPE_BULK        2u
#define MTK_USB_EP_TYPE_INTERRUPT   3u

/* USB test mode selectors (USB 2.0 Table 9-7) */
#define MTK_USB_TEST_J              1u
#define MTK_USB_TEST_K              2u
#define MTK_USB_TEST_SE0_NAK        3u
#define MTK_USB_TEST_PACKET         4u
#define MTK_USB_TEST_FORCE_ENABLE   5u

/* ---- MMIO & Timing Ops Abstraction (Testable on Host & Kernel) ---- */
typedef struct {
    void *ctx;
    uint8_t  (*read8)(void *ctx, uint32_t region, uint32_t offset);
    uint16_t (*read16)(void *ctx, uint32_t region, uint32_t offset);
    uint32_t (*read32)(void *ctx, uint32_t region, uint32_t offset);
    void (*write8)(void *ctx, uint32_t region, uint32_t offset, uint8_t val);
    void (*write16)(void *ctx, uint32_t region, uint32_t offset, uint16_t val);
    void (*write32)(void *ctx, uint32_t region, uint32_t offset, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
} MtkMusbOps;

typedef enum {
    MTK_TPHY_MODE_INVALID = 0,
    MTK_TPHY_MODE_DEVICE  = 1,
    MTK_TPHY_MODE_HOST    = 2,
} MtkTphyMode;

typedef enum {
    MTK_EP0_IDLE          = 0,
    MTK_EP0_SETUP         = 1,
    MTK_EP0_DATA_IN       = 2,
    MTK_EP0_DATA_OUT      = 3,
    MTK_EP0_DATA_OUT_DONE = 4,
    MTK_EP0_STATUS_IN     = 5,
    MTK_EP0_STATUS_OUT    = 6,
} MtkEp0Stage;

typedef struct {
    uint8_t  ep_num;        /* 1..7 */
    uint8_t  is_in;         /* 1 = TX (IN), 0 = RX (OUT) */
    uint16_t fifo_bytes;    /* configured FIFO size in bytes */
    uint16_t fifo_addr8;    /* FIFO RAM offset in units of 8 bytes */
    uint8_t  fifo_sz_code;  /* MUSB_TX/RXFIFOSZ encoding: log2(bytes/8) */
} MtkMusbFifoSlot;

typedef struct {
    bool     active;
    bool     stalled;
    uint8_t  ep_type;
    uint16_t max_packet;
    uint8_t  interval;
    uint16_t fifo_bytes;
} MtkMusbEpState;

/* Pending PIO transfer descriptor (shared by EP0 and EP1..7 TX/RX) */
typedef struct {
    bool     active;
    bool     is_in;
    bool     zlp_needed;
    uint8_t  ep_num;
    uint8_t *buf;
    uint32_t length;
    uint32_t actual;
    void    *cookie;        /* opaque IOUSBDeviceIOData* in kernel */
} MtkMusbXfer;

typedef struct {
    bool initialized;
    bool on_bus;
    bool high_speed;
    bool suspended;
    bool pending_addr_valid;
    uint8_t pending_addr;
    uint8_t current_addr;
    uint8_t epinfo;
    uint8_t raminfo;
    uint8_t configdata;
    uint16_t intrtxe;
    uint16_t intrrxe;
    MtkTphyMode phy_mode;
    MtkEp0Stage ep0_stage;
    MtkMusbEpState tx_ep[MTK_MUSB_MAX_EP_NUM];
    MtkMusbEpState rx_ep[MTK_MUSB_MAX_EP_NUM];
    MtkMusbXfer ep0_xfer;
    MtkMusbXfer tx_xfer[MTK_MUSB_MAX_EP_NUM];
    MtkMusbXfer rx_xfer[MTK_MUSB_MAX_EP_NUM];
    uint32_t irq_count;
    uint32_t reset_count;
    uint32_t setup_count;
    uint32_t tx_done_count;
    uint32_t rx_done_count;
} MtkMusbHw;

/* Event callbacks fired during mtk_musb_handle_irq() */
typedef struct {
    void *ctx;
    void (*on_reset)(void *ctx, int32_t speed);
    void (*on_suspend)(void *ctx);
    void (*on_resume)(void *ctx);
    void (*on_disconnect)(void *ctx);
    void (*on_setup)(void *ctx, const uint8_t setup[8]);
    void (*on_ep0_out_data)(void *ctx, const uint8_t *data, uint32_t len);
    void (*on_xfer_complete)(void *ctx, uint8_t ep_addr, void *cookie,
                             int32_t status, uint32_t actual_len);
} MtkMusbCallbacks;

#define MTK_USB_STATUS_OK       0
#define MTK_USB_STATUS_ABORTED  (-1)
#define MTK_USB_STATUS_STALLED  (-2)
#define MTK_USB_STATUS_OVERFLOW (-3)

/* ---- Verified MT6789 Static Dynamic-FIFO Table (mediatek.c:398-413) ---- */
/* EP0 fixed 64 B @ offset 0 (addr8 = 0..7); EP1..7 TX/RX start at offset 64 B (addr8 = 8). */
static const MtkMusbFifoSlot kMtkMusbFifoPlan[14] = {
    /* ep, in, bytes, addr8, sz_code (log2(bytes/8)) */
    { 1u, 1u,  512u,   8u, 6u }, /* 0x0040..0x023F */
    { 1u, 0u,  512u,  72u, 6u }, /* 0x0240..0x043F */
    { 2u, 1u,  512u, 136u, 6u }, /* 0x0440..0x063F */
    { 2u, 0u,  512u, 200u, 6u }, /* 0x0640..0x083F */
    { 3u, 1u,  512u, 264u, 6u }, /* 0x0840..0x0A3F */
    { 3u, 0u,  512u, 328u, 6u }, /* 0x0A40..0x0C3F */
    { 4u, 1u,  512u, 392u, 6u }, /* 0x0C40..0x0E3F */
    { 4u, 0u,  512u, 456u, 6u }, /* 0x0E40..0x103F */
    { 5u, 1u,  512u, 520u, 6u }, /* 0x1040..0x123F */
    { 5u, 0u,  512u, 584u, 6u }, /* 0x1240..0x143F */
    { 6u, 1u, 1024u, 648u, 7u }, /* 0x1440..0x183F */
    { 6u, 0u, 1024u, 776u, 7u }, /* 0x1840..0x1C3F */
    { 7u, 1u,  512u, 904u, 6u }, /* 0x1C40..0x1E3F */
    { 7u, 0u,   64u, 968u, 3u }, /* 0x1E40..0x1E7F (total 7808 B < 16384 B) */
};

static inline uint32_t mtk_musb_rd32(const MtkMusbOps *ops, uint32_t reg, uint32_t off) {
    return ops->read32(ops->ctx, reg, off);
}

static inline void mtk_musb_wr32(const MtkMusbOps *ops, uint32_t reg, uint32_t off, uint32_t v) {
    ops->write32(ops->ctx, reg, off, v);
}

static inline void mtk_musb_set32(const MtkMusbOps *ops, uint32_t reg, uint32_t off, uint32_t bits) {
    mtk_musb_wr32(ops, reg, off, mtk_musb_rd32(ops, reg, off) | bits);
}

static inline void mtk_musb_clr32(const MtkMusbOps *ops, uint32_t reg, uint32_t off, uint32_t bits) {
    mtk_musb_wr32(ops, reg, off, mtk_musb_rd32(ops, reg, off) & ~bits);
}

static inline void mtk_musb_upd32(const MtkMusbOps *ops, uint32_t reg, uint32_t off,
                                  uint32_t mask, uint32_t val) {
    uint32_t v = mtk_musb_rd32(ops, reg, off);
    v = (v & ~mask) | (val & mask);
    mtk_musb_wr32(ops, reg, off, v);
}

/* ---- Read-Only QEMU / Dead-Bus Hardware Presence Check (0 Writes) ---- */
static inline bool mtk_musb_probe_present(const MtkMusbOps *ops,
                                          uint8_t *out_epinfo,
                                          uint8_t *out_raminfo,
                                          uint8_t *out_configdata) {
    if (!ops || !ops->read8 || !ops->read32) {
        return false;
    }
    const uint32_t l1 = ops->read32(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_L1INTS);
    if (l1 == 0xFFFFFFFFu) {
        return false;
    }
    const uint8_t epinfo = ops->read8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_EPINFO);
    const uint8_t raminfo = ops->read8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_RAMINFO);
    const uint8_t cfg = ops->read8(ops->ctx, MTK_USB_REG_MUSB,
                                   MTK_MUSB_EP_FLAT_BASE(0u) + MTK_MUSB_CONFIGDATA);
    if (epinfo == 0x00u || epinfo == 0xFFu || raminfo == 0xFFu) {
        return false;
    }
    const uint8_t tx_eps = (uint8_t)(epinfo & 0x0Fu);
    const uint8_t rx_eps = (uint8_t)((epinfo >> 4) & 0x0Fu);
    if (tx_eps == 0u || rx_eps == 0u) {
        return false;
    }
    if (out_epinfo) *out_epinfo = epinfo;
    if (out_raminfo) *out_raminfo = raminfo;
    if (out_configdata) *out_configdata = cfg;
    return true;
}

/* ---- Read-Only AO Guard (Safe on Cold Boot Before Ungating MUSB Clocks) ---- */
static inline bool mtk_usb_ao_present(const MtkMusbOps *ops) {
    if (!ops || !ops->read32) {
        return false;
    }
    const uint32_t cfg9 = mtk_musb_rd32(ops, MTK_USB_REG_TOPCKGEN, MTK_TOP_CLK_CFG_9);
    const uint32_t cg2  = mtk_musb_rd32(ops, MTK_USB_REG_INFRACFG_AO, MTK_IFRAO_CG2_STA);
    const uint32_t pll0 = mtk_musb_rd32(ops, MTK_USB_REG_APMIXEDSYS, MTK_APMIXED_USBPLL_CON0);
    if (cfg9 == 0xFFFFFFFFu || cg2 == 0xFFFFFFFFu || pll0 == 0xFFFFFFFFu) {
        return false;
    }
    /* Reject QEMU virt VIRT_PCIE_MMIO all-zero unmapped reads as well. */
    if (cfg9 == 0u && cg2 == 0u && pll0 == 0u) {
        return false;
    }
    return true;
}

/* ---- Step 1: Ungate MT6789 USB Clocks (USBPLL + USB_TOP_SEL + IFRAO_SSUSB) ---- */
static inline bool mtk_usb_enable_clocks(const MtkMusbOps *ops) {
    if (!ops || !ops->read32 || !ops->write32 || !ops->delay_us) {
        return false;
    }
    /* Guard against both 0xFFFFFFFF and QEMU all-zero bus before touching clock regs. */
    if (!mtk_usb_ao_present(ops)) {
        return false;
    }

    /* 1. Ensure APMIXEDSYS USBPLL is powered and enabled (if not already enabled by LK). */
    const uint32_t pll_con0 = mtk_musb_rd32(ops, MTK_USB_REG_APMIXEDSYS, MTK_APMIXED_USBPLL_CON0);
    if ((pll_con0 & MTK_PLL_CON0_EN) == 0u) {
        mtk_musb_set32(ops, MTK_USB_REG_APMIXEDSYS, MTK_APMIXED_USBPLL_PWR, MTK_PLL_PWR_ON);
        ops->delay_us(ops->ctx, 5u);
        mtk_musb_clr32(ops, MTK_USB_REG_APMIXEDSYS, MTK_APMIXED_USBPLL_PWR, MTK_PLL_PWR_ISO_EN);
        ops->delay_us(ops->ctx, 5u);
        mtk_musb_set32(ops, MTK_USB_REG_APMIXEDSYS, MTK_APMIXED_USBPLL_CON0, MTK_PLL_CON0_EN);
        ops->delay_us(ops->ctx, 30u);
        mtk_musb_set32(ops, MTK_USB_REG_APMIXEDSYS, MTK_APMIXED_USBPLL_CON0, MTK_PLL_CON0_RST_BAR);
    }

    /* 2. Ungate CLK_TOP_USB_TOP_SEL (CLK_CFG_9 bit 31 = PDN, bits [25:24] = parent). */
    mtk_musb_wr32(ops, MTK_USB_REG_TOPCKGEN, MTK_TOP_CLK_CFG_9_CLR,
                  MTK_TOP_USB_PDN_BIT | MTK_TOP_USB_SEL_MASK);
    mtk_musb_wr32(ops, MTK_USB_REG_TOPCKGEN, MTK_TOP_CLK_CFG_9_SET,
                  (MTK_TOP_USB_PARENT_UNIVPLL << MTK_TOP_USB_SEL_SHIFT));
    mtk_musb_wr32(ops, MTK_USB_REG_TOPCKGEN, MTK_TOP_CLK_CFG_UPDATE1, MTK_TOP_USB_UPD_BIT);
    ops->delay_us(ops->ctx, 5u);

    /* 3. Ungate INFRACFG_AO CLK_IFRAO_SSUSB (CG2 CLR bit 1). */
    mtk_musb_wr32(ops, MTK_USB_REG_INFRACFG_AO, MTK_IFRAO_CG2_CLR, MTK_IFRAO_SSUSB_BIT);
    ops->delay_us(ops->ctx, 10u);
    return true;
}

/* ---- Step 2: MT6789 T-PHY v2 Init, Power-On (Cold-Boot Wake), & Mode ---- */
static inline void mtk_tphy_u2_init(const MtkMusbOps *ops) {
    /* u2_phy_instance_init (phy-mtk-tphy.c:830-865) */
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM0,
                   MTK_P2C_FORCE_UART_EN | MTK_P2C_FORCE_SUSPENDM);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM0,
                   MTK_P2C_RG_XCVRSEL_MASK | MTK_P2C_RG_DATAIN_MASK | MTK_P2C_DTM0_PART_MASK);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM1, MTK_P2C_RG_UART_EN);
    mtk_musb_set32(ops, MTK_USB_REG_TPHY, MTK_U3P_USBPHYACR0, MTK_PA0_RG_USB20_INTR_EN);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_USBPHYACR5, MTK_PA5_RG_U2_HS_100U_U3_EN);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYACR4, MTK_P2C_U2_GPIO_CTR_MSK);

    /* CPDAY11 DTS eye tuning (u2_phy_props_set: eye-src=4, eye-vrt=4, eye-term=4, discth=7) */
    mtk_musb_upd32(ops, MTK_USB_REG_TPHY, MTK_U3P_USBPHYACR5,
                   MTK_PA5_RG_U2_HSTX_SRCTRL_MASK,
                   MTK_CPDAY11_EYE_SRC << MTK_PA5_RG_U2_HSTX_SRCTRL_SHIFT);
    mtk_musb_upd32(ops, MTK_USB_REG_TPHY, MTK_U3P_USBPHYACR1,
                   MTK_PA1_RG_VRT_SEL_MASK | MTK_PA1_RG_TERM_SEL_MASK,
                   (MTK_CPDAY11_EYE_VRT << MTK_PA1_RG_VRT_SEL_SHIFT) |
                   (MTK_CPDAY11_EYE_TERM << MTK_PA1_RG_TERM_SEL_SHIFT));
    mtk_musb_upd32(ops, MTK_USB_REG_TPHY, MTK_U3P_USBPHYACR6,
                   MTK_PA6_RG_U2_DISCTH_MASK,
                   MTK_CPDAY11_DISCTH << MTK_PA6_RG_U2_DISCTH_SHIFT);
}

static inline void mtk_tphy_u2_power_on(const MtkMusbOps *ops) {
    /* Cold-boot suspend wake pulse (phy-mtk-tphy.c commit f99c8092d) */
    mtk_musb_set32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM0, MTK_P2C_FORCE_SUSPENDM);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM0, MTK_P2C_RG_SUSPENDM);
    mtk_musb_set32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM0, MTK_P2C_RG_SUSPENDM);
    ops->delay_us(ops->ctx, 40u);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM0,
                   MTK_P2C_FORCE_SUSPENDM | MTK_P2C_RG_SUSPENDM | MTK_P2C_FORCE_UART_EN |
                   MTK_P2C_RG_XCVRSEL_MASK | MTK_P2C_RG_DATAIN_MASK | MTK_P2C_DTM0_PART_MASK);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM1, MTK_P2C_RG_UART_EN);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYACR4, MTK_P2C_U2_GPIO_CTR_MSK);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_USBPHYACR6, MTK_PA6_RG_U2_BC11_SW_EN);

    /* OTG VBUS comparator + force session signals */
    mtk_musb_set32(ops, MTK_USB_REG_TPHY, MTK_U3P_USBPHYACR6, MTK_PA6_RG_U2_OTG_VBUSCMP_EN);
    mtk_musb_set32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM1,
                   MTK_P2C_RG_VBUSVALID | MTK_P2C_RG_AVALID |
                   MTK_P2C_RG_BVALID | MTK_P2C_RG_IDPULLUP);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM1, MTK_P2C_RG_SESSEND);
    mtk_musb_set32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM1, MTK_P2C_FORCE_ALL_SESSION);
    ops->delay_us(ops->ctx, 1000u);
}

static inline void mtk_tphy_u2_set_mode(const MtkMusbOps *ops, MtkMusbHw *hw, MtkTphyMode mode) {
    uint32_t tmp = mtk_musb_rd32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM1);
    switch (mode) {
    case MTK_TPHY_MODE_DEVICE:
        /* Vendor 0x3f2f: valid VBUS/session, IDDIG high (B-device) */
        tmp &= ~MTK_P2C_RG_SESSEND;
        tmp |= MTK_P2C_RG_VBUSVALID | MTK_P2C_RG_AVALID | MTK_P2C_RG_BVALID |
               MTK_P2C_RG_IDPULLUP | MTK_P2C_FORCE_IDDIG | MTK_P2C_RG_IDDIG;
        break;
    case MTK_TPHY_MODE_HOST:
        /* Vendor 0x3f2d: valid VBUS/session, IDDIG low (A-host) */
        tmp &= ~(MTK_P2C_RG_SESSEND | MTK_P2C_RG_IDDIG);
        tmp |= MTK_P2C_RG_VBUSVALID | MTK_P2C_RG_AVALID | MTK_P2C_RG_BVALID |
               MTK_P2C_RG_IDPULLUP | MTK_P2C_FORCE_IDDIG;
        break;
    case MTK_TPHY_MODE_INVALID:
    default:
        /* Vendor 0x3f11: session end, nothing valid */
        tmp &= ~(MTK_P2C_RG_VBUSVALID | MTK_P2C_RG_AVALID | MTK_P2C_RG_BVALID | MTK_P2C_RG_IDDIG);
        tmp |= MTK_P2C_RG_SESSEND | MTK_P2C_RG_IDPULLUP | MTK_P2C_FORCE_IDDIG;
        break;
    }
    tmp |= MTK_P2C_FORCE_ALL_SESSION;
    mtk_musb_wr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM1, tmp);
    if (hw) {
        hw->phy_mode = mode;
    }
}

static inline void mtk_tphy_u2_power_off(const MtkMusbOps *ops, MtkMusbHw *hw) {
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_USBPHYACR6, MTK_PA6_RG_U2_OTG_VBUSCMP_EN);
    mtk_musb_clr32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM1,
                   MTK_P2C_RG_VBUSVALID | MTK_P2C_RG_AVALID | MTK_P2C_RG_BVALID);
    mtk_musb_set32(ops, MTK_USB_REG_TPHY, MTK_U3P_U2PHYDTM1, MTK_P2C_RG_SESSEND);
    if (hw) {
        hw->phy_mode = MTK_TPHY_MODE_INVALID;
    }
}

/* ---- Step 3: MUSB FIFO / Endpoint PIO Helpers ---- */
static inline void mtk_musb_write_fifo(const MtkMusbOps *ops, uint8_t ep_num,
                                       const uint8_t *src, uint32_t len) {
    const uint32_t fifo = MTK_MUSB_FIFO(ep_num);
    uint32_t i = 0u;
    while (i + 4u <= len) {
        const uint32_t w = (uint32_t)src[i] |
                           ((uint32_t)src[i + 1u] << 8) |
                           ((uint32_t)src[i + 2u] << 16) |
                           ((uint32_t)src[i + 3u] << 24);
        ops->write32(ops->ctx, MTK_USB_REG_MUSB, fifo, w);
        i += 4u;
    }
    while (i + 2u <= len) {
        const uint16_t h = (uint16_t)((uint16_t)src[i] | ((uint16_t)src[i + 1u] << 8));
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, fifo, h);
        i += 2u;
    }
    if (i < len) {
        ops->write8(ops->ctx, MTK_USB_REG_MUSB, fifo, src[i]);
    }
}

static inline void mtk_musb_read_fifo(const MtkMusbOps *ops, uint8_t ep_num,
                                      uint8_t *dst, uint32_t len) {
    const uint32_t fifo = MTK_MUSB_FIFO(ep_num);
    uint32_t i = 0u;
    while (i + 4u <= len) {
        const uint32_t w = ops->read32(ops->ctx, MTK_USB_REG_MUSB, fifo);
        dst[i]      = (uint8_t)(w & 0xFFu);
        dst[i + 1u] = (uint8_t)((w >> 8) & 0xFFu);
        dst[i + 2u] = (uint8_t)((w >> 16) & 0xFFu);
        dst[i + 3u] = (uint8_t)((w >> 24) & 0xFFu);
        i += 4u;
    }
    while (i + 2u <= len) {
        const uint16_t h = ops->read16(ops->ctx, MTK_USB_REG_MUSB, fifo);
        dst[i]      = (uint8_t)(h & 0xFFu);
        dst[i + 1u] = (uint8_t)((h >> 8) & 0xFFu);
        i += 2u;
    }
    if (i < len) {
        dst[i] = ops->read8(ops->ctx, MTK_USB_REG_MUSB, fifo);
    }
}

static inline void mtk_musb_configure_dynamic_fifos(const MtkMusbOps *ops, MtkMusbHw *hw) {
    for (size_t i = 0u; i < sizeof(kMtkMusbFifoPlan) / sizeof(kMtkMusbFifoPlan[0]); ++i) {
        const MtkMusbFifoSlot *s = &kMtkMusbFifoPlan[i];
        ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INDEX, s->ep_num);
        if (s->is_in) {
            ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_TXFIFOSZ, s->fifo_sz_code);
            ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_TXFIFOADD, s->fifo_addr8);
            hw->tx_ep[s->ep_num].fifo_bytes = s->fifo_bytes;
        } else {
            ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_RXFIFOSZ, s->fifo_sz_code);
            ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_RXFIFOADD, s->fifo_addr8);
            hw->rx_ep[s->ep_num].fifo_bytes = s->fifo_bytes;
        }
    }
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INDEX, 0u);
    hw->tx_ep[0].fifo_bytes = MTK_MUSB_EP0_MPS;
    hw->rx_ep[0].fifo_bytes = MTK_MUSB_EP0_MPS;
    hw->tx_ep[0].max_packet = MTK_MUSB_EP0_MPS;
    hw->rx_ep[0].max_packet = MTK_MUSB_EP0_MPS;
    hw->tx_ep[0].active = true;
    hw->rx_ep[0].active = true;
}

static inline void mtk_musb_restart_peripheral(const MtkMusbOps *ops, MtkMusbHw *hw, bool softconn) {
    /* mediatek.c:106-135 (mtk_musb_restart_peripheral) */
    const uint16_t swrst = ops->read16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_SWRST);
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_SWRST,
                 (uint16_t)(swrst | MTK_MUSB_SWRST_SWRST | MTK_MUSB_SWRST_DISUSBRESET));

    /* Disable and W1C-flush all interrupts */
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRUSBE, 0u);
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRTXE, 0u);
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRRXE, 0u);
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRRX, 0xFFFFu);
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRTX, 0xFFFFu);
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRUSB, 0xEFu);

    ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_TXTOGEN, 0xFFFFu);
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_RXTOGEN, 0xFFFFu);
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_FADDR, 0u);
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_TESTMODE, 0u);

    mtk_musb_configure_dynamic_fifos(ops, hw);

    hw->intrtxe = 0x0001u; /* EP0 enabled; EP1..7 enabled on activateEndpoint */
    hw->intrrxe = 0x0000u;
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRTXE, hw->intrtxe);
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRRXE, hw->intrrxe);
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRUSBE, MTK_MUSB_INTRUSBE_PERIPH);
    mtk_musb_wr32(ops, MTK_USB_REG_MUSB, MTK_MUSB_L1INTM, MTK_MUSB_L1_PERIPH_MASK);

    uint8_t power = (uint8_t)(MTK_MUSB_POWER_ENSUSPEND | MTK_MUSB_POWER_HSENAB);
    if (softconn) {
        power = (uint8_t)(power | MTK_MUSB_POWER_SOFTCONN);
    }
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_POWER, power);

    hw->on_bus = softconn;
    hw->suspended = false;
    hw->pending_addr_valid = false;
    hw->pending_addr = 0u;
    hw->current_addr = 0u;
    hw->ep0_stage = MTK_EP0_IDLE;
}

/* ---- Full Bring-Up: Clocks -> Probe -> T-PHY -> MUSB Peripheral Ready ---- */
static inline bool mtk_musb_hw_init(const MtkMusbOps *ops, MtkMusbHw *hw) {
    if (!ops || !hw || !ops->read8 || !ops->read16 || !ops->read32 ||
        !ops->write8 || !ops->write16 || !ops->write32 || !ops->delay_us) {
        return false;
    }
    for (size_t i = 0u; i < sizeof(*hw); ++i) {
        ((uint8_t *)hw)[i] = 0u;
    }

    if (!mtk_usb_enable_clocks(ops)) {
        return false;
    }
    if (!mtk_musb_probe_present(ops, &hw->epinfo, &hw->raminfo, &hw->configdata)) {
        return false;
    }

    mtk_tphy_u2_init(ops);
    mtk_tphy_u2_power_on(ops);

    /* Start disconnected (INVALID -> peripheral ready, SOFTCONN=0 until goOnBus(true)). */
    const uint8_t devctl = (uint8_t)(ops->read8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_DEVCTL) &
                                     (uint8_t)(~MTK_MUSB_DEVCTL_SESSION));
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_DEVCTL, devctl);
    mtk_tphy_u2_set_mode(ops, hw, MTK_TPHY_MODE_INVALID);
    mtk_musb_restart_peripheral(ops, hw, false);
    hw->initialized = true;
    return true;
}

/* ---- Soft Connect / Disconnect (goOnBus) ---- */
static inline void mtk_musb_go_on_bus(const MtkMusbOps *ops, MtkMusbHw *hw, bool on_bus) {
    if (!ops || !hw || !hw->initialized) {
        return;
    }
    const uint8_t devctl = (uint8_t)(ops->read8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_DEVCTL) &
                                     (uint8_t)(~MTK_MUSB_DEVCTL_SESSION));
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_DEVCTL, devctl);
    mtk_tphy_u2_set_mode(ops, hw, MTK_TPHY_MODE_INVALID);

    if (on_bus) {
        ops->delay_us(ops->ctx, MTK_MUSB_SESSEND_WAIT_US);
        mtk_musb_restart_peripheral(ops, hw, true);
        mtk_tphy_u2_set_mode(ops, hw, MTK_TPHY_MODE_DEVICE);
    } else {
        ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_POWER,
                    (uint8_t)(MTK_MUSB_POWER_ENSUSPEND | MTK_MUSB_POWER_HSENAB));
        ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRUSBE, 0u);
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRTXE, 0u);
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRRXE, 0u);
        mtk_musb_wr32(ops, MTK_USB_REG_MUSB, MTK_MUSB_L1INTM, 0u);
        hw->on_bus = false;
        hw->high_speed = false;
        hw->ep0_stage = MTK_EP0_IDLE;
    }
}

static inline int32_t mtk_musb_get_speed(const MtkMusbOps *ops, const MtkMusbHw *hw) {
    if (!ops || !hw || !hw->initialized || !hw->on_bus) {
        return MTK_USB_SPEED_NONE;
    }
    const uint8_t power = ops->read8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_POWER);
    return (power & MTK_MUSB_POWER_HSMODE) ? MTK_USB_SPEED_HIGH : MTK_USB_SPEED_FULL;
}

static inline void mtk_musb_set_address_post_status(const MtkMusbOps *ops, MtkMusbHw *hw,
                                                    uint8_t addr) {
    if (!ops || !hw || !hw->initialized) {
        return;
    }
    const uint8_t masked = (uint8_t)(addr & 0x7Fu);
    hw->current_addr = masked;
    hw->pending_addr = masked;
    hw->pending_addr_valid = false;
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_FADDR, masked);
}

static inline void mtk_musb_set_address_pre_status(MtkMusbHw *hw, uint8_t addr) {
    if (!hw) {
        return;
    }
    /* MUSB updates FADDR AFTER the SET_ADDRESS status phase; latch until post-status. */
    hw->pending_addr = (uint8_t)(addr & 0x7Fu);
    hw->pending_addr_valid = true;
}

/* ---- Endpoint Lifecycle (EP1..EP7 TX/RX) ---- */
static inline bool mtk_musb_activate_ep(const MtkMusbOps *ops, MtkMusbHw *hw,
                                        uint8_t ep_addr, uint8_t ep_type,
                                        uint16_t max_packet, uint8_t interval) {
    if (!ops || !hw || !hw->initialized) {
        return false;
    }
    const uint8_t ep_num = (uint8_t)(ep_addr & 0x0Fu);
    const bool is_in = (ep_addr & 0x80u) != 0u;
    if (ep_num == 0u) {
        hw->tx_ep[0].active = true;
        hw->rx_ep[0].active = true;
        hw->tx_ep[0].max_packet = MTK_MUSB_EP0_MPS;
        hw->rx_ep[0].max_packet = MTK_MUSB_EP0_MPS;
        return true;
    }
    if (ep_num >= MTK_MUSB_MAX_EP_NUM || max_packet == 0u) {
        return false;
    }

    const uint32_t base = MTK_MUSB_EP_FLAT_BASE(ep_num);
    MtkMusbEpState *ep = is_in ? &hw->tx_ep[ep_num] : &hw->rx_ep[ep_num];
    if (ep->fifo_bytes > 0u && max_packet > ep->fifo_bytes) {
        return false;
    }

    ep->active = true;
    ep->stalled = false;
    ep->ep_type = (uint8_t)(ep_type & 0x03u);
    ep->max_packet = max_packet;
    ep->interval = interval;

    if (is_in) {
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXMAXP, max_packet);
        uint16_t csr = (uint16_t)(MTK_MUSB_TXCSR_MODE | MTK_MUSB_TXCSR_CLRDATATOG);
        if (ep->ep_type == MTK_USB_EP_TYPE_ISOC) {
            csr = (uint16_t)(csr | MTK_MUSB_TXCSR_P_ISO);
        }
        if (ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR) & MTK_MUSB_TXCSR_FIFONOTEMPTY) {
            csr = (uint16_t)(csr | MTK_MUSB_TXCSR_FLUSHFIFO);
        }
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR, csr);
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRTX, (uint16_t)(1u << ep_num));
        hw->intrtxe = (uint16_t)(hw->intrtxe | (1u << ep_num));
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRTXE, hw->intrtxe);
    } else {
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXMAXP, max_packet);
        uint16_t csr = MTK_MUSB_RXCSR_CLRDATATOG;
        if (ep->ep_type == MTK_USB_EP_TYPE_ISOC) {
            csr = (uint16_t)(csr | MTK_MUSB_RXCSR_P_ISO);
        }
        if (ep->ep_type == MTK_USB_EP_TYPE_INTERRUPT) {
            csr = (uint16_t)(csr | MTK_MUSB_RXCSR_DISNYET);
        }
        if (ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR) & MTK_MUSB_RXCSR_RXPKTRDY) {
            csr = (uint16_t)(csr | MTK_MUSB_RXCSR_FLUSHFIFO);
        }
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR, csr);
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRRX, (uint16_t)(1u << ep_num));
        hw->intrrxe = (uint16_t)(hw->intrrxe | (1u << ep_num));
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRRXE, hw->intrrxe);
    }
    return true;
}

static inline void mtk_musb_abort_ep(const MtkMusbOps *ops, MtkMusbHw *hw, uint8_t ep_addr,
                                     const MtkMusbCallbacks *cb) {
    if (!ops || !hw || !hw->initialized) {
        return;
    }
    const uint8_t ep_num = (uint8_t)(ep_addr & 0x0Fu);
    const bool is_in = (ep_addr & 0x80u) != 0u;
    if (ep_num >= MTK_MUSB_MAX_EP_NUM) {
        return;
    }
    if (ep_num == 0u) {
        const uint32_t base = MTK_MUSB_EP_FLAT_BASE(0u);
        const uint16_t csr0 = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0);
        if (csr0 & (MTK_MUSB_CSR0_TXPKTRDY | MTK_MUSB_CSR0_RXPKTRDY)) {
            ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0, MTK_MUSB_CSR0_FLUSHFIFO);
        }
        hw->ep0_stage = MTK_EP0_IDLE;
        if (hw->ep0_xfer.active) {
            void *cookie = hw->ep0_xfer.cookie;
            const uint32_t actual = hw->ep0_xfer.actual;
            const uint8_t addr = hw->ep0_xfer.is_in ? 0x80u : 0x00u;
            hw->ep0_xfer.active = false;
            hw->ep0_xfer.cookie = NULL;
            if (cb && cb->on_xfer_complete) {
                cb->on_xfer_complete(cb->ctx, addr, cookie, MTK_USB_STATUS_ABORTED, actual);
            }
        }
        return;
    }

    const uint32_t base = MTK_MUSB_EP_FLAT_BASE(ep_num);
    if (is_in) {
        const uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR);
        if (csr & MTK_MUSB_TXCSR_FIFONOTEMPTY) {
            ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR,
                         (uint16_t)((csr & ~MTK_MUSB_TXCSR_P_WZC_BITS) | MTK_MUSB_TXCSR_FLUSHFIFO));
        }
        if (hw->tx_xfer[ep_num].active) {
            void *cookie = hw->tx_xfer[ep_num].cookie;
            const uint32_t actual = hw->tx_xfer[ep_num].actual;
            hw->tx_xfer[ep_num].active = false;
            hw->tx_xfer[ep_num].cookie = NULL;
            if (cb && cb->on_xfer_complete) {
                cb->on_xfer_complete(cb->ctx, (uint8_t)(0x80u | ep_num), cookie,
                                     MTK_USB_STATUS_ABORTED, actual);
            }
        }
    } else {
        const uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR);
        if (csr & MTK_MUSB_RXCSR_RXPKTRDY) {
            ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR,
                         (uint16_t)((csr & ~MTK_MUSB_RXCSR_P_WZC_BITS) | MTK_MUSB_RXCSR_FLUSHFIFO));
        }
        if (hw->rx_xfer[ep_num].active) {
            void *cookie = hw->rx_xfer[ep_num].cookie;
            const uint32_t actual = hw->rx_xfer[ep_num].actual;
            hw->rx_xfer[ep_num].active = false;
            hw->rx_xfer[ep_num].cookie = NULL;
            if (cb && cb->on_xfer_complete) {
                cb->on_xfer_complete(cb->ctx, ep_num, cookie, MTK_USB_STATUS_ABORTED, actual);
            }
        }
    }
}

static inline void mtk_musb_deactivate_ep(const MtkMusbOps *ops, MtkMusbHw *hw,
                                          uint8_t ep_addr, const MtkMusbCallbacks *cb) {
    if (!ops || !hw || !hw->initialized) {
        return;
    }
    const uint8_t ep_num = (uint8_t)(ep_addr & 0x0Fu);
    const bool is_in = (ep_addr & 0x80u) != 0u;
    if (ep_num == 0u || ep_num >= MTK_MUSB_MAX_EP_NUM) {
        return;
    }
    mtk_musb_abort_ep(ops, hw, ep_addr, cb);
    if (is_in) {
        hw->intrtxe = (uint16_t)(hw->intrtxe & ~(1u << ep_num));
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRTXE, hw->intrtxe);
        hw->tx_ep[ep_num].active = false;
        hw->tx_ep[ep_num].stalled = false;
    } else {
        hw->intrrxe = (uint16_t)(hw->intrrxe & ~(1u << ep_num));
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRRXE, hw->intrrxe);
        hw->rx_ep[ep_num].active = false;
        hw->rx_ep[ep_num].stalled = false;
    }
}

static inline bool mtk_musb_stall_ep(const MtkMusbOps *ops, MtkMusbHw *hw,
                                     uint8_t ep_addr, bool stall) {
    if (!ops || !hw || !hw->initialized) {
        return false;
    }
    const uint8_t ep_num = (uint8_t)(ep_addr & 0x0Fu);
    const bool is_in = (ep_addr & 0x80u) != 0u;
    if (ep_num >= MTK_MUSB_MAX_EP_NUM) {
        return false;
    }
    const uint32_t base = MTK_MUSB_EP_FLAT_BASE(ep_num);
    if (ep_num == 0u) {
        if (stall) {
            const uint16_t csr0 = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0);
            uint16_t next = (uint16_t)(MTK_MUSB_CSR0_P_SENDSTALL);
            if (csr0 & MTK_MUSB_CSR0_RXPKTRDY) {
                next = (uint16_t)(next | MTK_MUSB_CSR0_P_SVDRXPKTRDY);
            }
            ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0, next);
            hw->ep0_stage = MTK_EP0_IDLE;
        }
        hw->tx_ep[0].stalled = stall;
        hw->rx_ep[0].stalled = stall;
        return true;
    }
    if (is_in) {
        uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR);
        csr = (uint16_t)(csr & ~MTK_MUSB_TXCSR_P_WZC_BITS);
        if (stall) {
            csr = (uint16_t)(csr | MTK_MUSB_TXCSR_P_SENDSTALL);
        } else {
            csr = (uint16_t)((csr & ~MTK_MUSB_TXCSR_P_SENDSTALL) | MTK_MUSB_TXCSR_CLRDATATOG);
        }
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR, csr);
        hw->tx_ep[ep_num].stalled = stall;
    } else {
        uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR);
        csr = (uint16_t)(csr & ~MTK_MUSB_RXCSR_P_WZC_BITS);
        if (stall) {
            csr = (uint16_t)(csr | MTK_MUSB_RXCSR_P_SENDSTALL);
        } else {
            csr = (uint16_t)((csr & ~MTK_MUSB_RXCSR_P_SENDSTALL) | MTK_MUSB_RXCSR_CLRDATATOG);
        }
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR, csr);
        hw->rx_ep[ep_num].stalled = stall;
    }
    return true;
}

static inline bool mtk_musb_is_ep_stalled(const MtkMusbHw *hw, uint8_t ep_addr) {
    if (!hw || !hw->initialized) {
        return false;
    }
    const uint8_t ep_num = (uint8_t)(ep_addr & 0x0Fu);
    const bool is_in = (ep_addr & 0x80u) != 0u;
    if (ep_num >= MTK_MUSB_MAX_EP_NUM) {
        return false;
    }
    return is_in ? hw->tx_ep[ep_num].stalled : hw->rx_ep[ep_num].stalled;
}

static inline bool mtk_musb_reset_data_toggle(const MtkMusbOps *ops, MtkMusbHw *hw,
                                              uint8_t ep_addr) {
    if (!ops || !hw || !hw->initialized) {
        return false;
    }
    const uint8_t ep_num = (uint8_t)(ep_addr & 0x0Fu);
    const bool is_in = (ep_addr & 0x80u) != 0u;
    if (ep_num == 0u || ep_num >= MTK_MUSB_MAX_EP_NUM) {
        return ep_num == 0u;
    }
    const uint32_t base = MTK_MUSB_EP_FLAT_BASE(ep_num);
    if (is_in) {
        uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR);
        csr = (uint16_t)((csr & ~MTK_MUSB_TXCSR_P_WZC_BITS) | MTK_MUSB_TXCSR_CLRDATATOG);
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR, csr);
    } else {
        uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR);
        csr = (uint16_t)((csr & ~MTK_MUSB_RXCSR_P_WZC_BITS) | MTK_MUSB_RXCSR_CLRDATATOG);
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR, csr);
    }
    return true;
}

static inline bool mtk_musb_set_test_mode(const MtkMusbOps *ops, MtkMusbHw *hw, uint8_t selector) {
    if (!ops || !hw || !hw->initialized) {
        return false;
    }
    uint8_t reg = 0u;
    switch (selector) {
    case 0u:                    reg = 0x00u; break;
    case MTK_USB_TEST_J:        reg = 0x02u; break;
    case MTK_USB_TEST_K:        reg = 0x04u; break;
    case MTK_USB_TEST_SE0_NAK:  reg = 0x01u; break;
    case MTK_USB_TEST_PACKET:   reg = 0x08u; break;
    case MTK_USB_TEST_FORCE_ENABLE: reg = 0x10u; break;
    default: return false;
    }
    ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_TESTMODE, reg);
    return true;
}

/* ---- Transfer Submission & Packet Pumping ---- */
static inline void mtk_musb_ep0_pump_tx(const MtkMusbOps *ops, MtkMusbHw *hw) {
    MtkMusbXfer *x = &hw->ep0_xfer;
    if (!x->active || !x->is_in) {
        return;
    }
    const uint32_t base = MTK_MUSB_EP_FLAT_BASE(0u);
    const uint32_t rem = (x->length > x->actual) ? (x->length - x->actual) : 0u;
    const uint32_t chunk = (rem > MTK_MUSB_EP0_MPS) ? MTK_MUSB_EP0_MPS : rem;
    if (chunk > 0u && x->buf) {
        mtk_musb_write_fifo(ops, 0u, x->buf + x->actual, chunk);
        x->actual += chunk;
    }
    uint16_t csr0 = MTK_MUSB_CSR0_TXPKTRDY;
    if (chunk < MTK_MUSB_EP0_MPS || (x->actual == x->length && !x->zlp_needed)) {
        csr0 = (uint16_t)(csr0 | MTK_MUSB_CSR0_P_DATAEND);
        hw->ep0_stage = MTK_EP0_STATUS_OUT;
    } else {
        hw->ep0_stage = MTK_EP0_DATA_IN;
    }
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0, csr0);
}

static inline void mtk_musb_ep_pump_tx(const MtkMusbOps *ops, MtkMusbHw *hw, uint8_t ep_num) {
    MtkMusbXfer *x = &hw->tx_xfer[ep_num];
    if (!x->active || !x->is_in) {
        return;
    }
    const uint32_t base = MTK_MUSB_EP_FLAT_BASE(ep_num);
    const uint16_t mps = hw->tx_ep[ep_num].max_packet ? hw->tx_ep[ep_num].max_packet : 512u;
    const uint32_t rem = (x->length > x->actual) ? (x->length - x->actual) : 0u;
    const uint32_t chunk = (rem > (uint32_t)mps) ? (uint32_t)mps : rem;
    if (chunk > 0u && x->buf) {
        mtk_musb_write_fifo(ops, ep_num, x->buf + x->actual, chunk);
        x->actual += chunk;
    } else if (rem == 0u && x->zlp_needed) {
        x->zlp_needed = false;
    }
    uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR);
    csr = (uint16_t)((csr & ~MTK_MUSB_TXCSR_P_WZC_BITS) | MTK_MUSB_TXCSR_TXPKTRDY);
    ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR, csr);
}

static inline bool mtk_musb_ep_drain_rx(const MtkMusbOps *ops, MtkMusbHw *hw, uint8_t ep_num,
                                        const MtkMusbCallbacks *cb) {
    MtkMusbXfer *x = &hw->rx_xfer[ep_num];
    if (!x->active || x->is_in) {
        return false;
    }
    const uint32_t base = MTK_MUSB_EP_FLAT_BASE(ep_num);
    const uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR);
    if ((csr & MTK_MUSB_RXCSR_RXPKTRDY) == 0u) {
        return false;
    }
    const uint16_t mps = hw->rx_ep[ep_num].max_packet ? hw->rx_ep[ep_num].max_packet : 512u;
    const uint16_t count = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCOUNT);
    const uint32_t space = (x->length > x->actual) ? (x->length - x->actual) : 0u;
    const uint32_t to_read = ((uint32_t)count <= space) ? (uint32_t)count : space;
    int32_t status = ((uint32_t)count > space) ? MTK_USB_STATUS_OVERFLOW : MTK_USB_STATUS_OK;

    if (to_read > 0u && x->buf) {
        mtk_musb_read_fifo(ops, ep_num, x->buf + x->actual, to_read);
        x->actual += to_read;
    }
    /* On overflow, flush unread FIFO tail so it cannot corrupt the next packet;
     * otherwise clear RXPKTRDY (preserving WZC bits). */
    if (status == MTK_USB_STATUS_OVERFLOW) {
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR,
                     (uint16_t)((csr & ~(MTK_MUSB_RXCSR_P_SENTSTALL | MTK_MUSB_RXCSR_P_OVERRUN)) |
                                MTK_MUSB_RXCSR_FLUSHFIFO));
    } else {
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR,
                     (uint16_t)(csr & ~(MTK_MUSB_RXCSR_RXPKTRDY | MTK_MUSB_RXCSR_P_SENTSTALL |
                                        MTK_MUSB_RXCSR_P_OVERRUN)));
    }

    if (count < mps || x->actual >= x->length || status != MTK_USB_STATUS_OK) {
        void *cookie = x->cookie;
        const uint32_t actual = x->actual;
        x->active = false;
        x->cookie = NULL;
        hw->rx_done_count += 1u;
        if (cb && cb->on_xfer_complete) {
            cb->on_xfer_complete(cb->ctx, ep_num, cookie, status, actual);
        }
        return true;
    }
    return false;
}

static inline bool mtk_musb_submit_io(const MtkMusbOps *ops, MtkMusbHw *hw,
                                      uint8_t ep_addr, uint8_t *buf, uint32_t length,
                                      bool zlp, void *cookie, const MtkMusbCallbacks *cb) {
    if (!ops || !hw || !hw->initialized || !hw->on_bus) {
        return false;
    }
    const uint8_t ep_num = (uint8_t)(ep_addr & 0x0Fu);
    const bool is_in = (ep_addr & 0x80u) != 0u;
    if (ep_num >= MTK_MUSB_MAX_EP_NUM) {
        return false;
    }
    if (ep_num == 0u) {
        if (hw->ep0_xfer.active) {
            return false;
        }
        hw->ep0_xfer.active = true;
        hw->ep0_xfer.is_in = is_in;
        hw->ep0_xfer.zlp_needed = zlp;
        hw->ep0_xfer.ep_num = 0u;
        hw->ep0_xfer.buf = buf;
        hw->ep0_xfer.length = length;
        hw->ep0_xfer.actual = 0u;
        hw->ep0_xfer.cookie = cookie;

        if (is_in) {
            if (length == 0u) {
                /* Zero-length status IN:
                 *  - From MTK_EP0_SETUP (no-data control): write SVDRXPKTRDY | DATAEND.
                 *  - From MTK_EP0_DATA_OUT_DONE (after OUT data): SVDRXPKTRDY was already
                 *    written when draining the last OUT packet, so write ONLY DATAEND to
                 *    avoid clobbering any subsequent SETUP packet. */
                const uint32_t base = MTK_MUSB_EP_FLAT_BASE(0u);
                const uint16_t csr0_val =
                    (hw->ep0_stage == MTK_EP0_DATA_OUT_DONE)
                        ? MTK_MUSB_CSR0_P_DATAEND
                        : (uint16_t)(MTK_MUSB_CSR0_P_SVDRXPKTRDY | MTK_MUSB_CSR0_P_DATAEND);
                hw->ep0_stage = MTK_EP0_STATUS_IN;
                ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0, csr0_val);
            } else {
                mtk_musb_ep0_pump_tx(ops, hw);
            }
        } else {
            /* Control OUT data or status OUT: arm RX stage */
            hw->ep0_stage = (length == 0u) ? MTK_EP0_STATUS_OUT : MTK_EP0_DATA_OUT;
            if (length == 0u) {
                /* Status OUT after Control IN is handled automatically by hardware on DATAEND. */
                void *done_cookie = hw->ep0_xfer.cookie;
                hw->ep0_xfer.active = false;
                hw->ep0_xfer.cookie = NULL;
                hw->ep0_stage = MTK_EP0_IDLE;
                if (cb && cb->on_xfer_complete) {
                    cb->on_xfer_complete(cb->ctx, 0x00u, done_cookie, MTK_USB_STATUS_OK, 0u);
                }
            }
        }
        return true;
    }

    if (is_in) {
        if (!hw->tx_ep[ep_num].active || hw->tx_xfer[ep_num].active) {
            return false;
        }
        const uint16_t mps = hw->tx_ep[ep_num].max_packet ? hw->tx_ep[ep_num].max_packet : 512u;
        MtkMusbXfer *x = &hw->tx_xfer[ep_num];
        x->active = true;
        x->is_in = true;
        x->zlp_needed = zlp && (length > 0u) && ((length % (uint32_t)mps) == 0u);
        x->ep_num = ep_num;
        x->buf = buf;
        x->length = length;
        x->actual = 0u;
        x->cookie = cookie;
        mtk_musb_ep_pump_tx(ops, hw, ep_num);
        return true;
    } else {
        if (!hw->rx_ep[ep_num].active || hw->rx_xfer[ep_num].active) {
            return false;
        }
        MtkMusbXfer *x = &hw->rx_xfer[ep_num];
        x->active = true;
        x->is_in = false;
        x->zlp_needed = false;
        x->ep_num = ep_num;
        x->buf = buf;
        x->length = length;
        x->actual = 0u;
        x->cookie = cookie;
        /* Drain immediately if a packet is already waiting in the RX FIFO. */
        (void)mtk_musb_ep_drain_rx(ops, hw, ep_num, cb);
        return true;
    }
}

/* ---- Interrupt Service Routine (GIC SPI 128 or Workloop Poll) ---- */
static inline void mtk_musb_handle_ep0_irq(const MtkMusbOps *ops, MtkMusbHw *hw,
                                           const MtkMusbCallbacks *cb) {
    const uint32_t base = MTK_MUSB_EP_FLAT_BASE(0u);
    uint16_t csr0 = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0);

    if (csr0 & MTK_MUSB_CSR0_P_SENTSTALL) {
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0,
                     (uint16_t)(csr0 & ~MTK_MUSB_CSR0_P_SENTSTALL));
        hw->tx_ep[0].stalled = false;
        hw->rx_ep[0].stalled = false;
        hw->ep0_stage = MTK_EP0_IDLE;
        csr0 = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0);
    }

    if (csr0 & MTK_MUSB_CSR0_P_SETUPEND) {
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0, MTK_MUSB_CSR0_P_SVDSETUPEND);
        hw->ep0_stage = MTK_EP0_IDLE;
        if (hw->ep0_xfer.active) {
            void *cookie = hw->ep0_xfer.cookie;
            const uint32_t actual = hw->ep0_xfer.actual;
            const uint8_t addr = hw->ep0_xfer.is_in ? 0x80u : 0x00u;
            hw->ep0_xfer.active = false;
            hw->ep0_xfer.cookie = NULL;
            if (cb && cb->on_xfer_complete) {
                cb->on_xfer_complete(cb->ctx, addr, cookie, MTK_USB_STATUS_ABORTED, actual);
            }
        }
        csr0 = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0);
    }

    /* Post-status completion of EP0 IN or ZLP Status IN */
    if (hw->ep0_stage == MTK_EP0_STATUS_IN) {
        if (hw->pending_addr_valid) {
            mtk_musb_set_address_post_status(ops, hw, hw->pending_addr);
        }
        hw->ep0_stage = MTK_EP0_IDLE;
        if (hw->ep0_xfer.active) {
            void *cookie = hw->ep0_xfer.cookie;
            const uint32_t actual = hw->ep0_xfer.actual;
            hw->ep0_xfer.active = false;
            hw->ep0_xfer.cookie = NULL;
            hw->tx_done_count += 1u;
            if (cb && cb->on_xfer_complete) {
                cb->on_xfer_complete(cb->ctx, 0x80u, cookie, MTK_USB_STATUS_OK, actual);
            }
        }
    } else if (hw->ep0_stage == MTK_EP0_DATA_IN && hw->ep0_xfer.active &&
               (csr0 & MTK_MUSB_CSR0_TXPKTRDY) == 0u) {
        mtk_musb_ep0_pump_tx(ops, hw);
    } else if (hw->ep0_stage == MTK_EP0_STATUS_OUT && hw->ep0_xfer.active &&
               (csr0 & MTK_MUSB_CSR0_TXPKTRDY) == 0u) {
        void *cookie = hw->ep0_xfer.cookie;
        const uint32_t actual = hw->ep0_xfer.actual;
        hw->ep0_xfer.active = false;
        hw->ep0_xfer.cookie = NULL;
        hw->ep0_stage = MTK_EP0_IDLE;
        hw->tx_done_count += 1u;
        if (cb && cb->on_xfer_complete) {
            cb->on_xfer_complete(cb->ctx, 0x80u, cookie, MTK_USB_STATUS_OK, actual);
        }
    }

    /* Incoming packet on EP0 (either Control OUT data or new 8-byte SETUP packet) */
    if (csr0 & MTK_MUSB_CSR0_RXPKTRDY) {
        const uint16_t count = (uint16_t)(ops->read16(ops->ctx, MTK_USB_REG_MUSB,
                                                      base + MTK_MUSB_COUNT0) & 0x7Fu);
        if (hw->ep0_stage == MTK_EP0_DATA_OUT) {
            uint8_t tmp[MTK_MUSB_EP0_MPS];
            const uint32_t n = (count > MTK_MUSB_EP0_MPS) ? MTK_MUSB_EP0_MPS : (uint32_t)count;
            if (n > 0u) {
                mtk_musb_read_fifo(ops, 0u, tmp, n);
            }
            if (hw->ep0_xfer.active && !hw->ep0_xfer.is_in) {
                const uint32_t space = (hw->ep0_xfer.length > hw->ep0_xfer.actual)
                                           ? (hw->ep0_xfer.length - hw->ep0_xfer.actual)
                                           : 0u;
                const uint32_t copy_n = (n <= space) ? n : space;
                for (uint32_t i = 0u; i < copy_n; ++i) {
                    hw->ep0_xfer.buf[hw->ep0_xfer.actual + i] = tmp[i];
                }
                hw->ep0_xfer.actual += copy_n;
                const bool done = (n < MTK_MUSB_EP0_MPS) || (hw->ep0_xfer.actual >= hw->ep0_xfer.length);
                /* Acknowledge OUT data with SVDRXPKTRDY only; defer DATAEND until
                 * IOUSBDeviceController submits Status IN (ep=0x80, len=0) or STALLs. */
                if (done) {
                    hw->ep0_stage = MTK_EP0_DATA_OUT_DONE;
                }
                ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0,
                             MTK_MUSB_CSR0_P_SVDRXPKTRDY);
                if (done) {
                    void *cookie = hw->ep0_xfer.cookie;
                    const uint32_t actual = hw->ep0_xfer.actual;
                    hw->ep0_xfer.active = false;
                    hw->ep0_xfer.cookie = NULL;
                    hw->rx_done_count += 1u;
                    if (cb && cb->on_xfer_complete) {
                        cb->on_xfer_complete(cb->ctx, 0x00u, cookie, MTK_USB_STATUS_OK, actual);
                    }
                }
            } else {
                ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0,
                             MTK_MUSB_CSR0_P_SVDRXPKTRDY);
                if (cb && cb->on_ep0_out_data) {
                    cb->on_ep0_out_data(cb->ctx, tmp, n);
                }
            }
        } else if (count == 8u) {
            uint8_t setup[8];
            mtk_musb_read_fifo(ops, 0u, setup, 8u);
            const uint16_t wLength = (uint16_t)((uint16_t)setup[6] | ((uint16_t)setup[7] << 8));
            const bool dev_to_host = (setup[0] & 0x80u) != 0u;
            if (wLength > 0u) {
                /* Ack SETUP immediately when a data phase follows. */
                ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0,
                             MTK_MUSB_CSR0_P_SVDRXPKTRDY);
                hw->ep0_stage = dev_to_host ? MTK_EP0_DATA_IN : MTK_EP0_DATA_OUT;
            } else {
                hw->ep0_stage = MTK_EP0_SETUP;
            }
            hw->setup_count += 1u;
            if (cb && cb->on_setup) {
                cb->on_setup(cb->ctx, setup);
            }
        } else {
            /* Unexpected short packet on idle EP0: drain & acknowledge. */
            uint8_t discard[MTK_MUSB_EP0_MPS];
            const uint32_t n = (count > MTK_MUSB_EP0_MPS) ? MTK_MUSB_EP0_MPS : (uint32_t)count;
            if (n > 0u) {
                mtk_musb_read_fifo(ops, 0u, discard, n);
            }
            ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_CSR0,
                         MTK_MUSB_CSR0_P_SVDRXPKTRDY);
        }
    }
}

static inline bool mtk_musb_handle_irq(const MtkMusbOps *ops, MtkMusbHw *hw,
                                       const MtkMusbCallbacks *cb) {
    if (!ops || !hw || !hw->initialized) {
        return false;
    }
    const uint32_t l1 = mtk_musb_rd32(ops, MTK_USB_REG_MUSB, MTK_MUSB_L1INTS) &
                        mtk_musb_rd32(ops, MTK_USB_REG_MUSB, MTK_MUSB_L1INTM);
    if ((l1 & MTK_MUSB_L1_PERIPH_MASK) == 0u) {
        return false;
    }

    /* MediaTek W1C: read then write back to clear. */
    const uint8_t int_usb = ops->read8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRUSB);
    if (int_usb) {
        ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRUSB, int_usb);
    }
    const uint16_t int_tx = ops->read16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRTX);
    if (int_tx) {
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRTX, int_tx);
    }
    const uint16_t int_rx = ops->read16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRRX);
    if (int_rx) {
        ops->write16(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_INTRRX, int_rx);
    }

    if (!int_usb && !int_tx && !int_rx) {
        return false;
    }
    hw->irq_count += 1u;

    if (int_usb & MTK_MUSB_INTR_RESET) {
        /* FADDR must be reset to 0 on bus reset (mediatek.c:231). */
        ops->write8(ops->ctx, MTK_USB_REG_MUSB, MTK_MUSB_FADDR, 0u);
        hw->current_addr = 0u;
        hw->pending_addr = 0u;
        hw->pending_addr_valid = false;
        hw->suspended = false;
        hw->ep0_stage = MTK_EP0_IDLE;
        hw->reset_count += 1u;

        /* Abort all in-flight transfers on reset. */
        mtk_musb_abort_ep(ops, hw, 0x00u, cb);
        for (uint8_t ep = 1u; ep < MTK_MUSB_MAX_EP_NUM; ++ep) {
            mtk_musb_abort_ep(ops, hw, (uint8_t)(0x80u | ep), cb);
            mtk_musb_abort_ep(ops, hw, ep, cb);
        }

        const int32_t speed = mtk_musb_get_speed(ops, hw);
        hw->high_speed = (speed == MTK_USB_SPEED_HIGH);
        if (cb && cb->on_reset) {
            cb->on_reset(cb->ctx, speed);
        }
    }

    if (int_usb & MTK_MUSB_INTR_RESUME) {
        hw->suspended = false;
        if (cb && cb->on_resume) {
            cb->on_resume(cb->ctx);
        }
    }

    if (int_usb & MTK_MUSB_INTR_SUSPEND) {
        hw->suspended = true;
        if (cb && cb->on_suspend) {
            cb->on_suspend(cb->ctx);
        }
    }

    if (int_usb & MTK_MUSB_INTR_DISCONNECT) {
        hw->high_speed = false;
        if (cb && cb->on_disconnect) {
            cb->on_disconnect(cb->ctx);
        }
    }

    if (int_tx & 0x0001u) {
        mtk_musb_handle_ep0_irq(ops, hw, cb);
    }

    for (uint8_t ep = 1u; ep < MTK_MUSB_MAX_EP_NUM; ++ep) {
        if ((int_tx & (uint16_t)(1u << ep)) != 0u) {
            const uint32_t base = MTK_MUSB_EP_FLAT_BASE(ep);
            const uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR);
            if (csr & MTK_MUSB_TXCSR_P_SENTSTALL) {
                ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_TXCSR,
                             (uint16_t)(csr & ~MTK_MUSB_TXCSR_P_SENTSTALL));
            }
            MtkMusbXfer *x = &hw->tx_xfer[ep];
            if (x->active && x->is_in && (csr & MTK_MUSB_TXCSR_TXPKTRDY) == 0u) {
                if (x->actual < x->length || x->zlp_needed) {
                    mtk_musb_ep_pump_tx(ops, hw, ep);
                } else {
                    void *cookie = x->cookie;
                    const uint32_t actual = x->actual;
                    x->active = false;
                    x->cookie = NULL;
                    hw->tx_done_count += 1u;
                    if (cb && cb->on_xfer_complete) {
                        cb->on_xfer_complete(cb->ctx, (uint8_t)(0x80u | ep), cookie,
                                             MTK_USB_STATUS_OK, actual);
                    }
                }
            }
        }
    }

    for (uint8_t ep = 1u; ep < MTK_MUSB_MAX_EP_NUM; ++ep) {
        if ((int_rx & (uint16_t)(1u << ep)) != 0u) {
            const uint32_t base = MTK_MUSB_EP_FLAT_BASE(ep);
            const uint16_t csr = ops->read16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR);
            if (csr & MTK_MUSB_RXCSR_P_SENTSTALL) {
                ops->write16(ops->ctx, MTK_USB_REG_MUSB, base + MTK_MUSB_RXCSR,
                             (uint16_t)(csr & ~MTK_MUSB_RXCSR_P_SENTSTALL));
            }
            (void)mtk_musb_ep_drain_rx(ops, hw, ep, cb);
        }
    }

    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_MTK_USB_MUSB_HW_H */
