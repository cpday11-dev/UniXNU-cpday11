// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host ASan/UBSan unit test for MT6358 RTC 1968-epoch calendar & register math.

#include "MtkRtcMath.h"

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

void testKnownVectors() {
    struct Vector {
        uint16_t year;
        uint8_t  month;
        uint8_t  day;
        uint8_t  hour;
        uint8_t  minute;
        uint8_t  second;
        uint64_t unix_sec;
    };

    static constexpr Vector kVectors[] = {
        {1970,  1,  1,  0,  0,  0,          0ULL},
        {1970,  1,  1,  0,  0,  1,          1ULL},
        {1972,  2, 29, 12, 34, 56,   68214896ULL},
        {1999, 12, 31, 23, 59, 59,  946684799ULL},
        {2000,  1,  1,  0,  0,  0,  946684800ULL},
        {2000,  2, 29, 23, 59, 59,  951868799ULL},
        {2000,  3,  1,  0,  0,  0,  951868800ULL},
        {2024,  2, 29,  6, 15, 30, 1709187330ULL},
        {2026, 12, 26, 16,  0,  0, 1798300800ULL},
        {2038,  1, 19,  3, 14,  7, 2147483647ULL},  // signed 32-bit time_t boundary
        {2038,  1, 19,  3, 14,  8, 2147483648ULL},  // past 32-bit signed max
        {2092,  2, 29, 18, 45, 12, 3855149112ULL},
        {2095, 12, 31, 23, 59, 59, 3976214399ULL},  // max MT6358 TC_YEA = 127
    };

    for (const auto &v : kVectors) {
        MtkRtcCalendar cal = {v.year, v.month, v.day, v.hour, v.minute, v.second};
        uint64_t sec = 0ULL;
        expect(mtk_rtc_calendar_to_unix(&cal, &sec), "calendar_to_unix known vector");
        expect(sec == v.unix_sec, "known vector unix timestamp matches");

        MtkRtcRawRegs regs = {};
        expect(mtk_rtc_unix_to_regs(v.unix_sec, &regs), "unix_to_regs known vector");
        expect(regs.yea == (v.year - 1968u), "TC_YEA uses 1968 hardware epoch");
        expect(regs.mth == v.month, "TC_MTH matches");
        expect(regs.dom == v.day, "TC_DOM matches");
        expect(regs.hou == v.hour, "TC_HOU matches");
        expect(regs.min == v.minute, "TC_MIN matches");
        expect(regs.sec == v.second, "TC_SEC matches");

        // Verify upper garbage bits in hardware registers are masked cleanly.
        MtkRtcRawRegs noisy = {
            static_cast<uint16_t>(regs.sec | 0xFFC0u),
            static_cast<uint16_t>(regs.min | 0xFFC0u),
            static_cast<uint16_t>(regs.hou | 0xFFE0u),
            static_cast<uint16_t>(regs.dom | 0xFFE0u),
            static_cast<uint16_t>(regs.mth | 0xFFF0u),
            static_cast<uint16_t>(regs.yea | 0xFF80u),
        };
        uint64_t back = 0ULL;
        expect(mtk_rtc_regs_to_unix(&noisy, &back), "regs_to_unix masks upper bits");
        expect(back == v.unix_sec, "masked regs round-trip unix timestamp");
    }
}

