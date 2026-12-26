// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789 disp_pwm0@1100E000) Display Backlight driver.
//
// Exposes BOTH iPadOS 17.7.11 (21H461) brightness control paths:
//   1. CoreBrightness / Control Center slider via AppleARMBacklight
//      impersonation (320-slot cloned vtable slot 7 -> AppleARMBacklight
//      OSMetaClass; strict int-236 guard: backlight-control=true is ONLY set
//      when impersonation succeeds; non-blocking setProperties() -> workloop
//      timer per int-277; supports {brightness, FadePeriod} and brightness-nits).
//   2. Strong GopFramebuffer / NativeLegacyDisplay hooks overriding the weak
//      defaults in LegacyDisplayProbe:
//        - IOReturn sheng_backlight_set_level(int32_t level_q16)
//        - void sheng_display_standby_notify(bool off)
//
// Compiled with __DATA,__mod_init_func stripped and registered after prelinked
// AppleARMPlatform loads by NativeMtkBacklightInit.cpp via
// OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...).

#include "MtkBacklightMath.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
// Diagnostic telemetry:
// [0] stage (1=mapped, 2=hw_ready, 3=published, 4=published_as_AppleARMBacklight, <0=fail)
// [1] setProperties brightness requests
// [2] last effective logical level written (0..2047)
// [3] probed DISP_PWM period (0..4095)
// [4] probed initial HIGH_WIDTH
// [5] probed initial logical level (0..2047)
// [6] last HIGH_WIDTH written to CON_1
// [7] total hardware PWM register updates
// [8] sheng_backlight_set_level calls
// [9] sheng_display_standby_notify calls
// [10] current display standby state (0=on, 1=off)
// [11] hw present flag (1=real disp_pwm0, 0=QEMU/absent)
// [12] fade timer steps executed
// [13] request timer runs
// [14] last requested level
// [15] last requested fade ms
volatile int32_t native_mtk_backlight_stats[16] = {};

IOReturn sheng_backlight_set_level(int32_t level_q16);
void sheng_display_standby_notify(bool off);
bool native_mtk_backlight_start(IOService *provider);
}

class NativeMtkBacklight;

