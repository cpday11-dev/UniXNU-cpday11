// Host C++20 ASan+UBSan verification suite for MtkBtifHci.h.
// Covers:
//   1. QEMU / dead-bus 0xFFFFFFFF & 0x00000000 guard (zero MMIO writes)
//   2. infracfg_ao clock ungate/gate, BTIF PIO init, and >=128 us WAK pulse
//   3. BTIF PIO TX/RX loopback + bounded THRE timeout
//   4. 36-bit APDMA VFF TX/RX wrap-around, VFF_WRAP_BIT toggle, W0C/W1C flags,
//      and <8 B burst VFF_FLUSH + VFF_EN re-arm
//   5. CRC-16/ARC test vectors ("123456789" -> 0xBB3D, HCI Reset)
//   6. STP Mandatory mode encode & byte-stream decode
//   7. STP Full mode sliding window (25 frames across mod-8 wrap), chunked RX,
//      CRC error rejection, header checksum error + 0x7F x4 resync recovery,
//      out-of-order duplicate drop + re-ACK, retransmission, and ch0/ch4/ch5 demux
//   8. WMT BT FUNC_CTRL builder & event parser
//   9. H4 HCI packet framer across CMD/ACL/SCO/EVT/ISO split byte-by-byte,
//      unknown-type recovery, and oversized drop
//  10. MTK vendor HCI builders/parsers, 0x0C77 broken-cmd filter, BD_ADDR check
//  11. Full end-to-end loopback: H4 CMD -> STP Full ch0 -> APDMA VFF -> STP -> H4 EVT

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <vector>

#include "../MtkBtifHci.h"

namespace {

struct SimBtifHw {
    bool qemu_all_ff = false;
    bool dead_all_zero = false;
    bool dead_btif_ff = false;
    bool dead_btif_zero = false;
    bool stall_tx_thre = false;
    uint32_t write_count = 0;
    uint32_t gated_core_accesses = 0;
    uint32_t total_delay_us = 0;

    // infracfg_ao clock gate status (1 = gated, 0 = running)
    uint32_t cg0_sta = MTK_INFRA_CG0_BTIF_BIT | MTK_INFRA_CG0_APDMA_PSEUDO_BIT | 0x00000001U;
    uint32_t cg5_sta = MTK_INFRA_CG5_AP_DMA_BIT | 0x00000001U;

    // BTIF registers
    uint32_t btif_ier = 0;
    uint32_t btif_fakelcr = 0x1234U;
    uint32_t btif_lsr = MTK_BTIF_LSR_THRE | MTK_BTIF_LSR_TEMT;
    uint32_t btif_sleep_en = 1;
    uint32_t btif_dma_en = 0;
    uint32_t btif_tri_lvl = 0;
    uint32_t btif_wak = 1;
    uint32_t btif_handshake = 0;
    uint32_t wak_low_delay_us = 0;

    std::deque<uint8_t> pio_tx_fifo;
    std::deque<uint8_t> pio_rx_fifo;

    // APDMA VFF TX & RX simulation
    struct VffSim {
        uint8_t *ring = nullptr;
        uint32_t addr_lo = 0;
        uint32_t addr_hi = 0;
        uint32_t len = 0;
        uint32_t thre = 0;
        uint32_t en = 0;
        uint32_t int_flag = 0;
        uint32_t wpt = 0;
        uint32_t rpt = 0;
        uint32_t flushes = 0;
        uint32_t w0c_clears = 0;
        uint32_t w1c_clears = 0;
    } tx_vff, rx_vff;

    std::vector<uint8_t> dma_tx_drained;

    uint32_t vffValid(const VffSim &v) const {
        if (v.len == 0) return 0;
        uint32_t w = v.wpt & MTK_VFF_PTR_MASK;
        uint32_t r = v.rpt & MTK_VFF_PTR_MASK;
        bool wwrap = (v.wpt & MTK_VFF_WRAP_BIT) != 0;
        bool rwrap = (v.rpt & MTK_VFF_WRAP_BIT) != 0;
        if (w == r) return (wwrap != rwrap) ? v.len : 0;
        return (w > r) ? (w - r) : (v.len - r + w);
    }

    void drainTxVff(bool force_flush) {
        if (!tx_vff.ring || tx_vff.len == 0 || tx_vff.en == 0) return;
        uint32_t avail = vffValid(tx_vff);
        // Hardware drains 8-byte bursts unless flushed!
        uint32_t drain = force_flush ? avail : (avail & ~7U);
        for (uint32_t i = 0; i < drain; ++i) {
            uint32_t r = tx_vff.rpt & MTK_VFF_PTR_MASK;
            uint32_t wrap = tx_vff.rpt & MTK_VFF_WRAP_BIT;
            dma_tx_drained.push_back(tx_vff.ring[r]);
            r++;
            if (r >= tx_vff.len) {
                r = 0;
                wrap ^= MTK_VFF_WRAP_BIT;
            }
            tx_vff.rpt = wrap | r;
        }
        if (force_flush) {
            // Real MT6789 HW clears VFF_EN on flush completion!
            tx_vff.en = 0;
            tx_vff.flushes++;
        }
    }

    void pushRxVff(const uint8_t *data, size_t n) {
        assert(rx_vff.ring && rx_vff.len > 0);
        for (size_t i = 0; i < n; ++i) {
            assert(vffValid(rx_vff) < rx_vff.len);
            uint32_t w = rx_vff.wpt & MTK_VFF_PTR_MASK;
            uint32_t wrap = rx_vff.wpt & MTK_VFF_WRAP_BIT;
            rx_vff.ring[w] = data[i];
            w++;
            if (w >= rx_vff.len) {
                w = 0;
                wrap ^= MTK_VFF_WRAP_BIT;
            }
            rx_vff.wpt = wrap | w;
        }
        rx_vff.int_flag |= MTK_VFF_INT_FLAG_RX_MASK;
    }

    static uint32_t read32(void *ctx, uint32_t region, uint32_t off) {
        auto *s = static_cast<SimBtifHw *>(ctx);
        if (s->qemu_all_ff) return 0xFFFFFFFFU;
        if (s->dead_all_zero) return 0U;

        if (region == MTK_BTIF_REG_INFRACFG) {
            if (off == MTK_INFRA_CG0_STA) return s->cg0_sta;
            if (off == MTK_INFRA_CG5_STA) return s->cg5_sta;
            return 0U;
        }
        if (region == MTK_BTIF_REG_BTIF) {
            if ((s->cg0_sta & MTK_INFRA_CG0_BTIF_BIT) != 0U) {
                s->gated_core_accesses++;
                return 0xDEAD0000U;
            }
            if (s->dead_btif_ff) return 0xFFFFFFFFU;
            if (s->dead_btif_zero) return 0U;
            switch (off) {
            case MTK_BTIF_RBR: {
                if (s->pio_rx_fifo.empty()) return 0U;
                uint8_t b = s->pio_rx_fifo.front();
                s->pio_rx_fifo.pop_front();
                return b;
            }
            case MTK_BTIF_FAKELCR: return s->btif_fakelcr;
            case MTK_BTIF_LSR: {
                uint32_t v = s->stall_tx_thre ? 0U : (MTK_BTIF_LSR_THRE | MTK_BTIF_LSR_TEMT);
                if (!s->pio_rx_fifo.empty()) v |= MTK_BTIF_LSR_DR;
                return v;
            }
            case MTK_BTIF_DMA_EN: return s->btif_dma_en;
            case MTK_BTIF_WAK: return s->btif_wak;
            default: return 0U;
            }
        }
        if (region == MTK_BTIF_REG_APDMA_TX) {
            if ((s->cg0_sta & MTK_INFRA_CG0_APDMA_PSEUDO_BIT) != 0U ||
                (s->cg5_sta & MTK_INFRA_CG5_AP_DMA_BIT) != 0U) {
                s->gated_core_accesses++;
                return 0xDEAD0001U;
            }
            switch (off) {
            case MTK_VFF_INT_FLAG: return s->tx_vff.int_flag;
            case MTK_VFF_EN: return s->tx_vff.en;
            case MTK_VFF_RST: return 0U;
            case MTK_VFF_FLUSH: return 0U;
            case MTK_VFF_WPT: return s->tx_vff.wpt;
            case MTK_VFF_RPT: return s->tx_vff.rpt;
            case MTK_VFF_VALID_SIZE: return s->vffValid(s->tx_vff);
            case MTK_VFF_LEFT_SIZE: return s->tx_vff.len - s->vffValid(s->tx_vff);
            default: return 0U;
            }
        }
        if (region == MTK_BTIF_REG_APDMA_RX) {
            if ((s->cg0_sta & MTK_INFRA_CG0_APDMA_PSEUDO_BIT) != 0U ||
                (s->cg5_sta & MTK_INFRA_CG5_AP_DMA_BIT) != 0U) {
                s->gated_core_accesses++;
                return 0xDEAD0002U;
            }
            switch (off) {
            case MTK_VFF_INT_FLAG: return s->rx_vff.int_flag;
            case MTK_VFF_EN: return s->rx_vff.en;
            case MTK_VFF_RST: return 0U;
            case MTK_VFF_WPT: return s->rx_vff.wpt;
            case MTK_VFF_RPT: return s->rx_vff.rpt;
            case MTK_VFF_VALID_SIZE: return s->vffValid(s->rx_vff);
            case MTK_VFF_LEFT_SIZE: return s->rx_vff.len - s->vffValid(s->rx_vff);
            default: return 0U;
            }
        }
        return 0xFFFFFFFFU;
    }

