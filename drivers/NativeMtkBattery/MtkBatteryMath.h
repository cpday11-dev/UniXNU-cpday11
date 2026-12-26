/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure-C hardware conversion, lookup tables, MT6358 AUXADC/FGADC register
 * access helpers, optional UPM6922 charger + UPM7610 USB-PD hint integration,
 * adapter wattage/family classification, and EMA/monotonic-hysteresis SoC
 * filter for Coolpad CPDAY11 (MediaTek MT6789 + MT6358/MT6366 PMIC).
 *
 * Verified hardware sources:
 *   - nura/mtk_g99-mainline/arch/arm64/boot/dts/mediatek/mt6789-coolpad-cpday11.dts
 *       * battery_thermal_sensor: 26-point 10 kOhm NTC table (-40..+85 C, 2494..160 mV)
 *       * bat (simple-battery): 21-point OCV table (4.372..3.400 V, 100..0%),
 *         2946 mAh / 11.401 Wh, R_int = 140 mOhm, I_term = 180 mA, V_max = 4.400 V
 *       * fuel-gauge: Rsense = 5 mOhm, car_tune = 950 per mille
 *   - nura/mtk_g99-mainline/drivers/iio/adc/mt6359-auxadc.c (MT6358 channels/regs)
 *   - nura/mtk_g99-mainline/drivers/power/supply/mt6358-fg.c (FGADC latch & scaling)
 *   - drivers/NativeMtkCharger/MtkChargerHw.h (UPM6922 REG08/REG09/REG0A)
 *   - AppleSmartBatteryManager/AppleSmartBattery.cpp:1522-1530 & XNU IOPM.h:
 *       * iOS/iPadOS (!TARGET_OS_OSX) IOPMPowerSource "Temperature" = centi-Celsius (0.01 C)
 *       * macOS (TARGET_OS_OSX) SmartBattery "Temperature" = deci-Kelvin (0.1 K)
 *       * IOPMPowerSource "Amperage" / "InstantAmperage" = signed mA (+ charging, - discharging)
 */
#ifndef NATIVE_MTK_BATTERY_MATH_H
#define NATIVE_MTK_BATTERY_MATH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- MT6358 PMIC AUXADC Registers (mt6359-auxadc.c:253-299) ---- */
#define MTK_PMIC_HK_TOP_RST_CON0       0x0F90u
#define MTK_PMIC_AUXADC_RST_MASK       0x0009u /* BIT(0) | BIT(3) */
#define MTK_PMIC_AUXADC_ADC0           0x1088u
#define MTK_PMIC_AUXADC_BATADC_REG     0x1088u /* chan 0: ADC0 + (0 << 1) */
#define MTK_PMIC_AUXADC_VCDT_REG       0x108Cu /* chan 2: ADC0 + (2 << 1) */
#define MTK_PMIC_AUXADC_BAT_TEMP_REG   0x108Eu /* chan 3: ADC0 + (3 << 1) */
#define MTK_PMIC_AUXADC_RQST0          0x1108u
#define MTK_PMIC_AUXADC_RDY_BIT        0x8000u /* BIT(15) */

#define MTK_PMIC_AUXADC_BATADC_RQST    (1u << 0)
#define MTK_PMIC_AUXADC_VCDT_RQST      (1u << 2) /* Fixed in CPDAY11 0013 patch */
#define MTK_PMIC_AUXADC_BAT_TEMP_RQST  (1u << 3)

#define MTK_PMIC_AUXADC_BATADC_SAMPLES    128u
#define MTK_PMIC_AUXADC_VCDT_SAMPLES      8u
#define MTK_PMIC_AUXADC_BAT_TEMP_SAMPLES  8u
#define MTK_PMIC_AUXADC_AVG_TIME_US       10u
#define MTK_PMIC_AUXADC_POLL_DELAY_US     100u   /* First quick check */
#define MTK_PMIC_AUXADC_POLL_YIELD_US     1000u  /* Yielding sleep on retry (avoids PWRAP spin) */
#define MTK_PMIC_AUXADC_TIMEOUT_US        32000u
#define MTK_PMIC_AUXADC_MAX_POLLS         40u
#define MTK_PMIC_AUXADC_RESET_THRESHOLD   3u     /* Require 3 consecutive timeouts before HK_TOP reset */

/* ---- MT6358 PMIC FGADC Registers (mt6358-fg.c:28-37) ---- */
#define MTK_PMIC_FGADC_CON1            0x0D0Au
#define MTK_PMIC_FG_LATCHDATA_ST       0x8000u /* BIT(15) */
#define MTK_PMIC_FG_SW_CLEAR           0x0008u /* BIT(3) */
#define MTK_PMIC_FG_SW_READ_PRE        0x0001u /* BIT(0) */
#define MTK_PMIC_FGADC_CAR_CON0        0x0D14u /* CAR[15:0] */
#define MTK_PMIC_FGADC_CAR_CON1        0x0D16u /* CAR[31:16] */
#define MTK_PMIC_FGADC_IAVG_CON0       0x0D30u /* IAVG[15:0] */
#define MTK_PMIC_FGADC_IAVG_CON1       0x0D32u /* [15] VLD, [11:0] IAVG[27:16] */
#define MTK_PMIC_FG_IAVG_VLD           0x8000u /* BIT(15) */
#define MTK_PMIC_FGADC_CUR_CON0        0x0D8Au /* FG_CURRENT_OUT, signed 16-bit */
#define MTK_PMIC_FGADC_POLL_DELAY_US   100u    /* First 2 fast checks */
#define MTK_PMIC_FGADC_POLL_YIELD_US   1000u   /* Yielding sleep on retry */
#define MTK_PMIC_FGADC_TIMEOUT_US      20000u
#define MTK_PMIC_FGADC_MAX_POLLS       24u

