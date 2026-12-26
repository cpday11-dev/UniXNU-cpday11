// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789) Gen95 MD1 Cellular Baseband Modem Driver:
//   - Hardware probe with strict read-only QEMU dead-bus guard (SPM + AP_CCIF0 + DPMAIF)
//   - LK ccci_tag_mem (0xBF5F0000) parser + Gen95 NC/C-SMEM layout + CCIF0 16-queue rings
//   - EL3 BL31 SiP SMC (MTK_SIP_KERNEL_CCCI_CONTROL 0xC2000505) + safe MD1 MTCMOS park/boot
//   - Gen95 HS1/HS2 feature negotiation + CCCI 16 B framer (Control/System/AT/FS/RPC)
//   - DPMAIF v1 + SMEM UL cellular data plane wired to native XNU IFNET_FAMILY_CELLULAR
//     (IFT_CELLULAR / pdp_ip0 raw IPv4/IPv6) when enabled via mtk-modem-net=1
//   - Dual-SIM tray presence (GPIO23 SIM1, GPIO24 SIM2) with 2-sample debounce
//   - BSD character devices (/dev/mtk_at0, /dev/ccci_fs, /dev/ccci_rpc, /dev/ccci_ctrl)
//     + IOKit NativeMtkModemUserClient (selectors 0..7) with admin privilege checks
//
// Deferred zero-constructor archive (stripped & globalized via
// NativeMtkModemInit.cpp), zero FP arithmetic, IOService::init slot 21.

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include <miscfs/devfs/devfs.h>
#include <net/bpf.h>
#include <net/if.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/kpi_mbuf.h>
#include <sys/sockio.h>
#include <sys/uio.h>

extern void clock_get_calendar_microtime(clock_sec_t *secs, clock_usec_t *microsecs);
extern void read_random(void *buffer, unsigned int numBytes);
}

#include "MtkModemAbi.h"
#include "MtkModemHw.h"

extern "C" {
volatile int32_t native_mtk_modem_stage = 0;
volatile int32_t native_mtk_modem_stats[16] = {0};

bool native_mtk_modem_start(IOService *provider);
bool native_mtk_modem_available(void);
uint32_t native_mtk_modem_get_state(void);
uint32_t native_mtk_modem_get_sim_mask(void);
}

namespace {

static inline void modemBarrier(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline uint32_t mmioRead32(volatile uint32_t *base, uint32_t off) {
    if (!base || (off & 3u) != 0u || off >= MTK_MODEM_MMIO_PAGE_SIZE) {
        return 0xFFFFFFFFu;
    }
    const uint32_t v = base[off >> 2];
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static inline void mmioWrite32(volatile uint32_t *base, uint32_t off, uint32_t val) {
    if (!base || (off & 3u) != 0u || off >= MTK_MODEM_MMIO_PAGE_SIZE) {
        return;
    }
    modemBarrier();
    base[off >> 2] = val;
    modemBarrier();
}

struct MtkModemWindow {
    IOMemoryDescriptor *desc;
    IOMemoryMap *map;
    volatile uint32_t *base;
    uint8_t *bytes;
    uint32_t size;
};

struct MtkModemMappedRegs {
    MtkModemWindow spm;
    MtkModemWindow infra;
    MtkModemWindow pio;
    MtkModemWindow ccifAp;
    MtkModemWindow ccifMd;
    MtkModemWindow dpAo;
    MtkModemWindow dpPd;
    MtkModemWindow dpMdMisc;
    MtkModemWindow ncSmem;
};

static uint32_t xnuSpmRead32(void *ctx, uint32_t off) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    return r ? mmioRead32(r->spm.base, off) : 0xFFFFFFFFu;
}
static void xnuSpmWrite32(void *ctx, uint32_t off, uint32_t val) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (r) mmioWrite32(r->spm.base, off, val);
}
static uint32_t xnuInfraRead32(void *ctx, uint32_t off) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    return r ? mmioRead32(r->infra.base, off) : 0xFFFFFFFFu;
}
static void xnuInfraWrite32(void *ctx, uint32_t off, uint32_t val) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (r) mmioWrite32(r->infra.base, off, val);
}
static uint32_t xnuPioRead32(void *ctx, uint32_t off) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    return r ? mmioRead32(r->pio.base, off) : 0xFFFFFFFFu;
}
static uint32_t xnuCcifApRead32(void *ctx, uint32_t off) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    return r ? mmioRead32(r->ccifAp.base, off) : 0xFFFFFFFFu;
}
static void xnuCcifApWrite32(void *ctx, uint32_t off, uint32_t val) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (r) mmioWrite32(r->ccifAp.base, off, val);
}
static uint32_t xnuCcifMdRead32(void *ctx, uint32_t off) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    return r ? mmioRead32(r->ccifMd.base, off) : 0xFFFFFFFFu;
}
static void xnuCcifMdWrite32(void *ctx, uint32_t off, uint32_t val) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (r) mmioWrite32(r->ccifMd.base, off, val);
}
static uint32_t xnuDpAoRead32(void *ctx, uint32_t off) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    return r ? mmioRead32(r->dpAo.base, off) : 0xFFFFFFFFu;
}
static void xnuDpAoWrite32(void *ctx, uint32_t off, uint32_t val) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (r) mmioWrite32(r->dpAo.base, off, val);
}
static uint32_t xnuDpPdRead32(void *ctx, uint32_t off) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    return r ? mmioRead32(r->dpPd.base, off) : 0xFFFFFFFFu;
}
static void xnuDpPdWrite32(void *ctx, uint32_t off, uint32_t val) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (r) mmioWrite32(r->dpPd.base, off, val);
}
static void xnuDpMdMiscWrite32(void *ctx, uint32_t off, uint32_t val) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (r) mmioWrite32(r->dpMdMisc.base, off, val);
}

static void xnuNcSmemRead(void *ctx, uint32_t off, void *dst, uint32_t len) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (!r || !r->ncSmem.bytes || !dst || off > r->ncSmem.size || len > r->ncSmem.size - off) {
        if (dst && len > 0u) memset(dst, 0, len);
        return;
    }
    __asm__ volatile("dsb ld" ::: "memory");
    memcpy(dst, r->ncSmem.bytes + off, len);
}

static void xnuNcSmemWrite(void *ctx, uint32_t off, const void *src, uint32_t len) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (!r || !r->ncSmem.bytes || !src || off > r->ncSmem.size || len > r->ncSmem.size - off) {
        return;
    }
    memcpy(r->ncSmem.bytes + off, src, len);
    modemBarrier();
}

static void xnuNcSmemZero(void *ctx, uint32_t off, uint32_t len) {
    const auto *r = static_cast<const MtkModemMappedRegs *>(ctx);
    if (!r || !r->ncSmem.bytes || off > r->ncSmem.size || len > r->ncSmem.size - off) {
        return;
    }
    memset(r->ncSmem.bytes + off, 0, len);
    modemBarrier();
}

static MtkModemSmcRes xnuSmcCall(void *, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t x0 __asm__("x0") = fid;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
                     :
                     : "x4", "x5", "x6", "x7", "memory");
    MtkModemSmcRes res = { x0, x1, x2, x3 };
    return res;
}