    static void write32(void *ctx, uint32_t region, uint32_t off, uint32_t val) {
        auto *s = static_cast<SimBtifHw *>(ctx);
        s->write_count++;

        if (region == MTK_BTIF_REG_INFRACFG) {
            if (off == MTK_INFRA_CG0_CLR) s->cg0_sta &= ~val;
            else if (off == MTK_INFRA_CG0_SET) s->cg0_sta |= val;
            else if (off == MTK_INFRA_CG5_CLR) s->cg5_sta &= ~val;
            else if (off == MTK_INFRA_CG5_SET) s->cg5_sta |= val;
            return;
        }
        if (region == MTK_BTIF_REG_BTIF) {
            if ((s->cg0_sta & MTK_INFRA_CG0_BTIF_BIT) != 0U) {
                s->gated_core_accesses++;
                return;
            }
            switch (off) {
            case MTK_BTIF_THR: s->pio_tx_fifo.push_back(static_cast<uint8_t>(val & 0xFFU)); break;
            case MTK_BTIF_IER: s->btif_ier = val; break;
            case MTK_BTIF_FAKELCR: s->btif_fakelcr = val; break;
            case MTK_BTIF_SLEEP_EN: s->btif_sleep_en = val; break;
            case MTK_BTIF_DMA_EN: s->btif_dma_en = val; break;
            case MTK_BTIF_TRI_LVL: s->btif_tri_lvl = val; break;
            case MTK_BTIF_WAK: s->btif_wak = val; break;
            case MTK_BTIF_HANDSHAKE: s->btif_handshake = val; break;
            default: break;
            }
            return;
        }
        if (region == MTK_BTIF_REG_APDMA_TX) {
            if ((s->cg0_sta & MTK_INFRA_CG0_APDMA_PSEUDO_BIT) != 0U ||
                (s->cg5_sta & MTK_INFRA_CG5_AP_DMA_BIT) != 0U) {
                s->gated_core_accesses++;
                return;
            }
            switch (off) {
            case MTK_VFF_INT_FLAG:
                if (val == 0U) { s->tx_vff.int_flag = 0U; s->tx_vff.w0c_clears++; }
                break;
            case MTK_VFF_EN: s->tx_vff.en = val & 1U; break;
            case MTK_VFF_RST: s->tx_vff.wpt = 0; s->tx_vff.rpt = 0; break;
            case MTK_VFF_ADDR: s->tx_vff.addr_lo = val; break;
            case MTK_VFF_ADDR_H: s->tx_vff.addr_hi = val; break;
            case MTK_VFF_LEN: s->tx_vff.len = val; break;
            case MTK_VFF_THRE: s->tx_vff.thre = val; break;
            case MTK_VFF_WPT:
                s->tx_vff.wpt = val;
                s->drainTxVff(false);
                break;
            case MTK_VFF_FLUSH:
                if ((val & MTK_VFF_FLUSH_BIT) != 0U) s->drainTxVff(true);
                break;
            default: break;
            }
            return;
        }
        if (region == MTK_BTIF_REG_APDMA_RX) {
            if ((s->cg0_sta & MTK_INFRA_CG0_APDMA_PSEUDO_BIT) != 0U ||
                (s->cg5_sta & MTK_INFRA_CG5_AP_DMA_BIT) != 0U) {
                s->gated_core_accesses++;
                return;
            }
            switch (off) {
            case MTK_VFF_INT_FLAG:
                if ((val & MTK_VFF_INT_FLAG_RX_MASK) != 0U) {
                    s->rx_vff.int_flag &= ~val;
                    s->rx_vff.w1c_clears++;
                }
                break;
            case MTK_VFF_EN: s->rx_vff.en = val & 1U; break;
            case MTK_VFF_RST: s->rx_vff.wpt = 0; s->rx_vff.rpt = 0; break;
            case MTK_VFF_ADDR: s->rx_vff.addr_lo = val; break;
            case MTK_VFF_ADDR_H: s->rx_vff.addr_hi = val; break;
            case MTK_VFF_LEN: s->rx_vff.len = val; break;
            case MTK_VFF_THRE: s->rx_vff.thre = val; break;
            case MTK_VFF_RPT: s->rx_vff.rpt = val; break;
            default: break;
            }
        }
    }

    static void delayUs(void *ctx, uint32_t us) {
        auto *s = static_cast<SimBtifHw *>(ctx);
        s->total_delay_us += us;
        if (s->btif_wak == 0U) {
            s->wak_low_delay_us += us;
        }
    }

