// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host C++20 ASan/UBSan test suite for Coolpad CPDAY11 NativeMtkWifi Phase-2:
//   - MtkWifiHw.h (6 MiB EMI pool, LP-OWN, WPDMA/DMASHDL, TX raw & cut-through,
//                  RXD_V1 groups 4->1->2->3 & MSDU_REPORT, FWDL trailer)
//   - MtkWifiMcu.h (CAP_V2 TLV parser, ScanReqV2, BSS/STA/Key/WMM builders)
//   - MtkWifiWpa.h (FIPS-180-4 SHA-1, RFC-6070/802.11i PBKDF2-SHA1, FIPS-197 AES-128,
//                   RFC-3394 Key Wrap/Unwrap, 802.11 mgmt/BSS cache, WPA2 4-way EAPOL)
//   - OriginalIO80211ABI.h (21H461 Apple80211 wire structs & card caps)

#include "MtkWifiHw.h"
#include "MtkWifiMcu.h"
#include "MtkWifiWpa.h"
#include "OriginalIO80211ABI.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

void nop_delay(uint32_t) {}

void test_emi_pool_and_tokens() {
    std::vector<uint8_t> emi(MTK_WIFI_EMI_POOL_SIZE, 0xAAU);
    MtkWifiHw wf{};
    assert(mtk_wifi_hw_init_pool(&wf, emi.data(), MTK_WIFI_EMI_POOL_PHYS, emi.size()) == 0);

    constexpr size_t kExpected =
        4U * 512U * 16U + 512U * 16U + 16U * 16U +
        512U * 4096U + 512U * 2352U + 16U * 3840U +
        1536U * 1600U;
    assert(wf.pool.offset == kExpected);
    assert(wf.pool.offset < MTK_WIFI_EMI_POOL_SIZE);
    assert(wf.free_token_cnt == MTK_WIFI_MSDU_TOKEN_NUM);

    for (uint32_t i = 0; i < MTK_WIFI_MSDU_TOKEN_NUM; ++i) {
        const int id = mtk_wifi_token_alloc(&wf);
        assert(id >= 0 && id < static_cast<int>(MTK_WIFI_MSDU_TOKEN_NUM));
    }
    assert(mtk_wifi_token_alloc(&wf) == -28);
    mtk_wifi_token_free(&wf, 42U);
    mtk_wifi_token_free(&wf, 42U);
    assert(wf.free_token_cnt == 1U);
    assert(mtk_wifi_token_alloc(&wf) == 42);
}

