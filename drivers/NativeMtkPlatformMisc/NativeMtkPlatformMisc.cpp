// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789) Platform Miscellaneous Peripherals Driver:
//   - Hardware TRNG entropy seeder (SMCCC TRNG / MTK SiP RNG / trng@1020F000)
//     feeding XNU's PRNG via write_random() with periodic reseed & QEMU guard
//   - AW3641E 2-GPIO rear torch/flash LED (GPIO157 ENM / GPIO158 ENF) with
//     300 ms hardware-safety strobe watchdog timer
//   - GPIO12 Side Switch read-only debounced monitor (non-overlapping with
//     NativeIlitekTouch's GPIO9/GPIO43/EINT9)
//
// Deferred zero-constructor archive (stripped & globalized via
// NativeMtkPlatformMiscInit.cpp), zero FP arithmetic, IOService::init slot 21.

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "MtkMiscHw.h"

extern "C" {
extern int write_random(void *buffer, unsigned int numbytes);
extern boolean_t ml_set_interrupts_enabled(boolean_t enable);

typedef void (*mtk_side_switch_cb_t)(void *ctx, bool pressed);

volatile int32_t native_mtk_misc_stage = 0;
volatile int32_t native_mtk_misc_stats[16] = {0};

bool native_mtk_misc_start(IOService *provider);
bool native_mtk_misc_available(void);
int native_mtk_misc_reseed_entropy(void);
int native_mtk_misc_set_torch(uint32_t mode);
bool native_mtk_misc_side_switch_pressed(void);
void native_mtk_misc_register_switch_cb(mtk_side_switch_cb_t cb, void *ctx);
}