static void xnuDelayUs(void *, uint32_t us) {
    if (us > 0u) IODelay(us);
}

static uint32_t xnuRandU32(void *) {
    uint32_t v = 0u;
    read_random(&v, sizeof(v));
    return v;
}

static uint64_t xnuEpochSec(void *) {
    clock_sec_t sec = 0;
    clock_usec_t usec = 0;
    clock_get_calendar_microtime(&sec, &usec);
    return static_cast<uint64_t>(sec);
}

static const char *modemStateName(MtkModemState st) {
    switch (st) {
    case MTK_MODEM_STATE_INIT:      return "init";
    case MTK_MODEM_STATE_ABSENT:    return "absent";
    case MTK_MODEM_STATE_PROBED:    return "probed";
    case MTK_MODEM_STATE_PARKED:    return "parked";
    case MTK_MODEM_STATE_BOOTING:   return "booting";
    case MTK_MODEM_STATE_HS1_DONE:  return "hs1_done";
    case MTK_MODEM_STATE_READY:     return "ready";
    case MTK_MODEM_STATE_EXCEPTION: return "exception";
    case MTK_MODEM_STATE_FAILED:    return "failed";
    default:                        return "unknown";
    }
}

/* Simple byte ringbuffer for /dev/mtk_at0, /dev/ccci_fs, /dev/ccci_rpc */
static constexpr uint32_t kAtBufSize   = 4096u;
static constexpr uint32_t kPktQueueCap = 8u;
static constexpr uint32_t kPktMaxBytes = 3584u;

struct MtkByteFifo {
    uint8_t  data[kAtBufSize];
    uint32_t rd;
    uint32_t wr;

    void reset() { rd = 0u; wr = 0u; }

    uint32_t count() const {
        return (wr >= rd) ? (wr - rd) : (kAtBufSize - rd + wr);
    }

    uint32_t push(const uint8_t *src, uint32_t len) {
        uint32_t pushed = 0u;
        while (pushed < len) {
            const uint32_t next = (wr + 1u) % kAtBufSize;
            if (next == rd) break;
            data[wr] = src[pushed++];
            wr = next;
        }
        return pushed;
    }

    uint32_t pop(uint8_t *dst, uint32_t maxLen) {
        uint32_t popped = 0u;
        while (popped < maxLen && rd != wr) {
            dst[popped++] = data[rd];
            rd = (rd + 1u) % kAtBufSize;
        }
        return popped;
    }
};

struct MtkPktQueue {
    uint8_t  slots[kPktQueueCap][kPktMaxBytes];
    uint32_t lens[kPktQueueCap];
    uint32_t rd;
    uint32_t wr;
    uint32_t used;

    void reset() { rd = 0u; wr = 0u; used = 0u; }

    bool push(const uint8_t *src, uint32_t len) {
        if (!src || len == 0u || len > kPktMaxBytes || used >= kPktQueueCap) {
            return false;
        }
        memcpy(slots[wr], src, len);
        lens[wr] = len;
        wr = (wr + 1u) % kPktQueueCap;
        used++;
        return true;
    }

    uint32_t pop(uint8_t *dst, uint32_t maxLen) {
        if (used == 0u || !dst) return 0u;
        const uint32_t n = (lens[rd] < maxLen) ? lens[rd] : maxLen;
        memcpy(dst, slots[rd], n);
        rd = (rd + 1u) % kPktQueueCap;
        used--;
        return n;
    }
};

/* Static BSS queues & scratch buffers to keep kernel stack usage tiny */
MtkByteFifo gAtRxFifo{};
MtkPktQueue gFsRxQueue{};
MtkPktQueue gRpcRxQueue{};
uint8_t gRxScratch[4096];
uint8_t gTxScratch[4096];
uint8_t gRtScratch[MTK_NC_SZ_RUNTIME_AP];
uint8_t gNetTxBounce[MTK_DPMAIF_SMEM_SLOT_SZ];

}  // namespace

class NativeMtkModem;
class NativeMtkModemUserClient;

namespace {

NativeMtkModem *gModemInstance = nullptr;
int gModemDevMajor = -1;
void *gDevNodeAt = nullptr;
void *gDevNodeFs = nullptr;
void *gDevNodeRpc = nullptr;
void *gDevNodeCtrl = nullptr;
ifnet_t gPdpIf = nullptr;
bool gPdpRunning = false;

enum MtkModemMinor : int {
    kMinorAt   = 0,
    kMinorFs   = 1,
    kMinorRpc  = 2,
    kMinorCtrl = 3
};

}  // namespace

class NativeMtkModem : public IOService {
    OSDeclareDefaultStructors(NativeMtkModem);

private:
    MtkModemMappedRegs regs_{};
    MtkModemHwState hw_{};
    IOLock *hwLock_ = nullptr;
    IOWorkLoop *workLoop_ = nullptr;
    IOTimerEventSource *pollTimer_ = nullptr;
    bool allowBoot_ = false;
    bool allowPark_ = false;
    bool allowNet_ = false;
    bool diagEnabled_ = false;
    bool ready_ = false;
    uint32_t pollTicks_ = 0u;

