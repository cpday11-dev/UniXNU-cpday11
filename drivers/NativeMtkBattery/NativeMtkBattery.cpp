// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789 + MT6358/MT6366 PMIC) Battery & Charger
// IOPMPowerSource driver for UniXNU (iPadOS 17.7.11 21H461, arm64).
//
// Reads MT6358 AUXADC (BATADC 0x1088, VCDT 0x108C, BAT_TEMP 0x108E) and FGADC
// (CON1 0x0D0A latch handshake -> CUR_CON0 0x0D8A, CAR 0x0D14/0x0D16, IAVG
// 0x0D30/0x0D32) through the shared thread-safe NativeMtkPwrap C ABI, computes
// IR-compensated OCV SoC with EMA + monotonic hysteresis, and publishes standard
// Apple IOPMPowerSource properties so iPadOS powerd updates the status bar
// battery icon/percentage, lock screen charging indicator, and Settings > Battery.
//
// Boot arguments:
//   mtk-battery=0          Disable driver completely (default: 1)
//   mtk-battery-poll-ms=N  Workloop poll interval in ms, 1000..60000 (default: 5000)
//   mtk-battery-diag=1     Log live voltage/current/OCV/SoC/temp on updates (default: 0)

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "MtkBatteryMath.h"

extern "C" {
bool mtk_pwrap_available(void);
bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val);
bool mtk_pwrap_write16(uint16_t reg, uint16_t val);

// Diagnostic stage & telemetry counters (observable from boot logs or debugger):
//   0 not started          3 class registered / attached
//   1 disabled by bootarg  4 timer started (awaiting first valid sample)
//   2 pwrap absent (QEMU)  5 published (registerService + updateStatus active)
volatile uint32_t native_mtk_battery_stage = 0u;
// [0] stage, [1] soc_pct, [2] vbat_mv, [3] cur_ma, [4] temp_cc (0.01 C),
// [5] flags (b0 valid, b1 external, b2 charging, b3 full, b4 temp_valid, b5 fg_valid),
// [6] poll_count, [7] valid_samples, [8] batadc_errors, [9] vcdt_errors,
// [10] temp_errors, [11] fg_errors, [12] auxadc_resets, [13] vcdt_mv,
// [14] ocv_uv / 1000 (ocv_mv), [15] raw_soc_cpct
volatile int32_t native_mtk_battery_stats[16] = {};
}

namespace {

static constexpr uint32_t kDefaultPollMs = 5000u;
static constexpr uint32_t kMinPollMs = 1000u;
static constexpr uint32_t kMaxPollMs = 60000u;
// kIOPSFamilyCodeUSBUnknown (USB family error space 0xe0004000 + 7).
static constexpr uint32_t kAdapterFamilyUsbUnknown = 0xE0004007u;

static bool pwrapRead16(void *, uint16_t reg, uint16_t *out_val) {
    return mtk_pwrap_read16(reg, out_val);
}

static bool pwrapWrite16(void *, uint16_t reg, uint16_t val) {
    return mtk_pwrap_write16(reg, val);
}

static void batteryDelayUs(void *, uint32_t us) {
    if (us >= 1000u) {
        IOSleep((us + 999u) / 1000u);
    } else if (us > 0u) {
        IODelay(us);
    }
}

static uint64_t batteryNowUs(void *) {
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

static const MtkPmicOps kPmicOps = {
    nullptr,
    &pwrapRead16,
    &pwrapWrite16,
    &batteryDelayUs,
    &batteryNowUs,
};

}  // namespace

class NativeMtkBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(NativeMtkBattery)

public:
    virtual bool init(void) APPLE_KEXT_OVERRIDE;
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void free(void) APPLE_KEXT_OVERRIDE;

private:
    static IOReturn pollOnceAction(OSObject *owner, void *, void *, void *, void *);
    static IOReturn stopOnWorkLoop(OSObject *owner, void *, void *, void *, void *);
    static void pollTimerFired(OSObject *owner, IOTimerEventSource *sender);

    void pollOnce();
    void publishSnapshot(const MtkBatterySnapshot &snap);
    void setNumberProp(const OSSymbol *sym, int64_t value);
    void setBoolProp(const OSSymbol *sym, bool value);
    void setStringProp(const OSSymbol *sym, const char *value);
    void releaseResources();

    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *pollTimer = nullptr;

