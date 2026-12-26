// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Comprehensive host ASan/UBSan test suite for MtkMusbHw.h (MT6789 MUSB + T-PHY v2):
//   1. QEMU dead-bus guard (0xFFFFFFFF -> 0 writes, clean false)
//   2. MT6789 clock ungate (USBPLL + CLK_TOP_USB_TOP_SEL + CLK_IFRAO_SSUSB)
//   3. T-PHY v2 init + CPDAY11 eye tuning (4/4/4/7) + cold-boot wake + mode DTM1 bitmasks
//   4. Dynamic FIFO layout non-overlap & 16 KiB RAM bounds across EP0 + EP1..7 TX/RX
//   5. Full USB 2.0 High-Speed enumeration sequence:
//        goOnBus(true) -> Reset -> HS detection -> GET_DESCRIPTOR (multi-packet 80 B IN)
//        -> SET_ADDRESS (pre-status latch + post-status FADDR commit!)
//        -> Bulk IN/OUT (1200 B multi-packet + exact-512B ZLP + short-packet RX)
//   6. Stall / IsStalled / ClearStall + ResetDataToggle + Abort + SoftDisconnect + TestMode

#include "../MtkMusbHw.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

struct FakeUsbHw {
    bool dead_bus = false;
    uint32_t write_count = 0u;
    uint64_t total_delay_us = 0u;

    uint32_t topckgen[0x400] = {};
    uint32_t infracfg[0x400] = {};
    uint32_t apmixed[0x400] = {};
    uint32_t tphy[0x400] = {};
    uint8_t  musb[0x1000] = {};

    // Per-EP simulated FIFOs (host-to-device RX queue & device-to-host TX capture)
    std::vector<uint8_t> rx_fifo[MTK_MUSB_MAX_EP_NUM];
    std::vector<uint8_t> tx_fifo[MTK_MUSB_MAX_EP_NUM];
    uint32_t tx_pkt_commits[MTK_MUSB_MAX_EP_NUM] = {};
    uint32_t ep0_dataend_count = 0u;
    uint32_t ep0_svdrxpktrdy_count = 0u;
    uint32_t rx_flush_count[MTK_MUSB_MAX_EP_NUM] = {};
    uint32_t swrst_count = 0u;

    // Indexed FIFO config capture
    uint8_t  txfifosz[MTK_MUSB_MAX_EP_NUM] = {};
    uint8_t  rxfifosz[MTK_MUSB_MAX_EP_NUM] = {};
    uint16_t txfifoadd[MTK_MUSB_MAX_EP_NUM] = {};
    uint16_t rxfifoadd[MTK_MUSB_MAX_EP_NUM] = {};

    void initRealisticReset() {
        dead_bus = false;
        write_count = 0u;
        total_delay_us = 0u;
        std::memset(topckgen, 0, sizeof(topckgen));
        std::memset(infracfg, 0, sizeof(infracfg));
        std::memset(apmixed, 0, sizeof(apmixed));
        std::memset(tphy, 0, sizeof(tphy));
        std::memset(musb, 0, sizeof(musb));
        for (unsigned i = 0u; i < MTK_MUSB_MAX_EP_NUM; ++i) {
            rx_fifo[i].clear();
            tx_fifo[i].clear();
            tx_pkt_commits[i] = 0u;
            txfifosz[i] = rxfifosz[i] = 0u;
            txfifoadd[i] = rxfifoadd[i] = 0u;
            rx_flush_count[i] = 0u;
        }
        ep0_dataend_count = 0u;
        ep0_svdrxpktrdy_count = 0u;
        swrst_count = 0u;
        // Start with clocks gated (USB_PDN=1, IFRAO_SSUSB=1, USBPLL off)
        topckgen[MTK_TOP_CLK_CFG_9 / 4u] = MTK_TOP_USB_PDN_BIT;
        infracfg[MTK_IFRAO_CG2_STA / 4u] = MTK_IFRAO_SSUSB_BIT;
        // Realistic MT6789 MUSB capabilities: 8 TX/RX EPs (7+7), ram_bits=11, dynfifo+softconn
        musb[MTK_MUSB_EPINFO] = 0x77u;
        musb[MTK_MUSB_RAMINFO] = 0x0Bu;
        musb[MTK_MUSB_EP_FLAT_BASE(0u) + MTK_MUSB_CONFIGDATA] = 0x06u;
        // Start T-PHY in cold-boot UART/BC11/suspend state
        tphy[MTK_U3P_U2PHYDTM0 / 4u] = MTK_P2C_FORCE_UART_EN | MTK_P2C_FORCE_SUSPENDM;
        tphy[MTK_U3P_U2PHYDTM1 / 4u] = MTK_P2C_RG_UART_EN;
        tphy[MTK_U3P_USBPHYACR6 / 4u] = MTK_PA6_RG_U2_BC11_SW_EN;
    }