namespace {

constexpr uint32_t kFadeStepMs     = 16u;
constexpr uint32_t kMaxFadeMs      = 5000u;
constexpr unsigned kVtableSlots    = 320u;
constexpr unsigned kGetMetaSlot    = 7u;

struct MmioWindow {
    IOMemoryMap *map;
    volatile uint32_t *va;
};

// Singleton hardware state (trivially zero-initialized: 0 extra static ctors).
IOSimpleLock *gPwmLock             = nullptr;
MmioWindow gPwm                    = {};
uint32_t gPwmPeriod                = kDispPwmDefaultPeriod;
volatile uint32_t gHwReady         = 0u;
volatile uint32_t gHwPresent       = 0u;

volatile uint32_t gDisplayOff      = 0u;
volatile uint32_t gLogicalLevel    = kMtkBlMaxLevel / 2u;
// Packed async brightness request: bit 63=pending | [31:16]=goal | [15:0]=fadeMs.
volatile uint64_t gPendingRequest  = 0ULL;

NativeMtkBacklight *volatile gInstance      = nullptr;
IOTimerEventSource *volatile gRequestTimer  = nullptr;
IOTimerEventSource *volatile gStandbyTimer  = nullptr;

const OSMetaClass *gAppleBacklightMeta      = nullptr;
#if __has_feature(ptrauth_calls)
volatile bool gImpersonating                = false;
#else
alignas(16) uintptr_t gClonedVtable[kVtableSlots] = {};
#endif

inline uint32_t rd32(volatile uint32_t *base, uint32_t offset) {
    const uint32_t val = base[offset / 4u];
    __asm__ volatile("dsb ld" ::: "memory");
    return val;
}

inline void wr32(volatile uint32_t *base, uint32_t offset, uint32_t val) {
    __asm__ volatile("dsb st" ::: "memory");
    base[offset / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

inline void bumpStat(unsigned idx) {
    __atomic_fetch_add(&native_mtk_backlight_stats[idx], 1, __ATOMIC_RELAXED);
}

inline uint64_t nowTicks() {
    return mach_absolute_time();
}

// Writes MT6789 disp_pwm0 (+0x80 |= 0x3, RMW +0x1C, +0x00 EN) under IOSimpleLock.
// Safe from workloop, setProperties, or GopFramebuffer standby callbacks.
void applyHardwareLevel(uint32_t logicalLevel) {
    const bool off = __atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u;
    const uint32_t effective = mtk_backlight_effective_level(logicalLevel, off);
    const uint32_t period = gPwmPeriod;
    const uint32_t hw = mtk_backlight_level_to_hw(effective, period);

    native_mtk_backlight_stats[2] = static_cast<int32_t>(effective);
    native_mtk_backlight_stats[6] = static_cast<int32_t>(hw);

    if (__atomic_load_n(&gHwReady, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&gHwPresent, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }

    volatile uint32_t *base = gPwm.va;
    IOSimpleLock *lock = gPwmLock;
    if (base == nullptr || lock == nullptr) {
        return;
    }

    const IOInterruptState istate = IOSimpleLockLockDisableInterrupt(lock);
    // MT6789 disp_pwm has_commit == false: set BLS_DEBUG[1:0] = 0x3 so CON_1
    // immediately latches into the working shadow register (+0x2C).
    const uint32_t dbg = rd32(base, kDispPwmBlsDebug);
    wr32(base, kDispPwmBlsDebug, dbg | kDispPwmBlsDebugLatch);

    const uint32_t oldCon1 = rd32(base, kDispPwmCon1);
    const uint32_t newCon1 = mtk_backlight_compose_con1(oldCon1, period, hw);
    wr32(base, kDispPwmCon1, newCon1);

    const uint32_t oldEn = rd32(base, kDispPwmEn);
    const uint32_t newEn = (hw > 0u) ? (oldEn | kDispPwmEnBit) : (oldEn & ~kDispPwmEnBit);
    wr32(base, kDispPwmEn, newEn);
    IOSimpleLockUnlockEnableInterrupt(lock, istate);

    bumpStat(7u);
}

bool initHardware(uint32_t *outInitialLevel) {
    IOSimpleLock *lock = IOSimpleLockAlloc();
    if (lock == nullptr) {
        native_mtk_backlight_stats[0] = -1;
        return false;
    }
    IODeviceMemory *mem = IODeviceMemory::withRange(kDispPwmPhysBase, kDispPwmMmioSize);
    IOMemoryMap *map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem != nullptr) {
        mem->release();
    }
    if (map == nullptr) {
        IOSimpleLockFree(lock);
        native_mtk_backlight_stats[0] = -1;
        return false;
    }
    volatile uint32_t *va = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    if (va == nullptr) {
        map->release();
        IOSimpleLockFree(lock);
        native_mtk_backlight_stats[0] = -1;
        return false;
    }

    gPwmLock = lock;
    gPwm.map = map;
    gPwm.va = va;
    native_mtk_backlight_stats[0] = 1;

    const uint32_t en = rd32(va, kDispPwmEn);
    const uint32_t con0 = rd32(va, kDispPwmCon0);
    const uint32_t con1 = rd32(va, kDispPwmCon1);

    // Clean QEMU / absent-MMIO detection (0xFFFFFFFF bus abort pattern).
    if (en == 0xFFFFFFFFu && con1 == 0xFFFFFFFFu) {
        gPwmPeriod = kDispPwmDefaultPeriod;
        __atomic_store_n(&gHwPresent, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gHwReady, 1u, __ATOMIC_RELEASE);
        native_mtk_backlight_stats[11] = 0;
        native_mtk_backlight_stats[3] = static_cast<int32_t>(gPwmPeriod);
        native_mtk_backlight_stats[4] = 0;
        *outInitialLevel = kMtkBlMaxLevel / 2u;
        native_mtk_backlight_stats[5] = static_cast<int32_t>(*outInitialLevel);
        native_mtk_backlight_stats[0] = 2;
        return true;
    }

    uint32_t period = con1 & kDispPwmPeriodMask;
    uint32_t initialLevel = kMtkBlMaxLevel / 2u;
    uint32_t initialHw = 0u;

    if (period == 0u) {
        // Firmware did not program PERIOD: configure 50 kHz @ 26 MHz (CLKDIV=0, PERIOD=519).
        const uint32_t cleanCon0 = con0 & ~kDispPwmClkDivMask;
        wr32(va, kDispPwmCon0, cleanCon0);
        period = kDispPwmDefaultPeriod;
        initialHw = mtk_backlight_level_to_hw(initialLevel, period);
        const uint32_t dbg = rd32(va, kDispPwmBlsDebug);
        wr32(va, kDispPwmBlsDebug, dbg | kDispPwmBlsDebugLatch);
        wr32(va, kDispPwmCon1, mtk_backlight_compose_con1(con1, period, initialHw));
        wr32(va, kDispPwmEn, (en & ~kDispPwmEnBit) | kDispPwmEnBit);
    } else {
        initialHw = (con1 >> kDispPwmHighShift) & kDispPwmHighRawMask;
        if (initialHw > period + 1u) {
            initialHw = period + 1u;
        }
        if ((en & kDispPwmEnBit) != 0u && initialHw > 0u) {
            initialLevel = mtk_backlight_hw_to_level(initialHw, period);
        }
    }

    gPwmPeriod = period;
    __atomic_store_n(&gHwPresent, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHwReady, 1u, __ATOMIC_RELEASE);
    native_mtk_backlight_stats[11] = 1;
    native_mtk_backlight_stats[3] = static_cast<int32_t>(period);
    native_mtk_backlight_stats[4] = static_cast<int32_t>(initialHw);
    native_mtk_backlight_stats[5] = static_cast<int32_t>(initialLevel);
    native_mtk_backlight_stats[2] = static_cast<int32_t>(initialLevel);
    native_mtk_backlight_stats[6] = static_cast<int32_t>(initialHw);
    native_mtk_backlight_stats[0] = 2;
    *outInitialLevel = initialLevel;
    return true;
}

}  // namespace

class NativeMtkBacklight : public IOService {
    OSDeclareDefaultStructors(NativeMtkBacklight)

    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *fadeTimer = nullptr;
    IOTimerEventSource *requestTimer = nullptr;
    IOTimerEventSource *standbyTimer = nullptr;

    uint32_t currentLevel = kMtkBlMaxLevel / 2u;
    uint32_t fadeFrom = kMtkBlMaxLevel / 2u;
    uint32_t fadeTo = kMtkBlMaxLevel / 2u;
    uint64_t fadeStart = 0ULL;
    uint64_t fadeDuration = 0ULL;

    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) {
        return gAppleBacklightMeta;
    }

    // Impersonate AppleARMBacklight via slot-7 getMetaClass override so
    // CoreBrightness (CBDisplayContaineriOS::findBacklight) recognizes this
    // service as the built-in display backlight and starts libEDR.
    // Note: after impersonate(), OSDynamicCast(NativeMtkBacklight, ...) fails
    // because getMetaClass() answers AppleARMBacklight; all timer callbacks
    // therefore use static_cast<NativeMtkBacklight *>(owner).
    bool impersonate() {
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
        gAppleBacklightMeta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (gAppleBacklightMeta == nullptr) {
            return false;
        }
#if __has_feature(ptrauth_calls)
        __atomic_store_n(&gImpersonating, true, __ATOMIC_RELEASE);
        return true;
#else
        memcpy(gClonedVtable, *reinterpret_cast<uintptr_t **>(this),
               kVtableSlots * sizeof(uintptr_t));
        gClonedVtable[kGetMetaSlot] = reinterpret_cast<uintptr_t>(&appleMetaClass);
        __asm__ volatile("dmb ish" ::: "memory");
        *reinterpret_cast<uintptr_t **>(this) = gClonedVtable;
        return true;
#endif
    }

    void publishLevel(uint32_t value) {
        OSDictionary *brightness = OSDictionary::withCapacity(3u);
        OSDictionary *milliNits = OSDictionary::withCapacity(3u);
        OSDictionary *parameters = OSDictionary::withCapacity(2u);
        OSNumber *min = OSNumber::withNumber(0ULL, 32u);
        OSNumber *max = OSNumber::withNumber(kMtkBlMaxLevel, 32u);
        OSNumber *cur = OSNumber::withNumber(value, 32u);
        OSNumber *minMilli = OSNumber::withNumber(kMtkBlMinNits * 1000ULL, 32u);
        OSNumber *maxMilli = OSNumber::withNumber(kMtkBlMaxNits * 1000ULL, 32u);
        OSNumber *curMilli = OSNumber::withNumber(mtk_backlight_milli_nits_for_level(value), 32u);

        if (brightness && milliNits && parameters && min && max && cur &&
            minMilli && maxMilli && curMilli) {
            brightness->setObject("min", min);
            brightness->setObject("max", max);
            brightness->setObject("value", cur);
            milliNits->setObject("min", minMilli);
            milliNits->setObject("max", maxMilli);
            milliNits->setObject("value", curMilli);
            parameters->setObject("brightness", brightness);
            parameters->setObject("BrightnessMilliNits", milliNits);
            setProperty("IODisplayParameters", parameters);
        }

        OSSafeReleaseNULL(min);
        OSSafeReleaseNULL(max);
        OSSafeReleaseNULL(cur);
        OSSafeReleaseNULL(minMilli);
        OSSafeReleaseNULL(maxMilli);
        OSSafeReleaseNULL(curMilli);
        OSSafeReleaseNULL(brightness);
        OSSafeReleaseNULL(milliNits);
        OSSafeReleaseNULL(parameters);
    }

    void publishCalibration() {
        const int32_t table[3] = {
            static_cast<int32_t>(kMtkBlMinNits << 16),
            static_cast<int32_t>(kMtkBlMidNits << 16),
            static_cast<int32_t>(kMtkBlMaxNits << 16),
        };
        if (OSData *marketing = OSData::withBytes(table, sizeof(table))) {
            setProperty("backlight-marketing-table", marketing);
            marketing->release();
        }
        // CoreBrightness reads LmaxProduct as 4-byte 16.16 OSData, while
        // LminProduct and LmidProduct are plain 32-bit OSNumbers.
        if (OSData *lmax = OSData::withBytes(&table[2], sizeof(table[2]))) {
            setProperty("LmaxProduct", lmax);
            lmax->release();
        }
        if (OSNumber *lmin = OSNumber::withNumber(kMtkBlMinNits, 32u)) {
            setProperty("LminProduct", lmin);
            lmin->release();
        }
        if (OSNumber *lmid = OSNumber::withNumber(kMtkBlMidNits, 32u)) {
            setProperty("LmidProduct", lmid);
            lmid->release();
        }

        // iOS 16 / iPadOS 17 (21H461) CoreBrightness unconditionally passes every
        // calibration key into CFNumberGetValue() once a service conforms to
        // AppleARMBacklight (ruan rbu169p: omitting the current keys causes
        // backboardd SIGSEGV crash-loop right after IOMFB s_map_display_type!).
        // Publish all 10 keys matching stock 21H461 AppleARMBacklight::exportCalibration().
        OSDictionary *cal = OSDictionary::withCapacity(10u);
        if (cal == nullptr) {
            return;
        }
        static const char *const kZeroKeys[4] = {
            "current-for-max-backlight",
            "current-for-mid-backlight",
            "hardware-max-current-limit",
            "milliAmps2NitsScaleFactor",
        };
        for (const char *key : kZeroKeys) {
            if (OSNumber *zero = OSNumber::withNumber(0ULL, 32u)) {
                cal->setObject(key, zero);
                zero->release();
            }
        }
        const struct {
            const char *key;
            uint32_t val;
        } fields[6] = {
            {"lMinProduct", kMtkBlMinNits << 16},
            {"lMidProduct", kMtkBlMidNits << 16},
            {"lMaxProduct", kMtkBlMaxNits << 16},
            {"lMinPanel",   kMtkBlMinNits << 16},
            {"lMidPanel",   kMtkBlMidNits << 16},
            {"lMaxPanel",   kMtkBlMaxNits << 16},
        };
        for (const auto &f : fields) {
            if (OSNumber *num = OSNumber::withNumber(f.val, 32u)) {
                cal->setObject(f.key, num);
                num->release();
            }
        }
        setProperty("backlight-calibration-parameters", cal);
        cal->release();
    }

    void beginFade(uint32_t goal, uint32_t fadeMs) {
        fadeTimer->cancelTimeout();
        fadeFrom = currentLevel;
        fadeTo = goal > kMtkBlMaxLevel ? kMtkBlMaxLevel : goal;
        fadeStart = nowTicks();
        fadeDuration = 0ULL;
        if (fadeMs > 0u) {
            nanoseconds_to_absolutetime(static_cast<uint64_t>(fadeMs) * NSEC_PER_MSEC,
                                        &fadeDuration);
        }
        fadeStep(this, fadeTimer);
    }

    static void fadeStep(OSObject *owner, IOTimerEventSource *sender) {
        NativeMtkBacklight *self = static_cast<NativeMtkBacklight *>(owner);
        if (self == nullptr) {
            return;
        }
        bumpStat(12u);
        const uint64_t elapsed = nowTicks() - self->fadeStart;
        uint32_t next = self->fadeTo;
        if (self->fadeDuration > 0ULL && elapsed < self->fadeDuration) {
            const int64_t delta =
                static_cast<int64_t>(self->fadeTo) - static_cast<int64_t>(self->fadeFrom);
            const int64_t step = static_cast<int64_t>(self->fadeFrom) +
                                 (delta * static_cast<int64_t>(elapsed)) /
                                     static_cast<int64_t>(self->fadeDuration);
            next = step < 0 ? 0u : (step > static_cast<int64_t>(kMtkBlMaxLevel)
                                        ? kMtkBlMaxLevel
                                        : static_cast<uint32_t>(step));
        }
        self->currentLevel = next;
        __atomic_store_n(&gLogicalLevel, next, __ATOMIC_RELEASE);
        applyHardwareLevel(next);
        if (next != self->fadeTo && sender != nullptr) {
            sender->setTimeoutMS(kFadeStepMs);
        }
    }

    static void requestFired(OSObject *owner, IOTimerEventSource *) {
        NativeMtkBacklight *self = static_cast<NativeMtkBacklight *>(owner);
        if (self == nullptr) {
            return;
        }
        bumpStat(13u);
        const uint64_t req = __atomic_exchange_n(&gPendingRequest, 0ULL, __ATOMIC_ACQUIRE);
        if ((req >> 63) != 0ULL) {
            const uint32_t goal = static_cast<uint32_t>((req >> 16) & 0xFFFFu);
            const uint32_t fadeMs = static_cast<uint32_t>(req & 0xFFFFu);
            self->beginFade(goal, fadeMs);
        }
    }

    static void standbyFired(OSObject *owner, IOTimerEventSource *) {
        NativeMtkBacklight *self = static_cast<NativeMtkBacklight *>(owner);
        if (self == nullptr) {
            return;
        }
        if (__atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u) {
            self->fadeTimer->cancelTimeout();
        }
        const uint32_t lvl = __atomic_load_n(&gLogicalLevel, __ATOMIC_ACQUIRE);
        self->currentLevel = lvl;
        applyHardwareLevel(lvl);
    }

public:
    bool startBacklight(uint32_t initialLevel) {
        loop = IOWorkLoop::workLoop();
        fadeTimer = IOTimerEventSource::timerEventSource(this, &NativeMtkBacklight::fadeStep);
        requestTimer =
            IOTimerEventSource::timerEventSource(this, &NativeMtkBacklight::requestFired);
        standbyTimer =
            IOTimerEventSource::timerEventSource(this, &NativeMtkBacklight::standbyFired);
        if (!loop || !fadeTimer || !requestTimer || !standbyTimer) {
            OSSafeReleaseNULL(standbyTimer);
            OSSafeReleaseNULL(requestTimer);
            OSSafeReleaseNULL(fadeTimer);
            OSSafeReleaseNULL(loop);
            return false;
        }
        if (loop->addEventSource(fadeTimer) != kIOReturnSuccess ||
            loop->addEventSource(requestTimer) != kIOReturnSuccess ||
            loop->addEventSource(standbyTimer) != kIOReturnSuccess) {
            loop->removeEventSource(standbyTimer);
            loop->removeEventSource(requestTimer);
            loop->removeEventSource(fadeTimer);
            OSSafeReleaseNULL(standbyTimer);
            OSSafeReleaseNULL(requestTimer);
            OSSafeReleaseNULL(fadeTimer);
            OSSafeReleaseNULL(loop);
            return false;
        }

        currentLevel = initialLevel > kMtkBlMaxLevel ? kMtkBlMaxLevel : initialLevel;
        fadeFrom = currentLevel;
        fadeTo = currentLevel;
        __atomic_store_n(&gLogicalLevel, currentLevel, __ATOMIC_RELEASE);

        __atomic_store_n(&gRequestTimer, requestTimer, __ATOMIC_RELEASE);
        __atomic_store_n(&gStandbyTimer, standbyTimer, __ATOMIC_RELEASE);
        __atomic_store_n(&gInstance, this, __ATOMIC_RELEASE);

        // STRICT int-236 guard: ONLY publish backlight-control=true when
        // AppleARMBacklight impersonation succeeds and backlight-control != 0.
        uint32_t control = 1u;
        PE_parse_boot_argn("backlight-control", &control, sizeof(control));
        const bool impersonated = (control != 0u) && impersonate();
        if (impersonated) {
            setProperty("NativeSandboxGrantProcess", "backboardd,WindowServer,corebrightnessd");
            setProperty("backlight-control", true);
            const uint8_t force = 1u;
            if (OSData *data = OSData::withBytes(&force, sizeof(force))) {
                setProperty("force-brightness-control", data);
                data->release();
            }
        }

        publishCalibration();
        publishLevel(currentLevel);
        registerService();
        native_mtk_backlight_stats[0] = impersonated ? 4 : 3;

        // Honor any standby notification that arrived before late probe.
        if (__atomic_load_n(&gDisplayOff, __ATOMIC_ACQUIRE) != 0u) {
            applyHardwareLevel(currentLevel);
        }
        return true;
    }

    // Never call workLoop->runAction here (int-277 deadlock with backboardd):
    // store latest goal atomically and kick the 1 us requestTimer instead.
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
        if (dict == nullptr) {
            return kIOReturnBadArgument;
        }

        uint32_t goal = 0u;
        uint32_t fadeMs = 0u;
        if (OSNumber *nits = OSDynamicCast(OSNumber, dict->getObject("brightness-nits"))) {
            const int32_t requestedNits = static_cast<int32_t>(nits->unsigned32BitValue());
            goal = mtk_backlight_level_from_nits_q16(requestedNits);
        } else if (OSNumber *brightness = OSDynamicCast(OSNumber, dict->getObject("brightness"))) {
            OSNumber *fadePeriod = OSDynamicCast(OSNumber, dict->getObject("FadePeriod"));
            const int32_t requested = static_cast<int32_t>(brightness->unsigned32BitValue());
            goal = requested < 0 ? 0u
                                 : (static_cast<uint32_t>(requested) > kMtkBlMaxLevel
                                        ? kMtkBlMaxLevel
                                        : static_cast<uint32_t>(requested));
            if (fadePeriod != nullptr) {
                const uint64_t ms =
                    (static_cast<uint64_t>(fadePeriod->unsigned32BitValue()) * 1000ULL) >> 16;
                fadeMs = ms > kMaxFadeMs ? kMaxFadeMs : static_cast<uint32_t>(ms);
            }
        } else {
            return kIOReturnSuccess;
        }

        bumpStat(1u);
        native_mtk_backlight_stats[14] = static_cast<int32_t>(goal);
        native_mtk_backlight_stats[15] = static_cast<int32_t>(fadeMs);

        const uint64_t packed =
            (1ULL << 63) | (static_cast<uint64_t>(goal) << 16) | static_cast<uint64_t>(fadeMs);
        __atomic_store_n(&gPendingRequest, packed, __ATOMIC_RELEASE);
        if (requestTimer != nullptr) {
            requestTimer->setTimeoutUS(1u);
        } else {
            __atomic_store_n(&gLogicalLevel, goal, __ATOMIC_RELEASE);
            applyHardwareLevel(goal);
        }
        publishLevel(goal);
        return kIOReturnSuccess;
    }