    const OSSymbol *appleRawExternalKey = nullptr;
    const OSSymbol *fullyChargedKey = nullptr;
    const OSSymbol *batteryHealthKey = nullptr;
    const OSSymbol *designCapacityKey = nullptr;
    const OSSymbol *rawCurrentCapacityKey = nullptr;
    const OSSymbol *rawMaxCapacityKey = nullptr;
    const OSSymbol *nominalChargeCapacityKey = nullptr;
    const OSSymbol *maxCapacityPercentKey = nullptr;
    const OSSymbol *permanentFailureKey = nullptr;
    const OSSymbol *instantAmperageKey = nullptr;
    const OSSymbol *temperatureKey = nullptr;
    const OSSymbol *batteryDataKey = nullptr;
    const OSSymbol *chargerDataKey = nullptr;
    const OSSymbol *adapterDetailsKey = nullptr;

    MtkBatteryFilter filter = {};
    MtkAuxadcState auxadcState = {};
    uint32_t pollPeriodMs = kDefaultPollMs;
    volatile uint32_t running = 0u;
    bool published = false;
    bool identityPublished = false;
    bool diagEnabled = false;
};

#define super IOPMPowerSource
OSDefineMetaClassAndStructors(NativeMtkBattery, IOPMPowerSource)

bool NativeMtkBattery::init(void) {
    if (!super::init()) {
        return false;
    }

    mtk_batt_filter_init(&filter);
    auxadcState = MtkAuxadcState{};
    pollPeriodMs = kDefaultPollMs;
    running = 0u;
    published = false;
    identityPublished = false;
    diagEnabled = false;

    appleRawExternalKey = OSSymbol::withCString("AppleRawExternalConnected");
    fullyChargedKey = OSSymbol::withCString(kIOPMFullyChargedKey);
    batteryHealthKey = OSSymbol::withCString(kIOPMPSBatteryHealthKey);
    designCapacityKey = OSSymbol::withCString(kIOPMPSDesignCapacityKey);
    rawCurrentCapacityKey = OSSymbol::withCString("AppleRawCurrentCapacity");
    rawMaxCapacityKey = OSSymbol::withCString("AppleRawMaxCapacity");
    nominalChargeCapacityKey = OSSymbol::withCString("NominalChargeCapacity");
    maxCapacityPercentKey = OSSymbol::withCString("MaximumCapacityPercent");
    permanentFailureKey = OSSymbol::withCString("PermanentFailureStatus");
    instantAmperageKey = OSSymbol::withCString("InstantAmperage");
    temperatureKey = OSSymbol::withCString(kIOPMPSBatteryTemperatureKey);
    batteryDataKey = OSSymbol::withCString("BatteryData");
    chargerDataKey = OSSymbol::withCString("ChargerData");
    adapterDetailsKey = OSSymbol::withCString(kIOPMPSAdapterDetailsKey);

    if (!appleRawExternalKey || !fullyChargedKey || !batteryHealthKey || !designCapacityKey ||
        !rawCurrentCapacityKey || !rawMaxCapacityKey || !nominalChargeCapacityKey ||
        !maxCapacityPercentKey || !permanentFailureKey || !instantAmperageKey ||
        !temperatureKey || !batteryDataKey || !chargerDataKey || !adapterDetailsKey) {
        releaseResources();
        return false;
    }
    return true;
}

bool NativeMtkBattery::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }
    if (!mtk_pwrap_available()) {
        native_mtk_battery_stage = 2u;
        native_mtk_battery_stats[0] = 2;
        return false;
    }

    uint32_t pollArg = kDefaultPollMs;
    if (PE_parse_boot_argn("mtk-battery-poll-ms", &pollArg, sizeof(pollArg))) {
        if (pollArg < kMinPollMs) {
            pollArg = kMinPollMs;
        } else if (pollArg > kMaxPollMs) {
            pollArg = kMaxPollMs;
        }
        pollPeriodMs = pollArg;
    }

    uint32_t diagArg = 0u;
    if (PE_parse_boot_argn("mtk-battery-diag", &diagArg, sizeof(diagArg))) {
        diagEnabled = (diagArg != 0u);
    }

    workLoop = IOWorkLoop::workLoop();
    if (!workLoop) {
        releaseResources();
        return false;
    }

    pollTimer = IOTimerEventSource::timerEventSource(this, &NativeMtkBattery::pollTimerFired);
    if (!pollTimer || workLoop->addEventSource(pollTimer) != kIOReturnSuccess) {
        releaseResources();
        return false;
    }

    __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
    native_mtk_battery_stage = 4u;
    native_mtk_battery_stats[0] = 4;

    // Perform the first sample immediately under the workloop gate so
    // IOPMPowerSource publishes valid telemetry before userspace powerd matches.
    workLoop->runAction(&NativeMtkBattery::pollOnceAction, this);

    pollTimer->setTimeoutMS(pollPeriodMs);
    IOLog("NativeMtkBattery: started (poll=%ums published=%u soc=%d%% vbat=%dmV cur=%dmA)\n",
          pollPeriodMs, published ? 1u : 0u, native_mtk_battery_stats[1],
          native_mtk_battery_stats[2], native_mtk_battery_stats[3]);
    return true;
}