void test_tx_cut_through_and_rx_parser() {
    std::vector<uint8_t> csr(MTK_WF_AXI_SIZE, 0U);
    std::vector<uint8_t> emi(MTK_WIFI_EMI_POOL_SIZE, 0U);
    MtkWifiHw wf{};
    wf.csr = csr.data();
    wf.delay_us = nop_delay;
    assert(mtk_wifi_hw_init_pool(&wf, emi.data(), MTK_WIFI_EMI_POOL_PHYS, emi.size()) == 0);
    assert(mtk_wifi_lp_own_get(&wf, 4U) == 0);
    assert(mtk_wifi_pdma_init(&wf, false) == 0);

    // Cut-through Ethernet-II TX on DATA0 ring
    const int tid = mtk_wifi_token_alloc(&wf);
    assert(tid >= 0);
    uint8_t eth[64] = {};
    eth[0] = 0x00; eth[1] = 0x11; eth[6] = 0x02; eth[12] = 0x08; eth[13] = 0x00;
    assert(mtk_wifi_tx_build_eth_cut_through(&wf, static_cast<uint16_t>(tid),
                                             5U, 0U, true, eth, sizeof(eth)) == 0);
    const auto *txd = reinterpret_cast<const MtkMacTxd *>(wf.tokens[tid].virt);
    const auto *app = reinterpret_cast<const MtkConnacAppend *>(wf.tokens[tid].virt + 32U);
    assert(txd->tx_byte_count == sizeof(MtkMacTxd) + sizeof(eth));
    assert(txd->wlan_idx == 5U);
    assert((txd->tx_ctrl & TXD_CTRL_PROTECTED) != 0U);
    assert(app->msdu_id[0] == (static_cast<uint16_t>(tid) | TXD_MSDU_ID_VLD));
    assert(mtk_wifi_tx_ring_submit_cut_through(&wf, MTK_TXQ_DATA0, static_cast<uint16_t>(tid)) == 0);
    assert(wf.tx[MTK_TXQ_DATA0].cidx == 1U);
    assert(((wf.tx[MTK_TXQ_DATA0].desc[0].ctrl & PDMA_TXD_SDL0_MASK) >> PDMA_TXD_SDL0_SHIFT) == 64U);

    // MSDU_REPORT V1 frees token tid
    uint8_t rep_buf[sizeof(MtkMsduReportHdr) + sizeof(MtkMsduReportEntryV1)] = {};
    auto *rh = reinterpret_cast<MtkMsduReportHdr *>(rep_buf);
    auto *re = reinterpret_cast<MtkMsduReportEntryV1 *>(rep_buf + sizeof(*rh));
    rh->buf_byte_count = sizeof(rep_buf);
    rh->msdu_cnt_info = static_cast<uint16_t>((RXD_PKT_TYPE_MSDU_REPORT << RXD_PKT_TYPE_SHIFT) | 1U);
    rh->txd_ver_info = (1U << 16);
    re->msdu_id = static_cast<uint16_t>(tid);
    MtkWifiRxParsed parsed{};
    mtk_wifi_rx_parse_buf(&wf, rep_buf, sizeof(rep_buf), &parsed);
    assert(parsed.kind == MTK_WIFI_RX_MSDU_REPORT && parsed.tokens_freed == 1U);
    assert(wf.free_token_cnt == MTK_WIFI_MSDU_TOKEN_NUM);

    // RXD_V1 with optional groups 4 + 3 + 2B offset + HW-translated Ethernet-II
    const size_t rx_tot = sizeof(MtkMacRxd) + sizeof(MtkRxStsGroup4) + sizeof(MtkRxStsGroup3) + 2U + sizeof(eth);
    std::vector<uint8_t> rx_buf(rx_tot, 0U);
    auto *rxd = reinterpret_cast<MtkMacRxd *>(rx_buf.data());
    rxd->rx_byte_count = static_cast<uint16_t>(rx_tot);
    rxd->pkt_type = static_cast<uint16_t>((RXD_PKT_TYPE_DATA << RXD_PKT_TYPE_SHIFT) |
                                          RXD_GROUP_VLD_4 | RXD_GROUP_VLD_3);
    rxd->chan_freq = 36U;
    rxd->hdr_len = static_cast<uint8_t>(RXD_HDR_OFFSET_BIT | RXD_HDR_TRAN_BIT);
    rxd->tid_sec_mode = static_cast<uint8_t>(MTK_CIPHER_CCMP << 4);
    auto *g3 = reinterpret_cast<MtkRxStsGroup3 *>(
        rx_buf.data() + sizeof(MtkMacRxd) + sizeof(MtkRxStsGroup4));
    g3->rxv[3] = 100U; // RCPI 100 -> 100/2 - 110 = -60 dBm
    memcpy(rx_buf.data() + rx_tot - sizeof(eth), eth, sizeof(eth));

    mtk_wifi_rx_parse_buf(&wf, rx_buf.data(), rx_buf.size(), &parsed);
    assert(parsed.kind == MTK_WIFI_RX_ETH_DATA);
    assert(parsed.channel == 36U);
    assert(parsed.has_rssi == 1U && parsed.rssi_dbm == -60);
    assert(parsed.decrypted == 1U);
    assert(parsed.payload_len == sizeof(eth));
    assert(memcmp(parsed.payload, eth, sizeof(eth)) == 0);
}

