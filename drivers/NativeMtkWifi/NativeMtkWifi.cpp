// SPDX-License-Identifier: BSD-2-Clause-Patent
// Coolpad CPDAY11 (MediaTek MT6789 / SOC2_2 + MT6631/MT6635) Native Wi-Fi Driver.
//
// Phase-2 full runtime engine:
//   - Brings up MT6789 AXI WPDMA/DMASHDL over BL31-locked 6 MiB EMI Region 18
//   - Downloads WIFI_RAM_CODE_soc2_2_1{d|e}_1.bin via TX Ring 3 -> N9 ready
//   - Runs SOC2_2 MCU boot init (CAP_V2, BASIC_CONFIG, DOMAIN, NVRAM, DBDC, RX_FILTER, BSS0)
//   - Runs WPDMA RX0/RX1 & TX cut-through data path bridged to BSD en0 (mbuf + BPF)
//   - Implements 802.11 active scan + BSS cache + Open / WPA2-PSK 4-way EAPOL STA
//   - Publishes non-colliding IO80211Controller -> IO80211Interface + NativeMtkWifiUserClient
//     (does NOT redefine prelinked IONetworkingFamily classes).

#include "MtkConnsys.h"
#include "MtkWifiHw.h"
#include "MtkWifiMcu.h"
#include "MtkWifiWpa.h"
#include "OriginalIO80211ABI.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/systm.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_ether.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>

extern "C" {
#include <net/bpf.h>
extern uint64_t gPhysBase;
extern uint64_t gPhysSize;
int mtk_wifi_kev_post(struct kev_msg *msg) __asm__("_kev_post_msg");
void native_mtk_wifi_probe_entry(void);
}

// Observable diagnostic counters:
//   [0] stage: 0=uninit, 1=disabled, 2=absent/QEMU, 3=connsys_wait, 4=mapped,
//              5=pdma_ready, 6=fw_ready, 7=en0_attached, 8=mcu_ready
//   [1] fwdl_status (0=ok, negative=errno)
//   [2] fw_regions_loaded
//   [3] apple80211_reqs
//   [4] tx_packets
//   [5] tx_dropped
//   [6] rx_packets
//   [7] power_state (0/1)
//   [8] last_error
//   [9] emi_pool_used_kib
extern "C" volatile int32_t native_mtk_wifi_stats[10] = { 0 };

static constexpr uint32_t kMtkWifiBootTimeoutMs = 2500U;
static constexpr uint32_t kMtkWifiFwAckTimeoutMs = 2000U;
static constexpr uint32_t kMtkWifiMcuTimeoutMs = 2000U;
static constexpr uint8_t kMtkStaBssIdx = 0U;
static constexpr uint8_t kMtkStaBmcWlanIdx = 4U; /* WTBL 0..3 reserved for BIP */
static constexpr uint8_t kMtkStaApWlanIdx = 5U;
static const ifnet_t kMtkWifiKernelRequest =
    reinterpret_cast<ifnet_t>(static_cast<uintptr_t>(1));

namespace {

enum StaState : uint32_t {
    kStaIdle     = 0U,
    kStaScanning = 1U,
    kStaAuth     = 2U,
    kStaAssoc    = 3U,
    kStaKeys     = 4U,
    kStaUp       = 5U,
};

enum AssocResult : int32_t {
    kAssocPending = 0,
    kAssocOk      = 1,
    kAssocFailed  = 2,
    kAssocTimeout = 9,
    kAssocBadKey  = 21,
};

struct PendingJoin {
    bool    active;
    bool    has_bssid;
    bool    is_wpa2;
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t bssid[6];
    uint8_t channel;
    uint8_t pmk[32];
};

bool gDiag = false;
volatile bool gPower = true;
volatile bool gFwReady = false;
volatile uint32_t gPowerSaveMode = 0U;
volatile uint32_t gStaState = kStaIdle;
volatile int32_t gAssocResult = kAssocPending;
uint32_t gConnectionId = 0U;
uint32_t gLastCleanedConnId = 0U;
uint32_t gVirtualIfState[5] = {};

uint8_t gMac[6] = { 0x02U, 0x67U, 0x89U, 0x11U, 0x00U, 0x01U };
MtkWifiCaps gCaps{};
uint8_t gStaSsid[32] = {};
uint8_t gStaSsidLen = 0U;
uint8_t gStaBssid[6] = {};
uint8_t gStaChannel = 0U;
int8_t gStaRssi = -65;
uint16_t gStaAid = 0U;
bool gStaWpa2 = false;
bool gChPrivHeld = false;
uint8_t gChPrivToken = 0U;
uint16_t gMgmtSeq = 1U;
uint32_t gScanCursor = 0U;
volatile bool gScanActive = false;
uint8_t gScanSeq = 0U;

// Synchronization & locks
lck_grp_t *gLckGrp = nullptr;
lck_mtx_t *gMcuMtx = nullptr;
IOLock *gTxLock = nullptr;
IOLock *gTokenLock = nullptr;
IOLock *gBssLock = nullptr;

// MCU synchronous & async completions (updated by RX1 handler)
volatile uint32_t gMcuSeq = 0U;
volatile uint8_t gMcuWaitSeq = 0U;
volatile uint8_t gMcuWaitEid = 0U;
volatile bool gMcuWaiting = false;
uint8_t gMcuRespBuf[2048] = {};
size_t gMcuRespLen = 0U;

volatile bool gChPrivDone = false;
volatile uint8_t gChPrivWaitTok = 0U;
volatile int32_t gChPrivStatus = -1;
volatile bool gStaActDone = false;
volatile bool gPkeyDone = false;

// Auth / Assoc / EAPOL async state
volatile bool gAuthRxDone = false;
volatile uint16_t gAuthRxStatus = 1U;
volatile bool gAssocRxDone = false;
volatile uint16_t gAssocRxStatus = 1U;
volatile uint16_t gAssocRxAid = 0U;
volatile bool gDisconnectReq = false;
volatile bool gJoinReqPending = false;
volatile bool gEapolKeysReady = false;
volatile bool gEapolBadKey = false;
PendingJoin gPendingJoin{};
MtkWpa2State gWpa2{};
MtkWifiBssCache *gBssCache = nullptr;

// Hardware & IOKit objects
ifnet_t gIf = nullptr;
IOMemoryDescriptor *gCsrDesc = nullptr;
IOMemoryMap *gCsrMap = nullptr;
IOMemoryDescriptor *gPoolDesc = nullptr;
IOMemoryMap *gPoolMap = nullptr;
MtkWifiHw *gHw = nullptr;
volatile uint32_t gWorkerStarted = 0U;
volatile bool gWorkerStop = false;

uint64_t continuous_ns() {
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns;
}

uint64_t continuous_ms() {
    return continuous_ns() / 1000000ULL;
}

void wifi_delay_us(uint32_t us) {
    if (us >= 2000U) IOSleep(us / 1000U);
    else if (us > 0U) IODelay(us);
}

void wifi_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void wifi_log(const char *fmt, ...) {
    char buf[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    IOLog("NativeMtkWifi: %s\n", buf);
}

void wifi_diag(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void wifi_diag(const char *fmt, ...) {
    if (!gDiag) return;
    char buf[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    IOLog("NativeMtkWifi[DIAG]: %s\n", buf);
}

bool map_mmio_region(uint64_t phys, uint64_t size, IOOptionBits cache_mode,
                     IOMemoryDescriptor **desc_out, IOMemoryMap **map_out,
                     uint8_t **virt_out) {
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(phys), static_cast<IOByteCount>(size), kIODirectionInOut);
    if (!desc) return false;
    IOMemoryMap *map = desc->map(cache_mode);
    if (!map) {
        desc->release();
        return false;
    }
    *desc_out = desc;
    *map_out = map;
    *virt_out = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
    return *virt_out != nullptr;
}

/* =========================================================================
 * BSD Link & Apple80211 Kernel Event Notifications
 * ========================================================================= */
void post_a80211_event(uint32_t code, const void *payload, size_t len) {
    char name[16] = "en0";
    struct kev_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.vendor_code = KEV_VENDOR_APPLE;
    msg.kev_class = MTK_KEV_IEEE80211_CLASS;
    msg.kev_subclass = MTK_KEV_IEEE80211_SUBCLASS;
    msg.event_code = code;
    msg.dv[0].data_length = sizeof(name);
    msg.dv[0].data_ptr = name;
    if (payload && len > 0U) {
        msg.dv[1].data_length = static_cast<uint32_t>(len);
        msg.dv[1].data_ptr = const_cast<void *>(payload);
    }
    (void)mtk_wifi_kev_post(&msg);
}

void post_bsd_link(bool up) {
    if (!gIf) return;
    ifnet_set_flags(gIf, up ? IFF_RUNNING : 0, IFF_RUNNING);
    struct net_event_data ned;
    memset(&ned, 0, sizeof(ned));
    ned.if_family = IFNET_FAMILY_ETHERNET;
    ned.if_unit = 0;
    snprintf(ned.if_name, sizeof(ned.if_name), "en");
    struct kev_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.vendor_code = KEV_VENDOR_APPLE;
    msg.kev_class = KEV_NETWORK_CLASS;
    msg.kev_subclass = KEV_DL_SUBCLASS;
    msg.event_code = up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF;
    msg.dv[0].data_length = sizeof(ned);
    msg.dv[0].data_ptr = &ned;
    (void)mtk_wifi_kev_post(&msg);
}

void post_link_up_events() {
    if (++gConnectionId == 0U) gConnectionId = 1U;
    post_bsd_link(true);
    post_a80211_event(MTK_A80211_EV_ASSOC_DONE, nullptr, 0U);
    MtkApple80211BssidEvent bev{};
    bev.reason = 3U; /* BSSID_CHANGE_REASON_LINK_UP_JOIN */
    post_a80211_event(MTK_A80211_EV_SSID_CHANGED, nullptr, 0U);
    post_a80211_event(MTK_A80211_EV_BSSID_CHANGED, &bev, sizeof(bev));
    MtkApple80211LinkEvent lev{};
    lev.rssi = gStaRssi;
    lev.noise = static_cast<uint16_t>(-95);
    lev.snr = static_cast<uint16_t>((gStaRssi > -95) ? (gStaRssi + 95) : 0);
    post_a80211_event(MTK_A80211_EV_LINK_CHANGED, &lev, sizeof(lev));
}

void post_link_down_events(bool involuntary, uint32_t reason) {
    post_bsd_link(false);
    MtkApple80211LinkEvent lev{};
    lev.down = 1U;
    lev.involuntary = involuntary ? 1U : 0U;
    lev.reason = reason;
    post_a80211_event(MTK_A80211_EV_LINK_CHANGED, &lev, sizeof(lev));
    MtkApple80211BssidEvent bev{};
    bev.reason = 2U; /* BSSID_CHANGE_REASON_LINK_DOWN */
    post_a80211_event(MTK_A80211_EV_SSID_CHANGED, nullptr, 0U);
    post_a80211_event(MTK_A80211_EV_BSSID_CHANGED, &bev, sizeof(bev));
}

/* =========================================================================
 * Thread-Safe TX Ring & MSDU Token Wrappers
 * ========================================================================= */
int locked_tx_raw(uint32_t qid, const void *data, size_t len) {
    if (!gHw || !gTxLock) return -ENODEV;
    IOLockLock(gTxLock);
    const int rc = mtk_wifi_tx_ring_submit_raw(gHw, qid, data, len);
    IOLockUnlock(gTxLock);
    return rc;
}

int locked_tx_mcu_80211(uint8_t wlan_idx, bool is_5g, bool no_ack, bool encrypted,
                        const uint8_t *frame80211, size_t frame_len) {
    uint8_t buf[2048];
    const size_t total = mtk_wifi_tx_build_mcu_80211(
        buf, sizeof(buf), wlan_idx, 0U, is_5g, no_ack, encrypted, 0U, frame80211, frame_len);
    if (total == 0U) return -EMSGSIZE;
    return locked_tx_raw(MTK_TXQ_CMD, buf, total);
}

int locked_token_alloc() {
    if (!gHw || !gTokenLock) return -ENODEV;
    IOLockLock(gTokenLock);
    const int id = mtk_wifi_token_alloc(gHw);
    IOLockUnlock(gTokenLock);
    return id;
}

void locked_token_free(uint16_t id) {
    if (!gHw || !gTokenLock) return;
    IOLockLock(gTokenLock);
    mtk_wifi_token_free(gHw, id);
    IOLockUnlock(gTokenLock);
}

/* =========================================================================
 * RX0/RX1 Dispatch, MCU Event Handler & BSD mbuf RX Delivery
 * ========================================================================= */
void deliver_rx_eth_to_bsd(const uint8_t *eth, size_t len) {
    if (!gIf || !eth || len < 14U || len > 2000U) return;
    constexpr size_t kAlign = 2U;
    mbuf_t m = nullptr;
    if (mbuf_allocpacket(MBUF_DONTWAIT, len + kAlign, nullptr, &m) != 0 || !m) return;

    size_t done = 0U;
    bool first = true;
    for (mbuf_t n = m; n && done < len; n = mbuf_next(n)) {
        size_t room = mbuf_maxlen(n) - mbuf_leadingspace(n);
        if (first) {
            if (room < kAlign + 14U) {
                done = 0U;
                break;
            }
            mbuf_setdata(n, static_cast<uint8_t *>(mbuf_datastart(n)) +
                                mbuf_leadingspace(n) + kAlign, 0);
            room -= kAlign;
            first = false;
        }
        const size_t take = ((len - done) < room) ? (len - done) : room;
        memcpy(mbuf_data(n), eth + done, take);
        mbuf_setlen(n, take);
        done += take;
    }
    if (done != len) {
        mbuf_freem(m);
        return;
    }

    mbuf_pkthdr_setlen(m, len);
    mbuf_pkthdr_setrcvif(m, gIf);
    bpf_tap_in(gIf, DLT_EN10MB, m, nullptr, 0);
    mbuf_pkthdr_setheader(m, mbuf_data(m));
    mbuf_adj(m, 14);
    mbuf_setnextpkt(m, nullptr);

    struct ifnet_stat_increment_param inc{};
    inc.packets_in = 1;
    inc.bytes_in = static_cast<uint32_t>(len);
    if (ifnet_input(gIf, m, &inc) == 0) {
        native_mtk_wifi_stats[6] = native_mtk_wifi_stats[6] + 1;
    }
}

void handle_rx_eapol_frame(const uint8_t *eapol, size_t eapol_len) {
    if (__atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) != kStaKeys) return;
    uint8_t reply[256];
    size_t reply_len = 0U;
    const int action = mtk_wpa2_handle_eapol(&gWpa2, eapol, eapol_len,
                                             reply, sizeof(reply), &reply_len);
    if (action == MTK_WPA2_RX_BAD_MIC) {
        wifi_log("WPA2 4-way handshake MIC/ANonce failure");
        __atomic_store_n(&gEapolBadKey, true, __ATOMIC_RELEASE);
        return;
    }
    if (action == MTK_WPA2_RX_SEND_MSG2 || action == MTK_WPA2_RX_SEND_MSG4) {
        uint8_t f80211[320];
        const size_t flen = mtk_wifi_wrap_80211_eapol(
            f80211, sizeof(f80211), gStaBssid, gMac, reply, reply_len, gMgmtSeq++);
        if (flen > 0U) {
            (void)locked_tx_mcu_80211(kMtkStaApWlanIdx, gStaChannel >= 36U, false, false,
                                      f80211, flen);
        }
        if (action == MTK_WPA2_RX_SEND_MSG4) {
            __atomic_store_n(&gEapolKeysReady, true, __ATOMIC_RELEASE);
        }
    }
}

void handle_rx_80211_frame(const MtkWifiRxParsed &rx) {
    if (!rx.payload || rx.payload_len < 10U) return;
    const uint16_t fc = mtk_le16_rd(rx.payload);
    const uint8_t ftype = static_cast<uint8_t>((fc >> 2) & 0x03U);
    const uint8_t stype = static_cast<uint8_t>((fc >> 4) & 0x0FU);
    const int8_t rssi = rx.has_rssi ? rx.rssi_dbm : static_cast<int8_t>(-70);

    if (ftype == 0U) { /* Management */
        if ((stype == 8U || stype == 5U) && gBssCache && gBssLock) {
            IOLockLock(gBssLock);
            (void)mtk_wifi_bss_ingest_mgmt(gBssCache, rx.payload, rx.payload_len,
                                           rx.channel, rssi, continuous_ms());
            IOLockUnlock(gBssLock);
            if (__atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) == kStaUp &&
                rx.payload_len >= 22U && memcmp(rx.payload + 16U, gStaBssid, 6U) == 0 &&
                rx.has_rssi) {
                gStaRssi = rssi;
            }
        } else if (stype == 11U && rx.payload_len >= 30U &&
                   __atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) == kStaAuth &&
                   memcmp(rx.payload + 16U, gStaBssid, 6U) == 0) {
            /* Authentication Response (seq 2) */
            const uint16_t auth_seq = mtk_le16_rd(rx.payload + 26U);
            if (auth_seq == 2U) {
                __atomic_store_n(&gAuthRxStatus, mtk_le16_rd(rx.payload + 28U), __ATOMIC_RELEASE);
                __atomic_store_n(&gAuthRxDone, true, __ATOMIC_RELEASE);
            }
        } else if (stype == 1U && rx.payload_len >= 30U &&
                   __atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) == kStaAssoc &&
                   memcmp(rx.payload + 16U, gStaBssid, 6U) == 0) {
            /* Association Response */
            __atomic_store_n(&gAssocRxStatus, mtk_le16_rd(rx.payload + 26U), __ATOMIC_RELEASE);
            __atomic_store_n(&gAssocRxAid,
                             static_cast<uint16_t>(mtk_le16_rd(rx.payload + 28U) & 0x3FFFU),
                             __ATOMIC_RELEASE);
            __atomic_store_n(&gAssocRxDone, true, __ATOMIC_RELEASE);
        } else if ((stype == 12U || stype == 10U) && rx.payload_len >= 26U &&
                   __atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) >= kStaAuth &&
                   memcmp(rx.payload + 16U, gStaBssid, 6U) == 0) {
            /* Deauth / Disassoc from AP */
            __atomic_store_n(&gDisconnectReq, true, __ATOMIC_RELEASE);
        }
        return;
    }

    if (ftype == 2U) { /* 802.11 Data */
        uint8_t eth[2048];
        const size_t eth_len = mtk_wifi_80211_data_to_eth(rx.payload, rx.payload_len,
                                                          eth, sizeof(eth));
        if (eth_len < 14U) return;
        const uint16_t ethertype = mtk_be16_rd(eth + 12U);
        if (ethertype == 0x888EU) {
            handle_rx_eapol_frame(eth + 14U, eth_len - 14U);
        } else if (__atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) == kStaUp) {
            deliver_rx_eth_to_bsd(eth, eth_len);
        }
    }
}

