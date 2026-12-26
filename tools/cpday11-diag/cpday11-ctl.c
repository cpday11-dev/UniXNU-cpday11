/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * cpday11-ctl — On-device Coolpad CPDAY11 (MediaTek MT6789) UniXNU diagnostic CLI.
 *
 * Cross-compiled directly on Linux (-target arm64-apple-ios17.7 -nostdlibinc)
 * against minimal Apple TBD v4 stubs (libSystem.B, CoreFoundation, IOKit) with
 * zero Xcode / macOS SDK dependencies.
 */
#include "Cpday11DiagCore.h"

/* =========================================================================
 * Minimal Apple Darwin / CoreFoundation / IOKit ABI Declarations
 * ========================================================================= */
typedef long               ssize_t;
typedef int32_t            kern_return_t;
typedef uint32_t           mach_port_t;
typedef uint32_t           io_object_t;
typedef io_object_t        io_registry_entry_t;
typedef io_object_t        io_service_t;
typedef io_object_t        io_connect_t;
typedef io_object_t        io_iterator_t;
typedef const void        *CFTypeRef;
typedef const void        *CFAllocatorRef;
typedef const void        *CFDictionaryRef;
typedef void              *CFMutableDictionaryRef;
typedef const void        *CFStringRef;
typedef const void        *CFNumberRef;
typedef const void        *CFBooleanRef;
typedef const void        *CFDataRef;
typedef const void        *CFArrayRef;
typedef unsigned long      CFTypeID;
typedef long               CFIndex;
typedef uint32_t           CFStringEncoding;
typedef int                CFNumberType;
typedef uint8_t            Boolean;

#define KERN_SUCCESS              0
#define kCFStringEncodingUTF8     0x08000100u
#define kCFNumberSInt64Type       4

extern mach_port_t mach_task_self_;
extern CFAllocatorRef kCFAllocatorDefault;

extern ssize_t write(int fd, const void *buf, size_t count);
extern void   *malloc(size_t size);
extern void    free(void *ptr);
extern int     sysctlbyname(const char *name, void *oldp, size_t *oldlenp,
                            void *newp, size_t newlen);

extern CFTypeID CFGetTypeID(CFTypeRef cf);
extern CFTypeID CFStringGetTypeID(void);
extern CFTypeID CFNumberGetTypeID(void);
extern CFTypeID CFBooleanGetTypeID(void);
extern CFTypeID CFDataGetTypeID(void);
extern CFTypeID CFArrayGetTypeID(void);
extern CFTypeID CFDictionaryGetTypeID(void);
extern CFIndex  CFDictionaryGetCount(CFDictionaryRef theDict);
extern void     CFDictionaryGetKeysAndValues(CFDictionaryRef theDict,
                                             const void **keys,
                                             const void **values);
extern Boolean  CFStringGetCString(CFStringRef theString, char *buffer,
                                   CFIndex bufferSize, CFStringEncoding encoding);
extern Boolean  CFNumberGetValue(CFNumberRef number, CFNumberType theType, void *valuePtr);
extern Boolean  CFBooleanGetValue(CFBooleanRef boolean);
extern CFIndex  CFDataGetLength(CFDataRef theData);
extern CFIndex  CFArrayGetCount(CFArrayRef theArray);
extern void     CFRelease(CFTypeRef cf);

extern CFMutableDictionaryRef IOServiceMatching(const char *name);
extern kern_return_t IOServiceGetMatchingServices(mach_port_t mainPort,
                                                  CFDictionaryRef matching,
                                                  io_iterator_t *existing);
extern io_object_t   IOIteratorNext(io_iterator_t iterator);
extern kern_return_t IOObjectRelease(io_object_t object);
extern kern_return_t IORegistryEntryGetName(io_registry_entry_t entry, char name[128]);
extern kern_return_t IORegistryEntryCreateCFProperties(io_registry_entry_t entry,
                                                       CFMutableDictionaryRef *properties,
                                                       CFAllocatorRef allocator,
                                                       uint32_t options);
extern kern_return_t IOServiceOpen(io_service_t service, mach_port_t owningTask,
                                   uint32_t type, io_connect_t *connect);
extern kern_return_t IOServiceClose(io_connect_t connect);
extern kern_return_t IOConnectCallStructMethod(mach_port_t connection,
                                               uint32_t selector,
                                               const void *inputStruct,
                                               size_t inputStructCnt,
                                               void *outputStruct,
                                               size_t *outputStructCnt);

