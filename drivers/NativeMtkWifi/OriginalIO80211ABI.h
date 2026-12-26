/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * iPadOS 17.7.11 (21H461, arm64) Apple80211 Wire ABI & Networking Audit Notes.
 *
 * Verified empirically against ipsw_cache/ipsw/21H461/kernelcache.decompressed
 * and Stage 7+/8 mach.development.bcm2837.unstripped.noctf:
 *
 *   1. com.apple.iokit.IO80211Family does NOT exist in 21H461 (iPad7,1).
 *      No kext in 21H461 defines OSMetaClass "IO80211Controller" or
 *      "IO80211Interface", so defining both as subclasses of IOService in
 *      NativeMtkWifi has ZERO metaclass collisions.
 *   2. com.apple.iokit.IONetworkingFamily IS already prelinked in CPDAY11
 *      Stage 7+/8 kernels (board.toml extra_roots), defining IONetworkStack,
 *      IONetworkStackUserClient, IONetworkInterface, IOEthernetController, and
 *      IOEthernetInterface. NativeMtkWifi MUST NOT redefine any of those.
 *   3. All 40 XNU BSD networking KPI symbols (ifnet_allocate_extended,
 *      ifnet_attach, ifnet_input, bpf_attach, bpf_tap_{in,out}, ether_*,
 *      kev_post_msg, mbuf_*, copyin/copyout) are exported directly by XNU.
 *   4. Userspace daemons (wifid, configd, CoreWiFi, networkd) discover the
 *      Wi-Fi interface via IORegistry (IO80211Controller -> IO80211Interface
 *      carrying IOInterfaceName="en0", BSD Name="en0", IOBuiltin=true,
 *      IOPrimaryInterface=true, IO80211InterfaceRole="Infrastructure"), issue
 *      SIOCGA80211/SIOCSA80211 requests via NativeMtkWifiUserClient (selector 0)
 *      or BSD socket ioctl on en0, and consume KEV_VENDOR_APPLE / class 6 /
 *      subclass 1 kernel events.
 */
#ifndef ORIGINAL_IO80211_ABI_H
#define ORIGINAL_IO80211_ABI_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
#define MTK_A80211_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define MTK_A80211_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* BSD Apple80211 ioctl command numbers */
#define MTK_SIOCSA80211                 0x802869C8UL /* _IOW('i', 200, MtkApple80211Req) */
#define MTK_SIOCGA80211                 0xC02869C9UL /* _IOWR('i', 201, MtkApple80211Req) */

/* Apple80211 kernel event (kev_msg) class/subclass/codes */
#define MTK_KEV_IEEE80211_CLASS         6U
#define MTK_KEV_IEEE80211_SUBCLASS      1U
#define MTK_A80211_EV_POWER_CHANGED     1U
#define MTK_A80211_EV_SSID_CHANGED      2U
#define MTK_A80211_EV_BSSID_CHANGED     3U
#define MTK_A80211_EV_LINK_CHANGED      4U
#define MTK_A80211_EV_ASSOC_DONE        9U
#define MTK_A80211_EV_SCAN_DONE         10U

