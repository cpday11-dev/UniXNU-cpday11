// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// NativeMtkCharger — Coolpad CPDAY11 (MediaTek MT6789) UPM6922 / BQ25601
// switching battery charger driver over polled MT6789 I2C5 @ 0x6B.
//
// Features:
//   - Strict QEMU dead-bus guard (zero MMIO writes if MT6789 regs read 0xFFFFFFFF).
//   - MT6789 I2C5 clock/pinmux/APDMA-sync-reset + polled PIO FIFO SMBus access.
//   - UPM6922/BQ25601 part-number verification (REG0B), safe CPDAY11 cell limits
//     (VREG=4400 mV, ICHG<=2000 mA, IINDPM<=2000 mA, VINDPM=4300 mV, IPRE/ITERM=180 mA),
//     periodic watchdog maintenance, fault/health telemetry, and atomic OTG 5V guard.
//   - Serialized C ABI for future NativeMtkBattery / NativeMtkUsb integration,
//     including shared I2C5 register helpers for peer UPM7610 @ 0x60.
//
// Zero __DATA,__mod_init_func after objcopy strip; zero FP/NEON instructions;
// overrides IOService::init(OSDictionary * = nullptr) at vtable slot 21 (+0xA8).

#include "MtkChargerHw.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
// Observable telemetry globals for QMP / diagnostic console inspection:
// stage: 0 not started, 1 disabled, 2 QEMU/no MT6789 MMIO, 3 I2C5 probe failed, 4 online
volatile uint32_t native_mtk_charger_stage = 0u;
// stats[0]=stage, [1]=part_number, [2]=online, [3]=chrg_stat,
//      [4]=health, [5]=iindpm_ma, [6]=vreg_mv, [7]=wdt_kicks
volatile int32_t  native_mtk_charger_stats[8] = {0, 0, 0, 0, 0, 0, 0, 0};

bool mtk_charger_available(void);
bool mtk_charger_get_status(MtkChargerStatus *out);
int  mtk_charger_set_input_limit_ma(uint32_t ma);
int  mtk_charger_set_charge_current_ma(uint32_t ma);
int  mtk_charger_set_charge_enable(bool enable);
int  mtk_charger_set_otg_vbus(bool enable);
int  mtk_charger_kick_watchdog(void);
int  mtk_i2c5_read_reg8(uint8_t addr7, uint8_t reg, uint8_t *out);
int  mtk_i2c5_write_reg8(uint8_t addr7, uint8_t reg, uint8_t val);
}