/* =========================================================================
 * Output Helpers
 * ========================================================================= */
static void out_write_len(const char *s, size_t n) {
    while (n > 0u) {
        const ssize_t w = write(1, s, n);
        if (w <= 0) break;
        s += (size_t)w;
        n -= (size_t)w;
    }
}

static void out_str(const char *s) {
    size_t n = 0u;
    while (s[n] != '\0') ++n;
    out_write_len(s, n);
}

static void out_buf_ln(const CpdiagBuf *b) {
    out_write_len(b->data, b->len);
    out_write_len("\n", 1u);
}

static void append_cf_value(CpdiagBuf *b, CFTypeRef val) {
    if (!val) {
        cpdiag_buf_puts(b, "<null>");
        return;
    }
    const CFTypeID tid = CFGetTypeID(val);
    if (tid == CFStringGetTypeID()) {
        char tmp[192];
        tmp[0] = '\0';
        if (CFStringGetCString((CFStringRef)val, tmp, (CFIndex)sizeof(tmp), kCFStringEncodingUTF8)) {
            cpdiag_buf_putc(b, '"');
            cpdiag_buf_puts(b, tmp);
            cpdiag_buf_putc(b, '"');
        } else {
            cpdiag_buf_puts(b, "<string>");
        }
    } else if (tid == CFBooleanGetTypeID()) {
        cpdiag_buf_puts(b, CFBooleanGetValue((CFBooleanRef)val) ? "true" : "false");
    } else if (tid == CFNumberGetTypeID()) {
        int64_t num = 0;
        if (CFNumberGetValue((CFNumberRef)val, kCFNumberSInt64Type, &num)) {
            cpdiag_buf_put_i64(b, num);
        } else {
            cpdiag_buf_puts(b, "<number>");
        }
    } else if (tid == CFDataGetTypeID()) {
        cpdiag_buf_puts(b, "<data:");
        cpdiag_buf_put_u64(b, (uint64_t)CFDataGetLength((CFDataRef)val));
        cpdiag_buf_puts(b, "B>");
    } else if (tid == CFArrayGetTypeID()) {
        cpdiag_buf_puts(b, "<array:");
        cpdiag_buf_put_u64(b, (uint64_t)CFArrayGetCount((CFArrayRef)val));
        cpdiag_buf_puts(b, ">");
    } else if (tid == CFDictionaryGetTypeID()) {
        cpdiag_buf_puts(b, "<dict:");
        cpdiag_buf_put_u64(b, (uint64_t)CFDictionaryGetCount((CFDictionaryRef)val));
        cpdiag_buf_puts(b, ">");
    } else {
        cpdiag_buf_puts(b, "<cf>");
    }
}

/* =========================================================================
 * 1. IORegistry Subsystem Dump
 * ========================================================================= */
static void dump_one_service_props(io_service_t svc, const char *class_name, const char *desc) {
    char name[128];
    for (size_t i = 0u; i < sizeof(name); ++i) name[i] = '\0';
    (void)IORegistryEntryGetName(svc, name);

    char hdr_mem[256];
    CpdiagBuf hdr;
    cpdiag_buf_init(&hdr, hdr_mem, sizeof(hdr_mem));
    cpdiag_buf_puts(&hdr, "[OK] ");
    cpdiag_buf_puts(&hdr, class_name);
    if (name[0] != '\0') {
        cpdiag_buf_puts(&hdr, " (");
        cpdiag_buf_puts(&hdr, name);
        cpdiag_buf_puts(&hdr, ")");
    }
    if (desc) {
        cpdiag_buf_puts(&hdr, " — ");
        cpdiag_buf_puts(&hdr, desc);
    }
    out_buf_ln(&hdr);

    CFMutableDictionaryRef props = NULL;
    if (IORegistryEntryCreateCFProperties(svc, &props, kCFAllocatorDefault, 0u) != KERN_SUCCESS || !props) {
        return;
    }
    const CFIndex cnt = CFDictionaryGetCount((CFDictionaryRef)props);
    if (cnt > 0 && cnt <= 256) {
        const void **keys = (const void **)malloc((size_t)cnt * sizeof(void *));
        const void **vals = (const void **)malloc((size_t)cnt * sizeof(void *));
        if (keys && vals) {
            CFDictionaryGetKeysAndValues((CFDictionaryRef)props, keys, vals);
            char line_mem[384];
            for (CFIndex i = 0; i < cnt; ++i) {
                if (!keys[i] || CFGetTypeID(keys[i]) != CFStringGetTypeID()) continue;
                char kbuf[96];
                kbuf[0] = '\0';
                if (!CFStringGetCString((CFStringRef)keys[i], kbuf, (CFIndex)sizeof(kbuf),
                                        kCFStringEncodingUTF8)) {
                    continue;
                }
                CpdiagBuf line;
                cpdiag_buf_init(&line, line_mem, sizeof(line_mem));
                cpdiag_buf_puts(&line, "    ");
                cpdiag_buf_puts(&line, kbuf);
                cpdiag_buf_puts(&line, " = ");
                append_cf_value(&line, vals[i]);
                out_buf_ln(&line);
            }
        }
        free(keys);
        free(vals);
    }
    CFRelease(props);
}