/* ---- Coolpad CPDAY11 Battery & Calibration Constants ---- */
#define MTK_BATT_DESIGN_CAPACITY_MAH   2946u
#define MTK_BATT_DESIGN_ENERGY_MWH     11401u
#define MTK_BATT_RINT_MOHM             140     /* 140000 uOhm */
/* FG_CUR_LSB_NA (381470) * car_tune (950/1000) * (10000/5000 uOhm) = 724793 nA/LSB */
#define MTK_BATT_FG_CUR_LSB_NA         724793LL
#define MTK_BATT_FG_IAVG_LSB_NA        190735LL
#define MTK_BATT_FG_CAR_LSB_NAS        190735LL
#define MTK_BATT_VCDT_CONNECTED_MV     200u    /* Midpoint VCDT presence threshold */
#define MTK_BATT_VCDT_CONNECT_MV       250u    /* Schmitt rising edge (prevents unplug ringing) */
#define MTK_BATT_VCDT_DISCONNECT_MV    150u    /* Schmitt falling edge */
#define MTK_BATT_CHARGE_TERM_MA        180     /* charge-term-current-microamp = 180000 */
#define MTK_BATT_FULL_VBAT_MV          4350u
#define MTK_BATT_TERM_MIN_VBAT_MV      4300u   /* Min VBAT to honor HW TERM_DONE as full */
#define MTK_BATT_DEFAULT_VREG_MV       4400u
#define MTK_BATT_DEFAULT_ICHG_MA       2000u
#define MTK_BATT_DEFAULT_ADAPTER_MV    5000u
#define MTK_BATT_DEFAULT_ADAPTER_MA    2000u
#define MTK_BATT_MIN_REPORTED_MA       1000u   /* iPadOS shows "Not Charging" if adapter < 5 W */
#define MTK_BATT_MIN_REPORTED_WATTS    5u
#define MTK_BATT_VBAT_MIN_PLAUSIBLE_MV 2500u
#define MTK_BATT_VBAT_MAX_PLAUSIBLE_MV 5000u
#define MTK_BATT_NTC_MIN_PLAUSIBLE_MV  50u
#define MTK_BATT_NTC_MAX_PLAUSIBLE_MV  2700u
#define MTK_BATT_TIME_UNKNOWN          0xFFFF

/* ---- UPM6922 Charger Hint Enums (match MtkChargerHw.h 1:1) ---- */
#define MTK_BATT_VBUS_NONE             0u
#define MTK_BATT_VBUS_USB_SDP          1u
#define MTK_BATT_VBUS_USB_CDP          2u
#define MTK_BATT_VBUS_USB_DCP          3u
#define MTK_BATT_VBUS_UNKNOWN          5u
#define MTK_BATT_VBUS_NON_STD          6u
#define MTK_BATT_VBUS_USB_OTG          7u

#define MTK_BATT_CHRG_NOT_CHARGING     0u
#define MTK_BATT_CHRG_PRECHARGE        1u
#define MTK_BATT_CHRG_FAST_CHARGE      2u
#define MTK_BATT_CHRG_TERM_DONE        3u

#define MTK_BATT_HEALTH_GOOD           0u
#define MTK_BATT_HEALTH_WDT_EXPIRE     1u
#define MTK_BATT_HEALTH_OVERVOLTAGE    2u
#define MTK_BATT_HEALTH_OVERCURRENT    3u
#define MTK_BATT_HEALTH_INPUT_FAILURE  4u
#define MTK_BATT_HEALTH_OVERHEAT       5u
#define MTK_BATT_HEALTH_SAFETY_TIMER   6u
#define MTK_BATT_HEALTH_WARM           7u
#define MTK_BATT_HEALTH_COOL           8u
#define MTK_BATT_HEALTH_COLD           9u
#define MTK_BATT_HEALTH_HOT            10u
#define MTK_BATT_HEALTH_UNKNOWN        11u

/* ---- Exact XNU IOPM.h kIOPSFamilyCode* Values (sys_iokit | sub_iokit_usb | N) ---- */
#define MTK_BATT_ADAPTER_FAMILY_DISCONNECTED 0x00000000u
#define MTK_BATT_ADAPTER_FAMILY_USB_HOST     0xE0004000u /* kIOPSFamilyCodeUSBHost */
#define MTK_BATT_ADAPTER_FAMILY_USB_ADAPTER  0xE0004003u /* kIOPSFamilyCodeUSBAdapter */
#define MTK_BATT_ADAPTER_FAMILY_USB_DCP      0xE0004004u /* kIOPSFamilyCodeUSBChargingPortDedicated */
#define MTK_BATT_ADAPTER_FAMILY_USB_CDP      0xE0004005u /* kIOPSFamilyCodeUSBChargingPortDownstream */
#define MTK_BATT_ADAPTER_FAMILY_USB_UNKNOWN  0xE0004007u /* kIOPSFamilyCodeUSBUnknown */
#define MTK_BATT_ADAPTER_FAMILY_USBC_PD      0xE000400Au /* kIOPSFamilyCodeUSBCPD */

typedef struct {
    int32_t temp_mc; /* millicelsius (-40000 .. +85000) */
    uint32_t mv;     /* NTC pin millivolts (2494 .. 160) */
} MtkBattNtcPoint;

typedef struct {
    int32_t ocv_uv;   /* open-circuit microvolts (4372000 .. 3400000) */
    uint32_t soc_pct; /* state of charge percent (100 .. 0) */
} MtkBattOcvPoint;

/*
 * Exact 26-point 10 kOhm NTC table (24 kOhm pull-up to vbif28 = 2.8 V)
 * from mt6789-coolpad-cpday11.dts lines 136-163.
 * Strictly decreasing voltage with increasing temperature.
 */
static const MtkBattNtcPoint kMtkCpday11NtcTable[26] = {
    { -40000, 2494u },
    { -35000, 2410u },
    { -30000, 2311u },
    { -25000, 2198u },
    { -20000, 2071u },
    { -15000, 1935u },
    { -10000, 1790u },
    {  -5000, 1639u },
    {      0, 1488u },
    {   5000, 1340u },
    {  10000, 1197u },
    {  15000, 1062u },
    {  20000,  938u },
    {  25000,  824u },
    {  30000,  720u },
    {  35000,  629u },
    {  40000,  548u },
    {  45000,  476u },
    {  50000,  414u },
    {  55000,  359u },
    {  60000,  312u },
    {  65000,  272u },
    {  70000,  238u },
    {  75000,  208u },
    {  80000,  182u },
    {  85000,  160u },
};

/*
 * Exact 21-point OCV-to-capacity table (25 C, 2946 mAh / 11.401 Wh)
 * from mt6789-coolpad-cpday11.dts lines 238-259.
 * Strictly decreasing OCV and capacity.
 */
static const MtkBattOcvPoint kMtkCpday11OcvTable[21] = {
    { 4372000, 100u },
    { 4276900,  95u },
    { 4220000,  90u },
    { 4163800,  85u },
    { 4098000,  80u },
    { 4038100,  75u },
    { 3988000,  70u },
    { 3938600,  65u },
    { 3881000,  60u },
    { 3829400,  55u },
    { 3791400,  50u },
    { 3738400,  45u },
    { 3713500,  40u },
    { 3697300,  35u },
    { 3677600,  30u },
    { 3650700,  25u },
    { 3628100,  20u },
    { 3606400,  15u },
    { 3538100,  10u },
    { 3463200,   5u },
    { 3400000,   0u },
};

