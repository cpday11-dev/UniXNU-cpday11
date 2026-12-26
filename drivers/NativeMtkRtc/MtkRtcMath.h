// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure register definitions and calendar conversion math for MediaTek MT6358
// PMIC Real-Time Clock (1968 hardware epoch, 7-bit year offset -> 1968..2095).
// Freestanding header shared between NativeMtkRtc.cpp and host unit tests.

#ifndef CP_DAY11_MTK_RTC_MATH_H
#define CP_DAY11_MTK_RTC_MATH_H

#include <stdbool.h>
#include <stdint.h>

// MT6358 PMIC RTC register map (verified against stock vendor_boot rtc-mt6397.ko,
// EDK2 MT6358RtcLib.c, and Linux drivers/rtc/rtc-mt6397.c + mt6358/registers.h).
constexpr uint16_t kMtkRtcBase        = 0x0588u;
constexpr uint16_t kMtkRtcRegBbpu     = 0x0588u;  // Base + 0x00
constexpr uint16_t kMtkRtcRegTcSec    = 0x0592u;  // Base + 0x0A [5:0]
constexpr uint16_t kMtkRtcRegTcMin    = 0x0594u;  // Base + 0x0C [5:0]
constexpr uint16_t kMtkRtcRegTcHou    = 0x0596u;  // Base + 0x0E [4:0]
constexpr uint16_t kMtkRtcRegTcDom    = 0x0598u;  // Base + 0x10 [4:0]
constexpr uint16_t kMtkRtcRegTcDow    = 0x059Au;  // Base + 0x12 [2:0] (1=Sun..7=Sat)
constexpr uint16_t kMtkRtcRegTcMth    = 0x059Cu;  // Base + 0x14 [3:0]
constexpr uint16_t kMtkRtcRegTcYea    = 0x059Eu;  // Base + 0x16 [6:0]
constexpr uint16_t kMtkRtcRegPowerkey1 = 0x05B0u; // Base + 0x28 (0xA357 when valid)
constexpr uint16_t kMtkRtcRegPowerkey2 = 0x05B2u; // Base + 0x2A (0x67D2 when valid)
constexpr uint16_t kMtkRtcRegProt     = 0x05BCu;  // Base + 0x34 (unlock: 0x9136 -> 0x586A)
constexpr uint16_t kMtkRtcRegWrtgr    = 0x05C2u;  // Base + 0x3A

constexpr uint16_t kMtkRtcBbpuCbusy   = (1u << 6);
constexpr uint16_t kMtkRtcPowerkey1Val = 0xA357u;
constexpr uint16_t kMtkRtcPowerkey2Val = 0x67D2u;
constexpr uint16_t kMtkRtcProtUnlock1 = 0x9136u;
constexpr uint16_t kMtkRtcProtUnlock2 = 0x586Au;

constexpr uint16_t kMtkRtcSecMask     = 0x003Fu;
constexpr uint16_t kMtkRtcMinMask     = 0x003Fu;
constexpr uint16_t kMtkRtcHouMask     = 0x001Fu;
constexpr uint16_t kMtkRtcDomMask     = 0x001Fu;
constexpr uint16_t kMtkRtcDowMask     = 0x0007u;
constexpr uint16_t kMtkRtcMthMask     = 0x000Fu;
constexpr uint16_t kMtkRtcYeaMask     = 0x007Fu;

// Legacy upstream Linux rtc-mt6397.c (before MTK_RTC_MIN_YEAR_OFFSET=68) wrote
// tm_year (year - 1900) directly into TC_YEA (e.g. 2020..2027 -> 120..127), which
// 1968-epoch decodes as 2088..2095. Detect this unambiguous range on read.
constexpr uint16_t kMtkRtcLegacy1900MinRawYea = 120u;
constexpr uint32_t kMtkRtcLegacy1900Base      = 1900u;

// Hardware epoch: TC_YEA = 0 represents 1968, TC_YEA = 127 represents 2095.
constexpr uint32_t kMtkRtcMinYear     = 1968u;
constexpr uint32_t kMtkRtcMaxYear     = 2095u;
constexpr uint32_t kMtkRtcUnixMinYear = 1970u;

// 2095-12-31 23:59:59 UTC (46,021 days * 86400 - 1; max Unix timestamp for MT6358 TC_YEA = 127).
constexpr uint64_t kMtkRtcMaxUnixSec  = 3976214399ULL;

struct MtkRtcRawRegs {
    uint16_t sec;
    uint16_t min;
    uint16_t hou;
    uint16_t dom;
    uint16_t mth;
    uint16_t yea;
};

struct MtkRtcCalendar {
    uint16_t year;    // 1968..2095
    uint8_t  month;   // 1..12
    uint8_t  day;     // 1..days_in_month(year, month)
    uint8_t  hour;    // 0..23
    uint8_t  minute;  // 0..59
    uint8_t  second;  // 0..59
};