static void run_ioreg_dump(const char *filter) {
    out_str("=== CPDAY11 IORegistry Subsystems ===\n");
    uint32_t found_classes = 0u;
    for (size_t i = 0u; i < CPDAY11_SERVICE_COUNT; ++i) {
        const char *cls = kCpday11Services[i].class_name;
        if (filter && !cpdiag_streq(filter, cls)) {
            continue;
        }
        CFMutableDictionaryRef match = IOServiceMatching(cls);
        if (!match) continue;
        io_iterator_t iter = 0u;
        const kern_return_t kr = IOServiceGetMatchingServices(0u, (CFDictionaryRef)match, &iter);
        if (kr != KERN_SUCCESS || iter == 0u) {
            char miss_mem[192];
            CpdiagBuf miss;
            cpdiag_buf_init(&miss, miss_mem, sizeof(miss_mem));
            cpdiag_buf_puts(&miss, "[--] ");
            cpdiag_buf_puts(&miss, cls);
            cpdiag_buf_puts(&miss, " (not registered)");
            out_buf_ln(&miss);
            continue;
        }
        uint32_t instances = 0u;
        io_object_t obj = 0u;
        while ((obj = IOIteratorNext(iter)) != 0u) {
            dump_one_service_props(obj, cls, kCpday11Services[i].subsystem);
            IOObjectRelease(obj);
            ++instances;
        }
        IOObjectRelease(iter);
        if (instances == 0u) {
            char miss_mem[192];
            CpdiagBuf miss;
            cpdiag_buf_init(&miss, miss_mem, sizeof(miss_mem));
            cpdiag_buf_puts(&miss, "[--] ");
            cpdiag_buf_puts(&miss, cls);
            cpdiag_buf_puts(&miss, " (absent)");
            out_buf_ln(&miss);
        } else {
            ++found_classes;
        }
    }
    char sum_mem[128];
    CpdiagBuf sum;
    cpdiag_buf_init(&sum, sum_mem, sizeof(sum_mem));
    cpdiag_buf_puts(&sum, "Summary: ");
    cpdiag_buf_put_u64(&sum, found_classes);
    cpdiag_buf_puts(&sum, "/");
    cpdiag_buf_put_u64(&sum, filter ? 1u : (uint64_t)CPDAY11_SERVICE_COUNT);
    cpdiag_buf_puts(&sum, " CPDAY11 service classes online");
    out_buf_ln(&sum);
}

/* =========================================================================
 * 2. Live UserClient Probes (Mali, Camera, Vcodec, Modem, Wi-Fi)
 * ========================================================================= */
static io_service_t find_first_service(const char *cls) {
    CFMutableDictionaryRef match = IOServiceMatching(cls);
    if (!match) return 0u;
    io_iterator_t iter = 0u;
    if (IOServiceGetMatchingServices(0u, (CFDictionaryRef)match, &iter) != KERN_SUCCESS || iter == 0u) {
        return 0u;
    }
    io_service_t svc = IOIteratorNext(iter);
    IOObjectRelease(iter);
    return svc;
}