/* ---- AUXADC Raw-to-Millivolt Conversions ---- */

static inline uint32_t mtk_batt_batadc_raw_to_mv(uint16_t raw) {
    const uint32_t raw15 = (uint32_t)(raw & 0x7FFFu);
    return (raw15 * 5400u) >> 15;
}

static inline uint32_t mtk_batt_vcdt_raw_to_mv(uint16_t raw) {
    const uint32_t raw12 = (uint32_t)(raw & 0x0FFFu);
    return (raw12 * 1800u) >> 12;
}

static inline bool mtk_batt_vcdt_is_external_connected(uint32_t vcdt_mv) {
    return vcdt_mv > MTK_BATT_VCDT_CONNECTED_MV;
}

/* Schmitt-trigger VCDT presence detector (250 mV connect / 150 mV disconnect). */
static inline bool mtk_batt_vcdt_hysteresis(uint32_t vcdt_mv,
                                            bool prev_valid,
                                            bool prev_connected) {
    if (!prev_valid) {
        return vcdt_mv > MTK_BATT_VCDT_CONNECTED_MV;
    }
    if (prev_connected) {
        return vcdt_mv >= MTK_BATT_VCDT_DISCONNECT_MV;
    }
    return vcdt_mv > MTK_BATT_VCDT_CONNECT_MV;
}

static inline uint32_t mtk_batt_ntc_raw_to_mv(uint16_t raw) {
    const uint32_t raw12 = (uint32_t)(raw & 0x0FFFu);
    return (raw12 * 3600u) >> 12;
}

static inline bool mtk_batt_vbat_mv_is_plausible(uint32_t vbat_mv) {
    return vbat_mv >= MTK_BATT_VBAT_MIN_PLAUSIBLE_MV &&
           vbat_mv <= MTK_BATT_VBAT_MAX_PLAUSIBLE_MV;
}

static inline bool mtk_batt_ntc_mv_is_plausible(uint32_t ntc_mv) {
    return ntc_mv >= MTK_BATT_NTC_MIN_PLAUSIBLE_MV &&
           ntc_mv <= MTK_BATT_NTC_MAX_PLAUSIBLE_MV;
}

static inline bool mtk_batt_health_blocks_charge(uint8_t health) {
    return health == MTK_BATT_HEALTH_OVERVOLTAGE ||
           health == MTK_BATT_HEALTH_INPUT_FAILURE ||
           health == MTK_BATT_HEALTH_OVERHEAT ||
           health == MTK_BATT_HEALTH_SAFETY_TIMER ||
           health == MTK_BATT_HEALTH_COLD ||
           health == MTK_BATT_HEALTH_HOT;
}

/* ---- NTC Piecewise-Linear Interpolation & Temperature Unit Conversions ---- */

static inline int32_t mtk_batt_ntc_mv_to_mc(uint32_t ntc_mv) {
    const size_t count = sizeof(kMtkCpday11NtcTable) / sizeof(kMtkCpday11NtcTable[0]);
    if (ntc_mv >= kMtkCpday11NtcTable[0].mv) {
        return kMtkCpday11NtcTable[0].temp_mc;
    }
    if (ntc_mv <= kMtkCpday11NtcTable[count - 1u].mv) {
        return kMtkCpday11NtcTable[count - 1u].temp_mc;
    }
    for (size_t i = 0u; i + 1u < count; ++i) {
        const uint32_t hi_mv = kMtkCpday11NtcTable[i].mv;
        const uint32_t lo_mv = kMtkCpday11NtcTable[i + 1u].mv;
        if (ntc_mv <= hi_mv && ntc_mv >= lo_mv) {
            const int64_t dv = (int64_t)(hi_mv - lo_mv);
            const int64_t dt = (int64_t)(kMtkCpday11NtcTable[i + 1u].temp_mc -
                                         kMtkCpday11NtcTable[i].temp_mc);
            const int64_t num = (int64_t)(hi_mv - ntc_mv) * dt + (dv / 2);
            return (int32_t)((int64_t)kMtkCpday11NtcTable[i].temp_mc + (num / dv));
        }
    }
    return kMtkCpday11NtcTable[count - 1u].temp_mc;
}

/* iOS/iPadOS (!TARGET_OS_OSX) IOPMPowerSource "Temperature" unit: centi-Celsius (0.01 C). */
static inline int32_t mtk_batt_temp_mc_to_centi_c(int32_t temp_mc) {
    if (temp_mc >= 0) {
        return (int32_t)(((int64_t)temp_mc + 5LL) / 10LL);
    }
    return (int32_t)(((int64_t)temp_mc - 5LL) / 10LL);
}

/* macOS (TARGET_OS_OSX) SmartBattery "Temperature" unit: deci-Kelvin (0.1 K). */
static inline int32_t mtk_batt_temp_mc_to_deci_k(int32_t temp_mc) {
    const int64_t mk = (int64_t)temp_mc + 273150LL;
    if (mk <= 0LL) {
        return 0;
    }
    return (int32_t)((mk + 50LL) / 100LL);
}

/* ---- FGADC Current, CAR & IR-Compensated OCV Conversions ---- */

/* Signed CUR_CON0 (s16) -> uA (+ charging, - discharging). */
static inline int32_t mtk_batt_fg_cur_raw_to_ua(int16_t raw_cur) {
    return (int32_t)(((int64_t)raw_cur * MTK_BATT_FG_CUR_LSB_NA) / 1000LL);
}

static inline int32_t mtk_batt_fg_cur_ua_to_ma(int32_t cur_ua) {
    return cur_ua / 1000;
}

/* Signed 28-bit IAVG_CON0/1 -> uA (clamped to int32_t); valid_out set iff hi bit 15 is 1. */
static inline int32_t mtk_batt_fg_iavg_raw_to_ua(uint16_t lo, uint16_t hi, bool *valid_out) {
    const bool valid = (hi & MTK_PMIC_FG_IAVG_VLD) != 0u;
    if (valid_out) {
        *valid_out = valid;
    }
    if (!valid) {
        return 0;
    }
    uint32_t raw28 = (((uint32_t)(hi & 0x0FFFu)) << 16) | (uint32_t)lo;
    if (raw28 & 0x08000000u) {
        raw28 |= 0xF0000000u; /* sign-extend from bit 27 */
    }
    const int32_t signed28 = (int32_t)raw28;
    /* Scale: 190735 nA/LSB * (950/1000) * (10000/5000) / 1000 = signed28 * 190735 * 19 / 10000 uA */
    const int64_t ua = ((int64_t)signed28 * MTK_BATT_FG_IAVG_LSB_NA * 19LL) / 10000LL;
    if (ua > (int64_t)INT32_MAX) {
        return INT32_MAX;
    }
    if (ua < (int64_t)INT32_MIN) {
        return INT32_MIN;
    }
    return (int32_t)ua;
}

