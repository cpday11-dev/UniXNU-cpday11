/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Coolpad CPDAY11 (MediaTek MT6789 / SOC2_2) Wi-Fi Runtime MCU Command & Event
 * Wire Protocol Layer.
 *
 * Pure C11 / C++20 header (0 XNU/FP deps) implementing the exact pahole-verified
 * ABI of WIFI_RAM_CODE_soc2_2_1{d|e}_1.bin from work/connsys_patches/0005.
 */
#ifndef MTK_WIFI_MCU_H
#define MTK_WIFI_MCU_H

#include "MtkWifiHw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MTK_WIFI_MAX_BSS                4U
#define MTK_WIFI_MAX_WTBL               32U
#define MTK_WIFI_WTBL_BIP_RESERVE       4U
#define MTK_WIFI_WTBL_INVALID           0xFFU

/* MCU Command IDs (SOC2_2 / gen4m CE firmware) */
enum {
    CID_BASIC_CONFIG            = 0x02U,
    CID_SCAN_REQ_V2             = 0x03U,
    CID_NIC_POWER_CTRL          = 0x04U,
    CID_POWER_SAVE_MODE         = 0x05U,
    CID_ADD_REMOVE_KEY          = 0x07U,
    CID_DEFAULT_KEY_ID          = 0x08U,
    CID_SET_RX_FILTER           = 0x0AU,
    CID_SET_DOMAIN_INFO         = 0x0FU,
    CID_BSS_ACTIVATE_CTRL       = 0x11U,
    CID_SET_BSS_INFO            = 0x12U,
    CID_UPDATE_STA_RECORD       = 0x13U,
    CID_REMOVE_STA_RECORD       = 0x14U,
    CID_PM_BSS_CREATED          = 0x15U,
    CID_PM_BSS_CONNECTED        = 0x16U,
    CID_PM_BSS_ABORT            = 0x17U,
    CID_UPDATE_BEACON_CONTENT   = 0x18U,
    CID_SET_BSS_RLM_PARAM       = 0x19U,
    CID_SCAN_CANCEL             = 0x1BU,
    CID_CH_PRIVILEGE            = 0x1CU,
    CID_UPDATE_WMM_PARMS        = 0x1DU,
    CID_TX_AMPDU                = 0x1FU,
    CID_SET_DBDC_PARMS          = 0x28U,
    CID_SET_NVRAM_SETTINGS      = 0x48U,
    CID_GET_NIC_CAPABILITY_V2   = 0x8AU,
};

/* MCU Event IDs */
enum {
    EID_ACTIVATE_STA_REC        = 0x0CU,
    EID_SCAN_DONE               = 0x0DU,
    EID_TX_DONE                 = 0x0FU,
    EID_CH_PRIVILEGE            = 0x10U,
    EID_BSS_BEACON_TIMEOUT      = 0x13U,
    EID_ADD_PKEY_DONE           = 0x24U,
    EID_NIC_CAPABILITY_V2       = 0xECU,
    EID_CMD_RESULT              = 0xFDU,
};

/* NIC Capability V2 TLV tags */
enum {
    TAG_CAP_MAC_ADDR            = 0x07U,
    TAG_CAP_PHY_CAP             = 0x08U,
    TAG_CAP_MAC_CAP             = 0x09U,
    TAG_CAP_HOST_STATUS_EMI_OFF = 0x19U,
};

typedef struct __attribute__((packed)) {
    uint16_t total_elements;
    uint8_t  rsv[2];
} MtkEvtCapV2Hdr;

typedef struct __attribute__((packed)) {
    uint32_t tag_type;
    uint32_t body_len;
} MtkCapV2ElemHdr;

typedef struct __attribute__((packed)) {
    uint8_t hw_bssid_num;
    uint8_t wmm_set;
    uint8_t wtbl_entry_num;
    uint8_t rsv;
} MtkCapMacCap;

typedef struct __attribute__((packed)) {
    uint8_t ht;
    uint8_t vht;
    uint8_t band_5g;
    uint8_t max_bw;
    uint8_t nss;
    uint8_t dbdc;
    uint8_t tx_ldpc;
    uint8_t rx_ldpc;
    uint8_t tx_stbc;
    uint8_t rx_stbc;
    uint8_t wifi_path;
    uint8_t he;
} MtkCapPhyCap;

/* CID_BASIC_CONFIG (0x02) — 12 bytes */
typedef struct __attribute__((packed)) {
    uint8_t  native_80211;
    uint8_t  assert_path;
    uint8_t  debug_level;
    uint8_t  rsv0;
    uint16_t rx_checksum;
    uint16_t tx_checksum;
    uint8_t  ctrl_segment;
    uint8_t  rsv1[3];
} MtkCmdBasicConfig;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdBasicConfig) == 12, "MtkCmdBasicConfig must be 12B");

