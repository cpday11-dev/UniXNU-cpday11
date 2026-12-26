// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789) NativeMtkTypec IOKit driver for UniXNU
// (iPadOS 17.7.11 / 21H461 arm64).
//
// Drives Unisemipower UPM7610 USB Type-C / USB-PD 2.0/3.0 TCPCi controller
// on I2C5 @ 0x60 (sharing the serialized I2C5 bus exported by NativeMtkCharger),
// sensing active-low IRQ GPIO69 (0x45) read-only via pio@10005000.
//
// Boot arguments:
//   mtk-typec=0|1          Enable NativeMtkTypec bring-up (default: 0 opt-in)
//   mtk-typec-pd=0|1       Enable USB-PD 2.0/3.0 Sink negotiation (default: 1)
//   mtk-typec-max-mv=N     Max negotiated PD voltage in mV (5000..9000, default: 9000)
//   mtk-typec-drp=0|1      Enable DRP toggling vs safe sink-only (default: 0)
//   mtk-typec-otg=0|1      Permit 5V OTG boost when acting as SOURCE (default: 0)
//   mtk-typec-diag=0|1     Verbose UPM7610 & PD telemetry logging (default: 0)

#include "MtkTypecHw.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
// Cross-driver C ABI (weak fallbacks in MtkTypecI2c5Stubs.c; strong defs in
// libNativeMtkCharger.a and libNativeMtkUsb.a).
extern int  mtk_i2c5_read_reg8(uint8_t addr7, uint8_t reg, uint8_t *out);
extern int  mtk_i2c5_write_reg8(uint8_t addr7, uint8_t reg, uint8_t val);
extern int  mtk_charger_set_input_limit_ma(uint32_t ma);
extern int  mtk_charger_set_otg_vbus(bool enable);
extern void native_mtk_usb_vbus(int connected);

// Telemetry counters observable from boot logs or debugger:
//   [0]  stage (0 uninit, 1 disabled, 2 qemu/absent, 3 probe failed, 4 active)
//   [1]  vendor_id | (product_id << 16)
//   [2]  device_id
//   [3]  port_role (0 detached, 1 sink, 2 source, 3 audio, 4 debug)
//   [4]  orientation (0 none, 1 cc1, 2 cc2)
//   [5]  vbus_present (0/1)
//   [6]  vbus_mv
//   [7]  rp_current_ma
//   [8]  pd_state
//   [9]  pd_contract_mv
//   [10] pd_contract_ma
//   [11] applied_ilim_ma
//   [12] irq_count
//   [13] pd_rx_count
//   [14] pd_tx_count
//   [15] hard_reset_count
volatile uint32_t native_mtk_typec_stage = 0u;
volatile int32_t  native_mtk_typec_stats[16] = {};
}

