// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure-C11 / C++20 hardware driver logic for Coolpad CPDAY11 (MediaTek MT6789):
//   Unisemipower UPM7610 USB Type-C / USB-PD 2.0/3.0 TCPCi Port Controller
//   on I2C5 @ 0x60 (shared with UPM6922@0x6B charger and ET5907@0x35 PMIC),
//   IRQ = GPIO69 (0x45, active-low, input with pull-up configured by LK).
//
// Zero XNU headers, zero floating-point arithmetic, zero 128-bit division.
// Verified against:
//   - nura/mtk_g99-mainline/drivers/usb/typec/tcpm/tcpci_upm7610.c
//   - nura/mtk_g99-mainline/drivers/usb/typec/tcpm/tcpci.c
//   - nura/mtk_g99-mainline/include/linux/usb/tcpci.h
//   - nura/mtk_g99-mainline/include/linux/usb/pd.h
//   - nura/mtk_g99-mainline/arch/arm64/boot/dts/mediatek/mt6789-coolpad-cpday11.dts
//   - nura/hw_dump/stock_dtbo.dts (fragment@32: upm7610@60, VID 0x362F, PID 0x7610)
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 1. Hardware Addresses, IDs, & GPIO69 IRQ Constants
// ============================================================================
#define MTK_TYPEC_UPM7610_ADDR7       UINT8_C(0x60)
#define MTK_TYPEC_UPM7610_VID         UINT16_C(0x362F)
#define MTK_TYPEC_UPM7610_PID         UINT16_C(0x7610)
#define MTK_TYPEC_UPM7610_DID_REV1    UINT16_C(0x0100)

// MT6789 PIO (iocfg0) for read-only QEMU dead-bus guard & GPIO69 IRQ sensing.
// Note: LK configures GPIO69 (0x45) in iocfg_bl as MODE=0, DIR=0, IES=1, PU=1,
// SMT=1 (stock_dtbo.dts:1148). We intentionally avoid writing iocfg_bl to
// eliminate any SMP RMW race with NativeMtkSensors / NativeIlitekTouch.
#define MTK_TYPEC_PIO_PHYS            UINT64_C(0x10005000)
#define MTK_TYPEC_PIO_SIZE            UINT64_C(0x00001000)
#define MTK_TYPEC_PIO_DIN0            UINT32_C(0x0200)
#define MTK_TYPEC_PIO_DIN2            UINT32_C(0x0220)  // GPIOs 64..95
#define MTK_TYPEC_GPIO69_BIT          (UINT32_C(1) << (69u - 64u))

// Board safety limits (CPDAY11 UPM6922 / BQ25601 safe caps)
#define MTK_TYPEC_SAFE_MIN_PD_MV      UINT32_C(5000)
#define MTK_TYPEC_SAFE_MAX_PD_MV      UINT32_C(9000)
#define MTK_TYPEC_BOARD_MAX_SINK_MA   UINT32_C(2000)
#define MTK_TYPEC_RP_DEF_MA           UINT32_C(500)
#define MTK_TYPEC_RP_1_5_MA           UINT32_C(1500)
#define MTK_TYPEC_RP_3_0_MA           UINT32_C(3000)

// ============================================================================
// 2. Standard TCPCi 2.0 Register Map (include/linux/usb/tcpci.h)
// ============================================================================
#define TCPC_REG_VENDOR_ID            UINT8_C(0x00)
#define TCPC_REG_PRODUCT_ID           UINT8_C(0x02)
#define TCPC_REG_BCD_DEV              UINT8_C(0x04)
#define TCPC_REG_TC_REV               UINT8_C(0x06)
#define TCPC_REG_PD_REV               UINT8_C(0x08)
#define TCPC_REG_PD_INT_REV           UINT8_C(0x0A)

#define TCPC_REG_ALERT                UINT8_C(0x10)
#define TCPC_REG_ALERT_MASK           UINT8_C(0x12)
#define TCPC_REG_POWER_STATUS_MASK    UINT8_C(0x14)
#define TCPC_REG_FAULT_STATUS_MASK    UINT8_C(0x15)
#define TCPC_REG_EXT_STATUS_MASK      UINT8_C(0x16)
#define TCPC_REG_ALERT_EXT_MASK       UINT8_C(0x17)
#define TCPC_REG_CONFIG_STD_OUTPUT    UINT8_C(0x18)
#define TCPC_REG_TCPC_CTRL            UINT8_C(0x19)
#define TCPC_REG_ROLE_CTRL            UINT8_C(0x1A)
#define TCPC_REG_FAULT_CTRL           UINT8_C(0x1B)
#define TCPC_REG_POWER_CTRL           UINT8_C(0x1C)
#define TCPC_REG_CC_STATUS            UINT8_C(0x1D)
#define TCPC_REG_POWER_STATUS         UINT8_C(0x1E)
#define TCPC_REG_FAULT_STATUS         UINT8_C(0x1F)
#define TCPC_REG_EXTENDED_STATUS      UINT8_C(0x20)
#define TCPC_REG_ALERT_EXTENDED       UINT8_C(0x21)
#define TCPC_REG_COMMAND              UINT8_C(0x23)
#define TCPC_REG_DEV_CAP_1            UINT8_C(0x24)
#define TCPC_REG_DEV_CAP_2            UINT8_C(0x26)
#define TCPC_REG_STD_INPUT_CAP        UINT8_C(0x28)
#define TCPC_REG_STD_OUTPUT_CAP       UINT8_C(0x29)
#define TCPC_REG_MSG_HDR_INFO         UINT8_C(0x2E)
#define TCPC_REG_RX_DETECT            UINT8_C(0x2F)
#define TCPC_REG_RX_BYTE_CNT          UINT8_C(0x30)
#define TCPC_REG_RX_BUF_FRAME_TYPE    UINT8_C(0x31)
#define TCPC_REG_RX_HDR               UINT8_C(0x32)
#define TCPC_REG_RX_DATA              UINT8_C(0x34)  // 0x34..0x4F (up to 28 bytes)
#define TCPC_REG_TRANSMIT             UINT8_C(0x50)
#define TCPC_REG_TX_BYTE_CNT          UINT8_C(0x51)
#define TCPC_REG_TX_HDR               UINT8_C(0x52)
#define TCPC_REG_TX_DATA              UINT8_C(0x54)  // 0x54..0x6F (up to 28 bytes)
#define TCPC_REG_VBUS_VOLTAGE         UINT8_C(0x70)
#define TCPC_REG_VBUS_SNK_DISC_TH     UINT8_C(0x72)

// UPM7610 Vendor Registers (tcpci_upm7610.c:24-33)
#define UPM7610_REG_CC_CTRL           UINT8_C(0x92)
#define UPM7610_CC_CTRL_DISABLED_REQ  UINT8_C(0x40)  // BIT(6)
#define UPM7610_REG_RESET_CTRL        UINT8_C(0xA0)
#define UPM7610_REG_HIDDEN_MODE       UINT8_C(0xB0)
#define UPM7610_HIDDEN_MODE_KEY       UINT8_C(0x6E)
#define UPM7610_REG_DEBUG_B9          UINT8_C(0xB9)
#define UPM7610_REG_TRIM_C5           UINT8_C(0xC5)
#define UPM7610_REG_TRIM_C6           UINT8_C(0xC6)
#define UPM7610_FAULT_CTRL_DIS_VCONN_OV UINT8_C(0x80) // BIT(7)

// ALERT bits (16-bit W1C)
#define TCPC_ALERT_CC_STATUS          UINT16_C(0x0001)
#define TCPC_ALERT_POWER_STATUS       UINT16_C(0x0002)
#define TCPC_ALERT_RX_STATUS          UINT16_C(0x0004)
#define TCPC_ALERT_RX_HARD_RST        UINT16_C(0x0008)
#define TCPC_ALERT_TX_FAILED          UINT16_C(0x0010)
#define TCPC_ALERT_TX_DISCARDED       UINT16_C(0x0020)
#define TCPC_ALERT_TX_SUCCESS         UINT16_C(0x0040)
#define TCPC_ALERT_V_ALARM_HI         UINT16_C(0x0080)
#define TCPC_ALERT_V_ALARM_LO         UINT16_C(0x0100)
#define TCPC_ALERT_FAULT              UINT16_C(0x0200)
#define TCPC_ALERT_RX_BUF_OVF         UINT16_C(0x0400)
#define TCPC_ALERT_VBUS_DISCNCT       UINT16_C(0x0800)
#define TCPC_ALERT_EXTENDED_STATUS    UINT16_C(0x2000)