    static bool mapPhysWindow(uint64_t phys, uint32_t size, IOOptionBits mapOpts,
                              MtkModemWindow *out) {
        memset(out, 0, sizeof(*out));
        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(phys), size, kIODirectionInOut);
        if (!desc) return false;
        IOMemoryMap *map = desc->map(mapOpts);
        if (!map) {
            desc->release();
            return false;
        }
        out->desc = desc;
        out->map = map;
        out->base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        out->bytes = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
        out->size = size;
        return out->base != nullptr;
    }

    static void unmapWindow(MtkModemWindow *w) {
        if (!w) return;
        if (w->map) { w->map->release(); w->map = nullptr; }
        if (w->desc) { w->desc->release(); w->desc = nullptr; }
        w->base = nullptr;
        w->bytes = nullptr;
        w->size = 0u;
    }

    void unmapAll() {
        unmapWindow(&regs_.ncSmem);
        unmapWindow(&regs_.dpMdMisc);
        unmapWindow(&regs_.dpPd);
        unmapWindow(&regs_.dpAo);
        unmapWindow(&regs_.ccifMd);
        unmapWindow(&regs_.ccifAp);
        unmapWindow(&regs_.pio);
        unmapWindow(&regs_.infra);
        unmapWindow(&regs_.spm);
    }

    void syncTelemetryLocked() {
        native_mtk_modem_stats[0] = static_cast<int32_t>(hw_.state);
        native_mtk_modem_stats[1] = hw_.hw_present ? 1 : 0;
        native_mtk_modem_stats[2] = hw_.smc_supported ? 1 : 0;
        native_mtk_modem_stats[3] = hw_.lk_verified ? 1 : 0;
        native_mtk_modem_stats[4] = static_cast<int32_t>(hw_.lk_tag_count);
        native_mtk_modem_stats[5] = static_cast<int32_t>(hw_.hs1_done);
        native_mtk_modem_stats[6] = static_cast<int32_t>(hw_.hs2_done);
        native_mtk_modem_stats[7] = (hw_.sim1.present ? 1 : 0) | (hw_.sim2.present ? 2 : 0);
        native_mtk_modem_stats[8] = static_cast<int32_t>(hw_.ccif_rx_pkts);
        native_mtk_modem_stats[9] = static_cast<int32_t>(hw_.ccif_tx_pkts);
        native_mtk_modem_stats[10] = static_cast<int32_t>(hw_.at_rx_pkts);
        native_mtk_modem_stats[11] = static_cast<int32_t>(hw_.at_tx_pkts);
        native_mtk_modem_stats[12] = static_cast<int32_t>(hw_.dpmaif.tx_pkts);
        native_mtk_modem_stats[13] = static_cast<int32_t>(hw_.dpmaif.rx_pkts);
        native_mtk_modem_stats[14] = static_cast<int32_t>(hw_.ex_count);
        native_mtk_modem_stats[15] = gPdpIf ? 1 : 0;
    }

    void publishPropertiesLocked() {
        setProperty("ModemState", modemStateName(hw_.state));
        setProperty("HardwarePresent", hw_.hw_present ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("SmcSupported", hw_.smc_supported ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("LkTagVerified", hw_.lk_verified ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("LkTagCount", static_cast<uint64_t>(hw_.lk_tag_count), 32u);
        setProperty("DpmaifPresent", hw_.dpmaif.hw_present ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("DpmaifCodaVer", static_cast<uint64_t>(hw_.dpmaif.coda_ver), 32u);
        setProperty("Sim1Present", hw_.sim1.present ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("Sim2Present", hw_.sim2.present ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("Sim1Edges", static_cast<uint64_t>(hw_.sim1.edges), 32u);
        setProperty("Sim2Edges", static_cast<uint64_t>(hw_.sim2.edges), 32u);
        setProperty("Hs1Done", static_cast<uint64_t>(hw_.hs1_done), 32u);
        setProperty("Hs2Done", static_cast<uint64_t>(hw_.hs2_done), 32u);
        setProperty("PdpInterfaceAttached", gPdpIf ? kOSBooleanTrue : kOSBooleanFalse);
        /* Explicit allow-list (never wildcard "*": native_sandbox_grant splits on ',') */
        setProperty("NativeSandboxGrantProcess",
                    "CommCenter,CommCenterRootHelper,CommCenterMobileHelper,mtk_modem_ctl,ccci_fsd");
    }

    void drainCcifLocked() {
        if (!hw_.hw_present || !regs_.ncSmem.bytes ||
            hw_.state < MTK_MODEM_STATE_BOOTING || hw_.state > MTK_MODEM_STATE_READY) {
            return;
        }
        const uint32_t rch = xnuCcifApRead32(&regs_, MTK_APCCIF_RCHNUM);
        if (rch == 0u || rch == 0xFFFFFFFFu) {
            return;
        }
        xnuCcifApWrite32(&regs_, MTK_APCCIF_ACK, rch);

        if ((rch & (1u << MTK_CCIF_RINGQ_SRAM)) != 0u) {
            (void)mtk_ccci_handle_sram_hs1(&hw_, gRtScratch);
        }
        if ((rch & (1u << MTK_CCIF_AP_MD_DATA_NOTIFY)) != 0u) {
            (void)mtk_dpmaif_smem_reclaim(&hw_, 0u);
        }
        if ((rch & (1u << MTK_CCIF_D2H_EX_INIT)) != 0u) {
            hw_.state = MTK_MODEM_STATE_EXCEPTION;
            hw_.ex_count++;
            (void)mtk_ccif_ring_doorbell(&hw_, MTK_CCIF_H2D_EX_ACK);
        }

        for (uint32_t q = 0u; q < MTK_CCIF_RINGQ_SRAM; ++q) {
            if ((rch & (1u << q)) == 0u || hw_.rb_normal[q].rx_len == 0u) {
                continue;
            }
            for (uint32_t budget = 0u; budget < 32u; ++budget) {
                const int32_t n = mtk_ccci_rb_read(&hw_, &hw_.rb_normal[q],
                                                   gRxScratch, sizeof(gRxScratch));
                if (n < static_cast<int32_t>(sizeof(MtkCcciHeader))) {
                    break;
                }
                hw_.ccif_rx_pkts++;
                MtkCcciHeader hdr;
                memcpy(&hdr, gRxScratch, sizeof(hdr));
                const uint32_t ulen = static_cast<uint32_t>(n);
                switch (hdr.channel) {
                case MTK_CCCI_CH_CONTROL_RX:
                    if (hdr.data[1] == MTK_CCCI_MD_INIT_START_BOOT &&
                        hdr.reserved != MTK_CCCI_MD_INIT_CHK_ID) {
                        hw_.hs2_done = 1u;
                        hw_.state = MTK_MODEM_STATE_READY;
                        if (gPdpIf) {
                            ifnet_set_flags(gPdpIf, IFF_RUNNING, IFF_RUNNING);
                            gPdpRunning = true;
                        }
                    } else if (hdr.data[1] == MTK_CCCI_MD_EX ||
                               hdr.data[1] == MTK_CCCI_MD_EX_REC_OK ||
                               hdr.data[1] == MTK_CCCI_DRV_VER_ERROR) {
                        hw_.state = MTK_MODEM_STATE_EXCEPTION;
                        hw_.ex_count++;
                    }
                    break;
                case MTK_CCCI_CH_UART2_RX:
                    if (ulen > sizeof(MtkCcciHeader)) {
                        hw_.at_rx_pkts++;
                        (void)gAtRxFifo.push(gRxScratch + sizeof(MtkCcciHeader),
                                             ulen - static_cast<uint32_t>(sizeof(MtkCcciHeader)));
                    }
                    break;
                case MTK_CCCI_CH_FS_RX:
                    hw_.fs_rx_pkts++;
                    (void)gFsRxQueue.push(gRxScratch, ulen);
                    break;
                case MTK_CCCI_CH_RPC_RX:
                    hw_.rpc_rx_pkts++;
                    (void)gRpcRxQueue.push(gRxScratch, ulen);
                    break;
                default:
                    break;
                }
            }
        }
    }

    static void onPollTimer(OSObject *owner, IOTimerEventSource *sender) {
        auto *self = static_cast<NativeMtkModem *>(owner);
        if (!self || !self->ready_) return;

        IOLockLock(self->hwLock_);
        const uint32_t simChanged = mtk_modem_poll_sim_trays(&self->hw_);
        self->drainCcifLocked();
        self->pollTicks_++;
        if (simChanged != 0u || (self->pollTicks_ % 20u) == 0u) {
            self->publishPropertiesLocked();
        }
        self->syncTelemetryLocked();

        if (self->diagEnabled_ && (self->pollTicks_ % 20u) == 0u) {
            IOLog("[mtk-modem] state=%s lk=%u tags=%u sim=%u/%u hs=%u/%u ccif=%u/%u dp=%u/%u\n",
                  modemStateName(self->hw_.state),
                  self->hw_.lk_verified ? 1u : 0u,
                  self->hw_.lk_tag_count,
                  self->hw_.sim1.present ? 1u : 0u,
                  self->hw_.sim2.present ? 1u : 0u,
                  self->hw_.hs1_done, self->hw_.hs2_done,
                  self->hw_.ccif_rx_pkts, self->hw_.ccif_tx_pkts,
                  self->hw_.dpmaif.rx_pkts, self->hw_.dpmaif.tx_pkts);
        }
        IOLockUnlock(self->hwLock_);

        if (sender) {
            sender->setTimeoutMS(250u);
        }
    }

    void parseBootArgs() {
        uint32_t v = 0u;
        if (PE_parse_boot_argn("mtk-modem-boot", &v, sizeof(v))) {
            allowBoot_ = (v != 0u);
        }
        v = 0u;
        if (PE_parse_boot_argn("mtk-modem-park", &v, sizeof(v))) {
            allowPark_ = (v != 0u);
        }
        v = 0u;
        if (PE_parse_boot_argn("mtk-modem-net", &v, sizeof(v))) {
            allowNet_ = (v != 0u);
        }
        v = 0u;
        if (PE_parse_boot_argn("mtk-modem-diag", &v, sizeof(v))) {
            diagEnabled_ = (v != 0u);
        }
        v = 1u;
        if (PE_parse_boot_argn("mtk-modem-sim-active-low", &v, sizeof(v))) {
            hw_.sim_active_low = (v != 0u);
        } else {
            hw_.sim_active_low = true;
        }
    }

    void inspectLkTagsLocked() {
        MtkModemWindow tagWin{};
        if (!mapPhysWindow(MTK_MD_DEFAULT_TAG_PHYS, MTK_MD_DEFAULT_TAG_SIZE,
                           kIOMapWriteCombineCache, &tagWin)) {
            return;
        }
        (void)mtk_modem_parse_lk_tags(&hw_, tagWin.bytes, tagWin.size);
        unmapWindow(&tagWin);
    }

    void registerCharDevices();
    void attachCellularIfnet();

public:
    virtual bool init(OSDictionary *dictionary = nullptr) APPLE_KEXT_OVERRIDE {
        if (!IOService::init(dictionary)) {
            return false;
        }
        memset(&regs_, 0, sizeof(regs_));
        memset(&hw_, 0, sizeof(hw_));
        mtk_modem_init_smem_defaults(&hw_.smem);
        hw_.nc_smem_phys = MTK_MD_DEFAULT_NC_SMEM_PHYS;
        hw_.nc_smem_size = MTK_MD_DEFAULT_NC_SMEM_SIZE;
        hw_.c_smem_phys  = MTK_MD_DEFAULT_C_SMEM_PHYS;
        hw_.c_smem_size  = MTK_MD_DEFAULT_C_SMEM_SIZE;
        hw_.md_img_phys  = MTK_MD_DEFAULT_IMG_PHYS;
        hw_.md_img_size  = MTK_MD_DEFAULT_IMG_SIZE;
        hw_.sim_active_low = true;
        return true;
    }

    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE {
        if (!IOService::start(provider)) {
            return false;
        }
        native_mtk_modem_stage = 1;
        parseBootArgs();

        hwLock_ = IOLockAlloc();
        if (!hwLock_) {
            return false;
        }

        if (!mapPhysWindow(MTK_SPM_PHYS, MTK_MODEM_MMIO_PAGE_SIZE, kIOMapInhibitCache, &regs_.spm) ||
            !mapPhysWindow(MTK_INFRACFG_AO_PHYS, MTK_MODEM_MMIO_PAGE_SIZE, kIOMapInhibitCache, &regs_.infra) ||
            !mapPhysWindow(MTK_PIO_PHYS, MTK_MODEM_MMIO_PAGE_SIZE, kIOMapInhibitCache, &regs_.pio) ||
            !mapPhysWindow(MTK_AP_CCIF0_PHYS, MTK_MODEM_MMIO_PAGE_SIZE, kIOMapInhibitCache, &regs_.ccifAp) ||
            !mapPhysWindow(MTK_MD_CCIF0_PHYS, MTK_MODEM_MMIO_PAGE_SIZE, kIOMapInhibitCache, &regs_.ccifMd) ||
            !mapPhysWindow(MTK_DPMAIF_AO_PHYS, MTK_MODEM_MMIO_PAGE_SIZE, kIOMapInhibitCache, &regs_.dpAo) ||
            !mapPhysWindow(MTK_DPMAIF_PD_PHYS, MTK_MODEM_MMIO_PAGE_SIZE, kIOMapInhibitCache, &regs_.dpPd) ||
            !mapPhysWindow(MTK_DPMAIF_PD_MD_MISC_PHYS, MTK_MODEM_MMIO_PAGE_SIZE, kIOMapInhibitCache, &regs_.dpMdMisc)) {
            unmapAll();
            IOLockFree(hwLock_);
            hwLock_ = nullptr;
            return false;
        }

        hw_.ops.spm_read32        = xnuSpmRead32;
        hw_.ops.spm_write32       = xnuSpmWrite32;
        hw_.ops.infra_read32      = xnuInfraRead32;
        hw_.ops.infra_write32     = xnuInfraWrite32;
        hw_.ops.pio_read32        = xnuPioRead32;
        hw_.ops.ccif_ap_read32    = xnuCcifApRead32;
        hw_.ops.ccif_ap_write32   = xnuCcifApWrite32;
        hw_.ops.ccif_md_read32    = xnuCcifMdRead32;
        hw_.ops.ccif_md_write32   = xnuCcifMdWrite32;
        hw_.ops.dp_ao_read32      = xnuDpAoRead32;
        hw_.ops.dp_ao_write32     = xnuDpAoWrite32;
        hw_.ops.dp_pd_read32      = xnuDpPdRead32;
        hw_.ops.dp_pd_write32     = xnuDpPdWrite32;
        hw_.ops.dp_md_misc_write32 = xnuDpMdMiscWrite32;
        hw_.ops.nc_smem_read      = xnuNcSmemRead;
        hw_.ops.nc_smem_write     = xnuNcSmemWrite;
        hw_.ops.nc_smem_zero      = xnuNcSmemZero;
        hw_.ops.smc               = xnuSmcCall;
        hw_.ops.delay_us          = xnuDelayUs;
        hw_.ops.rand_u32          = xnuRandU32;
        hw_.ops.epoch_sec         = xnuEpochSec;
        hw_.ops.ctx               = &regs_;

        native_mtk_modem_stage = 2;
        /* Read-only QEMU dead-bus guard: aborts with ZERO writes on QEMU/absent silicon. */
        if (!mtk_modem_probe_hardware(&hw_)) {
            if (diagEnabled_) {
                IOLog("[mtk-modem] QEMU/dead-bus detected; aborting cleanly with 0 MMIO writes\n");
            }
            syncTelemetryLocked();
            unmapAll();
            IOLockFree(hwLock_);
            hwLock_ = nullptr;
            return false;
        }

        native_mtk_modem_stage = 3;
        gAtRxFifo.reset();
        gFsRxQueue.reset();
        gRpcRxQueue.reset();

        inspectLkTagsLocked();
        (void)mtk_modem_poll_sim_trays(&hw_);
        (void)mtk_modem_poll_sim_trays(&hw_);

        if (allowPark_ || allowBoot_) {
            if (mapPhysWindow(hw_.nc_smem_phys, hw_.nc_smem_size,
                              kIOMapWriteCombineCache, &regs_.ncSmem)) {
                (void)mtk_modem_init_smem_and_rings(&hw_);
                mtk_dpmaif_init_smem_ul(&hw_);
            }
            if (allowPark_) {
                (void)mtk_modem_md1_power_off_safe(&hw_);
            }
            if (allowBoot_) {
                (void)mtk_modem_start_boot(&hw_);
            }
        }

        gModemInstance = this;
        registerCharDevices();
        if (allowNet_) {
            attachCellularIfnet();
        }

        workLoop_ = IOWorkLoop::workLoop();
        if (workLoop_) {
            pollTimer_ = IOTimerEventSource::timerEventSource(this, &NativeMtkModem::onPollTimer);
            if (pollTimer_) {
                if (workLoop_->addEventSource(pollTimer_) == kIOReturnSuccess) {
                    pollTimer_->setTimeoutMS(250u);
                } else {
                    pollTimer_->release();
                    pollTimer_ = nullptr;
                }
            }
        }

        ready_ = true;
        native_mtk_modem_stage = 4;
        publishPropertiesLocked();
        syncTelemetryLocked();
        registerService();

        IOLog("[mtk-modem] MT6789 MD1 online: state=%s smc=%u lk=%u(%u) dpmaif=0x%x sim=%u/%u\n",
              modemStateName(hw_.state),
              hw_.smc_supported ? 1u : 0u,
              hw_.lk_verified ? 1u : 0u,
              hw_.lk_tag_count,
              hw_.dpmaif.coda_ver,
              hw_.sim1.present ? 1u : 0u,
              hw_.sim2.present ? 1u : 0u);
        return true;
    }

    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;

    void fillInfo(MtkModemInfoV1 *out) {
        memset(out, 0, sizeof(*out));
        IOLockLock(hwLock_);
        out->magic = MTK_MODEM_ABI_MAGIC;
        out->version = MTK_MODEM_ABI_VERSION;
        out->state = static_cast<uint32_t>(hw_.state);
        out->flags = (hw_.hw_present ? 1u : 0u) |
                     (hw_.smc_supported ? 2u : 0u) |
                     (hw_.lk_verified ? 4u : 0u) |
                     (hw_.dpmaif.hw_present ? 8u : 0u) |
                     (gPdpRunning ? 16u : 0u);
        out->lk_tag_count = hw_.lk_tag_count;
        out->dpmaif_coda_ver = hw_.dpmaif.coda_ver;
        out->hs1_done = hw_.hs1_done;
        out->hs2_done = hw_.hs2_done;
        out->nc_smem_phys = hw_.nc_smem_phys;
        out->nc_smem_size = hw_.nc_smem_size;
        out->c_smem_phys = hw_.c_smem_phys;
        out->c_smem_size = hw_.c_smem_size;
        out->md_img_phys = hw_.md_img_phys;
        out->md_img_size = hw_.md_img_size;
        out->sim_mask = (hw_.sim1.present ? 1u : 0u) | (hw_.sim2.present ? 2u : 0u);
        out->boot_status0 = hw_.boot_status0;
        out->boot_status1 = hw_.boot_status1;
        IOLockUnlock(hwLock_);
    }

    void fillSimStatus(MtkModemSimStatusV1 *out) {
        memset(out, 0, sizeof(*out));
        IOLockLock(hwLock_);
        out->magic = MTK_MODEM_ABI_MAGIC;
        out->active_low = hw_.sim_active_low ? 1u : 0u;
        out->sim1_present = hw_.sim1.present ? 1u : 0u;
        out->sim2_present = hw_.sim2.present ? 1u : 0u;
        out->sim1_edges = hw_.sim1.edges;
        out->sim2_edges = hw_.sim2.edges;
        IOLockUnlock(hwLock_);
    }

    void fillStats(MtkModemStatsV1 *out) {
        memset(out, 0, sizeof(*out));
        IOLockLock(hwLock_);
        out->magic = MTK_MODEM_ABI_MAGIC;
        out->state = static_cast<uint32_t>(hw_.state);
        out->ccif_rx_pkts = hw_.ccif_rx_pkts;
        out->ccif_tx_pkts = hw_.ccif_tx_pkts;
        out->at_rx_pkts = hw_.at_rx_pkts;
        out->at_tx_pkts = hw_.at_tx_pkts;
        out->fs_rx_pkts = hw_.fs_rx_pkts;
        out->fs_tx_pkts = hw_.fs_tx_pkts;
        out->rpc_rx_pkts = hw_.rpc_rx_pkts;
        out->rpc_tx_pkts = hw_.rpc_tx_pkts;
        out->dpmaif_tx_pkts = hw_.dpmaif.tx_pkts;
        out->dpmaif_rx_pkts = hw_.dpmaif.rx_pkts;
        out->dpmaif_tx_drops = hw_.dpmaif.tx_drops;
        out->dpmaif_rx_drops = hw_.dpmaif.rx_drops;
        out->ex_count = hw_.ex_count;
        IOLockUnlock(hwLock_);
    }

    int32_t triggerBootFromAdmin() {
        IOLockLock(hwLock_);
        if (!regs_.ncSmem.bytes) {
            if (mapPhysWindow(hw_.nc_smem_phys, hw_.nc_smem_size,
                              kIOMapWriteCombineCache, &regs_.ncSmem)) {
                (void)mtk_modem_init_smem_and_rings(&hw_);
                mtk_dpmaif_init_smem_ul(&hw_);
            }
        }
        int32_t rc = -16;
        if (hw_.state == MTK_MODEM_STATE_PROBED || hw_.state == MTK_MODEM_STATE_PARKED) {
            rc = mtk_modem_start_boot(&hw_);
        }
        publishPropertiesLocked();
        syncTelemetryLocked();
        IOLockUnlock(hwLock_);
        return rc;
    }

    int32_t sendAtBytes(const uint8_t *buf, uint32_t len) {
        if (!buf || len == 0u || len > MTK_CCCI_AT_MTU) return -22;
        IOLockLock(hwLock_);
        if (hw_.state != MTK_MODEM_STATE_READY || !regs_.ncSmem.bytes) {
            IOLockUnlock(hwLock_);
            return -19;
        }
        MtkCcciHeader hdr;
        memset(&hdr, 0, sizeof(hdr));
        hdr.data[1] = static_cast<uint32_t>(sizeof(hdr)) + len;
        hdr.channel = MTK_CCCI_CH_UART2_TX;
        memcpy(gTxScratch, &hdr, sizeof(hdr));
        memcpy(gTxScratch + sizeof(hdr), buf, len);
        const int32_t rc = mtk_ccci_tx_send(&hw_, MTK_CCIF_AT_QUEUE,
                                            gTxScratch, hdr.data[1]);
        if (rc == 0) hw_.at_tx_pkts++;
        syncTelemetryLocked();
        IOLockUnlock(hwLock_);
        return rc;
    }

    uint32_t recvAtBytes(uint8_t *dst, uint32_t maxLen) {
        if (!dst || maxLen == 0u) return 0u;
        IOLockLock(hwLock_);
        const uint32_t n = gAtRxFifo.pop(dst, maxLen);
        IOLockUnlock(hwLock_);
        return n;
    }

    int32_t sendCcciPacket(uint32_t q, uint16_t ch, uint32_t rsv,
                           const uint8_t *payload, uint32_t len) {
        if (q >= MTK_CCIF_QUEUE_NUM || ch >= MTK_CCCI_MAX_CH ||
            len > MTK_CCCI_AT_MTU || (len > 0u && !payload)) {
            return -22;
        }
        IOLockLock(hwLock_);
        if (!regs_.ncSmem.bytes ||
            (hw_.state != MTK_MODEM_STATE_HS1_DONE && hw_.state != MTK_MODEM_STATE_READY)) {
            IOLockUnlock(hwLock_);
            return -19;
        }
        MtkCcciHeader hdr;
        memset(&hdr, 0, sizeof(hdr));
        hdr.data[1] = static_cast<uint32_t>(sizeof(hdr)) + len;
        hdr.channel = ch;
        hdr.reserved = rsv;
        memcpy(gTxScratch, &hdr, sizeof(hdr));
        if (len > 0u) memcpy(gTxScratch + sizeof(hdr), payload, len);
        const int32_t rc = mtk_ccci_tx_send(&hw_, q, gTxScratch, hdr.data[1]);
        if (rc == 0) {
            if (ch == MTK_CCCI_CH_FS_TX) hw_.fs_tx_pkts++;
            else if (ch == MTK_CCCI_CH_RPC_TX) hw_.rpc_tx_pkts++;
        }
        syncTelemetryLocked();
        IOLockUnlock(hwLock_);
        return rc;
    }

    uint32_t recvCcciPacket(uint32_t kind, uint8_t *dst, uint32_t maxLen) {
        IOLockLock(hwLock_);
        uint32_t n = 0u;
        if (kind == 1u) {
            n = gFsRxQueue.pop(dst, maxLen);
        } else if (kind == 2u) {
            n = gRpcRxQueue.pop(dst, maxLen);
        }
        IOLockUnlock(hwLock_);
        return n;
    }

    int32_t sendRawIpPacket(const uint8_t *pkt, uint32_t len) {
        IOLockLock(hwLock_);
        int32_t rc = -19;
        if (hw_.state == MTK_MODEM_STATE_READY && regs_.ncSmem.bytes) {
            rc = mtk_dpmaif_smem_tx_enqueue(&hw_, 0u, pkt, len);
            syncTelemetryLocked();
        }
        IOLockUnlock(hwLock_);
        return rc;
    }

    uint32_t getState() {
        IOLockLock(hwLock_);
        const uint32_t st = static_cast<uint32_t>(hw_.state);
        IOLockUnlock(hwLock_);
        return st;
    }

    uint32_t getSimMask() {
        IOLockLock(hwLock_);
        const uint32_t m = (hw_.sim1.present ? 1u : 0u) | (hw_.sim2.present ? 2u : 0u);
        IOLockUnlock(hwLock_);
        return m;
    }

    virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                   OSDictionary *properties,
                                   IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(NativeMtkModem, IOService);

class NativeMtkModemUserClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeMtkModemUserClient);

private:
    NativeMtkModem *owner_ = nullptr;
    bool isAdmin_ = false;

public:
    virtual bool initWithTask(task_t owningTask, void *securityID,
                              UInt32 type, OSDictionary *properties) APPLE_KEXT_OVERRIDE {
        if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
            return false;
        }
        isAdmin_ = (clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) ==
                    kIOReturnSuccess);
        return true;
    }

    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE {
        if (!IOUserClient::start(provider)) return false;
        owner_ = OSDynamicCast(NativeMtkModem, provider);
        return owner_ != nullptr;
    }

    virtual IOReturn clientClose() APPLE_KEXT_OVERRIDE {
        terminate();
        return kIOReturnSuccess;
    }

    virtual IOReturn externalMethod(uint32_t selector,
                                    IOExternalMethodArguments *args,
                                    IOExternalMethodDispatch *,
                                    OSObject *,
                                    void *) APPLE_KEXT_OVERRIDE {
        if (!owner_ || !args) return kIOReturnBadArgument;

        switch (selector) {
        case MTK_MODEM_SEL_GET_INFO: {
            if (!args->structureOutput || args->structureOutputSize < sizeof(MtkModemInfoV1)) {
                return kIOReturnBadArgument;
            }
            MtkModemInfoV1 info;
            owner_->fillInfo(&info);
            memcpy(args->structureOutput, &info, sizeof(info));
            args->structureOutputSize = sizeof(info);
            return kIOReturnSuccess;
        }
        case MTK_MODEM_SEL_GET_SIM_STATUS: {
            if (!args->structureOutput || args->structureOutputSize < sizeof(MtkModemSimStatusV1)) {
                return kIOReturnBadArgument;
            }
            MtkModemSimStatusV1 sim;
            owner_->fillSimStatus(&sim);
            memcpy(args->structureOutput, &sim, sizeof(sim));
            args->structureOutputSize = sizeof(sim);
            return kIOReturnSuccess;
        }
        case MTK_MODEM_SEL_START_BOOT: {
            if (!isAdmin_) return kIOReturnNotPrivileged;
            const int32_t rc = owner_->triggerBootFromAdmin();
            if (args->scalarOutput && args->scalarOutputCount >= 1u) {
                args->scalarOutput[0] = static_cast<uint64_t>(static_cast<int64_t>(rc));
                args->scalarOutputCount = 1u;
            }
            return (rc == 0) ? kIOReturnSuccess : kIOReturnError;
        }
        case MTK_MODEM_SEL_SEND_AT: {
            if (!isAdmin_) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize == 0u ||
                args->structureInputSize > MTK_CCCI_AT_MTU) {
                return kIOReturnBadArgument;
            }
            const int32_t rc = owner_->sendAtBytes(
                static_cast<const uint8_t *>(args->structureInput),
                args->structureInputSize);
            return (rc == 0) ? kIOReturnSuccess : kIOReturnNotReady;
        }
        case MTK_MODEM_SEL_RECV_AT: {
            if (!args->structureOutput || args->structureOutputSize == 0u) {
                return kIOReturnBadArgument;
            }
            const uint32_t n = owner_->recvAtBytes(
                static_cast<uint8_t *>(args->structureOutput),
                args->structureOutputSize);
            args->structureOutputSize = n;
            return kIOReturnSuccess;
        }
        case MTK_MODEM_SEL_SEND_CCCI: {
            if (!isAdmin_) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize < sizeof(MtkModemCcciMsgHdr)) {
                return kIOReturnBadArgument;
            }
            MtkModemCcciMsgHdr hdr;
            memcpy(&hdr, args->structureInput, sizeof(hdr));
            const uint32_t avail = args->structureInputSize -
                                   static_cast<uint32_t>(sizeof(MtkModemCcciMsgHdr));
            if (hdr.payload_len > avail) return kIOReturnBadArgument;
            const uint8_t *pl = static_cast<const uint8_t *>(args->structureInput) +
                                sizeof(MtkModemCcciMsgHdr);
            const int32_t rc = owner_->sendCcciPacket(
                hdr.queue, hdr.channel, hdr.reserved, pl, hdr.payload_len);
            return (rc == 0) ? kIOReturnSuccess : kIOReturnNotReady;
        }
        case MTK_MODEM_SEL_RECV_CCCI: {
            if (!args->structureOutput || args->structureOutputSize == 0u) {
                return kIOReturnBadArgument;
            }
            const uint32_t kind = (args->scalarInput && args->scalarInputCount >= 1u)
                                      ? static_cast<uint32_t>(args->scalarInput[0])
                                      : 1u;
            const uint32_t n = owner_->recvCcciPacket(
                kind, static_cast<uint8_t *>(args->structureOutput),
                args->structureOutputSize);
            args->structureOutputSize = n;
            return kIOReturnSuccess;
        }
        case MTK_MODEM_SEL_GET_STATS: {
            if (!args->structureOutput || args->structureOutputSize < sizeof(MtkModemStatsV1)) {
                return kIOReturnBadArgument;
            }
            MtkModemStatsV1 st;
            owner_->fillStats(&st);
            memcpy(args->structureOutput, &st, sizeof(st));
            args->structureOutputSize = sizeof(st);
            return kIOReturnSuccess;
        }
        default:
            return kIOReturnUnsupported;
        }
    }
};

