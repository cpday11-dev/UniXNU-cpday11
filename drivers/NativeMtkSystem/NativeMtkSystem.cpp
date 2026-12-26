// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// NativeMtkSystem — Coolpad CPDAY11 (MediaTek MT6789 / Helio G99) core platform services:
//   1. NativeMtkNvramController : public IONVRAMController
//      Eliminates "IONVRAMCHRPHandler: No _nvramController" (0xe00002d8) by backing
//      IODTNVRAM's CHRP banks in locked kernel RAM seeded from /chosen/nvram-proxy-data
//      and persisting MTKNV01 snapshots to /private/var/unixnu/nvram.bin on sync().
//   2. NativeMtkSystem : public IOService
//      - Installs PE_halt_restart (ARM PSCI SYSTEM_OFF/SYSTEM_RESET + MT6789 toprgu@10007000
//        fallback so iPadOS Shutdown & Restart work natively on both MT6789 and QEMU).
//      - Brings up MT6789 LVTS thermal sensors (13 sensors across 4 controllers) + eFuse cal
//        and mtk-cpufreq-hw (LITTLE/BIG OPP telemetry + opt-in thermal DVFS capping).
//      - Exposes MT6358/MT6366 ERM Vibrator/Haptics LDO (VIBR) over shared mtk_pwrap_*.
//
// Zero __DATA,__mod_init_func after objcopy strip; zero FP arithmetic; clean QEMU guards.

#include "MtkSystemHw.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/nvram/IONVRAMController.h>
#include <kern/thread.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <sys/fcntl.h>
#include <sys/vnode.h>
#include <stdint.h>
#include <string.h>

extern "C" {
extern int (*PE_halt_restart)(unsigned int type);
extern bool mtk_pwrap_available(void);
extern bool mtk_pwrap_read16(uint16_t reg, uint16_t *out);
extern bool mtk_pwrap_write16(uint16_t reg, uint16_t val);

// Observable telemetry globals for QMP / diagnostic console inspection:
// stage: 0 not started, 1 disabled, 2 NVRAM+PSCI up (QEMU/no MTK MMIO), 3 full MT6789 online
volatile uint32_t native_mtk_system_stage = 0u;
volatile uint32_t native_mtk_system_nvram_syncs = 0u;
volatile uint32_t native_mtk_system_nvram_persisted = 0u;
volatile int32_t  native_mtk_system_max_temp_mc = MTK_LVTS_TEMP_INVALID;
volatile uint32_t native_mtk_system_little_khz = 0u;
volatile uint32_t native_mtk_system_big_khz = 0u;
// stats[0]=stage, [1]=lvts_online_mask, [2]=lvts_valid_count, [3]=cpufreq_mask,
//      [4]=toprgu_present, [5]=vibr_present, [6]=nvram_registered, [7]=throttled
volatile int32_t  native_mtk_system_stats[8] = {0, 0, 0, 0, 0, 0, 0, 0};
}

namespace {

static const char *const kNvramPersistPath = "/private/var/unixnu/nvram.bin";

static int64_t psciSmcCall(uint32_t fn, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t x0 __asm__("x0") = fn;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     :
                     : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
                       "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return static_cast<int64_t>(x0);
}

static void sysDelayUs(uint32_t us) {
    IODelay(us);
}

static IOMemoryMap *mapDeviceMmio(uint64_t phys, uint64_t size) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    if (!mem) return nullptr;
    IOMemoryMap *map = mem->map(kIOMapInhibitCache);
    mem->release();
    return map;
}

static uint32_t readChosenU32(IORegistryEntry *chosen, const char *key, uint32_t defVal) {
    if (!chosen) return defVal;
    OSObject *obj = chosen->copyProperty(key);
    if (!obj) return defVal;
    uint32_t out = defVal;
    if (OSData *data = OSDynamicCast(OSData, obj)) {
        if (data->getLength() >= sizeof(uint32_t)) {
            memcpy(&out, data->getBytesNoCopy(), sizeof(uint32_t));
        }
    } else if (OSNumber *num = OSDynamicCast(OSNumber, obj)) {
        out = num->unsigned32BitValue();
    }
    obj->release();
    return out;
}