/* Signed 32-bit CAR_CON0/1 -> uAh. */
static inline int64_t mtk_batt_fg_car_raw_to_uah(uint16_t lo, uint16_t hi) {
    const int32_t raw32 = (int32_t)((((uint32_t)hi) << 16) | (uint32_t)lo);
    /* Scale: raw32 * 190735 nAs * (19/10) / (3600 * 1000) = uAh */
    return ((int64_t)raw32 * MTK_BATT_FG_CAR_LSB_NAS * 19LL) / 36000000LL;
}

/* IR-compensated open-circuit voltage in uV: Vbat_uV - I_uA * R_int_mOhm / 1000. */
static inline int32_t mtk_batt_compute_ocv_uv(uint32_t vbat_mv, int32_t cur_ua) {
    const int64_t vbat_uv = (int64_t)vbat_mv * 1000LL;
    const int64_t ir_drop_uv = ((int64_t)cur_ua * (int64_t)MTK_BATT_RINT_MOHM) / 1000LL;
    const int64_t ocv = vbat_uv - ir_drop_uv;
    if (ocv < 0LL) {
        return 0;
    }
    if (ocv > 6000000LL) {
        return 6000000;
    }
    return (int32_t)ocv;
}

/* Piecewise-linear 21-point OCV -> centi-percent (0..10000, where 10000 = 100.00%). */
static inline uint32_t mtk_batt_ocv_uv_to_soc_cpct(int32_t ocv_uv) {
    const size_t count = sizeof(kMtkCpday11OcvTable) / sizeof(kMtkCpday11OcvTable[0]);
    if (ocv_uv >= kMtkCpday11OcvTable[0].ocv_uv) {
        return 10000u;
    }
    if (ocv_uv <= kMtkCpday11OcvTable[count - 1u].ocv_uv) {
        return 0u;
    }
    for (size_t i = 0u; i + 1u < count; ++i) {
        const int32_t hi_uv = kMtkCpday11OcvTable[i].ocv_uv;
        const int32_t lo_uv = kMtkCpday11OcvTable[i + 1u].ocv_uv;
        if (ocv_uv <= hi_uv && ocv_uv >= lo_uv) {
            const int64_t dv = (int64_t)(hi_uv - lo_uv);
            const int64_t dp = (int64_t)(kMtkCpday11OcvTable[i].soc_pct -
                                         kMtkCpday11OcvTable[i + 1u].soc_pct) * 100LL;
            const int64_t base = (int64_t)kMtkCpday11OcvTable[i + 1u].soc_pct * 100LL;
            const int64_t delta = ((int64_t)(ocv_uv - lo_uv) * dp + (dv / 2)) / dv;
            const int64_t cpct = base + delta;
            if (cpct <= 0LL) {
                return 0u;
            }
            if (cpct >= 10000LL) {
                return 10000u;
            }
            return (uint32_t)cpct;
        }
    }
    return 0u;
}

/* Raw 21-point OCV -> integer percent (0..100). */
static inline uint32_t mtk_batt_ocv_uv_to_soc_pct(int32_t ocv_uv) {
    return (mtk_batt_ocv_uv_to_soc_cpct(ocv_uv) + 50u) / 100u;
}

/* ---- Optional UPM6922 Charger + UPM7610 Type-C/PD Hint ---- */

typedef struct {
    bool valid;            /* true when NativeMtkCharger UPM6922 status was read */
    bool online;           /* REG08.PG_STAT && vbus_stat != OTG */
    bool charging_enabled; /* REG01.CHG_CONFIG && !HIZ */
    bool hiz_enabled;      /* REG00.EN_HIZ */
    uint8_t vbus_stat;     /* MTK_BATT_VBUS_* */
    uint8_t chrg_stat;     /* MTK_BATT_CHRG_* */
    uint8_t health;        /* MTK_BATT_HEALTH_* */
    uint16_t iindpm_ma;    /* REG00 input current limit (mA) */
    uint16_t ichg_ma;      /* REG02 fast-charge current (mA) */
    uint16_t vreg_mv;      /* REG04 regulation voltage (mV) */
    bool pd_active;        /* true when NativeMtkTypec negotiated USB-PD contract */
    uint32_t pd_mv;        /* negotiated PD voltage (mV) */
    uint32_t pd_ma;        /* negotiated PD current (mA) */
} MtkBatteryChargerHint;

/* ---- Smoothed SoC Filter (EMA + Monotonic Hysteresis) ---- */

typedef struct {
    uint16_t batadc_raw;
    uint16_t vcdt_raw;
    uint16_t bat_temp_raw;
    int16_t fg_cur_raw;
    bool batadc_valid;
    bool vcdt_valid;
    bool bat_temp_valid;
    bool fg_valid;
    MtkBatteryChargerHint charger;
} MtkBatteryRawSample;

typedef struct {
    bool valid;
    bool external_known;
    bool external_connected;
    bool external_charge_capable;
    bool is_charging;
    bool fully_charged;
    bool at_warn_level;
    bool at_critical_level;
    bool temp_valid;
    bool fg_valid;
    bool charger_hint_used;
    uint8_t chrg_stat;
    uint32_t vbat_mv;
    uint32_t vcdt_mv;
    uint32_t ntc_mv;
    int32_t temp_mc;
    int32_t temp_cc; /* 0.01 C (iOS/iPadOS IOPMPowerSource "Temperature") */
    int32_t temp_dk; /* 0.1 K  (macOS SmartBattery compatibility) */
    int32_t cur_ua;
    int32_t cur_ma;
    int32_t ocv_uv;
    uint32_t raw_soc_cpct; /* 0..10000 */
    uint32_t ema_soc_cpct; /* 0..10000 */
    uint32_t soc_pct;      /* 1..100 */
    uint32_t raw_mah;      /* 0..MTK_BATT_DESIGN_CAPACITY_MAH */
    int32_t time_remaining_min; /* 1..6000, or MTK_BATT_TIME_UNKNOWN (0xFFFF) */
    uint32_t adapter_family;
    uint32_t adapter_voltage_mv;
    uint32_t adapter_current_ma;
    uint32_t adapter_watts;
    uint32_t charging_current_ma;
    uint32_t charging_voltage_mv;
    uint32_t not_charging_reason;
    const char *adapter_description;
} MtkBatterySnapshot;