/* Apple80211 request type IDs */
enum {
    MTK_A80211_SSID                  = 1,
    MTK_A80211_AUTH_TYPE             = 2,
    MTK_A80211_CIPHER_KEY            = 3,
    MTK_A80211_CHANNEL               = 4,
    MTK_A80211_POWER_SAVE            = 5,
    MTK_A80211_TX_POWER              = 7,
    MTK_A80211_RATE                  = 8,
    MTK_A80211_BSSID                 = 9,
    MTK_A80211_SCAN_REQ              = 10,
    MTK_A80211_SCAN_RESULT           = 11,
    MTK_A80211_CARD_CAPS             = 12,
    MTK_A80211_STATE                 = 13,
    MTK_A80211_PHY_MODE              = 14,
    MTK_A80211_OP_MODE               = 15,
    MTK_A80211_RSSI                  = 16,
    MTK_A80211_NOISE                 = 17,
    MTK_A80211_POWER                 = 19,
    MTK_A80211_ASSOCIATE             = 20,
    MTK_A80211_ASSOCIATE_RESULT      = 21,
    MTK_A80211_DISASSOCIATE          = 22,
    MTK_A80211_SUPPORTED_CHANNELS    = 27,
    MTK_A80211_LOCALE                = 28,
    MTK_A80211_DEAUTH                = 29,
    MTK_A80211_DRIVER_VERSION        = 43,
    MTK_A80211_HARDWARE_VERSION      = 44,
    MTK_A80211_COUNTRY_CODE          = 51,
    MTK_A80211_MCS                   = 57,
    MTK_A80211_SCAN_REQ_MULTIPLE     = 86,
    MTK_A80211_SCAN_CACHE_CLEAR      = 90,
    MTK_A80211_CURRENT_NETWORK       = 103,
    MTK_A80211_CHANNELS_INFO         = 207,
    MTK_A80211_HW_SUPPORTED_CHANNELS = 254,
    MTK_A80211_ABORT_SCAN            = 382,
    MTK_A80211_VIRTUAL_IF_STATE      = 503,
    MTK_A80211_DEVICE_TYPE_DHCP      = 552,
    MTK_A80211_PROTO_CLEANUP_DONE    = 560,
    MTK_A80211_CONNECTION_ID         = 563,
};

/* Apple80211 channel flags */
#define MTK_A80211_C_FLAG_10MHZ         0x0001U
#define MTK_A80211_C_FLAG_20MHZ         0x0002U
#define MTK_A80211_C_FLAG_40MHZ         0x0004U
#define MTK_A80211_C_FLAG_2GHZ          0x0008U
#define MTK_A80211_C_FLAG_5GHZ          0x0010U
#define MTK_A80211_C_FLAG_ACTIVE        0x0040U
#define MTK_A80211_C_FLAG_80MHZ         0x0400U

/* Apple80211 PHY mode bitmask (11a | 11b | 11g | 11n | 11ac) */
#define MTK_A80211_PHY_11A              (1U << 0)
#define MTK_A80211_PHY_11B              (1U << 1)
#define MTK_A80211_PHY_11G              (1U << 2)
#define MTK_A80211_PHY_11N              (1U << 3)
#define MTK_A80211_PHY_11AC             (1U << 4)
#define MTK_A80211_SUPPORTED_MODES      (MTK_A80211_PHY_11A | MTK_A80211_PHY_11B | \
                                         MTK_A80211_PHY_11G | MTK_A80211_PHY_11N | \
                                         MTK_A80211_PHY_11AC)

/* Apple80211 user client RPC wire framing (IOServiceOpen type 0, selector 0) */
#define MTK_A80211_UC_INPUT_SIZE        0x3C30U
#define MTK_A80211_UC_DATA_OFF          0x0008U
#define MTK_A80211_UC_DATA_MAX          0x3C00U
#define MTK_A80211_UC_REQ_OFF           0x3C08U

typedef struct {
    char     req_if_name[16];
    int32_t  req_type;
    int32_t  req_val;
    uint32_t req_len;
    uint32_t req_kernel; /* nonzero when req_data is a kernel pointer (IOUC path) */
    uint64_t req_data;
} MtkApple80211Req;

typedef struct {
    uint32_t version;
    uint32_t channel;
    uint32_t flags;
} MtkApple80211Channel;

typedef struct {
    uint32_t             version;
    uint32_t             count;
    MtkApple80211Channel list[401];
    uint32_t             unused;
} MtkApple80211ChannelsList;

typedef struct {
    uint8_t  down;
    uint8_t  unused0[3];
    int32_t  rssi;
    uint16_t snr;
    uint16_t noise;
    uint8_t  unused1[4];
    uint8_t  involuntary;
    uint8_t  unused2[3];
    uint32_t reason;
    uint32_t subreason;
    uint8_t  unused3[4];
} MtkApple80211LinkEvent;

