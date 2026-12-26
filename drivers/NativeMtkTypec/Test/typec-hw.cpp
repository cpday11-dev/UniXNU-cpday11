// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host C++20 ASan/UBSan test suite for NativeMtkTypec (MtkTypecHw.h).
// Simulates Coolpad CPDAY11's UPM7610 TCPCi controller on I2C5 @ 0x60 + GPIO69.

#include "MtkTypecHw.h"

#include <cassert>
#include <cstdio>
#include <cstring>

namespace {

struct MockUpm7610 {
    uint8_t  regs[256] = {};
    uint32_t pio_din0 = 0x12345678u;
    uint32_t pio_din2 = MTK_TYPEC_GPIO69_BIT; // IRQ deasserted (high)
    bool     hidden_unlocked = false;
    bool     trim_c5_written = false;
    bool     trim_c6_written = false;
    bool     sw_reset_seen = false;
    uint32_t i2c_reads = 0u;
    uint32_t i2c_writes = 0u;

    // Captured callbacks
    uint32_t last_ilim_ma = 0u;
    uint32_t ilim_calls = 0u;
    bool     last_otg = false;
    uint32_t otg_calls = 0u;
    bool     last_usb_vbus = false;
    uint32_t usb_vbus_calls = 0u;

    // Captured last PD TX frame
    uint8_t  last_tx_reg = 0u;
    uint8_t  last_tx_byte_cnt = 0u;
    uint16_t last_tx_hdr = 0u;
    uint32_t last_tx_objs[MTK_PD_MAX_OBJECTS] = {};
    uint32_t tx_transmit_count = 0u;

    void resetToUpm7610Defaults(uint16_t did = MTK_TYPEC_UPM7610_DID_REV1) {
        std::memset(regs, 0, sizeof(regs));
        regs[TCPC_REG_VENDOR_ID + 0]  = (uint8_t)(MTK_TYPEC_UPM7610_VID & 0xFFu);
        regs[TCPC_REG_VENDOR_ID + 1]  = (uint8_t)(MTK_TYPEC_UPM7610_VID >> 8);
        regs[TCPC_REG_PRODUCT_ID + 0] = (uint8_t)(MTK_TYPEC_UPM7610_PID & 0xFFu);
        regs[TCPC_REG_PRODUCT_ID + 1] = (uint8_t)(MTK_TYPEC_UPM7610_PID >> 8);
        regs[TCPC_REG_BCD_DEV + 0]    = (uint8_t)(did & 0xFFu);
        regs[TCPC_REG_BCD_DEV + 1]    = (uint8_t)(did >> 8);
        regs[TCPC_REG_FAULT_STATUS]   = TCPC_FAULT_ALL_REG_RST;
        regs[TCPC_REG_POWER_STATUS_MASK] = 0xFFu;
        regs[UPM7610_REG_CC_CTRL]     = UPM7610_CC_CTRL_DISABLED_REQ;
        regs[UPM7610_REG_DEBUG_B9]    = 0x00u; // [7:4] != 1 -> triggers trim
        regs[UPM7610_REG_TRIM_C5]     = 0xF0u;
        regs[UPM7610_REG_TRIM_C6]     = 0xFCu;
    }

    void updateIrqPin() {
        const uint16_t alert = static_cast<uint16_t>(
            static_cast<uint32_t>(regs[TCPC_REG_ALERT]) |
            (static_cast<uint32_t>(regs[TCPC_REG_ALERT + 1]) << 8));
        const uint16_t mask  = static_cast<uint16_t>(
            static_cast<uint32_t>(regs[TCPC_REG_ALERT_MASK]) |
            (static_cast<uint32_t>(regs[TCPC_REG_ALERT_MASK + 1]) << 8));
        if ((alert & mask) != 0u) {
            pio_din2 &= ~MTK_TYPEC_GPIO69_BIT; // active-low
        } else {
            pio_din2 |= MTK_TYPEC_GPIO69_BIT;
        }
    }

