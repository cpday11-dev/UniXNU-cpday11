// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host C++20 ASan/UBSan test suite for Coolpad CPDAY11 NativeMtkCamera
// (MtkCamHw.h & MtkCamAbi.h), with stateful virtual MT6789 I2C v3 controller
// and virtual ET5907 + Rear (SC5000CS/HI-1337 + GT9772) + Front (OV8856/S5K5E2YA)
// + Aux (BF20A6) I2C slave models.

#define MTK_CAM_HOST_MMIO_HOOKS 1
#include "MtkCamAbi.h"
#include "MtkCamHw.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <functional>
#include <unordered_map>
#include <vector>

namespace {

struct VirtualI2cBus {
    volatile uint8_t *base = nullptr;
    uint16_t regs[0x80] = {};
    uint8_t  tx_fifo[16] = {};
    uint32_t tx_len = 0U;
    uint8_t  rx_fifo[16] = {};
    uint32_t rx_len = 0U;
    uint32_t rx_pos = 0U;
    // Returns true = ACK, false = NACK
    std::function<bool(uint8_t addr7, const uint8_t *tx, uint16_t tlen,
                       uint8_t *rx, uint16_t rlen)> on_xfer;

    uint16_t rd16(uint32_t off) {
        if (off == MTK_CAM_I2C_DATA_PORT) {
            if (rx_pos < rx_len) return rx_fifo[rx_pos++];
            return 0U;
        }
        return (off < sizeof(regs)) ? regs[off / 2U] : 0U;
    }

    void wr16(uint32_t off, uint16_t val) {
        if (off == MTK_CAM_I2C_DATA_PORT) {
            if (tx_len < sizeof(tx_fifo)) tx_fifo[tx_len++] = static_cast<uint8_t>(val & 0xFFU);
            return;
        }
        if (off == MTK_CAM_I2C_FIFO_ADDR_CLR) {
            tx_len = 0U;
            rx_len = 0U;
            rx_pos = 0U;
            return;
        }
        if (off == MTK_CAM_I2C_INTR_STAT) {
            // W1C semantics matching real MT6789 I2C v3 hardware
            regs[off / 2U] = static_cast<uint16_t>(regs[off / 2U] & ~val);
            return;
        }
        if (off < sizeof(regs)) regs[off / 2U] = val;
        if (off == MTK_CAM_I2C_START && (val & 0x0001U) != 0U) {
            const uint8_t addr7 = static_cast<uint8_t>((regs[MTK_CAM_I2C_SLAVE_ADDR / 2U] >> 1) & 0x7FU);
            const uint16_t ctl = regs[MTK_CAM_I2C_CONTROL / 2U];
            const bool is_wrrd = (ctl & MTK_CAM_I2C_CTRL_DIR_CHG) != 0U;
            const uint16_t tlen = regs[MTK_CAM_I2C_TRANSFER_LEN / 2U];
            const uint16_t rlen = is_wrrd ? regs[MTK_CAM_I2C_TRANSFER_LEN_AUX / 2U] : 0U;
            rx_pos = 0U;
            rx_len = rlen;
            bool ack = false;
            if (on_xfer && tlen <= tx_len && rlen <= sizeof(rx_fifo)) {
                ack = on_xfer(addr7, tx_fifo, tlen, rx_fifo, rlen);
            }
            regs[MTK_CAM_I2C_INTR_STAT / 2U] |=
                ack ? MTK_CAM_I2C_INTR_COMP : MTK_CAM_I2C_INTR_ACKERR;
            tx_len = 0U;
        }
    }
};

std::unordered_map<volatile uint8_t *, VirtualI2cBus *> g_i2c_buses;

void nop_delay(uint32_t) {}

}  // namespace

extern "C" uint32_t mtk_cam_host_rd32(volatile uint8_t *base, uint32_t off) {
    uint32_t v = 0U;
    std::memcpy(&v, const_cast<const uint8_t *>(base + off), sizeof(v));
    return v;
}

extern "C" void mtk_cam_host_wr32(volatile uint8_t *base, uint32_t off, uint32_t val) {
    std::memcpy(const_cast<uint8_t *>(base + off), &val, sizeof(val));
}

