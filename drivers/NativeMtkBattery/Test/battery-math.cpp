// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host ASan/UBSan unit tests for MtkBatteryMath.h:
//   - BATADC 15-bit -> vbat_mV conversion & bit-15 ready-bit masking
//   - VCDT 12-bit -> vcdt_mV conversion & >200 mV USB VBUS threshold
//   - BAT_TEMP 12-bit -> ntc_mV -> 26-pt CPDAY11 10 kOhm NTC interpolation
//     (exact table knots, midpoints, boundary clamping, centi-Celsius & deci-Kelvin)
//   - FGADC signed CUR_CON0 (s16), 28-bit IAVG, 32-bit CAR scaling & extreme inputs
//   - IR-compensated OCV (140 mOhm) & 21-pt CPDAY11 OCV-to-SoC interpolation
//   - EMA + monotonic hysteresis SoC filter (discharge load sag, charge step-up,
//     full-charge termination, warn/critical thresholds, weak-SDP discharge)
//   - MT6358 AUXADC & FGADC register-level handshake, timeout bounds, and reset recovery

#include "../MtkBatteryMath.h"
#include "../MtkBatteryPeerAbi.h"
#include "../../NativeMtkCharger/MtkChargerHw.h"
#include "../../NativeMtkTypec/MtkTypecHw.h"

#include <cassert>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstring>

// Compile-time 1:1 ABI parity checks between MtkBatteryPeerAbi.h and peer headers.
static_assert(sizeof(MtkBattPeerChargerStatus) == sizeof(MtkChargerStatus),
              "MtkChargerStatus size drift");
static_assert(offsetof(MtkBattPeerChargerStatus, vbus_stat) == offsetof(MtkChargerStatus, vbus_stat),
              "MtkChargerStatus::vbus_stat offset drift");
static_assert(offsetof(MtkBattPeerChargerStatus, chrg_stat) == offsetof(MtkChargerStatus, chrg_stat),
              "MtkChargerStatus::chrg_stat offset drift");
static_assert(offsetof(MtkBattPeerChargerStatus, health) == offsetof(MtkChargerStatus, health),
              "MtkChargerStatus::health offset drift");
static_assert(offsetof(MtkBattPeerChargerStatus, online) == offsetof(MtkChargerStatus, online),
              "MtkChargerStatus::online offset drift");
static_assert(offsetof(MtkBattPeerChargerStatus, charging_enabled) ==
                  offsetof(MtkChargerStatus, charging_enabled),
              "MtkChargerStatus::charging_enabled offset drift");
static_assert(offsetof(MtkBattPeerChargerStatus, hiz_enabled) ==
                  offsetof(MtkChargerStatus, hiz_enabled),
              "MtkChargerStatus::hiz_enabled offset drift");
static_assert(offsetof(MtkBattPeerChargerStatus, iindpm_ma) == offsetof(MtkChargerStatus, iindpm_ma),
              "MtkChargerStatus::iindpm_ma offset drift");
static_assert(offsetof(MtkBattPeerChargerStatus, ichg_ma) == offsetof(MtkChargerStatus, ichg_ma),
              "MtkChargerStatus::ichg_ma offset drift");
static_assert(offsetof(MtkBattPeerChargerStatus, vreg_mv) == offsetof(MtkChargerStatus, vreg_mv),
              "MtkChargerStatus::vreg_mv offset drift");
static_assert(offsetof(MtkBattPeerChargerStatus, iterm_ma) == offsetof(MtkChargerStatus, iterm_ma),
              "MtkChargerStatus::iterm_ma offset drift");

static_assert(sizeof(MtkBattPeerTypecState) == sizeof(MtkTypecState),
              "MtkTypecState size drift");
static_assert(offsetof(MtkBattPeerTypecState, vbus_present) == offsetof(MtkTypecState, vbus_present),
              "MtkTypecState::vbus_present offset drift");
static_assert(offsetof(MtkBattPeerTypecState, pd_state) == offsetof(MtkTypecState, pd_state),
              "MtkTypecState::pd_state offset drift");
static_assert(offsetof(MtkBattPeerTypecState, pd_contract_mv) ==
                  offsetof(MtkTypecState, pd_contract_mv),
              "MtkTypecState::pd_contract_mv offset drift");
static_assert(offsetof(MtkBattPeerTypecState, pd_contract_ma) ==
                  offsetof(MtkTypecState, pd_contract_ma),
              "MtkTypecState::pd_contract_ma offset drift");
static_assert(offsetof(MtkBattPeerTypecState, tcpc_reset_count) ==
                  offsetof(MtkTypecState, tcpc_reset_count),
              "MtkTypecState::tcpc_reset_count offset drift");