static bool writePersistFile(const char *path, const uint8_t *buf, size_t len) {
    if (!path || !buf || len == 0u || len > 0x200000u) return false;
    vfs_context_t vctx = vfs_context_current();
    if (!vctx) return false;

    vnode_t vp = nullptr;
    const int fmode = FWRITE | O_CREAT | O_TRUNC;
    if (vnode_open(path, fmode, 0600, 0, &vp, vctx) != 0 || !vp) {
        return false;
    }

    int resid = 0;
    const int err = vn_rdwr(UIO_WRITE, vp,
                            reinterpret_cast<caddr_t>(const_cast<uint8_t *>(buf)),
                            static_cast<int>(len), 0, UIO_SYSSPACE, IO_SYNC,
                            vfs_context_ucred(vctx), &resid, vfs_context_proc(vctx));
    (void)vnode_close(vp, FWRITE, vctx);
    return (err == 0 && resid == 0);
}

static MtkResetCtx gResetCtx = {nullptr, &psciSmcCall, 0u, 0u};
static int (*gPrevHaltRestart)(unsigned int type) = nullptr;
static IOLock *gVibrLock = nullptr;
static bool gVibrPresent = false;

static int mtkSystemHaltRestart(unsigned int type) {
    // Only silence vibrator via pwrap on clean shutdown/restart (NEVER inside panic callouts
    // where another CPU could hold NativeMtkPwrap's spinlock and deadlock the panic path).
    if (gVibrPresent &&
        (type == MTK_PE_HALT_CPU || type == MTK_PE_RESTART_CPU ||
         type == MTK_PE_UPS_DELAY_HALT_CPU)) {
        (void)mtk_vibr_set_enabled(&mtk_pwrap_read16, &mtk_pwrap_write16, false, MTK_VIBR_DEFAULT_MV);
    }
    const int rc = mtk_sys_halt_restart(&gResetCtx, type);
    if (rc == 0) {
        return 0;
    }
    if (gPrevHaltRestart) {
        return gPrevHaltRestart(type);
    }
    return -1;
}

} // namespace

/* ============================================================================
 * 1. NativeMtkNvramController : public IONVRAMController
 * ============================================================================ */
class NativeMtkNvramController : public IONVRAMController {
    OSDeclareDefaultStructors(NativeMtkNvramController);

public:
    virtual bool init(OSDictionary *dictionary = nullptr) override;
    virtual void free() override;
    virtual void sync(void) override;
    virtual IOReturn select(uint32_t bank) override;
    virtual IOReturn eraseBank(void) override;
    virtual IOReturn read(IOByteCount offset, UInt8 *buffer, IOByteCount length) override;
    virtual IOReturn write(IOByteCount offset, UInt8 *buffer, IOByteCount length) override;

private:
    IOLock       *_lock = nullptr;
    uint8_t      *_backing = nullptr;
    size_t        _backingSize = 0u;
    MtkNvramStore _store{};
    bool          _persistEnabled = true;
};

#define super IONVRAMController
OSDefineMetaClassAndStructors(NativeMtkNvramController, IONVRAMController);