#define TCPC_ALERT_MASK_UPM7610 \
    ((uint16_t)(TCPC_ALERT_TX_SUCCESS | TCPC_ALERT_TX_DISCARDED | \
                TCPC_ALERT_TX_FAILED  | TCPC_ALERT_RX_HARD_RST  | \
                TCPC_ALERT_RX_STATUS  | TCPC_ALERT_POWER_STATUS | \
                TCPC_ALERT_CC_STATUS  | TCPC_ALERT_RX_BUF_OVF   | \
                TCPC_ALERT_FAULT))

// CONFIG_STD_OUTPUT / TCPC_CTRL
#define TCPC_STD_OUT_ORIENTATION      UINT8_C(0x01)
#define TCPC_CTRL_ORIENTATION         UINT8_C(0x01)

// ROLE_CTRL
#define TCPC_ROLE_CTRL_DRP            UINT8_C(0x40)
#define TCPC_ROLE_CTRL_RP_SHIFT       4u
#define TCPC_ROLE_CTRL_RP_MASK        UINT8_C(0x30)
#define TCPC_ROLE_CTRL_RP_DEF         UINT8_C(0x00)
#define TCPC_ROLE_CTRL_RP_1_5         UINT8_C(0x01)
#define TCPC_ROLE_CTRL_RP_3_0         UINT8_C(0x02)
#define TCPC_ROLE_CTRL_CC2_SHIFT      2u
#define TCPC_ROLE_CTRL_CC1_SHIFT      0u
#define TCPC_ROLE_CTRL_CC_RA          UINT8_C(0x00)
#define TCPC_ROLE_CTRL_CC_RP          UINT8_C(0x01)
#define TCPC_ROLE_CTRL_CC_RD          UINT8_C(0x02)
#define TCPC_ROLE_CTRL_CC_OPEN        UINT8_C(0x03)

// CC_STATUS
#define TCPC_CC_STATUS_TOGGLING       UINT8_C(0x20)
#define TCPC_CC_STATUS_TERM           UINT8_C(0x10)  // 1=Rd (Sink), 0=Rp (Source)
#define TCPC_CC_STATUS_CC2_SHIFT      2u
#define TCPC_CC_STATUS_CC1_SHIFT      0u
#define TCPC_CC_STATUS_CC_MASK        UINT8_C(0x03)

// POWER_STATUS
#define TCPC_PWR_STATUS_SINKING_VBUS  UINT8_C(0x01)
#define TCPC_PWR_STATUS_VCONN_PRES    UINT8_C(0x02)
#define TCPC_PWR_STATUS_VBUS_PRES     UINT8_C(0x04)
#define TCPC_PWR_STATUS_VBUS_DET      UINT8_C(0x08)
#define TCPC_PWR_STATUS_SOURCING_VBUS UINT8_C(0x10)
#define TCPC_PWR_STATUS_UNINIT        UINT8_C(0x40)
#define TCPC_PWR_STATUS_DBG_ACC       UINT8_C(0x80)

// FAULT_STATUS
#define TCPC_FAULT_ALL_REG_RST        UINT8_C(0x80)

// COMMAND
#define TCPC_CMD_DISABLE_VBUS_DETECT  UINT8_C(0x22)
#define TCPC_CMD_ENABLE_VBUS_DETECT   UINT8_C(0x33)
#define TCPC_CMD_DISABLE_SINK_VBUS    UINT8_C(0x44)
#define TCPC_CMD_SINK_VBUS            UINT8_C(0x55)
#define TCPC_CMD_DISABLE_SRC_VBUS     UINT8_C(0x66)
#define TCPC_CMD_SRC_VBUS_DEFAULT     UINT8_C(0x77)
#define TCPC_CMD_LOOK4CONNECTION      UINT8_C(0x99)

// MSG_HDR_INFO / RX_DETECT / TRANSMIT
#define TCPC_MSG_HDR_PWR_SRC          UINT8_C(0x01)
#define TCPC_MSG_HDR_REV_SHIFT        1u
#define TCPC_MSG_HDR_DATA_HOST        UINT8_C(0x08)

#define TCPC_RX_DETECT_SOP            UINT8_C(0x01)
#define TCPC_RX_DETECT_HARD_RESET     UINT8_C(0x20)

#define TCPC_TRANSMIT_RETRY_SHIFT     4u
#define TCPC_TRANSMIT_TYPE_SOP        UINT8_C(0x00)
#define TCPC_TRANSMIT_TYPE_HARD_RST   UINT8_C(0x05)

#define TCPC_VBUS_VOLTAGE_MASK        UINT16_C(0x03FF)
#define TCPC_VBUS_VOLTAGE_LSB_MV      UINT32_C(25)

// ============================================================================
// 3. USB-PD 2.0 / 3.0 Wire Protocol Definitions (include/linux/usb/pd.h)
// ============================================================================
#define MTK_PD_REV20                  UINT8_C(1)
#define MTK_PD_REV30                  UINT8_C(2)
#define MTK_PD_MAX_OBJECTS            7u

// Control Message Types (num_data_objs == 0)
#define MTK_PD_CTRL_GOOD_CRC          UINT8_C(1)
#define MTK_PD_CTRL_ACCEPT            UINT8_C(3)
#define MTK_PD_CTRL_REJECT            UINT8_C(4)
#define MTK_PD_CTRL_PS_RDY            UINT8_C(6)
#define MTK_PD_CTRL_GET_SOURCE_CAP    UINT8_C(7)
#define MTK_PD_CTRL_GET_SINK_CAP      UINT8_C(8)
#define MTK_PD_CTRL_WAIT              UINT8_C(12)
#define MTK_PD_CTRL_SOFT_RESET        UINT8_C(13)
#define MTK_PD_CTRL_NOT_SUPP          UINT8_C(16)

// Data Message Types (num_data_objs > 0)
#define MTK_PD_DATA_SOURCE_CAP        UINT8_C(1)
#define MTK_PD_DATA_REQUEST           UINT8_C(2)
#define MTK_PD_DATA_SINK_CAP          UINT8_C(4)

// PDO fields
#define MTK_PDO_TYPE_FIXED            UINT32_C(0)
#define MTK_PDO_TYPE_BATT             UINT32_C(1)
#define MTK_PDO_TYPE_VAR              UINT32_C(2)
#define MTK_PDO_TYPE_APDO             UINT32_C(3)
#define MTK_PDO_FIXED_USB_COMM        (UINT32_C(1) << 26)

// RDO fields
#define MTK_RDO_OBJ_POS_SHIFT         28u
#define MTK_RDO_CAP_MISMATCH          (UINT32_C(1) << 26)
#define MTK_RDO_USB_COMM              (UINT32_C(1) << 25)
#define MTK_RDO_NO_SUSPEND            (UINT32_C(1) << 24)
#define MTK_RDO_OP_CURR_SHIFT         10u
#define MTK_RDO_MAX_CURR_SHIFT        0u

// ============================================================================
// 4. Driver Enums, State Snapshot (Public C ABI), & Ops Table
// ============================================================================
enum {
    MTK_TYPEC_OK           =  0,
    MTK_TYPEC_ERR_ARG      = -1,
    MTK_TYPEC_ERR_NO_HW    = -2,
    MTK_TYPEC_ERR_IO       = -3,
    MTK_TYPEC_ERR_BAD_ID   = -4,
    MTK_TYPEC_ERR_TIMEOUT  = -5
};

enum {
    MTK_TYPEC_CC_OPEN      = 0,
    MTK_TYPEC_CC_RA        = 1,
    MTK_TYPEC_CC_RD        = 2,
    MTK_TYPEC_CC_RP_DEF    = 3,
    MTK_TYPEC_CC_RP_1_5    = 4,
    MTK_TYPEC_CC_RP_3_0    = 5
};

enum {
    MTK_TYPEC_ORIENT_NONE  = 0,
    MTK_TYPEC_ORIENT_CC1   = 1,
    MTK_TYPEC_ORIENT_CC2   = 2
};