    void updateL1() {
        uint32_t l1 = 0u;
        if (musb[MTK_MUSB_INTRUSB]) l1 |= MTK_MUSB_L1_USBCOM_INT;
        uint16_t itx = 0u, irx = 0u;
        std::memcpy(&itx, &musb[MTK_MUSB_INTRTX], 2u);
        std::memcpy(&irx, &musb[MTK_MUSB_INTRRX], 2u);
        if (itx) l1 |= MTK_MUSB_L1_TX_INT;
        if (irx) l1 |= MTK_MUSB_L1_RX_INT;
        std::memcpy(&musb[MTK_MUSB_L1INTS], &l1, 4u);
    }

    void injectReset(bool highSpeed) {
        if (highSpeed) {
            musb[MTK_MUSB_POWER] |= MTK_MUSB_POWER_HSMODE;
        } else {
            musb[MTK_MUSB_POWER] &= static_cast<uint8_t>(~MTK_MUSB_POWER_HSMODE);
        }
        musb[MTK_MUSB_INTRUSB] |= MTK_MUSB_INTR_RESET;
        updateL1();
    }

    void injectEp0Rx(const uint8_t *bytes, size_t len) {
        rx_fifo[0].assign(bytes, bytes + len);
        uint16_t csr0 = 0u;
        std::memcpy(&csr0, &musb[MTK_MUSB_EP_FLAT_BASE(0u) + MTK_MUSB_CSR0], 2u);
        csr0 |= MTK_MUSB_CSR0_RXPKTRDY;
        std::memcpy(&musb[MTK_MUSB_EP_FLAT_BASE(0u) + MTK_MUSB_CSR0], &csr0, 2u);
        uint16_t cnt = static_cast<uint16_t>(len);
        std::memcpy(&musb[MTK_MUSB_EP_FLAT_BASE(0u) + MTK_MUSB_COUNT0], &cnt, 2u);
        uint16_t itx = 0u;
        std::memcpy(&itx, &musb[MTK_MUSB_INTRTX], 2u);
        itx |= 0x0001u;
        std::memcpy(&musb[MTK_MUSB_INTRTX], &itx, 2u);
        updateL1();
    }

    void completeHostTxAck(uint8_t epNum) {
        const uint32_t base = MTK_MUSB_EP_FLAT_BASE(epNum);
        if (epNum == 0u) {
            uint16_t csr0 = 0u;
            std::memcpy(&csr0, &musb[base + MTK_MUSB_CSR0], 2u);
            csr0 &= static_cast<uint16_t>(~MTK_MUSB_CSR0_TXPKTRDY);
            std::memcpy(&musb[base + MTK_MUSB_CSR0], &csr0, 2u);
        } else {
            uint16_t csr = 0u;
            std::memcpy(&csr, &musb[base + MTK_MUSB_TXCSR], 2u);
            csr &= static_cast<uint16_t>(~MTK_MUSB_TXCSR_TXPKTRDY);
            std::memcpy(&musb[base + MTK_MUSB_TXCSR], &csr, 2u);
        }
        uint16_t itx = 0u;
        std::memcpy(&itx, &musb[MTK_MUSB_INTRTX], 2u);
        itx |= static_cast<uint16_t>(1u << epNum);
        std::memcpy(&musb[MTK_MUSB_INTRTX], &itx, 2u);
        updateL1();
    }

    void injectEpRxPacket(uint8_t epNum, const uint8_t *bytes, size_t len) {
        rx_fifo[epNum].assign(bytes, bytes + len);
        const uint32_t base = MTK_MUSB_EP_FLAT_BASE(epNum);
        uint16_t csr = 0u;
        std::memcpy(&csr, &musb[base + MTK_MUSB_RXCSR], 2u);
        csr |= MTK_MUSB_RXCSR_RXPKTRDY;
        std::memcpy(&musb[base + MTK_MUSB_RXCSR], &csr, 2u);
        uint16_t cnt = static_cast<uint16_t>(len);
        std::memcpy(&musb[base + MTK_MUSB_RXCOUNT], &cnt, 2u);
        uint16_t irx = 0u;
        std::memcpy(&irx, &musb[MTK_MUSB_INTRRX], 2u);
        irx |= static_cast<uint16_t>(1u << epNum);
        std::memcpy(&musb[MTK_MUSB_INTRRX], &irx, 2u);
        updateL1();
    }
};