void NativeMtkBattery::stop(IOService *provider) {
    if (workLoop) {
        workLoop->runAction(&NativeMtkBattery::stopOnWorkLoop, this);
    } else {
        __atomic_store_n(&running, 0u, __ATOMIC_RELEASE);
    }
    super::stop(provider);
    releaseResources();
}

void NativeMtkBattery::free(void) {
    releaseResources();
    super::free();
}

void NativeMtkBattery::releaseResources() {
    __atomic_store_n(&running, 0u, __ATOMIC_RELEASE);
    if (pollTimer) {
        if (workLoop) {
            workLoop->runAction(&NativeMtkBattery::stopOnWorkLoop, this);
            workLoop->removeEventSource(pollTimer);
        } else {
            pollTimer->cancelTimeout();
            pollTimer->disable();
        }
        OSSafeReleaseNULL(pollTimer);
    }
    OSSafeReleaseNULL(workLoop);

    OSSafeReleaseNULL(appleRawExternalKey);
    OSSafeReleaseNULL(fullyChargedKey);
    OSSafeReleaseNULL(batteryHealthKey);
    OSSafeReleaseNULL(designCapacityKey);
    OSSafeReleaseNULL(rawCurrentCapacityKey);
    OSSafeReleaseNULL(rawMaxCapacityKey);
    OSSafeReleaseNULL(nominalChargeCapacityKey);
    OSSafeReleaseNULL(maxCapacityPercentKey);
    OSSafeReleaseNULL(permanentFailureKey);
    OSSafeReleaseNULL(instantAmperageKey);
    OSSafeReleaseNULL(temperatureKey);
    OSSafeReleaseNULL(batteryDataKey);
    OSSafeReleaseNULL(chargerDataKey);
    OSSafeReleaseNULL(adapterDetailsKey);
}

IOReturn NativeMtkBattery::pollOnceAction(OSObject *owner, void *, void *, void *, void *) {
    NativeMtkBattery *self = OSDynamicCast(NativeMtkBattery, owner);
    if (self && __atomic_load_n(&self->running, __ATOMIC_ACQUIRE) != 0u) {
        self->pollOnce();
    }
    return kIOReturnSuccess;
}

IOReturn NativeMtkBattery::stopOnWorkLoop(OSObject *owner, void *, void *, void *, void *) {
    NativeMtkBattery *self = OSDynamicCast(NativeMtkBattery, owner);
    if (self) {
        __atomic_store_n(&self->running, 0u, __ATOMIC_RELEASE);
        if (self->pollTimer) {
            self->pollTimer->cancelTimeout();
            self->pollTimer->disable();
        }
    }
    return kIOReturnSuccess;
}

