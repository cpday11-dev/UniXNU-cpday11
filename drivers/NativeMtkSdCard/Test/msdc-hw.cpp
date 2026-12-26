// Host C++20 ASan+UBSan verification suite for MtkMsdcHw.h (MT6789 MSDC1 MicroSD).
// Covers:
//   1. QEMU / dead-bus guard (0xFFFFFFFF and all-0x00000000 -> 0 MMIO writes)
//   2. Clock ungate (CLK_CFG_7 + IFRAO1), GPIO7/71-76 pinmux, PMIC VMCH/VMC rails
//   3. Exact 12-bit MSDC clock divider calculation (400 kHz, 25 MHz, 50 MHz, 104 MHz, 208 MHz)
//   4. MSDC1 hardware init (mt8183_compat PATCH_BIT0/1/2 + 64G + EMMC_TOP_CONTROL/CMD)
//   5. 36-bit GPD + BD DMA descriptor checksums and high-4-bit address packing
//   6. Full SDHC (CSD v2.0, High-Speed 50 MHz, 4-bit) & SDSC (CSD v1.0, byte-addressed) enumeration
//   7. PIO single/multi-block read/write + 36-bit GPD/BD DMA single/multi-block read/write
//   8. Hot-plug card-detect GPIO7 polarity, write-protect rejection, bounds & CRC error recovery

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <vector>

#include "../MtkMsdcHw.h"

namespace {

struct SimMsdcHw {
    bool qemu_ff = false;
    bool dead_zero = false;
    bool inject_dat_crc_err = false;
    uint32_t write_count = 0;
    uint32_t gated_core_reads = 0;

    // Clocks & GPIO
    uint32_t top_cfg7 = MTK_TOP_MSDC30_1_CG_BIT;
    uint32_t top_upd0 = 0;
    uint32_t infra_cg1 = MTK_INFRA_CG1_MSDC1_BIT | MTK_INFRA_CG1_MSDC1_SRC_BIT | 1U;
    uint32_t gpio_dir0 = (1U << MTK_MSDC1_CD_GPIO);
    uint32_t gpio_din0 = (1U << MTK_MSDC1_CD_GPIO); // Card inserted (high)
    uint32_t gpio_mode0 = 0xF0000000U;
    uint32_t gpio_mode8 = 0U;
    uint32_t gpio_mode9 = 0U;

    // PMIC shadow registers
    std::unordered_map<uint16_t, uint16_t> pmic;

    // MSDC1 core & top registers
    uint32_t msdc_cfg = MSDC_CFG_CKSTB;
    uint32_t msdc_iocon = 0;
    uint32_t msdc_ps = MSDC_PS_CDEN;
    uint32_t msdc_int = 0;
    uint32_t msdc_inten = 0;
    uint32_t sdc_cfg = SDC_CFG_INSWKUP;
    uint32_t sdc_arg = 0;
    uint32_t sdc_blk_num = 0;
    uint32_t sdc_resp[4] = {};
    uint32_t dma_sa_h4 = 0;
    uint32_t dma_sa = 0;
    uint32_t dma_ctrl = 0;
    uint32_t dma_cfg = 0;
    uint32_t pb0 = 0, pb1 = 0, pb2 = 0;
    uint32_t emmc50_cfg0 = 0, emmc50_cfg2 = 0, sdc_fifo_cfg = 0xFFFFFFFFU;
    uint32_t top_ctl = 0, top_cmd = 0;

    // Simulated SD card backing store & state
    bool card_sdhc = true;
    bool card_hs = true;
    bool card_wp = false;
    uint16_t card_rca = 0x1234U;
    uint32_t acmd41_polls = 0;
    bool app_cmd_next = false;
    uint8_t card_bus_width = 1;
    std::vector<uint8_t> storage; // 256 blocks = 128 KiB

    // Active PIO/DMA transfer state
    bool xfer_active = false;
    bool xfer_write = false;
    uint64_t xfer_byte_off = 0;
    uint32_t xfer_bytes_total = 0;
    uint32_t xfer_bytes_done = 0;
    std::deque<uint8_t> pio_rx_fifo;
    std::vector<uint8_t> pio_tx_buf;

