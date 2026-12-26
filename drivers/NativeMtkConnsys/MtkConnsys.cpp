// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789 / SOC2_2 + MT6631/MT6635) Shared CONNSYS
// Core Driver for UniXNU (iPadOS 17.7.11 21H461, arm64).
//
// Zero static C++ constructors (0 __DATA,__mod_init_func) so both
// NativeMtkWifi and NativeMtkBluetooth can share CONNSYS power, EMI carveouts
// (0x7F000000 5 MiB + 0xBE000000 6 MiB), PMIC VCN18/28/33 rails (via shared
// NativeMtkPwrap), STP framing, WMT control commands, and Data-VFS firmware
// loading without race conditions or QEMU crashes.
//
// Boot arguments:
//   mtk-connsys=0          Disable CONNSYS completely (default: 1)
//   mtk-connsys-diag=1     Verbose CONNSYS power/WMT/STP telemetry (default: 0)

#include "MtkConnsys.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <libkern/c++/OSData.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/vnode.h>

extern "C" {
extern unsigned long gPhysBase;
extern unsigned long gPhysSize;
extern vnode_t rootvnode;

extern bool mtk_pwrap_available(void) __attribute__((weak_import));
extern bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val) __attribute__((weak_import));
extern bool mtk_pwrap_write16(uint16_t reg, uint16_t val) __attribute__((weak_import));

volatile int32_t native_mtk_connsys_stats[12] = {};
}

namespace {

constexpr uint32_t kStateUninit  = 0U;
constexpr uint32_t kStateIniting = 1U;
constexpr uint32_t kStateReady   = 2U;
constexpr uint32_t kStateUnavail = 3U;

constexpr uint32_t kMaxFirmwareBytes = 4U * 1024U * 1024U; // 4 MiB ceiling

struct ConnsysRuntime {
    IOMemoryMap *mcuMap;
    IOMemoryMap *hifPdmaMap;
    IOMemoryMap *hifOnMap;
    IOMemoryMap *mcuBtif0Map;
    IOMemoryMap *topMiscOffMap;
    IOMemoryMap *rguOnMap;
    IOMemoryMap *topMiscOnMap;
    IOMemoryMap *rfSpiMap;
    IOMemoryMap *infracfgMap;
    IOMemoryMap *gpioMap;
    IOMemoryMap *spmMap;
    IOMemoryMap *toprguMap;
    IOMemoryMap *apPccif4Map;
    IOMemoryMap *iocfgRtMap;
    IOMemoryMap *btifPioMap;
    IOMemoryMap *emiMap;

    volatile uint8_t *btifPio;
    MtkConnsysHw hw;

    IOLock *powerLock;
    IOLock *wmtLock;
    IOLock *stpLock;

    uint32_t subsysMask;
    bool wmtReady;
    bool diag;

    // STP protocol state
    MtkStpParser stpParser;
    uint8_t txSeq;
    uint8_t txAck;
    mtk_connsys_stp_rx_cb_t rxCb[MTK_STP_CH_MAX];
    void *rxCtx[MTK_STP_CH_MAX];

    // Optional external BTIF transport (plugged in by NativeMtkBluetooth)
    mtk_connsys_btif_tx_fn_t extBtifTx;
    void *extBtifCtx;

    // Synchronous WMT command/event mailbox
    volatile uint8_t wmtWaiting;
    volatile uint8_t wmtWaitOp;
    volatile uint8_t wmtEvtReady;
    uint32_t wmtEvtLen;
    uint8_t wmtEvtBuf[512];
};

volatile uint32_t gInitState = kStateUninit;
ConnsysRuntime *gRt = nullptr;

// In-memory MTKFWPK1 firmware bundle state (zero static constructors; safe to
// register before ensureInit() from early boot or DT /chosen/memory-map/ConnsysFw).
volatile uint32_t gFwBundleSpin = 0U;
const uint8_t    *gFwBundleBase = nullptr;
size_t            gFwBundleLen  = 0U;
bool              gFwBundleOwned = false;
volatile uint32_t gDtBundleProbed = 0U;
volatile uint32_t gVfsBundleFailed = 0U;
volatile uint32_t gVfsBundleBadTries = 0U;

inline void fwBundleLock() {
    while (__atomic_exchange_n(&gFwBundleSpin, 1U, __ATOMIC_ACQUIRE) != 0U) {
        IODelay(1U);
    }
}

inline void fwBundleUnlock() {
    __atomic_store_n(&gFwBundleSpin, 0U, __ATOMIC_RELEASE);
}

bool isSafeFirmwareName(const char *name) {
    if (!name || name[0] == '\0') return false;
    size_t len = 0U;
    for (const char *p = name; *p != '\0'; ++p) {
        const uint8_t ch = static_cast<uint8_t>(*p);
        if (ch < 0x21U || ch > 0x7EU || ch == '/' || ch == '\\') return false;
        if (len > 0U && ch == '.' && p[-1] == '.') return false;
        if (++len >= MTK_FWPK_NAME_MAX) return false;
    }
    return len > 0U;
}

// Auto-discover an uncompressed MTKFWPK1 bundle passed via DT /chosen/memory-map/ConnsysFw
// (16 bytes: u64 phys, u64 size inside XNU boot memory, matching NativeRamBlock.cpp).
void probeDtFwBundleOnce() {
    if (__atomic_exchange_n(&gDtBundleProbed, 1U, __ATOMIC_ACQ_REL) != 0U) return;
    IORegistryEntry *map = IORegistryEntry::fromPath("/chosen/memory-map", gIODTPlane);
    if (!map) return;
    OSData *range = OSDynamicCast(OSData, map->getProperty("ConnsysFw"));
    uint64_t phys = 0ULL, sz = 0ULL;
    if (range && range->getLength() == 16U) {
        const uint8_t *raw = static_cast<const uint8_t *>(range->getBytesNoCopy());
        memcpy(&phys, raw, 8U);
        memcpy(&sz, raw + 8U, 8U);
    }
    map->release();
    if (sz < sizeof(MtkFwPackHeader) || sz > MTK_FWPK_MAX_TOTAL_BYTES ||
        (phys & 4095ULL) != 0ULL || phys < static_cast<uint64_t>(gPhysBase) ||
        sz > static_cast<uint64_t>(gPhysSize) ||
        phys - static_cast<uint64_t>(gPhysBase) > static_cast<uint64_t>(gPhysSize) - sz) {
        return;
    }
    const void *virt = reinterpret_cast<const void *>(ml_static_ptovirt(phys));
    if (!virt) return;
    if (mtk_connsys_register_fw_bundle(virt, static_cast<size_t>(sz)) == 0) {
        IOLog("NativeMtkConnsys: registered DT /chosen/memory-map/ConnsysFw bundle (%llu B)\n",
              static_cast<unsigned long long>(sz));
    }
}

int readVfsRawFile(const char *path, uint32_t maxBytes, uint8_t **outBuf, uint32_t *outLen) {
    if (!rootvnode) return -2;
    vfs_context_t vctx = vfs_context_current();
    if (!vctx) return -2;
    vnode_t vp = nullptr;
    if (vnode_open(path, FREAD, 0, 0, &vp, vctx) != 0 || !vp) {
        return -2;
    }
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    if (vnode_getattr(vp, &va, vctx) != 0 || !VATTR_IS_SUPPORTED(&va, va_data_size) ||
        va.va_data_size > maxBytes) {
        (void)vnode_close(vp, FREAD, vctx);
        return -22;
    }
    if (va.va_data_size == 0ULL) {
        // File may have just been created/truncated in-place by NGPUADD2 extraction.
        (void)vnode_close(vp, FREAD, vctx);
        return -11; // -EAGAIN (retryable)
    }
    const uint32_t sz = static_cast<uint32_t>(va.va_data_size);
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(sz));
    if (!buf) {
        (void)vnode_close(vp, FREAD, vctx);
        return -12;
    }
    int resid = 0;
    const int rdErr = vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(buf),
                              static_cast<int>(sz), 0, UIO_SYSSPACE, 0,
                              vfs_context_ucred(vctx), &resid, vfs_context_proc(vctx));
    (void)vnode_close(vp, FREAD, vctx);
    if (rdErr != 0 || resid != 0) {
        IOFreeData(buf, sz);
        return -5;
    }
    *outBuf = buf;
    *outLen = sz;
    return 0;
}