bool NativeMtkNvramController::init(OSDictionary *dictionary) {
    if (!super::init(dictionary)) {
        return false;
    }

    _lock = IOLockAlloc();
    if (!_lock) {
        return false;
    }

    uint32_t bankSize = 8192u;
    uint32_t bankCount = 2u;
    uint32_t currentBank = 0u;
    OSData *proxyData = nullptr;

    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        bankSize = readChosenU32(chosen, "nvram-bank-size", bankSize);
        bankCount = readChosenU32(chosen, "nvram-bank-count", bankCount);
        currentBank = readChosenU32(chosen, "nvram-current-bank", currentBank);
        if (OSObject *prop = chosen->copyProperty("nvram-proxy-data")) {
            proxyData = OSDynamicCast(OSData, prop);
            if (!proxyData) {
                prop->release();
            }
        }
        chosen->release();
    }

    if (bankSize < MTK_NVRAM_MIN_BANK_SIZE) bankSize = MTK_NVRAM_MIN_BANK_SIZE;
    if (bankSize > MTK_NVRAM_MAX_BANK_SIZE) bankSize = MTK_NVRAM_MAX_BANK_SIZE;
    if (bankCount == 0u) bankCount = 1u;
    if (bankCount > MTK_NVRAM_MAX_BANK_COUNT) bankCount = MTK_NVRAM_MAX_BANK_COUNT;
    if (currentBank >= bankCount) currentBank = 0u;

    _backingSize = static_cast<size_t>(bankSize) * static_cast<size_t>(bankCount);
    _backing = static_cast<uint8_t *>(IOMallocData(_backingSize));
    if (!_backing) {
        if (proxyData) proxyData->release();
        return false;
    }
    if (!mtk_nvram_store_init(&_store, _backing, bankSize, bankCount, currentBank)) {
        if (proxyData) proxyData->release();
        return false;
    }

    // Seed initial CHRP bank from /chosen/nvram-proxy-data so IONVRAMCHRPHandler::setController()
    // immediately validates the active bank and generation with zero warnings.
    if (proxyData) {
        const size_t copyLen = proxyData->getLength() < bankSize ? proxyData->getLength() : bankSize;
        if (copyLen > 0u) {
            (void)mtk_nvram_store_select(&_store, currentBank);
            (void)mtk_nvram_store_write(&_store, 0u,
                                        static_cast<const uint8_t *>(proxyData->getBytesNoCopy()),
                                        copyLen);
        }
        proxyData->release();
    }

    // Persistence to /private/var/unixnu/nvram.bin happens on sync() once rootfs is mounted;
    // avoid vnode_open() during bsd_autoconf() before vfs_mountroot() sets rootvnode.
    uint32_t persistArg = 1u;
    PE_parse_boot_argn("mtk-nvram-persist", &persistArg, sizeof(persistArg));
    _persistEnabled = (persistArg != 0u);

    setName("NativeMtkNvram");
    setProperty("Built-In", kOSBooleanTrue);
    setProperty("MTKNvramBankSize", static_cast<unsigned long long>(bankSize), 32);
    setProperty("MTKNvramBankCount", static_cast<unsigned long long>(bankCount), 32);
    return true;
}

void NativeMtkNvramController::free() {
    if (_backing) {
        IOFreeData(_backing, _backingSize);
        _backing = nullptr;
        _backingSize = 0u;
    }
    if (_lock) {
        IOLockFree(_lock);
        _lock = nullptr;
    }
    super::free();
}