uint8_t simRead8(void *ctx, uint32_t reg, uint32_t off) {
    auto *s = static_cast<FakeUsbHw *>(ctx);
    if (s->dead_bus) return 0xFFu;
    if (reg == MTK_USB_REG_MUSB) {
        if (off >= MTK_MUSB_FIFO(0u) && off < MTK_MUSB_FIFO(MTK_MUSB_MAX_EP_NUM)) {
            const uint8_t ep = static_cast<uint8_t>((off - 0x20u) / 4u);
            if (!s->rx_fifo[ep].empty()) {
                uint8_t v = s->rx_fifo[ep].front();
                s->rx_fifo[ep].erase(s->rx_fifo[ep].begin());
                return v;
            }
            return 0u;
        }
        return s->musb[off];
    }
    return 0u;
}

uint16_t simRead16(void *ctx, uint32_t reg, uint32_t off) {
    auto *s = static_cast<FakeUsbHw *>(ctx);
    if (s->dead_bus) return 0xFFFFu;
    if (reg == MTK_USB_REG_MUSB) {
        if (off >= MTK_MUSB_FIFO(0u) && off < MTK_MUSB_FIFO(MTK_MUSB_MAX_EP_NUM)) {
            uint16_t lo = simRead8(ctx, reg, off);
            uint16_t hi = simRead8(ctx, reg, off);
            return static_cast<uint16_t>(lo | (hi << 8));
        }
        uint16_t v = 0u;
        std::memcpy(&v, &s->musb[off], 2u);
        return v;
    }
    return 0u;
}

uint32_t simRead32(void *ctx, uint32_t reg, uint32_t off) {
    auto *s = static_cast<FakeUsbHw *>(ctx);
    if (s->dead_bus) return 0xFFFFFFFFu;
    switch (reg) {
    case MTK_USB_REG_TOPCKGEN:    return s->topckgen[off / 4u];
    case MTK_USB_REG_INFRACFG_AO: return s->infracfg[off / 4u];
    case MTK_USB_REG_APMIXEDSYS:  return s->apmixed[off / 4u];
    case MTK_USB_REG_TPHY:        return s->tphy[off / 4u];
    case MTK_USB_REG_MUSB: {
        if (off >= MTK_MUSB_FIFO(0u) && off < MTK_MUSB_FIFO(MTK_MUSB_MAX_EP_NUM)) {
            uint32_t b0 = simRead8(ctx, reg, off);
            uint32_t b1 = simRead8(ctx, reg, off);
            uint32_t b2 = simRead8(ctx, reg, off);
            uint32_t b3 = simRead8(ctx, reg, off);
            return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        }
        uint32_t v = 0u;
        std::memcpy(&v, &s->musb[off], 4u);
        return v;
    }
    default: return 0xFFFFFFFFu;
    }
}

void simWrite8(void *ctx, uint32_t reg, uint32_t off, uint8_t val) {
    auto *s = static_cast<FakeUsbHw *>(ctx);
    s->write_count++;
    if (reg != MTK_USB_REG_MUSB) return;
    if (off >= MTK_MUSB_FIFO(0u) && off < MTK_MUSB_FIFO(MTK_MUSB_MAX_EP_NUM)) {
        const uint8_t ep = static_cast<uint8_t>((off - 0x20u) / 4u);
        s->tx_fifo[ep].push_back(val);
        return;
    }
    if (off == MTK_MUSB_INTRUSB) {
        s->musb[off] &= static_cast<uint8_t>(~val); // MediaTek W1C
        s->updateL1();
        return;
    }
    if (off == MTK_MUSB_TXFIFOSZ) {
        s->txfifosz[s->musb[MTK_MUSB_INDEX] & 0x7u] = val;
    } else if (off == MTK_MUSB_RXFIFOSZ) {
        s->rxfifosz[s->musb[MTK_MUSB_INDEX] & 0x7u] = val;
    }
    s->musb[off] = val;
}