/* CID_NIC_POWER_CTRL (0x04) — 4 bytes */
typedef struct __attribute__((packed)) {
    uint8_t power_mode; /* 0=normal, 1=power off */
    uint8_t rsv[3];
} MtkCmdNicPowerCtrl;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdNicPowerCtrl) == 4, "MtkCmdNicPowerCtrl must be 4B");

/* CID_POWER_SAVE_MODE (0x05) — 4 bytes */
typedef struct __attribute__((packed)) {
    uint8_t bss_idx;
    uint8_t ps_profile; /* 0=CAM, 1=MAX_PSP, 2=FAST_SWITCH */
    uint8_t rsv[2];
} MtkCmdPsProfile;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdPsProfile) == 4, "MtkCmdPsProfile must be 4B");

/* CID_SET_RX_FILTER (0x0A) — 68 bytes */
#define MTK_RX_FILTER_DIRECTED          (1U << 0)
#define MTK_RX_FILTER_MULTICAST         (1U << 1)
#define MTK_RX_FILTER_ALL_MULTICAST     (1U << 2)
#define MTK_RX_FILTER_BROADCAST         (1U << 3)
#define MTK_RX_FILTER_AUTH              (1U << 29)
#define MTK_RX_FILTER_ACTION            (1U << 30)

typedef struct __attribute__((packed)) {
    uint32_t filter;
    uint8_t  rsv[64];
} MtkCmdRxFilter;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdRxFilter) == 68, "MtkCmdRxFilter must be 68B");

/* CID_SET_DOMAIN_INFO (0x0F) — 56 bytes */
typedef struct __attribute__((packed)) {
    uint8_t reg_class;
    uint8_t band; /* 1=2G4, 2=5G */
    uint8_t ch_span;
    uint8_t first_ch;
    uint8_t num_ch;
    uint8_t rsv[3];
} MtkCmdSubbandInfo;

typedef struct __attribute__((packed)) {
    uint16_t          country_code;
    uint16_t          is_passive_scan;
    MtkCmdSubbandInfo subband[6];
    uint8_t           bw_2g4;
    uint8_t           bw_5g;
    uint8_t           rsv[2];
} MtkCmdSetDomainInfo;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdSetDomainInfo) == 56, "MtkCmdSetDomainInfo must be 56B");

/* CID_SCAN_REQ_V2 (0x03) — 1188 bytes (EXACT 2B hole at +894..895!) */
typedef struct __attribute__((packed)) {
    uint32_t ssid_len;
    uint8_t  ssid[32];
} MtkParamSsid;

typedef struct __attribute__((packed)) {
    uint8_t band; /* 1=2G4, 2=5G */
    uint8_t ch_num;
} MtkChannelInfo;

typedef struct __attribute__((packed)) {
    uint8_t        seq_num;
    uint8_t        bss_idx;
    uint8_t        scan_type;     /* 0=passive, 1=active */
    uint8_t        ssid_type;     /* BIT0=wildcard, BIT2=specified */
    uint8_t        ssid_num;
    uint8_t        num_probe_req;
    uint8_t        scn_func_mask;
    uint8_t        version;       /* 1 */
    MtkParamSsid   ssid[4];
    uint16_t       probe_delay_us;
    uint16_t       ch_dwell_ms;
    uint16_t       timeout_ms;
    uint8_t        ch_type;       /* 4=SPECIFIED */
    uint8_t        ch_list_num;
    MtkChannelInfo ch_list[32];
    uint16_t       ie_len;
    uint8_t        ie[600];
    uint8_t        ch_list_ext_num;
    uint8_t        ssid_ext_num;
    uint16_t       ch_min_dwell_ms;
    MtkChannelInfo ch_list_ext[32];
    uint8_t        __pad_hole_894[2];
    MtkParamSsid   ssid_ext[6];
    uint8_t        bssid[6];
    uint8_t        random_mac[6];
    uint8_t        ext_bssid[4][6];
    uint8_t        short_ssid_num;
    uint8_t        bssid_match_ch[4];
    uint8_t        bssid_match_ssid_ind[4];
    uint8_t        pad3[31];
} MtkCmdScanReqV2;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdScanReqV2) == 1188, "MtkCmdScanReqV2 must be 1188B");
MTK_WIFI_STATIC_ASSERT(offsetof(MtkCmdScanReqV2, ssid_ext) == 896, "ssid_ext must be at 896");