enum {
    MTK_TYPEC_ROLE_DETACHED   = 0,
    MTK_TYPEC_ROLE_SINK       = 1,
    MTK_TYPEC_ROLE_SOURCE     = 2,
    MTK_TYPEC_ROLE_AUDIO_ACC  = 3,
    MTK_TYPEC_ROLE_DEBUG_ACC  = 4
};

enum {
    MTK_PD_STATE_IDLE         = 0,
    MTK_PD_STATE_SNK_WAIT_CAP = 1,
    MTK_PD_STATE_SNK_REQ_SENT = 2,
    MTK_PD_STATE_SNK_ACCEPTED = 3,
    MTK_PD_STATE_SNK_READY    = 4,
    MTK_PD_STATE_SNK_REJECTED = 5
};

typedef struct MtkTypecState {
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t device_id;
    uint8_t  cc1_state;
    uint8_t  cc2_state;
    uint8_t  orientation;       // MTK_TYPEC_ORIENT_*
    uint8_t  port_role;         // MTK_TYPEC_ROLE_*
    uint8_t  vbus_present;      // 0/1
    uint8_t  sourcing_vbus;     // 0/1
    uint8_t  pd_state;          // MTK_PD_STATE_*
    uint8_t  pd_rev;            // MTK_PD_REV20 / MTK_PD_REV30
    uint8_t  src_pdo_count;     // 0..7
    uint8_t  selected_pdo_pos;  // 1..7 (0 if none)
    uint32_t vbus_mv;           // TCPC VBUS ADC reading (mV)
    uint32_t rp_current_ma;     // Type-C Rp advertised current (500/1500/3000)
    uint32_t pd_contract_mv;    // Negotiated PD voltage (mV, 0 if no PD)
    uint32_t pd_contract_ma;    // Negotiated PD current (mA, 0 if no PD)
    uint32_t applied_ilim_ma;   // Last IINDPM pushed to charger
    uint32_t irq_count;
    uint32_t pd_rx_count;
    uint32_t pd_tx_count;
    uint32_t hard_reset_count;
    uint32_t tcpc_reset_count;
} MtkTypecState;

typedef struct MtkTypecConfig {
    bool     pd_enabled;        // Enable USB-PD Sink negotiation
    bool     drp_enabled;       // Enable DRP toggling (false = safe sink-only)
    bool     otg_vbus_allowed;  // Allow enabling charger 5V OTG boost in SOURCE role
    uint32_t max_pd_mv;         // Clamped to [5000 .. 9000]
    uint32_t max_sink_ma;       // Clamped to [500 .. 2000]
} MtkTypecConfig;

typedef struct MtkTypecOps {
    void *ctx;
    int      (*i2c_read8)(void *ctx, uint8_t addr7, uint8_t reg, uint8_t *out);
    int      (*i2c_write8)(void *ctx, uint8_t addr7, uint8_t reg, uint8_t val);
    uint32_t (*pio_read32)(void *ctx, uint32_t offset);
    void     (*delay_us)(void *ctx, uint32_t us);
    void     (*on_set_input_limit_ma)(void *ctx, uint32_t ma);
    void     (*on_set_otg_vbus)(void *ctx, bool enable);
    void     (*on_vbus_notify)(void *ctx, bool present);
} MtkTypecOps;

typedef struct MtkTypecHw {
    MtkTypecOps    ops;
    MtkTypecConfig cfg;
    MtkTypecState  state;
    uint32_t       src_pdos[MTK_PD_MAX_OBJECTS];
    uint32_t       pending_req_mv;
    uint32_t       pending_req_ma;
    uint8_t        pending_req_pos;
    uint8_t        tx_msg_id;
    uint16_t       alert_mask;
    uint8_t        last_vbus_notified;
    bool           vbus_notified_once;
    bool           initialized;
} MtkTypecHw;

typedef struct MtkPdMsg {
    uint16_t header;
    uint8_t  frame_type;
    uint8_t  num_objs;
    uint32_t objs[MTK_PD_MAX_OBJECTS];
} MtkPdMsg;

// ============================================================================
// 5. Low-Level TCPC Register Helpers
// ============================================================================
static inline MtkTypecConfig mtk_typec_default_config(void) {
    MtkTypecConfig c;
    c.pd_enabled = true;
    c.drp_enabled = false;
    c.otg_vbus_allowed = false;
    c.max_pd_mv = MTK_TYPEC_SAFE_MAX_PD_MV;
    c.max_sink_ma = MTK_TYPEC_BOARD_MAX_SINK_MA;
    return c;
}

static inline void mtk_typec_sanitize_config(MtkTypecConfig *cfg) {
    if (!cfg) {
        return;
    }
    if (cfg->max_pd_mv < MTK_TYPEC_SAFE_MIN_PD_MV) {
        cfg->max_pd_mv = MTK_TYPEC_SAFE_MIN_PD_MV;
    }
    if (cfg->max_pd_mv > MTK_TYPEC_SAFE_MAX_PD_MV) {
        cfg->max_pd_mv = MTK_TYPEC_SAFE_MAX_PD_MV;
    }
    if (cfg->max_sink_ma < MTK_TYPEC_RP_DEF_MA) {
        cfg->max_sink_ma = MTK_TYPEC_RP_DEF_MA;
    }
    if (cfg->max_sink_ma > MTK_TYPEC_BOARD_MAX_SINK_MA) {
        cfg->max_sink_ma = MTK_TYPEC_BOARD_MAX_SINK_MA;
    }
}

static inline int mtk_typec_rd8(const MtkTypecHw *hw, uint8_t reg, uint8_t *out) {
    if (!hw || !hw->ops.i2c_read8 || !out) {
        return MTK_TYPEC_ERR_ARG;
    }
    return hw->ops.i2c_read8(hw->ops.ctx, MTK_TYPEC_UPM7610_ADDR7, reg, out) == 0
               ? MTK_TYPEC_OK
               : MTK_TYPEC_ERR_IO;
}

static inline int mtk_typec_wr8(const MtkTypecHw *hw, uint8_t reg, uint8_t val) {
    if (!hw || !hw->ops.i2c_write8) {
        return MTK_TYPEC_ERR_ARG;
    }
    return hw->ops.i2c_write8(hw->ops.ctx, MTK_TYPEC_UPM7610_ADDR7, reg, val) == 0
               ? MTK_TYPEC_OK
               : MTK_TYPEC_ERR_IO;
}

static inline int mtk_typec_rmw8(const MtkTypecHw *hw, uint8_t reg, uint8_t mask, uint8_t val) {
    uint8_t cur = 0u;
    int rc = mtk_typec_rd8(hw, reg, &cur);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    const uint8_t next = (uint8_t)((cur & (uint8_t)(~mask)) | (val & mask));
    return mtk_typec_wr8(hw, reg, next);
}

static inline int mtk_typec_rd16(const MtkTypecHw *hw, uint8_t reg, uint16_t *out) {
    if (!out) {
        return MTK_TYPEC_ERR_ARG;
    }
    uint8_t lo = 0u;
    uint8_t hi = 0u;
    int rc = mtk_typec_rd8(hw, reg, &lo);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    rc = mtk_typec_rd8(hw, (uint8_t)(reg + 1u), &hi);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    *out = (uint16_t)((uint32_t)lo | ((uint32_t)hi << 8));
    return MTK_TYPEC_OK;
}

static inline int mtk_typec_wr16(const MtkTypecHw *hw, uint8_t reg, uint16_t val) {
    int rc = mtk_typec_wr8(hw, reg, (uint8_t)(val & 0xFFu));
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    return mtk_typec_wr8(hw, (uint8_t)(reg + 1u), (uint8_t)((val >> 8) & 0xFFu));
}

