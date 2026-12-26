// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789 + MT6358/MT6366 PMIC + optional UPM6922
// charger / UPM7610 USB-PD) Battery & Charger IOPMPowerSource driver for
// UniXNU (iPadOS 17.7.11 21H461, arm64).
//
// Reads MT6358 AUXADC (BATADC 0x1088, VCDT 0x108C, BAT_TEMP 0x108E) and FGADC
// (CON1 0x0D0A latch handshake -> CUR_CON0 0x0D8A, CAR 0x0D14/0x0D16, IAVG
// 0x0D30/0x0D32) through the shared thread-safe NativeMtkPwrap C ABI, queries
// optional UPM6922 (mtk_charger_get_status) + UPM7610 (mtk_typec_get_state)
// via weak-overridable C ABI hooks, computes IR-compensated OCV SoC with EMA +
// monotonic hysteresis, and publishes complete Apple IOPMPowerSource properties
// (including full AdapterDetails with Watts/Current/AdapterVoltage/FamilyCode,
// ChargerData, 64-bit signed InstantAmperage, BestAdapterIndex, UpdateTime)
// with coalesced IORegistry updates and yielding PWRAP polling so iPadOS
// reliably shows charging state on plug-in and never stalls on cable unplug.
//
// Boot arguments:
//   mtk-battery=0             Disable driver completely (default: 1)
//   mtk-battery-poll-ms=N     Workloop poll interval in ms, 1000..60000 (default: 2000)
//   mtk-battery-root-notify=0 Disable IOPMrootDomain AC edge push (default: 1)
//   mtk-battery-diag=1        Log live voltage/current/OCV/SoC/temp/adapter (default: 0)

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPrivate.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "MtkBatteryMath.h"
#include "MtkBatteryPeerAbi.h"

// Compile-time verification that MtkBatteryMath.h adapter family codes match XNU IOPM.h 1:1.
static_assert(MTK_BATT_ADAPTER_FAMILY_DISCONNECTED == static_cast<uint32_t>(kIOPSFamilyCodeDisconnected),
              "FamilyCode disconnected mismatch");
static_assert(MTK_BATT_ADAPTER_FAMILY_USB_HOST == static_cast<uint32_t>(kIOPSFamilyCodeUSBHost),
              "FamilyCode USBHost mismatch");
static_assert(MTK_BATT_ADAPTER_FAMILY_USB_ADAPTER == static_cast<uint32_t>(kIOPSFamilyCodeUSBAdapter),
              "FamilyCode USBAdapter mismatch");
static_assert(MTK_BATT_ADAPTER_FAMILY_USB_DCP ==
                  static_cast<uint32_t>(kIOPSFamilyCodeUSBChargingPortDedicated),
              "FamilyCode USB DCP mismatch");
static_assert(MTK_BATT_ADAPTER_FAMILY_USB_CDP ==
                  static_cast<uint32_t>(kIOPSFamilyCodeUSBChargingPortDownstream),
              "FamilyCode USB CDP mismatch");
static_assert(MTK_BATT_ADAPTER_FAMILY_USB_UNKNOWN == static_cast<uint32_t>(kIOPSFamilyCodeUSBUnknown),
              "FamilyCode USBUnknown mismatch");
static_assert(MTK_BATT_ADAPTER_FAMILY_USBC_PD == static_cast<uint32_t>(kIOPSFamilyCodeUSBCPD),
              "FamilyCode USBCPD mismatch");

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
// [5] flags (b0 valid, b1 external, b2 charging, b3 full, b4 temp_valid,
//            b5 fg_valid, b6 charger_hint_used, b7 external_charge_capable),
// [6] poll_count, [7] valid_samples, [8] batadc_errors, [9] vcdt_errors,
// [10] temp_errors, [11] fg_errors, [12] auxadc_resets, [13] vcdt_mv,
// [14] ocv_uv / 1000 (ocv_mv), [15] raw_soc_cpct
volatile int32_t native_mtk_battery_stats[16] = {};
}