    void raiseAlert(uint16_t bits) {
        const uint16_t cur = static_cast<uint16_t>(
            static_cast<uint32_t>(regs[TCPC_REG_ALERT]) |
            (static_cast<uint32_t>(regs[TCPC_REG_ALERT + 1]) << 8));
        const uint16_t nxt = (uint16_t)(cur | bits);
        regs[TCPC_REG_ALERT]     = (uint8_t)(nxt & 0xFFu);
        regs[TCPC_REG_ALERT + 1] = (uint8_t)(nxt >> 8);
        updateIrqPin();
    }

    void setVbusMv(uint32_t mv) {
        const uint16_t raw = (uint16_t)((mv / TCPC_VBUS_VOLTAGE_LSB_MV) & TCPC_VBUS_VOLTAGE_MASK);
        regs[TCPC_REG_VBUS_VOLTAGE]     = (uint8_t)(raw & 0xFFu);
        regs[TCPC_REG_VBUS_VOLTAGE + 1] = (uint8_t)(raw >> 8);
    }

    void injectRxPdMsg(uint16_t hdr, const uint32_t *objs, uint8_t numObjs,
                       uint8_t frameType = TCPC_TRANSMIT_TYPE_SOP) {
        regs[TCPC_REG_RX_BYTE_CNT] = (uint8_t)(1u + 2u + numObjs * 4u);
        regs[TCPC_REG_RX_BUF_FRAME_TYPE] = frameType;
        regs[TCPC_REG_RX_HDR]     = (uint8_t)(hdr & 0xFFu);
        regs[TCPC_REG_RX_HDR + 1] = (uint8_t)(hdr >> 8);
        for (uint8_t i = 0u; i < numObjs; ++i) {
            const uint32_t w = objs[i];
            const uint8_t b = (uint8_t)(TCPC_REG_RX_DATA + i * 4u);
            regs[b + 0] = (uint8_t)(w & 0xFFu);
            regs[b + 1] = (uint8_t)((w >> 8) & 0xFFu);
            regs[b + 2] = (uint8_t)((w >> 16) & 0xFFu);
            regs[b + 3] = (uint8_t)((w >> 24) & 0xFFu);
        }
        raiseAlert(TCPC_ALERT_RX_STATUS);
    }
};

static int mockRead8(void *ctx, uint8_t addr7, uint8_t reg, uint8_t *out) {
    MockUpm7610 *m = static_cast<MockUpm7610 *>(ctx);
    assert(addr7 == MTK_TYPEC_UPM7610_ADDR7);
    m->i2c_reads += 1u;
    if ((reg == UPM7610_REG_DEBUG_B9 || reg == UPM7610_REG_TRIM_C5 || reg == UPM7610_REG_TRIM_C6) &&
        !m->hidden_unlocked) {
        *out = 0xFFu;
        return 0;
    }
    *out = m->regs[reg];
    return 0;
}

static int mockWrite8(void *ctx, uint8_t addr7, uint8_t reg, uint8_t val) {
    MockUpm7610 *m = static_cast<MockUpm7610 *>(ctx);
    assert(addr7 == MTK_TYPEC_UPM7610_ADDR7);
    m->i2c_writes += 1u;
    if (reg == UPM7610_REG_RESET_CTRL && val == 1u) {
        m->sw_reset_seen = true;
        return 0;
    }
    if (reg == UPM7610_REG_HIDDEN_MODE) {
        m->hidden_unlocked = (val == UPM7610_HIDDEN_MODE_KEY);
        m->regs[reg] = val;
        return 0;
    }
    if (reg == UPM7610_REG_TRIM_C5) {
        assert(m->hidden_unlocked);
        m->trim_c5_written = true;
        m->regs[reg] = val;
        return 0;
    }
    if (reg == UPM7610_REG_TRIM_C6) {
        assert(m->hidden_unlocked);
        m->trim_c6_written = true;
        m->regs[reg] = val;
        return 0;
    }
    if (reg == TCPC_REG_ALERT || reg == (TCPC_REG_ALERT + 1u)) {
        // W1C
        m->regs[reg] &= (uint8_t)(~val);
        m->updateIrqPin();
        return 0;
    }
    if (reg == TCPC_REG_FAULT_STATUS) {
        m->regs[reg] &= (uint8_t)(~val);
        return 0;
    }
    m->regs[reg] = val;
    if (reg == TCPC_REG_ALERT_MASK || reg == (TCPC_REG_ALERT_MASK + 1u)) {
        m->updateIrqPin();
    }
    if (reg == TCPC_REG_TRANSMIT) {
        m->last_tx_reg = val;
        m->last_tx_byte_cnt = m->regs[TCPC_REG_TX_BYTE_CNT];
        m->last_tx_hdr = static_cast<uint16_t>(
            static_cast<uint32_t>(m->regs[TCPC_REG_TX_HDR]) |
            (static_cast<uint32_t>(m->regs[TCPC_REG_TX_HDR + 1]) << 8));
        const uint8_t cnt = mtk_pd_hdr_cnt(m->last_tx_hdr);
        for (uint8_t i = 0u; i < cnt && i < MTK_PD_MAX_OBJECTS; ++i) {
            const uint8_t b = (uint8_t)(TCPC_REG_TX_DATA + i * 4u);
            m->last_tx_objs[i] = (uint32_t)m->regs[b] |
                                 ((uint32_t)m->regs[b + 1] << 8) |
                                 ((uint32_t)m->regs[b + 2] << 16) |
                                 ((uint32_t)m->regs[b + 3] << 24);
        }
        m->tx_transmit_count += 1u;
        m->raiseAlert(TCPC_ALERT_TX_SUCCESS);
    }
    return 0;
}

static uint32_t mockPioRead32(void *ctx, uint32_t offset) {
    MockUpm7610 *m = static_cast<MockUpm7610 *>(ctx);
    if (offset == MTK_TYPEC_PIO_DIN0) return m->pio_din0;
    if (offset == MTK_TYPEC_PIO_DIN2) return m->pio_din2;
    return 0u;
}

static void mockDelayUs(void *, uint32_t) {}

static void mockSetIlim(void *ctx, uint32_t ma) {
    MockUpm7610 *m = static_cast<MockUpm7610 *>(ctx);
    m->last_ilim_ma = ma;
    m->ilim_calls += 1u;
}

static void mockSetOtg(void *ctx, bool en) {
    MockUpm7610 *m = static_cast<MockUpm7610 *>(ctx);
    m->last_otg = en;
    m->otg_calls += 1u;
}

static void mockUsbVbus(void *ctx, bool pres) {
    MockUpm7610 *m = static_cast<MockUpm7610 *>(ctx);
    m->last_usb_vbus = pres;
    m->usb_vbus_calls += 1u;
}

static MtkTypecOps makeOps(MockUpm7610 *m) {
    MtkTypecOps ops = {};
    ops.ctx = m;
    ops.i2c_read8 = &mockRead8;
    ops.i2c_write8 = &mockWrite8;
    ops.pio_read32 = &mockPioRead32;
    ops.delay_us = &mockDelayUs;
    ops.on_set_input_limit_ma = &mockSetIlim;
    ops.on_set_otg_vbus = &mockSetOtg;
    ops.on_vbus_notify = &mockUsbVbus;
    return ops;
}

void testSuite1QemuAndBadId() {
    MockUpm7610 m;
    m.resetToUpm7610Defaults();
    m.pio_din0 = 0xFFFFFFFFu;
    m.pio_din2 = 0xFFFFFFFFu;

    MtkTypecOps ops = makeOps(&m);
    assert(!mtk_typec_pio_present(&ops));

    MtkTypecHw hw;
    mtk_typec_hw_init_struct(&hw, &ops, nullptr);
    assert(mtk_typec_init(&hw) == MTK_TYPEC_ERR_NO_HW);
    assert(m.i2c_reads == 0u);
    assert(m.i2c_writes == 0u);

    // Valid PIO, wrong VID -> zero writes!
    m.pio_din0 = 0x11111111u;
    m.pio_din2 = MTK_TYPEC_GPIO69_BIT;
    m.regs[TCPC_REG_VENDOR_ID] = 0x99u;
    assert(mtk_typec_init(&hw) == MTK_TYPEC_ERR_BAD_ID);
    assert(m.i2c_writes == 0u);
}

void testSuite2InitTrimAndQuirks() {
    MockUpm7610 m;
    m.resetToUpm7610Defaults(MTK_TYPEC_UPM7610_DID_REV1);
    MtkTypecOps ops = makeOps(&m);
    MtkTypecHw hw;
    mtk_typec_hw_init_struct(&hw, &ops, nullptr);

    assert(mtk_typec_init(&hw) == MTK_TYPEC_OK);
    assert(m.sw_reset_seen);
    assert(m.trim_c5_written);
    assert(m.trim_c6_written);
    assert(!m.hidden_unlocked); // hidden mode locked back to 0x00!
    assert((m.regs[UPM7610_REG_TRIM_C5] & 0x07u) == 0x03u);
    assert((m.regs[UPM7610_REG_TRIM_C6] & 0x03u) == 0x02u);
    assert((m.regs[UPM7610_REG_CC_CTRL] & UPM7610_CC_CTRL_DISABLED_REQ) == 0u);
    assert(m.regs[TCPC_REG_FAULT_CTRL] == UPM7610_FAULT_CTRL_DIS_VCONN_OV);
    assert(m.regs[TCPC_REG_POWER_STATUS_MASK] == TCPC_PWR_STATUS_VBUS_PRES);
    assert(hw.state.vendor_id == MTK_TYPEC_UPM7610_VID);
    assert(hw.state.product_id == MTK_TYPEC_UPM7610_PID);
    assert(hw.state.device_id == MTK_TYPEC_UPM7610_DID_REV1);
    assert(hw.state.port_role == MTK_TYPEC_ROLE_DETACHED);
}

void testSuite3CcOrientationRpAndDrpOtg() {
    MockUpm7610 m;
    m.resetToUpm7610Defaults();
    MtkTypecOps ops = makeOps(&m);
    MtkTypecConfig cfg = mtk_typec_default_config();
    cfg.drp_enabled = true;
    cfg.otg_vbus_allowed = true;

    MtkTypecHw hw;
    mtk_typec_hw_init_struct(&hw, &ops, &cfg);
    assert(mtk_typec_init(&hw) == MTK_TYPEC_OK);
    assert(m.regs[TCPC_REG_COMMAND] == TCPC_CMD_LOOK4CONNECTION);

    // 1. Plug Sink on CC2 (flipped) with Rp 3.0A + VBUS 5.0V
    m.regs[TCPC_REG_CC_STATUS] = (uint8_t)(TCPC_CC_STATUS_TERM | (0x03u << TCPC_CC_STATUS_CC2_SHIFT));
    m.regs[TCPC_REG_POWER_STATUS] = TCPC_PWR_STATUS_VBUS_PRES;
    m.setVbusMv(5050u);
    m.raiseAlert(TCPC_ALERT_CC_STATUS | TCPC_ALERT_POWER_STATUS);
    assert(mtk_typec_irq_asserted(&hw));
    assert(mtk_typec_handle_irq(&hw));
    assert(!mtk_typec_irq_asserted(&hw));

    assert(hw.state.port_role == MTK_TYPEC_ROLE_SINK);
    assert(hw.state.orientation == MTK_TYPEC_ORIENT_CC2);
    assert(hw.state.rp_current_ma == 3000u);
    assert(hw.state.vbus_present == 1u);
    assert(hw.state.vbus_mv == 5050u);
    // Clamped safely to CPDAY11 2000 mA board cap!
    assert(m.last_ilim_ma == 2000u);
    assert(m.last_usb_vbus == true);
    assert((m.regs[TCPC_REG_TCPC_CTRL] & TCPC_CTRL_ORIENTATION) != 0u);
    assert((m.regs[TCPC_REG_CONFIG_STD_OUTPUT] & TCPC_STD_OUT_ORIENTATION) != 0u);

    // 2. Unplug -> DETACHED + re-arms DRP LOOK4CONNECTION
    m.regs[TCPC_REG_CC_STATUS] = 0u;
    m.regs[TCPC_REG_POWER_STATUS] = 0u;
    m.setVbusMv(0u);
    m.raiseAlert(TCPC_ALERT_CC_STATUS | TCPC_ALERT_POWER_STATUS);
    assert(mtk_typec_handle_irq(&hw));
    assert(hw.state.port_role == MTK_TYPEC_ROLE_DETACHED);
    assert(hw.state.orientation == MTK_TYPEC_ORIENT_NONE);
    assert(m.last_usb_vbus == false);
    assert(m.regs[TCPC_REG_COMMAND] == TCPC_CMD_LOOK4CONNECTION);

    // 3. Attach UFP device (Rd on CC1, TERM=0 -> local SOURCE -> OTG 5V boost ON)
    m.regs[TCPC_REG_CC_STATUS] = (uint8_t)(0x02u << TCPC_CC_STATUS_CC1_SHIFT);
    m.regs[TCPC_REG_POWER_STATUS] = TCPC_PWR_STATUS_SOURCING_VBUS;
    m.raiseAlert(TCPC_ALERT_CC_STATUS);
    assert(mtk_typec_handle_irq(&hw));
    assert(hw.state.port_role == MTK_TYPEC_ROLE_SOURCE);
    assert(hw.state.orientation == MTK_TYPEC_ORIENT_CC1);
    assert(hw.state.sourcing_vbus == 1u);
    assert(m.last_otg == true);

    // 4. Shutdown turns OTG boost OFF cleanly
    mtk_typec_shutdown(&hw);
    assert(m.last_otg == false);
    assert(m.regs[TCPC_REG_ALERT_MASK] == 0u);
}

void testSuite4UsbPdNegotiationAndRecovery() {
    MockUpm7610 m;
    m.resetToUpm7610Defaults();
    MtkTypecOps ops = makeOps(&m);
    MtkTypecConfig cfg = mtk_typec_default_config();
    cfg.pd_enabled = true;
    cfg.max_pd_mv = 9000u;
    cfg.max_sink_ma = 2000u;

    MtkTypecHw hw;
    mtk_typec_hw_init_struct(&hw, &ops, &cfg);
    assert(mtk_typec_init(&hw) == MTK_TYPEC_OK);

    // Attach as Sink on CC1 (Rp-def 500 mA)
    m.regs[TCPC_REG_CC_STATUS] = (uint8_t)(TCPC_CC_STATUS_TERM | (0x01u << TCPC_CC_STATUS_CC1_SHIFT));
    m.regs[TCPC_REG_POWER_STATUS] = TCPC_PWR_STATUS_VBUS_PRES;
    m.setVbusMv(5000u);
    m.raiseAlert(TCPC_ALERT_CC_STATUS | TCPC_ALERT_POWER_STATUS);
    assert(mtk_typec_handle_irq(&hw));
    assert(hw.state.pd_state == MTK_PD_STATE_SNK_WAIT_CAP);
    assert(m.last_ilim_ma == 500u);

    // Source sends PD 3.0 Source_Capabilities: 5V/3A, 9V/2.22A (2220mA), 12V/1.5A, PPS
    const uint32_t srcPdos[4] = {
        mtk_pdo_make_fixed(5000u, 3000u, MTK_PDO_FIXED_USB_COMM),
        mtk_pdo_make_fixed(9000u, 2220u, 0u),
        mtk_pdo_make_fixed(12000u, 1500u, 0u), // must be rejected (> 9000 mV safe cap)
        (MTK_PDO_TYPE_APDO << 30) | 0x0003C000u,
    };
    const uint16_t srcHdr = mtk_pd_make_header(
        MTK_PD_DATA_SOURCE_CAP, true, true, MTK_PD_REV30, 0u, 4u);
    m.injectRxPdMsg(srcHdr, srcPdos, 4u);
    assert(mtk_typec_handle_irq(&hw));

    // Verify Sink selected PDO #2 (9V) clamped to 2000 mA and sent PD_DATA_REQUEST
    assert(hw.state.pd_state == MTK_PD_STATE_SNK_REQ_SENT);
    assert(m.tx_transmit_count == 1u);
    assert(m.last_tx_byte_cnt == 6u); // 2 B hdr + 4 B RDO
    assert(mtk_pd_hdr_type(m.last_tx_hdr) == MTK_PD_DATA_REQUEST);
    assert(mtk_pd_hdr_cnt(m.last_tx_hdr) == 1u);
    assert(mtk_pd_hdr_rev(m.last_tx_hdr) == MTK_PD_REV30);
    assert((m.last_tx_reg >> TCPC_TRANSMIT_RETRY_SHIFT) == 2u); // PD3.0 = 2 retries
    const uint32_t rdo = m.last_tx_objs[0];
    assert(((rdo >> MTK_RDO_OBJ_POS_SHIFT) & 0x7u) == 2u); // PDO #2 (9V)
    assert((((rdo >> MTK_RDO_OP_CURR_SHIFT) & 0x3FFu) * 10u) == 2000u);
    assert((rdo & MTK_RDO_USB_COMM) != 0u);
    assert((rdo & MTK_RDO_NO_SUSPEND) != 0u);
    assert((rdo & MTK_RDO_CAP_MISMATCH) == 0u);

    // Source replies ACCEPT -> PS_RDY (VBUS ramps to 9000 mV)
    m.injectRxPdMsg(mtk_pd_make_header(MTK_PD_CTRL_ACCEPT, true, true, MTK_PD_REV30, 1u, 0u),
                    nullptr, 0u);
    assert(mtk_typec_handle_irq(&hw));
    assert(hw.state.pd_state == MTK_PD_STATE_SNK_ACCEPTED);

    m.setVbusMv(9000u);
    m.injectRxPdMsg(mtk_pd_make_header(MTK_PD_CTRL_PS_RDY, true, true, MTK_PD_REV30, 2u, 0u),
                    nullptr, 0u);
    assert(mtk_typec_handle_irq(&hw));
    assert(hw.state.pd_state == MTK_PD_STATE_SNK_READY);
    assert(hw.state.selected_pdo_pos == 2u);
    assert(hw.state.pd_contract_mv == 9000u);
    assert(hw.state.pd_contract_ma == 2000u);
    assert(m.last_ilim_ma == 2000u);

    // Source asks GET_SINK_CAP -> verify 2-PDO Sink_Capabilities reply (5V/2A + 9V/2A)
    m.injectRxPdMsg(mtk_pd_make_header(MTK_PD_CTRL_GET_SINK_CAP, true, true, MTK_PD_REV30, 3u, 0u),
                    nullptr, 0u);
    assert(mtk_typec_handle_irq(&hw));
    assert(mtk_pd_hdr_type(m.last_tx_hdr) == MTK_PD_DATA_SINK_CAP);
    assert(mtk_pd_hdr_cnt(m.last_tx_hdr) == 2u);
    assert(mtk_pdo_fixed_mv(m.last_tx_objs[0]) == 5000u);
    assert(mtk_pdo_fixed_mv(m.last_tx_objs[1]) == 9000u);

    // Hard reset clears contract back to safe Rp current
    m.raiseAlert(TCPC_ALERT_RX_HARD_RST);
    assert(mtk_typec_handle_irq(&hw));
    assert(hw.state.hard_reset_count == 1u);
    assert(hw.state.pd_contract_mv == 0u);
    assert(hw.state.pd_state == MTK_PD_STATE_SNK_WAIT_CAP);
    assert(m.last_ilim_ma == 500u);

    // Unexpected TCPC hardware reset (POWER_STATUS_MASK == 0xFF) triggers re-init
    m.regs[TCPC_REG_POWER_STATUS_MASK] = 0xFFu;
    m.raiseAlert(TCPC_ALERT_POWER_STATUS);
    assert(mtk_typec_handle_irq(&hw));
    assert(hw.state.tcpc_reset_count == 1u);
    assert(m.regs[TCPC_REG_POWER_STATUS_MASK] == TCPC_PWR_STATUS_VBUS_PRES);

    // 5V-only cap selects PDO #1 (5V) instead of 9V
    MtkTypecConfig cap5v = mtk_typec_default_config();
    cap5v.max_pd_mv = 5000u;
    uint32_t outMv = 0u, outMa = 0u, outRdo = 0u;
    const uint8_t pos5v = mtk_typec_select_sink_pdo(srcPdos, 4u, &cap5v, &outMv, &outMa, &outRdo);
    assert(pos5v == 1u && outMv == 5000u && outMa == 2000u);
}

}  // namespace

int main() {
    testSuite1QemuAndBadId();
    testSuite2InitTrimAndQuirks();
    testSuite3CcOrientationRpAndDrpOtg();
    testSuite4UsbPdNegotiationAndRecovery();
    std::printf("typec-hw: all 4 suites passed\n");
    return 0;
}