namespace {

static inline void miscBarrier(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

struct MtkMiscMappedRegs {
    IOMemoryDescriptor *spmDesc;
    IOMemoryMap *spmMap;
    volatile uint32_t *spmBase;
    IOMemoryDescriptor *trngDesc;
    IOMemoryMap *trngMap;
    volatile uint32_t *trngBase;
    IOMemoryDescriptor *pioDesc;
    IOMemoryMap *pioMap;
    volatile uint32_t *pioBase;
};

static uint32_t xnuSpmRead32(void *ctx, uint32_t off) {
    const MtkMiscMappedRegs *r = static_cast<const MtkMiscMappedRegs *>(ctx);
    if (!r || !r->spmBase || (off & 3u) != 0u || off >= MTK_MISC_MMIO_SIZE) {
        return 0xFFFFFFFFu;
    }
    const uint32_t v = r->spmBase[off >> 2];
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static uint32_t xnuTrngRead32(void *ctx, uint32_t off) {
    const MtkMiscMappedRegs *r = static_cast<const MtkMiscMappedRegs *>(ctx);
    if (!r || !r->trngBase || (off & 3u) != 0u || off >= MTK_MISC_MMIO_SIZE) {
        return 0xFFFFFFFFu;
    }
    const uint32_t v = r->trngBase[off >> 2];
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static void xnuTrngWrite32(void *ctx, uint32_t off, uint32_t val) {
    const MtkMiscMappedRegs *r = static_cast<const MtkMiscMappedRegs *>(ctx);
    if (!r || !r->trngBase || (off & 3u) != 0u || off >= MTK_MISC_MMIO_SIZE) {
        return;
    }
    miscBarrier();
    r->trngBase[off >> 2] = val;
    miscBarrier();
}

static uint32_t xnuPioRead32(void *ctx, uint32_t off) {
    const MtkMiscMappedRegs *r = static_cast<const MtkMiscMappedRegs *>(ctx);
    if (!r || !r->pioBase || (off & 3u) != 0u || off >= MTK_MISC_MMIO_SIZE) {
        return 0xFFFFFFFFu;
    }
    const uint32_t v = r->pioBase[off >> 2];
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static void xnuPioWrite32(void *ctx, uint32_t off, uint32_t val) {
    const MtkMiscMappedRegs *r = static_cast<const MtkMiscMappedRegs *>(ctx);
    if (!r || !r->pioBase || (off & 3u) != 0u || off >= MTK_MISC_MMIO_SIZE) {
        return;
    }
    miscBarrier();
    r->pioBase[off >> 2] = val;
    miscBarrier();
}

static MtkSmcRes xnuSmcCall(void *, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     :
                     : "x4", "x5", "x6", "x7", "memory");
    MtkSmcRes res = { x0, x1, x2, x3 };
    return res;
}

static void xnuDelayUs(void *, uint32_t us) {
    if (us > 0u) {
        IODelay(us);
    }
}

static void xnuIrqLock(void *, uint64_t *saved) {
    const boolean_t prev = ml_set_interrupts_enabled(FALSE);
    if (saved) {
        *saved = prev ? 1ULL : 0ULL;
    }
}

static void xnuIrqUnlock(void *, uint64_t saved) {
    (void)ml_set_interrupts_enabled(saved != 0ULL ? TRUE : FALSE);
}

static const char *trngBackendName(MtkTrngBackend b) {
    switch (b) {
    case MTK_TRNG_BACKEND_SMCCC_TRNG:  return "smccc-trng";
    case MTK_TRNG_BACKEND_MTK_SIP_550: return "mtk-sip-0x550";
    case MTK_TRNG_BACKEND_MTK_SIP_26A: return "mtk-sip-0x26a";
    case MTK_TRNG_BACKEND_MMIO:        return "mmio-1020f000";
    default:                           return "none";
    }
}

}  // namespace

class NativeMtkPlatformMisc;

namespace {
NativeMtkPlatformMisc *gMiscInstance = nullptr;
mtk_side_switch_cb_t gSwitchCb = nullptr;
void *gSwitchCbCtx = nullptr;
}  // namespace

class NativeMtkPlatformMisc : public IOService {
    OSDeclareDefaultStructors(NativeMtkPlatformMisc);

private:
    MtkMiscMappedRegs regs_{};
    MtkMiscHwState hw_{};
    IOLock *hwLock_ = nullptr;
    IOWorkLoop *workLoop_ = nullptr;
    IOTimerEventSource *pollTimer_ = nullptr;
    IOTimerEventSource *flashWatchdog_ = nullptr;
    uint32_t reseedTicks_ = 0u;
    bool torchAllowed_ = false;
    bool switchEnabled_ = false;
    bool diagEnabled_ = false;
    bool ready_ = false;

    bool mapWindow(uint64_t phys, IOMemoryDescriptor **outDesc,
                   IOMemoryMap **outMap, volatile uint32_t **outBase) {
        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(phys),
            MTK_MISC_MMIO_SIZE,
            kIODirectionInOut);
        if (!desc) {
            return false;
        }
        IOMemoryMap *map = desc->map(kIOMapInhibitCache);
        if (!map) {
            desc->release();
            return false;
        }
        *outDesc = desc;
        *outMap = map;
        *outBase = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        return (*outBase != nullptr);
    }

    void unmapAll(void) {
        hw_.silicon_verified = false;
        hw_.trng_mmio_present = false;
        hw_.pio_present = false;
        regs_.spmBase = nullptr;
        regs_.trngBase = nullptr;
        regs_.pioBase = nullptr;
        OSSafeReleaseNULL(regs_.spmMap);
        OSSafeReleaseNULL(regs_.spmDesc);
        OSSafeReleaseNULL(regs_.trngMap);
        OSSafeReleaseNULL(regs_.trngDesc);
        OSSafeReleaseNULL(regs_.pioMap);
        OSSafeReleaseNULL(regs_.pioDesc);
    }

    void updateTelemetry(void) {
        native_mtk_misc_stats[0] = native_mtk_misc_stage;
        native_mtk_misc_stats[1] = static_cast<int32_t>(hw_.trng_backend);
        native_mtk_misc_stats[2] = static_cast<int32_t>(hw_.trng_bytes_read & 0x7FFFFFFFULL);
        native_mtk_misc_stats[3] = static_cast<int32_t>(hw_.trng_rejects);
        native_mtk_misc_stats[4] = hw_.torch_configured ? 1 : 0;
        native_mtk_misc_stats[5] = static_cast<int32_t>(hw_.torch_mode);
        native_mtk_misc_stats[6] = static_cast<int32_t>(hw_.torch_toggles);
        native_mtk_misc_stats[7] = hw_.switch_valid ? 1 : 0;
        native_mtk_misc_stats[8] = hw_.switch_state ? 1 : 0;
        native_mtk_misc_stats[9] = static_cast<int32_t>(hw_.switch_edges);
    }

    void publishProperties(void) {
        setProperty("compatible", "coolpad,cpday11-platform-misc");
        setProperty("trng-backend", trngBackendName(hw_.trng_backend));
        setProperty("trng-bytes-seeded", hw_.trng_bytes_read, 64u);
        setProperty("torch-controller", hw_.torch_configured ? "awinic,aw3641e" : "disabled");
        setProperty("torch-mode", static_cast<uint64_t>(hw_.torch_mode), 32u);
        setProperty("side-switch-gpio", static_cast<uint64_t>(12u), 32u);
        setProperty("side-switch-pressed", hw_.switch_state);
    }

    int reseedLocked(void) {
        if (hw_.trng_backend == MTK_TRNG_BACKEND_NONE) {
            return -1;
        }
        uint8_t buf[64] = {0};
        const size_t got = mtk_trng_read_bytes(&hw_, buf, sizeof(buf));
        if (got < 32u) {
            return -2;
        }
        (void)write_random(buf, static_cast<unsigned int>(got));
        volatile uint8_t *wipe = buf;
        for (size_t i = 0u; i < sizeof(buf); ++i) {
            wipe[i] = 0u;
        }
        return static_cast<int>(got);
    }

    static void flashWatchdogFired(OSObject *owner, IOTimerEventSource *) {
        NativeMtkPlatformMisc *self = OSDynamicCast(NativeMtkPlatformMisc, owner);
        if (!self || !self->ready_ || !self->hwLock_) {
            return;
        }
        IOLockLock(self->hwLock_);
        if (self->hw_.torch_mode == MTK_TORCH_FLASH) {
            (void)mtk_torch_set_mode(&self->hw_, MTK_TORCH_OFF);
            self->updateTelemetry();
        }
        IOLockUnlock(self->hwLock_);
    }

    static void pollTimerFired(OSObject *owner, IOTimerEventSource *timer) {
        NativeMtkPlatformMisc *self = OSDynamicCast(NativeMtkPlatformMisc, owner);
        if (!self || !self->ready_ || !self->hwLock_) {
            return;
        }
        bool swChanged = false;
        bool swPressed = false;
        IOLockLock(self->hwLock_);
        if (self->switchEnabled_ && self->hw_.pio_present) {
            swChanged = mtk_side_switch_poll(&self->hw_, &swPressed);
        }
        self->reseedTicks_ += 1u;
        // Reseed XNU PRNG every ~60 s (3000 * 20 ms = 60 s, or 60 * 1000 ms).
        const uint32_t reseedEvery = self->switchEnabled_ ? 3000u : 60u;
        if (self->hw_.trng_backend != MTK_TRNG_BACKEND_NONE &&
            self->reseedTicks_ >= reseedEvery) {
            self->reseedTicks_ = 0u;
            (void)self->reseedLocked();
        }
        self->updateTelemetry();
        IOLockUnlock(self->hwLock_);

        if (swChanged) {
            if (self->diagEnabled_) {
                IOLog("NativeMtkPlatformMisc: side-switch GPIO12=%u\n", swPressed ? 1u : 0u);
            }
            mtk_side_switch_cb_t cb = __atomic_load_n(&gSwitchCb, __ATOMIC_ACQUIRE);
            void *cbCtx = __atomic_load_n(&gSwitchCbCtx, __ATOMIC_ACQUIRE);
            if (cb) {
                cb(cbCtx, swPressed);
            }
        }
        if (timer) {
            timer->setTimeoutMS(self->switchEnabled_ ? 20u : 1000u);
        }
    }

public:
    // Explicitly override IOService::init(OSDictionary *) (vtable slot 21 +0xA8).
    bool init(OSDictionary *dict = nullptr) override {
        if (!IOService::init(dict)) {
            return false;
        }
        hw_.ops.spm_read32 = xnuSpmRead32;
        hw_.ops.trng_read32 = xnuTrngRead32;
        hw_.ops.trng_write32 = xnuTrngWrite32;
        hw_.ops.pio_read32 = xnuPioRead32;
        hw_.ops.pio_write32 = xnuPioWrite32;
        hw_.ops.smc = xnuSmcCall;
        hw_.ops.delay_us = xnuDelayUs;
        hw_.ops.irq_lock = xnuIrqLock;
        hw_.ops.irq_unlock = xnuIrqUnlock;
        hw_.ops.ctx = &regs_;
        return true;
    }

    bool start(IOService *provider) override {
        if (!IOService::start(provider)) {
            return false;
        }
        native_mtk_misc_stage = 1;
        hwLock_ = IOLockAlloc();
        if (!hwLock_) {
            return false;
        }

        uint32_t diag = 0u;
        PE_parse_boot_argn("mtk-misc-diag", &diag, sizeof(diag));
        diagEnabled_ = (diag != 0u);

        uint32_t smcOpt = 1u;
        PE_parse_boot_argn("mtk-trng-smc", &smcOpt, sizeof(smcOpt));
        hw_.smc_allowed = (smcOpt != 0u);

        uint32_t torchOpt = 1u;
        PE_parse_boot_argn("mtk-torch", &torchOpt, sizeof(torchOpt));
        torchAllowed_ = (torchOpt != 0u);

        uint32_t switchOpt = 1u;
        PE_parse_boot_argn("mtk-side-switch", &switchOpt, sizeof(switchOpt));
        switchEnabled_ = (switchOpt != 0u);

        // Strict read-only MT6789 SPM dead-bus guard BEFORE any MMIO writes or SMCs.
        if (!mapWindow(MTK_SPM_PHYS, &regs_.spmDesc, &regs_.spmMap, &regs_.spmBase) ||
            !mtk_misc_probe_silicon(&hw_)) {
            IOLog("NativeMtkPlatformMisc: QEMU/dead-bus SPM detected; exiting with 0 writes\n");
            native_mtk_misc_stage = -2;
            unmapAll();
            IOLockFree(hwLock_);
            hwLock_ = nullptr;
            return false;
        }

        // Map trng@1020F000 & pio@10005000 (probed with dead-bus guards).
        hw_.trng_mmio_present = mapWindow(MTK_TRNG_PHYS, &regs_.trngDesc, &regs_.trngMap, &regs_.trngBase);
        hw_.pio_present = mapWindow(MTK_PIO_PHYS, &regs_.pioDesc, &regs_.pioMap, &regs_.pioBase);
        native_mtk_misc_stage = 2;

        // 1. Hardware TRNG probe & initial XNU PRNG reseed.
        (void)mtk_trng_probe(&hw_);
        int seeded = 0;
        if (hw_.trng_backend != MTK_TRNG_BACKEND_NONE) {
            seeded = reseedLocked();
        }
        native_mtk_misc_stage = 3;

        // 2. AW3641E 2-GPIO torch setup (stays OFF on boot).
        if (torchAllowed_ && hw_.pio_present) {
            (void)mtk_torch_configure_gpios(&hw_);
        }
        native_mtk_misc_stage = 4;

        // 3. Initial Side Switch (GPIO12) read-only sample.
        if (switchEnabled_ && hw_.pio_present) {
            (void)mtk_side_switch_poll(&hw_, nullptr);
        }

        if (hw_.trng_backend == MTK_TRNG_BACKEND_NONE &&
            !hw_.torch_configured && !hw_.switch_valid) {
            IOLog("NativeMtkPlatformMisc: no live MT6789 misc hardware (QEMU/unmapped); exiting\n");
            native_mtk_misc_stage = -2;
            unmapAll();
            IOLockFree(hwLock_);
            hwLock_ = nullptr;
            return false;
        }

        workLoop_ = IOWorkLoop::workLoop();
        pollTimer_ = IOTimerEventSource::timerEventSource(this, &NativeMtkPlatformMisc::pollTimerFired);
        flashWatchdog_ = IOTimerEventSource::timerEventSource(this, &NativeMtkPlatformMisc::flashWatchdogFired);
        if (workLoop_ && pollTimer_ && flashWatchdog_ &&
            workLoop_->addEventSource(pollTimer_) == kIOReturnSuccess &&
            workLoop_->addEventSource(flashWatchdog_) == kIOReturnSuccess) {
            pollTimer_->setTimeoutMS(switchEnabled_ ? 20u : 1000u);
        } else {
            OSSafeReleaseNULL(flashWatchdog_);
            OSSafeReleaseNULL(pollTimer_);
            OSSafeReleaseNULL(workLoop_);
        }

        ready_ = true;
        native_mtk_misc_stage = 5;
        __atomic_store_n(&gMiscInstance, this, __ATOMIC_RELEASE);
        publishProperties();
        updateTelemetry();
        registerService();

        IOLog("NativeMtkPlatformMisc: ready trng=%s(seeded=%dB) torch=%u switch_gpio12=%u(valid=%u)\n",
              trngBackendName(hw_.trng_backend), seeded,
              hw_.torch_configured ? 1u : 0u,
              hw_.switch_state ? 1u : 0u,
              hw_.switch_valid ? 1u : 0u);
        return true;
    }

    void stop(IOService *provider) override {
        ready_ = false;
        __atomic_store_n(&gMiscInstance, nullptr, __ATOMIC_RELEASE);
        if (flashWatchdog_) {
            flashWatchdog_->cancelTimeout();
            if (workLoop_) {
                workLoop_->removeEventSource(flashWatchdog_);
            }
            OSSafeReleaseNULL(flashWatchdog_);
        }
        if (pollTimer_) {
            pollTimer_->cancelTimeout();
            if (workLoop_) {
                workLoop_->removeEventSource(pollTimer_);
            }
            OSSafeReleaseNULL(pollTimer_);
        }
        OSSafeReleaseNULL(workLoop_);
        if (hwLock_) {
            IOLockLock(hwLock_);
            if (hw_.torch_configured && hw_.torch_mode != MTK_TORCH_OFF) {
                (void)mtk_torch_set_mode(&hw_, MTK_TORCH_OFF);
            }
            unmapAll();
            IOLockUnlock(hwLock_);
            IOLockFree(hwLock_);
            hwLock_ = nullptr;
        } else {
            unmapAll();
        }
        IOService::stop(provider);
    }

    int reseedNow(void) {
        if (!ready_ || !hwLock_) {
            return -1;
        }
        IOLockLock(hwLock_);
        const int rc = reseedLocked();
        updateTelemetry();
        IOLockUnlock(hwLock_);
        if (rc > 0) {
            setProperty("trng-bytes-seeded", hw_.trng_bytes_read, 64u);
        }
        return rc;
    }

    int setTorchMode(uint32_t rawMode) {
        if (!ready_ || !hwLock_ || !hw_.torch_configured || rawMode > MTK_TORCH_FLASH) {
            return -1;
        }
        const MtkTorchMode mode = static_cast<MtkTorchMode>(rawMode);
        IOLockLock(hwLock_);
        const bool ok = mtk_torch_set_mode(&hw_, mode);
        if (ok && flashWatchdog_) {
            if (mode == MTK_TORCH_FLASH) {
                flashWatchdog_->setTimeoutUS(MTK_AW3641E_FLASH_MAX_US);
            } else {
                flashWatchdog_->cancelTimeout();
            }
        }
        updateTelemetry();
        IOLockUnlock(hwLock_);
        if (ok) {
            setProperty("torch-mode", static_cast<uint64_t>(mode), 32u);
        }
        return ok ? 0 : -2;
    }

    bool sideSwitchPressed(void) {
        if (!ready_ || !hwLock_) {
            return false;
        }
        IOLockLock(hwLock_);
        const bool v = hw_.switch_valid && hw_.switch_state;
        IOLockUnlock(hwLock_);
        return v;
    }
};

OSDefineMetaClassAndStructors(NativeMtkPlatformMisc, IOService);

extern "C" bool native_mtk_misc_start(IOService *provider) {
    if (!provider) {
        return false;
    }
    NativeMtkPlatformMisc *drv = new NativeMtkPlatformMisc;
    if (!drv) {
        return false;
    }
    if (!drv->init(nullptr)) {
        drv->release();
        return false;
    }
    if (!drv->attach(provider)) {
        drv->release();
        return false;
    }
    if (!drv->start(provider)) {
        drv->detach(provider);
        drv->release();
        return false;
    }
    return true;
}

extern "C" bool native_mtk_misc_available(void) {
    return __atomic_load_n(&gMiscInstance, __ATOMIC_ACQUIRE) != nullptr;
}

extern "C" int native_mtk_misc_reseed_entropy(void) {
    NativeMtkPlatformMisc *inst = __atomic_load_n(&gMiscInstance, __ATOMIC_ACQUIRE);
    return inst ? inst->reseedNow() : -1;
}

extern "C" int native_mtk_misc_set_torch(uint32_t mode) {
    NativeMtkPlatformMisc *inst = __atomic_load_n(&gMiscInstance, __ATOMIC_ACQUIRE);
    return inst ? inst->setTorchMode(mode) : -1;
}

extern "C" bool native_mtk_misc_side_switch_pressed(void) {
    NativeMtkPlatformMisc *inst = __atomic_load_n(&gMiscInstance, __ATOMIC_ACQUIRE);
    return inst ? inst->sideSwitchPressed() : false;
}

extern "C" void native_mtk_misc_register_switch_cb(mtk_side_switch_cb_t cb, void *ctx) {
    __atomic_store_n(&gSwitchCbCtx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&gSwitchCb, cb, __ATOMIC_RELEASE);
}