namespace {

static constexpr uint32_t kDefaultPollMs = 2000u;
static constexpr uint32_t kMinPollMs = 1000u;
static constexpr uint32_t kMaxPollMs = 60000u;
// Coalesce noisy mV/mA-only IORegistry refreshes to ~10 s (5 ticks @ 2 s) while
// flushing immediately on any plug/unplug, charging, SoC, or adapter change.
static constexpr uint32_t kQuietRefreshTicks = 5u;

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
    void setNumberProp64(const OSSymbol *sym, int64_t value);
    void setBoolProp(const OSSymbol *sym, bool value);
    void setStringProp(const OSSymbol *sym, const char *value);
    void removePSProperty(const OSSymbol *sym);
    void releaseResources();

    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *pollTimer = nullptr;

    const OSSymbol *appleRawExternalKey = nullptr;
    const OSSymbol *fullyChargedKey = nullptr;
    const OSSymbol *batteryHealthKey = nullptr;
    const OSSymbol *designCapacityKey = nullptr;
    const OSSymbol *rawCurrentCapacityKey = nullptr;
    const OSSymbol *rawMaxCapacityKey = nullptr;
    const OSSymbol *rawBatteryVoltageKey = nullptr;
    const OSSymbol *nominalChargeCapacityKey = nullptr;
    const OSSymbol *maxCapacityPercentKey = nullptr;
    const OSSymbol *permanentFailureKey = nullptr;
    const OSSymbol *instantAmperageKey = nullptr;
    const OSSymbol *temperatureKey = nullptr;
    const OSSymbol *updateTimeKey = nullptr;
    const OSSymbol *bestAdapterIndexKey = nullptr;
    const OSSymbol *chargerConfigKey = nullptr;
    const OSSymbol *batteryDataKey = nullptr;
    const OSSymbol *chargerDataKey = nullptr;
    const OSSymbol *adapterDetailsKey = nullptr;

    MtkBatteryFilter filter = {};
    MtkAuxadcState auxadcState = {};
    MtkBatterySnapshot lastPublished = {};
    uint32_t pollPeriodMs = kDefaultPollMs;
    uint32_t quietTicks = 0u;
    volatile uint32_t running = 0u;
    bool published = false;
    bool identityPublished = false;
    bool rootNotifyEnabled = true;
    bool diagEnabled = false;
    int acRootNotified = -1;
};

#define super IOPMPowerSource
OSDefineMetaClassAndStructors(NativeMtkBattery, IOPMPowerSource)

bool NativeMtkBattery::init(void) {
    if (!super::init()) {
        return false;
    }

    mtk_batt_filter_init(&filter);
    auxadcState = MtkAuxadcState{};
    lastPublished = MtkBatterySnapshot{};
    pollPeriodMs = kDefaultPollMs;
    quietTicks = 0u;
    running = 0u;
    published = false;
    identityPublished = false;
    rootNotifyEnabled = true;
    diagEnabled = false;
    acRootNotified = -1;

    setProperty("Built-In", kOSBooleanTrue);

    appleRawExternalKey = OSSymbol::withCString("AppleRawExternalConnected");
    fullyChargedKey = OSSymbol::withCString(kIOPMFullyChargedKey);
    batteryHealthKey = OSSymbol::withCString(kIOPMPSBatteryHealthKey);
    designCapacityKey = OSSymbol::withCString(kIOPMPSDesignCapacityKey);
    rawCurrentCapacityKey = OSSymbol::withCString("AppleRawCurrentCapacity");
    rawMaxCapacityKey = OSSymbol::withCString("AppleRawMaxCapacity");
    rawBatteryVoltageKey = OSSymbol::withCString("AppleRawBatteryVoltage");
    nominalChargeCapacityKey = OSSymbol::withCString("NominalChargeCapacity");
    maxCapacityPercentKey = OSSymbol::withCString("MaximumCapacityPercent");
    permanentFailureKey = OSSymbol::withCString("PermanentFailureStatus");
    instantAmperageKey = OSSymbol::withCString("InstantAmperage");
    temperatureKey = OSSymbol::withCString(kIOPMPSBatteryTemperatureKey);
    updateTimeKey = OSSymbol::withCString("UpdateTime");
    bestAdapterIndexKey = OSSymbol::withCString("BestAdapterIndex");
    chargerConfigKey = OSSymbol::withCString(kIOPMPSChargerConfigurationKey);
    batteryDataKey = OSSymbol::withCString("BatteryData");
    chargerDataKey = OSSymbol::withCString("ChargerData");
    adapterDetailsKey = OSSymbol::withCString(kIOPMPSAdapterDetailsKey);

    if (!appleRawExternalKey || !fullyChargedKey || !batteryHealthKey || !designCapacityKey ||
        !rawCurrentCapacityKey || !rawMaxCapacityKey || !rawBatteryVoltageKey ||
        !nominalChargeCapacityKey || !maxCapacityPercentKey || !permanentFailureKey ||
        !instantAmperageKey || !temperatureKey || !updateTimeKey || !bestAdapterIndexKey ||
        !chargerConfigKey || !batteryDataKey || !chargerDataKey || !adapterDetailsKey) {
        releaseResources();
        return false;
    }
    return true;
}