void simWrite16(void *ctx, uint32_t reg, uint32_t off, uint16_t val) {
    auto *s = static_cast<FakeUsbHw *>(ctx);
    s->write_count++;
    if (reg != MTK_USB_REG_MUSB) return;
    if (off >= MTK_MUSB_FIFO(0u) && off < MTK_MUSB_FIFO(MTK_MUSB_MAX_EP_NUM)) {
        const uint8_t ep = static_cast<uint8_t>((off - 0x20u) / 4u);
        s->tx_fifo[ep].push_back(static_cast<uint8_t>(val & 0xFFu));
        s->tx_fifo[ep].push_back(static_cast<uint8_t>((val >> 8) & 0xFFu));
        return;
    }
    if (off == MTK_MUSB_INTRTX || off == MTK_MUSB_INTRRX) {
        uint16_t cur = 0u;
        std::memcpy(&cur, &s->musb[off], 2u);
        cur &= static_cast<uint16_t>(~val); // MediaTek W1C
        std::memcpy(&s->musb[off], &cur, 2u);
        s->updateL1();
        return;
    }
    if (off == MTK_MUSB_TXFIFOADD) {
        s->txfifoadd[s->musb[MTK_MUSB_INDEX] & 0x7u] = val;
    } else if (off == MTK_MUSB_RXFIFOADD) {
        s->rxfifoadd[s->musb[MTK_MUSB_INDEX] & 0x7u] = val;
    } else if (off == MTK_MUSB_SWRST) {
        s->swrst_count++;
    } else if (off == MTK_MUSB_EP_FLAT_BASE(0u) + MTK_MUSB_CSR0) {
        uint16_t cur = 0u;
        std::memcpy(&cur, &s->musb[off], 2u);
        if (val & MTK_MUSB_CSR0_P_SVDRXPKTRDY) {
            cur &= static_cast<uint16_t>(~MTK_MUSB_CSR0_RXPKTRDY);
            s->ep0_svdrxpktrdy_count++;
        }
        if (val & MTK_MUSB_CSR0_TXPKTRDY) {
            cur |= MTK_MUSB_CSR0_TXPKTRDY;
            s->tx_pkt_commits[0]++;
        }
        if (val & MTK_MUSB_CSR0_P_DATAEND) {
            s->ep0_dataend_count++;
        }
        if (val & MTK_MUSB_CSR0_P_SENDSTALL) {
            cur |= MTK_MUSB_CSR0_P_SENDSTALL;
        }
        std::memcpy(&s->musb[off], &cur, 2u);
        return;
    } else if (off >= 0x110u && off < 0x180u) {
        const uint8_t ep = static_cast<uint8_t>((off - 0x100u) / 0x10u);
        const uint32_t sub = (off - 0x100u) % 0x10u;
        if (sub == MTK_MUSB_TXCSR && (val & MTK_MUSB_TXCSR_TXPKTRDY)) {
            s->tx_pkt_commits[ep]++;
        }
        if (sub == MTK_MUSB_RXCSR && (val & MTK_MUSB_RXCSR_FLUSHFIFO)) {
            s->rx_flush_count[ep]++;
            s->rx_fifo[ep].clear();
            val &= static_cast<uint16_t>(~(MTK_MUSB_RXCSR_RXPKTRDY | MTK_MUSB_RXCSR_FLUSHFIFO));
        }
    }
    std::memcpy(&s->musb[off], &val, 2u);
}

void simWrite32(void *ctx, uint32_t reg, uint32_t off, uint32_t val) {
    auto *s = static_cast<FakeUsbHw *>(ctx);
    s->write_count++;
    switch (reg) {
    case MTK_USB_REG_TOPCKGEN:
        if (off == MTK_TOP_CLK_CFG_9_CLR) {
            s->topckgen[MTK_TOP_CLK_CFG_9 / 4u] &= ~val;
        } else if (off == MTK_TOP_CLK_CFG_9_SET) {
            s->topckgen[MTK_TOP_CLK_CFG_9 / 4u] |= val;
        } else {
            s->topckgen[off / 4u] = val;
        }
        break;
    case MTK_USB_REG_INFRACFG_AO:
        if (off == MTK_IFRAO_CG2_CLR) {
            s->infracfg[MTK_IFRAO_CG2_STA / 4u] &= ~val;
        } else if (off == MTK_IFRAO_CG2_SET) {
            s->infracfg[MTK_IFRAO_CG2_STA / 4u] |= val;
        } else {
            s->infracfg[off / 4u] = val;
        }
        break;
    case MTK_USB_REG_APMIXEDSYS:
        s->apmixed[off / 4u] = val;
        break;
    case MTK_USB_REG_TPHY:
        s->tphy[off / 4u] = val;
        break;
    case MTK_USB_REG_MUSB:
        if (off >= MTK_MUSB_FIFO(0u) && off < MTK_MUSB_FIFO(MTK_MUSB_MAX_EP_NUM)) {
            const uint8_t ep = static_cast<uint8_t>((off - 0x20u) / 4u);
            s->tx_fifo[ep].push_back(static_cast<uint8_t>(val & 0xFFu));
            s->tx_fifo[ep].push_back(static_cast<uint8_t>((val >> 8) & 0xFFu));
            s->tx_fifo[ep].push_back(static_cast<uint8_t>((val >> 16) & 0xFFu));
            s->tx_fifo[ep].push_back(static_cast<uint8_t>((val >> 24) & 0xFFu));
            return;
        }
        std::memcpy(&s->musb[off], &val, 4u);
        break;
    default:
        break;
    }
}