typedef struct __attribute__((packed)) {
    uint8_t seq_num;
    uint8_t is_ext_ch;
    uint8_t rsv[2];
} MtkCmdScanCancel;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdScanCancel) == 4, "MtkCmdScanCancel must be 4B");

/* CID_CH_PRIVILEGE (0x1C) — 24 bytes */
#define MTK_CH_PRIV_ACT_REQ             0U
#define MTK_CH_PRIV_ACT_ABORT           1U
#define MTK_CH_PRIV_REQ_JOIN            0U
#define MTK_DBDC_BAND_AUTO              4U

typedef struct __attribute__((packed)) {
    uint8_t  bss_idx;
    uint8_t  token_id;
    uint8_t  action;
    uint8_t  primary_ch;
    uint8_t  rf_sco;
    uint8_t  rf_band;
    uint8_t  rf_ch_width;
    uint8_t  rf_s1;
    uint8_t  rf_s2;
    uint8_t  req_type;
    uint8_t  dbdc_band;
    uint8_t  rsv0;
    uint32_t max_interval_ms;
    uint8_t  rsv1[8];
} MtkCmdChPrivilege;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdChPrivilege) == 24, "MtkCmdChPrivilege must be 24B");

/* CID_BSS_ACTIVATE_CTRL (0x11) — 12 bytes */
typedef struct __attribute__((packed)) {
    uint8_t bss_idx;
    uint8_t active;
    uint8_t net_type; /* 0=AIS (STA), 1=P2P/AP */
    uint8_t own_mac_idx;
    uint8_t bss_mac[6];
    uint8_t bmc_wlan_idx;
    uint8_t rsv;
} MtkCmdBssActivateCtrl;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdBssActivateCtrl) == 12, "MtkCmdBssActivateCtrl must be 12B");

/* CID_SET_BSS_RLM_PARAM (0x19) — 22 bytes */
typedef struct __attribute__((packed)) {
    uint8_t  bss_idx;
    uint8_t  rf_band;
    uint8_t  primary_ch;
    uint8_t  rf_sco;
    uint8_t  erp_protect;
    uint8_t  ht_protect;
    uint8_t  gf_op_mode;
    uint8_t  tx_rifs;
    uint16_t ht_op_info3;
    uint16_t ht_op_info2;
    uint8_t  ht_op_info1;
    uint8_t  short_preamble;
    uint8_t  short_slot;
    uint8_t  vht_cw;
    uint8_t  vht_s1;
    uint8_t  vht_s2;
    uint16_t vht_basic_mcs;
    uint8_t  tx_nss;
    uint8_t  rx_nss;
} MtkCmdBssRlmParam;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdBssRlmParam) == 22, "MtkCmdBssRlmParam must be 22B");

/* CID_SET_BSS_INFO (0x12) — 116 bytes */
#define MTK_MEDIA_CONNECTED             0U
#define MTK_MEDIA_DISCONNECTED          1U
#define MTK_OP_MODE_INFRA               0U
#define MTK_AUTH_MODE_OPEN              0U
#define MTK_AUTH_MODE_WPA2_PSK          7U
#define MTK_ENC_STATUS_DISABLED         1U
#define MTK_ENC_STATUS_CCMP             6U
#define MTK_PHY_TYPE_BIT_HR_DSSS        (1U << 0)
#define MTK_PHY_TYPE_BIT_ERP            (1U << 1)
#define MTK_PHY_TYPE_BIT_OFDM           (1U << 3)
#define MTK_PHY_TYPE_BIT_HT             (1U << 4)
#define MTK_PHY_TYPE_BIT_VHT            (1U << 5)
#define MTK_RATE_SET_2G                 0x3FCFU
#define MTK_RATE_SET_5G                 0x3FC0U
#define MTK_BASIC_RATE_SET_2G           0x000FU
#define MTK_BASIC_RATE_SET_5G           0x0540U

typedef struct __attribute__((packed)) {
    uint8_t           bss_idx;
    uint8_t           conn_state;
    uint8_t           op_mode;
    uint8_t           ssid_len;
    uint8_t           ssid[32];
    uint8_t           bssid[6];
    uint8_t           is_qbss;
    uint8_t           version;
    uint16_t          op_rate_set;
    uint16_t          basic_rate_set;
    uint8_t           ap_sta_rec_idx;
    uint8_t           pad0;
    uint16_t          default_fixed_rate;
    uint8_t           non_ht_basic_phy;
    uint8_t           auth_mode;
    uint8_t           enc_status;
    uint8_t           phy_type_set;
    uint8_t           wapi_mode;
    uint8_t           is_ap_mode;
    uint8_t           bmc_wlan_idx;
    uint8_t           hidden_ssid_mode;
    uint8_t           disconnect_detect_th;
    uint8_t           iot_ap_act;
    uint8_t           pad1[2];
    uint32_t          priv_data;
    MtkCmdBssRlmParam rlm;
    uint8_t           dbdc_band;
    uint8_t           wmm_set;
    uint8_t           dbdc_action;
    uint8_t           nss;
    uint8_t           pad2[2];
    uint8_t           he_op_params[3];
    uint8_t           bss_color;
    uint16_t          he_basic_mcs;
    uint8_t           max_bssid_ind;
    uint8_t           mbssid_idx;
    uint8_t           pad3[12];
} MtkCmdSetBssInfo;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdSetBssInfo) == 116, "MtkCmdSetBssInfo must be 116B");