void handle_mcu_event(const uint8_t *buf, size_t len) {
    if (!buf || len < sizeof(MtkWifiEvtHdr)) return;
    const auto *eh = reinterpret_cast<const MtkWifiEvtHdr *>(buf);
    const uint8_t *body = buf + sizeof(MtkWifiEvtHdr);
    const size_t body_len = len - sizeof(MtkWifiEvtHdr);

    if (__atomic_load_n(&gMcuWaiting, __ATOMIC_ACQUIRE) &&
        eh->seq_num == __atomic_load_n(&gMcuWaitSeq, __ATOMIC_ACQUIRE)) {
        const uint8_t want = __atomic_load_n(&gMcuWaitEid, __ATOMIC_ACQUIRE);
        if (want == 0U || eh->eid == want || eh->eid == EID_CMD_RESULT) {
            const size_t copy = (body_len < sizeof(gMcuRespBuf)) ? body_len : sizeof(gMcuRespBuf);
            if (copy > 0U) memcpy(gMcuRespBuf, body, copy);
            gMcuRespLen = copy;
            __atomic_store_n(&gMcuWaiting, false, __ATOMIC_RELEASE);
            return;
        }
    }

    switch (eh->eid) {
        case EID_SCAN_DONE:
            if (__atomic_exchange_n(&gScanActive, false, __ATOMIC_ACQ_REL)) {
                if (__atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) == kStaScanning) {
                    __atomic_store_n(&gStaState, kStaIdle, __ATOMIC_RELEASE);
                }
                gScanCursor = 0U;
                post_a80211_event(MTK_A80211_EV_SCAN_DONE, nullptr, 0U);
            }
            break;
        case EID_CH_PRIVILEGE:
            if (body_len >= sizeof(MtkCmdChPrivilege)) {
                const auto *ev = reinterpret_cast<const MtkCmdChPrivilege *>(body);
                if (ev->token_id == __atomic_load_n(&gChPrivWaitTok, __ATOMIC_ACQUIRE)) {
                    __atomic_store_n(&gChPrivStatus, static_cast<int32_t>(ev->action),
                                     __ATOMIC_RELEASE);
                    __atomic_store_n(&gChPrivDone, true, __ATOMIC_RELEASE);
                }
            }
            break;
        case EID_ACTIVATE_STA_REC:
            __atomic_store_n(&gStaActDone, true, __ATOMIC_RELEASE);
            break;
        case EID_ADD_PKEY_DONE:
            __atomic_store_n(&gPkeyDone, true, __ATOMIC_RELEASE);
            break;
        case EID_BSS_BEACON_TIMEOUT:
            if (__atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) == kStaUp) {
                wifi_log("beacon timeout on BSS 0; tearing down link");
                __atomic_store_n(&gDisconnectReq, true, __ATOMIC_RELEASE);
            }
            break;
        default:
            break;
    }
}

uint32_t drain_rx_ring(uint32_t ring_idx) {
    if (!gHw) return 0U;
    uint8_t *scratch = static_cast<uint8_t *>(IOMallocData(MTK_WIFI_RX1_BUF_SIZE));
    if (!scratch) return 0U;

    uint32_t count = 0U;
    const uint32_t limit = gHw->rx[ring_idx].cnt;
    while (count < limit) {
        size_t rx_len = 0U;
        if (mtk_wifi_rx_ring_poll(gHw, ring_idx, scratch, MTK_WIFI_RX1_BUF_SIZE, &rx_len) != 0) {
            break;
        }
        MtkWifiRxParsed parsed{};
        if (gTokenLock) IOLockLock(gTokenLock);
        mtk_wifi_rx_parse_buf(gHw, scratch, rx_len, &parsed);
        if (gTokenLock) IOLockUnlock(gTokenLock);

        if (parsed.kind == MTK_WIFI_RX_MCU_EVENT) {
            handle_mcu_event(parsed.payload, parsed.payload_len);
        } else if (parsed.kind == MTK_WIFI_RX_ETH_DATA) {
            if (parsed.payload_len >= 14U && mtk_be16_rd(parsed.payload + 12U) == 0x888EU) {
                handle_rx_eapol_frame(parsed.payload + 14U, parsed.payload_len - 14U);
            } else if (__atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) == kStaUp) {
                deliver_rx_eth_to_bsd(parsed.payload, parsed.payload_len);
            }
        } else if (parsed.kind == MTK_WIFI_RX_80211_FRAME) {
            handle_rx_80211_frame(parsed);
        }
        count++;
    }

    IOFreeData(scratch, MTK_WIFI_RX1_BUF_SIZE);
    return count;
}

uint32_t poll_wpdma_interrupts() {
    if (!gHw || !gHw->csr) return 0U;
    const uint32_t sta = mtk_wf_rd32(gHw->csr, WF_WPDMA_INT_STA);
    if (sta == 0xFFFFFFFFU) return 0U;
    if (sta != 0U) {
        mtk_wf_wr32(gHw->csr, WF_WPDMA_INT_STA, sta);
        if (sta & WF_INT_MCU2HOST_SW) {
            const uint32_t sw = mtk_wf_rd32(gHw->csr, WF_MCU2HOST_SW_INT_STA);
            if (sw != 0U && sw != 0xFFFFFFFFU) {
                mtk_wf_wr32(gHw->csr, WF_MCU2HOST_SW_INT_STA, sw);
                wifi_diag("MCU2HOST SW IRQ 0x%08x", sw);
            }
        }
    }
    /* Drain RX1 (MCU events + MSDU_REPORT) first, then RX0 (802.11 / Ethernet) */
    uint32_t n = drain_rx_ring(1U);
    n += drain_rx_ring(0U);
    return n;
}

/* =========================================================================
 * Runtime MCU Command Engine (SOC2_2 / gen4m CE)
 * ========================================================================= */