// ============================================================================
// 6. Read-Only QEMU Dead-Bus Guard & GPIO69 IRQ Sense
// ============================================================================
static inline bool mtk_typec_pio_present(const MtkTypecOps *ops) {
    if (!ops || !ops->pio_read32) {
        return false;
    }
    const uint32_t din0 = ops->pio_read32(ops->ctx, MTK_TYPEC_PIO_DIN0);
    const uint32_t din2 = ops->pio_read32(ops->ctx, MTK_TYPEC_PIO_DIN2);
    if (din0 == UINT32_C(0xFFFFFFFF) || din2 == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    if (din0 == 0u && din2 == 0u) {
        return false;
    }
    return true;
}

// GPIO69 is active-low IRQ from UPM7610 (interrupts = <69 IRQ_TYPE_LEVEL_LOW>).
static inline bool mtk_typec_irq_asserted(const MtkTypecHw *hw) {
    if (!hw || !hw->ops.pio_read32) {
        return false;
    }
    const uint32_t din2 = hw->ops.pio_read32(hw->ops.ctx, MTK_TYPEC_PIO_DIN2);
    if (din2 == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    return (din2 & MTK_TYPEC_GPIO69_BIT) == 0u;
}

// ============================================================================
// 7. USB-PD Header / PDO / RDO Helpers (Zero FP, Zero 128-bit Div)
// ============================================================================
static inline uint16_t mtk_pd_make_header(uint8_t type, bool pwr_src, bool data_host,
                                          uint8_t rev, uint8_t msg_id, uint8_t num_objs) {
    const uint32_t h =
        ((uint32_t)(type & 0x1Fu)) |
        (data_host ? (UINT32_C(1) << 5) : 0u) |
        (((uint32_t)(rev & 0x03u)) << 6) |
        (pwr_src ? (UINT32_C(1) << 8) : 0u) |
        (((uint32_t)(msg_id & 0x07u)) << 9) |
        (((uint32_t)(num_objs & 0x07u)) << 12);
    return (uint16_t)h;
}

static inline uint8_t mtk_pd_hdr_type(uint16_t hdr) {
    return (uint8_t)(hdr & 0x1Fu);
}

static inline uint8_t mtk_pd_hdr_rev(uint16_t hdr) {
    return (uint8_t)((hdr >> 6) & 0x03u);
}

static inline uint8_t mtk_pd_hdr_cnt(uint16_t hdr) {
    return (uint8_t)((hdr >> 12) & 0x07u);
}

static inline bool mtk_pd_hdr_is_ext(uint16_t hdr) {
    return (hdr & (uint16_t)(1u << 15)) != 0u;
}

static inline uint32_t mtk_pdo_type(uint32_t pdo) {
    return (pdo >> 30) & 0x03u;
}

static inline uint32_t mtk_pdo_fixed_mv(uint32_t pdo) {
    return ((pdo >> 10) & 0x3FFu) * 50u;
}

static inline uint32_t mtk_pdo_fixed_ma(uint32_t pdo) {
    return (pdo & 0x3FFu) * 10u;
}

static inline uint32_t mtk_pdo_make_fixed(uint32_t mv, uint32_t ma, uint32_t flags) {
    const uint32_t v = ((mv / 50u) & 0x3FFu) << 10;
    const uint32_t c = ((ma / 10u) & 0x3FFu);
    return (MTK_PDO_TYPE_FIXED << 30) | flags | v | c;
}

static inline uint32_t mtk_rdo_make_fixed(uint8_t obj_pos, uint32_t op_ma,
                                          uint32_t max_ma, uint32_t flags) {
    const uint32_t pos = ((uint32_t)(obj_pos & 0x07u)) << MTK_RDO_OBJ_POS_SHIFT;
    const uint32_t op  = ((op_ma / 10u) & 0x3FFu) << MTK_RDO_OP_CURR_SHIFT;
    const uint32_t mx  = ((max_ma / 10u) & 0x3FFu) << MTK_RDO_MAX_CURR_SHIFT;
    return pos | flags | op | mx;
}

// Select highest safe Fixed PDO within [5000 mV .. cfg->max_pd_mv], clamped to cfg->max_sink_ma.
// Returns 1-based PDO object position (1..7), or 0 if no valid Fixed PDO exists.
static inline uint8_t mtk_typec_select_sink_pdo(const uint32_t *src_pdos, uint8_t pdo_count,
                                                const MtkTypecConfig *cfg,
                                                uint32_t *out_mv, uint32_t *out_ma,
                                                uint32_t *out_rdo) {
    if (!src_pdos || pdo_count == 0u || !cfg) {
        return 0u;
    }
    const uint8_t n = (pdo_count > MTK_PD_MAX_OBJECTS) ? (uint8_t)MTK_PD_MAX_OBJECTS : pdo_count;
    uint8_t best_pos = 0u;
    uint32_t best_mv = 0u;
    uint32_t best_ma = 0u;
    uint32_t best_mw = 0u;

    for (uint8_t i = 0u; i < n; ++i) {
        const uint32_t pdo = src_pdos[i];
        if (mtk_pdo_type(pdo) != MTK_PDO_TYPE_FIXED) {
            continue;
        }
        const uint32_t mv = mtk_pdo_fixed_mv(pdo);
        const uint32_t src_ma = mtk_pdo_fixed_ma(pdo);
        if (mv < MTK_TYPEC_SAFE_MIN_PD_MV || mv > cfg->max_pd_mv || src_ma == 0u) {
            continue;
        }
        const uint32_t eff_ma = (src_ma < cfg->max_sink_ma) ? src_ma : cfg->max_sink_ma;
        const uint32_t mw = (mv / 10u) * (eff_ma / 10u); // scaled power (0.1 mW units, no overflow)
        if (best_pos == 0u || mw > best_mw || (mw == best_mw && mv > best_mv)) {
            best_pos = (uint8_t)(i + 1u);
            best_mv = mv;
            best_ma = eff_ma;
            best_mw = mw;
        }
    }

    if (best_pos == 0u) {
        return 0u;
    }
    uint32_t flags = MTK_RDO_USB_COMM | MTK_RDO_NO_SUSPEND;
    if (best_ma < cfg->max_sink_ma) {
        flags |= MTK_RDO_CAP_MISMATCH;
    }
    const uint32_t rdo = mtk_rdo_make_fixed(best_pos, best_ma, cfg->max_sink_ma, flags);
    if (out_mv)  *out_mv = best_mv;
    if (out_ma)  *out_ma = best_ma;
    if (out_rdo) *out_rdo = rdo;
    return best_pos;
}

// ============================================================================
// 8. CC Decode & Role / Orientation State Machine
// ============================================================================
static inline uint8_t mtk_tcpci_decode_cc(uint8_t raw_cc, bool as_sink) {
    switch (raw_cc & 0x03u) {
    case 0x01u:
        return as_sink ? (uint8_t)MTK_TYPEC_CC_RP_DEF : (uint8_t)MTK_TYPEC_CC_RA;
    case 0x02u:
        return as_sink ? (uint8_t)MTK_TYPEC_CC_RP_1_5 : (uint8_t)MTK_TYPEC_CC_RD;
    case 0x03u:
        return as_sink ? (uint8_t)MTK_TYPEC_CC_RP_3_0 : (uint8_t)MTK_TYPEC_CC_OPEN;
    default:
        return (uint8_t)MTK_TYPEC_CC_OPEN;
    }
}

static inline bool mtk_typec_cc_is_rp(uint8_t cc) {
    return cc == MTK_TYPEC_CC_RP_DEF || cc == MTK_TYPEC_CC_RP_1_5 || cc == MTK_TYPEC_CC_RP_3_0;
}

static inline uint32_t mtk_typec_rp_to_ma(uint8_t cc) {
    switch (cc) {
    case MTK_TYPEC_CC_RP_3_0: return MTK_TYPEC_RP_3_0_MA;
    case MTK_TYPEC_CC_RP_1_5: return MTK_TYPEC_RP_1_5_MA;
    case MTK_TYPEC_CC_RP_DEF: return MTK_TYPEC_RP_DEF_MA;
    default:                  return 0u;
    }
}

// ============================================================================
// 9. UPM7610 Probe, Vendor Trim, Init, & PD Messaging
// ============================================================================
static inline void mtk_typec_hw_init_struct(MtkTypecHw *hw, const MtkTypecOps *ops,
                                            const MtkTypecConfig *cfg) {
    if (!hw) {
        return;
    }
    for (size_t i = 0u; i < sizeof(*hw); ++i) {
        ((uint8_t *)hw)[i] = 0u;
    }
    if (ops) {
        hw->ops = *ops;
    }
    hw->cfg = cfg ? *cfg : mtk_typec_default_config();
    mtk_typec_sanitize_config(&hw->cfg);
    hw->state.pd_rev = MTK_PD_REV20;
}

// Strictly read-only probe: checks PIO dead-bus guard and UPM7610 VID/PID/DID.
// Performs ZERO register writes.
static inline int mtk_typec_probe_readonly(MtkTypecHw *hw) {
    if (!hw || !hw->ops.i2c_read8) {
        return MTK_TYPEC_ERR_ARG;
    }
    if (hw->ops.pio_read32 && !mtk_typec_pio_present(&hw->ops)) {
        return MTK_TYPEC_ERR_NO_HW;
    }
    uint16_t vid = 0u;
    uint16_t pid = 0u;
    uint16_t did = 0u;
    int rc = mtk_typec_rd16(hw, TCPC_REG_VENDOR_ID, &vid);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    rc = mtk_typec_rd16(hw, TCPC_REG_PRODUCT_ID, &pid);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    rc = mtk_typec_rd16(hw, TCPC_REG_BCD_DEV, &did);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    if (vid != MTK_TYPEC_UPM7610_VID || pid != MTK_TYPEC_UPM7610_PID) {
        return MTK_TYPEC_ERR_BAD_ID;
    }
    hw->state.vendor_id = vid;
    hw->state.product_id = pid;
    hw->state.device_id = did;
    return MTK_TYPEC_OK;
}

// Vendor trim fix-up from tcpci_upm7610.c:70-89 ("optimization at 1101").
static inline int mtk_upm7610_trim(MtkTypecHw *hw) {
    int rc = mtk_typec_wr8(hw, UPM7610_REG_HIDDEN_MODE, UPM7610_HIDDEN_MODE_KEY);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    uint8_t b9 = 0u;
    rc = mtk_typec_rd8(hw, UPM7610_REG_DEBUG_B9, &b9);
    if (rc == MTK_TYPEC_OK && (((b9 >> 4) & 0x0Fu) != 1u)) {
        rc = mtk_typec_rmw8(hw, UPM7610_REG_TRIM_C5, 0x07u, 0x03u);
        if (rc == MTK_TYPEC_OK) {
            rc = mtk_typec_rmw8(hw, UPM7610_REG_TRIM_C6, 0x03u, 0x02u);
        }
    }
    const int rc2 = mtk_typec_wr8(hw, UPM7610_REG_HIDDEN_MODE, 0x00u);
    return (rc != MTK_TYPEC_OK) ? rc : rc2;
}

static inline int mtk_typec_arm_port_role(MtkTypecHw *hw) {
    if (hw->cfg.drp_enabled) {
        const uint8_t role = (uint8_t)(
            TCPC_ROLE_CTRL_DRP |
            ((uint8_t)TCPC_ROLE_CTRL_RP_DEF << TCPC_ROLE_CTRL_RP_SHIFT) |
            ((uint8_t)TCPC_ROLE_CTRL_CC_RD << TCPC_ROLE_CTRL_CC2_SHIFT) |
            ((uint8_t)TCPC_ROLE_CTRL_CC_RD << TCPC_ROLE_CTRL_CC1_SHIFT));
        int rc = mtk_typec_wr8(hw, TCPC_REG_ROLE_CTRL, role);
        if (rc != MTK_TYPEC_OK) {
            return rc;
        }
        return mtk_typec_wr8(hw, TCPC_REG_COMMAND, TCPC_CMD_LOOK4CONNECTION);
    }
    // Safe Sink-only (Rd/Rd), matching mt6789-coolpad-cpday11.dts:1054-1055.
    const uint8_t role = (uint8_t)(
        ((uint8_t)TCPC_ROLE_CTRL_CC_RD << TCPC_ROLE_CTRL_CC2_SHIFT) |
        ((uint8_t)TCPC_ROLE_CTRL_CC_RD << TCPC_ROLE_CTRL_CC1_SHIFT));
    return mtk_typec_wr8(hw, TCPC_REG_ROLE_CTRL, role);
}

static inline int mtk_typec_apply_pd_rx(MtkTypecHw *hw, bool enable) {
    const uint8_t val = (enable && hw->cfg.pd_enabled)
                            ? (uint8_t)(TCPC_RX_DETECT_SOP | TCPC_RX_DETECT_HARD_RESET)
                            : 0u;
    return mtk_typec_wr8(hw, TCPC_REG_RX_DETECT, val);
}

static inline void mtk_typec_reset_pd_contract(MtkTypecHw *hw) {
    hw->state.pd_state = MTK_PD_STATE_IDLE;
    hw->state.pd_rev = MTK_PD_REV20;
    hw->state.src_pdo_count = 0u;
    hw->state.selected_pdo_pos = 0u;
    hw->state.pd_contract_mv = 0u;
    hw->state.pd_contract_ma = 0u;
    hw->pending_req_mv = 0u;
    hw->pending_req_ma = 0u;
    hw->pending_req_pos = 0u;
    hw->tx_msg_id = 0u;
}

static inline int mtk_typec_send_pd_msg(MtkTypecHw *hw, uint8_t type, bool is_data,
                                        const uint32_t *objs, uint8_t num_objs) {
    if (!hw || num_objs > MTK_PD_MAX_OBJECTS) {
        return MTK_TYPEC_ERR_ARG;
    }
    const uint8_t cnt = is_data ? num_objs : 0u;
    const bool pwr_src = (hw->state.port_role == MTK_TYPEC_ROLE_SOURCE);
    const uint8_t rev = (hw->state.pd_rev >= MTK_PD_REV30) ? MTK_PD_REV30 : MTK_PD_REV20;
    const uint16_t hdr = mtk_pd_make_header(type, pwr_src, pwr_src, rev, hw->tx_msg_id, cnt);
    hw->tx_msg_id = (uint8_t)((hw->tx_msg_id + 1u) & 0x07u);

    const uint8_t byte_cnt = (uint8_t)(2u + cnt * 4u);
    int rc = mtk_typec_wr8(hw, TCPC_REG_TX_BYTE_CNT, byte_cnt);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    rc = mtk_typec_wr16(hw, TCPC_REG_TX_HDR, hdr);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    for (uint8_t i = 0u; i < cnt; ++i) {
        const uint32_t w = objs[i];
        const uint8_t base = (uint8_t)(TCPC_REG_TX_DATA + i * 4u);
        rc = mtk_typec_wr8(hw, base + 0u, (uint8_t)(w & 0xFFu));
        if (rc != MTK_TYPEC_OK) return rc;
        rc = mtk_typec_wr8(hw, base + 1u, (uint8_t)((w >> 8) & 0xFFu));
        if (rc != MTK_TYPEC_OK) return rc;
        rc = mtk_typec_wr8(hw, base + 2u, (uint8_t)((w >> 16) & 0xFFu));
        if (rc != MTK_TYPEC_OK) return rc;
        rc = mtk_typec_wr8(hw, base + 3u, (uint8_t)((w >> 24) & 0xFFu));
        if (rc != MTK_TYPEC_OK) return rc;
    }

    // PD3.0: 2 retries; PD2.0: 3 retries (tcpci.c:622-626)
    const uint8_t retries = (rev >= MTK_PD_REV30) ? 2u : 3u;
    const uint8_t tx_reg = (uint8_t)((retries << TCPC_TRANSMIT_RETRY_SHIFT) | TCPC_TRANSMIT_TYPE_SOP);
    rc = mtk_typec_wr8(hw, TCPC_REG_TRANSMIT, tx_reg);
    if (rc == MTK_TYPEC_OK) {
        hw->state.pd_tx_count += 1u;
    }
    return rc;
}

static inline int mtk_typec_update_cc_and_power(MtkTypecHw *hw) {
    uint8_t role_ctrl = 0u;
    uint8_t cc_status = 0u;
    uint8_t pwr_status = 0u;
    uint16_t vbus_raw = 0u;

    int rc = mtk_typec_rd8(hw, TCPC_REG_ROLE_CTRL, &role_ctrl);
    if (rc != MTK_TYPEC_OK) return rc;
    rc = mtk_typec_rd8(hw, TCPC_REG_CC_STATUS, &cc_status);
    if (rc != MTK_TYPEC_OK) return rc;
    rc = mtk_typec_rd8(hw, TCPC_REG_POWER_STATUS, &pwr_status);
    if (rc != MTK_TYPEC_OK) return rc;
    if (mtk_typec_rd16(hw, TCPC_REG_VBUS_VOLTAGE, &vbus_raw) == MTK_TYPEC_OK) {
        hw->state.vbus_mv = (uint32_t)(vbus_raw & TCPC_VBUS_VOLTAGE_MASK) * TCPC_VBUS_VOLTAGE_LSB_MV;
    }

    const bool vbus_pres = (pwr_status & TCPC_PWR_STATUS_VBUS_PRES) != 0u;
    const bool src_vbus  = (pwr_status & TCPC_PWR_STATUS_SOURCING_VBUS) != 0u;
    const bool term_rd   = (cc_status & TCPC_CC_STATUS_TERM) != 0u;
    const bool drp_bit   = (role_ctrl & TCPC_ROLE_CTRL_DRP) != 0u;
    const bool cc1_rd    = (!drp_bit) && (((role_ctrl >> TCPC_ROLE_CTRL_CC1_SHIFT) & 0x03u) == TCPC_ROLE_CTRL_CC_RD);
    const bool cc2_rd    = (!drp_bit) && (((role_ctrl >> TCPC_ROLE_CTRL_CC2_SHIFT) & 0x03u) == TCPC_ROLE_CTRL_CC_RD);

    const uint8_t cc1 = mtk_tcpci_decode_cc((uint8_t)((cc_status >> TCPC_CC_STATUS_CC1_SHIFT) & 0x03u),
                                            term_rd || cc1_rd);
    const uint8_t cc2 = mtk_tcpci_decode_cc((uint8_t)((cc_status >> TCPC_CC_STATUS_CC2_SHIFT) & 0x03u),
                                            term_rd || cc2_rd);

    hw->state.cc1_state = cc1;
    hw->state.cc2_state = cc2;
    hw->state.vbus_present = vbus_pres ? 1u : 0u;

    const uint8_t prev_role = hw->state.port_role;
    uint8_t new_orient = MTK_TYPEC_ORIENT_NONE;
    uint8_t new_role = MTK_TYPEC_ROLE_DETACHED;
    uint32_t new_rp_ma = 0u;

    const bool cc1_rp = mtk_typec_cc_is_rp(cc1);
    const bool cc2_rp = mtk_typec_cc_is_rp(cc2);

    if ((cc_status & TCPC_CC_STATUS_TOGGLING) != 0u) {
        new_role = MTK_TYPEC_ROLE_DETACHED;
        new_orient = MTK_TYPEC_ORIENT_NONE;
    } else if (cc1_rp && cc2_rp) {
        new_role = MTK_TYPEC_ROLE_DEBUG_ACC;
        new_orient = MTK_TYPEC_ORIENT_CC1;
        new_rp_ma = mtk_typec_rp_to_ma(cc1);
    } else if (cc1_rp && cc2 == MTK_TYPEC_CC_OPEN) {
        new_role = MTK_TYPEC_ROLE_SINK;
        new_orient = MTK_TYPEC_ORIENT_CC1;
        new_rp_ma = mtk_typec_rp_to_ma(cc1);
    } else if (cc2_rp && cc1 == MTK_TYPEC_CC_OPEN) {
        new_role = MTK_TYPEC_ROLE_SINK;
        new_orient = MTK_TYPEC_ORIENT_CC2;
        new_rp_ma = mtk_typec_rp_to_ma(cc2);
    } else if (cc1 == MTK_TYPEC_CC_RA && cc2 == MTK_TYPEC_CC_RA) {
        new_role = MTK_TYPEC_ROLE_AUDIO_ACC;
        new_orient = MTK_TYPEC_ORIENT_CC1;
    } else if (cc1 == MTK_TYPEC_CC_RD && cc2 == MTK_TYPEC_CC_RD) {
        new_role = MTK_TYPEC_ROLE_DEBUG_ACC;
        new_orient = MTK_TYPEC_ORIENT_CC1;
    } else if (cc1 == MTK_TYPEC_CC_RD && (cc2 == MTK_TYPEC_CC_OPEN || cc2 == MTK_TYPEC_CC_RA)) {
        new_role = MTK_TYPEC_ROLE_SOURCE;
        new_orient = MTK_TYPEC_ORIENT_CC1;
    } else if (cc2 == MTK_TYPEC_CC_RD && (cc1 == MTK_TYPEC_CC_OPEN || cc1 == MTK_TYPEC_CC_RA)) {
        new_role = MTK_TYPEC_ROLE_SOURCE;
        new_orient = MTK_TYPEC_ORIENT_CC2;
    }

    // Apply polarity orientation to TCPC hardware when attached
    if (new_orient != MTK_TYPEC_ORIENT_NONE && new_orient != hw->state.orientation) {
        const uint8_t orient_bit = (new_orient == MTK_TYPEC_ORIENT_CC2) ? TCPC_CTRL_ORIENTATION : 0u;
        (void)mtk_typec_wr8(hw, TCPC_REG_TCPC_CTRL, orient_bit);
        (void)mtk_typec_rmw8(hw, TCPC_REG_CONFIG_STD_OUTPUT, TCPC_STD_OUT_ORIENTATION, orient_bit);
    }

    hw->state.orientation = new_orient;
    hw->state.port_role = new_role;
    hw->state.rp_current_ma = new_rp_ma;

    // Handle role transitions
    if (new_role == MTK_TYPEC_ROLE_DETACHED) {
        if (prev_role != MTK_TYPEC_ROLE_DETACHED) {
            mtk_typec_reset_pd_contract(hw);
            (void)mtk_typec_apply_pd_rx(hw, false);
            if (hw->state.sourcing_vbus) {
                if (hw->ops.on_set_otg_vbus) {
                    hw->ops.on_set_otg_vbus(hw->ops.ctx, false);
                }
                (void)mtk_typec_wr8(hw, TCPC_REG_COMMAND, TCPC_CMD_DISABLE_SRC_VBUS);
                hw->state.sourcing_vbus = 0u;
            }
            (void)mtk_typec_wr8(hw, TCPC_REG_COMMAND, TCPC_CMD_DISABLE_SINK_VBUS);
            (void)mtk_typec_arm_port_role(hw);
        }
    } else if (new_role == MTK_TYPEC_ROLE_SINK) {
        if (hw->state.sourcing_vbus) {
            if (hw->ops.on_set_otg_vbus) {
                hw->ops.on_set_otg_vbus(hw->ops.ctx, false);
            }
            (void)mtk_typec_wr8(hw, TCPC_REG_COMMAND, TCPC_CMD_DISABLE_SRC_VBUS);
            hw->state.sourcing_vbus = 0u;
        }
        if (prev_role != MTK_TYPEC_ROLE_SINK) {
            // Configure UFP/Sink header & enable PD RX
            (void)mtk_typec_wr8(hw, TCPC_REG_MSG_HDR_INFO,
                                (uint8_t)(MTK_PD_REV20 << TCPC_MSG_HDR_REV_SHIFT));
            (void)mtk_typec_wr8(hw, TCPC_REG_COMMAND, TCPC_CMD_SINK_VBUS);
            (void)mtk_typec_apply_pd_rx(hw, true);
            hw->state.pd_state = hw->cfg.pd_enabled ? (uint8_t)MTK_PD_STATE_SNK_WAIT_CAP
                                                    : (uint8_t)MTK_PD_STATE_IDLE;
        }
        // Only apply Type-C Rp current limit if no active PD contract has superseded it
        if (hw->state.pd_contract_ma == 0u && new_rp_ma > 0u) {
            const uint32_t target_ma = (new_rp_ma > hw->cfg.max_sink_ma)
                                           ? hw->cfg.max_sink_ma
                                           : new_rp_ma;
            if (target_ma != hw->state.applied_ilim_ma) {
                hw->state.applied_ilim_ma = target_ma;
                if (hw->ops.on_set_input_limit_ma) {
                    hw->ops.on_set_input_limit_ma(hw->ops.ctx, target_ma);
                }
            }
        }
    } else if (new_role == MTK_TYPEC_ROLE_SOURCE) {
        if (prev_role != MTK_TYPEC_ROLE_SOURCE) {
            mtk_typec_reset_pd_contract(hw);
            (void)mtk_typec_wr8(hw, TCPC_REG_COMMAND, TCPC_CMD_DISABLE_SINK_VBUS);
            if (hw->cfg.otg_vbus_allowed && hw->ops.on_set_otg_vbus) {
                hw->ops.on_set_otg_vbus(hw->ops.ctx, true);
                (void)mtk_typec_wr8(hw, TCPC_REG_COMMAND, TCPC_CMD_SRC_VBUS_DEFAULT);
                hw->state.sourcing_vbus = 1u;
            }
        } else {
            hw->state.sourcing_vbus = (src_vbus || hw->state.sourcing_vbus != 0u) ? 1u : 0u;
        }
    }

    // Notify USB peripheral stack on VBUS presence transitions (sink attach/detach)
    const uint8_t usb_vbus = (vbus_pres && new_role != MTK_TYPEC_ROLE_SOURCE) ? 1u : 0u;
    if (!hw->vbus_notified_once || usb_vbus != hw->last_vbus_notified) {
        hw->vbus_notified_once = true;
        hw->last_vbus_notified = usb_vbus;
        if (hw->ops.on_vbus_notify) {
            hw->ops.on_vbus_notify(hw->ops.ctx, usb_vbus != 0u);
        }
    }

    return MTK_TYPEC_OK;
}

static inline int mtk_typec_init(MtkTypecHw *hw) {
    int rc = mtk_typec_probe_readonly(hw);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }

    // 1. Vendor software reset (tcpci_upm7610.c:146-154)
    rc = mtk_typec_wr8(hw, UPM7610_REG_RESET_CTRL, 1u);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    if (hw->ops.delay_us) {
        hw->ops.delay_us(hw->ops.ctx, 2000u);
    }

    // 2. Mask all alerts during initialization
    rc = mtk_typec_wr16(hw, TCPC_REG_ALERT_MASK, 0u);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }

    // 3. Wait for TCPC POWER_STATUS.UNINIT to clear (bounded 100 iterations)
    bool ready = false;
    for (unsigned i = 0u; i < 100u; ++i) {
        uint8_t pwr = 0u;
        rc = mtk_typec_rd8(hw, TCPC_REG_POWER_STATUS, &pwr);
        if (rc != MTK_TYPEC_OK) {
            return rc;
        }
        if ((pwr & TCPC_PWR_STATUS_UNINIT) == 0u) {
            ready = true;
            break;
        }
        if (hw->ops.delay_us) {
            hw->ops.delay_us(hw->ops.ctx, 5000u);
        }
    }
    if (!ready) {
        return MTK_TYPEC_ERR_TIMEOUT;
    }

    // 4. Clear reset-to-default fault flag
    rc = mtk_typec_wr8(hw, TCPC_REG_FAULT_STATUS, TCPC_FAULT_ALL_REG_RST);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }

    // 5. Vendor init (tcpci_upm7610.c:91-116): exit shutdown, rev1 VCONN OV bit, hidden trim
    rc = mtk_typec_rmw8(hw, UPM7610_REG_CC_CTRL, UPM7610_CC_CTRL_DISABLED_REQ, 0u);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    if (hw->state.device_id == MTK_TYPEC_UPM7610_DID_REV1) {
        rc = mtk_typec_wr8(hw, TCPC_REG_FAULT_CTRL, UPM7610_FAULT_CTRL_DIS_VCONN_OV);
        if (rc != MTK_TYPEC_OK) {
            return rc;
        }
    }
    (void)mtk_upm7610_trim(hw);
    if (hw->ops.delay_us) {
        hw->ops.delay_us(hw->ops.ctx, 1500u);
    }

    // 6. Clear all pending alerts, enable VBUS detect, configure role & PD RX
    rc = mtk_typec_wr16(hw, TCPC_REG_ALERT, 0xFFFFu);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    rc = mtk_typec_wr8(hw, TCPC_REG_POWER_STATUS_MASK, TCPC_PWR_STATUS_VBUS_PRES);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    rc = mtk_typec_wr8(hw, TCPC_REG_COMMAND, TCPC_CMD_ENABLE_VBUS_DETECT);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    rc = mtk_typec_arm_port_role(hw);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    rc = mtk_typec_wr8(hw, TCPC_REG_MSG_HDR_INFO,
                       (uint8_t)(MTK_PD_REV20 << TCPC_MSG_HDR_REV_SHIFT));
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    rc = mtk_typec_apply_pd_rx(hw, false);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }

    // 7. Unmask UPM7610 TCPCi alerts
    hw->alert_mask = TCPC_ALERT_MASK_UPM7610;
    rc = mtk_typec_wr16(hw, TCPC_REG_ALERT_MASK, hw->alert_mask);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }

    hw->initialized = true;
    mtk_typec_reset_pd_contract(hw);
    return mtk_typec_update_cc_and_power(hw);
}