typedef struct {
    bool initialized;
    uint32_t ema_cpct;      /* 0..10000 */
    uint32_t displayed_pct; /* 1..100 */
    bool last_external_valid;
    bool last_external;
    uint8_t full_hits;
} MtkBatteryFilter;

static inline void mtk_batt_filter_init(MtkBatteryFilter *f) {
    if (!f) {
        return;
    }
    f->initialized = false;
    f->ema_cpct = 0u;
    f->displayed_pct = 1u;
    f->last_external_valid = false;
    f->last_external = false;
    f->full_hits = 0u;
}

static inline void mtk_batt_compute_adapter_details(bool external_connected,
                                                    bool is_charging,
                                                    const MtkBatteryChargerHint *hint,
                                                    MtkBatterySnapshot *out) {
    out->adapter_family = MTK_BATT_ADAPTER_FAMILY_DISCONNECTED;
    out->adapter_voltage_mv = 0u;
    out->adapter_current_ma = 0u;
    out->adapter_watts = 0u;
    out->charging_current_ma = 0u;
    out->charging_voltage_mv = 0u;
    out->adapter_description = NULL;

    if (!external_connected) {
        return;
    }

    uint32_t mv = MTK_BATT_DEFAULT_ADAPTER_MV;
    uint32_t ma = MTK_BATT_DEFAULT_ADAPTER_MA;
    uint32_t family = MTK_BATT_ADAPTER_FAMILY_USB_ADAPTER;
    const char *desc = "usb charger";

    if (hint && hint->pd_active && hint->pd_mv >= 5000u && hint->pd_ma >= 500u) {
        family = MTK_BATT_ADAPTER_FAMILY_USBC_PD;
        mv = hint->pd_mv;
        ma = hint->pd_ma;
        desc = "pd charger";
    } else if (hint && hint->valid) {
        if (hint->iindpm_ma >= 100u) {
            ma = (uint32_t)hint->iindpm_ma;
        }
        switch (hint->vbus_stat) {
            case MTK_BATT_VBUS_USB_SDP:
                family = MTK_BATT_ADAPTER_FAMILY_USB_HOST;
                desc = "usb host";
                break;
            case MTK_BATT_VBUS_USB_CDP:
                family = MTK_BATT_ADAPTER_FAMILY_USB_CDP;
                desc = "usb charger";
                break;
            case MTK_BATT_VBUS_USB_DCP:
            case MTK_BATT_VBUS_NON_STD:
                family = MTK_BATT_ADAPTER_FAMILY_USB_DCP;
                desc = "usb charger";
                break;
            default:
                family = MTK_BATT_ADAPTER_FAMILY_USB_ADAPTER;
                desc = "usb charger";
                break;
        }
    }

    if (ma < MTK_BATT_MIN_REPORTED_MA) {
        ma = MTK_BATT_MIN_REPORTED_MA;
    }
    uint32_t watts = (uint32_t)(((uint64_t)mv * (uint64_t)ma + 500000ULL) / 1000000ULL);
    if (watts < MTK_BATT_MIN_REPORTED_WATTS) {
        watts = MTK_BATT_MIN_REPORTED_WATTS;
    }

    out->adapter_family = family;
    out->adapter_voltage_mv = mv;
    out->adapter_current_ma = ma;
    out->adapter_watts = watts;
    out->adapter_description = desc;

    if (is_charging) {
        out->charging_current_ma = (hint && hint->valid && hint->ichg_ma > 0u)
                                       ? (uint32_t)hint->ichg_ma
                                       : MTK_BATT_DEFAULT_ICHG_MA;
        out->charging_voltage_mv = (hint && hint->valid && hint->vreg_mv >= 3800u)
                                       ? (uint32_t)hint->vreg_mv
                                       : MTK_BATT_DEFAULT_VREG_MV;
    }
}

/* Returns true if any UI/power-visible field changed between two snapshots. */
static inline bool mtk_batt_snapshot_ui_changed(const MtkBatterySnapshot *prev,
                                                const MtkBatterySnapshot *curr) {
    if (!prev || !curr || !prev->valid) {
        return true;
    }
    return prev->external_connected != curr->external_connected ||
           prev->external_charge_capable != curr->external_charge_capable ||
           prev->is_charging != curr->is_charging ||
           prev->fully_charged != curr->fully_charged ||
           prev->soc_pct != curr->soc_pct ||
           prev->at_warn_level != curr->at_warn_level ||
           prev->at_critical_level != curr->at_critical_level ||
           prev->temp_valid != curr->temp_valid ||
           prev->adapter_family != curr->adapter_family ||
           prev->adapter_watts != curr->adapter_watts ||
           prev->adapter_voltage_mv != curr->adapter_voltage_mv ||
           prev->adapter_current_ma != curr->adapter_current_ma ||
           prev->not_charging_reason != curr->not_charging_reason;
}