    struct mtk_btif_ops makeOps() {
        return { &SimBtifHw::read32, &SimBtifHw::write32, &SimBtifHw::delayUs };
    }
};

void test_qemu_guard() {
    SimBtifHw hw;
    hw.qemu_all_ff = true;
    auto ops = hw.makeOps();
    struct mtk_btif_probe_diag diag {};
    assert(!mtk_btif_probe_hw(&ops, &hw, &diag));
    assert(diag.infra_cg0_sta == 0xFFFFFFFFU);
    assert(diag.btif_lsr == 0U && diag.btif_fakelcr == 0U);
    assert(hw.write_count == 0U);
    assert(hw.gated_core_accesses == 0U);

    hw.qemu_all_ff = false;
    hw.dead_all_zero = true;
    assert(!mtk_btif_probe_hw(&ops, &hw, &diag));
    assert(hw.write_count == 0U);
    assert(hw.gated_core_accesses == 0U);

    /* Cold boot: BTIF & APDMA clocks are gated in INFRACFG_AO — probe must succeed
     * reading strictly AO regs with 0 accesses to clock-gated BTIF/APDMA cores! */
    hw.dead_all_zero = false;
    assert((hw.cg0_sta & MTK_INFRA_CG0_BTIF_BIT) != 0U);
    assert(mtk_btif_probe_hw(&ops, &hw, &diag));
    assert(diag.btif_lsr == 0U && diag.btif_fakelcr == 0U);
    assert(hw.write_count == 0U);
    assert(hw.gated_core_accesses == 0U);

    /* Post-ungate dead BTIF (0xFFFFFFFF or 0x00000000) must fail cleanly and re-gate clocks */
    struct mtk_btif_dev dev;
    hw.dead_btif_ff = true;
    mtk_btif_dev_reset(&dev, &ops, &hw);
    assert(!mtk_btif_init_pio(&dev));
    assert(!dev.clocks_ungated);
    assert((hw.cg0_sta & MTK_INFRA_CG0_BTIF_BIT) != 0U);
    assert(hw.gated_core_accesses == 0U);

    hw.dead_btif_ff = false;
    hw.dead_btif_zero = true;
    mtk_btif_dev_reset(&dev, &ops, &hw);
    assert(!mtk_btif_init_pio(&dev));
    assert(!dev.clocks_ungated);
    assert((hw.cg0_sta & MTK_INFRA_CG0_BTIF_BIT) != 0U);
    assert(hw.gated_core_accesses == 0U);
}

void test_btif_pio_and_wakeup() {
    SimBtifHw hw;
    auto ops = hw.makeOps();
    struct mtk_btif_dev dev;
    mtk_btif_dev_reset(&dev, &ops, &hw);
    assert(mtk_btif_init_pio(&dev));
    assert(dev.clocks_ungated);
    assert((hw.cg0_sta & (MTK_INFRA_CG0_BTIF_BIT | MTK_INFRA_CG0_APDMA_PSEUDO_BIT)) == 0U);
    assert((hw.cg5_sta & MTK_INFRA_CG5_AP_DMA_BIT) == 0U);
    assert(hw.btif_fakelcr == 0U);
    assert(hw.btif_handshake == MTK_BTIF_HANDSHAKE_EN);
    assert(hw.btif_tri_lvl == MTK_BTIF_TRI_LVL_DEFAULT);
    assert(hw.btif_dma_en == MTK_BTIF_DMA_EN_AUTORST);

    assert(mtk_btif_wakeup_consys(&dev));
    assert(hw.wak_low_delay_us >= 128U);
    assert(hw.btif_wak == MTK_BTIF_WAK_BIT);

    const uint8_t msg[6] = { 0x80, 0x00, 0x04, 0x84, 0xAA, 0x55 };
    assert(mtk_btif_write(&dev, msg, sizeof(msg)) == sizeof(msg));
    assert(hw.pio_tx_fifo.size() == sizeof(msg));
    for (size_t i = 0; i < sizeof(msg); ++i) {
        assert(hw.pio_tx_fifo[i] == msg[i]);
        hw.pio_rx_fifo.push_back(hw.pio_tx_fifo[i]);
    }

    uint8_t rx[16] = {};
    assert(mtk_btif_read(&dev, rx, sizeof(rx)) == sizeof(msg));
    assert(memcmp(rx, msg, sizeof(msg)) == 0);

    // Bounded timeout when THRE stalls
    hw.stall_tx_thre = true;
    assert(mtk_btif_write(&dev, msg, 1U) == 0U);
    assert(dev.tx_timeouts == 1U);

    mtk_btif_shutdown(&dev);
    assert(!dev.initialized);
    assert(!dev.clocks_ungated);
    assert((hw.cg0_sta & MTK_INFRA_CG0_BTIF_BIT) != 0U);
    assert(hw.gated_core_accesses == 0U);
}

void test_apdma_vff_wrap_and_flush() {
    SimBtifHw hw;
    auto ops = hw.makeOps();
    struct mtk_btif_dev dev;
    mtk_btif_dev_reset(&dev, &ops, &hw);
    assert(mtk_btif_init_pio(&dev));

    constexpr uint32_t kRingLen = 64U;
    uint8_t tx_buf[kRingLen] = {};
    uint8_t rx_buf[kRingLen] = {};
    hw.tx_vff.ring = tx_buf;
    hw.rx_vff.ring = rx_buf;

    // 36-bit physical addresses (bits 35..32 nonzero!)
    const uint64_t tx_pa = 0x0000000281234000ULL;
    const uint64_t rx_pa = 0x0000000395678000ULL;
    assert(mtk_btif_init_dma(&dev, tx_buf, tx_pa, rx_buf, rx_pa, kRingLen));
    assert(hw.tx_vff.addr_lo == 0x81234000U && hw.tx_vff.addr_hi == 2U);
    assert(hw.rx_vff.addr_lo == 0x95678000U && hw.rx_vff.addr_hi == 3U);
    assert(hw.tx_vff.thre == (kRingLen - 7U));
    assert(hw.rx_vff.thre == 1U);
    assert(hw.btif_dma_en == (MTK_BTIF_DMA_EN_RX | MTK_BTIF_DMA_EN_TX | MTK_BTIF_DMA_EN_AUTORST));

    // Reject >36-bit physical address
    assert(!mtk_btif_init_dma(&dev, tx_buf, 0x1000000000ULL, rx_buf, rx_pa, kRingLen));

    // Write 11 bytes (8 drained in burst + 3 flushed via VFF_FLUSH -> HW clears VFF_EN)
    std::vector<uint8_t> expected_tx;
    for (size_t iter = 0; iter < 12; ++iter) {
        uint8_t chunk[11];
        for (size_t k = 0; k < sizeof(chunk); ++k) {
            chunk[k] = static_cast<uint8_t>((iter * 13U + k) & 0xFFU);
            expected_tx.push_back(chunk[k]);
        }
        assert(mtk_btif_write(&dev, chunk, sizeof(chunk)) == sizeof(chunk));
    }
    // 12 * 11 = 132 bytes > 2 full wraparounds of 64-byte ring!
    assert(hw.dma_tx_drained == expected_tx);
    assert(hw.tx_vff.flushes == 12U);
    assert(hw.tx_vff.w0c_clears >= 12U);
    // Verify wrap bit toggled properly (132 / 64 = 2 wraps -> wrap bit back to 0)
    assert((hw.tx_vff.wpt & MTK_VFF_WRAP_BIT) == 0U);
    assert((hw.tx_vff.wpt & MTK_VFF_PTR_MASK) == (132U % kRingLen));

    // RX wraparound across 150 bytes with W1C clears
    std::vector<uint8_t> rx_got;
    for (size_t iter = 0; iter < 10; ++iter) {
        uint8_t in[15];
        for (size_t k = 0; k < sizeof(in); ++k) {
            in[k] = static_cast<uint8_t>((0xA0U + iter * 7U + k) & 0xFFU);
        }
        hw.pushRxVff(in, sizeof(in));
        uint8_t out[32] = {};
        size_t n = mtk_btif_read(&dev, out, sizeof(out));
        assert(n == sizeof(in));
        assert(memcmp(in, out, sizeof(in)) == 0);
        rx_got.insert(rx_got.end(), out, out + n);
    }
    assert(rx_got.size() == 150U);
    assert(hw.rx_vff.w1c_clears >= 10U);
    assert(hw.rx_vff.int_flag == 0U);
    // 150 / 64 = 2 wraps -> wrap bit 0
    assert((hw.rx_vff.rpt & MTK_VFF_WRAP_BIT) == 0U);
    assert((hw.rx_vff.rpt & MTK_VFF_PTR_MASK) == (150U % kRingLen));
    assert(hw.gated_core_accesses == 0U);
}

void test_crc16_arc() {
    const uint8_t check_vec[] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    assert(mtk_stp_crc16(check_vec, sizeof(check_vec)) == 0xBB3DU);
    assert(mtk_stp_crc16(nullptr, 0U) == 0x0000U);

    // HCI_Reset {0x01, 0x03, 0x0C, 0x00} deterministic CRC-16/ARC check
    const uint8_t hci_reset[4] = { 0x01, 0x03, 0x0C, 0x00 };
    uint16_t c = mtk_stp_crc16(hci_reset, sizeof(hci_reset));
    assert(c != 0U);
}

struct CapturedStp {
    struct Pkt {
        uint8_t ch;
        std::vector<uint8_t> data;
    };
    std::vector<Pkt> pkts;
    std::vector<std::vector<uint8_t>> acks;