OSDefineMetaClassAndStructors(NativeMtkModemUserClient, IOUserClient);

IOReturn NativeMtkModem::newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                       OSDictionary *properties, IOUserClient **handler) {
    if (!handler) return kIOReturnBadArgument;
    if (type != MTK_MODEM_UC_TYPE_CONTROL) return kIOReturnBadArgument;
    auto *uc = OSTypeAlloc(NativeMtkModemUserClient);
    if (!uc || !uc->initWithTask(owningTask, securityID, type, properties)) {
        OSSafeReleaseNULL(uc);
        return kIOReturnNoMemory;
    }
    if (!uc->attach(this)) {
        uc->release();
        return kIOReturnError;
    }
    if (!uc->start(this)) {
        uc->detach(this);
        uc->release();
        return kIOReturnError;
    }
    *handler = uc;
    return kIOReturnSuccess;
}

/* =========================================================================
 * BSD Character Device Interface (/dev/mtk_at0, /dev/ccci_fs, /dev/ccci_rpc,
 * /dev/ccci_ctrl) — zero external IOSerialFamily dependency
 * ========================================================================= */
namespace {

static int modemCdevOpen(dev_t dev, int, int, struct proc *) {
    if (!gModemInstance) return ENODEV;
    const int m = minor(dev);
    if (m < kMinorAt || m > kMinorCtrl) return ENXIO;
    return 0;
}

static int modemCdevClose(dev_t, int, int, struct proc *) {
    return 0;
}

static int modemCdevRead(dev_t dev, struct uio *uio, int) {
    if (!gModemInstance || !uio) return ENODEV;
    const int m = minor(dev);
    const user_ssize_t resid = uio_resid(uio);
    if (resid <= 0) return 0;

    uint8_t local[256];
    const uint32_t want = (resid < static_cast<user_ssize_t>(sizeof(local)))
                              ? static_cast<uint32_t>(resid)
                              : static_cast<uint32_t>(sizeof(local));

    if (m == kMinorCtrl) {
        if (uio_offset(uio) > 0) return 0;
        MtkModemInfoV1 info;
        gModemInstance->fillInfo(&info);
        char text[160];
        const int len = snprintf(text, sizeof(text),
                                 "state=%u flags=0x%x lk_tags=%u sim=0x%x hs=%u/%u coda=0x%x\n",
                                 info.state, info.flags, info.lk_tag_count,
                                 info.sim_mask, info.hs1_done, info.hs2_done,
                                 info.dpmaif_coda_ver);
        if (len <= 0) return 0;
        const uint32_t copy = (static_cast<uint32_t>(len) < want)
                                  ? static_cast<uint32_t>(len)
                                  : want;
        return uiomove(text, static_cast<int>(copy), uio);
    }

    uint32_t got = 0u;
    if (m == kMinorAt) {
        got = gModemInstance->recvAtBytes(local, want);
    } else if (m == kMinorFs) {
        got = gModemInstance->recvCcciPacket(1u, local, want);
    } else if (m == kMinorRpc) {
        got = gModemInstance->recvCcciPacket(2u, local, want);
    } else {
        return ENXIO;
    }
    if (got == 0u) return EAGAIN;
    return uiomove(reinterpret_cast<char *>(local), static_cast<int>(got), uio);
}

static int modemCdevWrite(dev_t dev, struct uio *uio, int) {
    if (!gModemInstance || !uio) return ENODEV;
    const int m = minor(dev);
    const user_ssize_t resid = uio_resid(uio);
    if (resid <= 0) return 0;

    uint8_t local[256];
    const uint32_t want = (resid < static_cast<user_ssize_t>(sizeof(local)))
                              ? static_cast<uint32_t>(resid)
                              : static_cast<uint32_t>(sizeof(local));
    const int err = uiomove(reinterpret_cast<char *>(local), static_cast<int>(want), uio);
    if (err != 0) return err;

    if (m == kMinorAt) {
        return (gModemInstance->sendAtBytes(local, want) == 0) ? 0 : EIO;
    }
    if (m == kMinorFs) {
        return (gModemInstance->sendCcciPacket(MTK_CCIF_FS_QUEUE, MTK_CCCI_CH_FS_TX,
                                               0u, local, want) == 0) ? 0 : EIO;
    }
    if (m == kMinorRpc) {
        return (gModemInstance->sendCcciPacket(MTK_CCIF_RPC_QUEUE, MTK_CCCI_CH_RPC_TX,
                                               0u, local, want) == 0) ? 0 : EIO;
    }
    if (m == kMinorCtrl && want >= 4u && memcmp(local, "boot", 4u) == 0) {
        return (gModemInstance->triggerBootFromAdmin() == 0) ? 0 : EBUSY;
    }
    return EINVAL;
}

static int modemCdevIoctl(dev_t, u_long, caddr_t, int, struct proc *) {
    return ENOTTY;
}

static int modemCdevSelect(dev_t, int, void *, struct proc *) {
    return 1;
}

static const struct cdevsw kModemCdevsw = {
    .d_open       = modemCdevOpen,
    .d_close      = modemCdevClose,
    .d_read       = modemCdevRead,
    .d_write      = modemCdevWrite,
    .d_ioctl      = modemCdevIoctl,
    .d_stop       = eno_stop,
    .d_reset      = eno_reset,
    .d_ttys       = nullptr,
    .d_select     = modemCdevSelect,
    .d_mmap       = eno_mmap,
    .d_strategy   = eno_strat,
    .d_reserved_1 = eno_getc,
    .d_reserved_2 = eno_putc,
    .d_type       = 0
};

/* =========================================================================
 * BSD Native Cellular Raw-IP Interface (pdp_ip0, IFNET_FAMILY_CELLULAR /
 * IFT_CELLULAR / DLT_RAW) — zero external IONetworkingFamily dependency
 * ========================================================================= */
static errno_t pdpIfOutput(ifnet_t ifp, mbuf_t m) {
    if (!m) return 0;
    const size_t len = mbuf_pkthdr_len(m);
    if (!gModemInstance || len == 0u || len > MTK_DPMAIF_SMEM_SLOT_SZ) {
        mbuf_freem(m);
        if (ifp) ifnet_stat_increment_out(ifp, 0u, 0u, 1u);
        return 0;
    }
    if (mbuf_copydata(m, 0, len, gNetTxBounce) != 0) {
        mbuf_freem(m);
        if (ifp) ifnet_stat_increment_out(ifp, 0u, 0u, 1u);
        return 0;
    }
    mbuf_freem(m);
    if (gModemInstance->sendRawIpPacket(gNetTxBounce, static_cast<uint32_t>(len)) != 0) {
        if (ifp) ifnet_stat_increment_out(ifp, 0u, 0u, 1u);
        return 0;
    }
    if (ifp) ifnet_stat_increment_out(ifp, 1u, static_cast<uint32_t>(len), 0u);
    return 0;
}

static errno_t pdpIfDemux(ifnet_t, mbuf_t m, char *, protocol_family_t *proto) {
    if (!m || !proto || mbuf_len(m) < 1u) return EJUSTRETURN;
    const uint8_t *p = static_cast<const uint8_t *>(mbuf_data(m));
    const uint8_t ver = static_cast<uint8_t>(p[0] >> 4);
    if (ver == 4u) {
        *proto = PF_INET;
        return 0;
    }
    if (ver == 6u) {
        *proto = PF_INET6;
        return 0;
    }
    return EJUSTRETURN;
}

static errno_t pdpIfAddProto(ifnet_t, protocol_family_t proto,
                             const struct ifnet_demux_desc *, u_int32_t) {
    return (proto == PF_INET || proto == PF_INET6) ? 0 : EPROTONOSUPPORT;
}

static errno_t pdpIfDelProto(ifnet_t, protocol_family_t) {
    return 0;
}

static errno_t pdpIfFramer(ifnet_t, mbuf_t *, const struct sockaddr *,
                           const char *, const char *,
                           u_int32_t *pre, u_int32_t *post) {
    if (pre) *pre = 0u;
    if (post) *post = 0u;
    return 0;
}

static errno_t pdpIfIoctl(ifnet_t ifp, unsigned long cmd, void *) {
    if (cmd == SIOCSIFFLAGS && ifp) {
        return 0;
    }
    return EOPNOTSUPP;
}

static void pdpIfEvent(ifnet_t, const struct kev_msg *) {}

}  // namespace