int mcu_send_cmd(uint8_t cid, bool set_cmd, const void *payload, size_t len,
                 bool wait_resp, uint8_t expect_eid,
                 void *resp_buf, size_t resp_sz, size_t *resp_len,
                 bool inline_poll) {
    if (!gHw || !gMcuMtx) return -ENODEV;
    const size_t total = (sizeof(MtkWifiCmdHdr) + len + 3U) & ~static_cast<size_t>(3U);
    if (total > MTK_WIFI_CMD_BUF_SIZE) return -EMSGSIZE;

    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(total));
    if (!buf) return -ENOMEM;

    lck_mtx_lock(gMcuMtx);
    uint8_t seq = static_cast<uint8_t>(__atomic_add_fetch(&gMcuSeq, 1U, __ATOMIC_RELAXED));
    if (seq == 0U) seq = static_cast<uint8_t>(__atomic_add_fetch(&gMcuSeq, 1U, __ATOMIC_RELAXED));

    const size_t built = mtk_wifi_mcu_build_cmd(buf, total, cid, set_cmd, seq, payload, len);
    if (built == 0U) {
        lck_mtx_unlock(gMcuMtx);
        IOFreeData(buf, total);
        return -EINVAL;
    }

    if (wait_resp) {
        __atomic_store_n(&gMcuWaitSeq, seq, __ATOMIC_RELEASE);
        __atomic_store_n(&gMcuWaitEid, expect_eid, __ATOMIC_RELEASE);
        __atomic_store_n(&gMcuWaiting, true, __ATOMIC_RELEASE);
    }

    int rc = locked_tx_raw(MTK_TXQ_CMD, buf, built);
    IOFreeData(buf, total);
    if (rc != 0) {
        if (wait_resp) __atomic_store_n(&gMcuWaiting, false, __ATOMIC_RELEASE);
        lck_mtx_unlock(gMcuMtx);
        return rc;
    }

    if (wait_resp) {
        bool done = false;
        for (uint32_t waited = 0U; waited < kMtkWifiMcuTimeoutMs; waited += 2U) {
            if (inline_poll) (void)poll_wpdma_interrupts();
            if (!__atomic_load_n(&gMcuWaiting, __ATOMIC_ACQUIRE)) {
                done = true;
                break;
            }
            IOSleep(2U);
        }
        if (!done) {
            __atomic_store_n(&gMcuWaiting, false, __ATOMIC_RELEASE);
            lck_mtx_unlock(gMcuMtx);
            wifi_log("MCU cmd 0x%02x (seq=%u) timeout", cid, seq);
            return -ETIMEDOUT;
        }
        if (resp_buf && resp_sz > 0U) {
            const size_t n = (gMcuRespLen < resp_sz) ? gMcuRespLen : resp_sz;
            if (n > 0U) memcpy(resp_buf, gMcuRespBuf, n);
        }
        if (resp_len) *resp_len = gMcuRespLen;
    }

    lck_mtx_unlock(gMcuMtx);
    return 0;
}

void derive_board_mac(uint8_t mac[6], uint8_t **nvram_out, uint32_t *nvram_len_out) {
    uint8_t *nv = nullptr;
    uint32_t nv_len = 0U;
    if (mtk_connsys_read_firmware_file("WIFI", &nv, &nv_len) == 0 && nv) {
        if (nv_len >= MTK_WIFI_NVRAM_MAC_OFF + 6U &&
            mtk_wifi_mac_is_valid_unicast(nv + MTK_WIFI_NVRAM_MAC_OFF)) {
            memcpy(mac, nv + MTK_WIFI_NVRAM_MAC_OFF, 6U);
            if (nvram_out && nvram_len_out && nv_len >= MTK_WIFI_NVRAM_SIZE) {
                *nvram_out = nv;
                *nvram_len_out = nv_len;
                return;
            }
        }
        mtk_connsys_free_firmware_file(nv, nv_len);
    }

    if (gCaps.has_mac && mtk_wifi_mac_is_valid_unicast(gCaps.mac_addr)) {
        memcpy(mac, gCaps.mac_addr, 6U);
        return;
    }

    uint64_t seed = 0x43504441593131ULL;
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (chosen) {
        OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
        if (id && id->getLength() >= sizeof(seed)) {
            memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
        }
        chosen->release();
    }
    mtk_wifi_derive_mac_from_seed(seed, mac);
}

int mcu_boot_init() {
    // 1. CID_GET_NIC_CAPABILITY_V2 (0x8A -> 0xEC)
    uint8_t *cap_buf = static_cast<uint8_t *>(IOMallocData(2048U));
    size_t cap_len = 0U;
    if (cap_buf) {
        if (mcu_send_cmd(CID_GET_NIC_CAPABILITY_V2, false, nullptr, 0U,
                         true, EID_NIC_CAPABILITY_V2, cap_buf, 2048U, &cap_len, true) == 0) {
            mtk_wifi_parse_cap_v2(cap_buf, cap_len, &gCaps);
        } else {
            mtk_wifi_parse_cap_v2(nullptr, 0U, &gCaps);
        }
        IOFreeData(cap_buf, 2048U);
    } else {
        mtk_wifi_parse_cap_v2(nullptr, 0U, &gCaps);
    }

    // 2. CID_BASIC_CONFIG (0x02): native 802.11 mode
    MtkCmdBasicConfig basic{};
    basic.native_80211 = 1U;
    int rc = mcu_send_cmd(CID_BASIC_CONFIG, true, &basic, sizeof(basic),
                          false, 0U, nullptr, 0U, nullptr, true);
    if (rc != 0) return rc;

    // 3. CID_SET_DOMAIN_INFO (0x0F)
    MtkCmdSetDomainInfo dom{};
    mtk_wifi_build_domain_default(&dom);
    (void)mcu_send_cmd(CID_SET_DOMAIN_INFO, true, &dom, sizeof(dom),
                       false, 0U, nullptr, 0U, nullptr, true);

    // 4. Optional NVRAM calibration (0x48) + MAC derivation
    uint8_t *nv = nullptr;
    uint32_t nv_len = 0U;
    derive_board_mac(gMac, &nv, &nv_len);
    if (nv) {
        (void)mcu_send_cmd(CID_SET_NVRAM_SETTINGS, true, nv, MTK_WIFI_NVRAM_SIZE,
                           false, 0U, nullptr, 0U, nullptr, true);
        mtk_connsys_free_firmware_file(nv, nv_len);
    }

    // 5. Disable DBDC on 1x1 SOC2_1X1 (0x28)
    MtkCmdDbdcSetting dbdc{};
    dbdc.dbdc_en = 0U;
    dbdc.cmd_len = static_cast<uint16_t>(sizeof(dbdc));
    (void)mcu_send_cmd(CID_SET_DBDC_PARMS, true, &dbdc, sizeof(dbdc),
                       false, 0U, nullptr, 0U, nullptr, true);

    // 6. RX filter (0x0A)
    MtkCmdRxFilter rxf{};
    rxf.filter = MTK_RX_FILTER_DIRECTED | MTK_RX_FILTER_MULTICAST |
                 MTK_RX_FILTER_ALL_MULTICAST | MTK_RX_FILTER_BROADCAST |
                 MTK_RX_FILTER_AUTH | MTK_RX_FILTER_ACTION;
    (void)mcu_send_cmd(CID_SET_RX_FILTER, true, &rxf, sizeof(rxf),
                       false, 0U, nullptr, 0U, nullptr, true);

    // 7. Activate STA BSS 0 with derived MAC (0x11)
    MtkCmdBssActivateCtrl bss{};
    bss.bss_idx = kMtkStaBssIdx;
    bss.active = 1U;
    bss.net_type = 0U; /* AIS STA */
    bss.own_mac_idx = 0U;
    memcpy(bss.bss_mac, gMac, 6U);
    bss.bmc_wlan_idx = kMtkStaBmcWlanIdx;
    (void)mcu_send_cmd(CID_BSS_ACTIVATE_CTRL, true, &bss, sizeof(bss),
                       false, 0U, nullptr, 0U, nullptr, true);

    wifi_log("MCU ready (wtbl=%u 5G=%u VHT=%u MAC=%02x:%02x:%02x:%02x:%02x:%02x)",
             gCaps.wtbl_entry_num, gCaps.cap_5g, gCaps.cap_vht,
             gMac[0], gMac[1], gMac[2], gMac[3], gMac[4], gMac[5]);
    return 0;
}

/* =========================================================================
 * STA Association & Disconnect Sequences (Run on wifi_runtime_worker)
 * ========================================================================= */
void teardown_station_link(bool involuntary, uint32_t reason) {
    const uint32_t prev = __atomic_exchange_n(&gStaState, kStaIdle, __ATOMIC_ACQ_REL);
    if (prev >= kStaAuth) {
        uint8_t deauth[32];
        const size_t dlen = mtk_wifi_build_deauth(deauth, sizeof(deauth),
                                                  gStaBssid, gMac, 3U, gMgmtSeq++);
        if (dlen > 0U) {
            (void)locked_tx_mcu_80211(kMtkStaApWlanIdx, gStaChannel >= 36U, true, false,
                                      deauth, dlen);
        }
        MtkCmdPmBssAbort pm{};
        pm.bss_idx = kMtkStaBssIdx;
        (void)mcu_send_cmd(CID_PM_BSS_ABORT, true, &pm, sizeof(pm),
                           false, 0U, nullptr, 0U, nullptr, true);
        MtkCmdRemoveStaRecord rm{};
        rm.action_type = 1U; /* BSS */
        rm.sta_idx = kMtkStaApWlanIdx;
        rm.bss_idx = kMtkStaBssIdx;
        (void)mcu_send_cmd(CID_REMOVE_STA_RECORD, true, &rm, sizeof(rm),
                           false, 0U, nullptr, 0U, nullptr, true);
        MtkCmdSetBssInfo bi{};
        mtk_wifi_build_bss_info(&bi, kMtkStaBssIdx, false, gStaChannel, false,
                                MTK_WIFI_WTBL_INVALID, kMtkStaBmcWlanIdx,
                                gStaSsid, gStaSsidLen, gStaBssid);
        (void)mcu_send_cmd(CID_SET_BSS_INFO, true, &bi, sizeof(bi),
                           false, 0U, nullptr, 0U, nullptr, true);
    }
    if (gChPrivHeld) {
        MtkCmdChPrivilege ab{};
        ab.bss_idx = kMtkStaBssIdx;
        ab.token_id = gChPrivToken;
        ab.action = MTK_CH_PRIV_ACT_ABORT;
        ab.dbdc_band = MTK_DBDC_BAND_AUTO;
        (void)mcu_send_cmd(CID_CH_PRIVILEGE, true, &ab, sizeof(ab),
                           false, 0U, nullptr, 0U, nullptr, true);
        gChPrivHeld = false;
    }
    memset(gStaBssid, 0, sizeof(gStaBssid));
    memset(gStaSsid, 0, sizeof(gStaSsid));
    gStaSsidLen = 0U;
    gStaChannel = 0U;
    gStaWpa2 = false;
    gStaAid = 0U;
    if (prev == kStaUp) {
        post_link_down_events(involuntary, reason);
    }
}

bool wait_flag_polling(volatile bool *flag, uint32_t timeout_ms) {
    for (uint32_t waited = 0U; waited < timeout_ms; waited += 2U) {
        (void)poll_wpdma_interrupts();
        if (__atomic_load_n(flag, __ATOMIC_ACQUIRE)) return true;
        IOSleep(2U);
    }
    return false;
}