    // Host memory pointer mapping for simulated 36-bit GPD/BD DMA
    struct mtk_msdc_gpd *host_gpd = nullptr;
    uint64_t host_gpd_pa = 0;
    struct mtk_msdc_bd *host_bd = nullptr;
    uint64_t host_bd_pa = 0;
    uint8_t *host_dma_buf = nullptr;
    uint64_t host_dma_pa = 0;

    SimMsdcHw() : storage(256U * MTK_SD_BLOCK_SIZE, 0U) {
        pmic[MTK_PMIC_LDO_VMC_CON0] = 0U;
        pmic[MTK_PMIC_LDO_VMCH_CON0] = 0U;
        pmic[MTK_PMIC_VMC_ANA_CON0] = 0U;
        pmic[MTK_PMIC_VMCH_ANA_CON0] = 0U;
        for (size_t i = 0; i < storage.size(); ++i) {
            storage[i] = static_cast<uint8_t>((i * 37U + 11U) & 0xFFU);
        }
    }

    void handleCmd(uint32_t rawcmd) {
        uint8_t op = static_cast<uint8_t>(rawcmd & 0x3FU);
        uint32_t blklen = (rawcmd >> SDC_CMD_BLKLEN_SHIFT) & 0xFFFU;
        bool is_write = (rawcmd & SDC_CMD_RW_WRITE) != 0U;
        bool has_data = (rawcmd & (SDC_CMD_DTYPE_SINGLE | SDC_CMD_DTYPE_MULTI)) != 0U;

        sdc_resp[0] = sdc_resp[1] = sdc_resp[2] = sdc_resp[3] = 0U;
        msdc_int |= MSDC_INT_CMDRDY;

        if (app_cmd_next) {
            app_cmd_next = false;
            if (op == SD_ACMD_SD_SEND_OP_COND) {
                acmd41_polls++;
                if (acmd41_polls >= 2U) {
                    sdc_resp[0] = SD_OCR_BUSY | SD_OCR_VDD_WINDOW | (card_sdhc ? SD_OCR_HCS : 0U);
                } else {
                    sdc_resp[0] = SD_OCR_VDD_WINDOW;
                }
                return;
            }
            if (op == SD_ACMD_SET_BUS_WIDTH) {
                card_bus_width = (sdc_arg == 2U) ? 4U : 1U;
                sdc_resp[0] = 0x00000900U;
                return;
            }
        }

        switch (op) {
        case SD_CMD_GO_IDLE_STATE:
            acmd41_polls = 0U;
            card_bus_width = 1U;
            break;
        case SD_CMD_SEND_IF_COND:
            sdc_resp[0] = sdc_arg & 0xFFFU;
            break;
        case SD_CMD_APP_CMD:
            app_cmd_next = true;
            sdc_resp[0] = 0x00000020U;
            break;
        case SD_CMD_ALL_SEND_CID:
            // MID=0x03 (SanDisk), OID="SD", PNM="CP11X", PRV=0x85 (8.5), PSN=0xAABBCCDD
            sdc_resp[3] = (0x03U << 24) | (static_cast<uint32_t>('S') << 16) |
                          (static_cast<uint32_t>('D') << 8) | static_cast<uint32_t>('C');
            sdc_resp[2] = (static_cast<uint32_t>('P') << 24) | (static_cast<uint32_t>('1') << 16) |
                          (static_cast<uint32_t>('1') << 8) | static_cast<uint32_t>('X');
            sdc_resp[1] = (0x85U << 24) | (0xAABBCCU);
            sdc_resp[0] = (0xDDU << 24);
            break;
        case SD_CMD_SEND_RELATIVE_ADDR:
            sdc_resp[0] = (static_cast<uint32_t>(card_rca) << 16) | 0x0500U;
            break;
        case SD_CMD_SEND_CSD:
            if (card_sdhc) {
                // CSD v2.0: csd_struct=1, C_SIZE=61439 -> (61439+1)*1024 = 62,914,560 blocks (~30 GiB)
                // Keep smaller (256 blocks? CSD v2 min is 1024 blocks for C_SIZE=0 -> 512 KiB!)
                // Use C_SIZE=0 -> 1024 blocks (we still only read/write within 0..255 in tests)
                sdc_resp[3] = (1U << 30);
                sdc_resp[2] = 0U;
                sdc_resp[1] = (0U << 16); // C_SIZE = 0 -> 1024 blocks
                sdc_resp[0] = card_wp ? (1U << 12) : 0U;
            } else {
                // CSD v1.0: csd_struct=0, READ_BL_LEN=9 (512B), C_SIZE=63, C_SIZE_MULT=0 -> (63+1)*4 = 256 blocks
                sdc_resp[3] = 0U;
                sdc_resp[2] = (9U << 16) | (63U >> 2);
                sdc_resp[1] = ((63U & 3U) << 30) | (0U << 15);
                sdc_resp[0] = card_wp ? (1U << 12) : 0U;
            }
            break;
        case SD_CMD_SELECT_CARD:
        case SD_CMD_SET_BLOCKLEN:
        case SD_CMD_STOP_TRANSMISSION:
            sdc_resp[0] = 0x00000900U;
            break;
        case SD_CMD_SWITCH_FUNC:
            sdc_resp[0] = 0x00000900U;
            if (has_data && (msdc_cfg & MSDC_CFG_PIO) != 0U) {
                pio_rx_fifo.clear();
                for (uint32_t i = 0; i < 64U; ++i) {
                    pio_rx_fifo.push_back((i == 16U && card_hs) ? 0x01U : 0x00U);
                }
                xfer_active = true;
                xfer_write = false;
                xfer_bytes_total = 64U;
                xfer_bytes_done = 0U;
            }
            break;
        case SD_CMD_READ_SINGLE_BLOCK:
        case SD_CMD_READ_MULTIPLE_BLOCK:
        case SD_CMD_WRITE_SINGLE_BLOCK:
        case SD_CMD_WRITE_MULTIPLE_BLOCK:
            sdc_resp[0] = 0x00000900U;
            xfer_active = true;
            xfer_write = is_write;
            xfer_byte_off = card_sdhc ? (static_cast<uint64_t>(sdc_arg) * MTK_SD_BLOCK_SIZE)
                                      : static_cast<uint64_t>(sdc_arg);
            xfer_bytes_total = sdc_blk_num * blklen;
            xfer_bytes_done = 0U;
            if (!is_write && (msdc_cfg & MSDC_CFG_PIO) != 0U) {
                pio_rx_fifo.clear();
                for (uint32_t i = 0; i < xfer_bytes_total; ++i) {
                    pio_rx_fifo.push_back(storage[xfer_byte_off + i]);
                }
            } else if (is_write && (msdc_cfg & MSDC_CFG_PIO) != 0U) {
                pio_tx_buf.clear();
            }
            break;
        default:
            break;
        }
    }

