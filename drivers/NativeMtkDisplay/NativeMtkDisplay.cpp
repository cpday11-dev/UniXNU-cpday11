// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789) Native Display Engine Driver:
//   - MMSYS@14000000 dead-bus & clock-gate guard (safe on QEMU & silicon)
//   - DISP_OVL0@14005000 / DISP_OVL0_2L@14006000 active scanout discovery
//   - Hardware OVL constant-alpha bypass (AEN=0, ALPHA=0xFF, CONST_BLEND=1)
//   - Atomic scanout address flip via DISP_MUTEX0@14001000 shadow commit
//   - Hardware VSync / frame-done status hook via DISP_RDMA0@14007000 + DSI0@14013000
//   - IL79505A DSI0 LP sleep/wake (0x28/0x10 <-> 0x11/0x29) hook
//
// Built with zero __DATA,__mod_init_func (stripped & deferred via
// NativeMtkDisplayInit.cpp) and zero floating-point arithmetic.

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "MtkDispHw.h"

extern "C" {
typedef void (*mtk_disp_vsync_cb_t)(void *ctx, uint64_t seq, uint64_t timestamp_ns);

volatile int32_t native_mtk_display_stage = 0;
volatile int32_t native_mtk_display_stats[16] = {0};

bool native_mtk_display_probe_hw_alive(void);
bool native_mtk_display_start(IOService *provider);
bool native_mtk_display_available(void);
bool native_mtk_display_alpha_bypass_active(void);
int native_mtk_display_set_alpha_bypass(bool enable);
int native_mtk_display_flip_scanout(uint64_t phys_addr, uint32_t stride_bytes, uint32_t fourcc);
uint64_t native_mtk_display_current_scanout_addr(void);
int native_mtk_display_wait_vsync(uint32_t timeout_us);
void native_mtk_display_vsync_state(uint64_t *out_seq, uint64_t *out_timestamp_ns);
void native_mtk_display_register_vsync_cb(mtk_disp_vsync_cb_t cb, void *ctx);
int native_mtk_display_set_power(bool on);
}

namespace {

static inline void dispBarrier(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

struct MtkDispMappedRegs {
    IOMemoryDescriptor *desc[MTK_DISP_BLK_COUNT];
    IOMemoryMap *map[MTK_DISP_BLK_COUNT];
    volatile uint32_t *base[MTK_DISP_BLK_COUNT];
};

static uint32_t xnuRead32(void *ctx, MtkDispBlock blk, uint32_t off) {
    const MtkDispMappedRegs *regs = static_cast<const MtkDispMappedRegs *>(ctx);
    if (!regs || blk >= MTK_DISP_BLK_COUNT || !regs->base[blk] ||
        (off & 3u) != 0u || off >= MTK_DISP_MMIO_SIZE) {
        return 0xFFFFFFFFu;
    }
    const uint32_t val = regs->base[blk][off >> 2];
    __asm__ volatile("dsb ld" ::: "memory");
    return val;
}

static void xnuWrite32(void *ctx, MtkDispBlock blk, uint32_t off, uint32_t val) {
    const MtkDispMappedRegs *regs = static_cast<const MtkDispMappedRegs *>(ctx);
    if (!regs || blk >= MTK_DISP_BLK_COUNT || !regs->base[blk] ||
        (off & 3u) != 0u || off >= MTK_DISP_MMIO_SIZE) {
        return;
    }
    dispBarrier();
    regs->base[blk][off >> 2] = val;
    dispBarrier();
}

static void xnuDelayUs(void *, uint32_t us) {
    if (us > 0u) {
        IODelay(us);
    }
}

static void xnuSleepMs(void *, uint32_t ms) {
    if (ms > 0u) {
        IOSleep(ms);
    }
}

static uint64_t nowNs(void) {
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

}  // namespace

class NativeMtkDisplay;

namespace {
NativeMtkDisplay *gDisplayInstance = nullptr;
mtk_disp_vsync_cb_t gVsyncCb = nullptr;
void *gVsyncCbCtx = nullptr;
volatile uint64_t gVsyncSeq = 0ULL;
volatile uint64_t gVsyncTimestampNs = 0ULL;

static const uint64_t kBlockPhys[MTK_DISP_BLK_COUNT] = {
    MTK_MMSYS_PHYS,
    MTK_DISP_MUTEX0_PHYS,
    MTK_DISP_OVL0_PHYS,
    MTK_DISP_OVL0_2L_PHYS,
    MTK_DISP_RDMA0_PHYS,
    MTK_DSI0_PHYS,
};
}  // namespace

class NativeMtkDisplay : public IOService {
    OSDeclareDefaultStructors(NativeMtkDisplay);

private:
    MtkDispMappedRegs regs_{};
    MtkDispHwState hw_{};
    IOLock *hwLock_ = nullptr;
    IOWorkLoop *workLoop_ = nullptr;
    IOTimerEventSource *vsyncTimer_ = nullptr;
    bool dsiSleepEnabled_ = false;
    bool diagEnabled_ = false;
    bool ready_ = false;

    bool mapBlock(MtkDispBlock blk) {
        if (blk >= MTK_DISP_BLK_COUNT) {
            return false;
        }
        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kBlockPhys[blk]),
            MTK_DISP_MMIO_SIZE,
            kIODirectionInOut);
        if (!desc) {
            return false;
        }
        IOMemoryMap *map = desc->map(kIOMapInhibitCache);
        if (!map) {
            desc->release();
            return false;
        }
        regs_.desc[blk] = desc;
        regs_.map[blk] = map;
        regs_.base[blk] = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        hw_.block_present[blk] = (regs_.base[blk] != nullptr);
        return hw_.block_present[blk];
    }