extern "C" uint16_t mtk_cam_host_rd16(volatile uint8_t *base, uint32_t off) {
    auto it = g_i2c_buses.find(base);
    if (it != g_i2c_buses.end()) return it->second->rd16(off);
    uint16_t v = 0U;
    std::memcpy(&v, const_cast<const uint8_t *>(base + off), sizeof(v));
    return v;
}

extern "C" void mtk_cam_host_wr16(volatile uint8_t *base, uint32_t off, uint16_t val) {
    auto it = g_i2c_buses.find(base);
    if (it != g_i2c_buses.end()) {
        it->second->wr16(off, val);
        return;
    }
    std::memcpy(const_cast<uint8_t *>(base + off), &val, sizeof(val));
}

namespace {

void test_qemu_dead_bus_guard() {
    std::vector<uint8_t> spm(MTK_CAM_PAGE_SIZE, 0xFFU);
    std::vector<uint8_t> top(MTK_CAM_PAGE_SIZE, 0xFFU);
    std::vector<uint8_t> infra(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> camsys(MTK_CAM_PAGE_SIZE, 0U);

    MtkCamHw hw{};
    hw.spm = spm.data();
    hw.topckgen = top.data();
    hw.infracfg = infra.data();
    hw.camsys = camsys.data();
    hw.delay_us = nop_delay;

    assert(!mtk_cam_hw_bus_alive(&hw));
    assert(mtk_cam_spm_power_on(&hw) == -19);
    for (uint8_t b : infra) assert(b == 0U);
    for (uint8_t b : camsys) assert(b == 0U);

    std::fill(spm.begin(), spm.end(), 0U);
    assert(!mtk_cam_hw_bus_alive(&hw));
    assert(mtk_cam_spm_power_on(&hw) == -19);
}

void test_spm_clocks_and_et5907() {
    std::vector<uint8_t> top(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> infra(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> pio(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> spm(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> apdma(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> iic_c(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> iic_en(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> i2c5(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> camsys(MTK_CAM_PAGE_SIZE, 0U);

    uint8_t et5907_regs[16] = {};
    VirtualI2cBus bus5{};
    bus5.base = i2c5.data();
    bus5.on_xfer = [&](uint8_t addr7, const uint8_t *tx, uint16_t tlen,
                       uint8_t *rx, uint16_t rlen) -> bool {
        if (addr7 != MTK_ET5907_I2C_ADDR) return false;
        if (rlen == 0U && tlen == 2U && tx[0] < sizeof(et5907_regs)) {
            et5907_regs[tx[0]] = tx[1];
            return true;
        }
        if (rlen == 1U && tlen == 1U && tx[0] < sizeof(et5907_regs)) {
            rx[0] = et5907_regs[tx[0]];
            return true;
        }
        return false;
    };
    g_i2c_buses[i2c5.data()] = &bus5;

    MtkCamHw hw{};
    hw.topckgen = top.data();
    hw.infracfg = infra.data();
    hw.pio = pio.data();
    hw.spm = spm.data();
    hw.apdma = apdma.data();
    hw.imp_iic_c = iic_c.data();
    hw.imp_iic_en = iic_en.data();
    hw.i2c_pmic = i2c5.data();
    hw.camsys = camsys.data();
    hw.delay_us = nop_delay;

    mtk_cam_wr32(hw.spm, MTK_CAM_SPM_PWR_STATUS, MTK_CAM_SPM_STA_CAM | 1U);
    mtk_cam_wr32(hw.spm, MTK_CAM_SPM_PWR_STATUS_2ND, MTK_CAM_SPM_STA_CAM | 1U);
    assert(mtk_cam_hw_bus_alive(&hw));

    assert(mtk_cam_spm_power_on(&hw) == 0);
    assert(hw.camsys_powered == 1U);
    assert((mtk_cam_rd32(hw.spm, MTK_CAM_SPM_CAM_PWR_CON) &
            (MTK_CAM_SPM_PWR_ON | MTK_CAM_SPM_PWR_ON_2ND | MTK_CAM_SPM_PWR_RST_B)) ==
           (MTK_CAM_SPM_PWR_ON | MTK_CAM_SPM_PWR_ON_2ND | MTK_CAM_SPM_PWR_RST_B));
    assert(mtk_cam_rd32(hw.camsys, MTK_CAM_CG_CLR) == MTK_CAM_CG_MAIN_ALL);

    mtk_cam_mclk_set(&hw, MTK_CAM_SLOT_REAR, true);
    assert((mtk_cam_rd32(hw.topckgen, MTK_CAM_TOP_CLK_CFG_5_SET) & (1U << 8)) != 0U);
    mtk_cam_mclk_set(&hw, MTK_CAM_SLOT_FRONT, true);
    assert((mtk_cam_rd32(hw.topckgen, MTK_CAM_TOP_CLK_CFG_4_SET) & (1U << 24)) != 0U);

    assert(mtk_et5907_mv_to_code(1U, 1200U) == 100U); // 600 + 100*6 = 1200mV
    assert(mtk_et5907_mv_to_code(2U, 1200U) == 100U);
    assert(mtk_et5907_mv_to_code(3U, 1800U) == 60U);  // 1200 + 60*10 = 1800mV
    assert(mtk_et5907_mv_to_code(6U, 2800U) == 160U); // 1200 + 160*10 = 2800mV
    assert(mtk_et5907_mv_to_code(7U, 2800U) == 160U);

    assert(mtk_et5907_set_ldo(&hw, 3U, 1800U, true) == 0);
    assert(et5907_regs[MTK_ET5907_REG_LDO3_VOUT] == 60U);
    assert(et5907_regs[MTK_ET5907_REG_LDO_EN] == (1U << 2));
    assert(mtk_et5907_set_ldo(&hw, 6U, 2800U, true) == 0);
    assert(et5907_regs[MTK_ET5907_REG_LDO6_VOUT] == 160U);
    assert(et5907_regs[MTK_ET5907_REG_LDO_EN] == ((1U << 2) | (1U << 5)));
    assert(mtk_et5907_set_ldo(&hw, 6U, 0U, false) == 0);
    assert(et5907_regs[MTK_ET5907_REG_LDO_EN] == (1U << 2));
    assert(mtk_et5907_power_down(&hw) == 0);
    assert(et5907_regs[MTK_ET5907_REG_LDO_EN] == 0U && hw.et5907_en_mask == 0U);

    // Shared I2C5 bus mode (when NativeMtkCharger owns I2C5): routes ET5907 writes
    // exclusively through i2c5_write_reg8 callback with ZERO raw I2C5 MMIO touches!
    static uint32_t g_cb_writes = 0U;
    static uint8_t  g_cb_regs[16] = {};
    g_cb_writes = 0U;
    std::memset(g_cb_regs, 0, sizeof(g_cb_regs));
    hw.i2c_pmic = nullptr;
    hw.i2c5_write_reg8 = [](uint8_t addr7, uint8_t reg, uint8_t val) -> int {
        assert(addr7 == MTK_ET5907_I2C_ADDR);
        assert(reg < sizeof(g_cb_regs));
        g_cb_regs[reg] = val;
        g_cb_writes++;
        return 0;
    };
    mtk_cam_i2c_enable_clocks(&hw);
    assert((mtk_cam_rd32(hw.topckgen, MTK_CAM_TOP_CLK_CFG_10_CLR) & ((0x3U << 8) | (1U << 15))) != 0U);
    assert((mtk_cam_rd32(hw.infracfg, MTK_CAM_INFRA_CG0_CLR) &
            (MTK_CAM_INFRA_CG0_I2C_PSDO | MTK_CAM_INFRA_CG0_APDMA_PSDO)) != 0U);
    assert(mtk_cam_rd32(hw.infracfg, MTK_CAM_INFRA_CG5_CLR) == MTK_CAM_INFRA_CG5_AP_DMA);
    assert(mtk_et5907_set_ldo(&hw, 6U, 2800U, true) == 0);
    assert(g_cb_writes == 2U && g_cb_regs[MTK_ET5907_REG_LDO6_VOUT] == 160U &&
           g_cb_regs[MTK_ET5907_REG_LDO_EN] == (1U << 5));
    assert(mtk_et5907_power_down(&hw) == 0);
    assert(g_cb_regs[MTK_ET5907_REG_LDO_EN] == 0U);
    hw.i2c5_write_reg8 = nullptr;
    hw.i2c_pmic = i2c5.data();

    mtk_cam_wr32(hw.infracfg, MTK_CAM_INFRA_BP_STA, MTK_CAM_INFRA_BP_STEP1 | MTK_CAM_INFRA_BP_STEP2);
    mtk_cam_rmw32(hw.spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_SRAM_PDN_ACK, MTK_CAM_SPM_SRAM_PDN_ACK);
    assert(mtk_cam_spm_power_off(&hw) == 0);
    assert(hw.camsys_powered == 0U);
    assert(mtk_cam_rd32(hw.camsys, MTK_CAM_CG_SET) == MTK_CAM_CG_MAIN_ALL);

    g_i2c_buses.erase(i2c5.data());
}

void test_sensor_probes_and_streaming() {
    std::vector<uint8_t> top(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> pio(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> apdma(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> i2c5(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> i2c8(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> i2c4(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> i2c2(MTK_CAM_PAGE_SIZE, 0U);

    uint8_t rear_stream = 0U, front_stream = 0U, front_tp = 0U, aux_pdn = 1U;
    uint16_t gt9772_dac = 0U;

    VirtualI2cBus bus5{}, bus8{}, bus4{}, bus2{};
    bus5.base = i2c5.data();
    bus5.on_xfer = [](uint8_t addr7, const uint8_t *, uint16_t, uint8_t *, uint16_t) {
        return addr7 == MTK_ET5907_I2C_ADDR;
    };
    // I2C8: Rear SC5000CS @ 0x10 (reg 0x3107 -> 0xEE2C) + GT9772 VCM @ 0x0C
    bus8.base = i2c8.data();
    bus8.on_xfer = [&](uint8_t addr7, const uint8_t *tx, uint16_t tlen,
                       uint8_t *rx, uint16_t rlen) -> bool {
        if (addr7 == 0x10U) {
            if (rlen == 2U && tlen == 2U && tx[0] == 0x31U && tx[1] == 0x07U) {
                rx[0] = 0xEEU; rx[1] = 0x2CU;
                return true;
            }
            if (rlen == 0U && tlen == 3U && tx[0] == 0x01U && tx[1] == 0x00U) {
                rear_stream = tx[2];
                return true;
            }
        }
        if (addr7 == MTK_GT9772_I2C_ADDR && rlen == 0U && tlen == 3U && tx[0] == 0x03U) {
            gt9772_dac = static_cast<uint16_t>((static_cast<uint16_t>(tx[1]) << 8) | tx[2]);
            return true;
        }
        return false; // NACK HI-1337 probes so SC5000CS is matched!
    };
    // I2C4: Front OV8856 @ 0x36 (reg 0x300A..0x300C -> 0x00, 0x88, 0x5A)
    bus4.base = i2c4.data();
    bus4.on_xfer = [&](uint8_t addr7, const uint8_t *tx, uint16_t tlen,
                       uint8_t *rx, uint16_t rlen) -> bool {
        if (addr7 != 0x36U) return false;
        if (rlen == 3U && tlen == 2U && tx[0] == 0x30U && tx[1] == 0x0AU) {
            rx[0] = 0x00U; rx[1] = 0x88U; rx[2] = 0x5AU;
            return true;
        }
        if (rlen == 0U && tlen == 3U && tx[0] == 0x5EU && tx[1] == 0x00U) {
            front_tp = tx[2];
            return true;
        }
        if (rlen == 0U && tlen == 3U && tx[0] == 0x01U && tx[1] == 0x00U) {
            front_stream = tx[2];
            return true;
        }
        return false;
    };
    // I2C2: Aux BF20A6 @ 0x6E (reg 0xFC..0xFD -> 0x20A6)
    bus2.base = i2c2.data();
    bus2.on_xfer = [&](uint8_t addr7, const uint8_t *tx, uint16_t tlen,
                       uint8_t *rx, uint16_t rlen) -> bool {
        if (addr7 != 0x6EU) return false;
        if (rlen == 2U && tlen == 1U && tx[0] == 0xFCU) {
            rx[0] = 0x20U; rx[1] = 0xA6U;
            return true;
        }
        if (rlen == 0U && tlen == 2U && tx[0] == 0xF3U) {
            aux_pdn = tx[1];
            return true;
        }
        return false;
    };

    g_i2c_buses[i2c5.data()] = &bus5;
    g_i2c_buses[i2c8.data()] = &bus8;
    g_i2c_buses[i2c4.data()] = &bus4;
    g_i2c_buses[i2c2.data()] = &bus2;

    MtkCamHw hw{};
    hw.topckgen = top.data();
    hw.pio = pio.data();
    hw.apdma = apdma.data();
    hw.i2c_pmic = i2c5.data();
    hw.i2c_rear = i2c8.data();
    hw.i2c_front = i2c4.data();
    hw.i2c_aux = i2c2.data();
    hw.delay_us = nop_delay;

    // Rear: SC5000CS 4-lane + GT9772 VCM AF
    assert(mtk_cam_power_slot(&hw, MTK_CAM_SLOT_REAR, true) == 0);
    assert(mtk_cam_probe_slot(&hw, MTK_CAM_SLOT_REAR) == 0);
    assert(hw.sensors[MTK_CAM_SLOT_REAR].model == MTK_CAM_SENSOR_SC5000CS);
    assert(hw.sensors[MTK_CAM_SLOT_REAR].chip_id == 0xEE2CU);
    assert(hw.sensors[MTK_CAM_SLOT_REAR].csi_lanes == 4U);
    assert(mtk_cam_sensor_set_stream(&hw, MTK_CAM_SLOT_REAR, true, false) == 0);
    assert(rear_stream == 1U && hw.sensors[MTK_CAM_SLOT_REAR].streaming == 1U);
    assert(mtk_cam_gt9772_set_pos(&hw, 512U) == 0);
    assert(gt9772_dac == 512U);
    assert(mtk_cam_gt9772_set_pos(&hw, 1024U) == -22);
    assert(mtk_cam_sensor_set_stream(&hw, MTK_CAM_SLOT_REAR, false, false) == 0);
    assert(rear_stream == 0U);
    assert(mtk_cam_power_slot(&hw, MTK_CAM_SLOT_REAR, false) == 0);

    // Front: OV8856 2-lane + color-bar test pattern
    assert(mtk_cam_power_slot(&hw, MTK_CAM_SLOT_FRONT, true) == 0);
    assert(mtk_cam_probe_slot(&hw, MTK_CAM_SLOT_FRONT) == 0);
    assert(hw.sensors[MTK_CAM_SLOT_FRONT].model == MTK_CAM_SENSOR_OV8856);
    assert(hw.sensors[MTK_CAM_SLOT_FRONT].chip_id == 0x885AU);
    assert(hw.sensors[MTK_CAM_SLOT_FRONT].csi_lanes == 2U);
    assert(mtk_cam_sensor_set_stream(&hw, MTK_CAM_SLOT_FRONT, true, true) == 0);
    assert(front_tp == 0x80U && front_stream == 1U);
    assert(mtk_cam_power_slot(&hw, MTK_CAM_SLOT_FRONT, false) == 0);

    // Aux: BF20A6 1-lane YUV422
    assert(mtk_cam_power_slot(&hw, MTK_CAM_SLOT_AUX, true) == 0);
    assert(mtk_cam_probe_slot(&hw, MTK_CAM_SLOT_AUX) == 0);
    assert(hw.sensors[MTK_CAM_SLOT_AUX].model == MTK_CAM_SENSOR_BF20A6);
    assert(hw.sensors[MTK_CAM_SLOT_AUX].chip_id == 0x20A6U);
    assert(mtk_cam_sensor_set_stream(&hw, MTK_CAM_SLOT_AUX, true, false) == 0);
    assert(aux_pdn == 0U);
    assert(mtk_cam_power_slot(&hw, MTK_CAM_SLOT_AUX, false) == 0);

    // Unpopulated NACK path returns -19 cleanly without hanging
    bus2.on_xfer = [](uint8_t, const uint8_t *, uint16_t, uint8_t *, uint16_t) { return false; };
    assert(mtk_cam_probe_slot(&hw, MTK_CAM_SLOT_AUX) == -19);
    assert(hw.sensors[MTK_CAM_SLOT_AUX].model == MTK_CAM_SENSOR_NONE);

    g_i2c_buses.erase(i2c5.data());
    g_i2c_buses.erase(i2c8.data());
    g_i2c_buses.erase(i2c4.data());
    g_i2c_buses.erase(i2c2.data());
}

void test_seninf_camsv_ring() {
    std::vector<uint8_t> seninf(MTK_CAM_PAGE_SIZE, 0U);
    std::vector<uint8_t> camsv(MTK_CAM_PAGE_SIZE, 0U);

    MtkCamHw hw{};
    hw.seninf = seninf.data();
    hw.camsv = camsv.data();
    hw.delay_us = nop_delay;

    assert(mtk_cam_seninf_configure(&hw, 4U, MTK_CSI2_DT_RAW10, 0U) == 0);
    assert((mtk_cam_rd32(hw.seninf, MTK_SENINF_CSI2_CTL) & 0x1FU) == 0x1FU); // 4 data + clk
    assert(mtk_cam_seninf_configure(&hw, 2U, MTK_CSI2_DT_RAW10, 0U) == 0);
    assert((mtk_cam_rd32(hw.seninf, MTK_SENINF_CSI2_CTL) & 0x1FU) == 0x13U); // 2 data + clk (b4)

    const uint64_t phys[MTK_CAM_RING_BUFS] = {
        0x1C1000000ULL, 0x1C1400000ULL, 0x1C1800000ULL, 0x1C1C00000ULL
    };
    assert(mtk_cam_camsv_ring_init(&hw, 1296U, 972U, MTK_CSI2_DT_RAW10, phys) == 0);
    // 1296 * 10 / 8 = 1620 -> 16B aligned = 1632
    assert(hw.ring.stride == 1632U);
    assert(hw.ring.frame_bytes == 1632U * 972U);
    assert(mtk_cam_rd32(hw.camsv, MTK_CAMSV_IMGO_BASE_ADDR) == 0xC1000000U);
    assert(mtk_cam_rd32(hw.camsv, MTK_CAMSV_IMGO_FH_BASE_MSB) == 0x1U);

    mtk_cam_camsv_start(&hw);
    assert(hw.ring.active == 1U);

    uint32_t idx = 99U;
    assert(mtk_cam_camsv_poll_frame(&hw, &idx) == 0);

    for (uint32_t f = 0U; f < 5U; ++f) {
        mtk_cam_wr32(hw.camsv, MTK_CAMSV_INT_STATUS, MTK_CAMSV_INT_PASS1_DON);
        assert(mtk_cam_camsv_poll_frame(&hw, &idx) == 1);
        assert(idx == (f % MTK_CAM_RING_BUFS));
        assert(hw.ring.completed_frames == f + 1U);
        const uint64_t next_pa = phys[(f + 1U) % MTK_CAM_RING_BUFS];
        assert(mtk_cam_rd32(hw.camsv, MTK_CAMSV_IMGO_BASE_ADDR) == static_cast<uint32_t>(next_pa));
    }

    mtk_cam_camsv_stop(&hw);
    assert(hw.ring.active == 0U);
    assert(mtk_cam_rd32(hw.camsv, MTK_CAMSV_TG_VF_CON) == 0U);
}

}  // namespace

int main() {
    test_qemu_dead_bus_guard();
    test_spm_clocks_and_et5907();
    test_sensor_probes_and_streaming();
    test_seninf_camsv_ring();
    std::printf("cam-hw: ALL 4 SUITES PASSED (QEMU guard, SPM/ET5907, SC5000CS/OV8856/BF20A6/GT9772, SENINF/CAMSV ring)\n");
    return 0;
}