static inline int mtk_typec_read_pd_rx_buffer(MtkTypecHw *hw, MtkPdMsg *out) {
    if (!hw || !out) {
        return MTK_TYPEC_ERR_ARG;
    }
    for (size_t i = 0u; i < sizeof(*out); ++i) {
        ((uint8_t *)out)[i] = 0u;
    }

    uint8_t cnt = 0u;
    int rc = mtk_typec_rd8(hw, TCPC_REG_RX_BYTE_CNT, &cnt);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    uint8_t frame_type = 0u;
    rc = mtk_typec_rd8(hw, TCPC_REG_RX_BUF_FRAME_TYPE, &frame_type);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }
    uint16_t hdr = 0u;
    rc = mtk_typec_rd16(hw, TCPC_REG_RX_HDR, &hdr);
    if (rc != MTK_TYPEC_OK) {
        return rc;
    }

    // TCPCi Rev 2.0 Table 4-36: cnt = 1 (frame_type) + 2 (header) + payload_bytes
    uint32_t payload_bytes = (cnt > 3u) ? (uint32_t)(cnt - 3u) : 0u;
    if (payload_bytes > MTK_PD_MAX_OBJECTS * 4u) {
        payload_bytes = MTK_PD_MAX_OBJECTS * 4u;
    }
    const uint8_t num_objs = (uint8_t)(payload_bytes / 4u);
    for (uint8_t i = 0u; i < num_objs; ++i) {
        uint8_t b0 = 0u, b1 = 0u, b2 = 0u, b3 = 0u;
        const uint8_t base = (uint8_t)(TCPC_REG_RX_DATA + i * 4u);
        if (mtk_typec_rd8(hw, base + 0u, &b0) != MTK_TYPEC_OK ||
            mtk_typec_rd8(hw, base + 1u, &b1) != MTK_TYPEC_OK ||
            mtk_typec_rd8(hw, base + 2u, &b2) != MTK_TYPEC_OK ||
            mtk_typec_rd8(hw, base + 3u, &b3) != MTK_TYPEC_OK) {
            return MTK_TYPEC_ERR_IO;
        }
        out->objs[i] = (uint32_t)b0 | ((uint32_t)b1 << 8) |
                       ((uint32_t)b2 << 16) | ((uint32_t)b3 << 24);
    }

    out->header = hdr;
    out->frame_type = (uint8_t)(frame_type & 0x07u);
    out->num_objs = num_objs;
    return MTK_TYPEC_OK;
}