    void unmapAll(void) {
        for (unsigned i = 0u; i < MTK_DISP_BLK_COUNT; ++i) {
            hw_.block_present[i] = false;
            regs_.base[i] = nullptr;
            OSSafeReleaseNULL(regs_.map[i]);
            OSSafeReleaseNULL(regs_.desc[i]);
        }
    }

    void publishProperties(void) {
        setProperty("compatible", "mediatek,mt6789-disp");
        setProperty("active-ovl",
                    hw_.active_ovl == MTK_DISP_BLK_OVL0 ? "disp_ovl0@14005000"
                                                        : "disp_ovl0_2l@14006000");
        setProperty("active-layer", static_cast<uint64_t>(hw_.active_layer), 32u);
        setProperty("roi-width", static_cast<uint64_t>(hw_.roi_width), 32u);
        setProperty("roi-height", static_cast<uint64_t>(hw_.roi_height), 32u);
        setProperty("scanout-phys", static_cast<uint64_t>(hw_.current_addr), 64u);
        setProperty("scanout-stride", static_cast<uint64_t>(hw_.current_stride), 32u);
        setProperty("alpha-bypass", hw_.alpha_bypass_enabled);
        setProperty("ovl-bypass-shadow", hw_.ovl_bypass_shadow);
        setProperty("dsi-sleep-enabled", dsiSleepEnabled_);
        setProperty("mmsys-cg0", static_cast<uint64_t>(hw_.cg_con0), 32u);
    }

