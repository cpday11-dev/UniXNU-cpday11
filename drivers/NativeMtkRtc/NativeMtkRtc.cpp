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
    kFlagLegacy1900 = 1u << 6,
    kFlagProtUnlock = 1u << 7,
    kFlagPowerLost  = 1u << 8,
};

constexpr unsigned kReadRolloverAttempts = 8u;
constexpr unsigned kWrtgrPollRetries     = 500u;
constexpr unsigned kWrtgrPollDelayUs     = 200u;
constexpr unsigned kBusyWaitRetries      = 2000u;

volatile uint8_t gRtcBusy = 0u;
volatile uint8_t gBootReadLogged = 0u;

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

bool waitCbusyClear(uint32_t *outIters) {
    for (unsigned retry = 0u; retry < kWrtgrPollRetries; ++retry) {
        uint16_t bbpu = 0u;
        if (!mtk_pwrap_read16(kMtkRtcRegBbpu, &bbpu)) {
            if (outIters != nullptr) {
                *outIters = retry + 1u;
            }
            return false;
        }
        if ((bbpu & kMtkRtcBbpuCbusy) == 0u) {
            if (outIters != nullptr) {
                *outIters = retry + 1u;
            }
            return true;
        }
        IODelay(kWrtgrPollDelayUs);
    }
    if (outIters != nullptr) {
        *outIters = kWrtgrPollRetries;
    }
    return false;
}

bool triggerAndWait() {
    if (!mtk_pwrap_write16(kMtkRtcRegWrtgr, 1u)) {
        return false;
    }
    uint32_t iters = 0u;
    const bool ok = waitCbusyClear(&iters);
    native_mtk_rtc_stats[7] = iters;
    return ok;
}

bool ensureWriteUnlocked() {
    uint16_t prot = 0u;
    if (!mtk_pwrap_read16(kMtkRtcRegProt, &prot)) {
        return false;
    }
    if (prot == kMtkRtcProtUnlock2) {
        return true;
    }
    // MT6358/MT6366 write-interface unlock: 0x9136 -> WRTGR, then 0x586A -> WRTGR.
    if (!mtk_pwrap_write16(kMtkRtcRegProt, kMtkRtcProtUnlock1) || !triggerAndWait() ||
        !mtk_pwrap_write16(kMtkRtcRegProt, kMtkRtcProtUnlock2) || !triggerAndWait()) {
        return false;
    }
    setFlag(kFlagProtUnlock);
    return true;
}