static inline void mtk_typec_process_pd_msg(MtkTypecHw *hw, const MtkPdMsg *msg) {
    if (!hw || !msg || !hw->cfg.pd_enabled) {
        return;
    }
    if (msg->frame_type != TCPC_TRANSMIT_TYPE_SOP) {
        return;
    }
    hw->state.pd_rx_count += 1u;

    const uint8_t msg_type = mtk_pd_hdr_type(msg->header);
    const uint8_t hdr_cnt  = mtk_pd_hdr_cnt(msg->header);
    const uint8_t msg_rev  = mtk_pd_hdr_rev(msg->header);

    if (mtk_pd_hdr_is_ext(msg->header)) {
        if (msg_rev >= MTK_PD_REV30) {
            (void)mtk_typec_send_pd_msg(hw, MTK_PD_CTRL_NOT_SUPP, false, NULL, 0u);
        }
        return;
    }

    if (hdr_cnt > 0u) {
        // Data message
        if (msg_type == MTK_PD_DATA_SOURCE_CAP) {
            const uint8_t n = (msg->num_objs < hdr_cnt) ? msg->num_objs : hdr_cnt;
            const uint8_t clamped = (n > MTK_PD_MAX_OBJECTS) ? (uint8_t)MTK_PD_MAX_OBJECTS : n;
            hw->state.src_pdo_count = clamped;
            for (uint8_t i = 0u; i < clamped; ++i) {
                hw->src_pdos[i] = msg->objs[i];
            }
            hw->state.pd_rev = (msg_rev >= MTK_PD_REV30) ? MTK_PD_REV30 : MTK_PD_REV20;
            (void)mtk_typec_wr8(hw, TCPC_REG_MSG_HDR_INFO,
                                (uint8_t)(hw->state.pd_rev << TCPC_MSG_HDR_REV_SHIFT));

            uint32_t req_mv = 0u;
            uint32_t req_ma = 0u;
            uint32_t rdo = 0u;
            const uint8_t pos = mtk_typec_select_sink_pdo(
                hw->src_pdos, clamped, &hw->cfg, &req_mv, &req_ma, &rdo);
            if (pos > 0u) {
                hw->pending_req_pos = pos;
                hw->pending_req_mv = req_mv;
                hw->pending_req_ma = req_ma;
                if (mtk_typec_send_pd_msg(hw, MTK_PD_DATA_REQUEST, true, &rdo, 1u) == MTK_TYPEC_OK) {
                    hw->state.pd_state = MTK_PD_STATE_SNK_REQ_SENT;
                }
            }
        }
        return;
    }

    // Control message (hdr_cnt == 0)
    switch (msg_type) {
    case MTK_PD_CTRL_ACCEPT:
        if (hw->state.pd_state == MTK_PD_STATE_SNK_REQ_SENT) {
            hw->state.pd_state = MTK_PD_STATE_SNK_ACCEPTED;
        }
        break;
    case MTK_PD_CTRL_PS_RDY:
        if (hw->state.pd_state == MTK_PD_STATE_SNK_ACCEPTED ||
            hw->state.pd_state == MTK_PD_STATE_SNK_REQ_SENT) {
            hw->state.selected_pdo_pos = hw->pending_req_pos;
            hw->state.pd_contract_mv = hw->pending_req_mv;
            hw->state.pd_contract_ma = hw->pending_req_ma;
            hw->state.pd_state = MTK_PD_STATE_SNK_READY;
            if (hw->state.pd_contract_ma > 0u) {
                const uint32_t ilim = (hw->state.pd_contract_ma > hw->cfg.max_sink_ma)
                                          ? hw->cfg.max_sink_ma
                                          : hw->state.pd_contract_ma;
                hw->state.applied_ilim_ma = ilim;
                if (hw->ops.on_set_input_limit_ma) {
                    hw->ops.on_set_input_limit_ma(hw->ops.ctx, ilim);
                }
            }
        }
        break;
    case MTK_PD_CTRL_REJECT:
    case MTK_PD_CTRL_WAIT:
        hw->state.pd_state = MTK_PD_STATE_SNK_REJECTED;
        break;
    case MTK_PD_CTRL_GET_SINK_CAP: {
        uint32_t sink_pdos[2];
        uint8_t cnt = 1u;
        sink_pdos[0] = mtk_pdo_make_fixed(MTK_TYPEC_SAFE_MIN_PD_MV, hw->cfg.max_sink_ma,
                                          MTK_PDO_FIXED_USB_COMM);
        if (hw->cfg.max_pd_mv >= MTK_TYPEC_SAFE_MAX_PD_MV) {
            sink_pdos[1] = mtk_pdo_make_fixed(MTK_TYPEC_SAFE_MAX_PD_MV, hw->cfg.max_sink_ma, 0u);
            cnt = 2u;
        }
        (void)mtk_typec_send_pd_msg(hw, MTK_PD_DATA_SINK_CAP, true, sink_pdos, cnt);
        break;
    }
    case MTK_PD_CTRL_SOFT_RESET:
        hw->tx_msg_id = 0u;
        (void)mtk_typec_send_pd_msg(hw, MTK_PD_CTRL_ACCEPT, false, NULL, 0u);
        break;
    default:
        break;
    }
}