void testExhaustive1970To2095() {
    uint64_t expectedUnix = 0ULL;
    uint32_t dayCount = 0u;
    for (uint32_t year = 1970u; year <= 2095u; ++year) {
        for (uint32_t month = 1u; month <= 12u; ++month) {
            const uint8_t days = mtk_rtc_days_in_month(year, month);
            expect(days >= 28u && days <= 31u, "valid days_in_month");
            for (uint8_t day = 1u; day <= days; ++day) {
                const uint8_t h = static_cast<uint8_t>((dayCount * 7u) % 24u);
                const uint8_t m = static_cast<uint8_t>((dayCount * 13u) % 60u);
                const uint8_t s = static_cast<uint8_t>((dayCount * 29u) % 60u);
                const uint64_t ts = expectedUnix + h * 3600ULL + m * 60ULL + s;

                MtkRtcRawRegs regs = {};
                expect(mtk_rtc_unix_to_regs(ts, &regs), "exhaustive unix_to_regs");

                MtkRtcCalendar dec = {};
                expect(mtk_rtc_regs_to_calendar(&regs, &dec), "exhaustive regs_to_calendar");
                expect(dec.year == year && dec.month == month && dec.day == day &&
                       dec.hour == h && dec.minute == m && dec.second == s,
                       "exhaustive calendar fields match");

                uint64_t roundTrip = 0ULL;
                expect(mtk_rtc_regs_to_unix(&regs, &roundTrip), "exhaustive regs_to_unix");
                expect(roundTrip == ts, "exhaustive round-trip timestamp");

                expectedUnix += 86400ULL;
                ++dayCount;
            }
        }
    }
    expect(expectedUnix == kMtkRtcMaxUnixSec + 1ULL, "total days 1970..2095 matches max unix + 1");
    expect(dayCount == 46021u, "exact day count 1970..2095");
}

void testLeapYearsAndInvalidGuards() {
    // Leap years vs non-leap years (including 2000 divisible by 400, 2100 not).
    expect(mtk_rtc_is_leap_year(1968u), "1968 leap");
    expect(!mtk_rtc_is_leap_year(1970u), "1970 non-leap");
    expect(mtk_rtc_is_leap_year(1972u), "1972 leap");
    expect(!mtk_rtc_is_leap_year(1900u), "1900 non-leap");
    expect(mtk_rtc_is_leap_year(2000u), "2000 leap");
    expect(!mtk_rtc_is_leap_year(2023u), "2023 non-leap");
    expect(mtk_rtc_is_leap_year(2024u), "2024 leap");
    expect(!mtk_rtc_is_leap_year(2026u), "2026 non-leap");
    expect(!mtk_rtc_is_leap_year(2100u), "2100 non-leap");

    // Years 1968 & 1969 are valid in hardware TC_YEA (0, 1) but pre-Unix-epoch -> rejected for Unix.
    MtkRtcRawRegs y1968 = {0, 0, 0, 1, 1, 0};
    MtkRtcRawRegs y1969 = {59, 59, 23, 31, 12, 1};
    MtkRtcCalendar cal = {};
    uint64_t sec = 0ULL;
    expect(mtk_rtc_regs_to_calendar(&y1968, &cal) && cal.year == 1968u, "1968 valid calendar");
    expect(!mtk_rtc_regs_to_unix(&y1968, &sec), "1968 rejected for Unix epoch");
    expect(mtk_rtc_regs_to_calendar(&y1969, &cal) && cal.year == 1969u, "1969 valid calendar");
    expect(!mtk_rtc_regs_to_unix(&y1969, &sec), "1969 rejected for Unix epoch");

    // Years 2096..2099 exceed 7-bit TC_YEA (max 2095) -> MUST reject instead of wrapping to 1968!
    MtkRtcRawRegs regs = {};
    expect(!mtk_rtc_unix_to_regs(kMtkRtcMaxUnixSec + 1ULL, &regs), "2096-01-01 00:00:00 rejected");
    expect(!mtk_rtc_unix_to_regs(4102444799ULL, &regs), "2099-12-31 23:59:59 rejected");
    expect(!mtk_rtc_unix_to_regs(UINT64_MAX, &regs), "UINT64_MAX rejected");

    // Invalid calendar fields.
    const MtkRtcRawRegs invalidRegs[] = {
        {0, 0, 0, 1, 0, 58},    // month 0
        {0, 0, 0, 1, 13, 58},   // month 13
        {0, 0, 0, 0, 1, 58},    // day 0
        {0, 0, 0, 29, 2, 58},   // 2026-02-29 (non-leap)
        {0, 0, 0, 30, 2, 56},   // 2024-02-30 (leap Feb max 29)
        {0, 0, 0, 31, 4, 58},   // April 31
        {0, 0, 0, 31, 6, 58},   // June 31
        {0, 0, 0, 31, 9, 58},   // Sept 31
        {0, 0, 0, 31, 11, 58},  // Nov 31
        {0, 0, 24, 1, 1, 58},   // hour 24
        {0, 60, 0, 1, 1, 58},   // minute 60
        {60, 0, 0, 1, 1, 58},   // second 60
    };
    for (const auto &bad : invalidRegs) {
        expect(!mtk_rtc_regs_to_unix(&bad, &sec), "invalid raw regs rejected");
    }

    // Null pointer guards.
    expect(!mtk_rtc_regs_to_unix(nullptr, &sec), "null regs rejected");
    expect(!mtk_rtc_regs_to_unix(&y1968, nullptr), "null out_seconds rejected");
    expect(!mtk_rtc_unix_to_regs(0ULL, nullptr), "null out_regs rejected");
}