bool NativeMtkBattery::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }
    if (!properties || !batteryInstalledKey || !currentCapacityKey || !appleRawExternalKey) {
        IOLog("NativeMtkBattery: IOPMPowerSource::init(void) was not invoked (properties=%p)\n",
              static_cast<void *>(properties));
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

    uint32_t rootNotifyArg = 1u;
    if (PE_parse_boot_argn("mtk-battery-root-notify", &rootNotifyArg, sizeof(rootNotifyArg))) {
        rootNotifyEnabled = (rootNotifyArg != 0u);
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
    IOLog("NativeMtkBattery: started (poll=%ums root_notify=%u published=%u soc=%d%% "
          "vbat=%dmV cur=%dmA)\n",
          pollPeriodMs, rootNotifyEnabled ? 1u : 0u, published ? 1u : 0u,
          native_mtk_battery_stats[1], native_mtk_battery_stats[2],
          native_mtk_battery_stats[3]);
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
    OSSafeReleaseNULL(rawBatteryVoltageKey);
    OSSafeReleaseNULL(nominalChargeCapacityKey);
    OSSafeReleaseNULL(maxCapacityPercentKey);
    OSSafeReleaseNULL(permanentFailureKey);
    OSSafeReleaseNULL(instantAmperageKey);
    OSSafeReleaseNULL(temperatureKey);
    OSSafeReleaseNULL(updateTimeKey);
    OSSafeReleaseNULL(bestAdapterIndexKey);
    OSSafeReleaseNULL(chargerConfigKey);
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

void NativeMtkBattery::setNumberProp64(const OSSymbol *sym, int64_t value) {
    if (!sym) {
        return;
    }
    OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(value), 64u);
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

void NativeMtkBattery::removePSProperty(const OSSymbol *sym) {
    if (!sym) {
        return;
    }
    if (properties && properties->getObject(sym) != nullptr) {
        properties->removeObject(sym);
        settingsChangedSinceUpdate = true;
    }
    if (getProperty(sym) != nullptr) {
        removeProperty(sym);
        settingsChangedSinceUpdate = true;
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

    // Optional Stage 9B UPM6922 charger hardware hint (strict DAG: Battery -> Charger).
    if (mtk_charger_available()) {
        MtkBattPeerChargerStatus chgSt = {};
        if (mtk_charger_get_status(&chgSt)) {
            raw.charger.valid = true;
            raw.charger.online = (chgSt.online != 0u);
            raw.charger.charging_enabled = (chgSt.charging_enabled != 0u);
            raw.charger.hiz_enabled = (chgSt.hiz_enabled != 0u);
            raw.charger.vbus_stat = chgSt.vbus_stat;
            raw.charger.chrg_stat = chgSt.chrg_stat;
            raw.charger.health = chgSt.health;
            raw.charger.iindpm_ma = chgSt.iindpm_ma;
            raw.charger.ichg_ma = chgSt.ichg_ma;
            raw.charger.vreg_mv = chgSt.vreg_mv;
        }
    }

    // Optional Stage 9B UPM7610 Type-C / USB-PD contract hint (cached state, zero I2C).
    if (mtk_typec_available()) {
        MtkBattPeerTypecState tcSt = {};
        if (mtk_typec_get_state(&tcSt) &&
            tcSt.vbus_present != 0u &&
            tcSt.pd_state == MTK_BATT_PEER_PD_STATE_SNK_READY &&
            tcSt.pd_contract_mv >= 5000u && tcSt.pd_contract_ma >= 500u) {
            raw.charger.pd_active = true;
            raw.charger.pd_mv = tcSt.pd_contract_mv;
            raw.charger.pd_ma = tcSt.pd_contract_ma;
        }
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
        (snap.fg_valid ? (1 << 5) : 0) |
        (snap.charger_hint_used ? (1 << 6) : 0) |
        (snap.external_charge_capable ? (1 << 7) : 0);
    native_mtk_battery_stats[13] = static_cast<int32_t>(snap.vcdt_mv);
    native_mtk_battery_stats[14] = snap.ocv_uv / 1000;
    native_mtk_battery_stats[15] = static_cast<int32_t>(snap.raw_soc_cpct);

    const bool uiChanged = mtk_batt_snapshot_ui_changed(&lastPublished, &snap);
    bool shouldPublish = !published || uiChanged;
    if (!shouldPublish) {
        quietTicks += 1u;
        if (quietTicks >= kQuietRefreshTicks) {
            shouldPublish = true;
        }
    }

    if (shouldPublish) {
        quietTicks = 0u;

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
        setExternalConnected(snap.external_connected);
        setExternalChargeCapable(snap.external_charge_capable);
        setBoolProp(appleRawExternalKey, snap.external_connected);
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
        setAdapterInfo(snap.external_connected ? static_cast<int>(snap.adapter_family) : 0);

        setStringProp(batteryHealthKey, "Good");
        setNumberProp(permanentFailureKey, 0);
        setNumberProp(maxCapacityPercentKey, 100);
        setNumberProp(designCapacityKey, MTK_BATT_DESIGN_CAPACITY_MAH);
        setNumberProp(rawMaxCapacityKey, MTK_BATT_DESIGN_CAPACITY_MAH);
        setNumberProp(rawBatteryVoltageKey, static_cast<int64_t>(snap.vbat_mv));
        setNumberProp(nominalChargeCapacityKey, MTK_BATT_DESIGN_CAPACITY_MAH);
        setNumberProp(rawCurrentCapacityKey, static_cast<int64_t>(snap.raw_mah));
        // Publish 64-bit signed InstantAmperage matching AppleARMPMUCharger so
        // userspace CFNumber(SInt64) reads negative discharge mA cleanly.
        setNumberProp64(instantAmperageKey, static_cast<int64_t>(snap.cur_ma));
        setNumberProp(chargerConfigKey,
                      snap.external_connected ? static_cast<int64_t>(snap.adapter_current_ma) : 0);

        clock_sec_t calSec = 0;
        clock_usec_t calUsec = 0;
        clock_get_calendar_microtime(&calSec, &calUsec);
        setNumberProp64(updateTimeKey, static_cast<int64_t>(calSec));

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

        if (OSDictionary *cdata = OSDictionary::withCapacity(5u)) {
            auto putU32 = [&](const char *k, uint32_t v) {
                OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(v), 32u);
                if (n) {
                    cdata->setObject(k, n);
                    n->release();
                }
            };
            putU32("IsCharging", snap.is_charging ? 1u : 0u);
            putU32("NotChargingReason", snap.not_charging_reason);
            putU32("SlowChargingReason", 0u);
            putU32("ChargingCurrent", snap.charging_current_ma);
            putU32("ChargingVoltage", snap.charging_voltage_mv);
            setPSProperty(chargerDataKey, cdata);
            cdata->release();
        }

        if (snap.external_connected) {
            setNumberProp(bestAdapterIndexKey, 0);
            if (OSDictionary *adapter = OSDictionary::withCapacity(9u)) {
                auto putU32 = [&](const char *k, uint32_t v) {
                    OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(v), 32u);
                    if (n) {
                        adapter->setObject(k, n);
                        n->release();
                    }
                };
                putU32(kIOPMPSAdapterDetailsFamilyKey, snap.adapter_family);
                putU32(kIOPMPSAdapterDetailsWattsKey, snap.adapter_watts);
                putU32(kIOPMPSAdapterDetailsAmperageKey, snap.adapter_current_ma);
                putU32(kIOPMPSAdapterDetailsVoltage, snap.adapter_voltage_mv);
                putU32(kIOPMPSAdapterDetailsIDKey, 0u);
                putU32(kIOPMPSAdapterDetailsPMUConfigurationKey, snap.adapter_current_ma);
                adapter->setObject("IsWireless", kOSBooleanFalse);
                adapter->setObject(kIOPMPSAdapterDetailsSharedSourceKey, kOSBooleanFalse);
                if (snap.adapter_description) {
                    if (OSString *ds = OSString::withCString(snap.adapter_description)) {
                        adapter->setObject(kIOPMPSAdapterDetailsDescriptionKey, ds);
                        ds->release();
                    }
                }
                setPSProperty(adapterDetailsKey, adapter);
                adapter->release();
            }
        } else {
            // Remove AdapterDetails & BestAdapterIndex cleanly when unplugged so
            // powerd/SpringBoard never inspect a stale {FamilyCode: 0} dictionary.
            removePSProperty(adapterDetailsKey);
            removePSProperty(bestAdapterIndexKey);
        }

        // Flush IORegistry properties before advertising the service on first valid sample.
        updateStatus();
        lastPublished = snap;

        if (!published) {
            published = true;
            registerService();
            native_mtk_battery_stage = 5u;
            native_mtk_battery_stats[0] = 5;
            IOLog("NativeMtkBattery: published soc=%u%% vbat=%umV cur=%dmA vcdt=%umV "
                  "ext=%u chg=%u full=%u src=%s watts=%uW\n",
                  snap.soc_pct, snap.vbat_mv, snap.cur_ma, snap.vcdt_mv,
                  snap.external_connected ? 1u : 0u, snap.is_charging ? 1u : 0u,
                  snap.fully_charged ? 1u : 0u,
                  snap.charger_hint_used ? "upm6922" : "vcdt",
                  snap.adapter_watts);
        }
    }

    // IOPMrootDomain::acAdaptorConnected defaults to true at boot and is only
    // updated via receivePowerNotification(kIOPMSetACAdaptorConnected | ...).
    // Sync strictly on debounced presence transitions.
    const int extState = snap.external_connected ? 1 : 0;
    if (acRootNotified != extState) {
        const int prevState = acRootNotified;
        if (rootNotifyEnabled) {
            if (IOPMrootDomain *root = IOService::getPMRootDomain()) {
                root->receivePowerNotification(
                    kIOPMSetACAdaptorConnected |
                    (snap.external_connected ? kIOPMSetValue : 0u));
            }
        }
        acRootNotified = extState;
        if (prevState != -1) {
            IOLog("NativeMtkBattery: ac %d->%d chg=%u full=%u soc=%u%% vbat=%umV cur=%dmA "
                  "vcdt=%umV src=%s watts=%uW\n",
                  prevState, extState, snap.is_charging ? 1u : 0u,
                  snap.fully_charged ? 1u : 0u, snap.soc_pct, snap.vbat_mv,
                  snap.cur_ma, snap.vcdt_mv,
                  snap.charger_hint_used ? "upm6922" : "vcdt",
                  snap.adapter_watts);
        }
    }

    if (diagEnabled) {
        IOLog("NativeMtkBattery: soc=%u%% (raw=%u.%02u%%) vbat=%umV ocv=%dmV cur=%dmA "
              "vcdt=%umV ext=%u chg=%u full=%u ncr=%u src=%s st=%u %umV/%umA/%uW temp=%d.%02dC\n",
              snap.soc_pct, snap.raw_soc_cpct / 100u, snap.raw_soc_cpct % 100u,
              snap.vbat_mv, snap.ocv_uv / 1000, snap.cur_ma, snap.vcdt_mv,
              snap.external_connected ? 1u : 0u, snap.is_charging ? 1u : 0u,
              snap.fully_charged ? 1u : 0u, snap.not_charging_reason,
              snap.charger_hint_used ? "upm6922" : "vcdt",
              static_cast<unsigned>(snap.chrg_stat),
              snap.adapter_voltage_mv, snap.adapter_current_ma, snap.adapter_watts,
              snap.temp_cc / 100, (snap.temp_cc >= 0 ? snap.temp_cc : -snap.temp_cc) % 100);
    }
}

extern "C" IOPMPowerSource *native_mtk_battery_allocate(void) {
    return OSTypeAlloc(NativeMtkBattery);
}