    void runDma() {
        assert(xfer_active);
        if (inject_dat_crc_err) {
            msdc_int |= MSDC_INT_DATCRCERR;
            xfer_active = false;
            return;
        }
        uint64_t gpd_pa = (static_cast<uint64_t>(dma_sa_h4 & 0xFU) << 32) | dma_sa;
        assert(gpd_pa == host_gpd_pa && host_gpd != nullptr && host_bd != nullptr);

        // Verify GPD & BD checksums (sum of all 16 bytes mod 256 == 0xFF when checksum included!)
        assert((host_gpd[0].gpd_info & (GPDMA_DESC_HWO | GPDMA_DESC_BDP)) ==
               (GPDMA_DESC_HWO | GPDMA_DESC_BDP));
        assert(mtk_msdc_dma_checksum(&host_gpd[0], 16U) == 0U);
        assert((host_gpd[1].gpd_info & GPDMA_DESC_HWO) == 0U);

        uint64_t bd_pa = (static_cast<uint64_t>((host_gpd[0].gpd_info >> 28) & 0xFU) << 32) |
                         host_gpd[0].ptr;
        assert(bd_pa == host_bd_pa);
        assert((host_bd[0].bd_info & BDMA_DESC_EOL) != 0U);
        assert(mtk_msdc_dma_checksum(&host_bd[0], 16U) == 0U);

        uint64_t data_pa = (static_cast<uint64_t>((host_bd[0].bd_info >> 28) & 0xFU) << 32) |
                           host_bd[0].ptr;
        uint32_t data_len = host_bd[0].bd_data_len & BDMA_DESC_BUFLEN_EXT_MASK;
        assert(data_pa == host_dma_pa && data_len == xfer_bytes_total);

        if (xfer_write) {
            memcpy(&storage[xfer_byte_off], host_dma_buf, data_len);
        } else {
            memcpy(host_dma_buf, &storage[xfer_byte_off], data_len);
        }
        msdc_int |= MSDC_INT_XFER_COMPL | MSDC_INT_DXFER_DONE;
        xfer_active = false;
    }