static inline bool mtk_rtc_is_leap_year(uint32_t year) {
    return ((year % 4u) == 0u) && (((year % 100u) != 0u) || ((year % 400u) == 0u));
}

static inline uint8_t mtk_rtc_days_in_month(uint32_t year, uint32_t month) {
    static constexpr uint8_t kDays[12] = {
        31u, 28u, 31u, 30u, 31u, 30u,
        31u, 31u, 30u, 31u, 30u, 31u
    };
    if (month < 1u || month > 12u) {
        return 0u;
    }
    if (month == 2u && mtk_rtc_is_leap_year(year)) {
        return 29u;
    }
    return kDays[month - 1u];
}

static inline bool mtk_rtc_calendar_valid(const MtkRtcCalendar *cal) {
    if (cal == nullptr) {
        return false;
    }
    if (cal->year < kMtkRtcMinYear || cal->year > kMtkRtcMaxYear) {
        return false;
    }
    if (cal->month < 1u || cal->month > 12u) {
        return false;
    }
    const uint8_t maxDay = mtk_rtc_days_in_month(cal->year, cal->month);
    if (cal->day < 1u || cal->day > maxDay) {
        return false;
    }
    if (cal->hour > 23u || cal->minute > 59u || cal->second > 59u) {
        return false;
    }
    return true;
}

// Decode raw MT6358 TC_* registers into a validated calendar date.
static inline bool mtk_rtc_regs_to_calendar(const MtkRtcRawRegs *regs, MtkRtcCalendar *out) {
    if (regs == nullptr || out == nullptr) {
        return false;
    }
    MtkRtcCalendar cal = {};
    cal.year   = static_cast<uint16_t>(kMtkRtcMinYear + (regs->yea & kMtkRtcYeaMask));
    cal.month  = static_cast<uint8_t>(regs->mth & kMtkRtcMthMask);
    cal.day    = static_cast<uint8_t>(regs->dom & kMtkRtcDomMask);
    cal.hour   = static_cast<uint8_t>(regs->hou & kMtkRtcHouMask);
    cal.minute = static_cast<uint8_t>(regs->min & kMtkRtcMinMask);
    cal.second = static_cast<uint8_t>(regs->sec & kMtkRtcSecMask);
    if (!mtk_rtc_calendar_valid(&cal)) {
        return false;
    }
    *out = cal;
    return true;
}

// Encode a validated calendar date into MT6358 TC_* register values.
static inline bool mtk_rtc_calendar_to_regs(const MtkRtcCalendar *cal, MtkRtcRawRegs *out) {
    if (!mtk_rtc_calendar_valid(cal) || out == nullptr) {
        return false;
    }
    out->sec = static_cast<uint16_t>(cal->second & kMtkRtcSecMask);
    out->min = static_cast<uint16_t>(cal->minute & kMtkRtcMinMask);
    out->hou = static_cast<uint16_t>(cal->hour & kMtkRtcHouMask);
    out->dom = static_cast<uint16_t>(cal->day & kMtkRtcDomMask);
    out->mth = static_cast<uint16_t>(cal->month & kMtkRtcMthMask);
    out->yea = static_cast<uint16_t>((cal->year - kMtkRtcMinYear) & kMtkRtcYeaMask);
    return true;
}

// Convert civil date (year >= 1970) to Unix seconds since 1970-01-01 00:00:00 UTC.
// Uses Howard Hinnant's branch-free proleptic Gregorian days-from-civil formula.
static inline bool mtk_rtc_calendar_to_unix(const MtkRtcCalendar *cal, uint64_t *out_seconds) {
    if (!mtk_rtc_calendar_valid(cal) || out_seconds == nullptr) {
        return false;
    }
    if (cal->year < kMtkRtcUnixMinYear) {
        return false;
    }
    const int64_t y = static_cast<int64_t>(cal->year) - (cal->month <= 2u ? 1 : 0);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const uint64_t yoe = static_cast<uint64_t>(y - era * 400);
    const uint64_t m = cal->month;
    const uint64_t doy = (153u * (m > 2u ? m - 3u : m + 9u) + 2u) / 5u + cal->day - 1u;
    const uint64_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const int64_t days = era * 146097 + static_cast<int64_t>(doe) - 719468;
    if (days < 0) {
        return false;
    }
    *out_seconds = static_cast<uint64_t>(days) * 86400ULL
                 + static_cast<uint64_t>(cal->hour) * 3600ULL
                 + static_cast<uint64_t>(cal->minute) * 60ULL
                 + static_cast<uint64_t>(cal->second);
    return true;
}