// Lazily load & cache an MTKFWPK1 bundle staged by NGPUADD2 (kernel.macho.gpuaddon)
// into /private/var/ngpu/firmware/connsys/connsys-fw.bin (or /private/var/unixnu/...).
void tryLoadVfsFwBundle() {
    if (__atomic_load_n(&gVfsBundleFailed, __ATOMIC_ACQUIRE) != 0U) return;
    if (!rootvnode) return;
    static constexpr uint32_t kMaxCorruptRetries = 16U;
    static const char *const kBundlePaths[2] = {
        "/private/var/ngpu/firmware/connsys/connsys-fw.bin",
        "/private/var/unixnu/firmware/connsys/connsys-fw.bin",
    };
    for (const char *path : kBundlePaths) {
        uint8_t *buf = nullptr;
        uint32_t sz = 0U;
        const int rc = readVfsRawFile(path, MTK_FWPK_MAX_TOTAL_BYTES, &buf, &sz);
        if (rc == -2 || rc == -11) continue; // Not mounted, absent, or mid-truncation: retryable
        if (rc != 0 || !buf) {
            if (__atomic_add_fetch(&gVfsBundleBadTries, 1U, __ATOMIC_ACQ_REL) >= kMaxCorruptRetries) {
                __atomic_store_n(&gVfsBundleFailed, 1U, __ATOMIC_RELEASE);
            }
            return;
        }
        if (mtk_connsys_fwpk_validate(buf, sz) != 0) {
            // NGPUADD2 writes in-place via O_TRUNC + vn_rdwr; allow transient partial reads
            // to settle before treating the bundle as persistently corrupt.
            IOFreeData(buf, sz);
            if (__atomic_add_fetch(&gVfsBundleBadTries, 1U, __ATOMIC_ACQ_REL) >= kMaxCorruptRetries) {
                IOLog("NativeMtkConnsys: corrupt MTKFWPK1 bundle at %s (%u B); ignoring\n", path, sz);
                __atomic_store_n(&gVfsBundleFailed, 1U, __ATOMIC_RELEASE);
            }
            return;
        }
        __atomic_store_n(&gVfsBundleBadTries, 0U, __ATOMIC_RELEASE);
        bool kept = false;
        fwBundleLock();
        if (!gFwBundleBase) {
            gFwBundleBase = buf;
            gFwBundleLen = sz;
            gFwBundleOwned = true;
            kept = true;
        }
        fwBundleUnlock();
        if (!kept) {
            IOFreeData(buf, sz);
        } else {
            IOLog("NativeMtkConnsys: loaded verified MTKFWPK1 bundle from %s (%u B)\n", path, sz);
        }
        return;
    }
}

int readFromRegisteredBundle(const char *filename, uint8_t **outBuf, uint32_t *outLen) {
    fwBundleLock();
    const uint8_t *bundleBase = gFwBundleBase;
    const size_t bundleLen = gFwBundleLen;
    if (!bundleBase || bundleLen == 0U) {
        fwBundleUnlock();
        return -2;
    }
    const uint8_t *entryData = nullptr;
    uint32_t entryLen = 0U;
    const int rc = mtk_connsys_fwpk_find(bundleBase, bundleLen, filename, &entryData, &entryLen);
    if (rc != 0 || !entryData || entryLen == 0U) {
        fwBundleUnlock();
        return rc ? rc : -2;
    }
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(entryLen));
    if (!copy) {
        fwBundleUnlock();
        return -12;
    }
    memcpy(copy, entryData, entryLen);
    fwBundleUnlock();
    *outBuf = copy;
    *outLen = entryLen;
    return 0;
}

inline void connsysDelayUs(uint32_t us) {
    IODelay(us);
}

inline void connsysSleepMs(uint32_t ms) {
    IOSleep(ms);
}