    static uint32_t read32(void *ctx, uint32_t region, uint32_t off) {
        auto *s = static_cast<SimMsdcHw *>(ctx);
        if (s->qemu_ff) return 0xFFFFFFFFU;
        if (s->dead_zero) return 0U;

        if (region == MTK_MSDC_REG_TOPCKGEN) {
            if (off == MTK_TOP_CLK_CFG_7) return s->top_cfg7;
            return 0U;
        }
        if (region == MTK_MSDC_REG_INFRACFG) {
            if (off == MTK_INFRA_CG1_STA) return s->infra_cg1;
            return 0U;
        }
        if (region == MTK_MSDC_REG_GPIO) {
            if (off == MTK_GPIO_DIN0) return s->gpio_din0;
            if (off == MTK_GPIO_MODE0) return s->gpio_mode0;
            if (off == MTK_GPIO_MODE8) return s->gpio_mode8;
            if (off == MTK_GPIO_MODE9) return s->gpio_mode9;
            return 0U;
        }
        if (region == MTK_MSDC_REG_TOP) {
            if (off == EMMC_TOP_CONTROL) return s->top_ctl;
            if (off == EMMC_TOP_CMD) return s->top_cmd;
            return 0U;
        }
        if (region == MTK_MSDC_REG_CORE) {
            if ((s->infra_cg1 & MTK_INFRA_CG1_MSDC1_BIT) != 0U ||
                (s->top_cfg7 & MTK_TOP_MSDC30_1_CG_BIT) != 0U) {
                s->gated_core_reads++;
                return 0xFFFFFFFFU;
            }
            switch (off) {
            case MSDC_CFG: return s->msdc_cfg;
            case MSDC_IOCON: return s->msdc_iocon;
            case MSDC_PS: return s->msdc_ps;
            case MSDC_INT: return s->msdc_int;
            case MSDC_INTEN: return s->msdc_inten;
            case MSDC_FIFOCS: {
                uint32_t rxc = static_cast<uint32_t>(s->pio_rx_fifo.size());
                if (rxc > MSDC_FIFO_DEPTH_BYTES) rxc = MSDC_FIFO_DEPTH_BYTES;
                return rxc;
            }
            case MSDC_RXDATA: {
                uint32_t w = 0U;
                for (unsigned b = 0U; b < 4U && !s->pio_rx_fifo.empty(); ++b) {
                    w |= static_cast<uint32_t>(s->pio_rx_fifo.front()) << (b * 8U);
                    s->pio_rx_fifo.pop_front();
                    s->xfer_bytes_done++;
                }
                if (s->xfer_active && s->xfer_bytes_done >= s->xfer_bytes_total) {
                    s->msdc_int |= MSDC_INT_XFER_COMPL;
                    s->xfer_active = false;
                }
                return w;
            }
            case SDC_CFG: return s->sdc_cfg;
            case SDC_STS: return 0U;
            case SDC_RESP0: return s->sdc_resp[0];
            case SDC_RESP1: return s->sdc_resp[1];
            case SDC_RESP2: return s->sdc_resp[2];
            case SDC_RESP3: return s->sdc_resp[3];
            case MSDC_DMA_CTRL: return s->dma_ctrl;
            case MSDC_DMA_CFG: return s->dma_cfg;
            case MSDC_PATCH_BIT0: return s->pb0;
            case MSDC_PATCH_BIT1: return s->pb1;
            case MSDC_PATCH_BIT2: return s->pb2;
            case EMMC50_CFG0: return s->emmc50_cfg0;
            case EMMC50_CFG2: return s->emmc50_cfg2;
            case SDC_FIFO_CFG: return s->sdc_fifo_cfg;
            default: return 0U;
            }
        }
        return 0xFFFFFFFFU;
    }

