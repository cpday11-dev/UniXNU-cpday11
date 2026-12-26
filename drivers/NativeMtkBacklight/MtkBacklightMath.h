// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure register definitions and brightness/duty-cycle scaling math for
// MediaTek MT6789 disp_pwm0@1100E000 backlight (Coolpad CPDAY11).
// Freestanding header shared between NativeMtkBacklight.cpp and host tests.

#ifndef CP_DAY11_MTK_BACKLIGHT_MATH_H
#define CP_DAY11_MTK_BACKLIGHT_MATH_H

#include <stdbool.h>
#include <stdint.h>

// MT6789 disp_pwm0 MMIO layout (verified against Linux pwm-mtk-disp.c:18-28,277-285).
constexpr uint64_t kDispPwmPhysBase      = 0x1100E000ULL;
constexpr uint64_t kDispPwmMmioSize      = 0x1000ULL;

constexpr uint32_t kDispPwmEn            = 0x00u;  // BIT(0): enable
constexpr uint32_t kDispPwmCon0          = 0x18u;  // [25:16]: CLKDIV (0..0x3FF)
constexpr uint32_t kDispPwmCon1          = 0x1Cu;  // [11:0]: PERIOD, [28:16]: HIGH_WIDTH
constexpr uint32_t kDispPwmBlsDebug      = 0x80u;  // [1:0] = 0x3: immediate shadow->working latch

constexpr uint32_t kDispPwmEnBit         = 1u << 0;
constexpr uint32_t kDispPwmClkDivShift   = 16u;
constexpr uint32_t kDispPwmClkDivMask    = 0x3FFu << kDispPwmClkDivShift;
constexpr uint32_t kDispPwmPeriodMask    = 0x00000FFFu;
constexpr uint32_t kDispPwmHighShift     = 16u;
constexpr uint32_t kDispPwmHighRawMask   = 0x1FFFu;
constexpr uint32_t kDispPwmHighMask      = kDispPwmHighRawMask << kDispPwmHighShift;
constexpr uint32_t kDispPwmBlsDebugLatch = 0x3u;

// Default 50 kHz @ 26 MHz (CLKDIV=0, PERIOD=519 -> period + 1 = 520 ticks).
constexpr uint32_t kDispPwmDefaultPeriod = 519u;
constexpr uint32_t kDispPwmMaxPeriod     = 4095u;

// CoreBrightness logical range (matching UniXNU AppleARMBacklight).
constexpr uint32_t kMtkBlMaxLevel        = 2047u;
constexpr uint32_t kMtkBlMinNits         = 2u;
constexpr uint32_t kMtkBlMidNits         = 150u;
constexpr uint32_t kMtkBlMaxNits         = 450u;

static inline uint32_t mtk_backlight_sanitize_period(uint32_t period) {
    if (period == 0u) {
        return kDispPwmDefaultPeriod;
    }
    return period > kDispPwmMaxPeriod ? kDispPwmMaxPeriod : period;
}

// Minimum non-zero HIGH_WIDTH (~1.6% duty cycle = max(1, (period + 1) / 64))
// so the lowest non-zero slider position stays softly readable without shutting
// down the LED boost regulator.
static inline uint32_t mtk_backlight_min_nonzero_hw(uint32_t period) {
    const uint32_t p = mtk_backlight_sanitize_period(period);
    const uint32_t minHw = (p + 1u) / 64u;
    return minHw < 1u ? 1u : minHw;
}

// Map CoreBrightness logical level (0..2047) to MT6789 DISP_PWM HIGH_WIDTH
// (0 for off, or [min_nonzero_hw(period)..period+1] for on).
static inline uint32_t mtk_backlight_level_to_hw(uint32_t level, uint32_t period) {
    if (level == 0u) {
        return 0u;
    }
    const uint32_t p = mtk_backlight_sanitize_period(period);
    const uint32_t full = p + 1u;
    if (level >= kMtkBlMaxLevel) {
        return full;
    }
    const uint32_t minHw = mtk_backlight_min_nonzero_hw(p);
    const uint32_t scaled = static_cast<uint32_t>(
        (static_cast<uint64_t>(level) * static_cast<uint64_t>(full) + (kMtkBlMaxLevel / 2u)) /
        kMtkBlMaxLevel);
    if (scaled < minHw) {
        return minHw;
    }
    return scaled > full ? full : scaled;
}