// Convert Unix seconds (1970-01-01..2095-12-31) to civil date.
// Rejects timestamps beyond 2095-12-31 23:59:59 so TC_YEA never wraps modulo 128.
static inline bool mtk_rtc_unix_to_calendar(uint64_t seconds, MtkRtcCalendar *out) {
    if (out == nullptr || seconds > kMtkRtcMaxUnixSec) {
        return false;
    }
    const uint64_t days = seconds / 86400ULL;
    const uint32_t rem  = static_cast<uint32_t>(seconds % 86400ULL);
    const uint64_t z    = days + 719468ULL;
    const uint64_t era  = z / 146097ULL;
    const uint64_t doe  = z - era * 146097ULL;
    const uint64_t yoe  = (doe - doe / 1460ULL + doe / 36524ULL - doe / 146096ULL) / 365ULL;
    const uint64_t y0   = yoe + era * 400ULL;
    const uint64_t doy  = doe - (365ULL * yoe + yoe / 4ULL - yoe / 100ULL);
    const uint64_t mp   = (5ULL * doy + 2ULL) / 153ULL;
    const uint8_t  day  = static_cast<uint8_t>(doy - (153ULL * mp + 2ULL) / 5ULL + 1ULL);
    const uint8_t  mth  = static_cast<uint8_t>(mp < 10ULL ? mp + 3ULL : mp - 9ULL);
    const uint64_t year = y0 + (mth <= 2u ? 1ULL : 0ULL);

    if (year < kMtkRtcUnixMinYear || year > kMtkRtcMaxYear) {
        return false;
    }
    MtkRtcCalendar cal = {};
    cal.year   = static_cast<uint16_t>(year);
    cal.month  = mth;
    cal.day    = day;
    cal.hour   = static_cast<uint8_t>(rem / 3600u);
    cal.minute = static_cast<uint8_t>((rem % 3600u) / 60u);
    cal.second = static_cast<uint8_t>(rem % 60u);
    if (!mtk_rtc_calendar_valid(&cal)) {
        return false;
    }
    *out = cal;
    return true;
}

static inline bool mtk_rtc_regs_to_unix(const MtkRtcRawRegs *regs, uint64_t *out_seconds) {
    MtkRtcCalendar cal = {};
    if (!mtk_rtc_regs_to_calendar(regs, &cal)) {
        return false;
    }
    return mtk_rtc_calendar_to_unix(&cal, out_seconds);
}

static inline uint16_t mtk_rtc_unix_to_dow(uint64_t seconds) {
    // 1970-01-01 was Thursday (tm_wday=4). MT6358 TC_DOW is 1-based (1=Sun..7=Sat).
    const uint64_t days = seconds / 86400ULL;
    const uint32_t wday0 = static_cast<uint32_t>((days + 4ULL) % 7ULL);
    return static_cast<uint16_t>(wday0 + 1u);
}

static inline bool mtk_rtc_regs_to_unix_smart(const MtkRtcRawRegs *regs,
                                              uint64_t *out_seconds,
                                              MtkRtcCalendar *out_cal,
                                              bool *used_legacy_1900) {
    if (regs == nullptr || out_seconds == nullptr) {
        return false;
    }
    const uint16_t rawYea = static_cast<uint16_t>(regs->yea & kMtkRtcYeaMask);
    const bool legacy1900 = (rawYea >= kMtkRtcLegacy1900MinRawYea);
    MtkRtcCalendar cal = {};
    cal.year   = static_cast<uint16_t>(
        (legacy1900 ? kMtkRtcLegacy1900Base : kMtkRtcMinYear) + rawYea);
    cal.month  = static_cast<uint8_t>(regs->mth & kMtkRtcMthMask);
    cal.day    = static_cast<uint8_t>(regs->dom & kMtkRtcDomMask);
    cal.hour   = static_cast<uint8_t>(regs->hou & kMtkRtcHouMask);
    cal.minute = static_cast<uint8_t>(regs->min & kMtkRtcMinMask);
    cal.second = static_cast<uint8_t>(regs->sec & kMtkRtcSecMask);
    if (!mtk_rtc_calendar_to_unix(&cal, out_seconds)) {
        return false;
    }
    if (out_cal != nullptr) {
        *out_cal = cal;
    }
    if (used_legacy_1900 != nullptr) {
        *used_legacy_1900 = legacy1900;
    }
    return true;
}

static inline bool mtk_rtc_unix_to_regs(uint64_t seconds, MtkRtcRawRegs *out_regs) {
    MtkRtcCalendar cal = {};
    if (!mtk_rtc_unix_to_calendar(seconds, &cal)) {
        return false;
    }
    return mtk_rtc_calendar_to_regs(&cal, out_regs);
}

#endif  // CP_DAY11_MTK_RTC_MATH_H