static_assert(MTK_BATT_VBUS_USB_SDP == UPM6922_VBUS_USB_SDP, "VBUS_SDP drift");
static_assert(MTK_BATT_VBUS_USB_CDP == UPM6922_VBUS_USB_CDP, "VBUS_CDP drift");
static_assert(MTK_BATT_VBUS_USB_DCP == UPM6922_VBUS_USB_DCP, "VBUS_DCP drift");
static_assert(MTK_BATT_VBUS_USB_OTG == UPM6922_VBUS_USB_OTG, "VBUS_OTG drift");
static_assert(MTK_BATT_CHRG_NOT_CHARGING == UPM6922_CHRG_NOT_CHARGING, "CHRG_NOT_CHARGING drift");
static_assert(MTK_BATT_CHRG_PRECHARGE == UPM6922_CHRG_PRECHARGE, "CHRG_PRECHARGE drift");
static_assert(MTK_BATT_CHRG_FAST_CHARGE == UPM6922_CHRG_FAST_CHARGE, "CHRG_FAST_CHARGE drift");
static_assert(MTK_BATT_CHRG_TERM_DONE == UPM6922_CHRG_TERM_DONE, "CHRG_TERM_DONE drift");
static_assert(MTK_BATT_HEALTH_GOOD == MTK_CHG_HEALTH_GOOD, "HEALTH_GOOD drift");
static_assert(MTK_BATT_HEALTH_OVERHEAT == MTK_CHG_HEALTH_OVERHEAT, "HEALTH_OVERHEAT drift");
static_assert(MTK_BATT_HEALTH_COLD == MTK_CHG_HEALTH_COLD, "HEALTH_COLD drift");
static_assert(MTK_BATT_HEALTH_HOT == MTK_CHG_HEALTH_HOT, "HEALTH_HOT drift");
static_assert(MTK_BATT_PEER_PD_STATE_SNK_READY == MTK_PD_STATE_SNK_READY, "PD_SNK_READY drift");