namespace {

static constexpr uint32_t kActivePollMs = 10u;
static constexpr uint32_t kIdlePollMs   = 50u;
static constexpr uint32_t kSyncEveryTicks = 10u; // ~500 ms periodic safety sync

struct PioCtx {
    volatile uint8_t *pio;
};

static int i2c5ReadCb(void *, uint8_t addr7, uint8_t reg, uint8_t *out) {
    return mtk_i2c5_read_reg8(addr7, reg, out);
}

static int i2c5WriteCb(void *, uint8_t addr7, uint8_t reg, uint8_t val) {
    return mtk_i2c5_write_reg8(addr7, reg, val);
}

static uint32_t pioRead32Cb(void *ctx, uint32_t offset) {
    PioCtx *p = static_cast<PioCtx *>(ctx);
    if (!p || !p->pio || offset >= MTK_TYPEC_PIO_SIZE) {
        return UINT32_C(0xFFFFFFFF);
    }
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(p->pio + offset);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static void delayUsCb(void *, uint32_t us) {
    if (us >= 2000u) {
        IOSleep((us + 999u) / 1000u);
    } else if (us > 0u) {
        IODelay(us);
    }
}

static void setInputLimitCb(void *, uint32_t ma) {
    (void)mtk_charger_set_input_limit_ma(ma);
}

static void setOtgVbusCb(void *, bool enable) {
    (void)mtk_charger_set_otg_vbus(enable);
}

static void notifyUsbVbusCb(void *, bool present) {
    native_mtk_usb_vbus(present ? 1 : 0);
}

static const char *orientName(uint8_t orient) {
    switch (orient) {
    case MTK_TYPEC_ORIENT_CC1: return "cc1";
    case MTK_TYPEC_ORIENT_CC2: return "cc2";
    default:                   return "none";
    }
}

static const char *roleName(uint8_t role) {
    switch (role) {
    case MTK_TYPEC_ROLE_SINK:      return "sink";
    case MTK_TYPEC_ROLE_SOURCE:    return "source";
    case MTK_TYPEC_ROLE_AUDIO_ACC: return "audio-accessory";
    case MTK_TYPEC_ROLE_DEBUG_ACC: return "debug-accessory";
    default:                       return "detached";
    }
}

static const char *pdStateName(uint8_t st) {
    switch (st) {
    case MTK_PD_STATE_SNK_WAIT_CAP: return "snk-wait-cap";
    case MTK_PD_STATE_SNK_REQ_SENT: return "snk-req-sent";
    case MTK_PD_STATE_SNK_ACCEPTED: return "snk-accepted";
    case MTK_PD_STATE_SNK_READY:    return "snk-ready";
    case MTK_PD_STATE_SNK_REJECTED: return "snk-rejected";
    default:                        return "idle";
    }
}

static const char *ccStateName(uint8_t cc) {
    switch (cc) {
    case MTK_TYPEC_CC_RA:     return "Ra";
    case MTK_TYPEC_CC_RD:     return "Rd";
    case MTK_TYPEC_CC_RP_DEF: return "Rp-def";
    case MTK_TYPEC_CC_RP_1_5: return "Rp-1.5A";
    case MTK_TYPEC_CC_RP_3_0: return "Rp-3.0A";
    default:                  return "open";
    }
}

static IOLock *gTypecLock = nullptr;

}  // namespace

class NativeMtkTypec : public IOService {
    OSDeclareDefaultStructors(NativeMtkTypec)

public:
    // Override IOService::init(OSDictionary*) at vtable slot 21 (+0xA8).
    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    bool getStateLocked(MtkTypecState *out) const;

private:
    static void pollThreadEntry(void *arg, wait_result_t waitResult);
    void pollLoop();
    void publishTelemetry(const MtkTypecState &st);
    void unmapPio();

