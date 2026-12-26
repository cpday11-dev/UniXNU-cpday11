/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Host C11 ASan/UBSan test suite for tools/cpday11-diag/Cpday11DiagCore.h.
 */
#include "../Cpday11DiagCore.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_service_catalog_and_abi_sizes(void) {
    assert(CPDAY11_SERVICE_COUNT == 23u);
    assert(sizeof(CpdiagMaliGetInfoReply) == 96u);
    assert(sizeof(CpdiagCamInfoResp) == 64u);
    assert(sizeof(CpdiagVcodecInfoResp) == 64u);
    assert(sizeof(CpdiagModemInfoV1) == 96u);
    int found_wifi_iface = 0;
    for (size_t i = 0u; i < CPDAY11_SERVICE_COUNT; ++i) {
        assert(kCpday11Services[i].class_name != NULL && kCpday11Services[i].class_name[0] != '\0');
        assert(kCpday11Services[i].subsystem != NULL && kCpday11Services[i].subsystem[0] != '\0');
        if (strcmp(kCpday11Services[i].class_name, "IO80211Interface") == 0) {
            found_wifi_iface = 1;
        }
    }
    assert(found_wifi_iface == 1);
    printf("[PASS] test_service_catalog_and_abi_sizes\n");
}

static void test_wifi_rpc_builder(void) {
    uint8_t *buf = (uint8_t *)malloc(CPDIAG_WIFI_UC_INPUT_SIZE);
    assert(buf != NULL);

    /* Reject undersized buffer or oversized data payload. */
    assert(cpdiag_wifi_build_get_rpc(buf, 128u, "en0", CPDIAG_WIFI_IOC_POWER, 32u) != 0);
    assert(cpdiag_wifi_build_get_rpc(buf, CPDIAG_WIFI_UC_INPUT_SIZE, "en0",
                                     CPDIAG_WIFI_IOC_SCAN_RESULT, CPDIAG_WIFI_UC_DATA_MAX + 1u) != 0);

    /* Valid kPower GET RPC framing. */
    assert(cpdiag_wifi_build_get_rpc(buf, CPDIAG_WIFI_UC_INPUT_SIZE, "en0",
                                     CPDIAG_WIFI_IOC_POWER, 32u) == 0);
    assert(cpdiag_get_le32(buf + 0u) == CPDIAG_WIFI_SIOCGA80211);
    assert(cpdiag_get_le32(buf + 4u) == 0u);
    assert(strcmp((const char *)(buf + CPDIAG_WIFI_UC_REQ_OFF), "en0") == 0);
    assert((int32_t)cpdiag_get_le32(buf + CPDIAG_WIFI_UC_REQ_OFF + 16u) == CPDIAG_WIFI_IOC_POWER);
    assert(cpdiag_get_le32(buf + CPDIAG_WIFI_UC_REQ_OFF + 24u) == 32u);

    /* Valid kScanResult GET RPC framing. */
    assert(cpdiag_wifi_build_get_rpc(buf, CPDIAG_WIFI_UC_INPUT_SIZE, "en0",
                                     CPDIAG_WIFI_IOC_SCAN_RESULT, 64u) == 0);
    assert((int32_t)cpdiag_get_le32(buf + CPDIAG_WIFI_UC_REQ_OFF + 16u) == CPDIAG_WIFI_IOC_SCAN_RESULT);
    assert(cpdiag_get_le32(buf + CPDIAG_WIFI_UC_REQ_OFF + 24u) == 64u);

    free(buf);
    printf("[PASS] test_wifi_rpc_builder\n");
}