inline uint64_t connsysNowUs() {
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

bool pmicRead16(void *, uint16_t reg, uint16_t *outVal) {
    if (&mtk_pwrap_available && &mtk_pwrap_read16 && mtk_pwrap_available()) {
        return mtk_pwrap_read16(reg, outVal);
    }
    return false;
}

bool pmicWrite16(void *, uint16_t reg, uint16_t val) {
    if (&mtk_pwrap_available && &mtk_pwrap_write16 && mtk_pwrap_available()) {
        return mtk_pwrap_write16(reg, val);
    }
    return false;
}

IOMemoryMap *mapWindow(uint64_t phys, uint64_t size, IOOptionBits mode) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    if (!mem) return nullptr;
    IOMemoryMap *map = mem->map(mode);
    mem->release();
    return map;
}

void releaseRuntime(ConnsysRuntime *rt) {
    if (!rt) return;
    OSSafeReleaseNULL(rt->emiMap);
    OSSafeReleaseNULL(rt->btifPioMap);
    OSSafeReleaseNULL(rt->iocfgRtMap);
    OSSafeReleaseNULL(rt->apPccif4Map);
    OSSafeReleaseNULL(rt->toprguMap);
    OSSafeReleaseNULL(rt->spmMap);
    OSSafeReleaseNULL(rt->gpioMap);
    OSSafeReleaseNULL(rt->infracfgMap);
    OSSafeReleaseNULL(rt->rfSpiMap);
    OSSafeReleaseNULL(rt->topMiscOnMap);
    OSSafeReleaseNULL(rt->rguOnMap);
    OSSafeReleaseNULL(rt->topMiscOffMap);
    OSSafeReleaseNULL(rt->mcuBtif0Map);
    OSSafeReleaseNULL(rt->hifOnMap);
    OSSafeReleaseNULL(rt->hifPdmaMap);
    OSSafeReleaseNULL(rt->mcuMap);
    if (rt->stpLock) IOLockFree(rt->stpLock);
    if (rt->wmtLock) IOLockFree(rt->wmtLock);
    if (rt->powerLock) IOLockFree(rt->powerLock);
    IOFree(rt, sizeof(ConnsysRuntime));
}

// Lightweight polled PIO TX/RX fallback on AP BTIF (0x1100C000) when
// NativeMtkBluetooth has not attached its APDMA VFF transport.
int pioBtifWrite(ConnsysRuntime *rt, const uint8_t *buf, uint32_t len) {
    if (!rt || !rt->btifPio || !buf) return -22;
    for (uint32_t i = 0; i < len; ++i) {
        bool sent = false;
        for (uint32_t spin = 0; spin < 2000U; ++spin) {
            const uint32_t lsr = mtk_connsys_rd32(rt->btifPio, MTK_AP_BTIF_LSR);
            if (lsr == 0xFFFFFFFFU) return -19;
            if ((lsr & MTK_AP_BTIF_LSR_THRE) != 0U) {
                mtk_connsys_wr32(rt->btifPio, MTK_AP_BTIF_RBR_THR, buf[i]);
                sent = true;
                break;
            }
            IODelay(2U);
        }
        if (!sent) return -110;
    }
    return 0;
}

void pioBtifPollRx(ConnsysRuntime *rt) {
    if (!rt || !rt->btifPio || rt->extBtifTx != nullptr) return;
    uint8_t chunk[64];
    uint32_t n = 0U;
    while (n < sizeof(chunk)) {
        const uint32_t lsr = mtk_connsys_rd32(rt->btifPio, MTK_AP_BTIF_LSR);
        if (lsr == 0xFFFFFFFFU || (lsr & MTK_AP_BTIF_LSR_DR) == 0U) break;
        chunk[n++] = static_cast<uint8_t>(mtk_connsys_rd32(rt->btifPio, MTK_AP_BTIF_RBR_THR) & 0xFFU);
    }
    if (n > 0U) {
        mtk_connsys_btif_rx_bytes(chunk, n);
    }
}

void pioBtifInit(ConnsysRuntime *rt) {
    if (!rt || !rt->btifPio) return;
    mtk_connsys_wr32(rt->btifPio, MTK_AP_BTIF_IER, 0U);
    mtk_connsys_wr32(rt->btifPio, MTK_AP_BTIF_DMA_EN, 0U);
    mtk_connsys_wr32(rt->btifPio, MTK_AP_BTIF_FIFOCTRL, (1U << 1) | (1U << 2));
    mtk_connsys_wr32(rt->btifPio, MTK_AP_BTIF_TRI_LVL, (8U << 0) | (1U << 4));
    mtk_connsys_wr32(rt->btifPio, MTK_AP_BTIF_SLEEP_EN, 0U);
    mtk_connsys_wr32(rt->btifPio, MTK_AP_BTIF_WAK, 1U);
    mtk_connsys_wr32(rt->btifPio, MTK_AP_BTIF_HANDSHAKE, 1U);
}

int btifRawWrite(ConnsysRuntime *rt, const uint8_t *buf, uint32_t len) {
    if (rt->extBtifTx) {
        return rt->extBtifTx(rt->extBtifCtx, buf, len);
    }
    return pioBtifWrite(rt, buf, len);
}

void onStpFrame(void *ctx, uint8_t ch, uint8_t seq, uint8_t ack,
                const uint8_t *payload, uint16_t len) {
    (void)ack;
    ConnsysRuntime *rt = static_cast<ConnsysRuntime *>(ctx);
    if (!rt) return;

    __atomic_fetch_add(&native_mtk_connsys_stats[8], 1, __ATOMIC_RELAXED);

    if (rt->stpParser.mode == MTK_STP_MODE_FULL && len > 0U) {
        rt->txAck = seq;
        uint8_t ackPkt[4];
        mtk_stp_encode_ack(ackPkt, rt->txAck);
        (void)btifRawWrite(rt, ackPkt, sizeof(ackPkt));
    }

    if (len == 0U || !payload) return;

    if (ch == MTK_STP_CH_WMT && len >= 4U && payload[0] == MTK_WMT_PKT_TYPE_EVT) {
        if (payload[1] == 0x16U) return; // Ignore async COEX notification
        if (__atomic_load_n(&rt->wmtWaiting, __ATOMIC_ACQUIRE) != 0U &&
            payload[1] == __atomic_load_n(&rt->wmtWaitOp, __ATOMIC_ACQUIRE)) {
            const uint32_t copy = (len < sizeof(rt->wmtEvtBuf))
                                      ? static_cast<uint32_t>(len)
                                      : static_cast<uint32_t>(sizeof(rt->wmtEvtBuf));
            memcpy(rt->wmtEvtBuf, payload, copy);
            rt->wmtEvtLen = copy;
            __atomic_store_n(&rt->wmtWaiting, 0U, __ATOMIC_RELEASE);
            __atomic_store_n(&rt->wmtEvtReady, 1U, __ATOMIC_RELEASE);
            return;
        }
    }

    if (ch < MTK_STP_CH_MAX && rt->rxCb[ch]) {
        rt->rxCb[ch](rt->rxCtx[ch], payload, len);
    }
}