void test_mcu_builders_and_cap_v2() {
    // CAP_V2 TLV parsing (MAC + PHY + MAC_CAP)
    std::vector<uint8_t> tlv(sizeof(MtkEvtCapV2Hdr) + 3U * sizeof(MtkCapV2ElemHdr) + 6U +
                             sizeof(MtkCapPhyCap) + sizeof(MtkCapMacCap), 0U);
    auto *chdr = reinterpret_cast<MtkEvtCapV2Hdr *>(tlv.data());
    chdr->total_elements = 3U;
    size_t off = sizeof(*chdr);

    auto append_tlv = [&](uint32_t tag, const void *body, uint32_t blen) {
        auto *el = reinterpret_cast<MtkCapV2ElemHdr *>(tlv.data() + off);
        el->tag_type = tag;
        el->body_len = blen;
        memcpy(tlv.data() + off + sizeof(*el), body, blen);
        off += sizeof(*el) + blen;
    };
    const uint8_t mac[6] = { 0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE };
    MtkCapPhyCap phy{}; phy.ht = 1; phy.vht = 1; phy.band_5g = 1;
    MtkCapMacCap mcap{ 4, 2, 32, 0 };
    append_tlv(TAG_CAP_MAC_ADDR, mac, 6U);
    append_tlv(TAG_CAP_PHY_CAP, &phy, sizeof(phy));
    append_tlv(TAG_CAP_MAC_CAP, &mcap, sizeof(mcap));

    MtkWifiCaps caps{};
    mtk_wifi_parse_cap_v2(tlv.data(), off, &caps);
    assert(caps.has_mac == 1U && memcmp(caps.mac_addr, mac, 6U) == 0);
    assert(caps.cap_5g == 1U && caps.cap_vht == 1U && caps.wtbl_entry_num == 32U);

    // ScanReqV2 & Cmd framing
    MtkCmdScanReqV2 scan{};
    const uint8_t ssid[] = "CPDAY11_AP";
    mtk_wifi_build_scan_req(&scan, 3U, 0U, ssid, 10U, kMtkWifiChannels, 38U);
    assert(scan.ch_list_num == 32U && scan.ch_list_ext_num == 6U);
    assert(scan.ssid_num == 1U && scan.ssid[0].ssid_len == 10U);

    uint8_t cmd_pkt[2048] = {};
    const size_t n = mtk_wifi_mcu_build_cmd(cmd_pkt, sizeof(cmd_pkt), CID_SCAN_REQ_V2,
                                            true, 9U, &scan, sizeof(scan));
    assert(n == sizeof(MtkWifiCmdHdr) + sizeof(MtkCmdScanReqV2));
    const auto *wh = reinterpret_cast<const MtkWifiCmdHdr *>(cmd_pkt);
    assert(wh->cid == CID_SCAN_REQ_V2 && wh->set_query == 1U && wh->seq_num == 9U);
}

void test_crypto_rfc_vectors() {
    // 1. FIPS-180-4 SHA-1("abc")
    MtkSha1Ctx s{};
    uint8_t dig[20] = {};
    mtk_sha1_init(&s);
    mtk_sha1_update(&s, "abc", 3U);
    mtk_sha1_final(&s, dig);
    static const uint8_t kSha1Abc[20] = {
        0xA9,0x99,0x3E,0x36,0x47,0x06,0x81,0x6A,0xBA,0x3E,
        0x25,0x71,0x78,0x50,0xC2,0x6C,0x9C,0xD0,0xD8,0x9D
    };
    assert(memcmp(dig, kSha1Abc, 20U) == 0);

    // 2. IEEE 802.11i PBKDF2-HMAC-SHA1("password", "IEEE", 4096) -> 32B PMK
    uint8_t pmk[32] = {};
    mtk_wpa2_pbkdf2_sha1(reinterpret_cast<const uint8_t *>("password"), 8U,
                         reinterpret_cast<const uint8_t *>("IEEE"), 4U, 4096U, pmk);
    static const uint8_t kPmkExpect[32] = {
        0xF4,0x2C,0x6F,0xC5,0x2D,0xF0,0xEB,0xEF,0x9E,0xBB,0x4B,0x90,0xB3,0x8A,0x5F,0x90,
        0x2E,0x83,0xFE,0x1B,0x13,0x5A,0x70,0xE2,0x3A,0xED,0x76,0x2E,0x97,0x10,0xA1,0x2E
    };
    assert(memcmp(pmk, kPmkExpect, 32U) == 0);

    // 3. FIPS-197 Appendix B AES-128 encrypt & decrypt
    static const uint8_t kAesKey[16] = {
        0x2B,0x7E,0x15,0x16,0x28,0xAE,0xD2,0xA6,0xAB,0xF7,0x15,0x88,0x09,0xCF,0x4F,0x3C
    };
    static const uint8_t kAesPt[16] = {
        0x32,0x43,0xF6,0xA8,0x88,0x5A,0x30,0x8D,0x31,0x31,0x98,0xA2,0xE0,0x37,0x07,0x34
    };
    static const uint8_t kAesCtExpect[16] = {
        0x39,0x25,0x84,0x1D,0x02,0xDC,0x09,0xFB,0xDC,0x11,0x85,0x97,0x19,0x6A,0x0B,0x32
    };
    uint8_t rk[176], ct[16], pt[16];
    mtk_aes128_expand_key(kAesKey, rk);
    mtk_aes128_encrypt_block(rk, kAesPt, ct);
    assert(memcmp(ct, kAesCtExpect, 16U) == 0);
    mtk_aes128_decrypt_block(rk, ct, pt);
    assert(memcmp(pt, kAesPt, 16U) == 0);

    // 4. RFC 3394 Section 4.1 128-bit KEK Key Wrap & Unwrap
    static const uint8_t kKek[16] = {
        0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F
    };
    static const uint8_t kData[16] = {
        0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xAA,0xBB,0xCC,0xDD,0xEE,0xFF
    };
    static const uint8_t kWrapExpect[24] = {
        0x1F,0xA6,0x8B,0x0A,0x81,0x12,0xB4,0x47,0xAE,0xF3,0x4B,0xD8,
        0xFB,0x5A,0x7B,0x82,0x9D,0x3E,0x86,0x23,0x71,0xD2,0xCF,0xE5
    };
    uint8_t wrapped[24] = {}, unwrapped[16] = {};
    assert(mtk_aes_key_wrap(kKek, kData, 2U, wrapped) == 0);
    assert(memcmp(wrapped, kWrapExpect, 24U) == 0);
    assert(mtk_aes_key_unwrap(kKek, wrapped, 24U, unwrapped) == 0);
    assert(memcmp(unwrapped, kData, 16U) == 0);
    wrapped[0] ^= 0x01U;
    assert(mtk_aes_key_unwrap(kKek, wrapped, 24U, unwrapped) == -74);
}

