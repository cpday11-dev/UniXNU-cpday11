/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Pure-C11 ABI records, service catalog, Wi-Fi RPC wire framing, and
 * human-readable formatters for Coolpad CPDAY11 on-device CLI tool cpday11-ctl.
 *
 * Zero Apple SDK headers; compiles cleanly on both Linux host (ASan/UBSan)
 * and arm64-apple-ios17.7 (-nostdlibinc).
 */
#ifndef CPDAY11_DIAG_CORE_H
#define CPDAY11_DIAG_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
#define CPDIAG_ASSERT(cond, msg) static_assert((cond), msg)
#else
#define CPDIAG_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

/* =========================================================================
 * 1. CPDAY11 IORegistry Service Catalog (all verified NativeMtk* classes)
 * ========================================================================= */
typedef struct Cpday11ServiceSpec {
    const char *class_name;
    const char *subsystem;
} Cpday11ServiceSpec;

static const Cpday11ServiceSpec kCpday11Services[] = {
    { "NativeMtkBattery",          "Battery / FGADC" },
    { "NativeMtkSystem",           "System / LVTS / DVFS / VIBR" },
    { "NativeMtkNvramController",  "NVRAM Controller" },
    { "NativeMtkCharger",          "UPM6922 Charger (I2C5@0x6B)" },
    { "NativeMtkTypec",            "UPM7610 Type-C / USB-PD (I2C5@0x60)" },
    { "NativeMtkDisplay",          "Display Engine (OVL0/RDMA0/DSI0)" },
    { "NativeMtkBacklight",        "Backlight (DISP_PWM0)" },
    { "NativeIlitekTouch",         "Touchscreen (IL79505A I2C0)" },
    { "NativeMtkSensorDevice",     "Sensors (SCP RV55 HID)" },
    { "NativeMtkAudioDevice",      "Speaker Audio (AFE DL1 + AW88394)" },
    { "NativeMtkAudioInputDevice", "Mic / Earpiece Audio (UL1 + DL2)" },
    { "NativeMtkUfs",              "UFS Internal Storage" },
    { "NativeMtkSdCard",           "MicroSD Storage (MSDC1)" },
    { "NativeMtkUsbController",    "USB 2.0 Device (MUSB + T-PHY)" },
    { "IO80211Controller",         "Wi-Fi Controller (MT6631 CONNSYS)" },
    { "IO80211Interface",          "Wi-Fi Interface (MT6631 en0 / UserClient)" },
    { "NativeMtkBluetooth",        "Bluetooth (MT6631 BTIF)" },
    { "NativeMtkMaliService",      "GPU Power / Self-Test (Mali-G57)" },
    { "NativeMtkMaliAccelerator",  "GPU Accelerator (IOAcceleratorES)" },
    { "NativeMtkCameraService",    "Cameras (SC5000CS/OV8856/BF20A6)" },
    { "NativeMtkVcodecService",    "Video Codec & MDP (VDEC/VENC/MDP)" },
    { "NativeMtkModem",            "Cellular Modem (MD1 CCCI/DPMAIF)" },
    { "NativeMtkPlatformMisc",     "Platform Misc (TRNG/AW3641E/GPIO12)" },
};

#define CPDAY11_SERVICE_COUNT (sizeof(kCpday11Services) / sizeof(kCpday11Services[0]))

/* =========================================================================
 * 2. Verified Kernel UserClient Wire ABIs (bit-exact with driver headers)
 * ========================================================================= */
/* NativeMtkMaliUserClient (MtkMaliAbi.h) */
#define CPDIAG_MALI_OPEN_TYPE          UINT32_C(0x4D47)
#define CPDIAG_MALI_SEL_GET_INFO       UINT32_C(0)