    void updateTelemetry(void) {
        native_mtk_display_stats[0] = native_mtk_display_stage;
        native_mtk_display_stats[1] = static_cast<int32_t>(hw_.active_ovl);
        native_mtk_display_stats[2] = static_cast<int32_t>(hw_.active_layer);
        native_mtk_display_stats[3] = static_cast<int32_t>(hw_.roi_width);
        native_mtk_display_stats[4] = static_cast<int32_t>(hw_.roi_height);
        native_mtk_display_stats[5] = hw_.alpha_bypass_enabled ? 1 : 0;
        native_mtk_display_stats[6] = hw_.ovl_bypass_shadow ? 1 : 0;
        native_mtk_display_stats[7] = hw_.panel_sleeping ? 1 : 0;
        native_mtk_display_stats[8] = static_cast<int32_t>(hw_.flip_count & 0x7FFFFFFFULL);
        native_mtk_display_stats[9] = static_cast<int32_t>(hw_.vsync_count & 0x7FFFFFFFULL);
        native_mtk_display_stats[10] = static_cast<int32_t>(hw_.mutex_timeouts);
        native_mtk_display_stats[11] = static_cast<int32_t>(hw_.dsi_cmd_count);
        native_mtk_display_stats[12] = static_cast<int32_t>(hw_.cg_con0);
        native_mtk_display_stats[13] = static_cast<int32_t>(hw_.current_addr);
    }

    static void vsyncTimerFired(OSObject *owner, IOTimerEventSource *timer) {
        NativeMtkDisplay *self = OSDynamicCast(NativeMtkDisplay, owner);
        if (!self || !self->ready_) {
            return;
        }
        bool fired = false;
        uint64_t seq = 0ULL;
        uint64_t ts = 0ULL;
        IOLockLock(self->hwLock_);
        if (!self->hw_.panel_sleeping) {
            fired = mtk_disp_poll_vsync_once(&self->hw_, nullptr, nullptr);
            if (fired) {
                seq = self->hw_.vsync_count;
                ts = nowNs();
                __atomic_store_n(&gVsyncSeq, seq, __ATOMIC_RELEASE);
                __atomic_store_n(&gVsyncTimestampNs, ts, __ATOMIC_RELEASE);
                self->updateTelemetry();
            }
        }
        IOLockUnlock(self->hwLock_);

        if (fired) {
            mtk_disp_vsync_cb_t cb = __atomic_load_n(&gVsyncCb, __ATOMIC_ACQUIRE);
            void *cbCtx = __atomic_load_n(&gVsyncCbCtx, __ATOMIC_ACQUIRE);
            if (cb) {
                cb(cbCtx, seq, ts);
            }
        }
        if (timer) {
            timer->setTimeoutMS(16u);
        }
    }

public:
    // Explicitly override IOService::init(OSDictionary *) (vtable slot 21 +0xA8),
    // never OSObject::init(void) (slot 13 +0x68).
    bool init(OSDictionary *dict = nullptr) override {
        if (!IOService::init(dict)) {
            return false;
        }
        hw_.ops.read32 = xnuRead32;
        hw_.ops.write32 = xnuWrite32;
        hw_.ops.delay_us = xnuDelayUs;
        hw_.ops.sleep_ms = xnuSleepMs;
        hw_.ops.ctx = &regs_;
        return true;
    }

