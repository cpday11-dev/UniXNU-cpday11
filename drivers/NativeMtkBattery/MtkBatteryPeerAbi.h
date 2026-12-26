/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Binary-compatible C ABI declarations for optional Stage 9B peer drivers
 * consumed by NativeMtkBattery:
 *   - NativeMtkCharger (UPM6922 i2c5@0x6B): mtk_charger_available/get_status
 *   - NativeMtkTypec   (UPM7610 i2c5@0x60): mtk_typec_available/get_state
 *
 * Weak fallback stubs live in MtkBatteryPeerStubs.c so libNativeMtkBattery.a
 * links standalone (Stage 7/8/9A) with zero undefined symbols while ld64.lld
 * cleanly overrides them with the strong symbols from libNativeMtkCharger.a
 * and libNativeMtkTypec.a in Stage 9B.
 *
 * Host test Test/battery-math.cpp static_asserts 1:1 sizeof and field offset
 * parity against MtkChargerHw.h::MtkChargerStatus and MtkTypecHw.h::MtkTypecState.
 */
#ifndef NATIVE_MTK_BATTERY_PEER_ABI_H
#define NATIVE_MTK_BATTERY_PEER_ABI_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Exact binary mirror of MtkChargerHw.h::MtkChargerStatus */
typedef struct MtkBattPeerChargerStatus {
    uint8_t reg08;
    uint8_t reg09;
    uint8_t reg0a;
    uint8_t reg0b;
    uint8_t part_number;
    uint8_t dev_rev;
    uint8_t vbus_stat;
    uint8_t chrg_stat;
    uint8_t chrg_fault;
    uint8_t ntc_fault;
    uint8_t health;
    uint8_t online;
    uint8_t power_good;
    uint8_t vbus_good;
    uint8_t charging_enabled;
    uint8_t otg_enabled;
    uint8_t hiz_enabled;
    uint8_t therm_stat;
    uint8_t vsys_stat;
    uint8_t vindpm_stat;
    uint8_t iindpm_stat;
    uint8_t acov_stat;
    uint8_t wdt_fault;
    uint8_t boost_fault;
    uint8_t bat_fault;
    uint8_t irq_asserted;
    uint16_t iindpm_ma;
    uint16_t ichg_ma;
    uint16_t vreg_mv;
    uint16_t vindpm_mv;
    uint16_t iprechg_ma;
    uint16_t iterm_ma;
} MtkBattPeerChargerStatus;

/* Exact binary mirror of MtkTypecHw.h::MtkTypecState */
typedef struct MtkBattPeerTypecState {
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t device_id;
    uint8_t cc1_state;
    uint8_t cc2_state;
    uint8_t orientation;
    uint8_t port_role;
    uint8_t vbus_present;
    uint8_t sourcing_vbus;
    uint8_t pd_state;
    uint8_t pd_rev;
    uint8_t src_pdo_count;
    uint8_t selected_pdo_pos;
    uint32_t vbus_mv;
    uint32_t rp_current_ma;
    uint32_t pd_contract_mv;
    uint32_t pd_contract_ma;
    uint32_t applied_ilim_ma;
    uint32_t irq_count;
    uint32_t pd_rx_count;
    uint32_t pd_tx_count;
    uint32_t hard_reset_count;
    uint32_t tcpc_reset_count;
} MtkBattPeerTypecState;

/* MTK_PD_STATE_SNK_READY from MtkTypecHw.h */
#define MTK_BATT_PEER_PD_STATE_SNK_READY 4u

bool mtk_charger_available(void);
bool mtk_charger_get_status(MtkBattPeerChargerStatus *out);
bool mtk_typec_available(void);
bool mtk_typec_get_state(MtkBattPeerTypecState *out);

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_MTK_BATTERY_PEER_ABI_H */