void simDelayUs(void *ctx, uint32_t us) {
    static_cast<FakeUsbHw *>(ctx)->total_delay_us += us;
}

struct EventLog {
    int32_t last_speed = MTK_USB_SPEED_NONE;
    uint32_t resets = 0u;
    uint32_t setups = 0u;
    uint8_t last_setup[8] = {};
    uint32_t completions = 0u;
    uint8_t last_ep = 0u;
    int32_t last_status = 0;
    uint32_t last_actual = 0u;
    void *last_cookie = nullptr;
};

MtkMusbOps makeOps(FakeUsbHw *sim) {
    return MtkMusbOps{ sim, &simRead8, &simRead16, &simRead32,
                       &simWrite8, &simWrite16, &simWrite32, &simDelayUs };
}

MtkMusbCallbacks makeCb(EventLog *log) {
    MtkMusbCallbacks cb = {};
    cb.ctx = log;
    cb.on_reset = [](void *c, int32_t spd) {
        auto *l = static_cast<EventLog *>(c);
        l->resets++;
        l->last_speed = spd;
    };
    cb.on_setup = [](void *c, const uint8_t s[8]) {
        auto *l = static_cast<EventLog *>(c);
        l->setups++;
        std::memcpy(l->last_setup, s, 8u);
    };
    cb.on_xfer_complete = [](void *c, uint8_t ep, void *cookie, int32_t st, uint32_t act) {
        auto *l = static_cast<EventLog *>(c);
        l->completions++;
        l->last_ep = ep;
        l->last_cookie = cookie;
        l->last_status = st;
        l->last_actual = act;
    };
    return cb;
}

void testQemuDeadBusGuard() {
    // 1. 0xFFFFFFFF dead bus -> 0 writes
    FakeUsbHw sim;
    sim.dead_bus = true;
    MtkMusbOps ops = makeOps(&sim);
    MtkMusbHw hw = {};
    assert(!mtk_usb_ao_present(&ops));
    assert(!mtk_musb_probe_present(&ops, nullptr, nullptr, nullptr));
    assert(!mtk_musb_hw_init(&ops, &hw));
    assert(sim.write_count == 0u);
    assert(!hw.initialized);

    // 2. QEMU virt all-zero VIRT_PCIE_MMIO -> 0 writes
    FakeUsbHw zeroSim;
    MtkMusbOps zeroOps = makeOps(&zeroSim);
    MtkMusbHw zeroHw = {};
    assert(!mtk_usb_ao_present(&zeroOps));
    assert(!mtk_musb_hw_init(&zeroOps, &zeroHw));
    assert(zeroSim.write_count == 0u);
    assert(!zeroHw.initialized);
}