void test_wpa2_4way_and_bss_cache() {
    // Simulated WPA2-PSK 4-Way Handshake (AP <-> STA)
    uint8_t pmk[32], sta_mac[6] = { 0x02,1,2,3,4,5 }, bssid[6] = { 0xAA,0xBB,0xCC,1,2,3 };
    uint8_t snonce[32], anonce[32], gtk[16];
    for (uint8_t i = 0; i < 32U; ++i) {
        pmk[i] = static_cast<uint8_t>(0x10U + i);
        snonce[i] = static_cast<uint8_t>(0x40U + i);
        anonce[i] = static_cast<uint8_t>(0x80U + i);
    }
    for (uint8_t i = 0; i < 16U; ++i) gtk[i] = static_cast<uint8_t>(0xC0U + i);

    MtkWpa2State st{};
    mtk_wpa2_init(&st, pmk, sta_mac, bssid, snonce);

    // AP sends Msg 1
    uint8_t msg1[99] = {};
    msg1[0] = 0x01; msg1[1] = 0x03; mtk_be16_wr(msg1 + 2, 95U); msg1[4] = 0x02;
    mtk_be16_wr(msg1 + 5, MTK_EAPOL_KEY_INFO_PAIRWISE | MTK_EAPOL_KEY_INFO_ACK | 2U);
    msg1[16] = 1U;
    memcpy(msg1 + 17, anonce, 32U);

    uint8_t msg2[256] = {};
    size_t msg2_len = 0U;
    assert(mtk_wpa2_handle_eapol(&st, msg1, sizeof(msg1), msg2, sizeof(msg2), &msg2_len) == MTK_WPA2_RX_SEND_MSG2);
    assert(msg2_len == 99U + sizeof(kMtkWpa2RsnIe));
    assert(st.has_ptk == 1U && st.msg1_seen == 1U);

    // AP computes expected PTK, builds realistic Key Data:
    //   22-byte RSN IE (0x30) + 24-byte GTK KDE (0xDD) + 2-byte 0xDD/0x00 pad = 48 B (6x 8B blocks)
    uint8_t ap_ptk[48];
    mtk_wpa2_prf384(pmk, sta_mac, bssid, snonce, anonce, ap_ptk);
    assert(memcmp(ap_ptk, st.ptk, 48U) == 0);

    uint8_t kde_plain[48] = {};
    memcpy(kde_plain, kMtkWpa2RsnIe, sizeof(kMtkWpa2RsnIe)); // 22B RSN IE (0x30) first!
    kde_plain[22] = 0xDDU; kde_plain[23] = 22U;
    kde_plain[24] = 0x00U; kde_plain[25] = 0x0FU; kde_plain[26] = 0xACU; kde_plain[27] = 0x01U;
    kde_plain[28] = 2U; /* GTK key_id = 2 */
    memcpy(kde_plain + 30U, gtk, 16U);
    kde_plain[46] = 0xDDU; kde_plain[47] = 0x00U; // IEEE 802.11 padding marker

    uint8_t kde_wrapped[56] = {};
    assert(mtk_aes_key_wrap(ap_ptk + 16U, kde_plain, 6U, kde_wrapped) == 0);

    uint8_t msg3[99U + 56U] = {};
    msg3[0] = 0x01; msg3[1] = 0x03; mtk_be16_wr(msg3 + 2, sizeof(msg3) - 4U); msg3[4] = 0x02;
    mtk_be16_wr(msg3 + 5, MTK_EAPOL_KEY_INFO_PAIRWISE | MTK_EAPOL_KEY_INFO_INSTALL |
                          MTK_EAPOL_KEY_INFO_ACK | MTK_EAPOL_KEY_INFO_MIC |
                          MTK_EAPOL_KEY_INFO_SECURE | MTK_EAPOL_KEY_INFO_ENC_DATA | 2U);
    msg3[16] = 2U;
    memcpy(msg3 + 17, anonce, 32U);
    mtk_be16_wr(msg3 + 97, 56U);
    memcpy(msg3 + 99, kde_wrapped, 56U);
    uint8_t mic[20];
    mtk_hmac_sha1(ap_ptk, 16U, msg3, sizeof(msg3), mic);
    memcpy(msg3 + 81, mic, 16U);

    // Tampered Msg 3 -> BAD_MIC
    msg3[100] ^= 0xFFU;
    uint8_t msg4[256] = {};
    size_t msg4_len = 0U;
    assert(mtk_wpa2_handle_eapol(&st, msg3, sizeof(msg3), msg4, sizeof(msg4), &msg4_len) == MTK_WPA2_RX_BAD_MIC);
    msg3[100] ^= 0xFFU;

    // Valid MIC but corrupt AES Key Wrap payload -> BAD_MIC (never silently accepted!)
    uint8_t bad_wrap_msg3[sizeof(msg3)];
    memcpy(bad_wrap_msg3, msg3, sizeof(msg3));
    bad_wrap_msg3[99] ^= 0x80U;
    memset(bad_wrap_msg3 + 81, 0, 16U);
    mtk_hmac_sha1(ap_ptk, 16U, bad_wrap_msg3, sizeof(bad_wrap_msg3), mic);
    memcpy(bad_wrap_msg3 + 81, mic, 16U);
    assert(mtk_wpa2_handle_eapol(&st, bad_wrap_msg3, sizeof(bad_wrap_msg3), msg4, sizeof(msg4), &msg4_len) == MTK_WPA2_RX_BAD_MIC);
    assert(st.has_gtk == 0U);

    // Valid Msg 3 (RSN IE 0x30 followed by GTK KDE 0xDD) -> SEND_MSG4 + GTK unwrapped!
    assert(mtk_wpa2_handle_eapol(&st, msg3, sizeof(msg3), msg4, sizeof(msg4), &msg4_len) == MTK_WPA2_RX_SEND_MSG4);
    assert(msg4_len == 99U);
    assert(st.has_gtk == 1U && st.gtk_id == 2U && memcmp(st.gtk, gtk, 16U) == 0);

    // BSS cache Beacon ingestion & Apple80211 caps/scan result check
    MtkWifiBssCache cache{};
    uint8_t bcn[80] = {};
    mtk_le16_wr(bcn, 0x0080U); // Beacon
    memcpy(bcn + 16U, bssid, 6U);
    mtk_le16_wr(bcn + 32U, 100U);
    mtk_le16_wr(bcn + 34U, 0x0411U);
    size_t p = 36U;
    bcn[p++] = 0U; bcn[p++] = 6U; memcpy(bcn + p, "MyWifi", 6U); p += 6U;
    bcn[p++] = 3U; bcn[p++] = 1U; bcn[p++] = 11U;
    bcn[p++] = 7U; bcn[p++] = 3U; bcn[p++] = 'U'; bcn[p++] = 'S'; bcn[p++] = ' ';
    memcpy(bcn + p, kMtkWpa2RsnIe, sizeof(kMtkWpa2RsnIe)); p += sizeof(kMtkWpa2RsnIe);
    assert(mtk_wifi_bss_ingest_mgmt(&cache, bcn, p, 1U, -55, 1000ULL));
    assert(cache.count == 1U);
    assert(cache.entries[0].channel == 11U && cache.entries[0].is_wpa2 == 1U);
    assert(cache.entries[0].country[0] == 'U' && cache.entries[0].country[1] == 'S');

    uint8_t caps_bm[MTK_A80211_CAPS_BYTES];
    mtk_a80211_caps_fill(caps_bm);
    assert((caps_bm[22U / 8U] & (1U << (22U % 8U))) != 0U); // NAMED_SCAN
    assert((caps_bm[46U / 8U] & (1U << (46U % 8U))) != 0U); // SCAN_DONE_EVENT
}

}  // namespace

int main() {
    test_emi_pool_and_tokens();
    test_tx_cut_through_and_rx_parser();
    test_mcu_builders_and_cap_v2();
    test_crypto_rfc_vectors();
    test_wpa2_4way_and_bss_cache();
    std::printf("wifi-hw: ALL PHASE-2 TESTS PASSED\n");
    return 0;
}