void NativeMtkModem::registerCharDevices() {
    if (gModemDevMajor >= 0) return;
    gModemDevMajor = cdevsw_add(-1, &kModemCdevsw);
    if (gModemDevMajor < 0) return;

    gDevNodeAt = devfs_make_node(makedev(gModemDevMajor, kMinorAt), DEVFS_CHAR,
                                 UID_ROOT, GID_WHEEL, 0600, "mtk_at0");
    gDevNodeFs = devfs_make_node(makedev(gModemDevMajor, kMinorFs), DEVFS_CHAR,
                                 UID_ROOT, GID_WHEEL, 0600, "ccci_fs");
    gDevNodeRpc = devfs_make_node(makedev(gModemDevMajor, kMinorRpc), DEVFS_CHAR,
                                  UID_ROOT, GID_WHEEL, 0600, "ccci_rpc");
    gDevNodeCtrl = devfs_make_node(makedev(gModemDevMajor, kMinorCtrl), DEVFS_CHAR,
                                   UID_ROOT, GID_WHEEL, 0600, "ccci_ctrl");
}

void NativeMtkModem::attachCellularIfnet() {
    if (gPdpIf) return;

    struct ifnet_init_eparams p;
    memset(&p, 0, sizeof(p));
    p.ver = IFNET_INIT_CURRENT_VERSION;
    p.len = sizeof(p);
    p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
    p.name = "pdp_ip";
    p.unit = 0u;
    p.family = IFNET_FAMILY_CELLULAR;
    p.type = IFT_CELLULAR;
    p.output = pdpIfOutput;
    p.demux = pdpIfDemux;
    p.add_proto = pdpIfAddProto;
    p.del_proto = pdpIfDelProto;
    p.framer_extended = pdpIfFramer;
    p.ioctl = pdpIfIoctl;
    p.event = pdpIfEvent;

    ifnet_t ifp = nullptr;
    if (ifnet_allocate_extended(&p, &ifp) != 0 || !ifp) {
        return;
    }
    ifnet_set_mtu(ifp, 1500u);
    ifnet_set_flags(ifp, IFF_POINTOPOINT | IFF_NOARP | IFF_MULTICAST, 0xFFFFu);
    ifnet_set_baudrate(ifp, 150000000ULL);
    ifnet_set_hdrlen(ifp, 0u);
    ifnet_set_addrlen(ifp, 0u);
    if (ifnet_attach(ifp, nullptr) != 0) {
        ifnet_release(ifp);
        return;
    }
    (void)bpf_attach(ifp, DLT_RAW, 0u, nullptr, nullptr);
    gPdpIf = ifp;
}