static inline bool mtk_batt_filter_update(MtkBatteryFilter *f,
                                          const MtkBatteryRawSample *raw,
                                          MtkBatterySnapshot *out) {
    if (!f || !raw || !out) {
        return false;
    }

    out->valid = false;
    out->external_known = false;
    out->external_connected = false;
    out->external_charge_capable = false;
    out->is_charging = false;
    out->fully_charged = false;
    out->at_warn_level = false;
    out->at_critical_level = false;
    out->temp_valid = false;
    out->fg_valid = raw->fg_valid;
    out->charger_hint_used = false;
    out->chrg_stat = MTK_BATT_CHRG_NOT_CHARGING;
    out->vbat_mv = 0u;
    out->vcdt_mv = 0u;
    out->ntc_mv = 0u;
    out->temp_mc = 0;
    out->temp_cc = 0;
    out->temp_dk = 0;
    out->cur_ua = 0;
    out->cur_ma = 0;
    out->ocv_uv = 0;
    out->raw_soc_cpct = 0u;
    out->ema_soc_cpct = f->ema_cpct;
    out->soc_pct = f->displayed_pct;
    out->raw_mah = 0u;
    out->time_remaining_min = MTK_BATT_TIME_UNKNOWN;
    out->adapter_family = MTK_BATT_ADAPTER_FAMILY_DISCONNECTED;
    out->adapter_voltage_mv = 0u;
    out->adapter_current_ma = 0u;
    out->adapter_watts = 0u;
    out->charging_current_ma = 0u;
    out->charging_voltage_mv = 0u;
    out->not_charging_reason = 0u;
    out->adapter_description = NULL;

    if (!raw->batadc_valid) {
        return false;
    }

    const uint32_t vbat_mv = mtk_batt_batadc_raw_to_mv(raw->batadc_raw);
    if (!mtk_batt_vbat_mv_is_plausible(vbat_mv)) {
        return false;
    }
    out->vbat_mv = vbat_mv;

    if (raw->vcdt_valid) {
        out->vcdt_mv = mtk_batt_vcdt_raw_to_mv(raw->vcdt_raw);
    }

    if (raw->charger.valid) {
        out->external_connected =
            raw->charger.online && (raw->charger.vbus_stat != MTK_BATT_VBUS_USB_OTG);
        out->external_known = true;
        out->charger_hint_used = true;
        out->chrg_stat = raw->charger.chrg_stat;
        f->last_external = out->external_connected;
        f->last_external_valid = true;
    } else if (raw->vcdt_valid) {
        out->external_connected =
            mtk_batt_vcdt_hysteresis(out->vcdt_mv, f->last_external_valid, f->last_external);
        out->external_known = true;
        f->last_external = out->external_connected;
        f->last_external_valid = true;
    } else if (f->last_external_valid) {
        out->external_connected = f->last_external;
        out->external_known = true;
    }

    if (raw->bat_temp_valid) {
        out->ntc_mv = mtk_batt_ntc_raw_to_mv(raw->bat_temp_raw);
        if (mtk_batt_ntc_mv_is_plausible(out->ntc_mv)) {
            out->temp_mc = mtk_batt_ntc_mv_to_mc(out->ntc_mv);
            out->temp_cc = mtk_batt_temp_mc_to_centi_c(out->temp_mc);
            out->temp_dk = mtk_batt_temp_mc_to_deci_k(out->temp_mc);
            out->temp_valid = true;
        }
    }

    if (raw->fg_valid) {
        out->cur_ua = mtk_batt_fg_cur_raw_to_ua(raw->fg_cur_raw);
        out->cur_ma = mtk_batt_fg_cur_ua_to_ma(out->cur_ua);
    }

    out->ocv_uv = mtk_batt_compute_ocv_uv(vbat_mv, out->cur_ua);
    out->raw_soc_cpct = mtk_batt_ocv_uv_to_soc_cpct(out->ocv_uv);

    const bool hw_term_done =
        raw->charger.valid && out->external_connected &&
        raw->charger.chrg_stat == MTK_BATT_CHRG_TERM_DONE &&
        vbat_mv >= MTK_BATT_TERM_MIN_VBAT_MV;
    const bool vbat_term_cond =
        out->external_connected &&
        vbat_mv >= MTK_BATT_FULL_VBAT_MV &&
        raw->fg_valid &&
        out->cur_ma >= 0 &&
        out->cur_ma <= MTK_BATT_CHARGE_TERM_MA;
    const bool term_cond = hw_term_done || vbat_term_cond;

    if (term_cond) {
        if (f->full_hits < 255u) {
            f->full_hits = (uint8_t)(f->full_hits + 1u);
        }
    } else {
        f->full_hits = 0u;
    }

    if (!f->initialized) {
        f->ema_cpct = term_cond ? 10000u : out->raw_soc_cpct;
        uint32_t init_pct = (f->ema_cpct + 50u) / 100u;
        if (init_pct < 1u) {
            init_pct = 1u;
        } else if (init_pct > 100u) {
            init_pct = 100u;
        }
        f->displayed_pct = init_pct;
        f->initialized = true;
    } else {
        const uint32_t target_cpct =
            (hw_term_done || f->full_hits >= 2u) ? 10000u : out->raw_soc_cpct;
        /* EMA with alpha = 1/4: smooths load spikes without sluggish response. */
        f->ema_cpct = (f->ema_cpct * 3u + target_cpct + 2u) / 4u;
        if (f->ema_cpct > 10000u) {
            f->ema_cpct = 10000u;
        }

        const uint32_t cur_cpct = f->displayed_pct * 100u;
        const uint32_t up_thresh = (f->displayed_pct < 100u) ? (cur_cpct + 75u) : 10001u;
        const uint32_t down_thresh = (f->displayed_pct > 1u) ? (cur_cpct - 75u) : 0u;
        /* Monotonic SoC direction tracks actual net cell energy flow so a weak
         * 500 mA USB SDP port under heavy LCD load still lets SoC descend while
         * IsCharging remains true in iPadOS UI. */
        const bool cell_gaining_or_holding =
            out->external_connected && (!raw->fg_valid || out->cur_ma >= -50);

        if (cell_gaining_or_holding) {
            if (f->displayed_pct < 100u && f->ema_cpct >= up_thresh) {
                f->displayed_pct += 1u;
            } else if (f->displayed_pct > 1u && f->ema_cpct + 1000u <= cur_cpct) {
                /* Catastrophic mismatch (>10% drop) guard. */
                f->displayed_pct -= 1u;
            }
        } else {
            if (f->displayed_pct > 1u && f->ema_cpct <= down_thresh) {
                f->displayed_pct -= 1u;
            } else if (f->displayed_pct < 100u && f->ema_cpct >= cur_cpct + 1000u) {
                /* Catastrophic sag-recovery (>10% rebound) guard. */
                f->displayed_pct += 1u;
            }
        }
    }

    if (f->displayed_pct < 1u) {
        f->displayed_pct = 1u;
    } else if (f->displayed_pct > 100u) {
        f->displayed_pct = 100u;
    }

    out->ema_soc_cpct = f->ema_cpct;
    out->soc_pct = f->displayed_pct;
    out->raw_mah = (MTK_BATT_DESIGN_CAPACITY_MAH * out->soc_pct + 50u) / 100u;

    const bool full_reached =
        out->external_connected &&
        (hw_term_done ||
         (out->soc_pct >= 100u &&
          (f->full_hits >= 2u ||
           (raw->fg_valid && out->cur_ma >= 0 && out->cur_ma <= MTK_BATT_CHARGE_TERM_MA) ||
           (!raw->fg_valid && out->raw_soc_cpct >= 9950u))));

    out->fully_charged = full_reached;

    if (!out->external_connected) {
        out->external_charge_capable = false;
        out->is_charging = false;
        out->not_charging_reason = 0u;
    } else if (raw->charger.valid) {
        const bool fault_blocked =
            raw->charger.hiz_enabled || mtk_batt_health_blocks_charge(raw->charger.health);
        const bool hw_active_chg =
            raw->charger.chrg_stat == MTK_BATT_CHRG_PRECHARGE ||
            raw->charger.chrg_stat == MTK_BATT_CHRG_FAST_CHARGE;
        const bool sw_enabled_ok =
            raw->charger.charging_enabled && !fault_blocked &&
            raw->charger.chrg_stat != MTK_BATT_CHRG_TERM_DONE;

        out->external_charge_capable = !fault_blocked;
        out->is_charging = !out->fully_charged && (hw_active_chg || sw_enabled_ok);
        out->not_charging_reason =
            (out->is_charging || out->fully_charged) ? 0u : (fault_blocked ? 2u : 1u);
    } else {
        /* VCDT-only fallback (when NativeMtkCharger is absent or disabled):
         * match Apple/UniXNU external-power IsCharging fallback so iPadOS shows
         * charging state even on a 500 mA USB SDP port where net cell current is
         * negative under 11" LCD load. */
        out->external_charge_capable = true;
        out->is_charging = !out->fully_charged;
        out->chrg_stat = out->fully_charged ? MTK_BATT_CHRG_TERM_DONE : MTK_BATT_CHRG_FAST_CHARGE;
        out->not_charging_reason = 0u;
    }

    mtk_batt_compute_adapter_details(out->external_connected, out->is_charging,
                                     &raw->charger, out);

    out->at_warn_level = !out->external_connected && out->soc_pct <= 10u;
    out->at_critical_level = !out->external_connected && out->soc_pct <= 2u;

    if (out->is_charging && raw->fg_valid && out->cur_ma > 50) {
        const uint32_t rem_mah = (MTK_BATT_DESIGN_CAPACITY_MAH > out->raw_mah)
                                     ? (MTK_BATT_DESIGN_CAPACITY_MAH - out->raw_mah)
                                     : 0u;
        const uint64_t ma = (uint64_t)out->cur_ma;
        uint64_t mins = (rem_mah > 0u) ? (((uint64_t)rem_mah * 60ULL + ma / 2ULL) / ma) : 1ULL;
        if (mins < 1ULL) {
            mins = 1ULL;
        } else if (mins > 6000ULL) {
            mins = 6000ULL;
        }
        out->time_remaining_min = (int32_t)mins;
    } else if (!out->external_connected && raw->fg_valid && out->cur_ma < -50) {
        const uint64_t draw_ma = (uint64_t)(-(int64_t)out->cur_ma);
        uint64_t mins = ((uint64_t)out->raw_mah * 60ULL + draw_ma / 2ULL) / draw_ma;
        if (mins < 1ULL) {
            mins = 1ULL;
        } else if (mins > 6000ULL) {
            mins = 6000ULL;
        }
        out->time_remaining_min = (int32_t)mins;
    } else {
        out->time_remaining_min = MTK_BATT_TIME_UNKNOWN;
    }

    out->valid = true;
    return true;
}