    void syncPublishedLevel(uint32_t goal) {
        publishLevel(goal);
    }
};

#if __has_feature(ptrauth_calls)
NativeMtkBacklight::MetaClass NativeMtkBacklight::gMetaClass;
const OSMetaClass *const NativeMtkBacklight::metaClass = &NativeMtkBacklight::gMetaClass;
const OSMetaClass *const NativeMtkBacklight::superClass = &IOService::gMetaClass;
NativeMtkBacklight::NativeMtkBacklight(const OSMetaClass *meta) : IOService(meta) {}
NativeMtkBacklight::~NativeMtkBacklight() {}
const OSMetaClass *NativeMtkBacklight::getMetaClass() const {
    return (__atomic_load_n(&gImpersonating, __ATOMIC_ACQUIRE) && gAppleBacklightMeta)
               ? gAppleBacklightMeta
               : &gMetaClass;
}
OSMetaClassConstructorInit(NativeMtkBacklight, IOService, )
OSDefineDefaultStructors(NativeMtkBacklight, IOService)
#else
OSDefineMetaClassAndStructors(NativeMtkBacklight, IOService)
#endif

// Strong GopFramebuffer / NativeLegacyDisplay hook overriding weak stub.
extern "C" IOReturn sheng_backlight_set_level(int32_t level_q16) {
    bumpStat(8u);
    const uint32_t goal = mtk_backlight_level_from_iomfb_q16(level_q16);
    native_mtk_backlight_stats[14] = static_cast<int32_t>(goal);
    native_mtk_backlight_stats[15] = 0;

    __atomic_store_n(&gLogicalLevel, goal, __ATOMIC_RELEASE);
    applyHardwareLevel(goal);

    if (IOTimerEventSource *timer = __atomic_load_n(&gRequestTimer, __ATOMIC_ACQUIRE)) {
        const uint64_t packed = (1ULL << 63) | (static_cast<uint64_t>(goal) << 16);
        __atomic_store_n(&gPendingRequest, packed, __ATOMIC_RELEASE);
        timer->setTimeoutUS(1u);
    }
    if (NativeMtkBacklight *inst = __atomic_load_n(&gInstance, __ATOMIC_ACQUIRE)) {
        inst->syncPublishedLevel(goal);
    }
    return kIOReturnSuccess;
}