    bool start(IOService *provider) override {
        if (!IOService::start(provider)) {
            return false;
        }
        native_mtk_display_stage = 1;
        hwLock_ = IOLockAlloc();
        if (!hwLock_) {
            return false;
        }

        uint32_t diag = 0u;
        PE_parse_boot_argn("mtk-disp-diag", &diag, sizeof(diag));
        diagEnabled_ = (diag != 0u);

        uint32_t dsiSleep = 0u;
        PE_parse_boot_argn("mtk-disp-dsi-sleep", &dsiSleep, sizeof(dsiSleep));
        dsiSleepEnabled_ = (dsiSleep != 0u);

        // Stage 1: map ONLY MMSYS@14000000 and verify live clocks before
        // touching any other 0x1400xxxx submodule (safe on QEMU and silicon).
        if (!mapBlock(MTK_DISP_BLK_MMSYS)) {
            native_mtk_display_stage = -1;
            return false;
        }
        const int probeRc = mtk_disp_probe_mmsys(&hw_);
        if (probeRc != MTK_DISP_OK) {
            IOLog("NativeMtkDisplay: MMSYS dead/gated (rc=%d cg0=0x%08x cg1=0x%08x); aborting\n",
                  probeRc, hw_.cg_con0, hw_.cg_con1);
            native_mtk_display_stage = -2;
            unmapAll();
            return false;
        }
        native_mtk_display_stage = 2;

        // Stage 2: map ONLY submodules whose MMSYS CG_CON0 clock bit is enabled (0).
        for (unsigned i = 1u; i < MTK_DISP_BLK_COUNT; ++i) {
            const MtkDispBlock blk = static_cast<MtkDispBlock>(i);
            if (mtk_disp_cg0_block_enabled(hw_.cg_con0, blk)) {
                (void)mapBlock(blk);
            }
        }
        native_mtk_display_stage = 3;

        // Stage 3: discover active OVL0 / OVL0_2L layer matching boot GOP framebuffer.
        const uint64_t hintFb = static_cast<uint64_t>(PE_state.video.v_baseAddr);
        const int ovlRc = mtk_disp_discover_active_ovl(&hw_, hintFb);
        if (ovlRc != MTK_DISP_OK) {
            IOLog("NativeMtkDisplay: no active OVL layer found (rc=%d cg0=0x%08x hint=0x%llx)\n",
                  ovlRc, hw_.cg_con0, static_cast<unsigned long long>(hintFb));
            native_mtk_display_stage = -3;
            unmapAll();
            return false;
        }
        native_mtk_display_stage = 4;

        // Stage 4: opt-in hardware constant-alpha bypass (default 1 when driver enabled).
        uint32_t alphaBypass = 1u;
        PE_parse_boot_argn("mtk-disp-alpha-bypass", &alphaBypass, sizeof(alphaBypass));
        if (alphaBypass != 0u) {
            const int abRc = mtk_disp_ovl_set_alpha_bypass(&hw_, true);
            if (abRc != MTK_DISP_OK) {
                IOLog("NativeMtkDisplay: alpha-bypass failed (rc=%d); keeping SW alpha\n", abRc);
            }
        }
        native_mtk_display_stage = 5;

        // Optional RDMA0/DSI0 VSync monitor timer (opt-in mtk-disp-vsync-poll=1).
        uint32_t vsyncPoll = 0u;
        PE_parse_boot_argn("mtk-disp-vsync-poll", &vsyncPoll, sizeof(vsyncPoll));
        if (vsyncPoll != 0u) {
            workLoop_ = IOWorkLoop::workLoop();
            vsyncTimer_ = IOTimerEventSource::timerEventSource(this, &NativeMtkDisplay::vsyncTimerFired);
            if (workLoop_ && vsyncTimer_ &&
                workLoop_->addEventSource(vsyncTimer_) == kIOReturnSuccess) {
                mtk_disp_rdma_enable_vsync_irq(&hw_, true);
                vsyncTimer_->setTimeoutMS(16u);
            } else {
                OSSafeReleaseNULL(vsyncTimer_);
                OSSafeReleaseNULL(workLoop_);
            }
        }

        ready_ = true;
        native_mtk_display_stage = 6;
        __atomic_store_n(&gDisplayInstance, this, __ATOMIC_RELEASE);
        publishProperties();
        updateTelemetry();
        registerService();

        IOLog("NativeMtkDisplay: ready ovl=%s L%u %ux%u addr=0x%08x stride=%u "
              "alphaBypass=%u shadowBypass=%u dsiSleep=%u cg0=0x%08x\n",
              hw_.active_ovl == MTK_DISP_BLK_OVL0 ? "OVL0" : "OVL0_2L",
              hw_.active_layer, hw_.roi_width, hw_.roi_height,
              hw_.current_addr, hw_.current_stride,
              hw_.alpha_bypass_enabled ? 1u : 0u,
              hw_.ovl_bypass_shadow ? 1u : 0u,
              dsiSleepEnabled_ ? 1u : 0u,
              hw_.cg_con0);
        return true;
    }