typedef struct CpdiagMaliGetInfoReply {
    uint32_t abi_version;
    uint32_t gpu_id;
    uint16_t product_id;
    uint8_t  major;
    uint8_t  minor;
    uint8_t  status;
    uint8_t  as_count;
    uint8_t  js_count;
    uint8_t  assigned_as;
    uint32_t va_bits;
    uint32_t pa_bits;
    uint32_t max_opp_mhz;
    uint32_t cur_opp_mhz;
    uint32_t as_present;
    uint32_t js_present;
    uint32_t mmu_features;
    uint32_t reserved;
    uint64_t shader_present;
    uint64_t l2_present;
    uint64_t tiler_present;
    uint64_t va_start;
    uint64_t va_size;
    uint64_t max_bo_bytes;
} CpdiagMaliGetInfoReply;
CPDIAG_ASSERT(sizeof(CpdiagMaliGetInfoReply) == 96u, "Mali GetInfo ABI mismatch");

/* NativeMtkCameraUserClient (MtkCamAbi.h) */
#define CPDIAG_CAM_OPEN_TYPE           UINT32_C(0x43414D31)
#define CPDIAG_CAM_SEL_GET_INFO        UINT32_C(0)

typedef struct CpdiagCamSlotDesc {
    uint32_t model;
    uint16_t chip_id;
    uint8_t  i2c_addr;
    uint8_t  csi_lanes;
    uint8_t  csi_dt;
    uint8_t  streaming;
    uint16_t max_width;
    uint16_t max_height;
    uint16_t reserved;
} CpdiagCamSlotDesc;

typedef struct CpdiagCamInfoResp {
    uint32_t          abi_version;
    uint32_t          camsys_powered;
    uint32_t          active_slot;
    uint32_t          ring_buf_bytes;
    CpdiagCamSlotDesc slots[3];
} CpdiagCamInfoResp;
CPDIAG_ASSERT(sizeof(CpdiagCamInfoResp) == 64u, "Camera GET_INFO ABI mismatch");

/* NativeMtkVcodecUserClient (MtkVcodecAbi.h) */
#define CPDIAG_VCODEC_OPEN_TYPE        UINT32_C(0x56434F44)
#define CPDIAG_VCODEC_SEL_GET_INFO     UINT32_C(0)

typedef struct CpdiagVcodecInfoResp {
    uint32_t abi_version;
    uint32_t codec_mask;
    uint32_t selftest_mask;
    uint32_t max_width;
    uint32_t max_height;
    uint32_t vdec_powered;
    uint32_t venc_powered;
    uint32_t mdp_ready;
    uint64_t scratch_phys;
    uint32_t scratch_size;
    uint32_t reserved[5];
} CpdiagVcodecInfoResp;
CPDIAG_ASSERT(sizeof(CpdiagVcodecInfoResp) == 64u, "Vcodec GET_INFO ABI mismatch");

/* NativeMtkModemUserClient (MtkModemAbi.h) */
#define CPDIAG_MODEM_OPEN_TYPE         UINT32_C(0)
#define CPDIAG_MODEM_SEL_GET_INFO      UINT32_C(0)

typedef struct CpdiagModemInfoV1 {
    uint32_t magic;
    uint32_t version;
    uint32_t state;
    uint32_t flags;
    uint32_t lk_tag_count;
    uint32_t dpmaif_coda_ver;
    uint32_t hs1_done;
    uint32_t hs2_done;
    uint64_t nc_smem_phys;
    uint32_t nc_smem_size;
    uint32_t c_smem_size;
    uint64_t c_smem_phys;
    uint64_t md_img_phys;
    uint32_t md_img_size;
    uint32_t sim_mask;
    uint64_t boot_status0;
    uint64_t boot_status1;
    uint32_t reserved[2];
} CpdiagModemInfoV1;
CPDIAG_ASSERT(sizeof(CpdiagModemInfoV1) == 96u, "Modem GET_INFO ABI mismatch");