void execute_pending_join() {
    PendingJoin req{};
    if (gBssLock) IOLockLock(gBssLock);
    req = gPendingJoin;
    gPendingJoin.active = false;
    if (gBssLock) IOLockUnlock(gBssLock);
    __atomic_store_n(&gJoinReqPending, false, __ATOMIC_RELEASE);
    if (!req.active || !__atomic_load_n(&gPower, __ATOMIC_ACQUIRE)) return;

    teardown_station_link(false, 0U);

    // Resolve target AP from BSS cache
    bool found = false;
    MtkWifiBssEntry best{};
    if (gBssCache && gBssLock) {
        IOLockLock(gBssLock);
        int8_t best_rssi = -128;
        for (uint32_t i = 0U; i < MTK_WIFI_BSS_CACHE_MAX; ++i) {
            const MtkWifiBssEntry &e = gBssCache->entries[i];
            if (!e.valid) continue;
            if (req.has_bssid && memcmp(e.bssid, req.bssid, 6U) != 0) continue;
            if (e.ssid_len != req.ssid_len || memcmp(e.ssid, req.ssid, req.ssid_len) != 0) continue;
            if (!found || e.rssi_dbm > best_rssi) {
                best = e;
                best_rssi = e.rssi_dbm;
                found = true;
            }
        }
        IOLockUnlock(gBssLock);
    }
    if (!found && !req.has_bssid) {
        wifi_log("join target SSID not found in scan cache");
        __atomic_store_n(&gAssocResult, kAssocFailed, __ATOMIC_RELEASE);
        post_a80211_event(MTK_A80211_EV_ASSOC_DONE, nullptr, 0U);
        return;
    }

    memcpy(gStaBssid, found ? best.bssid : req.bssid, 6U);
    gStaSsidLen = req.ssid_len;
    memcpy(gStaSsid, req.ssid, req.ssid_len);
    gStaChannel = found ? best.channel : (req.channel ? req.channel : 1U);
    gStaRssi = found ? best.rssi_dbm : static_cast<int8_t>(-65);
    gStaWpa2 = req.is_wpa2;

    // 1. Request Channel Privilege for target AP channel
    MtkCmdChPrivilege cp{};
    const uint8_t tok = static_cast<uint8_t>(__atomic_add_fetch(&gMcuSeq, 1U, __ATOMIC_RELAXED) | 1U);
    cp.bss_idx = kMtkStaBssIdx;
    cp.token_id = tok;
    cp.action = MTK_CH_PRIV_ACT_REQ;
    cp.primary_ch = gStaChannel;
    cp.rf_band = (gStaChannel >= 36U) ? 2U : 1U;
    cp.req_type = MTK_CH_PRIV_REQ_JOIN;
    cp.dbdc_band = MTK_DBDC_BAND_AUTO;
    cp.max_interval_ms = 5000U;
    __atomic_store_n(&gChPrivWaitTok, tok, __ATOMIC_RELEASE);
    __atomic_store_n(&gChPrivDone, false, __ATOMIC_RELEASE);
    __atomic_store_n(&gChPrivStatus, -1, __ATOMIC_RELEASE);
    if (mcu_send_cmd(CID_CH_PRIVILEGE, true, &cp, sizeof(cp),
                     false, 0U, nullptr, 0U, nullptr, true) != 0 ||
        !wait_flag_polling(&gChPrivDone, 2000U) ||
        __atomic_load_n(&gChPrivStatus, __ATOMIC_ACQUIRE) != 0) {
        wifi_log("CH_PRIVILEGE grant failed on ch %u", gStaChannel);
        __atomic_store_n(&gAssocResult, kAssocTimeout, __ATOMIC_RELEASE);
        post_a80211_event(MTK_A80211_EV_ASSOC_DONE, nullptr, 0U);
        return;
    }
    gChPrivHeld = true;
    gChPrivToken = tok;

    // 2. Program BSS info (pre-connect) & STA record (STATE_1)
    MtkCmdSetBssInfo bi{};
    mtk_wifi_build_bss_info(&bi, kMtkStaBssIdx, false, gStaChannel, gStaWpa2,
                            kMtkStaApWlanIdx, kMtkStaBmcWlanIdx,
                            gStaSsid, gStaSsidLen, gStaBssid);
    (void)mcu_send_cmd(CID_SET_BSS_INFO, true, &bi, sizeof(bi),
                       false, 0U, nullptr, 0U, nullptr, true);

    MtkCmdUpdateStaRecord sr{};
    mtk_wifi_build_sta_record(&sr, kMtkStaBssIdx, kMtkStaApWlanIdx, kMtkStaApWlanIdx,
                              gStaBssid, 0U, gStaChannel, MTK_STA_STATE_1);
    __atomic_store_n(&gStaActDone, false, __ATOMIC_RELEASE);
    (void)mcu_send_cmd(CID_UPDATE_STA_RECORD, true, &sr, sizeof(sr),
                       false, 0U, nullptr, 0U, nullptr, true);
    (void)wait_flag_polling(&gStaActDone, 500U);

    // 3. 802.11 Open System Authentication
    __atomic_store_n(&gStaState, kStaAuth, __ATOMIC_RELEASE);
    __atomic_store_n(&gAuthRxDone, false, __ATOMIC_RELEASE);
    uint8_t mgmt[160];
    size_t mlen = mtk_wifi_build_auth_req(mgmt, sizeof(mgmt), gStaBssid, gMac, gMgmtSeq++);
    if (locked_tx_mcu_80211(kMtkStaApWlanIdx, gStaChannel >= 36U, false, false, mgmt, mlen) != 0 ||
        !wait_flag_polling(&gAuthRxDone, 1500U) ||
        __atomic_load_n(&gAuthRxStatus, __ATOMIC_ACQUIRE) != 0U) {
        wifi_log("802.11 Auth failed (status=%u)",
                 static_cast<unsigned>(__atomic_load_n(&gAuthRxStatus, __ATOMIC_ACQUIRE)));
        teardown_station_link(false, 0U);
        __atomic_store_n(&gAssocResult, kAssocFailed, __ATOMIC_RELEASE);
        post_a80211_event(MTK_A80211_EV_ASSOC_DONE, nullptr, 0U);
        return;
    }

    // 4. 802.11 Association Request
    __atomic_store_n(&gStaState, kStaAssoc, __ATOMIC_RELEASE);
    __atomic_store_n(&gAssocRxDone, false, __ATOMIC_RELEASE);
    mlen = mtk_wifi_build_assoc_req(mgmt, sizeof(mgmt), gStaBssid, gMac,
                                    gStaSsid, gStaSsidLen, gStaChannel >= 36U,
                                    gStaWpa2, gMgmtSeq++);
    if (locked_tx_mcu_80211(kMtkStaApWlanIdx, gStaChannel >= 36U, false, false, mgmt, mlen) != 0 ||
        !wait_flag_polling(&gAssocRxDone, 1500U) ||
        __atomic_load_n(&gAssocRxStatus, __ATOMIC_ACQUIRE) != 0U) {
        wifi_log("802.11 Assoc failed (status=%u)",
                 static_cast<unsigned>(__atomic_load_n(&gAssocRxStatus, __ATOMIC_ACQUIRE)));
        teardown_station_link(false, 0U);
        __atomic_store_n(&gAssocResult, kAssocFailed, __ATOMIC_RELEASE);
        post_a80211_event(MTK_A80211_EV_ASSOC_DONE, nullptr, 0U);
        return;
    }
    gStaAid = __atomic_load_n(&gAssocRxAid, __ATOMIC_ACQUIRE);

    // 5. Commit connected BSS + STA STATE_3 + WMM + PM_BSS_CONNECTED
    mtk_wifi_build_bss_info(&bi, kMtkStaBssIdx, true, gStaChannel, gStaWpa2,
                            kMtkStaApWlanIdx, kMtkStaBmcWlanIdx,
                            gStaSsid, gStaSsidLen, gStaBssid);
    (void)mcu_send_cmd(CID_SET_BSS_INFO, true, &bi, sizeof(bi),
                       false, 0U, nullptr, 0U, nullptr, true);

    mtk_wifi_build_sta_record(&sr, kMtkStaBssIdx, kMtkStaApWlanIdx, kMtkStaApWlanIdx,
                              gStaBssid, gStaAid, gStaChannel, MTK_STA_STATE_3);
    __atomic_store_n(&gStaActDone, false, __ATOMIC_RELEASE);
    (void)mcu_send_cmd(CID_UPDATE_STA_RECORD, true, &sr, sizeof(sr),
                       false, 0U, nullptr, 0U, nullptr, true);
    (void)wait_flag_polling(&gStaActDone, 500U);

    MtkCmdUpdateWmmParms wmm{};
    mtk_wifi_build_default_wmm(&wmm, kMtkStaBssIdx);
    (void)mcu_send_cmd(CID_UPDATE_WMM_PARMS, true, &wmm, sizeof(wmm),
                       false, 0U, nullptr, 0U, nullptr, true);

    MtkCmdPmBssConnected pmc{};
    pmc.bss_idx = kMtkStaBssIdx;
    pmc.dtim_period = 1U;
    pmc.assoc_id = gStaAid;
    pmc.beacon_interval = found && best.beacon_interval ? best.beacon_interval : 100U;
    (void)mcu_send_cmd(CID_PM_BSS_CONNECTED, true, &pmc, sizeof(pmc),
                       false, 0U, nullptr, 0U, nullptr, true);

    // 6. WPA2-PSK 4-Way EAPOL Handshake & HW CCMP Key Install
    if (gStaWpa2) {
        uint8_t snonce[32];
        read_random(snonce, sizeof(snonce));
        mtk_wpa2_init(&gWpa2, req.pmk, gMac, gStaBssid, snonce);
        memset(&req.pmk, 0, sizeof(req.pmk));
        __atomic_store_n(&gEapolKeysReady, false, __ATOMIC_RELEASE);
        __atomic_store_n(&gEapolBadKey, false, __ATOMIC_RELEASE);
        __atomic_store_n(&gStaState, kStaKeys, __ATOMIC_RELEASE);

        bool hs_ok = false;
        for (uint32_t waited = 0U; waited < 5000U; waited += 2U) {
            (void)poll_wpdma_interrupts();
            if (__atomic_load_n(&gEapolBadKey, __ATOMIC_ACQUIRE)) break;
            if (__atomic_load_n(&gEapolKeysReady, __ATOMIC_ACQUIRE)) {
                hs_ok = true;
                break;
            }
            IOSleep(2U);
        }
        if (!hs_ok) {
            const int32_t res = __atomic_load_n(&gEapolBadKey, __ATOMIC_ACQUIRE)
                                    ? kAssocBadKey
                                    : kAssocTimeout;
            wifi_log("WPA2 4-way handshake failed (res=%d)", res);
            teardown_station_link(false, 0U);
            __atomic_store_n(&gAssocResult, res, __ATOMIC_RELEASE);
            post_a80211_event(MTK_A80211_EV_ASSOC_DONE, nullptr, 0U);
            return;
        }

        // Install PTK (TK = PTK[32..47]) into AP WTBL
        MtkCmdKey pkey{};
        mtk_wifi_build_ccmp_key(&pkey, true, true, kMtkStaBssIdx, kMtkStaApWlanIdx, 0U,
                                gStaBssid, gWpa2.ptk + 32U);
        __atomic_store_n(&gPkeyDone, false, __ATOMIC_RELEASE);
        (void)mcu_send_cmd(CID_ADD_REMOVE_KEY, true, &pkey, sizeof(pkey),
                           false, 0U, nullptr, 0U, nullptr, true);
        (void)wait_flag_polling(&gPkeyDone, 500U);

        // Install GTK if unwrapped from EAPOL Message 3
        if (gWpa2.has_gtk) {
            MtkCmdKey gkey{};
            mtk_wifi_build_ccmp_key(&gkey, true, false, kMtkStaBssIdx, kMtkStaBmcWlanIdx,
                                    gWpa2.gtk_id, gStaBssid, gWpa2.gtk);
            (void)mcu_send_cmd(CID_ADD_REMOVE_KEY, true, &gkey, sizeof(gkey),
                               false, 0U, nullptr, 0U, nullptr, true);
        }
        memset(&gWpa2, 0, sizeof(gWpa2));
    }

    __atomic_store_n(&gStaState, kStaUp, __ATOMIC_RELEASE);
    __atomic_store_n(&gAssocResult, kAssocOk, __ATOMIC_RELEASE);
    wifi_log("associated on ch %u (AID=%u, %s)", gStaChannel, gStaAid,
             gStaWpa2 ? "WPA2-PSK/CCMP" : "Open");
    post_link_up_events();
}

/* =========================================================================
 * N9 Wi-Fi RAM Code Download over TX Ring 3 / RX Ring 1
 * ========================================================================= */
int fwdl_poll_rx1_ack(MtkWifiHw *wf, uint8_t expected_seq, uint32_t timeout_ms) {
    uint8_t rx[128];
    size_t rx_len = 0U;
    for (uint32_t waited = 0U; waited < timeout_ms; ++waited) {
        if (mtk_wifi_rx_ring_poll(wf, 1U, rx, sizeof(rx), &rx_len) == 0) {
            if (rx_len < sizeof(MtkMacRxd) + sizeof(MtkInitEvtHdr) + sizeof(MtkInitEvtCmdResult)) {
                return -EIO;
            }
            const auto *eh = reinterpret_cast<const MtkInitEvtHdr *>(rx + sizeof(MtkMacRxd));
            const auto *res = reinterpret_cast<const MtkInitEvtCmdResult *>(eh + 1);
            if (eh->eid != INIT_EVT_ID_CMD_RESULT || eh->seq_num != expected_seq ||
                res->status != 0U) {
                return -EIO;
            }
            return 0;
        }
        IOSleep(1U);
    }
    return -ETIMEDOUT;
}

int fwdl_send_init_cmd(MtkWifiHw *wf, uint8_t cid, uint8_t seq,
                       const void *payload, size_t payload_len, bool wait_ack) {
    uint8_t pkt[128];
    const size_t total = mtk_wifi_build_init_cmd(pkt, sizeof(pkt), cid, seq, payload, payload_len);
    if (total == 0U) return -EMSGSIZE;
    const int rc = mtk_wifi_tx_ring_submit_raw(wf, MTK_TXQ_FWDL, pkt, total);
    if (rc != 0) return rc;
    return wait_ack ? fwdl_poll_rx1_ack(wf, seq, kMtkWifiFwAckTimeoutMs) : 0;
}

