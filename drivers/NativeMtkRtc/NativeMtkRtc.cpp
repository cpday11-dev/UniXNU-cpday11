// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6358 PMIC) hardware Real-Time Clock driver.
//
// Hooks ArmDTPlatform::getGMTTimeOfDay() / setGMTTimeOfDay() via
// armdt_platform_clock_register(read, set). Registers from a lightweight
// static initializer (zero OSMetaClass / IOService dependencies, matching
// UniXNU-sheng/BoardClock.cpp) so the kernel reads real hardware wall time
// during bsd_init / IOKitInitializeTime before late board probes run.
//
// Boot arguments:
//   mtk-rtc=1        (default 1; set 0 to disable PMIC RTC hardware access)
//   mtk-rtc-write=1  (default 1; set 0 to keep RTC read-only)

#include "MtkRtcMath.h"
#include "MtkPwrap.h"

#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
void armdt_platform_clock_register(
    int (*read)(uint64_t *seconds),
    void (*set)(uint64_t seconds)) __attribute__((weak_import));

// Diagnostic telemetry:
// [0] flags (1=registered, 2=asked, 4=read_ok, 8=set_called, 0x10=set_ok, 0x20=no_pwrap)
// [1] read ok count                   [2] read error count
// [3] last read unix seconds (low32)  [4] set ok count
// [5] set error count                 [6] last set unix seconds (low32)
// [7] last WRTGR poll iterations
volatile uint32_t native_mtk_rtc_stats[8] = {};

void native_mtk_rtc_probe(void);
}