    static void write32(void *ctx, uint32_t region, uint32_t off, uint32_t val) {
        auto *s = static_cast<SimMsdcHw *>(ctx);
        s->write_count++;

        if (region == MTK_MSDC_REG_TOPCKGEN) {
            if (off == MTK_TOP_CLK_CFG_7_CLR) s->top_cfg7 &= ~val;
            else if (off == MTK_TOP_CLK_CFG_7_SET) s->top_cfg7 |= val;
            else if (off == MTK_TOP_CLK_CFG_UPD0) s->top_upd0 = val;
            return;
        }
        if (region == MTK_MSDC_REG_INFRACFG) {
            if (off == MTK_INFRA_CG1_CLR) s->infra_cg1 &= ~val;
            else if (off == MTK_INFRA_CG1_SET) s->infra_cg1 |= val;
            return;
        }
        if (region == MTK_MSDC_REG_GPIO) {
            if (off == MTK_GPIO_DIR0_CLR) s->gpio_dir0 &= ~val;
            else if (off == MTK_GPIO_MODE0) s->gpio_mode0 = val;
            else if (off == MTK_GPIO_MODE8) s->gpio_mode8 = val;
            else if (off == MTK_GPIO_MODE9) s->gpio_mode9 = val;
            return;
        }
        if (region == MTK_MSDC_REG_TOP) {
            if (off == EMMC_TOP_CONTROL) s->top_ctl = val;
            else if (off == EMMC_TOP_CMD) s->top_cmd = val;
            return;
        }
        if (region == MTK_MSDC_REG_CORE) {
            if ((s->infra_cg1 & MTK_INFRA_CG1_MSDC1_BIT) != 0U ||
                (s->top_cfg7 & MTK_TOP_MSDC30_1_CG_BIT) != 0U) {
                s->gated_core_reads++;
                return;
            }
            switch (off) {
            case MSDC_CFG: s->msdc_cfg = (val & ~MSDC_CFG_RST) | MSDC_CFG_CKSTB; break;
            case MSDC_IOCON: s->msdc_iocon = val; break;
            case MSDC_PS: s->msdc_ps = val; break;
            case MSDC_INT: s->msdc_int &= ~val; break; // W1C
            case MSDC_INTEN: s->msdc_inten = val; break;
            case MSDC_FIFOCS:
                if ((val & MSDC_FIFOCS_CLR) != 0U) {
                    s->pio_rx_fifo.clear();
                    s->pio_tx_buf.clear();
                }
                break;
            case MSDC_TXDATA:
                s->pio_tx_buf.push_back(static_cast<uint8_t>(val & 0xFFU));
                s->pio_tx_buf.push_back(static_cast<uint8_t>((val >> 8) & 0xFFU));
                s->pio_tx_buf.push_back(static_cast<uint8_t>((val >> 16) & 0xFFU));
                s->pio_tx_buf.push_back(static_cast<uint8_t>((val >> 24) & 0xFFU));
                s->xfer_bytes_done += 4U;
                if (s->xfer_active && s->xfer_write && s->xfer_bytes_done >= s->xfer_bytes_total) {
                    if (s->inject_dat_crc_err) {
                        s->msdc_int |= MSDC_INT_DATCRCERR;
                    } else {
                        memcpy(&s->storage[s->xfer_byte_off], s->pio_tx_buf.data(), s->xfer_bytes_total);
                        s->msdc_int |= MSDC_INT_XFER_COMPL;
                    }
                    s->xfer_active = false;
                }
                break;
            case SDC_CFG: s->sdc_cfg = val; break;
            case SDC_ARG: s->sdc_arg = val; break;
            case SDC_BLK_NUM: s->sdc_blk_num = val; break;
            case SDC_CMD: s->handleCmd(val); break;
            case MSDC_DMA_SA_H4BIT: s->dma_sa_h4 = val; break;
            case MSDC_DMA_SA: s->dma_sa = val; break;
            case MSDC_DMA_CFG: s->dma_cfg = val & ~MSDC_DMA_CFG_STS; break;
            case MSDC_DMA_CTRL:
                /* START/STOP/RESUME are self-clearing trigger strobes in MTK MSDC */
                s->dma_ctrl = val & ~(MSDC_DMA_CTRL_START | MSDC_DMA_CTRL_STOP | MSDC_DMA_CTRL_RESUME);
                if ((val & MSDC_DMA_CTRL_START) != 0U) {
                    s->runDma();
                }
                break;
            case MSDC_PATCH_BIT0: s->pb0 = val; break;
            case MSDC_PATCH_BIT1: s->pb1 = val; break;
            case MSDC_PATCH_BIT2: s->pb2 = val; break;
            case EMMC50_CFG0: s->emmc50_cfg0 = val; break;
            case SDC_FIFO_CFG: s->sdc_fifo_cfg = val; break;
            default: break;
            }
        }
    }