IOReturn NativeMtkNvramController::select(uint32_t bank) {
    if (!_lock) return kIOReturnNotReady;
    IOLockLock(_lock);
    const bool ok = mtk_nvram_store_select(&_store, bank);
    IOLockUnlock(_lock);
    return ok ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn NativeMtkNvramController::eraseBank(void) {
    if (!_lock) return kIOReturnNotReady;
    IOLockLock(_lock);
    const bool ok = mtk_nvram_store_erase_bank(&_store);
    IOLockUnlock(_lock);
    return ok ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn NativeMtkNvramController::read(IOByteCount offset, UInt8 *buffer, IOByteCount length) {
    if (!_lock || !buffer) return kIOReturnBadArgument;
    IOLockLock(_lock);
    const bool ok = mtk_nvram_store_read(&_store, static_cast<size_t>(offset),
                                         buffer, static_cast<size_t>(length));
    IOLockUnlock(_lock);
    return ok ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn NativeMtkNvramController::write(IOByteCount offset, UInt8 *buffer, IOByteCount length) {
    if (!_lock || !buffer) return kIOReturnBadArgument;
    IOLockLock(_lock);
    const bool ok = mtk_nvram_store_write(&_store, static_cast<size_t>(offset),
                                          buffer, static_cast<size_t>(length));
    IOLockUnlock(_lock);
    return ok ? kIOReturnSuccess : kIOReturnBadArgument;
}

void NativeMtkNvramController::sync(void) {
    __atomic_fetch_add(&native_mtk_system_nvram_syncs, 1u, __ATOMIC_RELAXED);
    if (!_lock || !_persistEnabled) return;

    IOLockLock(_lock);
    const size_t total = mtk_nvram_file_total_bytes(&_store);
    uint8_t *snapshot = (total > 0u) ? static_cast<uint8_t *>(IOMallocData(total)) : nullptr;
    size_t encodedLen = 0u;
    const bool encoded = snapshot && mtk_nvram_encode_file(&_store, snapshot, total, &encodedLen);
    IOLockUnlock(_lock);

    if (encoded) {
        if (writePersistFile(kNvramPersistPath, snapshot, encodedLen)) {
            __atomic_fetch_add(&native_mtk_system_nvram_persisted, 1u, __ATOMIC_RELAXED);
        }
    }
    if (snapshot) {
        IOFreeData(snapshot, total);
    }
}

#undef super

/* ============================================================================
 * 2. NativeMtkSystem : public IOService
 * ============================================================================ */
class NativeMtkSystem : public IOService {
    OSDeclareDefaultStructors(NativeMtkSystem);

public:
    virtual bool init(OSDictionary *dictionary = nullptr) override;
    virtual bool start(IOService *provider) override;
    virtual void free() override;

private:
    static void pollThreadEntry(void *arg, wait_result_t);
    void pollLoop();
    void publishTelemetry(const MtkLvtsSnapshot &snap);

    IOMemoryMap *_toprguMap = nullptr;
    IOMemoryMap *_lvtsMap = nullptr;
    IOMemoryMap *_efuseMap = nullptr;
    IOMemoryMap *_infracfgMap = nullptr;
    IOMemoryMap *_cpufreqMap = nullptr;

    MtkLvtsState          _lvts{};
    MtkCpuFreqDomainState _domLittle{};
    MtkCpuFreqDomainState _domBig{};

    uint32_t _pollMs = 2000u;
    bool     _dvfsOptIn = false;
    bool     _diag = false;
    bool     _throttled = false;
    volatile uint32_t _stopping = 0u;
};

#define super IOService
OSDefineMetaClassAndStructors(NativeMtkSystem, IOService);

bool NativeMtkSystem::init(OSDictionary *dictionary) {
    if (!super::init(dictionary)) {
        return false;
    }
    setName("NativeMtkSystem");
    return true;
}

void NativeMtkSystem::free() {
    __atomic_store_n(&_stopping, 1u, __ATOMIC_RELEASE);
    if (_cpufreqMap)  { _cpufreqMap->release();  _cpufreqMap = nullptr; }
    if (_infracfgMap) { _infracfgMap->release(); _infracfgMap = nullptr; }
    if (_efuseMap)    { _efuseMap->release();    _efuseMap = nullptr; }
    if (_lvtsMap)     { _lvtsMap->release();     _lvtsMap = nullptr; }
    if (_toprguMap)   { _toprguMap->release();   _toprguMap = nullptr; }
    super::free();
}

void NativeMtkSystem::publishTelemetry(const MtkLvtsSnapshot &snap) {
    if (snap.valid_mask != 0u) {
        __atomic_store_n(&native_mtk_system_max_temp_mc, snap.max_temp_mc, __ATOMIC_RELEASE);
        setProperty("MTKMaxTempMilliC",
                    static_cast<unsigned long long>(static_cast<uint32_t>(snap.max_temp_mc)), 32);
        if (OSArray *arr = OSArray::withCapacity(MTK_LVTS_TOTAL_SENSORS)) {
            for (uint32_t i = 0u; i < MTK_LVTS_TOTAL_SENSORS; ++i) {
                if (OSNumber *num = OSNumber::withNumber(
                        static_cast<unsigned long long>(static_cast<uint32_t>(snap.temps_mc[i])), 32)) {
                    arr->setObject(num);
                    num->release();
                }
            }
            setProperty("MTKLvtsTemperaturesMilliC", arr);
            arr->release();
        }
    }
    if (_domLittle.present && _cpufreqMap) {
        auto *base = reinterpret_cast<volatile uint8_t *>(_cpufreqMap->getVirtualAddress());
        const uint32_t khz = mtk_cpufreq_read_cur_khz(base + MTK_CPUFREQ_LITTLE_OFF, &_domLittle);
        __atomic_store_n(&native_mtk_system_little_khz, khz, __ATOMIC_RELEASE);
        setProperty("MTKLittleFreqKHz", static_cast<unsigned long long>(khz), 32);
    }
    if (_domBig.present && _cpufreqMap) {
        auto *base = reinterpret_cast<volatile uint8_t *>(_cpufreqMap->getVirtualAddress());
        const uint32_t khz = mtk_cpufreq_read_cur_khz(base + MTK_CPUFREQ_BIG_OFF, &_domBig);
        __atomic_store_n(&native_mtk_system_big_khz, khz, __ATOMIC_RELEASE);
        setProperty("MTKBigFreqKHz", static_cast<unsigned long long>(khz), 32);
    }
    if (_dvfsOptIn && _domBig.present && _cpufreqMap && snap.valid_mask != 0u) {
        const bool nextThrottle = mtk_thermal_throttle_step(snap.max_temp_mc, _throttled);
        if (nextThrottle != _throttled) {
            _throttled = nextThrottle;
            native_mtk_system_stats[7] = _throttled ? 1 : 0;
            auto *bigBase = reinterpret_cast<volatile uint8_t *>(_cpufreqMap->getVirtualAddress()) +
                            MTK_CPUFREQ_BIG_OFF;
            // LUT is descending on MT6789 (index 0 = max OPP, nr_opp-1 = min OPP).
            const uint32_t targetIdx = _throttled ? (_domBig.nr_opp / 2u) : 0u;
            (void)mtk_cpufreq_set_opp(bigBase, &_domBig, targetIdx);
            IOLog("NativeMtkSystem: thermal throttle=%u (max=%d mC, BIG=%u kHz)\n",
                  _throttled ? 1u : 0u, snap.max_temp_mc, _domBig.cur_khz);
        }
    }
}

void NativeMtkSystem::pollThreadEntry(void *arg, wait_result_t) {
    NativeMtkSystem *self = static_cast<NativeMtkSystem *>(arg);
    if (self) {
        self->pollLoop();
        self->release();
    }
    thread_terminate(current_thread());
}

void NativeMtkSystem::pollLoop() {
    while (__atomic_load_n(&_stopping, __ATOMIC_ACQUIRE) == 0u) {
        MtkLvtsSnapshot snap{};
        const uint32_t validCount = mtk_lvts_sample_all(&_lvts, &snap);
        native_mtk_system_stats[2] = static_cast<int32_t>(validCount);
        publishTelemetry(snap);
        if (_diag) {
            IOLog("NativeMtkSystem[DIAG]: lvts_n=%u max=%d mC little=%u kHz big=%u kHz nvram_sync=%u\n",
                  validCount, snap.max_temp_mc,
                  native_mtk_system_little_khz, native_mtk_system_big_khz,
                  native_mtk_system_nvram_syncs);
        }
        IOSleep(_pollMs);
    }
}

bool NativeMtkSystem::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }

    uint32_t panicReset = 0u;
    uint32_t lvtsEn = 1u;
    uint32_t dvfsEn = 0u;
    uint32_t vibrEn = 1u;
    uint32_t diagEn = 0u;
    uint32_t pollMs = 2000u;
    PE_parse_boot_argn("mtk-panic-reset", &panicReset, sizeof(panicReset));
    PE_parse_boot_argn("mtk-lvts", &lvtsEn, sizeof(lvtsEn));
    PE_parse_boot_argn("mtk-dvfs", &dvfsEn, sizeof(dvfsEn));
    PE_parse_boot_argn("mtk-vibr", &vibrEn, sizeof(vibrEn));
    PE_parse_boot_argn("mtk-system-diag", &diagEn, sizeof(diagEn));
    PE_parse_boot_argn("mtk-thermal-poll-ms", &pollMs, sizeof(pollMs));
    if (pollMs < 500u) pollMs = 500u;
    if (pollMs > 60000u) pollMs = 60000u;
    _pollMs = pollMs;
    _dvfsOptIn = (dvfsEn != 0u);
    _diag = (diagEn != 0u);

    // 1. Gate all MT6789 SoC MMIO (TOPRGU, LVTS, cpufreq-hw@0x0011B000, VIBR) on verified
    //    MT6789 PMIC wrapper presence (INIT_DONE2==1). On QEMU virt, unassigned PCIe MMIO reads
    //    0x00000000 and 0x0011B000 overlaps AAVMF_CODE.fd flash; keeping PSCI PE_halt_restart +
    //    NativeMtkNvramController active at stage=2 avoids touching any MTK MMIO on QEMU.
    const bool mtkHw = mtk_pwrap_available();
    volatile uint8_t *toprgu = nullptr;
    bool hasToprgu = false;
    if (mtkHw) {
        _toprguMap = mapDeviceMmio(MTK_TOPRGU_PHYS, MTK_TOPRGU_SIZE);
        toprgu = _toprguMap
            ? reinterpret_cast<volatile uint8_t *>(_toprguMap->getVirtualAddress()) : nullptr;
        hasToprgu = mtk_sys_toprgu_probe(toprgu);
    }
    gResetCtx.toprgu = hasToprgu ? toprgu : nullptr;
    gResetCtx.toprgu_present = hasToprgu ? 1u : 0u;
    gResetCtx.allow_panic_reset = (panicReset != 0u) ? 1u : 0u;
    gResetCtx.smc = &psciSmcCall;
    native_mtk_system_stats[4] = hasToprgu ? 1 : 0;

    if (PE_halt_restart != &mtkSystemHaltRestart) {
        gPrevHaltRestart = PE_halt_restart;
        PE_halt_restart = &mtkSystemHaltRestart;
    }

    // 2. Probe MT6358/MT6366 Vibrator LDO (VIBR) via shared mtk_pwrap_*.
    if (vibrEn != 0u && mtkHw) {
        if (!gVibrLock) gVibrLock = IOLockAlloc();
        gVibrPresent = (gVibrLock != nullptr);
    }
    native_mtk_system_stats[5] = gVibrPresent ? 1 : 0;

    // 3. Probe MT6789 LVTS Thermal Controller (13 sensors) with QEMU dead-bus guard.
    if (lvtsEn != 0u && mtkHw && hasToprgu) {
        _lvtsMap = mapDeviceMmio(MTK_LVTS_PHYS, MTK_LVTS_SIZE);
        _efuseMap = mapDeviceMmio(MTK_EFUSE_PHYS, MTK_EFUSE_SIZE);
        _infracfgMap = mapDeviceMmio(MTK_INFRACFG_AO_PHYS, MTK_INFRACFG_AO_SIZE);
        if (_lvtsMap && _efuseMap && _infracfgMap) {
            _lvts.lvts = reinterpret_cast<volatile uint8_t *>(_lvtsMap->getVirtualAddress());
            _lvts.efuse = reinterpret_cast<volatile uint8_t *>(_efuseMap->getVirtualAddress());
            _lvts.infracfg = reinterpret_cast<volatile uint8_t *>(_infracfgMap->getVirtualAddress());
            _lvts.delay_us = &sysDelayUs;
            (void)mtk_lvts_init(&_lvts);
        }
    }
    native_mtk_system_stats[1] = static_cast<int32_t>(_lvts.ctrl_online_mask);

    // 4. Probe MT6789 mtk-cpufreq-hw (LITTLE + BIG clusters) ONLY on verified MT6789 silicon.
    uint32_t cpufreqMask = 0u;
    if (mtkHw && hasToprgu) {
        _cpufreqMap = mapDeviceMmio(MTK_CPUFREQ_HW_PAGE_PHYS, MTK_CPUFREQ_HW_PAGE_SIZE);
        if (_cpufreqMap) {
            auto *base = reinterpret_cast<volatile uint8_t *>(_cpufreqMap->getVirtualAddress());
            if (mtk_cpufreq_domain_probe(base + MTK_CPUFREQ_LITTLE_OFF, &_domLittle)) {
                cpufreqMask |= 1u;
            }
            if (mtk_cpufreq_domain_probe(base + MTK_CPUFREQ_BIG_OFF, &_domBig)) {
                cpufreqMask |= 2u;
            }
        }
    }
    native_mtk_system_stats[3] = static_cast<int32_t>(cpufreqMask);

    setProperty("Built-In", kOSBooleanTrue);
    setProperty("MTKRebootSupported", kOSBooleanTrue);
    setProperty("MTKToprguPresent", hasToprgu ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("MTKVibratorAvailable", gVibrPresent ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("MTKLvtsOnlineMask", static_cast<unsigned long long>(_lvts.ctrl_online_mask), 32);
    setProperty("MTKLvtsGoldenTempC", static_cast<unsigned long long>(static_cast<uint32_t>(_lvts.golden_temp)), 32);
    setProperty("MTKCpuFreqDomains", static_cast<unsigned long long>(cpufreqMask), 32);
    setProperty("MTKNvramBacked", native_mtk_system_stats[6] ? kOSBooleanTrue : kOSBooleanFalse);

    if (_lvts.initialized || cpufreqMask != 0u) {
        MtkLvtsSnapshot initial{};
        const uint32_t n = mtk_lvts_sample_all(&_lvts, &initial);
        native_mtk_system_stats[2] = static_cast<int32_t>(n);
        publishTelemetry(initial);

        retain();
        thread_t th = THREAD_NULL;
        if (kernel_thread_start(&NativeMtkSystem::pollThreadEntry, this, &th) == KERN_SUCCESS) {
            thread_deallocate(th);
        } else {
            release();
        }
        native_mtk_system_stage = 3u;
    } else {
        native_mtk_system_stage = 2u;
    }
    native_mtk_system_stats[0] = static_cast<int32_t>(native_mtk_system_stage);

    IOLog("NativeMtkSystem: online stage=%u toprgu=%u lvts=0x%x cpufreq=0x%x vibr=%u nvram=%d\n",
          native_mtk_system_stage, hasToprgu ? 1u : 0u,
          _lvts.ctrl_online_mask, cpufreqMask, gVibrPresent ? 1u : 0u,
          native_mtk_system_stats[6]);

    registerService();
    return true;
}

#undef super

/* ============================================================================
 * Exported C helpers (called by NativeMtkSystemInit.cpp & future callers)
 * ============================================================================ */
extern "C" IONVRAMController *native_mtk_nvram_allocate(void) {
    return new NativeMtkNvramController;
}

extern "C" IOService *native_mtk_system_allocate(void) {
    return new NativeMtkSystem;
}

extern "C" bool mtk_system_set_reboot_mode(uint32_t mode) {
    return gResetCtx.toprgu_present ? mtk_sys_set_reboot_mode(gResetCtx.toprgu, mode) : false;
}

extern "C" bool mtk_system_haptic_pulse(uint32_t duration_ms, uint32_t mv) {
    if (!gVibrPresent || !gVibrLock) return false;
    const uint32_t clamped = mtk_vibr_clamp_duration_ms(duration_ms);
    if (clamped == 0u) return false;
    if (mv == 0u) mv = MTK_VIBR_DEFAULT_MV;

    IOLockLock(gVibrLock);
    const bool okOn = mtk_vibr_set_enabled(&mtk_pwrap_read16, &mtk_pwrap_write16, true, mv);
    if (okOn) {
        IOSleep(clamped);
        (void)mtk_vibr_set_enabled(&mtk_pwrap_read16, &mtk_pwrap_write16, false, mv);
    }
    IOLockUnlock(gVibrLock);
    return okOn;
}

extern "C" int32_t mtk_system_get_max_temp_mc(void) {
    return __atomic_load_n(&native_mtk_system_max_temp_mc, __ATOMIC_ACQUIRE);
}