/* CID_UPDATE_STA_RECORD (0x13) — 168 bytes (EXACT 2B hole at +78..79!) */
#define MTK_STA_TYPE_LEGACY_AP          0x41U
#define MTK_STA_STATE_1                 0U
#define MTK_STA_STATE_2                 1U
#define MTK_STA_STATE_3                 2U

typedef struct __attribute__((packed)) {
    uint8_t  sta_idx;
    uint8_t  sta_type;
    uint8_t  mac_addr[6];
    uint16_t assoc_id;
    uint16_t listen_interval;
    uint8_t  bss_idx;
    uint8_t  desired_phy_type_set;
    uint16_t desired_non_ht_rate_set;
    uint16_t bss_basic_rate_set;
    uint8_t  is_qos;
    uint8_t  is_uapsd;
    uint8_t  sta_state;
    uint8_t  mcs_set;
    uint8_t  sup_mcs32;
    uint8_t  version;
    uint8_t  rx_mcs_bitmask[10];
    uint16_t rx_highest_rate;
    uint32_t tx_rate_info;
    uint16_t ht_cap_info;
    uint16_t ht_ext_cap;
    uint32_t tx_bf_cap;
    uint8_t  ampdu_param;
    uint8_t  asel_cap;
    uint8_t  rcpi;
    uint8_t  need_resp;
    uint8_t  uapsd_ac;
    uint8_t  uapsd_sp;
    uint8_t  wlan_idx;
    uint8_t  bmc_wlan_idx;
    uint32_t vht_cap_info;
    uint16_t vht_rx_mcs_map;
    uint16_t vht_rx_highest_rate;
    uint16_t vht_tx_mcs_map;
    uint16_t vht_tx_highest_rate;
    uint8_t  rts_policy;
    uint8_t  vht_op_mode;
    uint8_t  traffic_data_type;
    uint8_t  tx_gf_mode;
    uint8_t  tx_sgi_mode;
    uint8_t  tx_stbc_mode;
    uint16_t default_fixed_rate;
    uint8_t  tx_ampdu;
    uint8_t  rx_ampdu;
    uint8_t  __pad_hole_78[2];
    uint32_t fixed_phy_rate;
    uint16_t max_link_speed;
    uint16_t min_link_speed;
    uint32_t flags;
    uint8_t  tx_ba_size;
    uint8_t  rx_ba_size;
    uint8_t  ba_rsv[2];
    uint16_t pfmu_id;
    uint8_t  su_mu;
    uint8_t  etxbf_cap;
    uint8_t  txbf_rsv[25];
    uint8_t  pad1[3];
    uint8_t  tx_amsdu_in_ampdu;
    uint8_t  rx_amsdu_in_ampdu;
    uint8_t  pad2[2];
    uint32_t tx_max_amsdu_in_ampdu_len;
    uint8_t  pad4[32];
} MtkCmdUpdateStaRecord;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdUpdateStaRecord) == 168, "MtkCmdUpdateStaRecord must be 168B");
MTK_WIFI_STATIC_ASSERT(offsetof(MtkCmdUpdateStaRecord, fixed_phy_rate) == 80, "fixed_phy_rate at 80");

typedef struct __attribute__((packed)) {
    uint8_t action_type; /* 0=STA, 1=BSS */
    uint8_t sta_idx;
    uint8_t bss_idx;
    uint8_t rsv;
} MtkCmdRemoveStaRecord;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdRemoveStaRecord) == 4, "MtkCmdRemoveStaRecord must be 4B");

typedef struct __attribute__((packed)) {
    uint8_t  bss_idx;
    uint8_t  dtim_period;
    uint16_t assoc_id;
    uint16_t beacon_interval;
    uint16_t atim_window;
    uint8_t  is_uapsd;
    uint8_t  bmp_delivery_ac;
    uint8_t  bmp_trigger_ac;
    uint8_t  rsv;
} MtkCmdPmBssConnected;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdPmBssConnected) == 12, "MtkCmdPmBssConnected must be 12B");