typedef struct {
    uint32_t reserved[6];
    uint32_t reason; /* 2 = LINK_DOWN, 3 = LINK_UP_JOIN */
} MtkApple80211BssidEvent;

typedef struct {
    uint32_t ssid_length;
    uint8_t  ssid[32];
    uint8_t  bssid[6];
    uint8_t  unused[2];
    uint32_t key_version;
    uint32_t key_length;
    uint32_t key_cipher;
    uint16_t key_flags;
    uint16_t key_index;
    uint8_t  key[64];
} MtkApple80211AssocParams;

typedef struct {
    uint32_t                 version;
    uint16_t                 mode;
    uint16_t                 auth_lower;
    uint16_t                 auth_upper;
    uint16_t                 unused;
    MtkApple80211AssocParams network;
    uint8_t                  rest[0x250 - 0x88];
} MtkApple80211AssocReqLegacy;

typedef struct {
    uint32_t                 version;
    uint16_t                 mode;
    uint16_t                 unused;
    uint32_t                 auth_lower;
    uint32_t                 auth_upper;
    MtkApple80211AssocParams network;
    uint8_t                  rest[0x290 - 0x8C];
} MtkApple80211AssocReqModern;

#define MTK_A80211_SCAN_RESULT_BYTES    0x8E8U
#define MTK_A80211_SCAN_ELEMENTS_OFF    0x8CU
#define MTK_A80211_SCAN_ELEMENTS_MAX    2048U
#define MTK_A80211_SCAN_TIMESTAMP_OFF   0x8D0U

typedef struct {
    uint32_t             version;
    MtkApple80211Channel ch;
    uint16_t             noise_known;
    int16_t              noise;
    int16_t              snr;
    int16_t              rssi;
    uint16_t             beacon_interval;
    uint16_t             capability;
    uint8_t              bssid[6];
    uint8_t              rate_count;
    uint8_t              unused0;
    uint32_t             rates[15];
    uint8_t              ssid_length;
    uint8_t              ssid[32];
    uint8_t              unused1[3];
    uint32_t             age_ms;
    uint8_t              flags;
    uint8_t              unused2;
    uint16_t             elements_length;
    uint8_t              elements[MTK_A80211_SCAN_ELEMENTS_MAX];
    uint8_t              unused3[68];
    uint64_t             timestamp;
    uint8_t              unused4[16];
} MtkApple80211ScanResult;

MTK_A80211_STATIC_ASSERT(sizeof(MtkApple80211Req) == 40, "MtkApple80211Req must be 40B");
MTK_A80211_STATIC_ASSERT(offsetof(MtkApple80211Req, req_data) == 32, "req_data offset must be 32");
MTK_A80211_STATIC_ASSERT(sizeof(MtkApple80211Channel) == 12, "MtkApple80211Channel must be 12B");
MTK_A80211_STATIC_ASSERT(sizeof(MtkApple80211ChannelsList) == 4824, "ChannelsList must be 4824B");
MTK_A80211_STATIC_ASSERT(sizeof(MtkApple80211LinkEvent) == 32, "LinkEvent must be 32B");
MTK_A80211_STATIC_ASSERT(sizeof(MtkApple80211BssidEvent) == 28, "BssidEvent must be 28B");
MTK_A80211_STATIC_ASSERT(sizeof(MtkApple80211AssocParams) == 0x7C, "AssocParams must be 0x7C");
MTK_A80211_STATIC_ASSERT(sizeof(MtkApple80211AssocReqLegacy) == 592, "AssocReqLegacy must be 592B");
MTK_A80211_STATIC_ASSERT(sizeof(MtkApple80211AssocReqModern) == 656, "AssocReqModern must be 656B");
MTK_A80211_STATIC_ASSERT(sizeof(MtkApple80211ScanResult) == MTK_A80211_SCAN_RESULT_BYTES, "ScanResult must be 0x8E8");
MTK_A80211_STATIC_ASSERT(offsetof(MtkApple80211ScanResult, ssid_length) == 0x60, "ssid_length at 0x60");
MTK_A80211_STATIC_ASSERT(offsetof(MtkApple80211ScanResult, age_ms) == 0x84, "age_ms at 0x84");
MTK_A80211_STATIC_ASSERT(offsetof(MtkApple80211ScanResult, elements) == MTK_A80211_SCAN_ELEMENTS_OFF, "elements at 0x8C");
MTK_A80211_STATIC_ASSERT(offsetof(MtkApple80211ScanResult, timestamp) == MTK_A80211_SCAN_TIMESTAMP_OFF, "timestamp at 0x8D0");