void NativeMtkBattery::pollTimerFired(OSObject *owner, IOTimerEventSource *sender) {
    NativeMtkBattery *self = OSDynamicCast(NativeMtkBattery, owner);
    if (!self || __atomic_load_n(&self->running, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    self->pollOnce();
    if (sender && __atomic_load_n(&self->running, __ATOMIC_ACQUIRE) != 0u) {
        sender->setTimeoutMS(self->pollPeriodMs);
    }
}

void NativeMtkBattery::setNumberProp(const OSSymbol *sym, int64_t value) {
    if (!sym) {
        return;
    }
    OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(value), 32u);
    if (n) {
        setPSProperty(sym, n);
        n->release();
    }
}

void NativeMtkBattery::setBoolProp(const OSSymbol *sym, bool value) {
    if (!sym) {
        return;
    }
    setPSProperty(sym, value ? kOSBooleanTrue : kOSBooleanFalse);
}

void NativeMtkBattery::setStringProp(const OSSymbol *sym, const char *value) {
    if (!sym || !value) {
        return;
    }
    OSString *str = OSString::withCString(value);
    if (str) {
        setPSProperty(sym, str);
        str->release();
    }
}

void NativeMtkBattery::pollOnce() {
    native_mtk_battery_stats[6] = native_mtk_battery_stats[6] + 1;
    if (!mtk_pwrap_available()) {
        return;
    }

    MtkBatteryRawSample raw = {};

    raw.batadc_valid = mtk_pmic_auxadc_read(
        &kPmicOps, &auxadcState, MTK_PMIC_AUXADC_BATADC_REG, MTK_PMIC_AUXADC_BATADC_RQST,
        MTK_PMIC_AUXADC_BATADC_SAMPLES, 15u, &raw.batadc_raw);
    if (!raw.batadc_valid) {
        native_mtk_battery_stats[8] = native_mtk_battery_stats[8] + 1;
    }

    raw.vcdt_valid = mtk_pmic_auxadc_read(
        &kPmicOps, &auxadcState, MTK_PMIC_AUXADC_VCDT_REG, MTK_PMIC_AUXADC_VCDT_RQST,
        MTK_PMIC_AUXADC_VCDT_SAMPLES, 12u, &raw.vcdt_raw);
    if (!raw.vcdt_valid) {
        native_mtk_battery_stats[9] = native_mtk_battery_stats[9] + 1;
    }

    raw.bat_temp_valid = mtk_pmic_auxadc_read(
        &kPmicOps, &auxadcState, MTK_PMIC_AUXADC_BAT_TEMP_REG, MTK_PMIC_AUXADC_BAT_TEMP_RQST,
        MTK_PMIC_AUXADC_BAT_TEMP_SAMPLES, 12u, &raw.bat_temp_raw);
    if (!raw.bat_temp_valid) {
        native_mtk_battery_stats[10] = native_mtk_battery_stats[10] + 1;
    }

    MtkFgRawSnap fgSnap = {};
    raw.fg_valid = mtk_pmic_fgadc_read_snap(&kPmicOps, &fgSnap);
    if (raw.fg_valid) {
        raw.fg_cur_raw = fgSnap.cur_raw;
    } else {
        native_mtk_battery_stats[11] = native_mtk_battery_stats[11] + 1;
    }

    native_mtk_battery_stats[12] = static_cast<int32_t>(auxadcState.resets);

    MtkBatterySnapshot snap = {};
    if (!mtk_batt_filter_update(&filter, &raw, &snap)) {
        return;
    }

    native_mtk_battery_stats[7] = native_mtk_battery_stats[7] + 1;
    publishSnapshot(snap);
}

void NativeMtkBattery::publishSnapshot(const MtkBatterySnapshot &snap) {
    if (!identityPublished) {
        if (const OSSymbol *mfg = OSSymbol::withCString("Coolpad")) {
            setManufacturer(const_cast<OSSymbol *>(mfg));
            mfg->release();
        }
        if (const OSSymbol *mdl = OSSymbol::withCString("Coolpad CPDAY11 Li-ion")) {
            setModel(const_cast<OSSymbol *>(mdl));
            mdl->release();
        }
        if (const OSSymbol *ser = OSSymbol::withCString("CPDAY11-BAT-0001")) {
            setSerial(const_cast<OSSymbol *>(ser));
            ser->release();
        }
        identityPublished = true;
    }

    setBatteryInstalled(true);
    if (snap.external_known) {
        setExternalConnected(snap.external_connected);
        setExternalChargeCapable(snap.external_connected);
        setBoolProp(appleRawExternalKey, snap.external_connected);
    }
    setIsCharging(snap.is_charging);
    setBoolProp(fullyChargedKey, snap.fully_charged);
    setAtWarnLevel(snap.at_warn_level);
    setAtCriticalLevel(snap.at_critical_level);
    setCurrentCapacity(snap.soc_pct);
    setMaxCapacity(100u);
    setVoltage(snap.vbat_mv);
    setAmperage(snap.cur_ma);
    setCycleCount(0u);
    setTimeRemaining(snap.time_remaining_min);
    setAdapterInfo(snap.external_connected ? 1 : 0);

    setStringProp(batteryHealthKey, "Good");
    setNumberProp(permanentFailureKey, 0);
    setNumberProp(maxCapacityPercentKey, 100);
    setNumberProp(designCapacityKey, MTK_BATT_DESIGN_CAPACITY_MAH);
    setNumberProp(rawMaxCapacityKey, MTK_BATT_DESIGN_CAPACITY_MAH);
    setNumberProp(nominalChargeCapacityKey, MTK_BATT_DESIGN_CAPACITY_MAH);
    setNumberProp(rawCurrentCapacityKey, static_cast<int64_t>(snap.raw_mah));
    setNumberProp(instantAmperageKey, snap.cur_ma);

    if (snap.temp_valid) {
        // AppleSmartBattery.cpp:1522-1530: iOS/iPadOS (!TARGET_OS_OSX) publishes
        // Temperature in centi-Celsius (0.01 C); macOS uses deci-Kelvin (0.1 K).
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        setNumberProp(temperatureKey, snap.temp_dk);
#else
        setNumberProp(temperatureKey, snap.temp_cc);
#endif
    }

    if (OSDictionary *bdata = OSDictionary::withCapacity(6u)) {
        auto putNum = [&](const char *k, int64_t v) {
            OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(v), 32u);
            if (n) {
                bdata->setObject(k, n);
                n->release();
            }
        };
        putNum("DesignCapacity", MTK_BATT_DESIGN_CAPACITY_MAH);
        putNum("NominalChargeCapacity", MTK_BATT_DESIGN_CAPACITY_MAH);
        putNum("FullChargeCapacity", MTK_BATT_DESIGN_CAPACITY_MAH);
        putNum("CycleCount", 0);
        putNum("PermanentFailureStatus", 0);
        putNum("StateOfCharge", static_cast<int64_t>(snap.soc_pct));
        setPSProperty(batteryDataKey, bdata);
        bdata->release();
    }

    if (OSDictionary *cdata = OSDictionary::withCapacity(3u)) {
        auto putU32 = [&](const char *k, uint32_t v) {
            OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(v), 32u);
            if (n) {
                cdata->setObject(k, n);
                n->release();
            }
        };
        const uint32_t notChgReason = (!snap.external_connected || snap.is_charging) ? 0u : 1u;
        putU32("IsCharging", snap.is_charging ? 1u : 0u);
        putU32("NotChargingReason", notChgReason);
        putU32("SlowChargingReason", 0u);
        setPSProperty(chargerDataKey, cdata);
        cdata->release();
    }

    if (OSDictionary *adapter = OSDictionary::withCapacity(1u)) {
        const uint32_t familyCode = snap.external_connected ? kAdapterFamilyUsbUnknown : 0u;
        OSNumber *family = OSNumber::withNumber(static_cast<unsigned long long>(familyCode), 32u);
        if (family) {
            adapter->setObject(kIOPMPSAdapterDetailsFamilyKey, family);
            family->release();
        }
        setPSProperty(adapterDetailsKey, adapter);
        adapter->release();
    }

    native_mtk_battery_stats[1] = static_cast<int32_t>(snap.soc_pct);
    native_mtk_battery_stats[2] = static_cast<int32_t>(snap.vbat_mv);
    native_mtk_battery_stats[3] = snap.cur_ma;
    native_mtk_battery_stats[4] = snap.temp_valid ? snap.temp_cc : 0;
    native_mtk_battery_stats[5] =
        (snap.valid ? (1 << 0) : 0) |
        (snap.external_connected ? (1 << 1) : 0) |
        (snap.is_charging ? (1 << 2) : 0) |
        (snap.fully_charged ? (1 << 3) : 0) |
        (snap.temp_valid ? (1 << 4) : 0) |
        (snap.fg_valid ? (1 << 5) : 0);
    native_mtk_battery_stats[13] = static_cast<int32_t>(snap.vcdt_mv);
    native_mtk_battery_stats[14] = snap.ocv_uv / 1000;
    native_mtk_battery_stats[15] = static_cast<int32_t>(snap.raw_soc_cpct);

    // Flush IORegistry properties before advertising the service on first valid sample.
    updateStatus();
    if (!published) {
        published = true;
        registerService();
        native_mtk_battery_stage = 5u;
        native_mtk_battery_stats[0] = 5;
    }

    if (diagEnabled) {
        IOLog("NativeMtkBattery: soc=%u%% (raw=%u.%02u%%) vbat=%umV ocv=%dmV cur=%dmA "
              "vcdt=%umV ext=%u chg=%u full=%u temp=%d.%02dC\n",
              snap.soc_pct, snap.raw_soc_cpct / 100u, snap.raw_soc_cpct % 100u,
              snap.vbat_mv, snap.ocv_uv / 1000, snap.cur_ma, snap.vcdt_mv,
              snap.external_connected ? 1u : 0u, snap.is_charging ? 1u : 0u,
              snap.fully_charged ? 1u : 0u,
              snap.temp_cc / 100, (snap.temp_cc >= 0 ? snap.temp_cc : -snap.temp_cc) % 100);
    }
}

extern "C" IOService *native_mtk_battery_allocate(void) {
    return OSTypeAlloc(NativeMtkBattery);
}