typedef struct __attribute__((packed)) {
    uint8_t bss_idx;
    uint8_t rsv[3];
} MtkCmdPmBssAbort;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdPmBssAbort) == 4, "MtkCmdPmBssAbort must be 4B");

typedef struct __attribute__((packed)) {
    uint16_t cw_min;
    uint16_t cw_max;
    uint16_t txop_limit;
    uint16_t aifsn;
    uint8_t  guard_time;
    uint8_t  is_acm;
} MtkAcQueParms;

typedef struct __attribute__((packed)) {
    MtkAcQueParms ac[4];
    uint8_t       bss_idx;
    uint8_t       is_qbss;
    uint8_t       wmm_set;
    uint8_t       rsv;
} MtkCmdUpdateWmmParms;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdUpdateWmmParms) == 44, "MtkCmdUpdateWmmParms must be 44B");

typedef struct __attribute__((packed)) {
    uint8_t  dbdc_en;
    uint8_t  wmm_band_bitmap;
    uint8_t  update_next_ch_req;
    uint8_t  pad0;
    uint8_t  cmd_ver;
    uint8_t  pad1;
    uint16_t cmd_len;
    uint8_t  primary_ch;
    uint8_t  wmm_que_idx;
    uint8_t  pad2[26];
} MtkCmdDbdcSetting;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdDbdcSetting) == 36, "MtkCmdDbdcSetting must be 36B");

/* CID_ADD_REMOVE_KEY (0x07) — 64 bytes */
enum {
    MTK_CIPHER_NONE     = 0U,
    MTK_CIPHER_WEP40    = 1U,
    MTK_CIPHER_TKIP     = 2U,
    MTK_CIPHER_CCMP     = 4U,
    MTK_CIPHER_WEP104   = 5U,
    MTK_CIPHER_BIP      = 6U,
    MTK_CIPHER_CCMP_256 = 10U,
    MTK_CIPHER_GCMP_128 = 11U,
    MTK_CIPHER_GCMP_256 = 12U,
};

typedef struct __attribute__((packed)) {
    uint8_t add_remove;       /* 1=Add, 0=Remove */
    uint8_t tx_key;
    uint8_t key_type;         /* 1=Pairwise, 0=Group */
    uint8_t is_authenticator;
    uint8_t peer_addr[6];
    uint8_t bss_idx;
    uint8_t alg_id;
    uint8_t key_id;           /* BIP 4/5 MUST remap to 3 */
    uint8_t key_len;
    uint8_t wlan_idx;         /* BIP MUST use bss_idx (0..3) */
    uint8_t mgmt_protection;
    uint8_t key_material[32];
    uint8_t key_rsc[16];
} MtkCmdKey;
MTK_WIFI_STATIC_ASSERT(sizeof(MtkCmdKey) == 64, "MtkCmdKey must be 64B");

typedef struct __attribute__((packed)) {
    uint8_t mac_addr[6];
    uint8_t sta_rec_idx;
    uint8_t bss_idx;
} MtkEvtActivateStaRec;

typedef struct __attribute__((packed)) {
    uint8_t bss_idx;
    uint8_t rsv;
    uint8_t sta_addr[6];
} MtkEvtAddPkeyDone;

typedef struct __attribute__((packed)) {
    uint8_t bss_idx;
    uint8_t reason_code;
    uint8_t rsv[2];
} MtkEvtBssBcnTimeout;

typedef struct {
    uint8_t  mac_addr[6];
    uint8_t  has_mac;
    uint8_t  hw_bssid_num;
    uint8_t  wmm_set_num;
    uint8_t  wtbl_entry_num;
    uint8_t  default_wlan_idx;
    uint8_t  cap_vht;
    uint8_t  cap_5g;
    uint32_t host_status_emi_off;
} MtkWifiCaps;

/* =========================================================================
 * Pure C11 MCU Packet Builders & Parsers
 * ========================================================================= */
static inline size_t mtk_wifi_mcu_build_cmd(uint8_t *out, size_t cap, uint8_t cid,
                                            bool set_cmd, uint8_t seq,
                                            const void *payload, size_t payload_len) {
    const size_t raw_total = sizeof(MtkWifiCmdHdr) + payload_len;
    const size_t total = (raw_total + 3U) & ~(size_t)3U;
    if (!out || total > cap || total > MTK_WIFI_CMD_BUF_SIZE) return 0U;
    memset(out, 0, total);
    MtkWifiCmdHdr *hdr = (MtkWifiCmdHdr *)(void *)out;
    hdr->hw_tx_byte_count = (uint16_t)total;
    hdr->hw_pq_id = WIFI_CMD_PQ_ID;
    hdr->hw_hdr_fmt = WIFI_CMD_PKT_TYPE_ID;
    hdr->hw_pkt_ft = TXD_PKT_FT_CMD;
    hdr->length = (uint16_t)(total - 32U);
    hdr->cid = cid;
    hdr->pkt_type_id = WIFI_CMD_PKT_TYPE_ID;
    hdr->set_query = set_cmd ? 1U : 0U;
    hdr->seq_num = seq;
    hdr->s2d_index = WIFI_CMD_S2D_H2N_H2C;
    if (payload_len > 0U && payload) memcpy(out + sizeof(MtkWifiCmdHdr), payload, payload_len);
    return total;
}