/* Apple80211 Card Capabilities bitmap (bits 22 NAMED_SCAN & 46 SCAN_DONE_EVENT required!) */
#define MTK_A80211_CAPS_BYTES           12U

static inline void mtk_a80211_caps_fill(uint8_t caps[MTK_A80211_CAPS_BYTES]) {
    static const uint8_t kCapBits[] = {
        1U,  /* TKIP */
        2U,  /* AES */
        3U,  /* AES-CCM */
        6U,  /* Power management */
        9U,  /* Short slot */
        10U, /* Short preamble */
        13U, /* WPA1 */
        14U, /* WPA2 */
        17U, /* WME */
        19U, /* Short GI 20MHz */
        22U, /* NAMED_SCAN (prevents -3903 on named scans) */
        46U, /* SCAN_DONE_EVENT (framework waits for kEvScanDone) */
    };
    memset(caps, 0, MTK_A80211_CAPS_BYTES);
    for (size_t i = 0U; i < sizeof(kCapBits); ++i) {
        caps[kCapBits[i] / 8U] |= (uint8_t)(1U << (kCapBits[i] % 8U));
    }
}

static inline void mtk_a80211_stamp_scan_result(MtkApple80211ScanResult *r,
                                                const uint8_t *ies, size_t ie_len,
                                                uint32_t age_ms, uint64_t now_ns,
                                                uint32_t req_bytes) {
    const uint64_t age_ns = (uint64_t)age_ms * 1000000ULL;
    r->age_ms = age_ms;
    r->timestamp = (now_ns > age_ns) ? (now_ns - age_ns) : 0ULL;
    uint32_t room = 0U;
    if (req_bytes > MTK_A80211_SCAN_ELEMENTS_OFF) {
        room = req_bytes - MTK_A80211_SCAN_ELEMENTS_OFF;
        if (room > MTK_A80211_SCAN_ELEMENTS_MAX) room = MTK_A80211_SCAN_ELEMENTS_MAX;
    }
    const size_t n = (ie_len < (size_t)room) ? ie_len : (size_t)room;
    r->elements_length = (uint16_t)n;
    if (n > 0U && ies) memcpy(r->elements, ies, n);
}

/* MT6789 (MT6631/MT6635) 2.4 GHz (ch 1..13) + 5 GHz (UNII-1/2/2e/3) channel list */
static const uint16_t kMtkWifiChannels[] = {
    /* 2.4 GHz */
    1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U,
    /* 5 GHz UNII-1..3 */
    36U, 40U, 44U, 48U, 52U, 56U, 60U, 64U,
    100U, 104U, 108U, 112U, 116U, 120U, 124U, 128U, 132U, 136U, 140U, 144U,
    149U, 153U, 157U, 161U, 165U,
};

static inline void mtk_a80211_fill_channel(MtkApple80211Channel *out, uint16_t ch) {
    out->version = 1U;
    out->channel = ch;
    out->flags = MTK_A80211_C_FLAG_20MHZ | MTK_A80211_C_FLAG_ACTIVE |
                 ((ch <= 14U) ? MTK_A80211_C_FLAG_2GHZ
                              : (MTK_A80211_C_FLAG_5GHZ | MTK_A80211_C_FLAG_40MHZ |
                                 MTK_A80211_C_FLAG_80MHZ));
}

#ifdef __cplusplus
}
#endif

#endif /* ORIGINAL_IO80211_ABI_H */