int fwdl_stream_region(MtkWifiHw *wf, const uint8_t *data, size_t len, uint8_t *seq) {
    constexpr size_t kBufSz = sizeof(MtkInitTxHdr) + MTK_FW_SCATTER_CHUNK + 4U;
    uint8_t *chunk_buf = static_cast<uint8_t *>(IOMallocData(kBufSz));
    if (!chunk_buf) return -ENOMEM;

    int rc = 0;
    size_t off = 0U;
    while (off < len) {
        const size_t rem = len - off;
        const size_t chunk = (rem < MTK_FW_SCATTER_CHUNK) ? rem : MTK_FW_SCATTER_CHUNK;
        const size_t total = mtk_wifi_build_fwdl_chunk(chunk_buf, kBufSz, (*seq)++,
                                                       data + off, chunk);
        if (total == 0U) {
            rc = -EINVAL;
            break;
        }
        uint32_t tries = 0U;
        do {
            rc = mtk_wifi_tx_ring_submit_raw(wf, MTK_TXQ_FWDL, chunk_buf, total);
            if (rc == -16) IODelay(100U);
        } while (rc == -16 && ++tries < 2000U);
        if (rc != 0) break;
        off += chunk;
    }
    IOFreeData(chunk_buf, kBufSz);
    return rc;
}

int download_wifi_ram_fw(MtkWifiHw *wf) {
    const char flavor = mtk_connsys_fw_flavor();
    char fname[64];
    snprintf(fname, sizeof(fname), "WIFI_RAM_CODE_soc2_2_1%c_1.bin", flavor);

    uint8_t *fw = nullptr;
    uint32_t fw_len = 0U;
    int rc = mtk_connsys_read_firmware_file(fname, &fw, &fw_len);
    if (rc != 0 || !fw) {
        wifi_log("firmware %s not staged yet (rc=%d)", fname, rc);
        return (rc != 0) ? rc : -ENOENT;
    }

    MtkWifiFwImage img{};
    rc = mtk_wifi_parse_fw_trailer(fw, fw_len, &img);
    if (rc != 0) {
        mtk_connsys_free_firmware_file(fw, fw_len);
        return -EINVAL;
    }

    mtk_wifi_pdma_fwdl_bypass(wf, true);
    uint8_t seq = 0U;
    size_t data_off = 0U;
    uint32_t loaded = 0U;

    for (uint32_t i = 0U; i < img.region_num; ++i) {
        const uint32_t r_addr = img.regions[i].addr;
        const uint32_t r_len = img.regions[i].len;
        const uint8_t feat = img.regions[i].feature_set;
        if (feat & FW_FEAT_NOT_DOWNLOAD) {
            data_off += r_len;
            continue;
        }
        if (feat & FW_FEAT_DL_TO_EMI) {
            rc = mtk_connsys_emi_write(r_addr & 0x00FFFFFFU, fw + data_off, r_len);
            if (rc != 0) break;
            data_off += r_len;
            loaded++;
            continue;
        }
        MtkInitCmdDlCfg dl_cfg{ r_addr, r_len, mtk_wifi_fwdl_data_mode(feat) };
        rc = fwdl_send_init_cmd(wf, INIT_CMD_ID_DOWNLOAD_CONFIG, seq++,
                                &dl_cfg, sizeof(dl_cfg), true);
        if (rc != 0) break;
        rc = fwdl_stream_region(wf, fw + data_off, r_len, &seq);
        if (rc != 0) break;
        data_off += r_len;
        loaded++;
    }

    if (rc == 0) {
        MtkInitCmdWifiStart start_cmd{};
        if (img.ram_entry != 0U) {
            start_cmd.override_flag = FW_START_OVERRIDE_ADDR;
            start_cmd.addr = img.ram_entry;
        }
        rc = fwdl_send_init_cmd(wf, INIT_CMD_ID_WIFI_START, seq++,
                                &start_cmd, sizeof(start_cmd), true);
    }

    mtk_wifi_pdma_fwdl_bypass(wf, false);
    mtk_connsys_free_firmware_file(fw, fw_len);
    native_mtk_wifi_stats[2] = static_cast<int32_t>(loaded);
    if (rc != 0) return rc;

    for (uint32_t waited = 0U; waited < kMtkWifiBootTimeoutMs; waited += 5U) {
        const uint32_t misc = mtk_wf_rd32(wf->csr, WF_CONN_ON_MISC);
        if (misc == 0xFFFFFFFFU) return -ENODEV;
        if ((misc & WF_CONN_ON_MISC_READY_MASK) == WF_CONN_ON_MISC_READY_MASK) {
            return 0;
        }
        IOSleep(5U);
    }
    return -ETIMEDOUT;
}

/* =========================================================================
 * Apple80211 Request Handler (BSD ioctl + NativeMtkWifiUserClient RPC)
 * ========================================================================= */
int copy_out(const MtkApple80211Req &rq, const void *src, size_t size) {
    if (rq.req_len == 0U || rq.req_data == 0ULL) return EINVAL;
    const size_t n = (rq.req_len < size) ? rq.req_len : size;
    if (rq.req_kernel != 0U) {
        memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(rq.req_data)), src, n);
        return 0;
    }
    return copyout(src, static_cast<user_addr_t>(rq.req_data), n);
}

int copy_in(const MtkApple80211Req &rq, void *dst, size_t size) {
    if (rq.req_data == 0ULL) return EINVAL;
    memset(dst, 0, size);
    const size_t n = (rq.req_len < size) ? rq.req_len : size;
    if (rq.req_kernel != 0U) {
        memcpy(dst, reinterpret_cast<const void *>(static_cast<uintptr_t>(rq.req_data)), n);
        return 0;
    }
    return copyin(static_cast<user_addr_t>(rq.req_data), dst, n);
}

int answer_value(MtkApple80211Req &rq, uint32_t value) {
    if (rq.req_len == 0U || rq.req_data == 0ULL) {
        rq.req_val = static_cast<int32_t>(value);
        return 0;
    }
    const uint32_t w[2] = { 1U, value };
    return copy_out(rq, w, sizeof(w));
}

int answer_bytes(MtkApple80211Req &rq, const void *src, uint32_t size) {
    if (rq.req_data == 0ULL) return EINVAL;
    const uint32_t n = (rq.req_len < size) ? rq.req_len : size;
    rq.req_len = size;
    if (rq.req_kernel != 0U) {
        memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(rq.req_data)), src, n);
        return 0;
    }
    return copyout(src, static_cast<user_addr_t>(rq.req_data), n);
}

void fill_scan_result_from_bss(MtkApple80211ScanResult &r, const MtkWifiBssEntry &b,
                               uint32_t req_len) {
    memset(&r, 0, sizeof(r));
    r.version = 1U;
    mtk_a80211_fill_channel(&r.ch, b.channel);
    r.noise_known = 1U;
    r.noise = -95;
    r.rssi = b.rssi_dbm;
    r.snr = static_cast<int16_t>((b.rssi_dbm > -95) ? (b.rssi_dbm + 95) : 0);
    r.beacon_interval = b.beacon_interval;
    r.capability = b.capability;
    memcpy(r.bssid, b.bssid, 6U);
    r.ssid_length = b.ssid_len;
    memcpy(r.ssid, b.ssid, 32U);
    const uint64_t now_ms = continuous_ms();
    const uint32_t age_ms =
        (now_ms >= b.last_seen_ms) ? static_cast<uint32_t>(now_ms - b.last_seen_ms) : 0U;
    mtk_a80211_stamp_scan_result(&r, b.ie, b.ie_len, age_ms, continuous_ns(), req_len);
}

void best_country_code(char cc[3]) {
    cc[0] = 'X'; cc[1] = 'X'; cc[2] = '\0';
    if (!gBssCache || !gBssLock) return;
    IOLockLock(gBssLock);
    int8_t best = -128;
    for (uint32_t i = 0U; i < MTK_WIFI_BSS_CACHE_MAX; ++i) {
        const MtkWifiBssEntry &e = gBssCache->entries[i];
        if (e.valid && e.country[0] != 0U && e.rssi_dbm > best) {
            cc[0] = static_cast<char>(e.country[0]);
            cc[1] = static_cast<char>(e.country[1]);
            best = e.rssi_dbm;
        }
    }
    IOLockUnlock(gBssLock);
}

int start_hw_scan(const uint8_t *ssid, uint8_t ssid_len) {
    if (!__atomic_load_n(&gPower, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&gFwReady, __ATOMIC_ACQUIRE)) {
        return ENETDOWN;
    }
    auto *cmd = static_cast<MtkCmdScanReqV2 *>(IOMallocData(sizeof(MtkCmdScanReqV2)));
    if (!cmd) return ENOMEM;

    if (++gScanSeq == 0U) gScanSeq = 1U;
    const uint32_t nch =
        static_cast<uint32_t>(sizeof(kMtkWifiChannels) / sizeof(kMtkWifiChannels[0]));
    mtk_wifi_build_scan_req(cmd, gScanSeq, kMtkStaBssIdx, ssid, ssid_len, kMtkWifiChannels, nch);

    gScanCursor = 0U;
    __atomic_store_n(&gScanActive, true, __ATOMIC_RELEASE);
    if (__atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) == kStaIdle) {
        __atomic_store_n(&gStaState, kStaScanning, __ATOMIC_RELEASE);
    }

    const int rc = mcu_send_cmd(CID_SCAN_REQ_V2, true, cmd, sizeof(*cmd),
                                false, 0U, nullptr, 0U, nullptr, false);
    IOFreeData(cmd, sizeof(MtkCmdScanReqV2));
    if (rc != 0) {
        __atomic_store_n(&gScanActive, false, __ATOMIC_RELEASE);
        return EIO;
    }
    return 0;
}

