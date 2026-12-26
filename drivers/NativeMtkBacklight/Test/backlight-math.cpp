// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host ASan/UBSan unit test for MT6789 disp_pwm0 backlight scaling, CON_1
// bitfield preservation, CoreBrightness nits/Q16 conversion, and standby gating.

#include "MtkBacklightMath.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {

void expect(bool cond, const char *msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

void testDutyCycleScaling() {
    const uint32_t periods[] = {1u, 63u, 64u, 519u, 1023u, 2047u, 4095u};
    for (uint32_t period : periods) {
        const uint32_t full = period + 1u;
        const uint32_t minHw = mtk_backlight_min_nonzero_hw(period);
        expect(minHw >= 1u && minHw <= full, "min_nonzero_hw within [1..period+1]");

        // Level 0 -> strictly 0 (backlight off).
        expect(mtk_backlight_level_to_hw(0u, period) == 0u, "level 0 maps to hw 0");

        // Minimum non-zero level (1) must clamp to safe ~1.6% floor (never 0).
        expect(mtk_backlight_level_to_hw(1u, period) == minHw, "level 1 clamps to min_nonzero_hw");

        // Maximum level -> 100% duty cycle (period + 1).
        expect(mtk_backlight_level_to_hw(kMtkBlMaxLevel, period) == full, "max level -> period+1");
        expect(mtk_backlight_level_to_hw(kMtkBlMaxLevel + 500u, period) == full, "over-max clamps");

        // Monotonic non-decreasing across entire 0..2047 logical range.
        uint32_t prev = 0u;
        for (uint32_t lvl = 0u; lvl <= kMtkBlMaxLevel; ++lvl) {
            const uint32_t hw = mtk_backlight_level_to_hw(lvl, period);
            expect(hw >= prev, "level_to_hw monotonic non-decreasing");
            expect(hw <= full, "level_to_hw bounded by period+1");
            if (lvl > 0u) {
                expect(hw >= minHw, "non-zero level respects min_nonzero_hw");
            }
            prev = hw;
        }
    }

    // Specific check on MT6789 default 50 kHz period (519 -> full=520, minHw = 520/64 = 8).
    expect(mtk_backlight_min_nonzero_hw(519u) == 8u, "period 519 -> minHw 8 (~1.54%)");
    expect(mtk_backlight_level_to_hw(1024u, 519u) == 260u, "50% level -> ~260/520");
    expect(mtk_backlight_hw_to_level(0u, 519u) == 0u, "hw 0 -> level 0");
    expect(mtk_backlight_hw_to_level(520u, 519u) == kMtkBlMaxLevel, "hw full -> max level");
    expect(mtk_backlight_hw_to_level(260u, 519u) == 1024u, "hw 260/520 -> level 1024");

    // Zero or out-of-range periods sanitize cleanly without divide-by-zero or overflow.
    expect(mtk_backlight_sanitize_period(0u) == kDispPwmDefaultPeriod, "period 0 -> default 519");
    expect(mtk_backlight_sanitize_period(9999u) == kDispPwmMaxPeriod, "period >4095 clamps");
    expect(mtk_backlight_level_to_hw(kMtkBlMaxLevel, 0u) == kDispPwmDefaultPeriod + 1u,
           "level_to_hw with period 0 uses default");
}

void testCon1Composition() {
    // Upper bits [31:29] and middle reserved bits [15:12] must survive RMW untouched.
    const uint32_t sentinel = 0xE000F000u;
    const uint32_t con1 = mtk_backlight_compose_con1(sentinel, 519u, 260u);
    expect((con1 & 0xE000F000u) == sentinel, "CON_1 preserves reserved bits [31:29] and [15:12]");
    expect((con1 & kDispPwmPeriodMask) == 519u, "CON_1 PERIOD [11:0] == 519");
    expect(((con1 >> kDispPwmHighShift) & kDispPwmHighRawMask) == 260u,
           "CON_1 HIGH_WIDTH [28:16] == 260");

    // Max 12-bit period (4095) and 13-bit HIGH_WIDTH (4096 = 0x1000) fit cleanly without spilling into [31:29].
    const uint32_t maxCon1 = mtk_backlight_compose_con1(sentinel, 4095u, 4096u);
    expect((maxCon1 & 0xE000F000u) == sentinel, "max CON_1 preserves reserved bits");
    expect((maxCon1 & kDispPwmPeriodMask) == 4095u, "max CON_1 PERIOD == 4095");
    expect(((maxCon1 >> kDispPwmHighShift) & kDispPwmHighRawMask) == 4096u,
           "max CON_1 HIGH_WIDTH == 4096");

    // Over-range HIGH_WIDTH clamps to period + 1.
    const uint32_t clamped = mtk_backlight_compose_con1(0u, 519u, 9999u);
    expect(((clamped >> kDispPwmHighShift) & kDispPwmHighRawMask) == 520u,
           "CON_1 clamps HIGH_WIDTH to period+1");
}

void testNitsAndIomfbConversions() {
    // Signed 16.16 nits conversion.
    expect(mtk_backlight_level_from_nits_q16(-65536) == 0u, "negative nits -> 0");
    expect(mtk_backlight_level_from_nits_q16(0) == 0u, "0 nits -> 0");
    expect(mtk_backlight_level_from_nits_q16(1) == 1u, "tiny positive nits -> min level 1");
    expect(mtk_backlight_level_from_nits_q16(static_cast<int32_t>(kMtkBlMaxNits << 16)) ==
           kMtkBlMaxLevel, "max nits -> 2047");
    expect(mtk_backlight_level_from_nits_q16(static_cast<int32_t>((kMtkBlMaxNits + 100u) << 16)) ==
           kMtkBlMaxLevel, "over-max nits clamps to 2047");
    const uint32_t halfNits =
        mtk_backlight_level_from_nits_q16(static_cast<int32_t>((kMtkBlMaxNits / 2u) << 16));
    expect(halfNits >= 1022u && halfNits <= 1025u, "half nits -> ~50% logical level");

    // IOMFBBrightnessLevel dual Q16 normalized [0..65536] and Q16 nits [>65536].
    expect(mtk_backlight_level_from_iomfb_q16(-1) == 0u, "IOMFB negative -> 0");
    expect(mtk_backlight_level_from_iomfb_q16(0) == 0u, "IOMFB 0 -> 0");
    expect(mtk_backlight_level_from_iomfb_q16(1) == 1u, "IOMFB tiny Q16 -> 1");
    expect(mtk_backlight_level_from_iomfb_q16(32768) == 1024u, "IOMFB 0.5 Q16 -> 1024");
    expect(mtk_backlight_level_from_iomfb_q16(65536) == kMtkBlMaxLevel, "IOMFB 1.0 Q16 -> 2047");
    expect(mtk_backlight_level_from_iomfb_q16(static_cast<int32_t>(kMtkBlMaxNits << 16)) ==
           kMtkBlMaxLevel, "IOMFB max nits Q16 -> 2047");

    // Millinits conversion.
    expect(mtk_backlight_milli_nits_for_level(0u) == 0u, "level 0 -> 0 mNits");
    expect(mtk_backlight_milli_nits_for_level(kMtkBlMaxLevel) == kMtkBlMaxNits * 1000u,
           "max level -> max mNits");

    // Standby gating.
    expect(mtk_backlight_effective_level(1500u, false) == 1500u, "active preserves level");
    expect(mtk_backlight_effective_level(1500u, true) == 0u, "standby gates to 0");
    expect(mtk_backlight_effective_level(9999u, false) == kMtkBlMaxLevel, "active clamps max");
}

}  // namespace

int main() {
    testDutyCycleScaling();
    testCon1Composition();
    testNitsAndIomfbConversions();
    std::printf("PASS: backlight-math (scaling, min floor, CON_1 RMW, Q16 nits/IOMFB, standby)\n");
    return 0;
}