static inline void mtk_wifi_parse_cap_v2(const uint8_t *buf, size_t len, MtkWifiCaps *caps) {
    memset(caps, 0, sizeof(*caps));
    caps->hw_bssid_num = MTK_WIFI_MAX_BSS;
    caps->wmm_set_num = 2U;
    caps->wtbl_entry_num = MTK_WIFI_MAX_WTBL;
    caps->cap_vht = 1U;
    caps->cap_5g = 1U;
    caps->default_wlan_idx = MTK_WIFI_MAX_WTBL - 1U;

    if (!buf || len < sizeof(MtkEvtCapV2Hdr)) return;
    const MtkEvtCapV2Hdr *hdr = (const MtkEvtCapV2Hdr *)(const void *)buf;
    const uint16_t cnt = hdr->total_elements;
    size_t off = sizeof(*hdr);

    for (uint16_t i = 0; i < cnt && off + sizeof(MtkCapV2ElemHdr) <= len; ++i) {
        const MtkCapV2ElemHdr *el = (const MtkCapV2ElemHdr *)(const void *)(buf + off);
        const uint32_t tag = el->tag_type;
        const uint32_t blen = el->body_len;
        if (blen > len - (off + sizeof(*el))) break;
        const uint8_t *b = buf + off + sizeof(*el);

        if (tag == TAG_CAP_MAC_ADDR && blen >= 6U && mtk_wifi_mac_is_valid_unicast(b)) {
            memcpy(caps->mac_addr, b, 6U);
            caps->has_mac = 1U;
        } else if (tag == TAG_CAP_PHY_CAP && blen >= sizeof(MtkCapPhyCap)) {
            const MtkCapPhyCap *p = (const MtkCapPhyCap *)(const void *)b;
            caps->cap_vht = (p->vht != 0U) ? 1U : 0U;
            caps->cap_5g = (p->band_5g != 0U) ? 1U : 0U;
        } else if (tag == TAG_CAP_MAC_CAP && blen >= sizeof(MtkCapMacCap)) {
            const MtkCapMacCap *m = (const MtkCapMacCap *)(const void *)b;
            if (m->hw_bssid_num != 0U) {
                caps->hw_bssid_num = (m->hw_bssid_num < MTK_WIFI_MAX_BSS)
                                         ? m->hw_bssid_num
                                         : (uint8_t)MTK_WIFI_MAX_BSS;
            }
            if (m->wmm_set != 0U) caps->wmm_set_num = m->wmm_set;
            if (m->wtbl_entry_num != 0U) {
                caps->wtbl_entry_num = (m->wtbl_entry_num < MTK_WIFI_MAX_WTBL)
                                           ? m->wtbl_entry_num
                                           : (uint8_t)MTK_WIFI_MAX_WTBL;
            }
        } else if (tag == TAG_CAP_HOST_STATUS_EMI_OFF && blen >= 4U) {
            uint32_t v = 0U;
            memcpy(&v, b, 4U);
            caps->host_status_emi_off = v;
        }
        off += sizeof(*el) + blen;
    }
    caps->default_wlan_idx = (uint8_t)(caps->wtbl_entry_num - 1U);
}

static inline void mtk_wifi_build_domain_default(MtkCmdSetDomainInfo *dom) {
    memset(dom, 0, sizeof(*dom));
    dom->country_code = (uint16_t)(((uint16_t)'0' << 8) | (uint16_t)'0');
    dom->subband[0].band = 1U; dom->subband[0].ch_span = 1U; dom->subband[0].first_ch = 1U;   dom->subband[0].num_ch = 13U;
    dom->subband[1].band = 2U; dom->subband[1].ch_span = 4U; dom->subband[1].first_ch = 36U;  dom->subband[1].num_ch = 4U;
    dom->subband[2].band = 2U; dom->subband[2].ch_span = 4U; dom->subband[2].first_ch = 52U;  dom->subband[2].num_ch = 4U;
    dom->subband[3].band = 2U; dom->subband[3].ch_span = 4U; dom->subband[3].first_ch = 100U; dom->subband[3].num_ch = 12U;
    dom->subband[4].band = 2U; dom->subband[4].ch_span = 4U; dom->subband[4].first_ch = 149U; dom->subband[4].num_ch = 5U;
}