// Inverse mapping used at probe to recover CoreBrightness logical level
// (0..2047) from the bootloader-configured DISP_PWM HIGH_WIDTH + PERIOD.
static inline uint32_t mtk_backlight_hw_to_level(uint32_t hw, uint32_t period) {
    if (hw == 0u) {
        return 0u;
    }
    const uint32_t p = mtk_backlight_sanitize_period(period);
    const uint32_t full = p + 1u;
    if (hw >= full) {
        return kMtkBlMaxLevel;
    }
    const uint32_t lvl = static_cast<uint32_t>(
        (static_cast<uint64_t>(hw) * kMtkBlMaxLevel + (full / 2u)) / full);
    if (lvl < 1u) {
        return 1u;
    }
    return lvl > kMtkBlMaxLevel ? kMtkBlMaxLevel : lvl;
}

// Compose DISP_PWM_CON_1 (+0x1C) preserving all bits outside PERIOD [11:0]
// and HIGH_WIDTH [28:16].
static inline uint32_t mtk_backlight_compose_con1(
    uint32_t old_con1, uint32_t period, uint32_t high_width) {
    const uint32_t p = mtk_backlight_sanitize_period(period);
    const uint32_t full = p + 1u;
    const uint32_t clampedHw = high_width > full ? full : high_width;
    const uint32_t keep = old_con1 & ~(kDispPwmPeriodMask | kDispPwmHighMask);
    return keep | (p & kDispPwmPeriodMask) |
           ((clampedHw & kDispPwmHighRawMask) << kDispPwmHighShift);
}

// Convert signed 16.16 fixed-point nits (CoreBrightness brightness-nits) to
// logical level (0..2047).
static inline uint32_t mtk_backlight_level_from_nits_q16(int32_t nits_q16) {
    if (nits_q16 <= 0) {
        return 0u;
    }
    const uint64_t scale = static_cast<uint64_t>(kMtkBlMaxNits) << 16;
    const uint64_t scaled =
        (static_cast<uint64_t>(static_cast<uint32_t>(nits_q16)) * kMtkBlMaxLevel + (scale / 2u)) /
        scale;
    if (scaled < 1u) {
        return 1u;
    }
    return scaled > kMtkBlMaxLevel ? kMtkBlMaxLevel : static_cast<uint32_t>(scaled);
}

// Convert IOMFBBrightnessLevel (sheng_backlight_set_level argument) to logical
// level (0..2047):
//   <= 0        -> 0 (off)
//   1..65536    -> Q16 normalized slider [0.0 .. 1.0] -> 1..2047
//   > 65536     -> Q16 nits (2..450 << 16) -> proportional 1..2047
static inline uint32_t mtk_backlight_level_from_iomfb_q16(int32_t level_q16) {
    if (level_q16 <= 0) {
        return 0u;
    }
    const uint32_t raw = static_cast<uint32_t>(level_q16);
    if (raw <= 65536u) {
        const uint64_t scaled = (static_cast<uint64_t>(raw) * kMtkBlMaxLevel + 32768ULL) >> 16;
        if (scaled < 1u) {
            return 1u;
        }
        return scaled > kMtkBlMaxLevel ? kMtkBlMaxLevel : static_cast<uint32_t>(scaled);
    }
    return mtk_backlight_level_from_nits_q16(level_q16);
}

// Convert logical level (0..2047) to millinits for IODisplayParameters.
static inline uint32_t mtk_backlight_milli_nits_for_level(uint32_t level) {
    if (level == 0u) {
        return 0u;
    }
    if (level >= kMtkBlMaxLevel) {
        return kMtkBlMaxNits * 1000u;
    }
    return static_cast<uint32_t>(
        (static_cast<uint64_t>(level) * kMtkBlMaxNits * 1000ULL) / kMtkBlMaxLevel);
}

// Apply display standby gate without losing the user's stored brightness level.
static inline uint32_t mtk_backlight_effective_level(uint32_t requested_level, bool display_off) {
    if (display_off) {
        return 0u;
    }
    return requested_level > kMtkBlMaxLevel ? kMtkBlMaxLevel : requested_level;
}

#endif  // CP_DAY11_MTK_BACKLIGHT_MATH_H