static void probe_mali_uc(void) {
    char line_mem[384];
    CpdiagBuf line;
    cpdiag_buf_init(&line, line_mem, sizeof(line_mem));
    cpdiag_buf_puts(&line, "[PROBE Mali] ");

    io_service_t svc = find_first_service("NativeMtkMaliAccelerator");
    if (!svc) {
        cpdiag_buf_puts(&line, "service absent");
        out_buf_ln(&line);
        return;
    }
    io_connect_t conn = 0u;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self_, CPDIAG_MALI_OPEN_TYPE, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        cpdiag_buf_puts(&line, "IOServiceOpen failed kr=");
        cpdiag_buf_put_hex(&line, (uint32_t)kr, 8u);
        out_buf_ln(&line);
        return;
    }
    CpdiagMaliGetInfoReply rep;
    for (size_t i = 0u; i < sizeof(rep); ++i) ((uint8_t *)&rep)[i] = 0u;
    size_t out_sz = sizeof(rep);
    kr = IOConnectCallStructMethod(conn, CPDIAG_MALI_SEL_GET_INFO, NULL, 0u, &rep, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        cpdiag_buf_puts(&line, "Sel0 GetInfo failed kr=");
        cpdiag_buf_put_hex(&line, (uint32_t)kr, 8u);
    } else {
        cpdiag_format_mali_info(&line, &rep);
    }
    out_buf_ln(&line);
}

static void probe_camera_uc(void) {
    char line_mem[384];
    CpdiagBuf line;
    cpdiag_buf_init(&line, line_mem, sizeof(line_mem));
    cpdiag_buf_puts(&line, "[PROBE Camera] ");

    io_service_t svc = find_first_service("NativeMtkCameraService");
    if (!svc) {
        cpdiag_buf_puts(&line, "service absent");
        out_buf_ln(&line);
        return;
    }
    io_connect_t conn = 0u;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self_, CPDIAG_CAM_OPEN_TYPE, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        cpdiag_buf_puts(&line, "IOServiceOpen failed kr=");
        cpdiag_buf_put_hex(&line, (uint32_t)kr, 8u);
        out_buf_ln(&line);
        return;
    }
    CpdiagCamInfoResp rep;
    for (size_t i = 0u; i < sizeof(rep); ++i) ((uint8_t *)&rep)[i] = 0u;
    size_t out_sz = sizeof(rep);
    kr = IOConnectCallStructMethod(conn, CPDIAG_CAM_SEL_GET_INFO, NULL, 0u, &rep, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        cpdiag_buf_puts(&line, "Sel0 GET_INFO failed kr=");
        cpdiag_buf_put_hex(&line, (uint32_t)kr, 8u);
    } else {
        cpdiag_format_cam_info(&line, &rep);
    }
    out_buf_ln(&line);
}

static void probe_vcodec_uc(void) {
    char line_mem[384];
    CpdiagBuf line;
    cpdiag_buf_init(&line, line_mem, sizeof(line_mem));
    cpdiag_buf_puts(&line, "[PROBE Vcodec] ");

    io_service_t svc = find_first_service("NativeMtkVcodecService");
    if (!svc) {
        cpdiag_buf_puts(&line, "service absent");
        out_buf_ln(&line);
        return;
    }
    io_connect_t conn = 0u;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self_, CPDIAG_VCODEC_OPEN_TYPE, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        cpdiag_buf_puts(&line, "IOServiceOpen failed kr=");
        cpdiag_buf_put_hex(&line, (uint32_t)kr, 8u);
        out_buf_ln(&line);
        return;
    }
    CpdiagVcodecInfoResp rep;
    for (size_t i = 0u; i < sizeof(rep); ++i) ((uint8_t *)&rep)[i] = 0u;
    size_t out_sz = sizeof(rep);
    kr = IOConnectCallStructMethod(conn, CPDIAG_VCODEC_SEL_GET_INFO, NULL, 0u, &rep, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        cpdiag_buf_puts(&line, "Sel0 GET_INFO failed kr=");
        cpdiag_buf_put_hex(&line, (uint32_t)kr, 8u);
    } else {
        cpdiag_format_vcodec_info(&line, &rep);
    }
    out_buf_ln(&line);
}

static void probe_modem_uc(void) {
    char line_mem[384];
    CpdiagBuf line;
    cpdiag_buf_init(&line, line_mem, sizeof(line_mem));
    cpdiag_buf_puts(&line, "[PROBE Modem] ");

    io_service_t svc = find_first_service("NativeMtkModem");
    if (!svc) {
        cpdiag_buf_puts(&line, "service absent");
        out_buf_ln(&line);
        return;
    }
    io_connect_t conn = 0u;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self_, CPDIAG_MODEM_OPEN_TYPE, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        cpdiag_buf_puts(&line, "IOServiceOpen failed kr=");
        cpdiag_buf_put_hex(&line, (uint32_t)kr, 8u);
        out_buf_ln(&line);
        return;
    }
    CpdiagModemInfoV1 rep;
    for (size_t i = 0u; i < sizeof(rep); ++i) ((uint8_t *)&rep)[i] = 0u;
    size_t out_sz = sizeof(rep);
    kr = IOConnectCallStructMethod(conn, CPDIAG_MODEM_SEL_GET_INFO, NULL, 0u, &rep, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        cpdiag_buf_puts(&line, "Sel0 GET_INFO failed kr=");
        cpdiag_buf_put_hex(&line, (uint32_t)kr, 8u);
    } else {
        cpdiag_format_modem_info(&line, &rep);
    }
    out_buf_ln(&line);
}