// Drain pending TCPCi ALERTs (bounded loop so a stuck line can never hang).
// Returns true if at least one alert bit was serviced.
static inline bool mtk_typec_handle_irq(MtkTypecHw *hw) {
    if (!hw || !hw->initialized) {
        return false;
    }
    bool handled_any = false;

    for (unsigned iter = 0u; iter < 8u; ++iter) {
        uint16_t status = 0u;
        if (mtk_typec_rd16(hw, TCPC_REG_ALERT, &status) != MTK_TYPEC_OK) {
            break;
        }
        if ((status & hw->alert_mask) == 0u) {
            break;
        }
        handled_any = true;
        hw->state.irq_count += 1u;

        // Clear everything EXCEPT RX_STATUS first (tcpci.c:730-735)
        const uint16_t non_rx = (uint16_t)(status & (uint16_t)(~TCPC_ALERT_RX_STATUS));
        if (non_rx != 0u) {
            (void)mtk_typec_wr16(hw, TCPC_REG_ALERT, non_rx);
        }

        if ((status & TCPC_ALERT_POWER_STATUS) != 0u) {
            uint8_t pmask = 0u;
            if (mtk_typec_rd8(hw, TCPC_REG_POWER_STATUS_MASK, &pmask) == MTK_TYPEC_OK &&
                pmask == 0xFFu) {
                // TCPC underwent an unexpected hardware reset (tcpci.c:746)
                hw->state.tcpc_reset_count += 1u;
                (void)mtk_typec_init(hw);
                break;
            }
        }

        if ((status & (TCPC_ALERT_CC_STATUS | TCPC_ALERT_POWER_STATUS)) != 0u) {
            (void)mtk_typec_update_cc_and_power(hw);
        }

        if ((status & TCPC_ALERT_RX_STATUS) != 0u) {
            MtkPdMsg msg;
            const int rx_rc = mtk_typec_read_pd_rx_buffer(hw, &msg);
            // Clear RX_STATUS AFTER reading the RX buffer!
            (void)mtk_typec_wr16(hw, TCPC_REG_ALERT, TCPC_ALERT_RX_STATUS);
            if (rx_rc == MTK_TYPEC_OK) {
                mtk_typec_process_pd_msg(hw, &msg);
            }
        }

        if ((status & TCPC_ALERT_RX_HARD_RST) != 0u) {
            hw->state.hard_reset_count += 1u;
            mtk_typec_reset_pd_contract(hw);
            if (hw->state.port_role == MTK_TYPEC_ROLE_SINK) {
                hw->state.pd_state = hw->cfg.pd_enabled ? (uint8_t)MTK_PD_STATE_SNK_WAIT_CAP
                                                        : (uint8_t)MTK_PD_STATE_IDLE;
                const uint32_t safe_ma = (hw->state.rp_current_ma > 0u &&
                                          hw->state.rp_current_ma <= hw->cfg.max_sink_ma)
                                             ? hw->state.rp_current_ma
                                             : MTK_TYPEC_RP_DEF_MA;
                hw->state.applied_ilim_ma = safe_ma;
                if (hw->ops.on_set_input_limit_ma) {
                    hw->ops.on_set_input_limit_ma(hw->ops.ctx, safe_ma);
                }
            }
        }

        if ((status & TCPC_ALERT_FAULT) != 0u) {
            uint8_t fstat = 0u;
            if (mtk_typec_rd8(hw, TCPC_REG_FAULT_STATUS, &fstat) == MTK_TYPEC_OK && fstat != 0u) {
                (void)mtk_typec_wr8(hw, TCPC_REG_FAULT_STATUS, fstat);
            }
        }
    }

    return handled_any;
}

static inline void mtk_typec_shutdown(MtkTypecHw *hw) {
    if (!hw || !hw->initialized) {
        return;
    }
    if (hw->state.sourcing_vbus) {
        if (hw->ops.on_set_otg_vbus) {
            hw->ops.on_set_otg_vbus(hw->ops.ctx, false);
        }
        (void)mtk_typec_wr8(hw, TCPC_REG_COMMAND, TCPC_CMD_DISABLE_SRC_VBUS);
        hw->state.sourcing_vbus = 0u;
    }
    (void)mtk_typec_apply_pd_rx(hw, false);
    (void)mtk_typec_wr16(hw, TCPC_REG_ALERT_MASK, 0u);
    hw->initialized = false;
}

#ifdef __cplusplus
}
#endif