int handle_apple80211(bool is_set, MtkApple80211Req &rq) {
    native_mtk_wifi_stats[3] = native_mtk_wifi_stats[3] + 1;

    union OutBuf {
        uint8_t                   raw[5120];
        MtkApple80211ChannelsList chans;
        MtkApple80211ScanResult   scan;
    };
    auto *out = static_cast<OutBuf *>(IOMallocData(sizeof(OutBuf)));
    if (!out) return ENOMEM;
    memset(out, 0, sizeof(OutBuf));
    auto *w = reinterpret_cast<uint32_t *>(out->raw);

    int rc = EOPNOTSUPP;
    const uint32_t sta = __atomic_load_n(&gStaState, __ATOMIC_ACQUIRE);

    if (is_set) {
        switch (rq.req_type) {
            case MTK_A80211_POWER: {
                uint32_t in[6] = {};
                if (copy_in(rq, in, sizeof(in)) != 0) {
                    rc = EFAULT;
                } else {
                    const bool next = (in[2] != 0U);
                    __atomic_store_n(&gPower, next, __ATOMIC_RELEASE);
                    native_mtk_wifi_stats[7] = next ? 1 : 0;
                    if (!next) __atomic_store_n(&gDisconnectReq, true, __ATOMIC_RELEASE);
                    post_a80211_event(MTK_A80211_EV_POWER_CHANGED, nullptr, 0U);
                    rc = 0;
                }
                break;
            }
            case MTK_A80211_POWER_SAVE: {
                uint32_t mode = static_cast<uint32_t>(rq.req_val);
                if (rq.req_len >= 8U && rq.req_data != 0ULL) {
                    uint32_t v[2] = {};
                    if (copy_in(rq, v, sizeof(v)) != 0) { rc = EFAULT; break; }
                    mode = v[1];
                } else if (rq.req_len >= 4U && rq.req_data != 0ULL) {
                    if (copy_in(rq, &mode, sizeof(mode)) != 0) { rc = EFAULT; break; }
                }
                if (mode > 7U) {
                    rc = EINVAL;
                } else {
                    __atomic_store_n(&gPowerSaveMode, mode, __ATOMIC_RELEASE);
                    MtkCmdPsProfile ps{ kMtkStaBssIdx, static_cast<uint8_t>(mode ? 2U : 0U), {0,0} };
                    (void)mcu_send_cmd(CID_POWER_SAVE_MODE, true, &ps, sizeof(ps),
                                       false, 0U, nullptr, 0U, nullptr, false);
                    rc = 0;
                }
                break;
            }
            case MTK_A80211_SCAN_REQ: {
                uint8_t ssid[32] = {};
                uint32_t ssid_len = 0U, scan_type = 0U;
                if (rq.req_len >= 0x38U && rq.req_data != 0ULL &&
                    copy_in(rq, out->raw, 0x38U) == 0) {
                    memcpy(&ssid_len, out->raw + 16U, 4U);
                    if (ssid_len <= 32U) memcpy(ssid, out->raw + 20U, ssid_len);
                    memcpy(&scan_type, out->raw + 0x34U, 4U);
                }
                if (scan_type == 3U && gBssCache && gBssCache->count > 0U) {
                    gScanCursor = 0U;
                    rc = 0;
                } else {
                    rc = start_hw_scan((ssid_len > 0U && ssid_len <= 32U) ? ssid : nullptr,
                                       static_cast<uint8_t>(ssid_len <= 32U ? ssid_len : 0U));
                }
                break;
            }
            case MTK_A80211_SCAN_REQ_MULTIPLE: {
                uint32_t scan_type = 0U;
                if (rq.req_len >= 0x204U && rq.req_data != 0ULL &&
                    copy_in(rq, out->raw, 0x204U) == 0) {
                    memcpy(&scan_type, out->raw + 0x200U, 4U);
                }
                if (scan_type == 3U && gBssCache && gBssCache->count > 0U) {
                    gScanCursor = 0U;
                    rc = 0;
                } else {
                    rc = start_hw_scan(nullptr, 0U);
                }
                break;
            }
            case MTK_A80211_SCAN_CACHE_CLEAR:
                if (gBssCache && gBssLock) {
                    IOLockLock(gBssLock);
                    memset(gBssCache, 0, sizeof(*gBssCache));
                    IOLockUnlock(gBssLock);
                }
                gScanCursor = 0U;
                rc = 0;
                break;
            case MTK_A80211_ABORT_SCAN: {
                MtkCmdScanCancel sc{ gScanSeq, 0U, { 0U, 0U } };
                (void)mcu_send_cmd(CID_SCAN_CANCEL, true, &sc, sizeof(sc),
                                   false, 0U, nullptr, 0U, nullptr, false);
                __atomic_store_n(&gScanActive, false, __ATOMIC_RELEASE);
                rc = 0;
                break;
            }
            case MTK_A80211_ASSOCIATE: {
                if (!__atomic_load_n(&gPower, __ATOMIC_ACQUIRE) ||
                    !__atomic_load_n(&gFwReady, __ATOMIC_ACQUIRE)) {
                    rc = ENETDOWN;
                    break;
                }
                if (rq.req_len != sizeof(MtkApple80211AssocReqLegacy) &&
                    rq.req_len != sizeof(MtkApple80211AssocReqModern)) {
                    rc = EINVAL;
                    break;
                }
                if (copy_in(rq, out->raw, rq.req_len) != 0) {
                    rc = EFAULT;
                    break;
                }
                MtkApple80211AssocParams ap{};
                if (rq.req_len == sizeof(MtkApple80211AssocReqModern)) {
                    const auto *m = reinterpret_cast<const MtkApple80211AssocReqModern *>(out->raw);
                    if (m->version != 1U) { rc = EINVAL; break; }
                    ap = m->network;
                } else {
                    const auto *l = reinterpret_cast<const MtkApple80211AssocReqLegacy *>(out->raw);
                    if (l->version != 1U) { rc = EINVAL; break; }
                    ap = l->network;
                }
                if (ap.ssid_length == 0U || ap.ssid_length > 32U || ap.key_length > 64U) {
                    memset(&ap, 0, sizeof(ap));
                    rc = EINVAL;
                    break;
                }

                PendingJoin pj{};
                pj.active = true;
                pj.ssid_len = static_cast<uint8_t>(ap.ssid_length);
                memcpy(pj.ssid, ap.ssid, pj.ssid_len);
                pj.has_bssid = ((ap.bssid[0] | ap.bssid[1] | ap.bssid[2] |
                                 ap.bssid[3] | ap.bssid[4] | ap.bssid[5]) != 0U);
                if (pj.has_bssid) memcpy(pj.bssid, ap.bssid, 6U);

                if (ap.key_length != 0U) {
                    if (ap.key_cipher == 6U && ap.key_length == 32U) {
                        memcpy(pj.pmk, ap.key, 32U);
                        pj.is_wpa2 = true;
                    } else if (ap.key_cipher == 10U && ap.key_length >= 8U && ap.key_length <= 63U) {
                        mtk_wpa2_pbkdf2_sha1(ap.key, ap.key_length, pj.ssid, pj.ssid_len,
                                             4096U, pj.pmk);
                        pj.is_wpa2 = true;
                    } else {
                        memset(&ap, 0, sizeof(ap));
                        memset(&pj, 0, sizeof(pj));
                        rc = EINVAL;
                        break;
                    }
                }

                if (gBssLock) IOLockLock(gBssLock);
                gPendingJoin = pj;
                if (gBssLock) IOLockUnlock(gBssLock);
                memset(&ap, 0, sizeof(ap));
                memset(&pj, 0, sizeof(pj));
                __atomic_store_n(&gAssocResult, kAssocPending, __ATOMIC_RELEASE);
                __atomic_store_n(&gJoinReqPending, true, __ATOMIC_RELEASE);
                rc = 0;
                break;
            }
            case MTK_A80211_DISASSOCIATE:
            case MTK_A80211_DEAUTH:
                __atomic_store_n(&gDisconnectReq, true, __ATOMIC_RELEASE);
                rc = 0;
                break;
            case MTK_A80211_LOCALE:
            case MTK_A80211_COUNTRY_CODE:
            case MTK_A80211_AUTH_TYPE:
            case MTK_A80211_CIPHER_KEY:
                rc = 0;
                break;
            case MTK_A80211_VIRTUAL_IF_STATE:
                if (rq.req_len != sizeof(gVirtualIfState) || rq.req_data == 0ULL) rc = EINVAL;
                else if (copy_in(rq, gVirtualIfState, sizeof(gVirtualIfState)) != 0) rc = EFAULT;
                else rc = 0;
                break;
            case MTK_A80211_PROTO_CLEANUP_DONE:
                if (rq.req_len >= sizeof(uint32_t) && rq.req_data != 0ULL) {
                    if (copy_in(rq, &gLastCleanedConnId, sizeof(uint32_t)) != 0) { rc = EFAULT; break; }
                } else {
                    gLastCleanedConnId = static_cast<uint32_t>(rq.req_val);
                }
                rc = 0;
                break;
            default:
                rc = EOPNOTSUPP;
                break;
        }
    } else {
        switch (rq.req_type) {
            case MTK_A80211_POWER:
                w[0] = 1U;
                w[1] = 1U;
                w[2] = __atomic_load_n(&gPower, __ATOMIC_ACQUIRE) ? 1U : 0U;
                rc = copy_out(rq, w, 24U);
                break;
            case MTK_A80211_STATE: {
                uint32_t a_state = 0U;
                if (__atomic_load_n(&gPower, __ATOMIC_ACQUIRE)) {
                    if (sta == kStaScanning) a_state = 1U;
                    else if (sta == kStaAuth) a_state = 2U;
                    else if (sta == kStaAssoc || sta == kStaKeys) a_state = 3U;
                    else if (sta == kStaUp) a_state = 4U;
                }
                rc = answer_value(rq, a_state);
                break;
            }
            case MTK_A80211_OP_MODE:
                rc = answer_value(rq, 1U);
                break;
            case MTK_A80211_AUTH_TYPE:
                w[0] = 1U;
                w[1] = 1U;
                w[2] = gStaWpa2 ? 0x10U : 0U;
                w[3] = 0U;
                rc = copy_out(rq, w, 16U);
                break;
            case MTK_A80211_POWER_SAVE:
                rc = answer_value(rq, __atomic_load_n(&gPowerSaveMode, __ATOMIC_ACQUIRE));
                break;
            case MTK_A80211_CARD_CAPS:
                mtk_a80211_caps_fill(out->raw);
                rc = answer_bytes(rq, out->raw, MTK_A80211_CAPS_BYTES);
                break;
            case MTK_A80211_PHY_MODE:
                w[0] = 1U;
                w[1] = MTK_A80211_SUPPORTED_MODES;
                w[2] = (sta == kStaUp)
                           ? ((gStaChannel >= 36U) ? MTK_A80211_PHY_11AC : MTK_A80211_PHY_11N)
                           : 0U;
                rc = copy_out(rq, w, 12U);
                break;
            case MTK_A80211_SSID:
                if (sta < kStaAssoc) rc = ENOENT;
                else rc = answer_bytes(rq, gStaSsid, gStaSsidLen);
                break;
            case MTK_A80211_BSSID:
                if (sta < kStaAssoc) rc = ENOENT;
                else rc = answer_bytes(rq, gStaBssid, 6U);
                break;
            case MTK_A80211_CHANNEL:
                if (sta < kStaAuth) {
                    rc = ENOENT;
                } else {
                    w[0] = 1U;
                    mtk_a80211_fill_channel(
                        reinterpret_cast<MtkApple80211Channel *>(out->raw + 4U), gStaChannel);
                    rc = copy_out(rq, w, 16U);
                }
                break;
            case MTK_A80211_RSSI:
            case MTK_A80211_NOISE:
                if (rq.req_type == MTK_A80211_RSSI && sta != kStaUp) {
                    rc = ENOENT;
                } else {
                    const uint32_t v = static_cast<uint32_t>(
                        (rq.req_type == MTK_A80211_RSSI) ? static_cast<int32_t>(gStaRssi) : -95);
                    w[0] = 1U; w[1] = 1U; w[2] = 0U;
                    for (unsigned i = 3U; i < 13U; ++i) w[i] = v;
                    rc = copy_out(rq, w, 13U * 4U);
                }
                break;
            case MTK_A80211_RATE:
                rc = answer_value(rq, (sta == kStaUp) ? 72U : 0U);
                break;
            case MTK_A80211_MCS:
                rc = answer_value(rq, (sta == kStaUp) ? 7U : 0U);
                break;
            case MTK_A80211_ASSOCIATE_RESULT:
                rc = answer_value(rq, static_cast<uint32_t>(
                                          __atomic_load_n(&gAssocResult, __ATOMIC_ACQUIRE)));
                break;
            case MTK_A80211_TX_POWER:
                rc = answer_value(rq, 15U);
                break;
            case MTK_A80211_DRIVER_VERSION:
                strlcpy(reinterpret_cast<char *>(out->raw), "NativeMtkWifi 2.0", 256U);
                rc = copy_out(rq, out->raw, 256U);
                break;
            case MTK_A80211_HARDWARE_VERSION:
                strlcpy(reinterpret_cast<char *>(out->raw),
                        (mtk_connsys_adie_id() == MTK_CONNSYS_ADIE_MT6635)
                            ? "MT6789/MT6635"
                            : "MT6789/MT6631",
                        256U);
                rc = copy_out(rq, out->raw, 256U);
                break;
            case MTK_A80211_COUNTRY_CODE: {
                char cc[3];
                best_country_code(cc);
                rc = answer_bytes(rq, cc, 3U);
                break;
            }
            case MTK_A80211_SUPPORTED_CHANNELS:
            case MTK_A80211_HW_SUPPORTED_CHANNELS: {
                out->chans.version = 1U;
                const uint32_t cnt =
                    static_cast<uint32_t>(sizeof(kMtkWifiChannels) / sizeof(kMtkWifiChannels[0]));
                for (uint32_t i = 0U; i < cnt; ++i) {
                    mtk_a80211_fill_channel(&out->chans.list[i], kMtkWifiChannels[i]);
                }
                out->chans.count = cnt;
                rc = copy_out(rq, &out->chans, sizeof(out->chans));
                break;
            }
            case MTK_A80211_SCAN_RESULT: {
                bool got = false;
                MtkWifiBssEntry entry{};
                if (gBssCache && gBssLock) {
                    IOLockLock(gBssLock);
                    while (gScanCursor < MTK_WIFI_BSS_CACHE_MAX) {
                        const MtkWifiBssEntry &e = gBssCache->entries[gScanCursor++];
                        if (e.valid) {
                            entry = e;
                            got = true;
                            break;
                        }
                    }
                    if (!got) gScanCursor = 0U;
                    IOLockUnlock(gBssLock);
                }
                if (!got) {
                    rc = EIO; /* End of scan results */
                } else {
                    fill_scan_result_from_bss(out->scan, entry, rq.req_len);
                    rc = copy_out(rq, &out->scan, sizeof(out->scan));
                }
                break;
            }
            case MTK_A80211_CURRENT_NETWORK: {
                if (sta < kStaAssoc || !gBssCache || !gBssLock) {
                    rc = ENOENT;
                } else {
                    bool got = false;
                    MtkWifiBssEntry entry{};
                    IOLockLock(gBssLock);
                    for (uint32_t i = 0U; i < MTK_WIFI_BSS_CACHE_MAX; ++i) {
                        if (gBssCache->entries[i].valid &&
                            memcmp(gBssCache->entries[i].bssid, gStaBssid, 6U) == 0) {
                            entry = gBssCache->entries[i];
                            got = true;
                            break;
                        }
                    }
                    IOLockUnlock(gBssLock);
                    if (!got) {
                        rc = ENOENT;
                    } else {
                        fill_scan_result_from_bss(out->scan, entry, rq.req_len);
                        out->scan.rssi = gStaRssi;
                        rc = copy_out(rq, &out->scan, sizeof(out->scan));
                    }
                }
                break;
            }
            case MTK_A80211_CHANNELS_INFO: {
                const uint32_t hdr[4] = { 1U, 0U, 0U, 0U };
                rc = copy_out(rq, hdr, sizeof(hdr));
                break;
            }
            case MTK_A80211_DEVICE_TYPE_DHCP:
                if (rq.req_len == 0U || rq.req_data == 0ULL) { rq.req_val = 0; rc = 0; }
                else { const uint32_t allow = 0U; rc = copy_out(rq, &allow, sizeof(allow)); }
                break;
            case MTK_A80211_CONNECTION_ID: {
                const uint32_t id = (sta == kStaUp) ? gConnectionId : 0U;
                if (rq.req_len == 0U || rq.req_data == 0ULL) {
                    rq.req_val = static_cast<int32_t>(id);
                    rc = 0;
                } else {
                    rc = copy_out(rq, &id, sizeof(id));
                }
                break;
            }
            default:
                rc = EOPNOTSUPP;
                break;
        }
    }

    wifi_diag("a80211 %s type=%d len=%u -> %d", is_set ? "SET" : "GET",
              rq.req_type, rq.req_len, rc);
    IOFreeData(out, sizeof(OutBuf));
    return rc;
}