void testClocksPhyAndFifoLayout() {
    FakeUsbHw sim;
    sim.initRealisticReset();
    MtkMusbOps ops = makeOps(&sim);
    MtkMusbHw hw = {};
    assert(mtk_musb_hw_init(&ops, &hw));
    assert(hw.initialized);
    assert(!hw.on_bus);
    assert(hw.epinfo == 0x77u && hw.raminfo == 0x0Bu);

    // Clocks ungated
    assert((sim.apmixed[MTK_APMIXED_USBPLL_CON0 / 4u] & (MTK_PLL_CON0_EN | MTK_PLL_CON0_RST_BAR)) ==
           (MTK_PLL_CON0_EN | MTK_PLL_CON0_RST_BAR));
    assert((sim.topckgen[MTK_TOP_CLK_CFG_9 / 4u] & MTK_TOP_USB_PDN_BIT) == 0u);
    assert(((sim.topckgen[MTK_TOP_CLK_CFG_9 / 4u] & MTK_TOP_USB_SEL_MASK) >> MTK_TOP_USB_SEL_SHIFT) ==
           MTK_TOP_USB_PARENT_UNIVPLL);
    assert((sim.infracfg[MTK_IFRAO_CG2_STA / 4u] & MTK_IFRAO_SSUSB_BIT) == 0u);

    // T-PHY CPDAY11 eye tuning (4, 4, 4, 7) and cold-boot wake cleared UART/BC11
    assert(((sim.tphy[MTK_U3P_USBPHYACR5 / 4u] & MTK_PA5_RG_U2_HSTX_SRCTRL_MASK) >>
            MTK_PA5_RG_U2_HSTX_SRCTRL_SHIFT) == MTK_CPDAY11_EYE_SRC);
    assert(((sim.tphy[MTK_U3P_USBPHYACR1 / 4u] & MTK_PA1_RG_VRT_SEL_MASK) >>
            MTK_PA1_RG_VRT_SEL_SHIFT) == MTK_CPDAY11_EYE_VRT);
    assert(((sim.tphy[MTK_U3P_USBPHYACR1 / 4u] & MTK_PA1_RG_TERM_SEL_MASK) >>
            MTK_PA1_RG_TERM_SEL_SHIFT) == MTK_CPDAY11_EYE_TERM);
    assert(((sim.tphy[MTK_U3P_USBPHYACR6 / 4u] & MTK_PA6_RG_U2_DISCTH_MASK) >>
            MTK_PA6_RG_U2_DISCTH_SHIFT) == MTK_CPDAY11_DISCTH);
    assert((sim.tphy[MTK_U3P_USBPHYACR6 / 4u] & MTK_PA6_RG_U2_BC11_SW_EN) == 0u);
    assert((sim.tphy[MTK_U3P_USBPHYACR6 / 4u] & MTK_PA6_RG_U2_OTG_VBUSCMP_EN) != 0u);

    // Invalid mode initially: DTM1 == 0x3f11
    assert((sim.tphy[MTK_U3P_U2PHYDTM1 / 4u] & 0xFFFFu) == 0x3F11u);

    // Verify all 14 FIFO slots are strictly non-overlapping and < 16 KiB RAM
    bool used[MTK_MUSB_FIFO_RAM_BYTES] = {};
    for (uint32_t b = 0u; b < 64u; ++b) used[b] = true; // EP0
    for (size_t i = 0u; i < 14u; ++i) {
        const auto &s = kMtkMusbFifoPlan[i];
        const uint32_t start = static_cast<uint32_t>(s.fifo_addr8) * 8u;
        const uint32_t len = s.fifo_bytes;
        assert(start + len <= MTK_MUSB_FIFO_RAM_BYTES);
        assert((8u << s.fifo_sz_code) == len);
        for (uint32_t b = start; b < start + len; ++b) {
            assert(!used[b]);
            used[b] = true;
        }
    }

    // goOnBus(true) transitions T-PHY to DEVICE (0x3f2f) and sets SOFTCONN
    mtk_musb_go_on_bus(&ops, &hw, true);
    assert(hw.on_bus);
    assert((sim.tphy[MTK_U3P_U2PHYDTM1 / 4u] & 0xFFFFu) == 0x3F2Fu);
    assert((sim.musb[MTK_MUSB_POWER] & MTK_MUSB_POWER_SOFTCONN) != 0u);

    // HOST mode check (0x3f2d)
    mtk_tphy_u2_set_mode(&ops, &hw, MTK_TPHY_MODE_HOST);
    assert((sim.tphy[MTK_U3P_U2PHYDTM1 / 4u] & 0xFFFFu) == 0x3F2Du);
    mtk_tphy_u2_set_mode(&ops, &hw, MTK_TPHY_MODE_DEVICE);
    assert((sim.tphy[MTK_U3P_U2PHYDTM1 / 4u] & 0xFFFFu) == 0x3F2Fu);
}