namespace {

struct FakePmic {
    uint16_t regs[0x2000];
    uint64_t now_us;
    uint32_t read_count;
    uint32_t write_count;
    uint32_t polls_before_adc_rdy;
    uint32_t polls_before_fg_set;
    uint32_t polls_before_fg_clr;
    uint32_t adc_polls_seen;
    uint32_t fg_set_polls_seen;
    uint32_t fg_clr_polls_seen;
    uint16_t last_rqst_written;
    bool saw_rqst_clear;
    bool force_adc_timeout;
    bool force_fg_set_timeout;
    bool force_fg_clr_timeout;
    bool force_io_fail_on_reg;
    uint16_t fail_reg;
    uint32_t hk_reset_asserts;
    uint32_t hk_reset_deasserts;
};

static bool fakeRead16(void *ctx, uint16_t reg, uint16_t *out_val) {
    FakePmic *p = static_cast<FakePmic *>(ctx);
    p->read_count++;
    if (p->force_io_fail_on_reg && reg == p->fail_reg) {
        return false;
    }
    if (reg == MTK_PMIC_AUXADC_BATADC_REG ||
        reg == MTK_PMIC_AUXADC_VCDT_REG ||
        reg == MTK_PMIC_AUXADC_BAT_TEMP_REG) {
        uint16_t v = p->regs[reg];
        if (p->force_adc_timeout) {
            *out_val = static_cast<uint16_t>(v & ~MTK_PMIC_AUXADC_RDY_BIT);
            return true;
        }
        if (p->adc_polls_seen < p->polls_before_adc_rdy) {
            p->adc_polls_seen++;
            *out_val = static_cast<uint16_t>(v & ~MTK_PMIC_AUXADC_RDY_BIT);
            return true;
        }
        *out_val = static_cast<uint16_t>(v | MTK_PMIC_AUXADC_RDY_BIT);
        return true;
    }
    if (reg == MTK_PMIC_FGADC_CON1) {
        uint16_t v = p->regs[reg];
        if ((v & MTK_PMIC_FG_SW_READ_PRE) != 0u) {
            if (!p->force_fg_set_timeout) {
                if (p->fg_set_polls_seen >= p->polls_before_fg_set) {
                    v |= MTK_PMIC_FG_LATCHDATA_ST;
                    p->regs[reg] = v;
                } else {
                    p->fg_set_polls_seen++;
                }
            }
        } else if ((v & MTK_PMIC_FG_SW_CLEAR) != 0u) {
            if (!p->force_fg_clr_timeout) {
                if (p->fg_clr_polls_seen >= p->polls_before_fg_clr) {
                    v = static_cast<uint16_t>(v & ~MTK_PMIC_FG_LATCHDATA_ST);
                    p->regs[reg] = v;
                } else {
                    p->fg_clr_polls_seen++;
                }
            }
        }
        *out_val = v;
        return true;
    }
    *out_val = p->regs[reg];
    return true;
}

static bool fakeWrite16(void *ctx, uint16_t reg, uint16_t val) {
    FakePmic *p = static_cast<FakePmic *>(ctx);
    p->write_count++;
    if (p->force_io_fail_on_reg && reg == p->fail_reg) {
        return false;
    }
    if (reg == MTK_PMIC_AUXADC_RQST0) {
        if (val != 0u) {
            p->last_rqst_written = val;
            p->adc_polls_seen = 0u;
        } else {
            p->saw_rqst_clear = true;
        }
    } else if (reg == MTK_PMIC_HK_TOP_RST_CON0) {
        const uint16_t prev = p->regs[reg];
        if ((prev & MTK_PMIC_AUXADC_RST_MASK) == 0u &&
            (val & MTK_PMIC_AUXADC_RST_MASK) == MTK_PMIC_AUXADC_RST_MASK) {
            p->hk_reset_asserts++;
        } else if ((prev & MTK_PMIC_AUXADC_RST_MASK) == MTK_PMIC_AUXADC_RST_MASK &&
                   (val & MTK_PMIC_AUXADC_RST_MASK) == 0u) {
            p->hk_reset_deasserts++;
        }
    } else if (reg == MTK_PMIC_FGADC_CON1) {
        if ((val & MTK_PMIC_FG_SW_READ_PRE) != 0u) {
            p->fg_set_polls_seen = 0u;
        }
        if ((val & MTK_PMIC_FG_SW_CLEAR) != 0u) {
            p->fg_clr_polls_seen = 0u;
        }
    }
    p->regs[reg] = val;
    return true;
}

static void fakeDelayUs(void *ctx, uint32_t us) {
    static_cast<FakePmic *>(ctx)->now_us += us;
}

static uint64_t fakeNowUs(void *ctx) {
    return static_cast<FakePmic *>(ctx)->now_us;
}

static uint16_t mvToBatadcRaw(uint32_t mv) {
    return static_cast<uint16_t>(((static_cast<uint64_t>(mv) << 15) + 5399u) / 5400u);
}

static uint16_t mvToVcdtRaw(uint32_t mv) {
    return static_cast<uint16_t>(((static_cast<uint64_t>(mv) << 12) + 1799u) / 1800u);
}

static uint16_t mvToNtcRaw(uint32_t mv) {
    return static_cast<uint16_t>(((static_cast<uint64_t>(mv) << 12) + 3599u) / 3600u);
}

static void testAuxadcConversions() {
    // BATADC 15-bit: (raw * 5400) >> 15
    assert(mtk_batt_batadc_raw_to_mv(0x0000u) == 0u);
    assert(mtk_batt_batadc_raw_to_mv(0x8000u) == 0u); // bit 15 masked out
    assert(mtk_batt_batadc_raw_to_mv(0x7FFFu) == 5399u);
    assert(mtk_batt_batadc_raw_to_mv(0xFFFFu) == 5399u);
    assert(mtk_batt_batadc_raw_to_mv(0x4000u) == 2700u); // half scale = 2700 mV
    assert(mtk_batt_batadc_raw_to_mv(mvToBatadcRaw(3800u)) == 3800u);
    assert(mtk_batt_batadc_raw_to_mv(mvToBatadcRaw(4372u)) == 4372u);

    // VCDT 12-bit: (raw * 1800) >> 12, threshold > 200 mV
    assert(mtk_batt_vcdt_raw_to_mv(0x0000u) == 0u);
    assert(mtk_batt_vcdt_raw_to_mv(0xF000u) == 0u); // upper 4 bits masked out
    assert(mtk_batt_vcdt_raw_to_mv(0x0800u) == 900u);
    assert(mtk_batt_vcdt_raw_to_mv(0x0FFFu) == 1799u);
    assert(!mtk_batt_vcdt_is_external_connected(0u));
    assert(!mtk_batt_vcdt_is_external_connected(200u));
    assert(mtk_batt_vcdt_is_external_connected(201u));
    assert(mtk_batt_vcdt_is_external_connected(850u));

    // BAT_TEMP 12-bit: (raw * 3600) >> 12
    assert(mtk_batt_ntc_raw_to_mv(0x0000u) == 0u);
    assert(mtk_batt_ntc_raw_to_mv(0x0800u) == 1800u);
    assert(mtk_batt_ntc_raw_to_mv(0x0FFFu) == 3599u);
    assert(mtk_batt_ntc_raw_to_mv(mvToNtcRaw(824u)) == 824u);
    assert(!mtk_batt_ntc_mv_is_plausible(0u));
    assert(!mtk_batt_ntc_mv_is_plausible(49u));
    assert(mtk_batt_ntc_mv_is_plausible(160u));
    assert(mtk_batt_ntc_mv_is_plausible(824u));
    assert(mtk_batt_ntc_mv_is_plausible(2494u));
    assert(!mtk_batt_ntc_mv_is_plausible(2750u));
}

static void testNtcTableAndTempUnits() {
    // Verify all 26 exact knots from mt6789-coolpad-cpday11.dts:136-163.
    const size_t n = sizeof(kMtkCpday11NtcTable) / sizeof(kMtkCpday11NtcTable[0]);
    assert(n == 26u);
    for (size_t i = 0u; i < n; ++i) {
        const int32_t mc = mtk_batt_ntc_mv_to_mc(kMtkCpday11NtcTable[i].mv);
        assert(mc == kMtkCpday11NtcTable[i].temp_mc);
        if (i + 1u < n) {
            assert(kMtkCpday11NtcTable[i].mv > kMtkCpday11NtcTable[i + 1u].mv);
            assert(kMtkCpday11NtcTable[i].temp_mc < kMtkCpday11NtcTable[i + 1u].temp_mc);
        }
    }

    // Specific reference points: 824 mV = 25.00 C, 629 mV = 35.00 C, 1488 mV = 0.00 C.
    assert(mtk_batt_ntc_mv_to_mc(824u) == 25000);
    assert(mtk_batt_temp_mc_to_centi_c(25000) == 2500);
    assert(mtk_batt_temp_mc_to_deci_k(25000) == 2982); // 298.15 K -> 2982 dK
    assert(mtk_batt_ntc_mv_to_mc(629u) == 35000);
    assert(mtk_batt_temp_mc_to_centi_c(35000) == 3500);
    assert(mtk_batt_temp_mc_to_deci_k(35000) == 3082); // 308.15 K -> 3082 dK
    assert(mtk_batt_ntc_mv_to_mc(1488u) == 0);
    assert(mtk_batt_temp_mc_to_centi_c(0) == 0);
    assert(mtk_batt_temp_mc_to_deci_k(0) == 2732);

    // Midpoint interpolation: between 25 C (824 mV) and 30 C (720 mV) -> 772 mV == 27.50 C.
    assert(mtk_batt_ntc_mv_to_mc(772u) == 27500);
    assert(mtk_batt_temp_mc_to_centi_c(27500) == 2750);

    // Negative temperature interpolation & rounding: between -5 C (1639) and 0 C (1488).
    // Midpoint (1639 + 1488) / 2 = 1563.5 -> 1564 mV gives -2517 mC -> -252 cC (-2.52 C).
    const int32_t neg_mc = mtk_batt_ntc_mv_to_mc(1564u);
    assert(neg_mc == -2517);
    assert(mtk_batt_temp_mc_to_centi_c(neg_mc) == -252);

    // Boundary clamping: above 2494 mV -> -40 C; below 160 mV -> +85 C.
    assert(mtk_batt_ntc_mv_to_mc(3600u) == -40000);
    assert(mtk_batt_ntc_mv_to_mc(2495u) == -40000);
    assert(mtk_batt_temp_mc_to_centi_c(-40000) == -4000);
    assert(mtk_batt_temp_mc_to_deci_k(-40000) == 2332);
    assert(mtk_batt_ntc_mv_to_mc(159u) == 85000);
    assert(mtk_batt_ntc_mv_to_mc(0u) == 85000);
    assert(mtk_batt_temp_mc_to_centi_c(85000) == 8500);
    assert(mtk_batt_temp_mc_to_deci_k(85000) == 3582);
}

static void testFgadcAndOcvTable() {
    // Signed CUR_CON0 (s16) -> cur_uA = cur * 724793 / 1000
    assert(mtk_batt_fg_cur_raw_to_ua(0) == 0);
    assert(mtk_batt_fg_cur_raw_to_ua(1000) == 724793);
    assert(mtk_batt_fg_cur_ua_to_ma(724793) == 724);
    assert(mtk_batt_fg_cur_raw_to_ua(-1000) == -724793);
    assert(mtk_batt_fg_cur_ua_to_ma(-724793) == -724);
    // Extreme int16_t bounds without overflow
    assert(mtk_batt_fg_cur_raw_to_ua(INT16_MAX) == 23749292);
    assert(mtk_batt_fg_cur_raw_to_ua(INT16_MIN) == -23750017);

    // 28-bit IAVG sign extension and validity bit
    bool iavg_valid = true;
    assert(mtk_batt_fg_iavg_raw_to_ua(0x1234u, 0x0001u, &iavg_valid) == 0);
    assert(!iavg_valid);
    const int32_t iavg_pos = mtk_batt_fg_iavg_raw_to_ua(1000u, MTK_PMIC_FG_IAVG_VLD, &iavg_valid);
    assert(iavg_valid && iavg_pos == 362396);
    // -1 in 28-bit two's complement = 0x0FFFFFFF -> hi = 0x8FFF, lo = 0xFFFF
    const int32_t iavg_neg1 = mtk_batt_fg_iavg_raw_to_ua(0xFFFFu, 0x8FFFu, &iavg_valid);
    assert(iavg_valid && iavg_neg1 == -362);
    // Extreme 28-bit bounds saturate safely without signed overflow
    assert(mtk_batt_fg_iavg_raw_to_ua(0xFFFFu, 0x87FFu, &iavg_valid) == INT32_MAX && iavg_valid);
    assert(mtk_batt_fg_iavg_raw_to_ua(0x0000u, 0x8800u, &iavg_valid) == INT32_MIN && iavg_valid);

    // 32-bit CAR conversion (+100000, -100000, and INT32_MAX/INT32_MIN)
    assert(mtk_batt_fg_car_raw_to_uah(0x86A0u, 0x0001u) == 10066LL);
    assert(mtk_batt_fg_car_raw_to_uah(0x7960u, 0xFFFEu) == -10066LL);
    assert(mtk_batt_fg_car_raw_to_uah(0xFFFFu, 0x7FFFu) == 216177932LL);
    assert(mtk_batt_fg_car_raw_to_uah(0x0000u, 0x8000u) == -216177932LL);

    // IR-compensated OCV: vbat_uV - cur_uA * 140 / 1000
    // Discharging -1 A at 3800 mV -> OCV = 3800000 - (-1000000 * 140 / 1000) = 3940000 uV
    assert(mtk_batt_compute_ocv_uv(3800u, -1000000) == 3940000);
    // Charging +2 A at 4200 mV -> OCV = 4200000 - (2000000 * 140 / 1000) = 3920000 uV
    assert(mtk_batt_compute_ocv_uv(4200u, 2000000) == 3920000);
    // Zero current -> OCV == VBAT
    assert(mtk_batt_compute_ocv_uv(3791u, 0) == 3791000);

    // Verify all 21 exact OCV knots from mt6789-coolpad-cpday11.dts:238-259.
    const size_t n = sizeof(kMtkCpday11OcvTable) / sizeof(kMtkCpday11OcvTable[0]);
    assert(n == 21u);
    for (size_t i = 0u; i < n; ++i) {
        assert(mtk_batt_ocv_uv_to_soc_cpct(kMtkCpday11OcvTable[i].ocv_uv) ==
               kMtkCpday11OcvTable[i].soc_pct * 100u);
        assert(mtk_batt_ocv_uv_to_soc_pct(kMtkCpday11OcvTable[i].ocv_uv) ==
               kMtkCpday11OcvTable[i].soc_pct);
        if (i + 1u < n) {
            assert(kMtkCpday11OcvTable[i].ocv_uv > kMtkCpday11OcvTable[i + 1u].ocv_uv);
            assert(kMtkCpday11OcvTable[i].soc_pct > kMtkCpday11OcvTable[i + 1u].soc_pct);
        }
    }

    // Midpoint interpolation: 50% (3791400) and 55% (3829400) -> midpoint 3810400 uV == 52.50%
    assert(mtk_batt_ocv_uv_to_soc_cpct(3810400) == 5250u);
    assert(mtk_batt_ocv_uv_to_soc_pct(3810400) == 53u);

    // Boundary clamping: above 4.372 V -> 100%, below 3.400 V -> 0%
    assert(mtk_batt_ocv_uv_to_soc_cpct(4450000) == 10000u);
    assert(mtk_batt_ocv_uv_to_soc_pct(4450000) == 100u);
    assert(mtk_batt_ocv_uv_to_soc_cpct(3399999) == 0u);
    assert(mtk_batt_ocv_uv_to_soc_cpct(0) == 0u);
    assert(mtk_batt_ocv_uv_to_soc_pct(0) == 0u);
}

static void testFilterHysteresisAndStates() {
    MtkBatteryFilter f;
    mtk_batt_filter_init(&f);
    MtkBatterySnapshot snap = {};

    // 1. Reject missing or implausible BATADC
    MtkBatteryRawSample bad = {};
    bad.batadc_valid = false;
    assert(!mtk_batt_filter_update(&f, &bad, &snap));
    bad.batadc_valid = true;
    bad.batadc_raw = mvToBatadcRaw(1200u); // below plausible 2500 mV
    assert(!mtk_batt_filter_update(&f, &bad, &snap));
    assert(!f.initialized);

    // 2. First valid sample on battery: 3829 mV @ 0 mA -> 55%, 25.00 C, unplugged
    MtkBatteryRawSample r = {};
    r.batadc_valid = true;
    r.batadc_raw = mvToBatadcRaw(3829u);
    r.vcdt_valid = true;
    r.vcdt_raw = mvToVcdtRaw(10u);
    r.bat_temp_valid = true;
    r.bat_temp_raw = mvToNtcRaw(824u);
    r.fg_valid = true;
    r.fg_cur_raw = -500; // ~ -362 mA discharge -> IR comp +50.7 mV -> OCV ~3880 mV (~60%)
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(snap.valid);
    assert(snap.external_known && !snap.external_connected);
    assert(!snap.is_charging && !snap.fully_charged);
    assert(!snap.at_warn_level && !snap.at_critical_level);
    assert(snap.temp_valid && snap.temp_cc == 2500 && snap.temp_dk == 2982);
    assert(snap.soc_pct == 60u);
    assert(snap.time_remaining_min > 100 && snap.time_remaining_min < 600);

    // 3. Monotonic discharge guard: voltage rebounds slightly (+2%) under lower load ->
    //    must NOT bounce percentage upward while unplugged!
    r.batadc_raw = mvToBatadcRaw(3920u);
    r.fg_cur_raw = -100; // ~ -72 mA -> OCV ~3930 mV (~64%)
    for (int i = 0; i < 6; ++i) {
        assert(mtk_batt_filter_update(&f, &r, &snap));
        assert(snap.soc_pct == 60u);
    }

    // 4. Genuine discharge drop: OCV drops to 3791 mV (50%) -> steps down smoothly by 1%/tick
    r.batadc_raw = mvToBatadcRaw(3740u);
    r.fg_cur_raw = -500; // OCV ~3791 mV (~50%)
    uint32_t prev = snap.soc_pct;
    for (int i = 0; i < 15; ++i) {
        assert(mtk_batt_filter_update(&f, &r, &snap));
        assert(snap.soc_pct <= prev);
        assert(prev - snap.soc_pct <= 1u); // rate-limited max 1% per poll
        prev = snap.soc_pct;
    }
    assert(snap.soc_pct <= 52u && snap.soc_pct >= 50u);

    // 5. Plug in USB charger (VCDT = 750 mV > 200 mV, +1450 mA charge):
    //    must never decrease while charging and must climb smoothly toward 100%.
    r.vcdt_raw = mvToVcdtRaw(750u);
    r.fg_cur_raw = 2000; // +1449 mA
    r.batadc_raw = mvToBatadcRaw(4300u); // OCV = 4300 - 203 = 4097 mV (~80%)
    prev = snap.soc_pct;
    for (int i = 0; i < 35; ++i) {
        assert(mtk_batt_filter_update(&f, &r, &snap));
        assert(snap.external_connected && snap.is_charging && !snap.fully_charged);
        assert(snap.soc_pct >= prev);
        assert(snap.soc_pct - prev <= 1u);
        prev = snap.soc_pct;
    }
    assert(snap.soc_pct >= 79u && snap.soc_pct <= 80u);

    // 6. Full charge termination: VBAT = 4380 mV, I_term = +100 mA (<= 180 mA)
    r.batadc_raw = mvToBatadcRaw(4380u);
    r.fg_cur_raw = 140; // ~ +101 mA
    for (int i = 0; i < 25; ++i) {
        assert(mtk_batt_filter_update(&f, &r, &snap));
    }
    assert(snap.soc_pct == 100u);
    assert(snap.fully_charged && !snap.is_charging && snap.external_connected);

    // 7. Weak USB SDP port with net drain (-558 mA, exact Stage 8/9A live repro!):
    //    VCDT = 537 mV -> external=true, is_charging MUST stay true with valid >=5W
    //    AdapterDetails and NotChargingReason=0 so iPadOS displays charging state!
    r.vcdt_raw = mvToVcdtRaw(537u);
    r.batadc_raw = mvToBatadcRaw(4254u);
    r.fg_cur_raw = -770; // ~ -558 mA net drain under 11" LCD load
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(snap.external_connected && snap.external_charge_capable);
    assert(snap.is_charging && !snap.fully_charged);
    assert(snap.not_charging_reason == 0u);
    assert(snap.adapter_family == MTK_BATT_ADAPTER_FAMILY_USB_ADAPTER);
    assert(snap.adapter_voltage_mv == 5000u && snap.adapter_current_ma >= 1000u);
    assert(snap.adapter_watts >= 5u && snap.adapter_description != nullptr);

    // 7b. VCDT Schmitt hysteresis (250 mV connect / 150 mV disconnect) prevents
    //     unplug ringing bounce around 200 mV.
    r.vcdt_raw = mvToVcdtRaw(180u); // inside hysteresis band while connected -> stays connected
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(snap.external_connected && snap.is_charging);

    r.vcdt_raw = mvToVcdtRaw(140u); // drops below 150 mV -> cleanly disconnected
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(!snap.external_connected && !snap.is_charging && !snap.external_charge_capable);
    assert(snap.adapter_family == MTK_BATT_ADAPTER_FAMILY_DISCONNECTED);
    assert(snap.adapter_watts == 0u && snap.adapter_voltage_mv == 0u &&
           snap.adapter_current_ma == 0u && snap.adapter_description == nullptr);
    assert(snap.not_charging_reason == 0u);

    r.vcdt_raw = mvToVcdtRaw(220u); // inside hysteresis band while disconnected -> stays disconnected
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(!snap.external_connected && !snap.is_charging);

    r.vcdt_raw = mvToVcdtRaw(260u); // rises above 250 mV -> cleanly reconnected
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(snap.external_connected && snap.is_charging);

    // 8. Low battery floor clamps to 1% (never 0% false instant shutdown) with warn & critical
    MtkBatteryFilter fLow;
    mtk_batt_filter_init(&fLow);
    MtkBatteryRawSample low = {};
    low.batadc_valid = true;
    low.batadc_raw = mvToBatadcRaw(3350u);
    low.vcdt_valid = true;
    low.vcdt_raw = 0u;
    low.fg_valid = true;
    low.fg_cur_raw = 0;
    assert(mtk_batt_filter_update(&fLow, &low, &snap));
    assert(snap.soc_pct == 1u);
    assert(snap.at_warn_level && snap.at_critical_level);

    // 9. Disconnected NTC (0 mV / 3599 mV) suppresses temp_valid; missing FGADC falls back to VBAT OCV
    MtkBatteryFilter fNoFg;
    mtk_batt_filter_init(&fNoFg);
    MtkBatteryRawSample nofg = {};
    nofg.batadc_valid = true;
    nofg.batadc_raw = mvToBatadcRaw(4098u); // 80% OCV
    nofg.vcdt_valid = true;
    nofg.vcdt_raw = mvToVcdtRaw(600u);      // external connected
    nofg.bat_temp_valid = true;
    nofg.bat_temp_raw = 0x0FFFu;            // 3599 mV open-circuit NTC
    nofg.fg_valid = false;
    assert(mtk_batt_filter_update(&fNoFg, &nofg, &snap));
    assert(!snap.temp_valid);
    assert(snap.external_connected && snap.is_charging && !snap.fully_charged);
    assert(snap.cur_ma == 0 && snap.ocv_uv == 4098000 && snap.soc_pct == 80u);
    assert(snap.time_remaining_min == MTK_BATT_TIME_UNKNOWN);
}

static void testHardwareHandshakes() {
    FakePmic pmic = {};
    pmic.now_us = 10000ULL;
    pmic.regs[MTK_PMIC_HK_TOP_RST_CON0] = 0x55A0u; // unrelated bits must be preserved
    pmic.regs[MTK_PMIC_AUXADC_BATADC_REG] = 0x5A34u;
    pmic.regs[MTK_PMIC_AUXADC_VCDT_REG] = 0x0612u;
    pmic.regs[MTK_PMIC_AUXADC_BAT_TEMP_REG] = 0x03A9u;
    pmic.regs[MTK_PMIC_FGADC_CON1] = 0x0420u; // unrelated bits must be preserved
    pmic.regs[MTK_PMIC_FGADC_CUR_CON0] = static_cast<uint16_t>(-1234);
    pmic.regs[MTK_PMIC_FGADC_CAR_CON0] = 0x1122u;
    pmic.regs[MTK_PMIC_FGADC_CAR_CON1] = 0x3344u;
    pmic.regs[MTK_PMIC_FGADC_IAVG_CON0] = 0x5566u;
    pmic.regs[MTK_PMIC_FGADC_IAVG_CON1] = 0x8777u;

    MtkPmicOps ops = {&pmic, &fakeRead16, &fakeWrite16, &fakeDelayUs, &fakeNowUs};
    MtkAuxadcState auxSt = {};

    // Normal AUXADC reads for BATADC (bit 0, 15-bit), VCDT (bit 2, 12-bit), BAT_TEMP (bit 3, 12-bit)
    uint16_t raw = 0u;
    pmic.polls_before_adc_rdy = 2u;
    assert(mtk_pmic_auxadc_read(&ops, &auxSt, MTK_PMIC_AUXADC_BATADC_REG,
                                MTK_PMIC_AUXADC_BATADC_RQST, MTK_PMIC_AUXADC_BATADC_SAMPLES,
                                15u, &raw));
    assert(raw == 0x5A34u && pmic.last_rqst_written == MTK_PMIC_AUXADC_BATADC_RQST);
    assert(pmic.saw_rqst_clear && pmic.regs[MTK_PMIC_AUXADC_RQST0] == 0u);

    pmic.saw_rqst_clear = false;
    assert(mtk_pmic_auxadc_read(&ops, &auxSt, MTK_PMIC_AUXADC_VCDT_REG,
                                MTK_PMIC_AUXADC_VCDT_RQST, MTK_PMIC_AUXADC_VCDT_SAMPLES,
                                12u, &raw));
    assert(raw == 0x0612u && pmic.last_rqst_written == MTK_PMIC_AUXADC_VCDT_RQST);
    assert(pmic.saw_rqst_clear);

    // Three consecutive AUXADC timeouts trigger RMW reset on 0x0F90 preserving
    // unrelated bits 0x55A0 (two timeouts must NOT reset, avoiding unplug glitches),
    // and yielding 1 ms retry polls bound PWRAP read count well below 50.
    pmic.force_adc_timeout = true;
    const uint32_t readsBefore = pmic.read_count;
    assert(!mtk_pmic_auxadc_read(&ops, &auxSt, MTK_PMIC_AUXADC_BAT_TEMP_REG,
                                 MTK_PMIC_AUXADC_BAT_TEMP_RQST, MTK_PMIC_AUXADC_BAT_TEMP_SAMPLES,
                                 12u, &raw));
    const uint32_t readsUsed = pmic.read_count - readsBefore;
    assert(readsUsed <= MTK_PMIC_AUXADC_MAX_POLLS);
    assert(auxSt.last_timed_out && auxSt.consecutive_timeouts == 1u && auxSt.resets == 0u);
    assert(!mtk_pmic_auxadc_read(&ops, &auxSt, MTK_PMIC_AUXADC_BAT_TEMP_REG,
                                 MTK_PMIC_AUXADC_BAT_TEMP_RQST, MTK_PMIC_AUXADC_BAT_TEMP_SAMPLES,
                                 12u, &raw));
    assert(auxSt.consecutive_timeouts == 2u && auxSt.resets == 0u);
    assert(!mtk_pmic_auxadc_read(&ops, &auxSt, MTK_PMIC_AUXADC_BAT_TEMP_REG,
                                 MTK_PMIC_AUXADC_BAT_TEMP_RQST, MTK_PMIC_AUXADC_BAT_TEMP_SAMPLES,
                                 12u, &raw));
    assert(auxSt.resets == 1u && auxSt.consecutive_timeouts == 0u);
    assert(pmic.hk_reset_asserts == 1u && pmic.hk_reset_deasserts == 1u);
    assert(pmic.regs[MTK_PMIC_HK_TOP_RST_CON0] == 0x55A0u);
    pmic.force_adc_timeout = false;

    // Normal FGADC latch handshake preserves 0x0420 bits and reads signed CUR + CAR + IAVG.
    pmic.polls_before_fg_set = 2u;
    pmic.polls_before_fg_clr = 2u;
    MtkFgRawSnap fg = {};
    assert(mtk_pmic_fgadc_read_snap(&ops, &fg));
    assert(fg.cur_raw == -1234);
    assert(fg.car_lo == 0x1122u && fg.car_hi == 0x3344u);
    assert(fg.iavg_lo == 0x5566u && fg.iavg_hi == 0x8777u);
    assert(pmic.regs[MTK_PMIC_FGADC_CON1] == 0x0420u);

    // FGADC latch-set timeout must still release SW_CLEAR and leave CON1 clean (never hang).
    pmic.force_fg_set_timeout = true;
    const uint64_t t0 = pmic.now_us;
    assert(!mtk_pmic_fgadc_read_snap(&ops, &fg));
    assert((pmic.now_us - t0) <= 25000ULL);
    assert(pmic.regs[MTK_PMIC_FGADC_CON1] == 0x0420u);
    pmic.force_fg_set_timeout = false;
}

static void testChargerHintAndAdapterClassification() {
    MtkBatteryFilter f;
    mtk_batt_filter_init(&f);
    MtkBatterySnapshot snap = {};

    // 1. UPM6922 DCP 5V/2A FAST_CHARGE with negative cell current spike (-400 mA)
    MtkBatteryRawSample r = {};
    r.batadc_valid = true;
    r.batadc_raw = mvToBatadcRaw(4050u);
    r.vcdt_valid = true;
    r.vcdt_raw = mvToVcdtRaw(10u); // even if VCDT lags, UPM6922 online is authoritative
    r.fg_valid = true;
    r.fg_cur_raw = -550; // ~ -398 mA momentary spike
    r.charger.valid = true;
    r.charger.online = true;
    r.charger.charging_enabled = true;
    r.charger.hiz_enabled = false;
    r.charger.vbus_stat = MTK_BATT_VBUS_USB_DCP;
    r.charger.chrg_stat = MTK_BATT_CHRG_FAST_CHARGE;
    r.charger.health = MTK_BATT_HEALTH_GOOD;
    r.charger.iindpm_ma = 2000u;
    r.charger.ichg_ma = 1980u;
    r.charger.vreg_mv = 4400u;
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(snap.charger_hint_used && snap.external_connected && snap.external_charge_capable);
    assert(snap.is_charging && !snap.fully_charged && snap.not_charging_reason == 0u);
    assert(snap.adapter_family == MTK_BATT_ADAPTER_FAMILY_USB_DCP);
    assert(snap.adapter_voltage_mv == 5000u && snap.adapter_current_ma == 2000u);
    assert(snap.adapter_watts == 10u);
    assert(snap.charging_current_ma == 1980u && snap.charging_voltage_mv == 4400u);
    assert(std::strcmp(snap.adapter_description, "usb charger") == 0);

    // 2. Coalesced UI change detector: minor mV/mA jitter returns false, SoC/cable edge returns true
    MtkBatterySnapshot prev = snap;
    r.batadc_raw = mvToBatadcRaw(4055u);
    r.fg_cur_raw = -520;
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(!mtk_batt_snapshot_ui_changed(&prev, &snap));

    // 3. UPM7610 USB-PD 9V/2A contract upgrades AdapterDetails to 18W USBCPD
    r.charger.pd_active = true;
    r.charger.pd_mv = 9000u;
    r.charger.pd_ma = 2000u;
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(mtk_batt_snapshot_ui_changed(&prev, &snap));
    assert(snap.adapter_family == MTK_BATT_ADAPTER_FAMILY_USBC_PD);
    assert(snap.adapter_voltage_mv == 9000u && snap.adapter_current_ma == 2000u);
    assert(snap.adapter_watts == 18u);
    assert(std::strcmp(snap.adapter_description, "pd charger") == 0);

    // 4. UPM6922 USB SDP (500 mA IINDPM) clamps advertised adapter to >=5W / 1000mA
    //    so iPadOS displays charging instead of suppressing the bolt as "Not Charging"
    r.charger.pd_active = false;
    r.charger.vbus_stat = MTK_BATT_VBUS_USB_SDP;
    r.charger.iindpm_ma = 500u;
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(snap.is_charging && snap.not_charging_reason == 0u);
    assert(snap.adapter_family == MTK_BATT_ADAPTER_FAMILY_USB_HOST);
    assert(snap.adapter_current_ma == 1000u && snap.adapter_watts == 5u);
    assert(std::strcmp(snap.adapter_description, "usb host") == 0);

    // 5. UPM6922 TERM_DONE at 4360 mV reports fully_charged=true, is_charging=false, ncr=0
    r.batadc_raw = mvToBatadcRaw(4360u);
    r.fg_cur_raw = 100;
    r.charger.chrg_stat = MTK_BATT_CHRG_TERM_DONE;
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(snap.external_connected && snap.fully_charged && !snap.is_charging);
    assert(snap.not_charging_reason == 0u);

    // 6. Thermal fault (OVERHEAT) blocks charging with NotChargingReason=2
    r.batadc_raw = mvToBatadcRaw(4000u);
    r.charger.chrg_stat = MTK_BATT_CHRG_NOT_CHARGING;
    r.charger.health = MTK_BATT_HEALTH_OVERHEAT;
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(snap.external_connected && !snap.external_charge_capable && !snap.is_charging);
    assert(snap.not_charging_reason == 2u);

    // 7. OTG boost mode must NEVER report external AC connected
    r.charger.health = MTK_BATT_HEALTH_GOOD;
    r.charger.online = true;
    r.charger.vbus_stat = MTK_BATT_VBUS_USB_OTG;
    assert(mtk_batt_filter_update(&f, &r, &snap));
    assert(!snap.external_connected && !snap.is_charging && snap.adapter_watts == 0u);
}

}  // namespace

int main() {
    testAuxadcConversions();
    testNtcTableAndTempUnits();
    testFgadcAndOcvTable();
    testFilterHysteresisAndStates();
    testHardwareHandshakes();
    testChargerHintAndAdapterClassification();
    std::printf("battery-math: all tests passed\n");
    return 0;
}