// Double-read TC_SEC around TC_MIN..TC_YEA (matching stock rtc-mt6397.ko and
// EDK2 MT6358RtcLib.c) after waiting for any pending CBUSY commit to finish.
bool readRawRegs(MtkRtcRawRegs *out) {
    if (!waitCbusyClear(nullptr)) {
        return false;
    }
    for (unsigned attempt = 0u; attempt < kReadRolloverAttempts; ++attempt) {
        uint16_t sec1 = 0u;
        uint16_t sec2 = 0u;
        MtkRtcRawRegs tmp;
        tmp.sec = 0u;
        tmp.min = 0u;
        tmp.hou = 0u;
        tmp.dom = 0u;
        tmp.mth = 0u;
        tmp.yea = 0u;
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

bool writeRawRegsAndTrigger(const MtkRtcRawRegs &regs, uint16_t dow, uint64_t targetUnix) {
    if (!waitCbusyClear(nullptr) || !ensureWriteUnlocked()) {
        return false;
    }
    if (!mtk_pwrap_write16(kMtkRtcRegTcSec, regs.sec) ||
        !mtk_pwrap_write16(kMtkRtcRegTcMin, regs.min) ||
        !mtk_pwrap_write16(kMtkRtcRegTcHou, regs.hou) ||
        !mtk_pwrap_write16(kMtkRtcRegTcDom, regs.dom) ||
        !mtk_pwrap_write16(kMtkRtcRegTcDow, static_cast<uint16_t>(dow & kMtkRtcDowMask)) ||
        !mtk_pwrap_write16(kMtkRtcRegTcMth, regs.mth) ||
        !mtk_pwrap_write16(kMtkRtcRegTcYea, regs.yea)) {
        return false;
    }
    if (!triggerAndWait()) {
        return false;
    }

    // Verify commit in the 32 kHz RTC domain (allow 0..5 s tick across midnight/year boundaries).
    MtkRtcRawRegs verify;
    verify.sec = 0u;
    verify.min = 0u;
    verify.hou = 0u;
    verify.dom = 0u;
    verify.mth = 0u;
    verify.yea = 0u;
    uint64_t verifyUnix = 0ULL;
    if (!readRawRegs(&verify) || !mtk_rtc_regs_to_unix(&verify, &verifyUnix)) {
        return false;
    }
    return (verifyUnix >= targetUnix) && ((verifyUnix - targetUnix) <= 5ULL);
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
        if (!__atomic_test_and_set(&gBootReadLogged, __ATOMIC_ACQ_REL)) {
            IOLog("NativeMtkRtc: pwrap unavailable (QEMU/non-MT6789), using platform clock floor\n");
        }
        return 1;
    }
    if (!enterRtc()) {
        bumpStat(2u);
        return 1;
    }

    uint16_t bbpu = 0u;
    uint16_t pk1 = 0u;
    uint16_t pk2 = 0u;
    uint16_t prot = 0u;
    (void)mtk_pwrap_read16(kMtkRtcRegBbpu, &bbpu);
    (void)mtk_pwrap_read16(kMtkRtcRegPowerkey1, &pk1);
    (void)mtk_pwrap_read16(kMtkRtcRegPowerkey2, &pk2);
    (void)mtk_pwrap_read16(kMtkRtcRegProt, &prot);

    MtkRtcRawRegs regs;
    regs.sec = 0u;
    regs.min = 0u;
    regs.hou = 0u;
    regs.dom = 0u;
    regs.mth = 0u;
    regs.yea = 0u;
    const bool readOk = readRawRegs(&regs);
    leaveRtc();

    const bool powerLost = (pk1 != kMtkRtcPowerkey1Val || pk2 != kMtkRtcPowerkey2Val);
    if (powerLost) {
        setFlag(kFlagPowerLost);
    }

    MtkRtcCalendar cal;
    cal.year = 0u;
    cal.month = 0u;
    cal.day = 0u;
    cal.hour = 0u;
    cal.minute = 0u;
    cal.second = 0u;
    uint64_t unixSec = 0ULL;
    bool legacy1900 = false;
    const bool ok = readOk && mtk_rtc_regs_to_unix_smart(&regs, &unixSec, &cal, &legacy1900);
    if (legacy1900) {
        setFlag(kFlagLegacy1900);
    }

    if (!__atomic_test_and_set(&gBootReadLogged, __ATOMIC_ACQ_REL)) {
        if (ok) {
            IOLog("NativeMtkRtc: %04u-%02u-%02u %02u:%02u:%02uZ unix=%llu (raw_yea=%u epoch=%s bbpu=0x%x pk=0x%x/0x%x prot=0x%x)\n",
                  static_cast<unsigned>(cal.year), static_cast<unsigned>(cal.month),
                  static_cast<unsigned>(cal.day), static_cast<unsigned>(cal.hour),
                  static_cast<unsigned>(cal.minute), static_cast<unsigned>(cal.second),
                  static_cast<unsigned long long>(unixSec),
                  static_cast<unsigned>(regs.yea & kMtkRtcYeaMask),
                  legacy1900 ? "1900-compat" : "1968",
                  static_cast<unsigned>(bbpu), static_cast<unsigned>(pk1),
                  static_cast<unsigned>(pk2), static_cast<unsigned>(prot));
        } else {
            IOLog("NativeMtkRtc: read failed (readOk=%d raw=%u/%u/%u %u:%u:%u bbpu=0x%x pk=0x%x/0x%x prot=0x%x)\n",
                  readOk ? 1 : 0,
                  static_cast<unsigned>(regs.yea & kMtkRtcYeaMask),
                  static_cast<unsigned>(regs.mth & kMtkRtcMthMask),
                  static_cast<unsigned>(regs.dom & kMtkRtcDomMask),
                  static_cast<unsigned>(regs.hou & kMtkRtcHouMask),
                  static_cast<unsigned>(regs.min & kMtkRtcMinMask),
                  static_cast<unsigned>(regs.sec & kMtkRtcSecMask),
                  static_cast<unsigned>(bbpu), static_cast<unsigned>(pk1),
                  static_cast<unsigned>(pk2), static_cast<unsigned>(prot));
        }
    }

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

    MtkRtcRawRegs regs;
    regs.sec = 0u;
    regs.min = 0u;
    regs.hou = 0u;
    regs.dom = 0u;
    regs.mth = 0u;
    regs.yea = 0u;
    if (!mtk_rtc_unix_to_regs(seconds, &regs)) {
        bumpStat(5u);
        return;
    }
    const uint16_t dow = mtk_rtc_unix_to_dow(seconds);
    if (!enterRtc()) {
        bumpStat(5u);
        return;
    }

    const bool ok = writeRawRegsAndTrigger(regs, dow, seconds);
    leaveRtc();

    if (ok) {
        native_mtk_rtc_stats[6] = static_cast<uint32_t>(seconds);
        setFlag(kFlagSetOk);
        bumpStat(4u);
        IOLog("NativeMtkRtc: set unix=%llu (yea=%u mth=%u dom=%u dow=%u %02u:%02u:%02uZ iters=%u)\n",
              static_cast<unsigned long long>(seconds),
              static_cast<unsigned>(regs.yea), static_cast<unsigned>(regs.mth),
              static_cast<unsigned>(regs.dom), static_cast<unsigned>(dow),
              static_cast<unsigned>(regs.hou), static_cast<unsigned>(regs.min),
              static_cast<unsigned>(regs.sec),
              static_cast<unsigned>(native_mtk_rtc_stats[7]));
    } else {
        bumpStat(5u);
        IOLog("NativeMtkRtc: set unix=%llu FAILED (iters=%u)\n",
              static_cast<unsigned long long>(seconds),
              static_cast<unsigned>(native_mtk_rtc_stats[7]));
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