namespace {

struct ChgMmioCtx {
    volatile uint8_t *base[MTK_CHG_REG_COUNT];
};

static const uint64_t kRegionPhys[MTK_CHG_REG_COUNT] = {
    MTK_CHG_TOPCKGEN_PHYS,
    MTK_CHG_INFRA_AO_PHYS,
    MTK_CHG_PIO_PHYS,
    MTK_CHG_APDMA_PHYS,
    MTK_CHG_I2C5_PHYS,
    MTK_CHG_IMP_IIC_C_PHYS,
    MTK_CHG_IOCFG_LM_PHYS,
    MTK_CHG_IOCFG_RT_PHYS,
};

static const uint64_t kRegionSize[MTK_CHG_REG_COUNT] = {
    MTK_CHG_TOPCKGEN_SIZE,
    MTK_CHG_INFRA_AO_SIZE,
    MTK_CHG_PIO_SIZE,
    MTK_CHG_APDMA_SIZE,
    MTK_CHG_I2C5_SIZE,
    MTK_CHG_IMP_IIC_C_SIZE,
    MTK_CHG_IOCFG_LM_SIZE,
    MTK_CHG_IOCFG_RT_SIZE,
};

static uint32_t mmioRead32(void *ctx, unsigned region, uint32_t off) {
    const ChgMmioCtx *m = static_cast<const ChgMmioCtx *>(ctx);
    if (!m || region >= MTK_CHG_REG_COUNT || !m->base[region]) {
        return UINT32_C(0xFFFFFFFF);
    }
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(m->base[region] + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static void mmioWrite32(void *ctx, unsigned region, uint32_t off, uint32_t val) {
    const ChgMmioCtx *m = static_cast<const ChgMmioCtx *>(ctx);
    if (!m || region >= MTK_CHG_REG_COUNT || !m->base[region]) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(m->base[region] + off) = val;
}

static uint16_t mmioRead16(void *ctx, unsigned region, uint32_t off) {
    const ChgMmioCtx *m = static_cast<const ChgMmioCtx *>(ctx);
    if (!m || region >= MTK_CHG_REG_COUNT || !m->base[region]) {
        return UINT16_C(0xFFFF);
    }
    const uint16_t v = *reinterpret_cast<volatile uint16_t *>(m->base[region] + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static void mmioWrite16(void *ctx, unsigned region, uint32_t off, uint16_t val) {
    const ChgMmioCtx *m = static_cast<const ChgMmioCtx *>(ctx);
    if (!m || region >= MTK_CHG_REG_COUNT || !m->base[region]) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint16_t *>(m->base[region] + off) = val;
}

static void chgDelayUs(void *ctx, uint32_t us) {
    (void)ctx;
    IODelay(us);
}

static uint64_t chgNowUs(void *ctx) {
    (void)ctx;
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

static IOMemoryMap *mapDeviceMmio(uint64_t phys, uint64_t size) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    if (!mem) {
        return nullptr;
    }
    IOMemoryMap *map = mem->map(kIOMapInhibitCache);
    mem->release();
    return map;
}

static const char *vbusStatName(uint8_t stat) {
    switch (stat) {
        case UPM6922_VBUS_NONE:    return "none";
        case UPM6922_VBUS_USB_SDP: return "usb-sdp";
        case UPM6922_VBUS_USB_CDP: return "usb-cdp";
        case UPM6922_VBUS_USB_DCP: return "usb-dcp";
        case UPM6922_VBUS_UNKNOWN: return "unknown";
        case UPM6922_VBUS_NON_STD: return "non-standard";
        case UPM6922_VBUS_USB_OTG: return "usb-otg-boost";
        default:                   return "other";
    }
}

static const char *chrgStatName(uint8_t stat) {
    switch (stat) {
        case UPM6922_CHRG_NOT_CHARGING: return "not-charging";
        case UPM6922_CHRG_PRECHARGE:    return "pre-charge";
        case UPM6922_CHRG_FAST_CHARGE:  return "fast-charge";
        case UPM6922_CHRG_TERM_DONE:    return "charge-done";
        default:                        return "unknown";
    }
}

static const char *healthName(uint8_t health) {
    switch (health) {
        case MTK_CHG_HEALTH_GOOD:            return "good";
        case MTK_CHG_HEALTH_WATCHDOG_EXPIRE: return "watchdog-expire";
        case MTK_CHG_HEALTH_OVERVOLTAGE:     return "battery-overvoltage";
        case MTK_CHG_HEALTH_OVERCURRENT:     return "boost-overcurrent";
        case MTK_CHG_HEALTH_INPUT_FAILURE:   return "input-fault";
        case MTK_CHG_HEALTH_OVERHEAT:        return "thermal-shutdown";
        case MTK_CHG_HEALTH_SAFETY_TIMER:    return "safety-timer-expire";
        case MTK_CHG_HEALTH_WARM:            return "warm";
        case MTK_CHG_HEALTH_COOL:            return "cool";
        case MTK_CHG_HEALTH_COLD:            return "cold";
        case MTK_CHG_HEALTH_HOT:             return "hot";
        default:                             return "unknown";
    }
}

static IOLock *gChgLock = nullptr;

} // namespace

class NativeMtkCharger;
static NativeMtkCharger *gActiveCharger = nullptr;

class NativeMtkCharger : public IOService {
    OSDeclareDefaultStructors(NativeMtkCharger);

public:
    virtual bool init(OSDictionary *dictionary = nullptr) override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual void free() override;

    bool getStatusLocked(MtkChargerStatus *out);
    int setInputLimitLocked(uint32_t ma);
    int setChargeCurrentLocked(uint32_t ma);
    int setChargeEnableLocked(bool enable);
    int setOtgVbusLocked(bool enable);
    int kickWatchdogLocked();
    int i2c5ReadReg8Locked(uint8_t addr7, uint8_t reg, uint8_t *out);
    int i2c5WriteReg8Locked(uint8_t addr7, uint8_t reg, uint8_t val);

private:
    static void pollThreadEntry(void *param, wait_result_t waitResult);
    void pollLoop();
    void publishTelemetry(const MtkChargerStatus &st);
    void logDiagDumpLocked();
    void releaseMappings();

    IOMemoryMap *maps[MTK_CHG_REG_COUNT] = {};
    ChgMmioCtx mmioCtx = {};
    MtkChargerHw hw = {};
    MtkChargerStatus cachedStatus = {};
    bool hasCachedStatus = false;
    bool diagEnabled = false;
    uint32_t watchdogSec = 40u;
    uint32_t wdtKicks = 0u;
    volatile uint32_t stopRequested = 0u;
    thread_t pollThread = nullptr;
};

OSDefineMetaClassAndStructors(NativeMtkCharger, IOService);

bool NativeMtkCharger::init(OSDictionary *dictionary) {
    if (!IOService::init(dictionary)) {
        return false;
    }
    memset(&mmioCtx, 0, sizeof(mmioCtx));
    memset(&cachedStatus, 0, sizeof(cachedStatus));
    hasCachedStatus = false;
    diagEnabled = false;
    watchdogSec = 40u;
    wdtKicks = 0u;
    stopRequested = 0u;
    pollThread = nullptr;
    for (unsigned i = 0u; i < MTK_CHG_REG_COUNT; ++i) {
        maps[i] = nullptr;
    }
    return true;
}

void NativeMtkCharger::releaseMappings() {
    for (unsigned i = 0u; i < MTK_CHG_REG_COUNT; ++i) {
        mmioCtx.base[i] = nullptr;
        if (maps[i]) {
            maps[i]->release();
            maps[i] = nullptr;
        }
    }
}

void NativeMtkCharger::publishTelemetry(const MtkChargerStatus &st) {
    setProperty("ChargerIC", "UPM6922/BQ25601");
    setProperty("PartNumber", static_cast<uint64_t>(st.part_number), 32);
    setProperty("DeviceRev", static_cast<uint64_t>(st.dev_rev), 32);
    setProperty("Online", st.online != 0u);
    setProperty("PowerGood", st.power_good != 0u);
    setProperty("VbusGood", st.vbus_good != 0u);
    setProperty("ChargingEnabled", st.charging_enabled != 0u);
    setProperty("OtgBoostEnabled", st.otg_enabled != 0u);
    setProperty("HizEnabled", st.hiz_enabled != 0u);
    setProperty("VbusStatus", vbusStatName(st.vbus_stat));
    setProperty("ChargeStatus", chrgStatName(st.chrg_stat));
    setProperty("Health", healthName(st.health));
    setProperty("InputCurrentLimitMa", static_cast<uint64_t>(st.iindpm_ma), 32);
    setProperty("FastChargeCurrentMa", static_cast<uint64_t>(st.ichg_ma), 32);
    setProperty("RegulationVoltageMv", static_cast<uint64_t>(st.vreg_mv), 32);
    setProperty("InputVoltageLimitMv", static_cast<uint64_t>(st.vindpm_mv), 32);
    setProperty("PrechargeCurrentMa", static_cast<uint64_t>(st.iprechg_ma), 32);
    setProperty("TermCurrentMa", static_cast<uint64_t>(st.iterm_ma), 32);
    setProperty("Reg08Stat0", static_cast<uint64_t>(st.reg08), 32);
    setProperty("Reg09Fault", static_cast<uint64_t>(st.reg09), 32);
    setProperty("Reg0AStat2", static_cast<uint64_t>(st.reg0a), 32);
    setProperty("Reg0BPart", static_cast<uint64_t>(st.reg0b), 32);
    setProperty("WatchdogKicks", static_cast<uint64_t>(wdtKicks), 32);

    native_mtk_charger_stats[1] = static_cast<int32_t>(st.part_number);
    native_mtk_charger_stats[2] = static_cast<int32_t>(st.online);
    native_mtk_charger_stats[3] = static_cast<int32_t>(st.chrg_stat);
    native_mtk_charger_stats[4] = static_cast<int32_t>(st.health);
    native_mtk_charger_stats[5] = static_cast<int32_t>(st.iindpm_ma);
    native_mtk_charger_stats[6] = static_cast<int32_t>(st.vreg_mv);
    native_mtk_charger_stats[7] = static_cast<int32_t>(wdtKicks);
}

void NativeMtkCharger::logDiagDumpLocked() {
    uint8_t regs[12] = {};
    for (uint8_t r = 0u; r < 12u; ++r) {
        (void)mtk_chg_i2c5_read_reg8(&hw, MTK_CHG_UPM6922_ADDR7, r, &regs[r]);
    }
    IOLog("NativeMtkCharger: diag REG00..0B = "
          "%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
          regs[0], regs[1], regs[2], regs[3], regs[4], regs[5],
          regs[6], regs[7], regs[8], regs[9], regs[10], regs[11]);
}

bool NativeMtkCharger::start(IOService *provider) {
    if (!IOService::start(provider)) {
        return false;
    }

    uint32_t diagArg = 0u;
    PE_parse_boot_argn("mtk-charger-diag", &diagArg, sizeof(diagArg));
    diagEnabled = (diagArg != 0u);

    uint32_t wdtArg = 40u;
    if (PE_parse_boot_argn("mtk-charger-wdt", &wdtArg, sizeof(wdtArg))) {
        watchdogSec = wdtArg;
    }

    uint32_t iindpmArg = MTK_CHG_CPDAY11_IINDPM_MA;
    PE_parse_boot_argn("mtk-charger-iindpm", &iindpmArg, sizeof(iindpmArg));

    if (!gChgLock) {
        gChgLock = IOLockAlloc();
        if (!gChgLock) {
            return false;
        }
    }

    // Map all 8 MT6789 MMIO windows.
    for (unsigned i = 0u; i < MTK_CHG_REG_COUNT; ++i) {
        maps[i] = mapDeviceMmio(kRegionPhys[i], kRegionSize[i]);
        if (!maps[i]) {
            IOLog("NativeMtkCharger: failed to map MMIO region %u (0x%llx)\n",
                  i, static_cast<unsigned long long>(kRegionPhys[i]));
            releaseMappings();
            return false;
        }
        mmioCtx.base[i] = reinterpret_cast<volatile uint8_t *>(maps[i]->getVirtualAddress());
    }

    MtkChargerOps ops;
    ops.ctx = &mmioCtx;
    ops.read32 = &mmioRead32;
    ops.write32 = &mmioWrite32;
    ops.read16 = &mmioRead16;
    ops.write16 = &mmioWrite16;
    ops.delay_us = &chgDelayUs;
    ops.now_us = &chgNowUs;
    mtk_chg_hw_init_struct(&hw, ops);

    // Strict QEMU / non-MT6789 guard before ANY MMIO write.
    if (!mtk_chg_hw_present(&hw)) {
        native_mtk_charger_stage = 2u;
        native_mtk_charger_stats[0] = 2;
        if (diagEnabled) {
            IOLog("NativeMtkCharger: MT6789 MMIO absent (QEMU/non-MTK), staying inactive\n");
        }
        releaseMappings();
        return false;
    }

    IOLockLock(gChgLock);
    const int probeRc = mtk_chg_probe(&hw);
    if (probeRc != MTK_CHG_OK) {
        const uint16_t stat = hw.last_i2c_stat;
        IOLockUnlock(gChgLock);
        native_mtk_charger_stage = 3u;
        native_mtk_charger_stats[0] = 3;
        IOLog("NativeMtkCharger: UPM6922@0x6B probe failed (rc=%d i2c_stat=0x%04x)\n",
              probeRc, static_cast<unsigned>(stat));
        releaseMappings();
        return false;
    }

    MtkChargerConfig cfg = mtk_chg_cpday11_default_config();
    cfg.iindpm_ma = iindpmArg;
    cfg.watchdog_sec = watchdogSec;
    const int cfgRc = mtk_chg_apply_config(&hw, &cfg);
    if (cfgRc != MTK_CHG_OK) {
        IOLog("NativeMtkCharger: initial config warning (rc=%d)\n", cfgRc);
    }

    MtkChargerStatus st;
    memset(&st, 0, sizeof(st));
    if (mtk_chg_read_status(&hw, &st) == MTK_CHG_OK) {
        cachedStatus = st;
        hasCachedStatus = true;
    }
    if (diagEnabled) {
        logDiagDumpLocked();
    }
    gActiveCharger = this;
    IOLockUnlock(gChgLock);

    native_mtk_charger_stage = 4u;
    native_mtk_charger_stats[0] = 4;
    if (hasCachedStatus) {
        publishTelemetry(cachedStatus);
    }

    IOLog("NativeMtkCharger: UPM6922/BQ25601 online (PN=0x%x rev=%u online=%u chrg=%s "
          "iindpm=%umA ichg=%umA vreg=%umV vindpm=%umV wdt=%us health=%s)\n",
          static_cast<unsigned>(hw.part_number),
          static_cast<unsigned>(hw.dev_rev),
          static_cast<unsigned>(cachedStatus.online),
          chrgStatName(cachedStatus.chrg_stat),
          static_cast<unsigned>(cachedStatus.iindpm_ma),
          static_cast<unsigned>(cachedStatus.ichg_ma),
          static_cast<unsigned>(cachedStatus.vreg_mv),
          static_cast<unsigned>(cachedStatus.vindpm_mv),
          static_cast<unsigned>(watchdogSec),
          healthName(cachedStatus.health));

    retain();
    if (kernel_thread_start(&NativeMtkCharger::pollThreadEntry, this, &pollThread) != KERN_SUCCESS) {
        pollThread = nullptr;
        release();
        // Without the periodic poll thread, disable IC watchdog so it never expires un-kicked.
        IOLockLock(gChgLock);
        (void)mtk_chg_set_watchdog(&hw, 0u);
        IOLockUnlock(gChgLock);
    }

    registerService();
    return true;
}

void NativeMtkCharger::stop(IOService *provider) {
    __atomic_store_n(&stopRequested, 1u, __ATOMIC_RELEASE);
    if (gChgLock) {
        IOLockLock(gChgLock);
        if (gActiveCharger == this) {
            gActiveCharger = nullptr;
        }
        // Shutdown safety: always disable OTG 5V boost and disarm I2C WDT on stop.
        if (hw.chip_probed) {
            (void)mtk_chg_set_otg_vbus(&hw, false);
            (void)mtk_chg_set_watchdog(&hw, 0u);
        }
        IOLockUnlock(gChgLock);
    }
    IOService::stop(provider);
}

void NativeMtkCharger::free() {
    if (pollThread) {
        thread_deallocate(pollThread);
        pollThread = nullptr;
    }
    releaseMappings();
    IOService::free();
}

void NativeMtkCharger::pollThreadEntry(void *param, wait_result_t waitResult) {
    (void)waitResult;
    NativeMtkCharger *self = static_cast<NativeMtkCharger *>(param);
    if (self) {
        self->pollLoop();
        self->release();
    }
    thread_terminate(current_thread());
}

void NativeMtkCharger::pollLoop() {
    // Poll status every 5 seconds; kick WDT every 10 seconds when active (<= 40 s WDT).
    uint32_t tick = 0u;
    while (__atomic_load_n(&stopRequested, __ATOMIC_ACQUIRE) == 0u) {
        IOSleep(5000u);
        if (__atomic_load_n(&stopRequested, __ATOMIC_ACQUIRE) != 0u) {
            break;
        }
        ++tick;

        MtkChargerStatus st;
        memset(&st, 0, sizeof(st));
        bool ok = false;

        IOLockLock(gChgLock);
        if (gActiveCharger == this && hw.chip_probed) {
            if (watchdogSec > 0u && (tick & 1u) == 0u) {
                if (mtk_chg_kick_watchdog(&hw) == MTK_CHG_OK) {
                    ++wdtKicks;
                }
            }
            if (mtk_chg_read_status(&hw, &st) == MTK_CHG_OK) {
                cachedStatus = st;
                hasCachedStatus = true;
                ok = true;
            }
        }
        IOLockUnlock(gChgLock);

        if (ok) {
            publishTelemetry(st);
            if (st.boost_fault != 0u) {
                IOLog("NativeMtkCharger: OTG boost fault detected (REG09=0x%02x)\n",
                      static_cast<unsigned>(st.reg09));
            }
        }
    }
}

bool NativeMtkCharger::getStatusLocked(MtkChargerStatus *out) {
    if (!out || !hw.chip_probed) {
        return false;
    }
    if (mtk_chg_read_status(&hw, out) == MTK_CHG_OK) {
        cachedStatus = *out;
        hasCachedStatus = true;
        return true;
    }
    if (hasCachedStatus) {
        *out = cachedStatus;
        return true;
    }
    return false;
}

int NativeMtkCharger::setInputLimitLocked(uint32_t ma) {
    return mtk_chg_set_input_limit_ma(&hw, ma);
}

int NativeMtkCharger::setChargeCurrentLocked(uint32_t ma) {
    return mtk_chg_set_charge_current_ma(&hw, ma);
}

int NativeMtkCharger::setChargeEnableLocked(bool enable) {
    return mtk_chg_set_charge_enable(&hw, enable);
}

int NativeMtkCharger::setOtgVbusLocked(bool enable) {
    return mtk_chg_set_otg_vbus(&hw, enable);
}

int NativeMtkCharger::kickWatchdogLocked() {
    const int rc = mtk_chg_kick_watchdog(&hw);
    if (rc == MTK_CHG_OK) {
        ++wdtKicks;
        native_mtk_charger_stats[7] = static_cast<int32_t>(wdtKicks);
    }
    return rc;
}

int NativeMtkCharger::i2c5ReadReg8Locked(uint8_t addr7, uint8_t reg, uint8_t *out) {
    if (!hw.clocks_ready) {
        return MTK_CHG_ERR_NO_HW;
    }
    return mtk_chg_i2c5_read_reg8(&hw, addr7, reg, out);
}

int NativeMtkCharger::i2c5WriteReg8Locked(uint8_t addr7, uint8_t reg, uint8_t val) {
    if (!hw.clocks_ready) {
        return MTK_CHG_ERR_NO_HW;
    }
    return mtk_chg_i2c5_write_reg8(&hw, addr7, reg, val);
}

// ============================================================================
// Exported C ABI (Allocator + Telemetry / Control + Shared I2C5 Bus Helpers)
// ============================================================================
extern "C" IOService *native_mtk_charger_allocate(void) {
    return OSTypeAlloc(NativeMtkCharger);
}

extern "C" bool mtk_charger_available(void) {
    if (!gChgLock) {
        return false;
    }
    IOLockLock(gChgLock);
    const bool avail = (gActiveCharger != nullptr);
    IOLockUnlock(gChgLock);
    return avail;
}

extern "C" bool mtk_charger_get_status(MtkChargerStatus *out) {
    if (!out || !gChgLock) {
        return false;
    }
    IOLockLock(gChgLock);
    const bool ok = gActiveCharger ? gActiveCharger->getStatusLocked(out) : false;
    IOLockUnlock(gChgLock);
    return ok;
}

extern "C" int mtk_charger_set_input_limit_ma(uint32_t ma) {
    if (!gChgLock) {
        return MTK_CHG_ERR_NO_HW;
    }
    IOLockLock(gChgLock);
    const int rc = gActiveCharger ? gActiveCharger->setInputLimitLocked(ma) : MTK_CHG_ERR_NO_HW;
    IOLockUnlock(gChgLock);
    return rc;
}

extern "C" int mtk_charger_set_charge_current_ma(uint32_t ma) {
    if (!gChgLock) {
        return MTK_CHG_ERR_NO_HW;
    }
    IOLockLock(gChgLock);
    const int rc = gActiveCharger ? gActiveCharger->setChargeCurrentLocked(ma) : MTK_CHG_ERR_NO_HW;
    IOLockUnlock(gChgLock);
    return rc;
}

extern "C" int mtk_charger_set_charge_enable(bool enable) {
    if (!gChgLock) {
        return MTK_CHG_ERR_NO_HW;
    }
    IOLockLock(gChgLock);
    const int rc = gActiveCharger ? gActiveCharger->setChargeEnableLocked(enable) : MTK_CHG_ERR_NO_HW;
    IOLockUnlock(gChgLock);
    return rc;
}

extern "C" int mtk_charger_set_otg_vbus(bool enable) {
    if (!gChgLock) {
        return MTK_CHG_ERR_NO_HW;
    }
    IOLockLock(gChgLock);
    const int rc = gActiveCharger ? gActiveCharger->setOtgVbusLocked(enable) : MTK_CHG_ERR_NO_HW;
    IOLockUnlock(gChgLock);
    return rc;
}

extern "C" int mtk_charger_kick_watchdog(void) {
    if (!gChgLock) {
        return MTK_CHG_ERR_NO_HW;
    }
    IOLockLock(gChgLock);
    const int rc = gActiveCharger ? gActiveCharger->kickWatchdogLocked() : MTK_CHG_ERR_NO_HW;
    IOLockUnlock(gChgLock);
    return rc;
}

extern "C" int mtk_i2c5_read_reg8(uint8_t addr7, uint8_t reg, uint8_t *out) {
    if (!gChgLock) {
        return MTK_CHG_ERR_NO_HW;
    }
    IOLockLock(gChgLock);
    const int rc = gActiveCharger ? gActiveCharger->i2c5ReadReg8Locked(addr7, reg, out)
                                  : MTK_CHG_ERR_NO_HW;
    IOLockUnlock(gChgLock);
    return rc;
}

extern "C" int mtk_i2c5_write_reg8(uint8_t addr7, uint8_t reg, uint8_t val) {
    if (!gChgLock) {
        return MTK_CHG_ERR_NO_HW;
    }
    IOLockLock(gChgLock);
    const int rc = gActiveCharger ? gActiveCharger->i2c5WriteReg8Locked(addr7, reg, val)
                                  : MTK_CHG_ERR_NO_HW;
    IOLockUnlock(gChgLock);
    return rc;
}