    IOMemoryDescriptor *pioDesc = nullptr;
    IOMemoryMap *pioMap = nullptr;
    PioCtx pioCtx = {};
    MtkTypecHw hw = {};
    MtkTypecState cachedState = {};
    bool hasCachedState = false;
    bool diagEnabled = false;
    thread_t pollThread = nullptr;
    volatile uint32_t stopping = 0u;
    volatile uint32_t pollRunning = 0u;
};

static NativeMtkTypec *gActiveTypec = nullptr;

OSDefineMetaClassAndStructors(NativeMtkTypec, IOService)

bool NativeMtkTypec::init(OSDictionary *dictionary) {
    if (!IOService::init(dictionary)) {
        return false;
    }
    pioDesc = nullptr;
    pioMap = nullptr;
    pioCtx.pio = nullptr;
    hasCachedState = false;
    diagEnabled = false;
    pollThread = nullptr;
    stopping = 0u;
    pollRunning = 0u;
    return true;
}

void NativeMtkTypec::unmapPio() {
    pioCtx.pio = nullptr;
    OSSafeReleaseNULL(pioMap);
    OSSafeReleaseNULL(pioDesc);
}

void NativeMtkTypec::free() {
    unmapPio();
    IOService::free();
}

void NativeMtkTypec::publishTelemetry(const MtkTypecState &st) {
    setProperty("cc-orientation", orientName(st.orientation));
    setProperty("port-role", roleName(st.port_role));
    setProperty("pd-state", pdStateName(st.pd_state));
    setProperty("cc1-state", ccStateName(st.cc1_state));
    setProperty("cc2-state", ccStateName(st.cc2_state));
    setProperty("vbus-present", st.vbus_present != 0u);
    setProperty("sourcing-vbus", st.sourcing_vbus != 0u);
    setProperty("vbus-mv", static_cast<uint64_t>(st.vbus_mv), 32);
    setProperty("rp-current-ma", static_cast<uint64_t>(st.rp_current_ma), 32);
    setProperty("pd-contract-mv", static_cast<uint64_t>(st.pd_contract_mv), 32);
    setProperty("pd-contract-ma", static_cast<uint64_t>(st.pd_contract_ma), 32);
    setProperty("applied-ilim-ma", static_cast<uint64_t>(st.applied_ilim_ma), 32);
    setProperty("tcpc-vid", static_cast<uint64_t>(st.vendor_id), 32);
    setProperty("tcpc-pid", static_cast<uint64_t>(st.product_id), 32);
    setProperty("tcpc-did", static_cast<uint64_t>(st.device_id), 32);
    setProperty("irq-count", static_cast<uint64_t>(st.irq_count), 32);
    setProperty("pd-rx-count", static_cast<uint64_t>(st.pd_rx_count), 32);
    setProperty("pd-tx-count", static_cast<uint64_t>(st.pd_tx_count), 32);

    native_mtk_typec_stats[1]  = static_cast<int32_t>(
        static_cast<uint32_t>(st.vendor_id) | (static_cast<uint32_t>(st.product_id) << 16));
    native_mtk_typec_stats[2]  = static_cast<int32_t>(st.device_id);
    native_mtk_typec_stats[3]  = static_cast<int32_t>(st.port_role);
    native_mtk_typec_stats[4]  = static_cast<int32_t>(st.orientation);
    native_mtk_typec_stats[5]  = static_cast<int32_t>(st.vbus_present);
    native_mtk_typec_stats[6]  = static_cast<int32_t>(st.vbus_mv);
    native_mtk_typec_stats[7]  = static_cast<int32_t>(st.rp_current_ma);
    native_mtk_typec_stats[8]  = static_cast<int32_t>(st.pd_state);
    native_mtk_typec_stats[9]  = static_cast<int32_t>(st.pd_contract_mv);
    native_mtk_typec_stats[10] = static_cast<int32_t>(st.pd_contract_ma);
    native_mtk_typec_stats[11] = static_cast<int32_t>(st.applied_ilim_ma);
    native_mtk_typec_stats[12] = static_cast<int32_t>(st.irq_count);
    native_mtk_typec_stats[13] = static_cast<int32_t>(st.pd_rx_count);
    native_mtk_typec_stats[14] = static_cast<int32_t>(st.pd_tx_count);
    native_mtk_typec_stats[15] = static_cast<int32_t>(st.hard_reset_count);
}

bool NativeMtkTypec::start(IOService *provider) {
    if (!IOService::start(provider)) {
        return false;
    }

    uint32_t diagArg = 0u;
    (void)PE_parse_boot_argn("mtk-typec-diag", &diagArg, sizeof(diagArg));
    diagEnabled = (diagArg != 0u);

    MtkTypecConfig cfg = mtk_typec_default_config();
    uint32_t pdArg = 1u;
    if (PE_parse_boot_argn("mtk-typec-pd", &pdArg, sizeof(pdArg))) {
        cfg.pd_enabled = (pdArg != 0u);
    }
    uint32_t maxMvArg = MTK_TYPEC_SAFE_MAX_PD_MV;
    if (PE_parse_boot_argn("mtk-typec-max-mv", &maxMvArg, sizeof(maxMvArg))) {
        cfg.max_pd_mv = maxMvArg;
    }
    uint32_t drpArg = 0u;
    if (PE_parse_boot_argn("mtk-typec-drp", &drpArg, sizeof(drpArg))) {
        cfg.drp_enabled = (drpArg != 0u);
    }
    uint32_t otgArg = 0u;
    if (PE_parse_boot_argn("mtk-typec-otg", &otgArg, sizeof(otgArg))) {
        cfg.otg_vbus_allowed = (otgArg != 0u);
    }

    if (!gTypecLock) {
        gTypecLock = IOLockAlloc();
        if (!gTypecLock) {
            return false;
        }
    }

    pioDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_TYPEC_PIO_PHYS),
        static_cast<IOByteCount>(MTK_TYPEC_PIO_SIZE),
        kIODirectionIn);
    if (!pioDesc) {
        return false;
    }
    pioMap = pioDesc->map(kIOMapInhibitCache);
    if (!pioMap) {
        unmapPio();
        return false;
    }
    pioCtx.pio = reinterpret_cast<volatile uint8_t *>(pioMap->getVirtualAddress());
    if (!pioCtx.pio) {
        unmapPio();
        return false;
    }

    MtkTypecOps ops = {};
    ops.ctx = &pioCtx;
    ops.i2c_read8 = &i2c5ReadCb;
    ops.i2c_write8 = &i2c5WriteCb;
    ops.pio_read32 = &pioRead32Cb;
    ops.delay_us = &delayUsCb;
    ops.on_set_input_limit_ma = &setInputLimitCb;
    ops.on_set_otg_vbus = &setOtgVbusCb;
    ops.on_vbus_notify = &notifyUsbVbusCb;

    mtk_typec_hw_init_struct(&hw, &ops, &cfg);

    if (!mtk_typec_pio_present(&ops)) {
        native_mtk_typec_stage = 2u;
        native_mtk_typec_stats[0] = 2;
        if (diagEnabled) {
            IOLog("NativeMtkTypec: MT6789 PIO absent (QEMU/non-MTK), staying inactive\n");
        }
        unmapPio();
        return false;
    }

    IOLockLock(gTypecLock);
    const int initRc = mtk_typec_init(&hw);
    if (initRc != MTK_TYPEC_OK) {
        IOLockUnlock(gTypecLock);
        native_mtk_typec_stage = 3u;
        native_mtk_typec_stats[0] = 3;
        IOLog("NativeMtkTypec: UPM7610@0x60 init failed (rc=%d; ensure NativeMtkCharger i2c5 is up)\n",
              initRc);
        unmapPio();
        return false;
    }
    cachedState = hw.state;
    hasCachedState = true;
    gActiveTypec = this;
    IOLockUnlock(gTypecLock);

    setProperty("ControllerType", "UPM7610-TCPCI");
    setProperty("Built-In", kOSBooleanTrue);
    publishTelemetry(cachedState);

    native_mtk_typec_stage = 4u;
    native_mtk_typec_stats[0] = 4;

    IOLog("NativeMtkTypec: UPM7610 online (vid=0x%04x pid=0x%04x did=0x%04x "
          "role=%s orient=%s vbus=%u(%umV) rp=%umA pd=%u max_mv=%u)\n",
          static_cast<unsigned>(cachedState.vendor_id),
          static_cast<unsigned>(cachedState.product_id),
          static_cast<unsigned>(cachedState.device_id),
          roleName(cachedState.port_role),
          orientName(cachedState.orientation),
          static_cast<unsigned>(cachedState.vbus_present),
          static_cast<unsigned>(cachedState.vbus_mv),
          static_cast<unsigned>(cachedState.rp_current_ma),
          cfg.pd_enabled ? 1u : 0u,
          static_cast<unsigned>(hw.cfg.max_pd_mv));

    __atomic_store_n(&stopping, 0u, __ATOMIC_RELEASE);
    retain();
    __atomic_store_n(&pollRunning, 1u, __ATOMIC_RELEASE);
    if (kernel_thread_start(&NativeMtkTypec::pollThreadEntry, this, &pollThread) != KERN_SUCCESS) {
        __atomic_store_n(&pollRunning, 0u, __ATOMIC_RELEASE);
        pollThread = nullptr;
        release();
    }

    registerService();
    return true;
}