void testDowAndLegacy1900EpochCompat() {
    // 1970-01-01 = Thursday (5 in 1=Sun..7=Sat)
    expect(mtk_rtc_unix_to_dow(0ULL) == 5u, "1970-01-01 is Thursday (5)");
    // 2026-12-26 16:00:00Z = Saturday (7)
    expect(mtk_rtc_unix_to_dow(1798300800ULL) == 7u, "2026-12-26 is Saturday (7)");
    // 2026-12-27 00:00:00Z = Sunday (1)
    expect(mtk_rtc_unix_to_dow(1798329600ULL) == 1u, "2026-12-27 is Sunday (1)");

    // Standard 1968-epoch read (2026-12-26 -> raw_yea = 58)
    MtkRtcRawRegs r1968 = {0, 0, 16, 26, 12, 58};
    MtkRtcCalendar cal = {};
    uint64_t sec = 0ULL;
    bool legacy = true;
    expect(mtk_rtc_regs_to_unix_smart(&r1968, &sec, &cal, &legacy), "smart decode 1968 epoch");
    expect(!legacy && cal.year == 2026u && sec == 1798300800ULL, "1968 epoch exact match");

    // Legacy unpatched Linux 1900-epoch read (2026-12-26 -> raw_yea = 126, NOT 2094!)
    MtkRtcRawRegs r1900 = {0, 0, 16, 26, 12, 126};
    expect(mtk_rtc_regs_to_unix_smart(&r1900, &sec, &cal, &legacy), "smart decode legacy 1900 epoch");
    expect(legacy && cal.year == 2026u && sec == 1798300800ULL, "1900-compat recovers 2026 instead of 2094");

    // 2024-02-29 leap day in 1900-compat (raw_yea = 124)
    MtkRtcRawRegs r1900leap = {30, 15, 6, 29, 2, 124};
    expect(mtk_rtc_regs_to_unix_smart(&r1900leap, &sec, &cal, &legacy), "1900-compat 2024 leap day");
    expect(legacy && cal.year == 2024u && sec == 1709187330ULL, "1900-compat leap day exact match");

    // Non-leap 2026-02-29 in 1900-compat (raw_yea = 126) must still be rejected
    MtkRtcRawRegs r1900bad = {0, 0, 0, 29, 2, 126};
    expect(!mtk_rtc_regs_to_unix_smart(&r1900bad, &sec, &cal, &legacy), "1900-compat rejects invalid Feb 29");
}

}  // namespace

int main() {
    testKnownVectors();
    testExhaustive1970To2095();
    testLeapYearsAndInvalidGuards();
    testDowAndLegacy1900EpochCompat();
    std::printf("PASS: rtc-math (46,021 days 1970..2095 + DOW + 1900-compat + leap/range/mask/invalid guards)\n");
    return 0;
}