static inline void mtk_wifi_build_scan_req(MtkCmdScanReqV2 *cmd, uint8_t seq, uint8_t bss_idx,
                                           const uint8_t *ssid, uint8_t ssid_len,
                                           const uint16_t *channels, uint32_t n_channels) {
    memset(cmd, 0, sizeof(*cmd));
    cmd->seq_num = seq;
    cmd->bss_idx = bss_idx;
    cmd->scan_type = 1U; /* Active scan */
    cmd->num_probe_req = 2U;
    cmd->version = 1U;
    cmd->ch_type = 4U; /* SPECIFIED */
    memset(cmd->bssid, 0xFF, 6U);

    if (ssid && ssid_len > 0U && ssid_len <= 32U) {
        cmd->ssid_type = (1U << 2) | (1U << 0); /* specified + wildcard */
        cmd->ssid[0].ssid_len = ssid_len;
        memcpy(cmd->ssid[0].ssid, ssid, ssid_len);
        cmd->ssid_num = 1U;
    } else {
        cmd->ssid_type = (1U << 0); /* wildcard */
    }

    for (uint32_t i = 0U; i < n_channels && i < 64U; ++i) {
        const uint16_t ch = channels[i];
        MtkChannelInfo *dst = (i < 32U) ? &cmd->ch_list[i] : &cmd->ch_list_ext[i - 32U];
        dst->band = (ch >= 36U) ? 2U : 1U;
        dst->ch_num = (uint8_t)ch;
        if (i < 32U) cmd->ch_list_num++;
        else cmd->ch_list_ext_num++;
    }
}

static inline void mtk_wifi_build_bss_info(MtkCmdSetBssInfo *cmd, uint8_t bss_idx,
                                           bool connected, uint8_t ch, bool wpa2,
                                           uint8_t ap_sta_idx, uint8_t bmc_wlan_idx,
                                           const uint8_t *ssid, uint8_t ssid_len,
                                           const uint8_t bssid[6]) {
    const bool is_5g = (ch >= 36U);
    memset(cmd, 0, sizeof(*cmd));
    cmd->bss_idx = bss_idx;
    cmd->conn_state = (uint8_t)(connected ? MTK_MEDIA_CONNECTED : MTK_MEDIA_DISCONNECTED);
    cmd->op_mode = MTK_OP_MODE_INFRA;
    if (ssid && ssid_len > 0U && ssid_len <= 32U) {
        cmd->ssid_len = ssid_len;
        memcpy(cmd->ssid, ssid, ssid_len);
    }
    if (bssid) memcpy(cmd->bssid, bssid, 6U);
    cmd->is_qbss = 1U;
    cmd->op_rate_set = (uint16_t)(is_5g ? MTK_RATE_SET_5G : MTK_RATE_SET_2G);
    cmd->basic_rate_set = (uint16_t)(is_5g ? MTK_BASIC_RATE_SET_5G : MTK_BASIC_RATE_SET_2G);
    cmd->ap_sta_rec_idx = ap_sta_idx;
    cmd->default_fixed_rate = (uint16_t)(is_5g ? TXD_RATE_OFDM_6M : TXD_RATE_CCK_1M);
    cmd->non_ht_basic_phy = (uint8_t)(is_5g ? 3U : 1U);
    cmd->auth_mode = (uint8_t)(wpa2 ? MTK_AUTH_MODE_WPA2_PSK : MTK_AUTH_MODE_OPEN);
    cmd->enc_status = (uint8_t)(wpa2 ? MTK_ENC_STATUS_CCMP : MTK_ENC_STATUS_DISABLED);
    cmd->phy_type_set = (uint8_t)(is_5g
                                      ? (MTK_PHY_TYPE_BIT_OFDM | MTK_PHY_TYPE_BIT_HT)
                                      : (MTK_PHY_TYPE_BIT_HR_DSSS | MTK_PHY_TYPE_BIT_ERP |
                                         MTK_PHY_TYPE_BIT_HT));
    cmd->bmc_wlan_idx = bmc_wlan_idx;
    cmd->disconnect_detect_th = 20U;
    cmd->rlm.bss_idx = bss_idx;
    cmd->rlm.rf_band = (uint8_t)(is_5g ? 2U : 1U);
    cmd->rlm.primary_ch = (ch != 0U) ? ch : 1U;
    cmd->rlm.short_slot = 1U;
    cmd->rlm.vht_basic_mcs = (uint16_t)(is_5g ? MTK_BASIC_RATE_SET_5G : MTK_BASIC_RATE_SET_2G);
    cmd->rlm.tx_nss = 1U;
    cmd->rlm.rx_nss = 1U;
    cmd->dbdc_band = MTK_DBDC_BAND_AUTO;
    cmd->wmm_set = 0U;
    cmd->nss = 1U;
}