void NativeMtkTypec::stop(IOService *provider) {
    __atomic_store_n(&stopping, 1u, __ATOMIC_RELEASE);
    for (unsigned i = 0u; i < 40u; ++i) {
        if (__atomic_load_n(&pollRunning, __ATOMIC_ACQUIRE) == 0u) {
            break;
        }
        IOSleep(10);
    }
    if (pollThread) {
        thread_deallocate(pollThread);
        pollThread = nullptr;
    }

    if (gTypecLock) {
        IOLockLock(gTypecLock);
        if (gActiveTypec == this) {
            gActiveTypec = nullptr;
        }
        mtk_typec_shutdown(&hw);
        IOLockUnlock(gTypecLock);
    }

    unmapPio();
    IOService::stop(provider);
}

void NativeMtkTypec::pollThreadEntry(void *arg, wait_result_t) {
    NativeMtkTypec *self = static_cast<NativeMtkTypec *>(arg);
    if (self) {
        self->pollLoop();
        __atomic_store_n(&self->pollRunning, 0u, __ATOMIC_RELEASE);
        self->release();
    }
    thread_terminate(current_thread());
}

void NativeMtkTypec::pollLoop() {
    uint32_t idleTicks = 0u;
    while (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE) == 0u) {
        const bool irqLow = mtk_typec_irq_asserted(&hw);
        bool didWork = false;
        bool stateChanged = false;
        MtkTypecState snap = {};

        if (irqLow || idleTicks >= kSyncEveryTicks) {
            IOLockLock(gTypecLock);
            if (hw.initialized) {
                if (irqLow) {
                    didWork = mtk_typec_handle_irq(&hw);
                }
                if (idleTicks >= kSyncEveryTicks) {
                    (void)mtk_typec_update_cc_and_power(&hw);
                    idleTicks = 0u;
                }
                if (memcmp(&cachedState, &hw.state, sizeof(MtkTypecState)) != 0) {
                    cachedState = hw.state;
                    hasCachedState = true;
                    snap = cachedState;
                    stateChanged = true;
                }
            }
            IOLockUnlock(gTypecLock);
        } else {
            idleTicks += 1u;
        }

        if (stateChanged) {
            publishTelemetry(snap);
            if (diagEnabled) {
                IOLog("NativeMtkTypec: role=%s orient=%s vbus=%u(%umV) rp=%umA "
                      "pd=%s(%umV/%umA) ilim=%umA irq=%u\n",
                      roleName(snap.port_role),
                      orientName(snap.orientation),
                      static_cast<unsigned>(snap.vbus_present),
                      static_cast<unsigned>(snap.vbus_mv),
                      static_cast<unsigned>(snap.rp_current_ma),
                      pdStateName(snap.pd_state),
                      static_cast<unsigned>(snap.pd_contract_mv),
                      static_cast<unsigned>(snap.pd_contract_ma),
                      static_cast<unsigned>(snap.applied_ilim_ma),
                      static_cast<unsigned>(snap.irq_count));
            }
        }

        IOSleep(didWork ? kActivePollMs : kIdlePollMs);
    }
}

bool NativeMtkTypec::getStateLocked(MtkTypecState *out) const {
    if (!out || !hasCachedState) {
        return false;
    }
    *out = cachedState;
    return true;
}

// ============================================================================
// Exported C ABI
// ============================================================================
extern "C" IOService *native_mtk_typec_allocate(void) {
    return OSTypeAlloc(NativeMtkTypec);
}

extern "C" bool mtk_typec_available(void) {
    if (!gTypecLock) {
        return false;
    }
    IOLockLock(gTypecLock);
    const bool avail = (gActiveTypec != nullptr);
    IOLockUnlock(gTypecLock);
    return avail;
}

extern "C" bool mtk_typec_get_state(MtkTypecState *out) {
    if (!out || !gTypecLock) {
        return false;
    }
    IOLockLock(gTypecLock);
    const bool ok = gActiveTypec ? gActiveTypec->getStateLocked(out) : false;
    IOLockUnlock(gTypecLock);
    return ok;
}