/* NativeMtkWifiUserClient (OriginalIO80211ABI.h) */
#define CPDIAG_WIFI_OPEN_TYPE          UINT32_C(0)
#define CPDIAG_WIFI_SEL_RPC            UINT32_C(0)
#define CPDIAG_WIFI_SEL_READY          UINT32_C(1)
#define CPDIAG_WIFI_UC_INPUT_SIZE      UINT32_C(0x3C30)
#define CPDIAG_WIFI_UC_DATA_OFF        UINT32_C(0x0008)
#define CPDIAG_WIFI_UC_DATA_MAX        UINT32_C(0x3C00)
#define CPDIAG_WIFI_UC_REQ_OFF         UINT32_C(0x3C08)
#define CPDIAG_WIFI_SIOCGA80211        UINT32_C(0xC02869C9)
#define CPDIAG_WIFI_IOC_SCAN_RESULT    INT32_C(11)
#define CPDIAG_WIFI_IOC_STATE          INT32_C(13)
#define CPDIAG_WIFI_IOC_POWER          INT32_C(19)

/* =========================================================================
 * 3. Portable Helpers (No libc header dependency inside this header)
 * ========================================================================= */
static inline void cpdiag_put_le32(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t cpdiag_get_le32(const uint8_t *src) {
    return (uint32_t)src[0] |
           ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static inline int cpdiag_wifi_build_get_rpc(uint8_t *buf, size_t buf_cap,
                                            const char *ifname,
                                            int32_t req_type,
                                            uint32_t out_len) {
    if (!buf || buf_cap < CPDIAG_WIFI_UC_INPUT_SIZE || !ifname) {
        return -1;
    }
    if (out_len > CPDIAG_WIFI_UC_DATA_MAX) {
        return -1;
    }
    for (size_t i = 0u; i < CPDIAG_WIFI_UC_INPUT_SIZE; ++i) {
        buf[i] = 0u;
    }
    cpdiag_put_le32(buf + 0u, CPDIAG_WIFI_SIOCGA80211);
    cpdiag_put_le32(buf + 4u, 0u);  /* sent = 0 for GET */

    uint8_t *req = buf + CPDIAG_WIFI_UC_REQ_OFF;
    for (size_t i = 0u; i < 15u && ifname[i] != '\0'; ++i) {
        req[i] = (uint8_t)ifname[i];
    }
    cpdiag_put_le32(req + 16u, (uint32_t)req_type);  /* req_type */
    cpdiag_put_le32(req + 20u, 0u);                  /* req_val */
    cpdiag_put_le32(req + 24u, out_len);             /* req_len */
    cpdiag_put_le32(req + 28u, 0u);                  /* req_kernel */
    return 0;
}

typedef struct CpdiagBuf {
    char  *data;
    size_t cap;
    size_t len;
} CpdiagBuf;

static inline void cpdiag_buf_init(CpdiagBuf *b, char *storage, size_t cap) {
    b->data = storage;
    b->cap = cap;
    b->len = 0u;
    if (cap > 0u) {
        storage[0] = '\0';
    }
}

static inline void cpdiag_buf_putc(CpdiagBuf *b, char c) {
    if (!b || !b->data || b->cap == 0u) return;
    if (b->len + 1u < b->cap) {
        b->data[b->len++] = c;
        b->data[b->len] = '\0';
    }
}

static inline void cpdiag_buf_puts(CpdiagBuf *b, const char *s) {
    if (!b || !s) return;
    while (*s != '\0') {
        cpdiag_buf_putc(b, *s++);
    }
}

static inline void cpdiag_buf_put_u64(CpdiagBuf *b, uint64_t v) {
    char tmp[24];
    size_t n = 0u;
    if (v == 0u) {
        cpdiag_buf_putc(b, '0');
        return;
    }
    while (v != 0u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) {
        cpdiag_buf_putc(b, tmp[--n]);
    }
}

static inline void cpdiag_buf_put_i64(CpdiagBuf *b, int64_t v) {
    if (v < 0) {
        cpdiag_buf_putc(b, '-');
        const uint64_t mag = (uint64_t)(-(v + 1)) + 1u;
        cpdiag_buf_put_u64(b, mag);
    } else {
        cpdiag_buf_put_u64(b, (uint64_t)v);
    }
}

static inline void cpdiag_buf_put_hex(CpdiagBuf *b, uint64_t v, unsigned min_digits) {
    static const char kHex[] = "0123456789abcdef";
    char tmp[16];
    unsigned n = 0u;
    if (v == 0u) {
        tmp[n++] = '0';
    } else {
        while (v != 0u && n < 16u) {
            tmp[n++] = kHex[v & 0xFu];
            v >>= 4;
        }
    }
    while (n < min_digits && n < 16u) {
        tmp[n++] = '0';
    }
    cpdiag_buf_puts(b, "0x");
    while (n > 0u) {
        cpdiag_buf_putc(b, tmp[--n]);
    }
}

/* =========================================================================
 * 4. Structured Telemetry Formatters (tested directly on host under ASan)
 * ========================================================================= */
static inline void cpdiag_format_mali_info(CpdiagBuf *b, const CpdiagMaliGetInfoReply *r) {
    if (!b || !r) return;
    cpdiag_buf_puts(b, "abi=");
    cpdiag_buf_put_u64(b, r->abi_version);
    cpdiag_buf_puts(b, " gpu_id=");
    cpdiag_buf_put_hex(b, r->gpu_id, 8u);
    cpdiag_buf_puts(b, " product=");
    cpdiag_buf_put_hex(b, r->product_id, 4u);
    cpdiag_buf_puts(b, " r");
    cpdiag_buf_put_u64(b, r->major);
    cpdiag_buf_puts(b, "p");
    cpdiag_buf_put_u64(b, r->minor);
    cpdiag_buf_puts(b, " shaders=");
    cpdiag_buf_put_hex(b, r->shader_present, 2u);
    cpdiag_buf_puts(b, " opp=");
    cpdiag_buf_put_u64(b, r->cur_opp_mhz);
    cpdiag_buf_puts(b, "/");
    cpdiag_buf_put_u64(b, r->max_opp_mhz);
    cpdiag_buf_puts(b, "MHz as=");
    cpdiag_buf_put_u64(b, r->assigned_as);
    cpdiag_buf_puts(b, "/");
    cpdiag_buf_put_u64(b, r->as_count);
    cpdiag_buf_puts(b, " js=");
    cpdiag_buf_put_u64(b, r->js_count);
}

static inline void cpdiag_format_cam_info(CpdiagBuf *b, const CpdiagCamInfoResp *r) {
    if (!b || !r) return;
    cpdiag_buf_puts(b, "abi=");
    cpdiag_buf_put_u64(b, r->abi_version);
    cpdiag_buf_puts(b, " camsys=");
    cpdiag_buf_put_u64(b, r->camsys_powered);
    cpdiag_buf_puts(b, " active_slot=");
    cpdiag_buf_put_u64(b, r->active_slot);
    cpdiag_buf_puts(b, " ring=");
    cpdiag_buf_put_u64(b, r->ring_buf_bytes);
    cpdiag_buf_puts(b, "B slots=[");
    for (unsigned i = 0u; i < 3u; ++i) {
        if (i != 0u) cpdiag_buf_puts(b, ", ");
        cpdiag_buf_put_u64(b, i);
        cpdiag_buf_puts(b, ":id=");
        cpdiag_buf_put_hex(b, r->slots[i].chip_id, 4u);
        cpdiag_buf_puts(b, "@");
        cpdiag_buf_put_hex(b, r->slots[i].i2c_addr, 2u);
        cpdiag_buf_puts(b, "(");
        cpdiag_buf_put_u64(b, r->slots[i].max_width);
        cpdiag_buf_puts(b, "x");
        cpdiag_buf_put_u64(b, r->slots[i].max_height);
        cpdiag_buf_puts(b, ")");
    }
    cpdiag_buf_puts(b, "]");
}

static inline void cpdiag_format_vcodec_info(CpdiagBuf *b, const CpdiagVcodecInfoResp *r) {
    if (!b || !r) return;
    cpdiag_buf_puts(b, "abi=");
    cpdiag_buf_put_u64(b, r->abi_version);
    cpdiag_buf_puts(b, " codecs=");
    cpdiag_buf_put_hex(b, r->codec_mask, 2u);
    cpdiag_buf_puts(b, " selftest=");
    cpdiag_buf_put_hex(b, r->selftest_mask, 2u);
    cpdiag_buf_puts(b, " max=");
    cpdiag_buf_put_u64(b, r->max_width);
    cpdiag_buf_puts(b, "x");
    cpdiag_buf_put_u64(b, r->max_height);
    cpdiag_buf_puts(b, " pwr(vdec=");
    cpdiag_buf_put_u64(b, r->vdec_powered);
    cpdiag_buf_puts(b, ",venc=");
    cpdiag_buf_put_u64(b, r->venc_powered);
    cpdiag_buf_puts(b, ",mdp=");
    cpdiag_buf_put_u64(b, r->mdp_ready);
    cpdiag_buf_puts(b, ")");
}

static inline void cpdiag_format_modem_info(CpdiagBuf *b, const CpdiagModemInfoV1 *r) {
    if (!b || !r) return;
    cpdiag_buf_puts(b, "magic=");
    cpdiag_buf_put_hex(b, r->magic, 8u);
    cpdiag_buf_puts(b, " ver=");
    cpdiag_buf_put_u64(b, r->version);
    cpdiag_buf_puts(b, " state=");
    cpdiag_buf_put_u64(b, r->state);
    cpdiag_buf_puts(b, " flags=");
    cpdiag_buf_put_hex(b, r->flags, 2u);
    cpdiag_buf_puts(b, " sim_mask=");
    cpdiag_buf_put_hex(b, r->sim_mask, 1u);
    cpdiag_buf_puts(b, " hs=");
    cpdiag_buf_put_u64(b, r->hs1_done);
    cpdiag_buf_puts(b, "/");
    cpdiag_buf_put_u64(b, r->hs2_done);
}

enum CpdiagMode {
    CPDIAG_MODE_ALL    = 0,
    CPDIAG_MODE_IOREG  = 1,
    CPDIAG_MODE_PROBES = 2,
    CPDIAG_MODE_BT     = 3,
    CPDIAG_MODE_HELP   = 4
};

static inline int cpdiag_streq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (*a != *b) return 0;
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

typedef struct CpdiagCliOpts {
    int mode;
    int bt_power_on;
    const char *service_filter;
} CpdiagCliOpts;

static inline int cpdiag_parse_cli(int argc, char **argv, CpdiagCliOpts *out) {
    if (!out) return -1;
    out->mode = CPDIAG_MODE_ALL;
    out->bt_power_on = 0;
    out->service_filter = NULL;

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!arg) continue;
        if (cpdiag_streq(arg, "-h") || cpdiag_streq(arg, "--help") || cpdiag_streq(arg, "help")) {
            out->mode = CPDIAG_MODE_HELP;
            return 0;
        }
        if (cpdiag_streq(arg, "all")) {
            out->mode = CPDIAG_MODE_ALL;
        } else if (cpdiag_streq(arg, "ioreg")) {
            out->mode = CPDIAG_MODE_IOREG;
            if (i + 1 < argc && argv[i + 1] && argv[i + 1][0] != '-') {
                out->service_filter = argv[++i];
            }
        } else if (cpdiag_streq(arg, "probes")) {
            out->mode = CPDIAG_MODE_PROBES;
        } else if (cpdiag_streq(arg, "bt")) {
            out->mode = CPDIAG_MODE_BT;
        } else if (cpdiag_streq(arg, "--bt-power") || cpdiag_streq(arg, "--power-on")) {
            out->bt_power_on = 1;
        } else {
            return -1;
        }
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* CPDAY11_DIAG_CORE_H */