static void probe_wifi_uc(void) {
    char line_mem[384];
    CpdiagBuf line;
    cpdiag_buf_init(&line, line_mem, sizeof(line_mem));
    cpdiag_buf_puts(&line, "[PROBE Wi-Fi] ");

    io_service_t svc = find_first_service("IO80211Interface");
    if (!svc) {
        cpdiag_buf_puts(&line, "service absent");
        out_buf_ln(&line);
        return;
    }
    io_connect_t conn = 0u;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self_, CPDIAG_WIFI_OPEN_TYPE, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        cpdiag_buf_puts(&line, "IOServiceOpen failed kr=");
        cpdiag_buf_put_hex(&line, (uint32_t)kr, 8u);
        out_buf_ln(&line);
        return;
    }

    uint8_t ready = 0u;
    size_t rsz = sizeof(ready);
    const kern_return_t kr1 = IOConnectCallStructMethod(conn, CPDIAG_WIFI_SEL_READY, NULL, 0u, &ready, &rsz);
    cpdiag_buf_puts(&line, "sel1_ready=");
    cpdiag_buf_put_u64(&line, (kr1 == KERN_SUCCESS) ? ready : 0u);

    uint8_t *rpc = (uint8_t *)malloc(CPDIAG_WIFI_UC_INPUT_SIZE);
    if (rpc) {
        uint8_t pwr_out[32];
        size_t pwr_sz = sizeof(pwr_out);
        for (size_t i = 0u; i < sizeof(pwr_out); ++i) pwr_out[i] = 0u;
        if (cpdiag_wifi_build_get_rpc(rpc, CPDIAG_WIFI_UC_INPUT_SIZE, "en0",
                                      CPDIAG_WIFI_IOC_POWER, (uint32_t)pwr_sz) == 0) {
            const kern_return_t kp = IOConnectCallStructMethod(
                conn, CPDIAG_WIFI_SEL_RPC, rpc, CPDIAG_WIFI_UC_INPUT_SIZE, pwr_out, &pwr_sz);
            cpdiag_buf_puts(&line, " kPower_kr=");
            cpdiag_buf_put_hex(&line, (uint32_t)kp, 8u);
            if (kp == KERN_SUCCESS && pwr_sz >= 12u) {
                /* apple80211_power_data: w[0]=version, w[1]=num_radios, w[2]=power_state[0] */
                cpdiag_buf_puts(&line, " pwr=");
                cpdiag_buf_put_u64(&line, cpdiag_get_le32(pwr_out + 8u));
            }
        }

        /* Must be <= 4 bytes so NativeMtkWifiUserClient::handleRpc() preserves
         * length==0 and returns the 4-byte scalar req_val instead of DATA_OFF. */
        uint8_t state_out[4];
        size_t state_sz = sizeof(state_out);
        for (size_t i = 0u; i < sizeof(state_out); ++i) state_out[i] = 0u;
        if (cpdiag_wifi_build_get_rpc(rpc, CPDIAG_WIFI_UC_INPUT_SIZE, "en0",
                                      CPDIAG_WIFI_IOC_STATE, 0u) == 0) {
            const kern_return_t ks = IOConnectCallStructMethod(
                conn, CPDIAG_WIFI_SEL_RPC, rpc, CPDIAG_WIFI_UC_INPUT_SIZE, state_out, &state_sz);
            cpdiag_buf_puts(&line, " kState_kr=");
            cpdiag_buf_put_hex(&line, (uint32_t)ks, 8u);
            if (ks == KERN_SUCCESS && state_sz >= 4u) {
                cpdiag_buf_puts(&line, " state=");
                cpdiag_buf_put_u64(&line, cpdiag_get_le32(state_out));
            }
        }

        uint8_t scan_out[64];
        size_t scan_sz = sizeof(scan_out);
        if (cpdiag_wifi_build_get_rpc(rpc, CPDIAG_WIFI_UC_INPUT_SIZE, "en0",
                                      CPDIAG_WIFI_IOC_SCAN_RESULT, (uint32_t)scan_sz) == 0) {
            const kern_return_t ksc = IOConnectCallStructMethod(
                conn, CPDIAG_WIFI_SEL_RPC, rpc, CPDIAG_WIFI_UC_INPUT_SIZE, scan_out, &scan_sz);
            cpdiag_buf_puts(&line, " kScanResult_kr=");
            cpdiag_buf_put_hex(&line, (uint32_t)ksc, 8u);
            cpdiag_buf_puts(&line, " bytes=");
            cpdiag_buf_put_u64(&line, (uint64_t)scan_sz);
        }
        free(rpc);
    }
    IOServiceClose(conn);
    out_buf_ln(&line);
}