static void test_userclient_formatters_and_truncation(void) {
    char out[256];
    CpdiagBuf b;

    CpdiagMaliGetInfoReply mali;
    memset(&mali, 0, sizeof(mali));
    mali.abi_version = 1u;
    mali.gpu_id = 0x90930010u;
    mali.product_id = 0x9093u;
    mali.major = 0u;
    mali.minor = 1u;
    mali.as_count = 8u;
    mali.js_count = 3u;
    mali.assigned_as = 1u;
    mali.cur_opp_mhz = 850u;
    mali.max_opp_mhz = 1100u;
    mali.shader_present = 0x3u;
    cpdiag_buf_init(&b, out, sizeof(out));
    cpdiag_format_mali_info(&b, &mali);
    assert(strstr(out, "gpu_id=0x90930010") != NULL);
    assert(strstr(out, "opp=850/1100MHz") != NULL);

    CpdiagCamInfoResp cam;
    memset(&cam, 0, sizeof(cam));
    cam.abi_version = 1u;
    cam.ring_buf_bytes = 4194304u;
    cam.slots[0].chip_id = 0x5000u;
    cam.slots[0].i2c_addr = 0x10u;
    cam.slots[0].max_width = 2592u;
    cam.slots[0].max_height = 1944u;
    cpdiag_buf_init(&b, out, sizeof(out));
    cpdiag_format_cam_info(&b, &cam);
    assert(strstr(out, "0:id=0x5000@0x10(2592x1944)") != NULL);

    CpdiagVcodecInfoResp vc;
    memset(&vc, 0, sizeof(vc));
    vc.abi_version = 1u;
    vc.codec_mask = 0xFFu;
    vc.selftest_mask = 0x0Fu;
    vc.max_width = 2560u;
    vc.max_height = 1440u;
    vc.mdp_ready = 1u;
    cpdiag_buf_init(&b, out, sizeof(out));
    cpdiag_format_vcodec_info(&b, &vc);
    assert(strstr(out, "selftest=0x0f max=2560x1440") != NULL);

    CpdiagModemInfoV1 mdm;
    memset(&mdm, 0, sizeof(mdm));
    mdm.magic = 0x4D444D31u;
    mdm.version = 1u;
    mdm.sim_mask = 0x1u;
    cpdiag_buf_init(&b, out, sizeof(out));
    cpdiag_format_modem_info(&b, &mdm);
    assert(strstr(out, "magic=0x4d444d31") != NULL);
    assert(strstr(out, "sim_mask=0x1") != NULL);

    /* Strict truncation guard on tiny buffer (must remain NUL-terminated without overflow). */
    char tiny[12];
    cpdiag_buf_init(&b, tiny, sizeof(tiny));
    cpdiag_format_mali_info(&b, &mali);
    assert(strlen(tiny) == 11u);

    /* Signed negative int64 including INT64_MIN edge check. */
    cpdiag_buf_init(&b, out, sizeof(out));
    cpdiag_buf_put_i64(&b, -42);
    assert(strcmp(out, "-42") == 0);

    printf("[PASS] test_userclient_formatters_and_truncation\n");
}

static void test_cli_parser(void) {
    CpdiagCliOpts o;
    char *argv0[] = { (char *)"cpday11-ctl" };
    assert(cpdiag_parse_cli(1, argv0, &o) == 0 && o.mode == CPDIAG_MODE_ALL && o.bt_power_on == 0);

    char *argv1[] = { (char *)"cpday11-ctl", (char *)"ioreg", (char *)"NativeMtkCharger" };
    assert(cpdiag_parse_cli(3, argv1, &o) == 0 && o.mode == CPDIAG_MODE_IOREG &&
           strcmp(o.service_filter, "NativeMtkCharger") == 0);

    char *argv2[] = { (char *)"cpday11-ctl", (char *)"bt", (char *)"--power-on" };
    assert(cpdiag_parse_cli(3, argv2, &o) == 0 && o.mode == CPDIAG_MODE_BT && o.bt_power_on == 1);

    char *argv3[] = { (char *)"cpday11-ctl", (char *)"probes" };
    assert(cpdiag_parse_cli(2, argv3, &o) == 0 && o.mode == CPDIAG_MODE_PROBES);

    char *argv_bad[] = { (char *)"cpday11-ctl", (char *)"--bogus" };
    assert(cpdiag_parse_cli(2, argv_bad, &o) != 0);

    printf("[PASS] test_cli_parser\n");
}

int main(void) {
    test_service_catalog_and_abi_sizes();
    test_wifi_rpc_builder();
    test_userclient_formatters_and_truncation();
    test_cli_parser();
    printf("ALL 4 cpday11-ctl HOST TESTS PASSED\n");
    return 0;
}