/* ---- Testable PMIC AUXADC & FGADC Hardware Access Helpers ---- */

typedef struct {
    void *ctx;
    bool (*read16)(void *ctx, uint16_t reg, uint16_t *out_val);
    bool (*write16)(void *ctx, uint16_t reg, uint16_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    uint64_t (*now_us)(void *ctx);
} MtkPmicOps;

typedef struct {
    bool last_timed_out;
    uint8_t consecutive_timeouts;
    uint32_t resets;
} MtkAuxadcState;

static inline bool mtk_pmic_update_bits16(const MtkPmicOps *ops,
                                          uint16_t reg,
                                          uint16_t mask,
                                          uint16_t val) {
    uint16_t cur = 0u;
    if (!ops || !ops->read16 || !ops->write16) {
        return false;
    }
    if (!ops->read16(ops->ctx, reg, &cur)) {
        return false;
    }
    const uint16_t next = (uint16_t)((cur & (uint16_t)(~mask)) | (val & mask));
    return ops->write16(ops->ctx, reg, next);
}

static inline void mtk_pmic_auxadc_reset(const MtkPmicOps *ops, MtkAuxadcState *st) {
    if (!ops) {
        return;
    }
    (void)mtk_pmic_update_bits16(ops, MTK_PMIC_HK_TOP_RST_CON0,
                                 MTK_PMIC_AUXADC_RST_MASK, MTK_PMIC_AUXADC_RST_MASK);
    (void)mtk_pmic_update_bits16(ops, MTK_PMIC_HK_TOP_RST_CON0,
                                 MTK_PMIC_AUXADC_RST_MASK, 0u);
    if (st) {
        st->resets += 1u;
    }
}

/*
 * Bounded, yielding MT6358 AUXADC channel read (mt6359-auxadc.c:646-813):
 *   1. Write rqst_mask to RQST0 (0x1108)
 *   2. Wait samples * 10 us
 *   3. Poll adc_reg until BIT(15) (RDY) is set: 100 us fast first retry, then
 *      1000 us yielding sleep retries (bounds PWRAP IRQ-disabled traffic and
 *      prevents busy-spin contention with NativeIlitekTouch on cable unplug)
 *   4. Unconditionally write 0 to RQST0 (0x1108)
 *   5. Reset AUXADC via HK_TOP_RST_CON0 (0x0F90) only after 3 consecutive timeouts
 */
static inline bool mtk_pmic_auxadc_read(const MtkPmicOps *ops,
                                        MtkAuxadcState *st,
                                        uint16_t adc_reg,
                                        uint16_t rqst_mask,
                                        uint16_t num_samples,
                                        uint8_t realbits,
                                        uint16_t *out_raw) {
    if (!ops || !ops->read16 || !ops->write16 || !ops->delay_us || !ops->now_us || !out_raw) {
        return false;
    }
    if (realbits == 0u || realbits > 15u) {
        return false;
    }

    if (!ops->write16(ops->ctx, MTK_PMIC_AUXADC_RQST0, rqst_mask)) {
        return false;
    }

    ops->delay_us(ops->ctx, (uint32_t)num_samples * MTK_PMIC_AUXADC_AVG_TIME_US);

    const uint64_t start_us = ops->now_us(ops->ctx);
    uint16_t val = 0u;
    bool ready = false;
    bool io_err = false;
    for (uint32_t i = 0u; i < MTK_PMIC_AUXADC_MAX_POLLS; ++i) {
        if (!ops->read16(ops->ctx, adc_reg, &val)) {
            io_err = true;
            break;
        }
        if ((val & MTK_PMIC_AUXADC_RDY_BIT) != 0u) {
            ready = true;
            break;
        }
        const uint64_t now_us = ops->now_us(ops->ctx);
        if (now_us >= start_us && (now_us - start_us) >= MTK_PMIC_AUXADC_TIMEOUT_US) {
            break;
        }
        ops->delay_us(ops->ctx,
                      (i == 0u) ? MTK_PMIC_AUXADC_POLL_DELAY_US : MTK_PMIC_AUXADC_POLL_YIELD_US);
    }

    const bool stop_ok = ops->write16(ops->ctx, MTK_PMIC_AUXADC_RQST0, 0u);
    if (!stop_ok && st) {
        st->last_timed_out = true;
    }

    if (!ready) {
        if (!io_err && st) {
            if (st->consecutive_timeouts < 255u) {
                st->consecutive_timeouts = (uint8_t)(st->consecutive_timeouts + 1u);
            }
            st->last_timed_out = true;
            if (st->consecutive_timeouts >= MTK_PMIC_AUXADC_RESET_THRESHOLD) {
                mtk_pmic_auxadc_reset(ops, st);
                st->consecutive_timeouts = 0u;
            }
        }
        return false;
    }

    if (st && stop_ok) {
        st->last_timed_out = false;
        st->consecutive_timeouts = 0u;
    }
    const uint16_t mask = (uint16_t)((1u << realbits) - 1u);
    *out_raw = (uint16_t)(val & mask);
    return true;
}

typedef struct {
    int16_t cur_raw;
    uint16_t car_lo;
    uint16_t car_hi;
    uint16_t iavg_lo;
    uint16_t iavg_hi;
} MtkFgRawSnap;

/*
 * Bounded, yielding MT6358 FGADC latch handshake (mt6358-fg.c:104-152):
 *   1. RMW RG_FGADC_CON1 (0x0D0A): clear SW_CLEAR (b3), set SW_READ_PRE (b0)
 *   2. Poll 0x0D0A until LATCHDATA_ST (b15) == 1 (2x 100 us fast, then 1 ms yield, <= 20 ms)
 *   3. Read CUR_CON0 (0x0D8A), CAR_CON0/1 (0x0D14/0x0D16), IAVG_CON0/1 (0x0D30/0x0D32)
 *   4. Always release latch: RMW 0x0D0A set SW_CLEAR (clear SW_READ_PRE),
 *      poll until LATCHDATA_ST == 0 (<= 20 ms), then clear SW_CLEAR.
 */
static inline bool mtk_pmic_fgadc_read_snap(const MtkPmicOps *ops, MtkFgRawSnap *out) {
    if (!ops || !ops->read16 || !ops->write16 || !ops->delay_us || !ops->now_us || !out) {
        return false;
    }

    const uint16_t ctrl_mask = (uint16_t)(MTK_PMIC_FG_SW_CLEAR | MTK_PMIC_FG_SW_READ_PRE);
    if (!mtk_pmic_update_bits16(ops, MTK_PMIC_FGADC_CON1, ctrl_mask, MTK_PMIC_FG_SW_READ_PRE)) {
        return false;
    }

    bool read_ok = false;
    bool latched = false;
    uint64_t start_us = ops->now_us(ops->ctx);
    for (uint32_t i = 0u; i < MTK_PMIC_FGADC_MAX_POLLS; ++i) {
        uint16_t con1 = 0u;
        if (!ops->read16(ops->ctx, MTK_PMIC_FGADC_CON1, &con1)) {
            break;
        }
        if ((con1 & MTK_PMIC_FG_LATCHDATA_ST) != 0u) {
            latched = true;
            break;
        }
        const uint64_t now_us = ops->now_us(ops->ctx);
        if (now_us >= start_us && (now_us - start_us) >= MTK_PMIC_FGADC_TIMEOUT_US) {
            break;
        }
        ops->delay_us(ops->ctx,
                      (i < 2u) ? MTK_PMIC_FGADC_POLL_DELAY_US : MTK_PMIC_FGADC_POLL_YIELD_US);
    }

    if (latched) {
        uint16_t cur_u16 = 0u, car_lo = 0u, car_hi = 0u, iavg_lo = 0u, iavg_hi = 0u;
        if (ops->read16(ops->ctx, MTK_PMIC_FGADC_CUR_CON0, &cur_u16) &&
            ops->read16(ops->ctx, MTK_PMIC_FGADC_CAR_CON0, &car_lo) &&
            ops->read16(ops->ctx, MTK_PMIC_FGADC_CAR_CON1, &car_hi) &&
            ops->read16(ops->ctx, MTK_PMIC_FGADC_IAVG_CON0, &iavg_lo) &&
            ops->read16(ops->ctx, MTK_PMIC_FGADC_IAVG_CON1, &iavg_hi)) {
            out->cur_raw = (int16_t)cur_u16;
            out->car_lo = car_lo;
            out->car_hi = car_hi;
            out->iavg_lo = iavg_lo;
            out->iavg_hi = iavg_hi;
            read_ok = true;
        }
    }

    /* Always release latch cleanly even if latch-set or register read failed. */
    bool release_ok = mtk_pmic_update_bits16(ops, MTK_PMIC_FGADC_CON1, ctrl_mask, MTK_PMIC_FG_SW_CLEAR);
    if (release_ok) {
        bool cleared = false;
        start_us = ops->now_us(ops->ctx);
        for (uint32_t i = 0u; i < MTK_PMIC_FGADC_MAX_POLLS; ++i) {
            uint16_t con1 = 0u;
            if (!ops->read16(ops->ctx, MTK_PMIC_FGADC_CON1, &con1)) {
                break;
            }
            if ((con1 & MTK_PMIC_FG_LATCHDATA_ST) == 0u) {
                cleared = true;
                break;
            }
            const uint64_t now_us = ops->now_us(ops->ctx);
            if (now_us >= start_us && (now_us - start_us) >= MTK_PMIC_FGADC_TIMEOUT_US) {
                break;
            }
            ops->delay_us(ops->ctx,
                          (i < 2u) ? MTK_PMIC_FGADC_POLL_DELAY_US : MTK_PMIC_FGADC_POLL_YIELD_US);
        }
        release_ok = cleared;
    }
    (void)mtk_pmic_update_bits16(ops, MTK_PMIC_FGADC_CON1, MTK_PMIC_FG_SW_CLEAR, 0u);

    return read_ok && release_ok;
}

#ifdef __cplusplus
}
#endif

#endif /* NATIVE_MTK_BATTERY_MATH_H */