static void run_probes(void) {
    out_str("=== CPDAY11 Live UserClient Probes ===\n");
    probe_mali_uc();
    probe_camera_uc();
    probe_vcodec_uc();
    probe_modem_uc();
    probe_wifi_uc();
}

/* =========================================================================
 * 3. Bluetooth Sysctl Probes (kern.mtk_bt_firmware / kern.mtk_bt_power_on)
 * ========================================================================= */
static void run_bt_sysctls(int trigger_power_on) {
    out_str("=== CPDAY11 Bluetooth Sysctls ===\n");
    char fw[128];
    for (size_t i = 0u; i < sizeof(fw); ++i) fw[i] = '\0';
    size_t fw_len = sizeof(fw) - 1u;

    char line_mem[256];
    CpdiagBuf line;
    cpdiag_buf_init(&line, line_mem, sizeof(line_mem));
    cpdiag_buf_puts(&line, "kern.mtk_bt_firmware = ");
    if (sysctlbyname("kern.mtk_bt_firmware", fw, &fw_len, NULL, 0u) == 0) {
        fw[sizeof(fw) - 1u] = '\0';
        cpdiag_buf_puts(&line, fw);
    } else {
        cpdiag_buf_puts(&line, "<unavailable>");
    }
    out_buf_ln(&line);

    if (trigger_power_on) {
        int32_t rc_val = -1;
        size_t rc_len = sizeof(rc_val);
        cpdiag_buf_init(&line, line_mem, sizeof(line_mem));
        cpdiag_buf_puts(&line, "kern.mtk_bt_power_on = ");
        if (sysctlbyname("kern.mtk_bt_power_on", &rc_val, &rc_len, NULL, 0u) == 0) {
            cpdiag_buf_put_i64(&line, rc_val);
        } else {
            cpdiag_buf_puts(&line, "<unavailable>");
        }
        out_buf_ln(&line);
    } else {
        out_str("kern.mtk_bt_power_on = <skipped; pass --bt-power or 'bt --power-on' to trigger>\n");
    }
}

static void print_usage(void) {
    out_str(
        "cpday11-ctl — Coolpad CPDAY11 (MT6789) UniXNU On-Device Diagnostic CLI\n"
        "Usage:\n"
        "  cpday11-ctl [all] [--bt-power]       Dump all IORegistry services, UserClient probes, and BT sysctls\n"
        "  cpday11-ctl ioreg [ServiceClass]     Dump all (or one) NativeMtk* IORegistry property tables\n"
        "  cpday11-ctl probes                   Probe Mali, Camera, Vcodec, Modem, and Wi-Fi UserClients\n"
        "  cpday11-ctl bt [--power-on]          Query kern.mtk_bt_firmware (and optionally kern.mtk_bt_power_on)\n"
    );
}

int main(int argc, char **argv) {
    CpdiagCliOpts opts;
    if (cpdiag_parse_cli(argc, argv, &opts) != 0) {
        print_usage();
        return 2;
    }
    switch (opts.mode) {
        case CPDIAG_MODE_HELP:
            print_usage();
            return 0;
        case CPDIAG_MODE_IOREG:
            run_ioreg_dump(opts.service_filter);
            return 0;
        case CPDIAG_MODE_PROBES:
            run_probes();
            return 0;
        case CPDIAG_MODE_BT:
            run_bt_sysctls(opts.bt_power_on);
            return 0;
        case CPDIAG_MODE_ALL:
        default:
            run_ioreg_dump(NULL);
            run_probes();
            run_bt_sysctls(opts.bt_power_on);
            return 0;
    }
}