void NativeMtkModem::stop(IOService *provider) {
    ready_ = false;
    if (pollTimer_) {
        pollTimer_->cancelTimeout();
        if (workLoop_) workLoop_->removeEventSource(pollTimer_);
        pollTimer_->release();
        pollTimer_ = nullptr;
    }
    if (workLoop_) {
        workLoop_->release();
        workLoop_ = nullptr;
    }
    if (gDevNodeCtrl) { devfs_remove(gDevNodeCtrl); gDevNodeCtrl = nullptr; }
    if (gDevNodeRpc)  { devfs_remove(gDevNodeRpc);  gDevNodeRpc = nullptr; }
    if (gDevNodeFs)   { devfs_remove(gDevNodeFs);   gDevNodeFs = nullptr; }
    if (gDevNodeAt)   { devfs_remove(gDevNodeAt);   gDevNodeAt = nullptr; }
    if (gModemDevMajor >= 0) {
        (void)cdevsw_remove(gModemDevMajor, &kModemCdevsw);
        gModemDevMajor = -1;
    }
    if (gPdpIf) {
        gPdpRunning = false;
        (void)ifnet_detach(gPdpIf);
        gPdpIf = nullptr;
    }
    if (gModemInstance == this) {
        gModemInstance = nullptr;
    }
    unmapAll();
    if (hwLock_) {
        IOLockFree(hwLock_);
        hwLock_ = nullptr;
    }
    IOService::stop(provider);
}

/* =========================================================================
 * C Entry Points Called From NativeMtkModemInit.cpp
 * ========================================================================= */
extern "C" {

IOService *native_mtk_modem_alloc_service(void) {
    return OSTypeAlloc(NativeMtkModem);
}

bool native_mtk_modem_start(IOService *provider) {
    if (!provider) return false;
    IOService *svc = native_mtk_modem_alloc_service();
    if (!svc) return false;
    if (!svc->init(nullptr)) {
        svc->release();
        return false;
    }
    svc->setName("NativeMtkModem");
    if (!svc->attach(provider)) {
        svc->release();
        return false;
    }
    if (!svc->start(provider)) {
        svc->detach(provider);
        svc->release();
        return false;
    }
    return true;
}

bool native_mtk_modem_available(void) {
    return gModemInstance != nullptr;
}

uint32_t native_mtk_modem_get_state(void) {
    return gModemInstance ? gModemInstance->getState()
                          : static_cast<uint32_t>(MTK_MODEM_STATE_ABSENT);
}

uint32_t native_mtk_modem_get_sim_mask(void) {
    return gModemInstance ? gModemInstance->getSimMask() : 0u;
}

}  // extern "C"