bool ensureInit() {
    uint32_t st = __atomic_load_n(&gInitState, __ATOMIC_ACQUIRE);
    if (st == kStateReady) return true;
    if (st == kStateUnavail) return false;

    uint32_t expected = kStateUninit;
    if (!__atomic_compare_exchange_n(&gInitState, &expected, kStateIniting, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        for (uint32_t i = 0; i < 5000U; ++i) {
            st = __atomic_load_n(&gInitState, __ATOMIC_ACQUIRE);
            if (st == kStateReady) return true;
            if (st == kStateUnavail) return false;
            IODelay(10U);
        }
        return false;
    }

    uint32_t enabled = 1U;
    PE_parse_boot_argn("mtk-connsys", &enabled, sizeof(enabled));
    if (enabled == 0U) {
        native_mtk_connsys_stats[0] = 1;
        __atomic_store_n(&gInitState, kStateUnavail, __ATOMIC_RELEASE);
        return false;
    }

    // Gate 1: Verify BOTH CONNSYS EMI (0x7F000000/5M) & Wi-Fi EMI (0xBE000000/6M)
    // are disjoint from XNU owned DRAM before mapping or writing anything.
    if (!mtk_connsys_emi_disjoint_from_ram(static_cast<uint64_t>(gPhysBase),
                                           static_cast<uint64_t>(gPhysSize))) {
        IOLog("NativeMtkConnsys: EMI 0x%llx/0x%llx overlaps XNU RAM [0x%lx..0x%lx] (QEMU); skipping\n",
              MTK_CONNSYS_EMI_PHYS, MTK_CONNSYS_WIFI_EMI_PHYS, gPhysBase, gPhysBase + gPhysSize);
        native_mtk_connsys_stats[0] = 2;
        __atomic_store_n(&gInitState, kStateUnavail, __ATOMIC_RELEASE);
        return false;
    }

    ConnsysRuntime *rt = static_cast<ConnsysRuntime *>(IOMallocZero(sizeof(ConnsysRuntime)));
    if (!rt) {
        native_mtk_connsys_stats[0] = -12;
        __atomic_store_n(&gInitState, kStateUnavail, __ATOMIC_RELEASE);
        return false;
    }

    uint32_t diagArg = 0U;
    PE_parse_boot_argn("mtk-connsys-diag", &diagArg, sizeof(diagArg));
    rt->diag = (diagArg != 0U);

    rt->powerLock = IOLockAlloc();
    rt->wmtLock   = IOLockAlloc();
    rt->stpLock   = IOLockAlloc();
    rt->infracfgMap = mapWindow(MTK_CONNSYS_INFRACFG_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->spmMap      = mapWindow(MTK_CONNSYS_SPM_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->toprguMap   = mapWindow(MTK_CONNSYS_TOPRGU_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->gpioMap     = mapWindow(MTK_CONNSYS_GPIO_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);

    if (!rt->powerLock || !rt->wmtLock || !rt->stpLock ||
        !rt->infracfgMap || !rt->spmMap || !rt->toprguMap || !rt->gpioMap) {
        releaseRuntime(rt);
        native_mtk_connsys_stats[0] = 2;
        __atomic_store_n(&gInitState, kStateUnavail, __ATOMIC_RELEASE);
        return false;
    }

    auto *infra = reinterpret_cast<volatile uint8_t *>(rt->infracfgMap->getVirtualAddress());
    auto *spm   = reinterpret_cast<volatile uint8_t *>(rt->spmMap->getVirtualAddress());
    auto *rgu   = reinterpret_cast<volatile uint8_t *>(rt->toprguMap->getVirtualAddress());
    auto *gpio  = reinterpret_cast<volatile uint8_t *>(rt->gpioMap->getVirtualAddress());

    // Gate 2: Verify real MT6789 silicon MMIO (QEMU unmapped addresses return 0xFFFFFFFF or 0x00000000).
    const uint32_t vSpm   = mtk_connsys_rd32(spm, MTK_SPM_PWR_STATUS);
    const uint32_t vInfra = mtk_connsys_rd32(infra, MTK_INFRA_CG3_STA);
    const uint32_t vRgu   = mtk_connsys_rd32(rgu, MTK_TOPRGU_WDT_SWSYSRST);
    const uint32_t vGpio  = mtk_connsys_rd32(gpio, MTK_CONNSYS_GPIO_MODE22);
    if (vSpm == 0U || vSpm == 0xFFFFFFFFU || vInfra == 0xFFFFFFFFU ||
        vRgu == 0xFFFFFFFFU || vGpio == 0xFFFFFFFFU) {
        IOLog("NativeMtkConnsys: MT6789 MMIO absent (spm=0x%x infra=0x%x rgu=0x%x gpio=0x%x); skipping\n",
              vSpm, vInfra, vRgu, vGpio);
        releaseRuntime(rt);
        native_mtk_connsys_stats[0] = 2;
        __atomic_store_n(&gInitState, kStateUnavail, __ATOMIC_RELEASE);
        return false;
    }

    // Map remaining CONNSYS MMIO windows + 5 MiB WC EMI region.
    rt->mcuMap        = mapWindow(MTK_CONNSYS_MCU_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->hifPdmaMap    = mapWindow(MTK_CONNSYS_HIF_PDMA_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->hifOnMap      = mapWindow(MTK_CONNSYS_HIF_ON_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->mcuBtif0Map   = mapWindow(MTK_CONNSYS_MCU_BTIF0_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->topMiscOffMap = mapWindow(MTK_CONNSYS_TOP_MISC_OFF_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->rguOnMap      = mapWindow(MTK_CONNSYS_RGU_ON_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->topMiscOnMap  = mapWindow(MTK_CONNSYS_TOP_MISC_ON_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->rfSpiMap      = mapWindow(MTK_CONNSYS_RF_SPI_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->apPccif4Map   = mapWindow(MTK_CONNSYS_AP_PCCIF4_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->iocfgRtMap    = mapWindow(MTK_CONNSYS_IOCFG_RT_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->btifPioMap    = mapWindow(MTK_CONNSYS_BTIF_PHYS, MTK_CONNSYS_MMIO_PAGE_SIZE, kIOMapInhibitCache);
    rt->emiMap        = mapWindow(MTK_CONNSYS_EMI_PHYS, MTK_CONNSYS_EMI_SIZE, kIOMapWriteCombineCache);

    if (!rt->mcuMap || !rt->hifPdmaMap || !rt->hifOnMap || !rt->topMiscOffMap ||
        !rt->topMiscOnMap || !rt->rfSpiMap || !rt->emiMap) {
        releaseRuntime(rt);
        native_mtk_connsys_stats[0] = -12;
        __atomic_store_n(&gInitState, kStateUnavail, __ATOMIC_RELEASE);
        return false;
    }

    rt->hw.mcu          = reinterpret_cast<volatile uint8_t *>(rt->mcuMap->getVirtualAddress());
    rt->hw.hif_pdma     = reinterpret_cast<volatile uint8_t *>(rt->hifPdmaMap->getVirtualAddress());
    rt->hw.hif_on       = reinterpret_cast<volatile uint8_t *>(rt->hifOnMap->getVirtualAddress());
    rt->hw.mcu_btif0    = rt->mcuBtif0Map
        ? reinterpret_cast<volatile uint8_t *>(rt->mcuBtif0Map->getVirtualAddress()) : nullptr;
    rt->hw.top_misc_off = reinterpret_cast<volatile uint8_t *>(rt->topMiscOffMap->getVirtualAddress());
    rt->hw.rgu_on       = rt->rguOnMap
        ? reinterpret_cast<volatile uint8_t *>(rt->rguOnMap->getVirtualAddress()) : nullptr;
    rt->hw.top_misc_on  = reinterpret_cast<volatile uint8_t *>(rt->topMiscOnMap->getVirtualAddress());
    rt->hw.rf_spi       = reinterpret_cast<volatile uint8_t *>(rt->rfSpiMap->getVirtualAddress());
    rt->hw.infracfg     = infra;
    rt->hw.gpio         = gpio;
    rt->hw.spm          = spm;
    rt->hw.toprgu       = rgu;
    rt->hw.ap_pccif4    = rt->apPccif4Map
        ? reinterpret_cast<volatile uint8_t *>(rt->apPccif4Map->getVirtualAddress()) : nullptr;
    rt->hw.iocfg_rt     = rt->iocfgRtMap
        ? reinterpret_cast<volatile uint8_t *>(rt->iocfgRtMap->getVirtualAddress()) : nullptr;
    rt->hw.emi_virt     = reinterpret_cast<volatile uint8_t *>(rt->emiMap->getVirtualAddress());
    rt->hw.emi_phys     = MTK_CONNSYS_EMI_PHYS;
    rt->hw.emi_size     = MTK_CONNSYS_EMI_SIZE;
    rt->hw.adie_id      = MTK_CONNSYS_ADIE_MT6631; // Refined during probe
    rt->hw.pmic_read16  = pmicRead16;
    rt->hw.pmic_write16 = pmicWrite16;
    rt->hw.delay_us     = connsysDelayUs;
    rt->hw.sleep_ms     = connsysSleepMs;
    rt->hw.ctx          = rt;
    mtk_connsys_wmt_cfg_defaults(&rt->hw.cfg);

    rt->btifPio = rt->btifPioMap
        ? reinterpret_cast<volatile uint8_t *>(rt->btifPioMap->getVirtualAddress()) : nullptr;
    mtk_stp_parser_init(&rt->stpParser, MTK_STP_MODE_MANDATORY);

    gRt = rt;
    native_mtk_connsys_stats[0] = 3;
    native_mtk_connsys_stats[1] = static_cast<int32_t>(rt->hw.adie_id);
    __atomic_store_n(&gInitState, kStateReady, __ATOMIC_RELEASE);
    return true;
}

int loadAndBootLocked(ConnsysRuntime *rt) {
    if (rt->hw.powered) return 0;

    // Load optional ROM patches from Data VFS (soc2_2_ram_{mcu,bt,wifi}_1d_1_hdr.bin)
    const char flavor = mtk_connsys_fw_flavor();
    char mcuName[64], btName[64], wfName[64];
    snprintf(mcuName, sizeof(mcuName), "soc2_2_ram_mcu_1%c_1_hdr.bin", flavor);
    snprintf(btName,  sizeof(btName),  "soc2_2_ram_bt_1%c_1_hdr.bin",  flavor);
    snprintf(wfName,  sizeof(wfName),  "soc2_2_ram_wifi_1%c_1_hdr.bin", flavor);

    uint8_t *mcuFw = nullptr, *btFw = nullptr, *wfFw = nullptr;
    uint32_t mcuLen = 0U, btLen = 0U, wfLen = 0U;
    (void)mtk_connsys_read_firmware_file(mcuName, &mcuFw, &mcuLen);
    (void)mtk_connsys_read_firmware_file(btName,  &btFw,  &btLen);
    (void)mtk_connsys_read_firmware_file(wfName,  &wfFw,  &wfLen);

    const int rc = mtk_connsys_hw_boot_mcu(&rt->hw, mcuFw, mcuLen, btFw, btLen, wfFw, wfLen);

    mtk_connsys_free_firmware_file(wfFw, wfLen);
    mtk_connsys_free_firmware_file(btFw, btLen);
    mtk_connsys_free_firmware_file(mcuFw, mcuLen);

    if (rc != 0) {
        native_mtk_connsys_stats[10] = rc;
        IOLog("NativeMtkConnsys: MCU boot failed (%d)\n", rc);
        return rc;
    }

    native_mtk_connsys_stats[0] = 4;
    native_mtk_connsys_stats[1] = static_cast<int32_t>(rt->hw.adie_id);
    native_mtk_connsys_stats[3] = native_mtk_connsys_stats[3] + 1;
    native_mtk_connsys_stats[11] =
        static_cast<int32_t>((rt->hw.hw_ver & 0xFFFFU) | ((rt->hw.fw_ver & 0xFFFFU) << 16));

    if (!rt->extBtifTx) {
        pioBtifInit(rt);
    }

    // Attempt Phase 1 -> Phase 2 STP Full Mode transition when MCU patch was loaded
    if (mcuLen > 0U) {
        mtk_stp_parser_init(&rt->stpParser, MTK_STP_MODE_MANDATORY);
        static const uint8_t kSetStpFull[5] = { 0x03U, 0xDBU, 0x0EU, 0x68U, 0x01U };
        uint8_t evt[32];
        uint32_t evtLen = 0U;
        if (mtk_connsys_wmt_cmd(MTK_WMT_OP_HIF, kSetStpFull, sizeof(kSetStpFull),
                                evt, sizeof(evt), &evtLen) == 0) {
            IOLockLock(rt->stpLock);
            mtk_stp_parser_init(&rt->stpParser, MTK_STP_MODE_FULL);
            rt->txSeq = 0U;
            rt->txAck = 0U;
            IOLockUnlock(rt->stpLock);
            IOSleep(10U);
            static const uint8_t kSetChipId[5] = { 0x11U, 0x89U, 0x67U, 0x00U, 0x00U };
            (void)mtk_connsys_wmt_cmd(MTK_WMT_OP_TEST, kSetChipId, sizeof(kSetChipId),
                                      evt, sizeof(evt), &evtLen);
            rt->wmtReady = true;
            native_mtk_connsys_stats[0] = 5;
        }
    }

    if (rt->diag) {
        IOLog("NativeMtkConnsys: powered on (adie=0x%x hw=0x%x fw=0x%x wmt=%u)\n",
              rt->hw.adie_id, rt->hw.hw_ver, rt->hw.fw_ver, rt->wmtReady ? 1U : 0U);
    }
    return 0;
}

} // namespace

extern "C" {

bool mtk_connsys_available(void) {
    return ensureInit();
}

int mtk_connsys_power_on(void) {
    if (!ensureInit() || !gRt) return -19;
    IOLockLock(gRt->powerLock);
    const int rc = loadAndBootLocked(gRt);
    IOLockUnlock(gRt->powerLock);
    return rc;
}

int mtk_connsys_power_off(void) {
    if (!gRt || __atomic_load_n(&gInitState, __ATOMIC_ACQUIRE) != kStateReady) return 0;
    IOLockLock(gRt->powerLock);
    if (gRt->hw.powered) {
        (void)mtk_connsys_spm_conn_power_off(&gRt->hw);
        mtk_connsys_hw_set_if_pinmux(&gRt->hw, false);
        mtk_connsys_hw_rails_ctrl(&gRt->hw, gRt->hw.adie_id, false);
        gRt->wmtReady = false;
        gRt->subsysMask = 0U;
        native_mtk_connsys_stats[0] = 3;
        native_mtk_connsys_stats[2] = 0;
        native_mtk_connsys_stats[4] = native_mtk_connsys_stats[4] + 1;
    }
    IOLockUnlock(gRt->powerLock);
    return 0;
}

int mtk_connsys_subsys_on(uint32_t subsys) {
    if (subsys >= MTK_CONNSYS_SUBSYS_MAX) return -22;
    if (!ensureInit() || !gRt) return -19;

    IOLockLock(gRt->powerLock);
    const uint32_t bit = 1U << subsys;
    if ((gRt->subsysMask & bit) != 0U) {
        IOLockUnlock(gRt->powerLock);
        return 0;
    }

    int rc = loadAndBootLocked(gRt);
    if (rc != 0) {
        IOLockUnlock(gRt->powerLock);
        return rc;
    }

    // MT6789: BT requires WMT_OP_FUNC_CTRL(BT=0, 1); Wi-Fi uses AXI WPDMA directly
    // without WMT_OP_FUNC_CTRL (matching mtk_connsys_core.c:102).
    if (subsys == MTK_CONNSYS_SUBSYS_BT && gRt->wmtReady) {
        const uint8_t p[2] = { static_cast<uint8_t>(MTK_CONNSYS_SUBSYS_BT), 1U };
        uint8_t evt[16];
        uint32_t evtLen = 0U;
        rc = mtk_connsys_wmt_cmd(MTK_WMT_OP_FUNC_CTRL, p, sizeof(p), evt, sizeof(evt), &evtLen);
        if (rc != 0 || evtLen < 5U || evt[4] != 0x00U) {
            IOLockUnlock(gRt->powerLock);
            return rc ? rc : -5;
        }
    }

    gRt->subsysMask |= bit;
    native_mtk_connsys_stats[2] = static_cast<int32_t>(gRt->subsysMask);
    IOLockUnlock(gRt->powerLock);
    return 0;
}

int mtk_connsys_subsys_off(uint32_t subsys) {
    if (subsys >= MTK_CONNSYS_SUBSYS_MAX) return -22;
    if (!gRt || __atomic_load_n(&gInitState, __ATOMIC_ACQUIRE) != kStateReady) return 0;

    IOLockLock(gRt->powerLock);
    const uint32_t bit = 1U << subsys;
    if ((gRt->subsysMask & bit) == 0U) {
        IOLockUnlock(gRt->powerLock);
        return 0;
    }

    if (subsys == MTK_CONNSYS_SUBSYS_BT && gRt->wmtReady) {
        const uint8_t p[2] = { static_cast<uint8_t>(MTK_CONNSYS_SUBSYS_BT), 0U };
        uint8_t evt[16];
        uint32_t evtLen = 0U;
        (void)mtk_connsys_wmt_cmd(MTK_WMT_OP_FUNC_CTRL, p, sizeof(p), evt, sizeof(evt), &evtLen);
    }

    gRt->subsysMask &= ~bit;
    native_mtk_connsys_stats[2] = static_cast<int32_t>(gRt->subsysMask);
    if (gRt->subsysMask == 0U && gRt->hw.powered) {
        (void)mtk_connsys_spm_conn_power_off(&gRt->hw);
        mtk_connsys_hw_set_if_pinmux(&gRt->hw, false);
        mtk_connsys_hw_rails_ctrl(&gRt->hw, gRt->hw.adie_id, false);
        gRt->wmtReady = false;
        native_mtk_connsys_stats[0] = 3;
        native_mtk_connsys_stats[4] = native_mtk_connsys_stats[4] + 1;
    }
    IOLockUnlock(gRt->powerLock);
    return 0;
}

uint32_t mtk_connsys_subsys_mask(void) {
    return gRt ? gRt->subsysMask : 0U;
}

uint32_t mtk_connsys_adie_id(void) {
    return (gRt && gRt->hw.adie_id) ? gRt->hw.adie_id : MTK_CONNSYS_ADIE_MT6631;
}

char mtk_connsys_fw_flavor(void) {
    return (mtk_connsys_adie_id() == MTK_CONNSYS_ADIE_MT6635) ? 'e' : 'd';
}

uint64_t mtk_connsys_emi_phys(uint32_t *out_size) {
    if (out_size) *out_size = MTK_CONNSYS_EMI_SIZE;
    return MTK_CONNSYS_EMI_PHYS;
}

uint64_t mtk_connsys_wifi_emi_phys(uint32_t *out_size) {
    if (out_size) *out_size = MTK_CONNSYS_WIFI_EMI_SIZE;
    return MTK_CONNSYS_WIFI_EMI_SIZE ? MTK_CONNSYS_WIFI_EMI_PHYS : 0ULL;
}

int mtk_connsys_emi_write(uint32_t offset, const void *buf, uint32_t len) {
    if (!ensureInit() || !gRt || !gRt->hw.emi_virt || !buf) return -22;
    if (static_cast<uint64_t>(offset) + static_cast<uint64_t>(len) > gRt->hw.emi_size) return -28;
    const uint8_t *src = static_cast<const uint8_t *>(buf);
    volatile uint8_t *dst = gRt->hw.emi_virt + offset;
    for (uint32_t i = 0; i < len; ++i) dst[i] = src[i];
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int mtk_connsys_emi_read(uint32_t offset, void *buf, uint32_t len) {
    if (!ensureInit() || !gRt || !gRt->hw.emi_virt || !buf) return -22;
    if (static_cast<uint64_t>(offset) + static_cast<uint64_t>(len) > gRt->hw.emi_size) return -28;
    uint8_t *dst = static_cast<uint8_t *>(buf);
    const volatile uint8_t *src = gRt->hw.emi_virt + offset;
    __asm__ volatile("dsb ld" ::: "memory");
    for (uint32_t i = 0; i < len; ++i) dst[i] = src[i];
    return 0;
}

int mtk_connsys_stp_send(uint8_t ch, const void *buf, uint32_t len) {
    if (!ensureInit() || !gRt || ch >= MTK_STP_CH_MAX || len > MTK_STP_MAX_PKT_LEN) return -22;
    if (len > 0U && !buf) return -22;

    uint8_t frame[MTK_STP_MAX_PKT_LEN + MTK_STP_FRAME_OVERHEAD];
    IOLockLock(gRt->stpLock);
    const uint8_t seq = gRt->txSeq;
    const size_t flen = mtk_stp_encode_frame(
        frame, sizeof(frame), gRt->stpParser.mode, ch, seq, gRt->txAck,
        static_cast<const uint8_t *>(buf), len);
    if (flen == 0U) {
        IOLockUnlock(gRt->stpLock);
        return -22;
    }
    const int rc = btifRawWrite(gRt, frame, static_cast<uint32_t>(flen));
    if (rc == 0 && gRt->stpParser.mode == MTK_STP_MODE_FULL) {
        gRt->txSeq = static_cast<uint8_t>((seq + 1U) & 0x07U);
    }
    IOLockUnlock(gRt->stpLock);

    if (rc == 0) {
        __atomic_fetch_add(&native_mtk_connsys_stats[7], 1, __ATOMIC_RELAXED);
    }
    return rc;
}

int mtk_connsys_stp_register_rx(uint8_t ch, mtk_connsys_stp_rx_cb_t cb, void *ctx) {
    if (!ensureInit() || !gRt || ch >= MTK_STP_CH_MAX) return -22;
    IOLockLock(gRt->stpLock);
    gRt->rxCb[ch] = cb;
    gRt->rxCtx[ch] = ctx;
    IOLockUnlock(gRt->stpLock);
    return 0;
}

void mtk_connsys_stp_unregister_rx(uint8_t ch) {
    if (!gRt || ch >= MTK_STP_CH_MAX) return;
    IOLockLock(gRt->stpLock);
    gRt->rxCb[ch] = nullptr;
    gRt->rxCtx[ch] = nullptr;
    IOLockUnlock(gRt->stpLock);
}

void mtk_connsys_attach_btif_transport(mtk_connsys_btif_tx_fn_t tx_fn, void *ctx) {
    if (!ensureInit() || !gRt) return;
    IOLockLock(gRt->stpLock);
    gRt->extBtifTx = tx_fn;
    gRt->extBtifCtx = ctx;
    IOLockUnlock(gRt->stpLock);
}

void mtk_connsys_btif_rx_bytes(const uint8_t *buf, uint32_t len) {
    if (!gRt || !buf || len == 0U) return;
    IOLockLock(gRt->stpLock);
    mtk_stp_parser_feed(&gRt->stpParser, buf, len, onStpFrame, gRt);
    native_mtk_connsys_stats[9] =
        static_cast<int32_t>(gRt->stpParser.crc_errors + gRt->stpParser.csum_errors);
    IOLockUnlock(gRt->stpLock);
}

int mtk_connsys_wmt_cmd(uint8_t opcode, const void *param, uint32_t param_len,
                        uint8_t *evt_buf, uint32_t evt_cap, uint32_t *evt_len_out) {
    if (!ensureInit() || !gRt || param_len > (MTK_STP_MAX_PKT_LEN - 4U)) return -22;

    uint8_t cmdBuf[512];
    if (4U + param_len > sizeof(cmdBuf)) return -90; // -EMSGSIZE
    const size_t cmdLen = mtk_wmt_build_cmd(cmdBuf, sizeof(cmdBuf), opcode,
                                            param, static_cast<uint16_t>(param_len));
    if (cmdLen == 0U) return -22;

    IOLockLock(gRt->wmtLock);
    __atomic_store_n(&gRt->wmtEvtReady, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&gRt->wmtWaitOp, opcode, __ATOMIC_RELEASE);
    __atomic_store_n(&gRt->wmtWaiting, 1U, __ATOMIC_RELEASE);

    int rc = mtk_connsys_stp_send(MTK_STP_CH_WMT, cmdBuf, static_cast<uint32_t>(cmdLen));
    if (rc != 0) {
        __atomic_store_n(&gRt->wmtWaiting, 0U, __ATOMIC_RELEASE);
        IOLockUnlock(gRt->wmtLock);
        native_mtk_connsys_stats[6] = native_mtk_connsys_stats[6] + 1;
        return rc;
    }

    const uint64_t deadline = connsysNowUs() + 2500000ULL; // 2.5 s
    while (__atomic_load_n(&gRt->wmtEvtReady, __ATOMIC_ACQUIRE) == 0U) {
        pioBtifPollRx(gRt);
        if (__atomic_load_n(&gRt->wmtEvtReady, __ATOMIC_ACQUIRE) != 0U) break;
        if (connsysNowUs() >= deadline) {
            __atomic_store_n(&gRt->wmtWaiting, 0U, __ATOMIC_RELEASE);
            IOLockUnlock(gRt->wmtLock);
            native_mtk_connsys_stats[6] = native_mtk_connsys_stats[6] + 1;
            return -110;
        }
        IOSleep(2U);
    }

    if (evt_buf && evt_cap > 0U) {
        const uint32_t copy = (gRt->wmtEvtLen < evt_cap) ? gRt->wmtEvtLen : evt_cap;
        memcpy(evt_buf, gRt->wmtEvtBuf, copy);
    }
    if (evt_len_out) *evt_len_out = gRt->wmtEvtLen;
    IOLockUnlock(gRt->wmtLock);

    native_mtk_connsys_stats[5] = native_mtk_connsys_stats[5] + 1;
    return 0;
}

int mtk_connsys_register_fw_bundle(const void *base, size_t len) {
    const int vrc = mtk_connsys_fwpk_validate(base, len);
    if (vrc != 0) return vrc;

    uint8_t *oldOwned = nullptr;
    size_t oldLen = 0U;
    fwBundleLock();
    if (gFwBundleOwned && gFwBundleBase) {
        oldOwned = const_cast<uint8_t *>(gFwBundleBase);
        oldLen = gFwBundleLen;
    }
    gFwBundleBase = static_cast<const uint8_t *>(base);
    gFwBundleLen = len;
    gFwBundleOwned = false;
    fwBundleUnlock();

    if (oldOwned && oldLen > 0U) {
        IOFreeData(oldOwned, oldLen);
    }
    return 0;
}

void mtk_connsys_unregister_fw_bundle(void) {
    uint8_t *oldOwned = nullptr;
    size_t oldLen = 0U;
    fwBundleLock();
    if (gFwBundleOwned && gFwBundleBase) {
        oldOwned = const_cast<uint8_t *>(gFwBundleBase);
        oldLen = gFwBundleLen;
    }
    gFwBundleBase = nullptr;
    gFwBundleLen = 0U;
    gFwBundleOwned = false;
    fwBundleUnlock();

    if (oldOwned && oldLen > 0U) {
        IOFreeData(oldOwned, oldLen);
    }
}

bool mtk_connsys_has_fw_bundle(void) {
    probeDtFwBundleOnce();
    fwBundleLock();
    bool present = (gFwBundleBase != nullptr && gFwBundleLen >= sizeof(MtkFwPackHeader));
    fwBundleUnlock();
    if (!present) {
        tryLoadVfsFwBundle();
        fwBundleLock();
        present = (gFwBundleBase != nullptr && gFwBundleLen >= sizeof(MtkFwPackHeader));
        fwBundleUnlock();
    }
    return present;
}

int mtk_connsys_read_firmware_file(const char *filename, uint8_t **out_buf, uint32_t *out_len) {
    if (!filename || !out_buf || !out_len || !isSafeFirmwareName(filename)) return -22;
    *out_buf = nullptr;
    *out_len = 0U;

    // 1. Check explicitly registered, DT /chosen/memory-map/ConnsysFw, or lazily loaded
    //    NGPUADD2/VFS MTKFWPK1 firmware bundle first.
    if (mtk_connsys_has_fw_bundle()) {
        const int brc = readFromRegisteredBundle(filename, out_buf, out_len);
        if (brc == 0) return 0;
    }

    // 2. Fallback to individual loose firmware files on iPadOS Data VFS.
    static const char *const kSearchDirs[2] = {
        "/private/var/unixnu/firmware/connsys",
        "/private/var/ngpu/firmware/connsys",
    };

    char path[256];
    for (const char *dir : kSearchDirs) {
        const int n = snprintf(path, sizeof(path), "%s/%s", dir, filename);
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) continue;
        const int rc = readVfsRawFile(path, kMaxFirmwareBytes, out_buf, out_len);
        if (rc == 0) return 0;
    }
    return -2; // -ENOENT
}

void mtk_connsys_free_firmware_file(uint8_t *buf, uint32_t len) {
    if (buf && len > 0U) {
        IOFreeData(buf, len);
    }
}

} // extern "C"