    static bool pmicRead16(void *ctx, uint16_t reg, uint16_t *out) {
        auto *s = static_cast<SimMsdcHw *>(ctx);
        *out = s->pmic[reg];
        return true;
    }
    static bool pmicWrite16(void *ctx, uint16_t reg, uint16_t val) {
        auto *s = static_cast<SimMsdcHw *>(ctx);
        s->pmic[reg] = val;
        return true;
    }
    static void delayUs(void *, uint32_t) {}

    struct mtk_msdc_ops makeOps() {
        return { &SimMsdcHw::read32, &SimMsdcHw::write32,
                 &SimMsdcHw::pmicRead16, &SimMsdcHw::pmicWrite16, &SimMsdcHw::delayUs };
    }
};

void test_qemu_guard() {
    SimMsdcHw hw;
    auto ops = hw.makeOps();
    struct mtk_msdc_probe_diag diag {};

    hw.qemu_ff = true;
    assert(!mtk_msdc_probe_hw(&ops, &hw, &diag));
    assert(hw.write_count == 0U);

    hw.qemu_ff = false;
    hw.dead_zero = true;
    assert(!mtk_msdc_probe_hw(&ops, &hw, &diag));
    assert(hw.write_count == 0U);

    hw.dead_zero = false;
    assert(mtk_msdc_probe_hw(&ops, &hw, &diag));
    assert(hw.write_count == 0U);
    assert(hw.gated_core_reads == 0U);

    // Cold-boot clock-gated MSDC1 must still pass AO probe, and if core reads dead post-ungate,
    // mtk_msdc_init_hw() must cleanly re-gate clocks and fail.
    hw.msdc_cfg = 0U;
    hw.msdc_ps = 0U;
    struct mtk_msdc_dev dead_dev;
    mtk_msdc_dev_reset(&dead_dev, &ops, &hw);
    assert(!mtk_msdc_init_hw(&dead_dev));
    assert(!dead_dev.clocks_enabled);
    assert((hw.infra_cg1 & MTK_INFRA_CG1_MSDC1_BIT) != 0U);
    assert(hw.gated_core_reads == 0U);
}

void test_clock_divider_math() {
    uint32_t mode = 0, div = 0, actual = 0;

    // 208 MHz -> 400 kHz: div = ceil(208e6 / 1.6e6) = 130 -> actual = 52e6 / 130 = 400,000 Hz
    mtk_msdc_calc_clock_div(208000000U, 400000U, &mode, &div, &actual);
    assert(mode == 0U && div == 130U && actual == 400000U);

    // 208 MHz -> 25 MHz: div = ceil(208 / 100) = 3 -> actual = 17.33 MHz (<= 25 MHz!)
    mtk_msdc_calc_clock_div(208000000U, 25000000U, &mode, &div, &actual);
    assert(mode == 0U && div == 3U && actual <= 25000000U);

    // 208 MHz -> 50 MHz: div = ceil(208 / 200) = 2 -> actual = 26 MHz (<= 50 MHz!)
    mtk_msdc_calc_clock_div(208000000U, 50000000U, &mode, &div, &actual);
    assert(mode == 0U && div == 2U && actual <= 50000000U);

    // 208 MHz -> 104 MHz: div = 0 (src / 2)
    mtk_msdc_calc_clock_div(208000000U, 104000000U, &mode, &div, &actual);
    assert(mode == 0U && div == 0U && actual == 104000000U);

    // 208 MHz -> 208 MHz: mode = 1 (bypass)
    mtk_msdc_calc_clock_div(208000000U, 208000000U, &mode, &div, &actual);
    assert(mode == 1U && div == 0U && actual == 208000000U);
}

void test_sdhc_enum_pio_and_dma() {
    SimMsdcHw hw;
    auto ops = hw.makeOps();
    struct mtk_msdc_dev dev;
    mtk_msdc_dev_reset(&dev, &ops, &hw);

    assert(mtk_msdc_init_hw(&dev));
    assert((hw.infra_cg1 & (MTK_INFRA_CG1_MSDC1_BIT | MTK_INFRA_CG1_MSDC1_SRC_BIT)) == 0U);
    assert((hw.top_cfg7 & MTK_TOP_MSDC30_1_CG_BIT) == 0U);
    assert(((hw.top_cfg7 & MTK_TOP_MSDC30_1_SEL_MASK) >> MTK_TOP_MSDC30_1_SEL_SHIFT) ==
           MTK_TOP_MSDC30_1_PARENT_208M);
    assert((hw.gpio_dir0 & (1U << MTK_MSDC1_CD_GPIO)) == 0U);
    assert((hw.gpio_mode8 >> 28) == 1U);
    assert((hw.gpio_mode9 & 0xFFFFFU) == 0x11111U);
    assert((hw.pb2 & MSDC_PB2_SUPPORT_64G) != 0U);
    assert((hw.top_ctl & EMMC_TOP_CTL_SDC_RX_ENH_EN) != 0U);
    assert(mtk_msdc_card_present(&dev));

    assert(mtk_sd_enumerate_card(&dev));
    // Verify PMIC VMCH & VMC configured for 3.3 V and enabled
    assert((hw.pmic[MTK_PMIC_LDO_VMCH_CON0] & MTK_PMIC_LDO_EN_BIT) != 0U);
    assert((hw.pmic[MTK_PMIC_LDO_VMC_CON0] & MTK_PMIC_LDO_EN_BIT) != 0U);
    assert(((hw.pmic[MTK_PMIC_VMCH_ANA_CON0] & MTK_PMIC_VMCH_VSEL_MASK) >> 8) == MTK_PMIC_VMCH_SEL_3300MV);
    assert(((hw.pmic[MTK_PMIC_VMC_ANA_CON0] & MTK_PMIC_VMC_VSEL_MASK) >> 8) == MTK_PMIC_VMC_SEL_3300MV);

    assert(dev.card.initialized && dev.card.is_sdhc && dev.card.high_speed);
    assert(dev.card.bus_width == 4U && hw.card_bus_width == 4U);
    assert(dev.card.mid == 0x03U && strcmp(dev.card.oid, "SD") == 0);
    assert(strcmp(dev.card.pnm, "CP11X") == 0 && dev.card.prv_major == 8U && dev.card.prv_minor == 5U);
    assert(dev.card.psn == 0xAABBCCDDU);
    assert(dev.card.total_blocks == 1024ULL);

    // 1. PIO single & multi-block read/write
    uint8_t wr[4 * MTK_SD_BLOCK_SIZE];
    uint8_t rd[4 * MTK_SD_BLOCK_SIZE] = {};
    for (size_t i = 0; i < sizeof(wr); ++i) wr[i] = static_cast<uint8_t>((i ^ 0x5AU) & 0xFFU);

    assert(mtk_sd_write_blocks(&dev, 10U, 1U, wr));
    assert(mtk_sd_read_blocks(&dev, 10U, 1U, rd));
    assert(memcmp(wr, rd, MTK_SD_BLOCK_SIZE) == 0);

    assert(mtk_sd_write_blocks(&dev, 20U, 4U, wr));
    memset(rd, 0, sizeof(rd));
    assert(mtk_sd_read_blocks(&dev, 20U, 4U, rd));
    assert(memcmp(wr, rd, sizeof(wr)) == 0);
    assert(dev.pio_transfers >= 4U);

    // 2. 36-bit GPD/BD DMA single & multi-block read/write (upper 4 bits nonzero!)
    struct mtk_msdc_gpd gpds[2] = {};
    struct mtk_msdc_bd bd = {};
    uint8_t dma_buf[8 * MTK_SD_BLOCK_SIZE] = {};
    hw.host_gpd = gpds;
    hw.host_gpd_pa = 0x0000000280100000ULL;
    hw.host_bd = &bd;
    hw.host_bd_pa = 0x0000000280100100ULL;
    hw.host_dma_buf = dma_buf;
    hw.host_dma_pa = 0x0000000390200000ULL;

    mtk_msdc_set_dma_resources(&dev, gpds, hw.host_gpd_pa, &bd, hw.host_bd_pa,
                               dma_buf, hw.host_dma_pa, sizeof(dma_buf));
    assert(dev.dma_buf != nullptr);

    for (size_t i = 0; i < sizeof(wr); ++i) wr[i] = static_cast<uint8_t>((i * 7U + 3U) & 0xFFU);
    assert(mtk_sd_write_blocks(&dev, 30U, 4U, wr));
    memset(rd, 0, sizeof(rd));
    assert(mtk_sd_read_blocks(&dev, 30U, 4U, rd));
    assert(memcmp(wr, rd, sizeof(wr)) == 0);
    assert(dev.dma_transfers == 2U);

    // 3. Inject DMA CRC error -> fails cleanly & increments data_errors
    hw.inject_dat_crc_err = true;
    assert(!mtk_sd_read_blocks(&dev, 30U, 2U, rd));
    assert(dev.data_errors == 1U);
    hw.inject_dat_crc_err = false;

    // 4. Out-of-bounds rejected cleanly
    assert(!mtk_sd_read_blocks(&dev, 1024U, 1U, rd));
    assert(!mtk_sd_read_blocks(&dev, 1022U, 4U, rd));

    // 5. Card eject powers down VMC & VMCH rails
    mtk_sd_power_down_card(&dev);
    assert((hw.pmic[MTK_PMIC_LDO_VMC_CON0] & MTK_PMIC_LDO_EN_BIT) == 0U);
    assert((hw.pmic[MTK_PMIC_LDO_VMCH_CON0] & MTK_PMIC_LDO_EN_BIT) == 0U);
    assert(!dev.card.initialized);
    assert(hw.gated_core_reads == 0U);
}

void test_sdsc_and_write_protect_and_cd_polarity() {
    SimMsdcHw hw;
    hw.card_sdhc = false;
    hw.card_hs = false;
    hw.card_wp = true;
    auto ops = hw.makeOps();
    struct mtk_msdc_dev dev;
    mtk_msdc_dev_reset(&dev, &ops, &hw);

    assert(mtk_msdc_init_hw(&dev));
    assert(mtk_sd_enumerate_card(&dev));
    assert(!dev.card.is_sdhc && !dev.card.high_speed && dev.card.write_protected);
    assert(dev.card.total_blocks == 256ULL);

    // SDSC byte-addressed read succeeds, write rejected due to CSD write-protect
    uint8_t blk[MTK_SD_BLOCK_SIZE] = {};
    assert(mtk_sd_read_blocks(&dev, 5U, 1U, blk));
    assert(memcmp(blk, &hw.storage[5U * MTK_SD_BLOCK_SIZE], MTK_SD_BLOCK_SIZE) == 0);
    assert(!mtk_sd_write_blocks(&dev, 5U, 1U, blk));

    // Active-low CD polarity flip
    hw.gpio_din0 = 0U;
    assert(!mtk_msdc_card_present(&dev));
    dev.cd_active_low = true;
    assert(mtk_msdc_card_present(&dev));
}

} // namespace

int main() {
    test_qemu_guard();
    test_clock_divider_math();
    test_sdhc_enum_pio_and_dma();
    test_sdsc_and_write_protect_and_cd_polarity();
    std::printf("NativeMtkSdCard MtkMsdcHw host tests: ALL 4 SUITES PASSED\n");
    return 0;
}
