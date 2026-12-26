// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789 / Helio G99) PMIC Wrapper driver.
//
// Serializes all kernel accesses to MT6358/MT6366 PMIC registers over
// pwrap@10026000 SWINF2 (PWRAP_CAP_ARB layout, verified against EDK2
// MT6789Pkg/Library/PmicWrapperImplLib and Linux mtk-pmic-wrap.c):
//   INIT_DONE2   = +0x000  (1 when bootloader/LK initialized PWRAP)
//   WACS2_CMD    = +0x880  (write: BIT(29) | reg, read: reg)
//   SWINF2_WDATA = +0x884  (16-bit write payload)
//   SWINF2_RDATA = +0x894  (16-bit read payload)
//   WACS2_VLDCLR = +0x8A4  (write 1 to clear WFVLDCLR)
//   WACS2_STA    = +0x8A8  (FSM = (sta >> 1) & 0x7: 0=IDLE, 6=WFVLDCLR)
//
// Zero static C++ constructors (0 __DATA,__mod_init_func) so early callers
// like ArmDTPlatform::getGMTTimeOfDay() can use mtk_pwrap_read16() safely
// before late board probes run.

#include "MtkPwrap.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <stdint.h>

extern "C" {
volatile uint32_t native_mtk_pwrap_stats[8] = {};
}