/* =========================================================================
 * BSD en0 TX Cut-Through Path & ioctl
 * ========================================================================= */
errno_t mtk_wifi_if_output(ifnet_t ifp, mbuf_t m) {
    if (!m) return EINVAL;
    const size_t len = mbuf_pkthdr_len(m);
    if (__atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) != kStaUp ||
        !gHw || len < 14U || len > static_cast<size_t>(MTK_WIFI_MSDU_BUF_SIZE - 64U)) {
        mbuf_freem(m);
        native_mtk_wifi_stats[5] = native_mtk_wifi_stats[5] + 1;
        if (ifp) ifnet_stat_increment_out(ifp, 0, 0, 1);
        return ENETDOWN;
    }

    if (ifp) bpf_tap_out(ifp, DLT_EN10MB, m, nullptr, 0);

    const int tok_id = locked_token_alloc();
    if (tok_id < 0) {
        mbuf_freem(m);
        native_mtk_wifi_stats[5] = native_mtk_wifi_stats[5] + 1;
        if (ifp) ifnet_stat_increment_out(ifp, 0, 0, 1);
        return ENOBUFS;
    }

    uint8_t eth[MTK_WIFI_MSDU_BUF_SIZE - 64U];
    if (mbuf_copydata(m, 0, len, eth) != 0) {
        locked_token_free(static_cast<uint16_t>(tok_id));
        mbuf_freem(m);
        native_mtk_wifi_stats[5] = native_mtk_wifi_stats[5] + 1;
        return EINVAL;
    }
    mbuf_freem(m);

    const uint8_t wlan_idx = (eth[0] & 0x01U) ? kMtkStaBmcWlanIdx : kMtkStaApWlanIdx;
    if (mtk_wifi_tx_build_eth_cut_through(gHw, static_cast<uint16_t>(tok_id),
                                          wlan_idx, 0U, gStaWpa2, eth, len) != 0) {
        locked_token_free(static_cast<uint16_t>(tok_id));
        native_mtk_wifi_stats[5] = native_mtk_wifi_stats[5] + 1;
        return EINVAL;
    }

    IOLockLock(gTxLock);
    const int rc = mtk_wifi_tx_ring_submit_cut_through(gHw, MTK_TXQ_DATA0,
                                                       static_cast<uint16_t>(tok_id));
    IOLockUnlock(gTxLock);
    if (rc != 0) {
        locked_token_free(static_cast<uint16_t>(tok_id));
        native_mtk_wifi_stats[5] = native_mtk_wifi_stats[5] + 1;
        if (ifp) ifnet_stat_increment_out(ifp, 0, 0, 1);
        return ENOBUFS;
    }

    native_mtk_wifi_stats[4] = native_mtk_wifi_stats[4] + 1;
    if (ifp) ifnet_stat_increment_out(ifp, 1, static_cast<uint32_t>(len), 0);
    return 0;
}

void mtk_wifi_if_event(ifnet_t, const struct kev_msg *) {}

errno_t mtk_wifi_if_ioctl(ifnet_t ifp, unsigned long cmd, void *data) {
    switch (cmd) {
        case MTK_SIOCGA80211:
        case MTK_SIOCSA80211: {
            if (!data) return EINVAL;
            auto *rq = static_cast<MtkApple80211Req *>(data);
            if (ifp != kMtkWifiKernelRequest) rq->req_kernel = 0U;
            return handle_apple80211(cmd == MTK_SIOCSA80211, *rq);
        }
        case SIOCGIFMEDIA: {
            if (!data) return EINVAL;
            auto *m = static_cast<struct ifmediareq *>(data);
            const bool up = (__atomic_load_n(&gStaState, __ATOMIC_ACQUIRE) == kStaUp);
            m->ifm_current = IFM_IEEE80211 | IFM_AUTO;
            m->ifm_mask = 0;
            m->ifm_status = IFM_AVALID | (up ? IFM_ACTIVE : 0);
            m->ifm_active = IFM_IEEE80211 | IFM_AUTO;
            m->ifm_count = 1;
            return 0;
        }
        case SIOCSIFFLAGS:
        case SIOCSIFMTU:
        case SIOCADDMULTI:
        case SIOCDELMULTI:
        case SIOCSIFADDR:
        case SIOCSIFMEDIA:
            return 0;
        default:
            return EOPNOTSUPP;
    }
}

int mtk_wifi_kernel_request(unsigned long cmd, void *req, void *buf, uint32_t cap) {
    if (cmd != MTK_SIOCGA80211 && cmd != MTK_SIOCSA80211) return EOPNOTSUPP;
    MtkApple80211Req rq{};
    memcpy(&rq, req, sizeof(rq));
    rq.req_kernel = 1U;
    rq.req_data = reinterpret_cast<uint64_t>(buf);
    if (rq.req_len > cap) rq.req_len = cap;
    if (rq.req_len == 0U) rq.req_data = 0ULL;
    const int rc = mtk_wifi_if_ioctl(kMtkWifiKernelRequest, cmd, &rq);
    auto *out_req = static_cast<MtkApple80211Req *>(req);
    out_req->req_val = rq.req_val;
    out_req->req_len = rq.req_len;
    return rc;
}

}  // namespace

/* =========================================================================
 * Non-Colliding IOKit Wi-Fi Classes for iPadOS 21H461
 * ========================================================================= */
class NativeMtkWifiUserClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeMtkWifiUserClient)

    bool administrator = false;

public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE {
        if (!IOUserClient::initWithTask(owningTask, securityID, type)) return false;
        administrator =
            (clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) == kIOReturnSuccess);
        return true;
    }

    IOReturn clientClose() APPLE_KEXT_OVERRIDE {
        terminate();
        return kIOReturnSuccess;
    }

    static IOReturn answerByte(IOExternalMethodArguments *args, uint8_t value) {
        if (!args || !args->structureOutput || args->structureOutputSize < 1U) {
            return kIOReturnBadArgument;
        }
        *static_cast<uint8_t *>(args->structureOutput) = value;
        args->structureOutputSize = 1U;
        return kIOReturnSuccess;
    }

    IOReturn handleRpc(IOExternalMethodArguments *args) {
        if (!args) return kIOReturnBadArgument;
        uint8_t *input = static_cast<uint8_t *>(IOMallocData(MTK_A80211_UC_INPUT_SIZE));
        if (!input) return kIOReturnNoMemory;

        bool have = false;
        if (IOMemoryDescriptor *in = args->structureInputDescriptor) {
            if (in->getLength() == MTK_A80211_UC_INPUT_SIZE &&
                in->prepare() == kIOReturnSuccess) {
                have = (in->readBytes(0, input, MTK_A80211_UC_INPUT_SIZE) ==
                        MTK_A80211_UC_INPUT_SIZE);
                in->complete();
            }
        } else if (args->structureInput &&
                   args->structureInputSize == MTK_A80211_UC_INPUT_SIZE) {
            memcpy(input, args->structureInput, MTK_A80211_UC_INPUT_SIZE);
            have = true;
        }

        IOReturn result = kIOReturnBadArgument;
        if (have) {
            uint32_t code = 0U, sent = 0U, length = 0U;
            memcpy(&code, input, 4U);
            memcpy(&sent, input + 4U, 4U);
            memcpy(&length, input + MTK_A80211_UC_REQ_OFF + 24U, 4U);
            const bool is_set = (code == MTK_SIOCSA80211);
            const uint32_t room = args->structureOutputDescriptor
                                      ? args->structureOutputDescriptorSize
                                      : args->structureOutputSize;
            if (length == 0U) {
                if (is_set) length = sent;
                else if (sent != 0U) length = (sent < room) ? sent : room;
                else if (room > 4U) {
                    length = (room < MTK_A80211_UC_DATA_MAX)
                                 ? room
                                 : static_cast<uint32_t>(MTK_A80211_UC_DATA_MAX);
                }
                memcpy(input + MTK_A80211_UC_REQ_OFF + 24U, &length, 4U);
            }

            if ((is_set || code == MTK_SIOCGA80211) &&
                length <= MTK_A80211_UC_DATA_MAX && sent <= MTK_A80211_UC_DATA_MAX) {
                if (is_set && !administrator) {
                    result = kIOReturnNotPrivileged;
                } else {
                    if (sent < length) {
                        memset(input + MTK_A80211_UC_DATA_OFF + sent, 0, length - sent);
                    }
                    result = static_cast<IOReturn>(mtk_wifi_kernel_request(
                        code, input + MTK_A80211_UC_REQ_OFF,
                        input + MTK_A80211_UC_DATA_OFF, length));
                    if (result == 0 && !is_set) {
                        uint32_t value = 0U;
                        memcpy(&value, input + MTK_A80211_UC_REQ_OFF + 20U, 4U);
                        memcpy(&length, input + MTK_A80211_UC_REQ_OFF + 24U, 4U);
                        if (length > MTK_A80211_UC_DATA_MAX) length = MTK_A80211_UC_DATA_MAX;
                        const void *from =
                            (length != 0U)
                                ? static_cast<const void *>(input + MTK_A80211_UC_DATA_OFF)
                                : static_cast<const void *>(&value);
                        const uint32_t bytes = (length != 0U) ? length : 4U;
                        if (IOMemoryDescriptor *out = args->structureOutputDescriptor) {
                            const uint32_t n =
                                (bytes < args->structureOutputDescriptorSize)
                                    ? bytes
                                    : args->structureOutputDescriptorSize;
                            if (out->prepare() != kIOReturnSuccess) {
                                result = kIOReturnVMError;
                            } else {
                                if (out->writeBytes(0, from, n) != n) result = kIOReturnVMError;
                                else args->structureOutputDescriptorSize = n;
                                out->complete();
                            }
                        } else if (args->structureOutput) {
                            const uint32_t n = (bytes < args->structureOutputSize)
                                                   ? bytes
                                                   : args->structureOutputSize;
                            memcpy(args->structureOutput, from, n);
                            args->structureOutputSize = n;
                        }
                    }
                }
            }
        }

        IOFreeData(input, MTK_A80211_UC_INPUT_SIZE);
        return result;
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *, OSObject *,
                            void *) APPLE_KEXT_OVERRIDE {
        switch (selector) {
            case 0U: return handleRpc(args);
            case 1U: return answerByte(args, 1U);
            case 5U: return answerByte(args, 0U);
            case 7U: return answerByte(args, 0U);
            default: return kIOReturnUnsupported;
        }
    }
};
OSDefineMetaClassAndStructors(NativeMtkWifiUserClient, IOUserClient)

class IO80211Controller : public IOService {
    OSDeclareDefaultStructors(IO80211Controller)
};
OSDefineMetaClassAndStructors(IO80211Controller, IOService)