// Strong GopFramebuffer / NativeLegacyDisplay standby hook overriding weak stub.
// Gates DISP_PWM off immediately on display sleep/blank, and restores the stored
// logical brightness level cleanly on wake.
extern "C" void sheng_display_standby_notify(bool off) {
    bumpStat(9u);
    const uint32_t state = off ? 1u : 0u;
    __atomic_store_n(&gDisplayOff, state, __ATOMIC_RELEASE);
    native_mtk_backlight_stats[10] = static_cast<int32_t>(state);

    const uint32_t lvl = __atomic_load_n(&gLogicalLevel, __ATOMIC_ACQUIRE);
    applyHardwareLevel(lvl);

    if (IOTimerEventSource *timer = __atomic_load_n(&gStandbyTimer, __ATOMIC_ACQUIRE)) {
        timer->setTimeoutUS(1u);
    }
}

extern "C" bool native_mtk_backlight_start(IOService *provider) {
    if (provider == nullptr) {
        native_mtk_backlight_stats[0] = -2;
        return false;
    }
    uint32_t initialLevel = kMtkBlMaxLevel / 2u;
    if (!initHardware(&initialLevel)) {
        return false;
    }
    NativeMtkBacklight *backlight = OSTypeAlloc(NativeMtkBacklight);
    if (backlight == nullptr) {
        native_mtk_backlight_stats[0] = -3;
        return false;
    }
    if (!backlight->init() || !backlight->attach(provider)) {
        backlight->release();
        native_mtk_backlight_stats[0] = -3;
        return false;
    }
    if (!backlight->startBacklight(initialLevel)) {
        backlight->detach(provider);
        backlight->release();
        native_mtk_backlight_stats[0] = -3;
        return false;
    }
    backlight->release();
    return true;
}