static inline void mtk_wifi_build_sta_record(MtkCmdUpdateStaRecord *cmd, uint8_t bss_idx,
                                             uint8_t sta_idx, uint8_t wlan_idx,
                                             const uint8_t ap_mac[6], uint16_t aid,
                                             uint8_t ch, uint8_t sta_state) {
    const bool is_5g = (ch >= 36U);
    memset(cmd, 0, sizeof(*cmd));
    cmd->sta_idx = sta_idx;
    cmd->sta_type = MTK_STA_TYPE_LEGACY_AP;
    if (ap_mac) memcpy(cmd->mac_addr, ap_mac, 6U);
    cmd->assoc_id = aid;
    cmd->listen_interval = 10U;
    cmd->bss_idx = bss_idx;
    cmd->desired_phy_type_set = (uint8_t)(is_5g
                                              ? (MTK_PHY_TYPE_BIT_OFDM | MTK_PHY_TYPE_BIT_HT)
                                              : (MTK_PHY_TYPE_BIT_HR_DSSS | MTK_PHY_TYPE_BIT_ERP |
                                                 MTK_PHY_TYPE_BIT_HT));
    cmd->desired_non_ht_rate_set = (uint16_t)(is_5g ? MTK_RATE_SET_5G : MTK_RATE_SET_2G);
    cmd->bss_basic_rate_set = (uint16_t)(is_5g ? MTK_BASIC_RATE_SET_5G : MTK_BASIC_RATE_SET_2G);
    cmd->is_qos = 1U;
    cmd->sta_state = sta_state;
    cmd->rcpi = 140U;
    cmd->need_resp = 1U;
    cmd->wlan_idx = wlan_idx;
    cmd->bmc_wlan_idx = MTK_WIFI_WTBL_INVALID;
    cmd->rts_policy = 3U;
    cmd->default_fixed_rate = (uint16_t)(is_5g ? TXD_RATE_OFDM_6M : TXD_RATE_CCK_1M);
    cmd->pfmu_id = 0xFFFFU;
}

static inline void mtk_wifi_build_ccmp_key(MtkCmdKey *cmd, bool add, bool pairwise,
                                           uint8_t bss_idx, uint8_t wlan_idx, uint8_t key_id,
                                           const uint8_t peer_mac[6], const uint8_t key[16]) {
    memset(cmd, 0, sizeof(*cmd));
    cmd->add_remove = (uint8_t)(add ? 1U : 0U);
    cmd->key_type = (uint8_t)(pairwise ? 1U : 0U);
    cmd->tx_key = (uint8_t)(pairwise ? 1U : 0U);
    cmd->bss_idx = bss_idx;
    cmd->alg_id = MTK_CIPHER_CCMP;
    cmd->key_id = key_id;
    cmd->wlan_idx = wlan_idx;
    if (peer_mac) memcpy(cmd->peer_addr, peer_mac, 6U);
    cmd->key_len = 16U;
    if (add && key) memcpy(cmd->key_material, key, 16U);
}

static inline void mtk_wifi_build_default_wmm(MtkCmdUpdateWmmParms *cmd, uint8_t bss_idx) {
    memset(cmd, 0, sizeof(*cmd));
    /* Standard EDCA defaults: 0=BE, 1=BK, 2=VI, 3=VO */
    cmd->ac[0].cw_min = 15U; cmd->ac[0].cw_max = 1023U; cmd->ac[0].aifsn = 3U; cmd->ac[0].txop_limit = 0U;
    cmd->ac[1].cw_min = 15U; cmd->ac[1].cw_max = 1023U; cmd->ac[1].aifsn = 7U; cmd->ac[1].txop_limit = 0U;
    cmd->ac[2].cw_min = 7U;  cmd->ac[2].cw_max = 15U;   cmd->ac[2].aifsn = 2U; cmd->ac[2].txop_limit = 94U;
    cmd->ac[3].cw_min = 3U;  cmd->ac[3].cw_max = 7U;    cmd->ac[3].aifsn = 2U; cmd->ac[3].txop_limit = 47U;
    cmd->bss_idx = bss_idx;
    cmd->is_qbss = 1U;
    cmd->wmm_set = 0U;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_WIFI_MCU_H */