namespace {

constexpr uint64_t kPwrapPhysBase = 0x10026000ULL;
constexpr uint64_t kPwrapMmioSize = 0x1000ULL;

// Verified MT6789 SWINF2 ARB register offsets.
constexpr uint32_t kRegInitDone2   = 0x000u;
constexpr uint32_t kRegWacs2Cmd    = 0x880u;
constexpr uint32_t kRegSwinf2Wdata = 0x884u;
constexpr uint32_t kRegSwinf2Rdata = 0x894u;
constexpr uint32_t kRegWacs2Vldclr = 0x8A4u;
constexpr uint32_t kRegWacs2Sta    = 0x8A8u;

// SWINF2 command / status fields (mtk-pmic-wrap.c:1543-1545, PmicWrapperDxe.c:80-84).
constexpr uint32_t kCmdWriteBit    = (1u << 29);
constexpr uint32_t kFsmShift       = 1u;
constexpr uint32_t kFsmMask        = 0x7u;
constexpr uint32_t kFsmIdle        = 0u;
constexpr uint32_t kFsmWfvldclr    = 6u;

// Bounded polling timeouts (microseconds). Typical SWINF2 transfer is 1-5 us.
constexpr uint32_t kInitWaitUs     = 50000u;
constexpr uint32_t kFsmTimeoutUs   = 2000u;

// Init state machine: 0=uninit, 1=initializing, 2=ready, 3=unavailable.
constexpr uint32_t kStateUninit    = 0u;
constexpr uint32_t kStateIniting   = 1u;
constexpr uint32_t kStateReady     = 2u;
constexpr uint32_t kStateUnavail   = 3u;

struct MmioWindow {
    IOMemoryMap *map;
    volatile uint32_t *va;
};

volatile uint32_t gInitState = kStateUninit;
IOSimpleLock *gLock = nullptr;
MmioWindow gPwrap = {};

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

inline uint32_t readFsm(volatile uint32_t *base, uint32_t *rawSta) {
    const uint32_t sta = rd32(base, kRegWacs2Sta);
    if (rawSta != nullptr) {
        *rawSta = sta;
    }
    return (sta >> kFsmShift) & kFsmMask;
}

bool waitForFsm(volatile uint32_t *base, uint32_t wantedFsm, uint32_t *lastFsm) {
    for (uint32_t i = 0u; i < kFsmTimeoutUs; ++i) {
        uint32_t raw = 0u;
        const uint32_t fsm = readFsm(base, &raw);
        if (lastFsm != nullptr) {
            *lastFsm = fsm;
        }
        if (raw == 0xFFFFFFFFu) {
            return false;
        }
        if (fsm == wantedFsm) {
            return true;
        }
        IODelay(1u);
    }
    return false;
}

bool prepareIdleLocked(volatile uint32_t *base, uint32_t *lastFsm) {
    uint32_t raw = 0u;
    const uint32_t fsm = readFsm(base, &raw);
    if (raw == 0xFFFFFFFFu) {
        if (lastFsm != nullptr) {
            *lastFsm = kFsmMask;
        }
        return false;
    }
    // Drain any stale valid-clear state left by bootloader or interrupted reader.
    if (fsm == kFsmWfvldclr) {
        wr32(base, kRegWacs2Vldclr, 1u);
    }
    return waitForFsm(base, kFsmIdle, lastFsm);
}

bool ensureInit() {
    uint32_t st = __atomic_load_n(&gInitState, __ATOMIC_ACQUIRE);
    if (st == kStateReady) {
        return true;
    }
    if (st == kStateUnavail) {
        return false;
    }

    uint32_t expected = kStateUninit;
    if (__atomic_compare_exchange_n(
            &gInitState, &expected, kStateIniting, false,
            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        bool ok = false;
        IOSimpleLock *lock = IOSimpleLockAlloc();
        IODeviceMemory *mem =
            lock ? IODeviceMemory::withRange(kPwrapPhysBase, kPwrapMmioSize) : nullptr;
        IOMemoryMap *map =
            mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (mem != nullptr) {
            mem->release();
        }
        if (lock != nullptr && map != nullptr) {
            volatile uint32_t *va =
                reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
            if (va != nullptr) {
                const uint32_t initDone = rd32(va, kRegInitDone2);
                const uint32_t sta = rd32(va, kRegWacs2Sta);
                native_mtk_pwrap_stats[0] = initDone;
                native_mtk_pwrap_stats[1] = sta;
                // On real MT6789 hardware LK leaves INIT_DONE2 == 1.
                // On QEMU or uninitialized MMIO this reads 0 or 0xFFFFFFFF.
                if (initDone == 1u && sta != 0xFFFFFFFFu) {
                    gLock = lock;
                    gPwrap.map = map;
                    gPwrap.va = va;
                    ok = true;
                }
            }
        }
        if (!ok) {
            if (map != nullptr) {
                map->release();
            }
            if (lock != nullptr) {
                IOSimpleLockFree(lock);
            }
        }
        const uint32_t finalState = ok ? kStateReady : kStateUnavail;
        native_mtk_pwrap_stats[2] = finalState;
        __atomic_store_n(&gInitState, finalState, __ATOMIC_RELEASE);
        return ok;
    }

    for (uint32_t i = 0u; i < kInitWaitUs; ++i) {
        st = __atomic_load_n(&gInitState, __ATOMIC_ACQUIRE);
        if (st == kStateReady) {
            return true;
        }
        if (st == kStateUnavail) {
            return false;
        }
        IODelay(1u);
    }
    return false;
}

inline void bumpStat(unsigned idx) {
    __atomic_fetch_add(&native_mtk_pwrap_stats[idx], 1u, __ATOMIC_RELAXED);
}

inline void recordFail(bool isWrite, uint32_t fsm, uint16_t reg) {
    const uint32_t code =
        (isWrite ? (1u << 31) : 0u) | ((fsm & 0xFFu) << 16) | static_cast<uint32_t>(reg);
    __atomic_store_n(&native_mtk_pwrap_stats[7], code, __ATOMIC_RELAXED);
}

}  // namespace

extern "C" bool mtk_pwrap_available(void) {
    return ensureInit();
}

extern "C" bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val) {
    if (out_val == nullptr || !ensureInit()) {
        return false;
    }
    volatile uint32_t *base = gPwrap.va;
    uint32_t lastFsm = kFsmMask;
    bool ok = false;
    uint16_t value = 0u;

    const IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gLock);
    if (prepareIdleLocked(base, &lastFsm)) {
        wr32(base, kRegWacs2Cmd, static_cast<uint32_t>(reg));
        if (waitForFsm(base, kFsmWfvldclr, &lastFsm)) {
            value = static_cast<uint16_t>(rd32(base, kRegSwinf2Rdata) & 0xFFFFu);
            wr32(base, kRegWacs2Vldclr, 1u);
            ok = true;
        }
    }
    IOSimpleLockUnlockEnableInterrupt(gLock, istate);

    if (ok) {
        *out_val = value;
        bumpStat(3u);
    } else {
        bumpStat(4u);
        recordFail(false, lastFsm, reg);
    }
    return ok;
}

extern "C" bool mtk_pwrap_write16(uint16_t reg, uint16_t val) {
    if (!ensureInit()) {
        return false;
    }
    volatile uint32_t *base = gPwrap.va;
    uint32_t lastFsm = kFsmMask;
    bool ok = false;

    const IOInterruptState istate = IOSimpleLockLockDisableInterrupt(gLock);
    if (prepareIdleLocked(base, &lastFsm)) {
        wr32(base, kRegSwinf2Wdata, static_cast<uint32_t>(val));
        wr32(base, kRegWacs2Cmd, kCmdWriteBit | static_cast<uint32_t>(reg));
        if (waitForFsm(base, kFsmIdle, &lastFsm)) {
            ok = true;
        }
    }
    IOSimpleLockUnlockEnableInterrupt(gLock, istate);

    if (ok) {
        bumpStat(5u);
    } else {
        bumpStat(6u);
        recordFail(true, lastFsm, reg);
    }
    return ok;
}