class IO80211Interface : public IOService {
    OSDeclareDefaultStructors(IO80211Interface)

public:
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *, IOUserClient **handler) APPLE_KEXT_OVERRIDE {
        if (!handler) return kIOReturnBadArgument;
        auto *client = OSTypeAlloc(NativeMtkWifiUserClient);
        if (!client || !client->initWithTask(owningTask, securityID, type)) {
            OSSafeReleaseNULL(client);
            return kIOReturnNoMemory;
        }
        if (!client->attach(this)) { client->release(); return kIOReturnError; }
        if (!client->start(this)) { client->detach(this); client->release(); return kIOReturnError; }
        *handler = client;
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(IO80211Interface, IOService)

namespace {

IOService *publish_service(IOService *svc, IOService *provider, const char *name) {
    if (!svc || !provider || !svc->attach(provider)) {
        OSSafeReleaseNULL(svc);
        return nullptr;
    }
    svc->setName(name);
    if (!svc->start(provider)) {
        svc->detach(provider);
        svc->release();
        return nullptr;
    }
    svc->registerService();
    return svc;
}

bool attach_bsd_en0_and_registry(const uint8_t mac[6]) {
    if (gIf) return true;
    struct ifnet_init_eparams p;
    memset(&p, 0, sizeof(p));
    p.ver = IFNET_INIT_CURRENT_VERSION;
    p.len = sizeof(p);
    p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
    p.name = "en";
    p.unit = 0;
    p.family = IFNET_FAMILY_ETHERNET;
    p.subfamily = IFNET_SUBFAMILY_WIFI;
    p.type = IFT_ETHER;
    p.output = mtk_wifi_if_output;
    p.demux = ether_demux;
    p.add_proto = ether_add_proto;
    p.del_proto = ether_del_proto;
    p.check_multi = ether_check_multi;
    p.framer = ether_frameout;
    p.ioctl = mtk_wifi_if_ioctl;
    p.event = mtk_wifi_if_event;
    static const uint8_t kBcast[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
    p.broadcast_addr = kBcast;
    p.broadcast_len = 6U;

    ifnet_t ifp = nullptr;
    errno_t err = ifnet_allocate_extended(&p, &ifp);
    if (err != 0 || !ifp) return false;

    ifnet_set_mtu(ifp, 1500U);
    ifnet_set_flags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xFFFFU);
    ifnet_set_baudrate(ifp, 54000000ULL);
    ifnet_set_hdrlen(ifp, 14U);
    ifnet_set_addrlen(ifp, 6U);
    ifnet_set_eflags(ifp, IFEF_ENQUEUE_MULTI, IFEF_ENQUEUE_MULTI);
    err = ifnet_attach(ifp, nullptr);
    if (err != 0) { ifnet_release(ifp); return false; }

    ifnet_set_lladdr(ifp, mac, 6U);
    (void)bpf_attach(ifp, DLT_EN10MB, 14U, nullptr, nullptr);
    ifnet_set_flags(ifp, IFF_UP, IFF_UP);
    gIf = ifp;

    IOService *platform = IOService::getPlatform();
    auto *controller = OSTypeAlloc(IO80211Controller);
    auto *iface = OSTypeAlloc(IO80211Interface);
    if (!platform || !controller || !iface || !controller->init() || !iface->init()) {
        OSSafeReleaseNULL(controller);
        OSSafeReleaseNULL(iface);
        return true;
    }

    if (OSData *macData = OSData::withBytes(mac, 6U)) {
        controller->setProperty("IOMACAddress", macData);
        macData->release();
    }
    controller->setProperty("IOBuiltin", true);
    controller = static_cast<IO80211Controller *>(
        publish_service(controller, platform, "MtkWifiController"));
    if (!controller) { iface->release(); return true; }

    iface->setProperty("IOInterfaceName", "en0");
    iface->setProperty("BSD Name", "en0");
    iface->setProperty("IOInterfaceNamePrefix", "en");
    if (OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(IFT_ETHER), 32U)) {
        iface->setProperty("IOInterfaceType", n);
        n->release();
    }
    if (OSNumber *n = OSNumber::withNumber(0ULL, 32U)) {
        iface->setProperty("IOInterfaceUnit", n);
        n->release();
    }
    iface->setProperty("IOBuiltin", true);
    iface->setProperty("IOPrimaryInterface", true);
    iface->setProperty("IO80211InterfaceRole", "Infrastructure");
    iface->setProperty("NativeSandboxGrantProcess",
                       "wifid,airportd,configd,networkd,locationd,Preferences");
    if (publish_service(iface, controller, "MtkWLAN") != nullptr) iface->release();
    controller->release();
    return true;
}

// Wait until VFS mounts and NGPUADD2 (native_gpu_addon_install) or DT/loose
// staging makes CONNSYS + Wi-Fi firmware available, avoiding bsd_autoconf()
// racing ahead of vfs_mountroot() / Data APFS mount.
bool wait_for_connsys_firmware_ready(uint32_t *waited_ms_out, bool *bundle_out) {
    static constexpr uint32_t kFwWaitTimeoutMs = 60000U;
    static constexpr uint32_t kFwWaitPollMs = 250U;
    static const char *const kProbeFiles[2] = {
        "WIFI_RAM_CODE_soc2_2_1d_1.bin",
        "WIFI_RAM_CODE_soc2_2_1e_1.bin",
    };

    for (uint32_t waited = 0U; waited <= kFwWaitTimeoutMs; waited += kFwWaitPollMs) {
        if (__atomic_load_n(&gWorkerStop, __ATOMIC_ACQUIRE)) {
            if (waited_ms_out) *waited_ms_out = waited;
            if (bundle_out) *bundle_out = false;
            return false;
        }
        if (mtk_connsys_has_fw_bundle()) {
            if (waited_ms_out) *waited_ms_out = waited;
            if (bundle_out) *bundle_out = true;
            return true;
        }
        for (const char *fname : kProbeFiles) {
            uint8_t *probe_buf = nullptr;
            uint32_t probe_len = 0U;
            if (mtk_connsys_read_firmware_file(fname, &probe_buf, &probe_len) == 0 && probe_buf) {
                mtk_connsys_free_firmware_file(probe_buf, probe_len);
                if (waited_ms_out) *waited_ms_out = waited;
                if (bundle_out) *bundle_out = mtk_connsys_has_fw_bundle();
                return true;
            }
        }
        if (waited >= kFwWaitTimeoutMs) break;
        IOSleep(kFwWaitPollMs);
    }
    if (waited_ms_out) *waited_ms_out = kFwWaitTimeoutMs;
    if (bundle_out) *bundle_out = false;
    return false;
}

void wifi_runtime_worker(void *, wait_result_t) {
    native_mtk_wifi_stats[0] = 3;

    uint32_t waited_ms = 0U;
    bool used_bundle = false;
    if (!wait_for_connsys_firmware_ready(&waited_ms, &used_bundle)) {
        native_mtk_wifi_stats[8] = -ENOENT;
        wifi_log("CONNSYS/Wi-Fi firmware not staged within %u ms; skipping Wi-Fi boot", waited_ms);
        thread_terminate(current_thread());
        return;
    }
    if (waited_ms > 0U || gDiag) {
        wifi_log("CONNSYS firmware ready after %u ms (bundle=%u)",
                 waited_ms, used_bundle ? 1U : 0U);
    }

    int rc = mtk_connsys_subsys_on(MTK_CONNSYS_SUBSYS_WIFI);
    if (rc != 0) {
        native_mtk_wifi_stats[8] = rc;
        wifi_log("mtk_connsys_subsys_on(WIFI) failed (%d)", rc);
        thread_terminate(current_thread());
        return;
    }

    uint8_t *csr_virt = nullptr;
    uint8_t *pool_virt = nullptr;
    uint32_t pool_sz = 0U;
    const uint64_t pool_phys = mtk_connsys_wifi_emi_phys(&pool_sz);
    if (!map_mmio_region(MTK_WF_AXI_PHYS, MTK_WF_AXI_SIZE, kIOMapInhibitCache,
                         &gCsrDesc, &gCsrMap, &csr_virt) ||
        !map_mmio_region(pool_phys, pool_sz, kIOMapWriteCombineCache,
                         &gPoolDesc, &gPoolMap, &pool_virt)) {
        native_mtk_wifi_stats[8] = -ENOMEM;
        (void)mtk_connsys_subsys_off(MTK_CONNSYS_SUBSYS_WIFI);
        thread_terminate(current_thread());
        return;
    }
    native_mtk_wifi_stats[0] = 4;

    gHw = static_cast<MtkWifiHw *>(IOMallocData(sizeof(MtkWifiHw)));
    gBssCache = static_cast<MtkWifiBssCache *>(IOMallocData(sizeof(MtkWifiBssCache)));
    if (!gHw || !gBssCache) {
        native_mtk_wifi_stats[8] = -ENOMEM;
        (void)mtk_connsys_subsys_off(MTK_CONNSYS_SUBSYS_WIFI);
        thread_terminate(current_thread());
        return;
    }
    memset(gHw, 0, sizeof(MtkWifiHw));
    memset(gBssCache, 0, sizeof(MtkWifiBssCache));
    gHw->csr = csr_virt;
    gHw->delay_us = wifi_delay_us;

    rc = mtk_wifi_hw_init_pool(gHw, pool_virt, pool_phys, pool_sz);
    if (rc != 0) {
        native_mtk_wifi_stats[8] = rc;
        (void)mtk_connsys_subsys_off(MTK_CONNSYS_SUBSYS_WIFI);
        thread_terminate(current_thread());
        return;
    }
    native_mtk_wifi_stats[9] = static_cast<int32_t>(gHw->pool.offset / 1024U);

    rc = mtk_wifi_lp_own_get(gHw, 2000U);
    if (rc == 0) rc = mtk_wifi_pdma_init(gHw, false);
    if (rc != 0) {
        native_mtk_wifi_stats[8] = rc;
        (void)mtk_connsys_subsys_off(MTK_CONNSYS_SUBSYS_WIFI);
        thread_terminate(current_thread());
        return;
    }
    native_mtk_wifi_stats[0] = 5;

    rc = download_wifi_ram_fw(gHw);
    native_mtk_wifi_stats[1] = rc;
    if (rc != 0) {
        native_mtk_wifi_stats[8] = rc;
        (void)mtk_connsys_subsys_off(MTK_CONNSYS_SUBSYS_WIFI);
        thread_terminate(current_thread());
        return;
    }
    native_mtk_wifi_stats[0] = 6;

    rc = mcu_boot_init();
    if (rc != 0) {
        native_mtk_wifi_stats[8] = rc;
        (void)mtk_connsys_subsys_off(MTK_CONNSYS_SUBSYS_WIFI);
        thread_terminate(current_thread());
        return;
    }
    __atomic_store_n(&gFwReady, true, __ATOMIC_RELEASE);
    native_mtk_wifi_stats[0] = 8;

    if (attach_bsd_en0_and_registry(gMac)) {
        native_mtk_wifi_stats[7] = 1;
        wifi_log("en0 attached (SPI %u, EMI %d/%u KiB)",
                 MTK_WF_GIC_SPI, native_mtk_wifi_stats[9], pool_sz / 1024U);
    }

    // Adaptive RX0/RX1 & STA event pump (1 ms active, 10 ms idle)
    while (!__atomic_load_n(&gWorkerStop, __ATOMIC_ACQUIRE)) {
        const uint32_t work = poll_wpdma_interrupts();
        if (__atomic_exchange_n(&gDisconnectReq, false, __ATOMIC_ACQ_REL)) {
            teardown_station_link(false, 0U);
        }
        if (__atomic_load_n(&gJoinReqPending, __ATOMIC_ACQUIRE)) {
            execute_pending_join();
        }
        const uint32_t st = __atomic_load_n(&gStaState, __ATOMIC_ACQUIRE);
        const bool busy = (work != 0U) || __atomic_load_n(&gScanActive, __ATOMIC_ACQUIRE) ||
                          (st >= kStaScanning);
        IOSleep(busy ? 1U : 10U);
    }
}

}  // namespace

extern "C" void native_mtk_wifi_probe_entry(void) {
    uint32_t enabled = 1U;
    PE_parse_boot_argn("mtk-wifi", &enabled, sizeof(enabled));
    if (enabled == 0U) {
        native_mtk_wifi_stats[0] = 1;
        return;
    }
    uint32_t diag = 0U;
    PE_parse_boot_argn("mtk-wifi-diag", &diag, sizeof(diag));
    gDiag = (diag != 0U);

    if (!mtk_connsys_range_disjoint_from_ram(MTK_WIFI_EMI_POOL_PHYS, MTK_WIFI_EMI_POOL_SIZE,
                                             gPhysBase, gPhysSize) ||
        !mtk_connsys_available()) {
        native_mtk_wifi_stats[0] = 2;
        wifi_log("MT6789 CONNSYS/Wi-Fi EMI unavailable (QEMU/non-MT6789); skipping probe");
        return;
    }

    if (!gLckGrp) gLckGrp = lck_grp_alloc_init("mtk-wifi", LCK_GRP_ATTR_NULL);
    if (!gMcuMtx && gLckGrp) gMcuMtx = lck_mtx_alloc_init(gLckGrp, LCK_ATTR_NULL);
    if (!gTxLock) gTxLock = IOLockAlloc();
    if (!gTokenLock) gTokenLock = IOLockAlloc();
    if (!gBssLock) gBssLock = IOLockAlloc();

    if (__atomic_exchange_n(&gWorkerStarted, 1U, __ATOMIC_ACQ_REL) != 0U) return;

    thread_t worker = nullptr;
    if (kernel_thread_start(wifi_runtime_worker, nullptr, &worker) == KERN_SUCCESS && worker) {
        thread_deallocate(worker);
    } else {
        native_mtk_wifi_stats[8] = -ENOMEM;
    }
}