    static void onPkt(void *ctx, uint8_t ch, const uint8_t *payload, size_t len) {
        auto *c = static_cast<CapturedStp *>(ctx);
        c->pkts.push_back({ ch, std::vector<uint8_t>(payload, payload + len) });
    }
    static void onAck(void *ctx, const uint8_t *bytes, size_t len) {
        auto *c = static_cast<CapturedStp *>(ctx);
        c->acks.emplace_back(bytes, bytes + len);
    }
};

void test_stp_mandatory_and_full() {
    // 1. Mandatory mode (early WMT ch4)
    uint8_t wmt_cmd[16] = {};
    size_t wmt_len = 0;
    assert(mtk_wmt_build_bt_func_ctrl(true, wmt_cmd, sizeof(wmt_cmd), &wmt_len));
    assert(wmt_len == 6U);
    assert(wmt_cmd[0] == 0x01U && wmt_cmd[1] == 0x06U && wmt_cmd[2] == 0x02U &&
           wmt_cmd[3] == 0x00U && wmt_cmd[4] == 0x00U && wmt_cmd[5] == 0x01U);

    uint8_t mframe[64] = {};
    size_t mlen = 0;
    assert(mtk_stp_encode_mandatory(MTK_STP_CH_WMT, wmt_cmd, wmt_len,
                                    mframe, sizeof(mframe), &mlen));
    assert(mlen == 12U);
    assert(mframe[0] == 0x80U && mframe[1] == 0x40U && mframe[2] == 0x06U && mframe[3] == 0x00U);
    assert(mframe[10] == 0x00U && mframe[11] == 0x00U);

    struct mtk_stp_ctx rx_mand;
    mtk_stp_init(&rx_mand, MTK_STP_MODE_MANDATORY);
    CapturedStp cap_mand;
    for (size_t i = 0; i < mlen; ++i) {
        mtk_stp_rx_feed(&rx_mand, &mframe[i], 1U, &CapturedStp::onPkt, &CapturedStp::onAck, &cap_mand);
    }
    assert(cap_mand.pkts.size() == 1U);
    assert(cap_mand.pkts[0].ch == MTK_STP_CH_WMT);
    assert(cap_mand.pkts[0].data.size() == wmt_len);
    assert(memcmp(cap_mand.pkts[0].data.data(), wmt_cmd, wmt_len) == 0);

    // 2. Full mode: 7-frame window saturation, ACK release, 25 frames across mod-8 wrap
    struct mtk_stp_ctx tx_stp, rx_stp;
    mtk_stp_init(&tx_stp, MTK_STP_MODE_FULL);
    mtk_stp_init(&rx_stp, MTK_STP_MODE_FULL);
    CapturedStp cap_rx, cap_tx;

    std::vector<std::vector<uint8_t>> batch;
    uint8_t fbuf[MTK_STP_MAX_FRAME_LEN];
    size_t flen = 0;

    for (uint8_t i = 0; i < 7U; ++i) {
        uint8_t p[4] = { 0x01, 0x03, 0x0C, i };
        assert(mtk_stp_encode_full(&tx_stp, MTK_STP_CH_BT, p, sizeof(p), fbuf, sizeof(fbuf), &flen));
        batch.emplace_back(fbuf, fbuf + flen);
    }
    assert(tx_stp.winspace == 0U);
    // 8th frame MUST fail while window is full
    uint8_t extra[4] = { 0x01, 0x03, 0x0C, 0x99 };
    assert(!mtk_stp_encode_full(&tx_stp, MTK_STP_CH_BT, extra, sizeof(extra), fbuf, sizeof(fbuf), &flen));

    // Retransmit pending should re-emit all 7 unacked frames
    std::vector<std::vector<uint8_t>> retx;
    auto retx_cb = [](void *c, const uint8_t *b, size_t n) {
        static_cast<std::vector<std::vector<uint8_t>> *>(c)->emplace_back(b, b + n);
    };
    assert(mtk_stp_retransmit_pending(&tx_stp, retx_cb, &retx) == 7U);
    assert(retx.size() == 7U);

    // Deliver all 7 frames byte-by-byte to rx_stp and feed ACKs back to tx_stp
    for (const auto &fr : batch) {
        for (uint8_t b : fr) {
            mtk_stp_rx_feed(&rx_stp, &b, 1U, &CapturedStp::onPkt, &CapturedStp::onAck, &cap_rx);
        }
    }
    assert(cap_rx.pkts.size() == 7U);
    assert(cap_rx.acks.size() == 7U);
    for (const auto &ack : cap_rx.acks) {
        assert(ack.size() == 4U);
        mtk_stp_rx_feed(&tx_stp, ack.data(), ack.size(), &CapturedStp::onPkt, &CapturedStp::onAck, &cap_tx);
    }
    assert(tx_stp.winspace == MTK_STP_WINSIZE);

    // Send 18 more frames (total 25 > 3 full mod-8 wraps) alternating BT (ch0) and WMT (ch4)
    for (uint8_t i = 7U; i < 25U; ++i) {
        uint8_t ch = (i % 2U == 0U) ? MTK_STP_CH_BT : MTK_STP_CH_WMT;
        uint8_t p[5] = { 0x04, 0x0E, 0x02, i, ch };
        assert(mtk_stp_encode_full(&tx_stp, ch, p, sizeof(p), fbuf, sizeof(fbuf), &flen));
        cap_rx.acks.clear();
        mtk_stp_rx_feed(&rx_stp, fbuf, flen, &CapturedStp::onPkt, &CapturedStp::onAck, &cap_rx);
        assert(cap_rx.acks.size() == 1U);
        mtk_stp_rx_feed(&tx_stp, cap_rx.acks[0].data(), cap_rx.acks[0].size(),
                        &CapturedStp::onPkt, &CapturedStp::onAck, &cap_tx);
    }
    assert(cap_rx.pkts.size() == 25U);
    assert(tx_stp.winspace == MTK_STP_WINSIZE);

    // Duplicate frame must be dropped (ooo_drops++) while still emitting ACK
    cap_rx.acks.clear();
    mtk_stp_rx_feed(&rx_stp, fbuf, flen, &CapturedStp::onPkt, &CapturedStp::onAck, &cap_rx);
    assert(cap_rx.pkts.size() == 25U);
    assert(rx_stp.ooo_drops == 1U);
    assert(cap_rx.acks.size() == 1U);

    // Corrupted payload CRC rejected without advancing expected_rxseq
    uint8_t bad_crc_payload[4] = { 0x01, 0x01, 0x10, 0x00 };
    assert(mtk_stp_encode_full(&tx_stp, MTK_STP_CH_BT, bad_crc_payload, 4U, fbuf, sizeof(fbuf), &flen));
    fbuf[flen - 1U] ^= 0x55U;
    mtk_stp_rx_feed(&rx_stp, fbuf, flen, &CapturedStp::onPkt, &CapturedStp::onAck, &cap_rx);
    assert(rx_stp.crc_errors == 1U);
    assert(cap_rx.pkts.size() == 25U);

    // Corrupted header checksum enters RESYNC and recovers after 0x7F x4
    uint8_t bad_hdr[6] = { 0x80, 0x00, 0x02, 0xFF, 0xDE, 0xAD };
    mtk_stp_rx_feed(&rx_stp, bad_hdr, sizeof(bad_hdr), &CapturedStp::onPkt, &CapturedStp::onAck, &cap_rx);
    assert(rx_stp.hdr_errors == 1U);
    uint8_t resync[4];
    mtk_stp_encode_resync(resync);
    mtk_stp_rx_feed(&rx_stp, resync, sizeof(resync), &CapturedStp::onPkt, &CapturedStp::onAck, &cap_rx);
    assert(rx_stp.resync_recoveries == 1U);

    // Channel 5 (MTK_STP_CH_STP) firmware assert delivery sets fw_assert_seen
    // Retransmit seq just consumed by bad_crc_payload test? Re-init cleanly to test ch5
    mtk_stp_init(&tx_stp, MTK_STP_MODE_FULL);
    mtk_stp_init(&rx_stp, MTK_STP_MODE_FULL);
    const uint8_t assert_msg[] = "CONNSYS_FW_ASSERT";
    assert(mtk_stp_encode_full(&tx_stp, MTK_STP_CH_STP, assert_msg, sizeof(assert_msg) - 1U,
                               fbuf, sizeof(fbuf), &flen));
    mtk_stp_rx_feed(&rx_stp, fbuf, flen, &CapturedStp::onPkt, &CapturedStp::onAck, &cap_rx);
    assert(rx_stp.fw_assert_seen);
    assert(rx_stp.fw_assert_count == 1U);
}

void test_wmt_and_h4_hci() {
    // WMT event parser
    const uint8_t wmt_evt[6] = { 0x02, MTK_WMT_OP_FUNC_CTRL, 0x02, 0x00, 0x00, 0x01 };
    uint8_t op = 0, st = 0xFF;
    const uint8_t *prm = nullptr;
    size_t plen = 0;
    assert(mtk_wmt_parse_evt(wmt_evt, sizeof(wmt_evt), &op, &st, &prm, &plen));
    assert(op == MTK_WMT_OP_FUNC_CTRL && st == 0x00U && plen == 1U && prm[0] == 0x01U);

    // H4 HCI builders & BD_ADDR checks
    uint8_t pkt[32] = {};
    size_t len = 0;
    assert(mtk_hci_build_reset(pkt, sizeof(pkt), &len) && len == 4U);
    assert(pkt[0] == 0x01U && pkt[1] == 0x03U && pkt[2] == 0x0CU && pkt[3] == 0x00U);

    assert(mtk_hci_build_read_local_version(pkt, sizeof(pkt), &len) && len == 4U);
    assert(pkt[1] == 0x01U && pkt[2] == 0x10U);

    assert(mtk_hci_build_read_local_features(pkt, sizeof(pkt), &len) && len == 4U);
    assert(pkt[1] == 0x03U && pkt[2] == 0x10U);

    const uint8_t zero_mac[6] = { 0, 0, 0, 0, 0, 0 };
    const uint8_t ff_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    const uint8_t good_mac[6] = { 0x01, 0x00, 0x11, 0x89, 0x67, 0x02 };
    assert(!mtk_hci_bdaddr_is_valid(zero_mac));
    assert(!mtk_hci_bdaddr_is_valid(ff_mac));
    assert(mtk_hci_bdaddr_is_valid(good_mac));
    assert(!mtk_hci_build_mtk_set_bdaddr(zero_mac, pkt, sizeof(pkt), &len));
    assert(mtk_hci_build_mtk_set_bdaddr(good_mac, pkt, sizeof(pkt), &len) && len == 10U);
    assert(pkt[0] == 0x01U && pkt[1] == 0x1AU && pkt[2] == 0xFCU && pkt[3] == 0x06U);
    assert(memcmp(pkt + 4, good_mac, 6U) == 0);

    // MT6789/MT6631 0x0C77 broken command detection + synthetic Command Complete
    uint8_t broken_cmd[4] = {};
    assert(mtk_hci_build_cmd(MTK_HCI_OP_READ_SYNC_TRAIN, nullptr, 0U, broken_cmd, sizeof(broken_cmd), &len));
    assert(mtk_hci_is_mt6789_broken_cmd(broken_cmd, len));
    uint8_t cc_evt[32] = {};
    size_t cc_len = 0;
    assert(mtk_hci_build_cmd_complete(MTK_HCI_OP_READ_SYNC_TRAIN, MTK_HCI_STATUS_UNKNOWN_CMD,
                                      nullptr, 0U, cc_evt, sizeof(cc_evt), &cc_len));
    assert(cc_len == 7U);
    uint8_t num = 0;
    uint16_t cc_op = 0;
    assert(mtk_hci_parse_cmd_complete(cc_evt, cc_len, &num, &cc_op, &st, &prm, &plen));
    assert(num == 1U && cc_op == MTK_HCI_OP_READ_SYNC_TRAIN && st == MTK_HCI_STATUS_UNKNOWN_CMD && plen == 0U);

    // Local version parser
    const uint8_t ver_bytes[8] = { 0x0CU, 0x31, 0x66, 0x0CU, 0x46, 0x00, 0x01, 0x22 }; // MTK=0x0046
    assert(mtk_hci_build_cmd_complete(MTK_HCI_OP_READ_LOCAL_VERSION, 0x00U,
                                      ver_bytes, 8U, cc_evt, sizeof(cc_evt), &cc_len));
    assert(mtk_hci_parse_cmd_complete(cc_evt, cc_len, &num, &cc_op, &st, &prm, &plen));
    struct mtk_hci_local_version ver {};
    assert(mtk_hci_parse_local_version(prm, plen, &ver));
    assert(ver.hci_version == 0x0CU && ver.manufacturer == 0x0046U && ver.hci_revision == 0x6631U);

    // H4 framer across unknown junk + CMD + ACL + SCO + EVT + ISO + oversized drop
    struct mtk_hci_h4_framer framer;
    mtk_hci_h4_init(&framer);
    std::vector<std::vector<uint8_t>> rx_pkts;
    auto h4_cb = [](void *c, const uint8_t *p, size_t n) {
        static_cast<std::vector<std::vector<uint8_t>> *>(c)->emplace_back(p, p + n);
    };

    const uint8_t stream[] = {
        0xFE, 0x00,                               // 2 unknown junk bytes
        0x01, 0x03, 0x0C, 0x00,                   // CMD (4 B)
        0x02, 0x01, 0x20, 0x03, 0x00, 0xAA, 0xBB, 0xCC, // ACL (8 B)
        0x03, 0x02, 0x00, 0x02, 0x11, 0x22,       // SCO (6 B)
        0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00, // EVT (7 B)
        0x05, 0x03, 0x00, 0x02, 0x40, 0x55, 0x66, // ISO (len=2, upper 2 flag bits=0x4000 masked!)
    };
    for (uint8_t b : stream) {
        mtk_hci_h4_feed(&framer, &b, 1U, h4_cb, &rx_pkts);
    }
    assert(framer.unknown_types == 2U);
    assert(rx_pkts.size() == 5U);
    assert(rx_pkts[0].size() == 4U && rx_pkts[0][0] == MTK_HCI_PKT_CMD);
    assert(rx_pkts[1].size() == 8U && rx_pkts[1][0] == MTK_HCI_PKT_ACL);
    assert(rx_pkts[2].size() == 6U && rx_pkts[2][0] == MTK_HCI_PKT_SCO);
    assert(rx_pkts[3].size() == 7U && rx_pkts[3][0] == MTK_HCI_PKT_EVT);
    assert(rx_pkts[4].size() == 7U && rx_pkts[4][0] == MTK_HCI_PKT_ISO);

    // Oversized ACL packet dropped cleanly
    const uint8_t huge_acl[5] = { 0x02, 0x01, 0x00, 0xFF, 0x0F };
    mtk_hci_h4_feed(&framer, huge_acl, sizeof(huge_acl), h4_cb, &rx_pkts);
    assert(framer.oversize_drops == 1U);
    assert(!framer.synced);
}

void test_end_to_end_btif_stp_h4_loopback() {
    SimBtifHw hw;
    auto ops = hw.makeOps();
    struct mtk_btif_dev dev;
    mtk_btif_dev_reset(&dev, &ops, &hw);
    assert(mtk_btif_init_pio(&dev));

    uint8_t tx_ring[256] = {};
    uint8_t rx_ring[256] = {};
    hw.tx_vff.ring = tx_ring;
    hw.rx_vff.ring = rx_ring;
    assert(mtk_btif_init_dma(&dev, tx_ring, 0x80000000ULL, rx_ring, 0x80001000ULL, 256U));

    struct mtk_stp_ctx host_stp, fw_stp;
    mtk_stp_init(&host_stp, MTK_STP_MODE_FULL);
    mtk_stp_init(&fw_stp, MTK_STP_MODE_FULL);

    // 1. Host builds HCI Reset -> STP Full ch0 -> APDMA VFF TX
    uint8_t cmd[8] = {};
    size_t cmd_len = 0;
    assert(mtk_hci_build_reset(cmd, sizeof(cmd), &cmd_len));
    uint8_t stp_out[64] = {};
    size_t stp_out_len = 0;
    assert(mtk_stp_encode_full(&host_stp, MTK_STP_CH_BT, cmd, cmd_len,
                               stp_out, sizeof(stp_out), &stp_out_len));
    assert(mtk_btif_write(&dev, stp_out, stp_out_len) == stp_out_len);

    // 2. Simulated CONNSYS firmware receives drained APDMA bytes over STP
    CapturedStp fw_cap;
    mtk_stp_rx_feed(&fw_stp, hw.dma_tx_drained.data(), hw.dma_tx_drained.size(),
                    &CapturedStp::onPkt, &CapturedStp::onAck, &fw_cap);
    assert(fw_cap.pkts.size() == 1U);
    assert(fw_cap.pkts[0].ch == MTK_STP_CH_BT);
    assert(fw_cap.pkts[0].data == std::vector<uint8_t>(cmd, cmd + cmd_len));

    // 3. Firmware sends Command Complete event back over STP ch0 -> APDMA RX VFF
    uint8_t evt[16] = {};
    size_t evt_len = 0;
    assert(mtk_hci_build_cmd_complete(MTK_HCI_OP_RESET, MTK_HCI_STATUS_SUCCESS,
                                      nullptr, 0U, evt, sizeof(evt), &evt_len));
    uint8_t fw_frame[64] = {};
    size_t fw_frame_len = 0;
    assert(mtk_stp_encode_full(&fw_stp, MTK_STP_CH_BT, evt, evt_len,
                               fw_frame, sizeof(fw_frame), &fw_frame_len));
    hw.pushRxVff(fw_frame, fw_frame_len);

    // 4. Host polls APDMA RX -> STP RX -> H4 framer -> verifies Command Complete!
    uint8_t host_rx[64] = {};
    size_t n = mtk_btif_read(&dev, host_rx, sizeof(host_rx));
    assert(n == fw_frame_len);

    CapturedStp host_cap;
    mtk_stp_rx_feed(&host_stp, host_rx, n, &CapturedStp::onPkt, &CapturedStp::onAck, &host_cap);
    assert(host_cap.pkts.size() == 1U);
    assert(host_cap.pkts[0].ch == MTK_STP_CH_BT);
    // Piggybacked ACK in fw_frame also released host_stp window!
    assert(host_stp.winspace == MTK_STP_WINSIZE);

    struct mtk_hci_h4_framer h4;
    mtk_hci_h4_init(&h4);
    std::vector<std::vector<uint8_t>> host_evts;
    mtk_hci_h4_feed(&h4, host_cap.pkts[0].data.data(), host_cap.pkts[0].data.size(),
                    [](void *c, const uint8_t *p, size_t l) {
                        static_cast<std::vector<std::vector<uint8_t>> *>(c)->emplace_back(p, p + l);
                    }, &host_evts);
    assert(host_evts.size() == 1U);
    uint8_t num = 0, st = 0xFF;
    uint16_t op = 0;
    assert(mtk_hci_parse_cmd_complete(host_evts[0].data(), host_evts[0].size(),
                                      &num, &op, &st, nullptr, nullptr));
    assert(num == 1U && op == MTK_HCI_OP_RESET && st == MTK_HCI_STATUS_SUCCESS);
}

void test_bdaddr_file_parser() {
    uint8_t mac[6] = {};
    uint8_t lsb[6] = {};
    uint8_t back[6] = {};

    // 1. Raw 6-byte MSB binary BT_Addr
    const uint8_t bin_good[6] = { 0x02, 0x67, 0x89, 0x11, 0x22, 0x33 };
    assert(mtk_hci_parse_bdaddr_file(bin_good, sizeof(bin_good), mac));
    assert(memcmp(mac, bin_good, 6U) == 0);
    mtk_hci_mac_msb_to_bdaddr_lsb(mac, lsb);
    assert(lsb[0] == 0x33 && lsb[1] == 0x22 && lsb[5] == 0x02);
    mtk_hci_bdaddr_lsb_to_mac_msb(lsb, back);
    assert(memcmp(back, mac, 6U) == 0);

    // 2. Stock CPDAY11 6,138-byte /APCFG/APRDEB/BT_Addr binary blob (first 6 B = MAC)
    std::vector<uint8_t> nvdata_blob(6138U, 0x00U);
    memcpy(nvdata_blob.data(), bin_good, 6U);
    nvdata_blob[6] = 0x5AU;
    memset(mac, 0, sizeof(mac));
    assert(mtk_hci_parse_bdaddr_file(nvdata_blob.data(), nvdata_blob.size(), mac));
    assert(memcmp(mac, bin_good, 6U) == 0);

    // 3. ASCII colon-separated & bare hex
    const char *ascii1 = "AA:BB:CC:11:22:33\n";
    assert(mtk_hci_parse_bdaddr_file(reinterpret_cast<const uint8_t *>(ascii1),
                                     strlen(ascii1), mac));
    const uint8_t exp1[6] = { 0xAA, 0xBB, 0xCC, 0x11, 0x22, 0x33 };
    assert(memcmp(mac, exp1, 6U) == 0);

    const char *ascii2 = "026789abcdef";
    assert(mtk_hci_parse_bdaddr_file(reinterpret_cast<const uint8_t *>(ascii2),
                                     strlen(ascii2), mac));
    const uint8_t exp2[6] = { 0x02, 0x67, 0x89, 0xAB, 0xCD, 0xEF };
    assert(memcmp(mac, exp2, 6U) == 0);

    // 3. Invalid all-00 / all-FF rejected
    const uint8_t bad0[6] = { 0, 0, 0, 0, 0, 0 };
    const uint8_t badf[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    assert(!mtk_hci_parse_bdaddr_file(bad0, 6U, mac));
    assert(!mtk_hci_parse_bdaddr_file(badf, 6U, mac));
    const char *bad_ascii = "00:00:00:00:00:00";
    assert(!mtk_hci_parse_bdaddr_file(reinterpret_cast<const uint8_t *>(bad_ascii),
                                      strlen(bad_ascii), mac));
}

void test_21h461_hci_quirks_and_coex() {
    struct mtk_hci_quirk_state q;
    struct mtk_hci_controller_info info {};
    mtk_hci_quirk_init(&q, true);

    uint8_t out_tx[64] = {};
    uint8_t synth[64] = {};
    uint8_t out_rx[64] = {};
    size_t tx_len = 0, synth_len = 0, rx_len = 0;

    // 1. MT6631 broken 0x0C77 -> synthetic Command Complete (Unknown Command 0x01)
    uint8_t cmd_0c77[4] = { 0x01, 0x77, 0x0C, 0x00 };
    assert(mtk_hci_filter_tx_cmd(&q, cmd_0c77, sizeof(cmd_0c77),
                                 out_tx, sizeof(out_tx), &tx_len,
                                 synth, sizeof(synth), &synth_len) == MTK_HCI_TX_SYNTH_REPLY);
    assert(synth_len == 7U && synth[4] == 0x77U && synth[5] == 0x0CU && synth[6] == 0x01U);
    assert(q.sync_train_intercepts == 1U);

    // 2. Extended Features Page 2 (0x1004): mask LMP_SYNC_TRAIN | LMP_SYNC_SCAN (bits 2..3),
    //    preserve Secure Connections Controller bit (byte 1 bit 0 = 0x01)
    const uint8_t ext_p2_extra[10] = { 2U, 2U, 0x0DU, 0x01U, 0, 0, 0, 0, 0, 0 };
    uint8_t ext_p2_evt[32] = {};
    size_t ext_p2_len = 0;
    assert(mtk_hci_build_cmd_complete(MTK_HCI_OP_READ_LOCAL_EXT_FEAT, 0x00U,
                                      ext_p2_extra, sizeof(ext_p2_extra),
                                      ext_p2_evt, sizeof(ext_p2_evt), &ext_p2_len));
    assert(mtk_hci_filter_rx_evt(&q, &info, ext_p2_evt, ext_p2_len,
                                 out_rx, sizeof(out_rx), &rx_len));
    assert(out_rx[9] == 0x01U);  // bits 2 & 3 cleared, bit 0 kept!
    assert(out_rx[10] == 0x01U); // byte 1 preserved!
    assert(q.ext_feat_p2_masked == 1U);

    // Page 1 must NOT be masked
    const uint8_t ext_p1_extra[10] = { 1U, 2U, 0x0FU, 0, 0, 0, 0, 0, 0, 0 };
    assert(mtk_hci_build_cmd_complete(MTK_HCI_OP_READ_LOCAL_EXT_FEAT, 0x00U,
                                      ext_p1_extra, sizeof(ext_p1_extra),
                                      ext_p2_evt, sizeof(ext_p2_evt), &ext_p2_len));
    assert(mtk_hci_filter_rx_evt(&q, &info, ext_p2_evt, ext_p2_len,
                                 out_rx, sizeof(out_rx), &rx_len));
    assert(out_rx[9] == 0x0FU);
    assert(q.ext_feat_p2_masked == 1U);

    // 3. Broadcom 0xFC01 Write_BD_ADDR -> remapped to MTK 0xFC1A and reply restored to 0xFC01
    const uint8_t bcm_bd[10] = { 0x01, 0x01, 0xFC, 0x06, 0x11, 0x22, 0x33, 0x44, 0x55, 0x02 };
    assert(mtk_hci_filter_tx_cmd(&q, bcm_bd, sizeof(bcm_bd),
                                 out_tx, sizeof(out_tx), &tx_len,
                                 synth, sizeof(synth), &synth_len) == MTK_HCI_TX_REWRITTEN);
    assert(tx_len == 10U && out_tx[1] == 0x1AU && out_tx[2] == 0xFCU);
    assert(q.pending_bcm_bdaddr_remap && q.bcm_bdaddr_remaps == 1U);

    uint8_t mtk_cc[16] = {};
    size_t mtk_cc_len = 0;
    assert(mtk_hci_build_cmd_complete(MTK_HCI_OP_SET_BDADDR, 0x00U, nullptr, 0U,
                                      mtk_cc, sizeof(mtk_cc), &mtk_cc_len));
    assert(mtk_hci_filter_rx_evt(&q, &info, mtk_cc, mtk_cc_len,
                                 out_rx, sizeof(out_rx), &rx_len));
    assert(out_rx[4] == 0x01U && out_rx[5] == 0xFCU && !q.pending_bcm_bdaddr_remap);

    // 4. Broadcom UART baudrate (0xFC18) & sleep mode (0xFC27) emulated cleanly
    const uint8_t bcm_baud[10] = { 0x01, 0x18, 0xFC, 0x06, 0, 0, 0xC0, 0xC6, 0x2D, 0 };
    assert(mtk_hci_filter_tx_cmd(&q, bcm_baud, sizeof(bcm_baud),
                                 out_tx, sizeof(out_tx), &tx_len,
                                 synth, sizeof(synth), &synth_len) == MTK_HCI_TX_SYNTH_REPLY);
    assert(synth[4] == 0x18U && synth[5] == 0xFCU && synth[6] == 0x00U);
    assert(q.bcm_uart_emulated == 1U);

    // 5. 2.4 GHz Wi-Fi/BT Coex LE Scan clamping (0x200B & 0x2041)
    // Legacy LE_Set_Scan_Parameters with 100% duty cycle (interval=0x0020, window=0x0020)
    const uint8_t le_scan[11] = {
        0x01, 0x0B, 0x20, 0x07,
        0x01,       // active scan
        0x20, 0x00, // interval 20 ms (< 30 ms floor)
        0x20, 0x00, // window 20 ms (100% duty!)
        0x01, 0x00
    };
    // With Wi-Fi idle -> pass untouched
    q.wifi_coex_active = false;
    assert(mtk_hci_filter_tx_cmd(&q, le_scan, sizeof(le_scan),
                                 out_tx, sizeof(out_tx), &tx_len,
                                 synth, sizeof(synth), &synth_len) == MTK_HCI_TX_PASS);

    // With Wi-Fi active -> clamped to interval >= 0x0030 and window <= interval/2
    q.wifi_coex_active = true;
    assert(mtk_hci_filter_tx_cmd(&q, le_scan, sizeof(le_scan),
                                 out_tx, sizeof(out_tx), &tx_len,
                                 synth, sizeof(synth), &synth_len) == MTK_HCI_TX_REWRITTEN);
    uint16_t ci = static_cast<uint16_t>(out_tx[5] | (static_cast<uint16_t>(out_tx[6]) << 8));
    uint16_t cw = static_cast<uint16_t>(out_tx[7] | (static_cast<uint16_t>(out_tx[8]) << 8));
    assert(ci >= MTK_COEX_LE_SCAN_MIN_INTERVAL && cw <= (ci >> 1));

    // Extended LE_Set_Extended_Scan_Parameters (0x2041) with 1M + Coded PHYs (0x05)
    const uint8_t ext_scan[17] = {
        0x01, 0x41, 0x20, 0x0D,
        0x01, 0x00, 0x05,             // own, filter, phys=1M|Coded
        0x01, 0x60, 0x00, 0x60, 0x00, // 1M: interval=0x60, window=0x60 (100% duty!)
        0x01, 0x80, 0x00, 0x70, 0x00  // Coded: interval=0x80, window=0x70
    };
    assert(mtk_hci_filter_tx_cmd(&q, ext_scan, sizeof(ext_scan),
                                 out_tx, sizeof(out_tx), &tx_len,
                                 synth, sizeof(synth), &synth_len) == MTK_HCI_TX_REWRITTEN);
    uint16_t w1m = static_cast<uint16_t>(out_tx[10] | (static_cast<uint16_t>(out_tx[11]) << 8));
    uint16_t wcoded = static_cast<uint16_t>(out_tx[15] | (static_cast<uint16_t>(out_tx[16]) << 8));
    assert(w1m <= MTK_COEX_LE_SCAN_MAX_WINDOW && wcoded <= MTK_COEX_LE_SCAN_MAX_WINDOW);
    assert(q.le_scan_clamped == 2U);

    // 6. Controller metadata capture on LE_Read_Buffer_Size (0x2002) & Read_BD_ADDR (0x1009)
    const uint8_t le_buf_extra[3] = { 0xFB, 0x00, 0x08 }; // MTU=251, 8 pkts
    uint8_t le_evt[16] = {};
    size_t le_len = 0;
    assert(mtk_hci_build_cmd_complete(MTK_HCI_OP_LE_READ_BUFFER_SIZE, 0x00U,
                                      le_buf_extra, 3U, le_evt, sizeof(le_evt), &le_len));
    assert(mtk_hci_filter_rx_evt(&q, &info, le_evt, le_len, out_rx, sizeof(out_rx), &rx_len));
    assert(info.le_buf_valid && info.le_acl_pkt_len == 251U && info.le_acl_total_pkts == 8U);

    const uint8_t bd_extra[6] = { 0x33, 0x22, 0x11, 0x89, 0x67, 0x02 };
    assert(mtk_hci_build_cmd_complete(MTK_HCI_OP_READ_BD_ADDR, 0x00U,
                                      bd_extra, 6U, le_evt, sizeof(le_evt), &le_len));
    assert(mtk_hci_filter_rx_evt(&q, &info, le_evt, le_len, out_rx, sizeof(out_rx), &rx_len));
    assert(info.bdaddr_valid && memcmp(info.bdaddr_lsb, bd_extra, 6U) == 0);
}

void test_phase2_controller_init_sequence_loopback() {
    // Simulate full Phase-2 HCI init over BTIF APDMA + STP Full:
    // HCI_Reset -> MTK_SET_BDADDR -> Read_Local_Version -> Read_BD_ADDR -> LE_Read_Buffer_Size
    SimBtifHw hw;
    auto ops = hw.makeOps();
    struct mtk_btif_dev dev;
    mtk_btif_dev_reset(&dev, &ops, &hw);
    assert(mtk_btif_init_pio(&dev));

    uint8_t tx_ring[512] = {}, rx_ring[512] = {};
    hw.tx_vff.ring = tx_ring;
    hw.rx_vff.ring = rx_ring;
    assert(mtk_btif_init_dma(&dev, tx_ring, 0x80000000ULL, rx_ring, 0x80002000ULL, 512U));

    struct mtk_stp_ctx host_stp, fw_stp;
    mtk_stp_init(&host_stp, MTK_STP_MODE_FULL);
    mtk_stp_init(&fw_stp, MTK_STP_MODE_FULL);

    struct mtk_hci_quirk_state quirks;
    struct mtk_hci_controller_info info {};
    mtk_hci_quirk_init(&quirks, true);

    const uint8_t factory_mac[6] = { 0x02, 0x67, 0x89, 0x11, 0x55, 0xAA };
    uint8_t bd_lsb[6];
    mtk_hci_mac_msb_to_bdaddr_lsb(factory_mac, bd_lsb);

    uint8_t cmds[5][16] = {};
    size_t clens[5] = {};
    assert(mtk_hci_build_reset(cmds[0], 16U, &clens[0]));
    assert(mtk_hci_build_mtk_set_bdaddr(bd_lsb, cmds[1], 16U, &clens[1]));
    assert(mtk_hci_build_read_local_version(cmds[2], 16U, &clens[2]));
    assert(mtk_hci_build_read_bdaddr(cmds[3], 16U, &clens[3]));
    assert(mtk_hci_build_le_read_buffer_size(cmds[4], 16U, &clens[4]));

    uint8_t programmed_bd[6] = {};
    for (int step = 0; step < 5; ++step) {
        uint8_t stp_tx[64] = {};
        size_t stp_tx_len = 0;
        hw.dma_tx_drained.clear();
        assert(mtk_stp_encode_full(&host_stp, MTK_STP_CH_BT, cmds[step], clens[step],
                                   stp_tx, sizeof(stp_tx), &stp_tx_len));
        assert(mtk_btif_write(&dev, stp_tx, stp_tx_len) == stp_tx_len);

        CapturedStp fw_cap;
        mtk_stp_rx_feed(&fw_stp, hw.dma_tx_drained.data(), hw.dma_tx_drained.size(),
                        &CapturedStp::onPkt, &CapturedStp::onAck, &fw_cap);
        assert(fw_cap.pkts.size() == 1U && fw_cap.pkts[0].ch == MTK_STP_CH_BT);
        const auto &c = fw_cap.pkts[0].data;
        uint16_t op = static_cast<uint16_t>(c[1] | (static_cast<uint16_t>(c[2]) << 8));

        uint8_t evt[32] = {};
        size_t evt_len = 0;
        if (op == MTK_HCI_OP_SET_BDADDR) {
            memcpy(programmed_bd, c.data() + 4, 6U);
            assert(mtk_hci_build_cmd_complete(op, 0x00U, nullptr, 0U, evt, sizeof(evt), &evt_len));
        } else if (op == MTK_HCI_OP_READ_LOCAL_VERSION) {
            const uint8_t v[8] = { 0x0CU, 0x31, 0x66, 0x0CU, 0x46, 0x00, 0x02, 0x22 };
            assert(mtk_hci_build_cmd_complete(op, 0x00U, v, 8U, evt, sizeof(evt), &evt_len));
        } else if (op == MTK_HCI_OP_READ_BD_ADDR) {
            assert(mtk_hci_build_cmd_complete(op, 0x00U, programmed_bd, 6U, evt, sizeof(evt), &evt_len));
        } else if (op == MTK_HCI_OP_LE_READ_BUFFER_SIZE) {
            const uint8_t b[3] = { 0xFB, 0x00, 0x10 };
            assert(mtk_hci_build_cmd_complete(op, 0x00U, b, 3U, evt, sizeof(evt), &evt_len));
        } else {
            assert(mtk_hci_build_cmd_complete(op, 0x00U, nullptr, 0U, evt, sizeof(evt), &evt_len));
        }

        uint8_t fw_frame[64] = {};
        size_t fw_frame_len = 0;
        assert(mtk_stp_encode_full(&fw_stp, MTK_STP_CH_BT, evt, evt_len,
                                   fw_frame, sizeof(fw_frame), &fw_frame_len));
        hw.pushRxVff(fw_frame, fw_frame_len);

        uint8_t rx_raw[64] = {};
        size_t rx_n = mtk_btif_read(&dev, rx_raw, sizeof(rx_raw));
        assert(rx_n == fw_frame_len);

        CapturedStp host_cap;
        mtk_stp_rx_feed(&host_stp, rx_raw, rx_n, &CapturedStp::onPkt, &CapturedStp::onAck, &host_cap);
        assert(host_cap.pkts.size() == 1U);
        uint8_t filtered[64] = {};
        size_t flen = 0;
        assert(mtk_hci_filter_rx_evt(&quirks, &info,
                                     host_cap.pkts[0].data.data(), host_cap.pkts[0].data.size(),
                                     filtered, sizeof(filtered), &flen));
    }

    assert(info.version_valid && info.version.manufacturer == 0x0046U && info.version.hci_version == 0x0CU);
    assert(info.bdaddr_valid && memcmp(info.bdaddr_lsb, bd_lsb, 6U) == 0);
    assert(info.le_buf_valid && info.le_acl_pkt_len == 251U && info.le_acl_total_pkts == 16U);
    assert(host_stp.winspace == MTK_STP_WINSIZE);
}

} // namespace

int main() {
    test_qemu_guard();
    test_btif_pio_and_wakeup();
    test_apdma_vff_wrap_and_flush();
    test_crc16_arc();
    test_stp_mandatory_and_full();
    test_wmt_and_h4_hci();
    test_end_to_end_btif_stp_h4_loopback();
    test_bdaddr_file_parser();
    test_21h461_hci_quirks_and_coex();
    test_phase2_controller_init_sequence_loopback();
    std::printf("NativeMtkBluetooth MtkBtifHci host tests: ALL 10 SUITES PASSED\n");
    return 0;
}