namespace {

enum : uint32_t {
    kFlagRegistered = 1u << 0,
    kFlagAsked      = 1u << 1,
    kFlagReadOk     = 1u << 2,
    kFlagSetCalled  = 1u << 3,
    kFlagSetOk      = 1u << 4,
    kFlagNoPwrap    = 1u << 5,
};

constexpr unsigned kReadRolloverAttempts = 3u;
constexpr unsigned kWrtgrPollRetries     = 500u;
constexpr unsigned kWrtgrPollDelayUs     = 200u;
constexpr unsigned kBusyWaitRetries      = 2000u;

volatile uint8_t gRtcBusy = 0u;

inline void setFlag(uint32_t bit) {
    __atomic_fetch_or(&native_mtk_rtc_stats[0], bit, __ATOMIC_RELAXED);
}

inline void bumpStat(unsigned idx) {
    __atomic_fetch_add(&native_mtk_rtc_stats[idx], 1u, __ATOMIC_RELAXED);
}

bool enterRtc() {
    for (unsigned i = 0u; i < kBusyWaitRetries; ++i) {
        if (!__atomic_test_and_set(&gRtcBusy, __ATOMIC_ACQUIRE)) {
            return true;
        }
        IODelay(10u);
    }
    return false;
}

void leaveRtc() {
    __atomic_clear(&gRtcBusy, __ATOMIC_RELEASE);
}

bool rtcEnabled() {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-rtc", &enabled, sizeof(enabled));
    return enabled != 0u;
}

bool rtcWriteEnabled() {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-rtc-write", &enabled, sizeof(enabled));
    return enabled != 0u;
}

// Double-read TC_SEC around TC_MIN..TC_YEA (matches EDK2 MT6358RtcLib.c:122-133)
// so a second/midnight rollover mid-read never produces a torn timestamp.
bool readRawRegs(MtkRtcRawRegs *out) {
    for (unsigned attempt = 0u; attempt < kReadRolloverAttempts; ++attempt) {
        uint16_t sec1 = 0u;
        uint16_t sec2 = 0u;
        MtkRtcRawRegs tmp = {};
        if (!mtk_pwrap_read16(kMtkRtcRegTcSec, &sec1) ||
            !mtk_pwrap_read16(kMtkRtcRegTcMin, &tmp.min) ||
            !mtk_pwrap_read16(kMtkRtcRegTcHou, &tmp.hou) ||
            !mtk_pwrap_read16(kMtkRtcRegTcDom, &tmp.dom) ||
            !mtk_pwrap_read16(kMtkRtcRegTcMth, &tmp.mth) ||
            !mtk_pwrap_read16(kMtkRtcRegTcYea, &tmp.yea) ||
            !mtk_pwrap_read16(kMtkRtcRegTcSec, &sec2)) {
            return false;
        }
        if ((sec1 & kMtkRtcSecMask) == (sec2 & kMtkRtcSecMask)) {
            tmp.sec = sec1;
            *out = tmp;
            return true;
        }
    }
    return false;
}

bool writeRawRegsAndTrigger(const MtkRtcRawRegs &regs) {
    if (!mtk_pwrap_write16(kMtkRtcRegTcSec, regs.sec) ||
        !mtk_pwrap_write16(kMtkRtcRegTcMin, regs.min) ||
        !mtk_pwrap_write16(kMtkRtcRegTcHou, regs.hou) ||
        !mtk_pwrap_write16(kMtkRtcRegTcDom, regs.dom) ||
        !mtk_pwrap_write16(kMtkRtcRegTcMth, regs.mth) ||
        !mtk_pwrap_write16(kMtkRtcRegTcYea, regs.yea) ||
        !mtk_pwrap_write16(kMtkRtcRegWrtgr, 1u)) {
        return false;
    }

    for (unsigned retry = 0u; retry < kWrtgrPollRetries; ++retry) {
        uint16_t bbpu = 0u;
        if (!mtk_pwrap_read16(kMtkRtcRegBbpu, &bbpu)) {
            native_mtk_rtc_stats[7] = retry + 1u;
            return false;
        }
        if ((bbpu & kMtkRtcBbpuCbusy) == 0u) {
            native_mtk_rtc_stats[7] = retry + 1u;
            return true;
        }
        IODelay(kWrtgrPollDelayUs);
    }
    native_mtk_rtc_stats[7] = kWrtgrPollRetries;
    return false;
}

// ArmDTPlatform callback: returns 0 with *seconds set on success, nonzero on failure
// (ArmDTPlatform then falls back cleanly to its kernel build-date floor).
int clockRead(uint64_t *seconds) {
    setFlag(kFlagAsked);
    if (seconds == nullptr || !rtcEnabled()) {
        return 1;
    }
    if (!mtk_pwrap_available()) {
        setFlag(kFlagNoPwrap);
        bumpStat(2u);
        return 1;
    }
    if (!enterRtc()) {
        bumpStat(2u);
        return 1;
    }

    MtkRtcRawRegs regs = {};
    uint64_t unixSec = 0ULL;
    const bool ok = readRawRegs(&regs) && mtk_rtc_regs_to_unix(&regs, &unixSec);
    leaveRtc();

    if (!ok) {
        bumpStat(2u);
        return 1;
    }

    *seconds = unixSec;
    native_mtk_rtc_stats[3] = static_cast<uint32_t>(unixSec);
    setFlag(kFlagReadOk);
    bumpStat(1u);
    return 0;
}

// ArmDTPlatform callback: persists system wall-clock updates to MT6358 RTC.
void clockSet(uint64_t seconds) {
    setFlag(kFlagSetCalled);
    if (!rtcEnabled() || !rtcWriteEnabled()) {
        return;
    }
    if (!mtk_pwrap_available()) {
        setFlag(kFlagNoPwrap);
        bumpStat(5u);
        return;
    }

    MtkRtcRawRegs regs = {};
    if (!mtk_rtc_unix_to_regs(seconds, &regs)) {
        bumpStat(5u);
        return;
    }
    if (!enterRtc()) {
        bumpStat(5u);
        return;
    }

    const bool ok = writeRawRegsAndTrigger(regs);
    leaveRtc();

    if (ok) {
        native_mtk_rtc_stats[6] = static_cast<uint32_t>(seconds);
        setFlag(kFlagSetOk);
        bumpStat(4u);
    } else {
        bumpStat(5u);
    }
}

void registerClock() {
    if ((__atomic_load_n(&native_mtk_rtc_stats[0], __ATOMIC_ACQUIRE) & kFlagRegistered) != 0u) {
        return;
    }
    if (&armdt_platform_clock_register == nullptr) {
        return;
    }
    armdt_platform_clock_register(clockRead, clockSet);
    setFlag(kFlagRegistered);
}

// Lightweight early initializer (no OSMetaClass/IOService) so the RTC hook is
// installed before ArmDTPlatform::getGMTTimeOfDay() runs in IOKitInitializeTime.
struct MtkRtcEarlyRegistration {
    MtkRtcEarlyRegistration() { registerClock(); }
} gMtkRtcEarlyRegistration;

}  // namespace

extern "C" void native_mtk_rtc_probe(void) {
    registerClock();
}