void testFullEnumerationAndBulkIo() {
    FakeUsbHw sim;
    sim.initRealisticReset();
    MtkMusbOps ops = makeOps(&sim);
    MtkMusbHw hw = {};
    EventLog log;
    MtkMusbCallbacks cb = makeCb(&log);

    assert(mtk_musb_hw_init(&ops, &hw));
    mtk_musb_go_on_bus(&ops, &hw, true);

    // 1. Bus Reset -> High-Speed detection
    sim.injectReset(true);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(log.resets == 1u);
    assert(log.last_speed == MTK_USB_SPEED_HIGH);
    assert(hw.high_speed);
    assert(sim.musb[MTK_MUSB_FADDR] == 0u);

    // 2. GET_DESCRIPTOR (80-byte multi-packet EP0 Control IN: 64 + 16 B)
    const uint8_t getDesc[8] = { 0x80, 0x06, 0x00, 0x02, 0x00, 0x00, 0x50, 0x00 };
    sim.injectEp0Rx(getDesc, 8u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(log.setups == 1u);
    assert(hw.ep0_stage == MTK_EP0_DATA_IN);

    uint8_t descData[80];
    for (uint32_t i = 0u; i < 80u; ++i) descData[i] = static_cast<uint8_t>(0xA0u + i);
    int cookie1 = 1;
    assert(mtk_musb_submit_io(&ops, &hw, 0x80u, descData, 80u, false, &cookie1, &cb));
    assert(sim.tx_fifo[0].size() == 64u);
    assert(log.completions == 0u);
    // Host ACKs first 64 B -> driver sends remaining 16 B + DATAEND
    sim.completeHostTxAck(0u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(sim.tx_fifo[0].size() == 80u);
    assert(std::memcmp(sim.tx_fifo[0].data(), descData, 80u) == 0);
    // Host ACKs final 16 B -> transfer completes
    sim.completeHostTxAck(0u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(log.completions == 1u && log.last_ep == 0x80u && log.last_actual == 80u &&
           log.last_status == MTK_USB_STATUS_OK && log.last_cookie == &cookie1);

    // 3. SET_ADDRESS(0x17): pre-status latches without writing FADDR; status IN commits FADDR!
    const uint8_t setAddr[8] = { 0x00, 0x05, 0x17, 0x00, 0x00, 0x00, 0x00, 0x00 };
    sim.injectEp0Rx(setAddr, 8u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    mtk_musb_set_address_pre_status(&hw, 0x17u);
    assert(sim.musb[MTK_MUSB_FADDR] == 0u); // MUST NOT write FADDR before status IN!
    int cookie2 = 2;
    assert(mtk_musb_submit_io(&ops, &hw, 0x80u, nullptr, 0u, false, &cookie2, &cb));
    sim.completeHostTxAck(0u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(sim.musb[MTK_MUSB_FADDR] == 0x17u);
    assert(hw.current_addr == 0x17u);
    assert(log.completions == 2u && log.last_cookie == &cookie2);

    // 4. Activate Bulk IN 0x81 and Bulk OUT 0x01 (512 B MPS)
    assert(mtk_musb_activate_ep(&ops, &hw, 0x81u, MTK_USB_EP_TYPE_BULK, 512u, 0u));
    assert(mtk_musb_activate_ep(&ops, &hw, 0x01u, MTK_USB_EP_TYPE_BULK, 512u, 0u));
    // Reject oversized MPS > FIFO (EP7 RX FIFO is 64 B)
    assert(!mtk_musb_activate_ep(&ops, &hw, 0x07u, MTK_USB_EP_TYPE_BULK, 512u, 0u));
    assert(mtk_musb_activate_ep(&ops, &hw, 0x07u, MTK_USB_EP_TYPE_INTERRUPT, 64u, 1u));

    // 5. Multi-packet Bulk IN (1200 B = 512 + 512 + 176 B)
    uint8_t bulkTx[1200];
    for (uint32_t i = 0u; i < 1200u; ++i) bulkTx[i] = static_cast<uint8_t>(i * 3u + 7u);
    int cookie3 = 3;
    sim.tx_fifo[1].clear();
    assert(mtk_musb_submit_io(&ops, &hw, 0x81u, bulkTx, 1200u, false, &cookie3, &cb));
    assert(sim.tx_fifo[1].size() == 512u);
    sim.completeHostTxAck(1u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(sim.tx_fifo[1].size() == 1024u);
    sim.completeHostTxAck(1u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(sim.tx_fifo[1].size() == 1200u);
    sim.completeHostTxAck(1u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(log.completions == 3u && log.last_ep == 0x81u && log.last_actual == 1200u);
    assert(std::memcmp(sim.tx_fifo[1].data(), bulkTx, 1200u) == 0);

    // 6. Exact-MPS 512 B Bulk IN with ZLP enabled -> sends 2 TX commits (512 B + 0 B ZLP)
    sim.tx_pkt_commits[1] = 0u;
    sim.tx_fifo[1].clear();
    int cookie4 = 4;
    assert(mtk_musb_submit_io(&ops, &hw, 0x81u, bulkTx, 512u, true, &cookie4, &cb));
    assert(sim.tx_pkt_commits[1] == 1u);
    sim.completeHostTxAck(1u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(sim.tx_pkt_commits[1] == 2u); // ZLP committed
    assert(log.completions == 3u);
    sim.completeHostTxAck(1u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(log.completions == 4u && log.last_actual == 512u && log.last_cookie == &cookie4);

    // 7. Multi-packet Bulk OUT RX (512 B + 73 B short packet -> completes at 585 B)
    uint8_t bulkRx[2048] = {};
    int cookie5 = 5;
    assert(mtk_musb_submit_io(&ops, &hw, 0x01u, bulkRx, sizeof(bulkRx), false, &cookie5, &cb));
    uint8_t pkt1[512], pkt2[73];
    for (uint32_t i = 0u; i < 512u; ++i) pkt1[i] = static_cast<uint8_t>(i ^ 0x5Au);
    for (uint32_t i = 0u; i < 73u; ++i) pkt2[i] = static_cast<uint8_t>(i + 0x11u);
    sim.injectEpRxPacket(1u, pkt1, sizeof(pkt1));
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(log.completions == 4u); // still waiting for short packet or full len
    sim.injectEpRxPacket(1u, pkt2, sizeof(pkt2));
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(log.completions == 5u && log.last_ep == 0x01u && log.last_actual == 585u);
    assert(std::memcmp(bulkRx, pkt1, 512u) == 0);
    assert(std::memcmp(bulkRx + 512u, pkt2, 73u) == 0);

    // 8. EP0 Control-OUT: single DATAEND deferred to Status IN (no double CSR0 write)
    //    + RX Overflow flushes unread FIFO bytes cleanly.
    const uint8_t ctrlOutSetup[8] = { 0x40, 0x01, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00 };
    sim.ep0_dataend_count = 0u;
    sim.ep0_svdrxpktrdy_count = 0u;
    sim.injectEp0Rx(ctrlOutSetup, 8u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(hw.ep0_stage == MTK_EP0_DATA_OUT);
    assert(sim.ep0_svdrxpktrdy_count == 1u);
    assert(sim.ep0_dataend_count == 0u);

    uint8_t ep0OutBuf[8] = {};
    int cookieOut = 10;
    assert(mtk_musb_submit_io(&ops, &hw, 0x00u, ep0OutBuf, 8u, false, &cookieOut, &cb));
    const uint8_t outPayload[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    sim.injectEp0Rx(outPayload, 8u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(hw.ep0_stage == MTK_EP0_DATA_OUT_DONE);
    assert(sim.ep0_svdrxpktrdy_count == 2u); // SETUP + OUT data
    assert(sim.ep0_dataend_count == 0u);     // DATAEND deferred until Status IN!
    assert(std::memcmp(ep0OutBuf, outPayload, 8u) == 0);
    assert(log.last_cookie == &cookieOut && log.last_actual == 8u);

    // Status IN (ep=0x80, len=0) writes ONLY DATAEND (no second SVDRXPKTRDY!)
    int cookieStatus = 11;
    assert(mtk_musb_submit_io(&ops, &hw, 0x80u, nullptr, 0u, false, &cookieStatus, &cb));
    assert(sim.ep0_svdrxpktrdy_count == 2u); // MUST NOT increment!
    assert(sim.ep0_dataend_count == 1u);     // Exactly 1 DATAEND!
    sim.completeHostTxAck(0u);
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(log.last_cookie == &cookieStatus && log.last_status == MTK_USB_STATUS_OK);

    // Bulk OUT RX overflow -> completes with MTK_USB_STATUS_OVERFLOW and flushes FIFO tail!
    uint8_t smallRx[16] = {};
    int cookieOvf = 12;
    sim.rx_flush_count[1] = 0u;
    assert(mtk_musb_submit_io(&ops, &hw, 0x01u, smallRx, sizeof(smallRx), false, &cookieOvf, &cb));
    uint8_t bigPkt[64];
    std::memset(bigPkt, 0x5Au, sizeof(bigPkt));
    sim.injectEpRxPacket(1u, bigPkt, sizeof(bigPkt));
    assert(mtk_musb_handle_irq(&ops, &hw, &cb));
    assert(log.last_cookie == &cookieOvf && log.last_status == MTK_USB_STATUS_OVERFLOW &&
           log.last_actual == 16u);
    assert(sim.rx_flush_count[1] == 1u);
    assert(sim.rx_fifo[1].empty());

    // 9. Stall, IsStalled, ClearStall, ResetDataToggle, Abort, TestMode, Disconnect
    const uint32_t prevCompletions = log.completions;
    assert(mtk_musb_stall_ep(&ops, &hw, 0x81u, true));
    assert(mtk_musb_is_ep_stalled(&hw, 0x81u));
    assert(mtk_musb_stall_ep(&ops, &hw, 0x81u, false));
    assert(!mtk_musb_is_ep_stalled(&hw, 0x81u));
    assert(mtk_musb_reset_data_toggle(&ops, &hw, 0x01u));

    int cookie6 = 6;
    assert(mtk_musb_submit_io(&ops, &hw, 0x01u, bulkRx, 512u, false, &cookie6, &cb));
    mtk_musb_abort_ep(&ops, &hw, 0x01u, &cb);
    assert(log.completions == prevCompletions + 1u && log.last_status == MTK_USB_STATUS_ABORTED &&
           log.last_cookie == &cookie6);

    assert(mtk_musb_set_test_mode(&ops, &hw, MTK_USB_TEST_J));
    assert(sim.musb[MTK_MUSB_TESTMODE] == 0x02u);
    assert(!mtk_musb_set_test_mode(&ops, &hw, 99u));

    mtk_musb_go_on_bus(&ops, &hw, false);
    assert(!hw.on_bus);
    assert(mtk_musb_get_speed(&ops, &hw) == MTK_USB_SPEED_NONE);
}

}  // namespace

int main() {
    testQemuDeadBusGuard();
    testClocksPhyAndFifoLayout();
    testFullEnumerationAndBulkIo();
    std::printf("musb-hw: all tests passed\n");
    return 0;
}