    void stop(IOService *provider) override {
        ready_ = false;
        __atomic_store_n(&gDisplayInstance, nullptr, __ATOMIC_RELEASE);
        if (vsyncTimer_) {
            vsyncTimer_->cancelTimeout();
            if (workLoop_) {
                workLoop_->removeEventSource(vsyncTimer_);
            }
            OSSafeReleaseNULL(vsyncTimer_);
        }
        OSSafeReleaseNULL(workLoop_);
        if (hwLock_) {
            IOLockLock(hwLock_);
            unmapAll();
            IOLockUnlock(hwLock_);
            IOLockFree(hwLock_);
            hwLock_ = nullptr;
        } else {
            unmapAll();
        }
        IOService::stop(provider);
    }

    bool isAlphaBypassActive(void) const {
        return ready_ && hw_.alpha_bypass_enabled;
    }

    int setAlphaBypass(bool enable) {
        if (!ready_ || !hwLock_) {
            return MTK_DISP_ERR_UNMAPPED;
        }
        IOLockLock(hwLock_);
        const int rc = mtk_disp_ovl_set_alpha_bypass(&hw_, enable);
        updateTelemetry();
        IOLockUnlock(hwLock_);
        if (rc == MTK_DISP_OK) {
            setProperty("alpha-bypass", hw_.alpha_bypass_enabled);
        }
        return rc;
    }

    int flipScanout(uint64_t physAddr, uint32_t strideBytes, uint32_t fourcc) {
        if (!ready_ || !hwLock_) {
            return MTK_DISP_ERR_UNMAPPED;
        }
        IOLockLock(hwLock_);
        const int rc = mtk_disp_flip_scanout(&hw_, physAddr, strideBytes, fourcc);
        updateTelemetry();
        IOLockUnlock(hwLock_);
        return rc;
    }

    uint64_t currentScanoutAddr(void) {
        if (!ready_ || !hwLock_) {
            return 0ULL;
        }
        IOLockLock(hwLock_);
        const uint64_t addr = static_cast<uint64_t>(hw_.current_addr);
        IOLockUnlock(hwLock_);
        return addr;
    }

    int waitVsync(uint32_t timeoutUs) {
        if (!ready_ || !hwLock_) {
            return MTK_DISP_ERR_UNMAPPED;
        }
        IOLockLock(hwLock_);
        const int rc = mtk_disp_wait_vsync(&hw_, timeoutUs);
        if (rc == MTK_DISP_OK) {
            __atomic_store_n(&gVsyncSeq, hw_.vsync_count, __ATOMIC_RELEASE);
            __atomic_store_n(&gVsyncTimestampNs, nowNs(), __ATOMIC_RELEASE);
        }
        updateTelemetry();
        IOLockUnlock(hwLock_);
        return rc;
    }

    int setPanelPower(bool on) {
        if (!ready_ || !hwLock_) {
            return MTK_DISP_ERR_UNMAPPED;
        }
        if (!dsiSleepEnabled_) {
            return MTK_DISP_OK;
        }
        IOLockLock(hwLock_);
        const int rc = on ? mtk_disp_panel_wake(&hw_) : mtk_disp_panel_sleep(&hw_);
        updateTelemetry();
        IOLockUnlock(hwLock_);
        if (diagEnabled_ || rc != MTK_DISP_OK) {
            IOLog("NativeMtkDisplay: panel %s rc=%d cmds=%u\n",
                  on ? "wake" : "sleep", rc, hw_.dsi_cmd_count);
        }
        return rc;
    }
};

OSDefineMetaClassAndStructors(NativeMtkDisplay, IOService);

// Read-only MMSYS dead-bus probe runnable BEFORE metaclass registration.
extern "C" bool native_mtk_display_probe_hw_alive(void) {
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_MMSYS_PHYS),
        MTK_DISP_MMIO_SIZE,
        kIODirectionIn);
    if (!desc) {
        return false;
    }
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    if (!map) {
        desc->release();
        return false;
    }
    const volatile uint32_t *mm = reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress());
    bool alive = false;
    if (mm) {
        const uint32_t cg0 = mm[MTK_MMSYS_CG_CON0 >> 2];
        const uint32_t cg1 = mm[MTK_MMSYS_CG_CON1 >> 2];
        const uint32_t ovlCon = mm[MTK_MMSYS_OVL_CON >> 2];
        const uint32_t mout0 = mm[MTK_MMSYS_OVL0_MOUT_EN >> 2];
        const uint32_t mout2l = mm[MTK_MMSYS_OVL0_2L_MOUT_EN >> 2];
        __asm__ volatile("dsb ld" ::: "memory");
        alive = mtk_disp_mmsys_probe_alive(cg0, cg1, ovlCon, mout0, mout2l);
    }
    map->release();
    desc->release();
    return alive;
}

extern "C" bool native_mtk_display_start(IOService *provider) {
    if (!provider) {
        return false;
    }
    NativeMtkDisplay *drv = new NativeMtkDisplay;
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

extern "C" bool native_mtk_display_available(void) {
    return __atomic_load_n(&gDisplayInstance, __ATOMIC_ACQUIRE) != nullptr;
}

extern "C" bool native_mtk_display_alpha_bypass_active(void) {
    NativeMtkDisplay *inst = __atomic_load_n(&gDisplayInstance, __ATOMIC_ACQUIRE);
    return inst ? inst->isAlphaBypassActive() : false;
}

extern "C" int native_mtk_display_set_alpha_bypass(bool enable) {
    NativeMtkDisplay *inst = __atomic_load_n(&gDisplayInstance, __ATOMIC_ACQUIRE);
    return inst ? inst->setAlphaBypass(enable) : MTK_DISP_ERR_UNMAPPED;
}

extern "C" int native_mtk_display_flip_scanout(uint64_t phys_addr,
                                               uint32_t stride_bytes,
                                               uint32_t fourcc) {
    NativeMtkDisplay *inst = __atomic_load_n(&gDisplayInstance, __ATOMIC_ACQUIRE);
    return inst ? inst->flipScanout(phys_addr, stride_bytes, fourcc) : MTK_DISP_ERR_UNMAPPED;
}

extern "C" uint64_t native_mtk_display_current_scanout_addr(void) {
    NativeMtkDisplay *inst = __atomic_load_n(&gDisplayInstance, __ATOMIC_ACQUIRE);
    return inst ? inst->currentScanoutAddr() : 0ULL;
}

extern "C" int native_mtk_display_wait_vsync(uint32_t timeout_us) {
    NativeMtkDisplay *inst = __atomic_load_n(&gDisplayInstance, __ATOMIC_ACQUIRE);
    return inst ? inst->waitVsync(timeout_us) : MTK_DISP_ERR_UNMAPPED;
}

extern "C" void native_mtk_display_vsync_state(uint64_t *out_seq, uint64_t *out_timestamp_ns) {
    if (out_seq) {
        *out_seq = __atomic_load_n(&gVsyncSeq, __ATOMIC_ACQUIRE);
    }
    if (out_timestamp_ns) {
        *out_timestamp_ns = __atomic_load_n(&gVsyncTimestampNs, __ATOMIC_ACQUIRE);
    }
}

extern "C" void native_mtk_display_register_vsync_cb(mtk_disp_vsync_cb_t cb, void *ctx) {
    __atomic_store_n(&gVsyncCbCtx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&gVsyncCb, cb, __ATOMIC_RELEASE);
}

extern "C" int native_mtk_display_set_power(bool on) {
    NativeMtkDisplay *inst = __atomic_load_n(&gDisplayInstance, __ATOMIC_ACQUIRE);
    return inst ? inst->setPanelPower(on) : MTK_DISP_ERR_UNMAPPED;
}
