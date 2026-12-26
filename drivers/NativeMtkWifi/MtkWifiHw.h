/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Coolpad CPDAY11 (MediaTek MT6789 / SOC2_2 / CONNAC1x) Wi-Fi Hardware Layer.
 *
 * Pure C11 / C++20 header with zero XNU dependencies and zero floating-point
 * arithmetic (-mgeneral-regs-only safe) so host ASan/UBSan tests exercise:
 *   - 6 MiB EMI MPU Region 18 (0xBE000000) DMA pool bump allocator
 *   - Low-Power Ownership handshake (CONN_HIF_ON_LPCTL 0x07000)
 *   - DMASHDL & WPDMA ring initialization, TX raw/cut-through submit, RX poll
 *   - MSDU cut-through token pool (1536 x 1600B bounce buffers)
 *   - WIFI_RAM_CODE_soc2_2_1{d|e}_1.bin trailer parser & INIT FWDL builders
 *   - Deterministic MAC address derivation (NVRAM +0x004 or FNV-1a chip-id)
 *
 * Verified against MT6789 Linux 7.4 mainline Wi-Fi driver (work/connsys_patches/0005).
 */
#ifndef MTK_WIFI_HW_H
#define MTK_WIFI_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
#define MTK_WIFI_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define MTK_WIFI_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* =========================================================================
 * MT6789 Wi-Fi AXI MMIO Aperture (wifi@18000000, 1 MiB) & GIC SPI 409
 * ========================================================================= */
#define MTK_WF_AXI_PHYS                 0x18000000ULL
#define MTK_WF_AXI_SIZE                 0x00100000U
#define MTK_WF_GIC_SPI                  409U

#define MTK_WF_MCU_CFG_BASE             0x00002000U
#define MTK_WF_PDMA_BASE                0x00004000U
#define MTK_WF_DMASHDL_BASE             0x00006000U
#define MTK_WF_HIF_ON_BASE              0x00007000U
#define MTK_WF_TOP_MISC_ON_BASE         0x000C1000U

/* CONN_HIF_ON (HOST_CSR, 0x07000) — only block accessible while FW owns chip */
#define WF_HIF_ON_LPCTL                 (MTK_WF_HIF_ON_BASE + 0x000U)
#define WF_LPCTL_HOST_SET_OWN           (1U << 0) /* W1: give FW own; R: 1=FW own */
#define WF_LPCTL_HOST_CLR_OWN           (1U << 1) /* W1: request driver own */
#define WF_HIF_ON_IRQ_STAT              (MTK_WF_HIF_ON_BASE + 0x004U)
#define WF_HIF_ON_IRQ_ENA               (MTK_WF_HIF_ON_BASE + 0x008U)
#define WF_HIF_ON_DBGCR01               (MTK_WF_HIF_ON_BASE + 0x104U)

/* CONN_CFG_ON_CONN_ON_MISC (SW_SYNC0, bus 0xC1140) */
#define WF_CONN_ON_MISC                 (MTK_WF_TOP_MISC_ON_BASE + 0x140U)
#define WF_CONN_ON_MISC_READY_MASK      (0x3U << 1)

/* WPDMA (0x04000) */
#define WF_CONN_DUMMY_CR                (MTK_WF_PDMA_BASE + 0x0A8U)
#define WF_DUMMY_RESET_VAL              0x0FU
#define WF_DUMMY_MAGIC_VAL              0x13U

#define WF_CONN_HIF_RST                 (MTK_WF_PDMA_BASE + 0x100U)
#define WF_HOST2MCU_SW_INT_SET          (MTK_WF_PDMA_BASE + 0x108U)
#define WF_PDMA_SLP_PROT                (MTK_WF_PDMA_BASE + 0x154U)
#define WF_PDMA_SLP_PROT_EN             (1U << 0)
#define WF_PDMA_SLP_PROT_RDY            (1U << 16)
#define WF_PDMA_APSRC_ACK_LOCK          (MTK_WF_PDMA_BASE + 0x160U)
#define WF_MCU2HOST_SW_INT_STA          (MTK_WF_PDMA_BASE + 0x1F0U)
#define WF_MCU2HOST_SW_INT_ENA          (MTK_WF_PDMA_BASE + 0x1F4U)
#define WF_MCU2HOST_ERR_MASK            0x0000003CU

#define WF_WPDMA_INT_STA                (MTK_WF_PDMA_BASE + 0x200U)
#define WF_WPDMA_INT_MSK                (MTK_WF_PDMA_BASE + 0x204U)
#define WF_INT_RX_DONE_0                (1U << 0)
#define WF_INT_RX_DONE_1                (1U << 1)
#define WF_INT_TX_DONE_0                (1U << 4)
#define WF_INT_TX_DONE_1                (1U << 5)
#define WF_INT_TX_DONE_3                (1U << 7)
#define WF_INT_TX_DONE_15               (1U << 19)
#define WF_INT_MCU2HOST_SW              (1U << 29)
#define WF_INT_ALL_MASK                 (WF_INT_RX_DONE_0 | WF_INT_RX_DONE_1 | \
                                         WF_INT_TX_DONE_0 | WF_INT_TX_DONE_1 | \
                                         WF_INT_TX_DONE_3 | WF_INT_TX_DONE_15 | \
                                         WF_INT_MCU2HOST_SW)

#define WF_WPDMA_GLO_CFG                (MTK_WF_PDMA_BASE + 0x208U)
#define WF_GLO_TX_DMA_EN                (1U << 0)
#define WF_GLO_TX_DMA_BUSY              (1U << 1)
#define WF_GLO_RX_DMA_EN                (1U << 2)
#define WF_GLO_RX_DMA_BUSY              (1U << 3)
#define WF_GLO_BT_SIZE_MASK             (3U << 4)
#define WF_GLO_BT_SIZE_3                (3U << 4)
#define WF_GLO_TX_WB_DDONE              (1U << 6)
#define WF_GLO_BYPASS_DMASHDL_TX3       (1U << 9)
#define WF_GLO_MULTI_DMA_MASK           (3U << 10)
#define WF_GLO_MULTI_DMA_2              (2U << 10)
#define WF_GLO_FIFO_LITTLE_ENDIAN       (1U << 12)
#define WF_GLO_ADDR_EXT_EN              (1U << 26)
#define WF_GLO_CLK_GATE_DIS             (1U << 30)

#define WF_WPDMA_RST_PTR                (MTK_WF_PDMA_BASE + 0x20CU)
#define WF_WPDMA_PAUSE_TX_Q             (MTK_WF_PDMA_BASE + 0x224U)
#define WF_WPDMA_PAUSE_RX_Q_TH10        (MTK_WF_PDMA_BASE + 0x260U)
#define WF_WPDMA_PAUSE_RX_Q_TH32        (MTK_WF_PDMA_BASE + 0x264U)

/* Ring register banks (stride 0x10 per HW ring index) */
#define WF_TX_RING_BASE(hw)             (MTK_WF_PDMA_BASE + 0x300U + (uint32_t)(hw) * 0x10U)
#define WF_RX_RING_BASE(hw)             (MTK_WF_PDMA_BASE + 0x400U + (uint32_t)(hw) * 0x10U)
#define WF_RING_CTRL0_BASE              0x00U
#define WF_RING_CTRL1_CNT               0x04U
#define WF_RING_CTRL2_CIDX              0x08U
#define WF_RING_CTRL3_DIDX              0x0CU
#define WF_TX_RING_EXT(hw)              (MTK_WF_PDMA_BASE + 0x500U + (uint32_t)(hw) * 0x04U)
#define WF_RX_RING_EXT(hw)              (MTK_WF_PDMA_BASE + 0x580U + (uint32_t)(hw) * 0x04U)

/* SOC2_1X1 HW ring indices */
#define WF_HW_TX_RING_DATA0             0U
#define WF_HW_TX_RING_DATA1             1U
#define WF_HW_TX_RING_FWDL              3U
#define WF_HW_TX_RING_CMD               15U
#define WF_HW_RX_RING_DATA              0U
#define WF_HW_RX_RING_EVT               1U

/* DMASHDL (0x06000) */
#define WF_DMASHDL_REFILL_CTRL          (MTK_WF_DMASHDL_BASE + 0x010U)
#define WF_DMASHDL_PKT_MAX_SIZE         (MTK_WF_DMASHDL_BASE + 0x01CU)
#define WF_DMASHDL_GROUP_CTRL(g)        (MTK_WF_DMASHDL_BASE + 0x020U + (uint32_t)(g) * 4U)
#define WF_DMASHDL_Q_MAP0               (MTK_WF_DMASHDL_BASE + 0x0D0U)

/* 6 MiB EMI MPU Region 18 pool sizing (fits cleanly inside 0x600000 = 6144 KiB) */
#define MTK_WIFI_EMI_POOL_PHYS          0xBE000000ULL
#define MTK_WIFI_EMI_POOL_SIZE          0x00600000U
#define MTK_WIFI_EMI_POOL_MIN_SIZE      0x005A0000U

#define MTK_WIFI_TX_RING_SIZE           512U
#define MTK_WIFI_RX0_RING_SIZE          512U
#define MTK_WIFI_RX1_RING_SIZE          16U
#define MTK_WIFI_CMD_BUF_SIZE           4096U
#define MTK_WIFI_RX0_BUF_SIZE           2352U
#define MTK_WIFI_RX1_BUF_SIZE           3840U
#define MTK_WIFI_MSDU_TOKEN_NUM         1536U
#define MTK_WIFI_MSDU_BUF_SIZE          1600U
#define MTK_WIFI_NVRAM_SIZE             2048U
#define MTK_WIFI_NVRAM_MAC_OFF          0x004U

enum {
    MTK_TXQ_DATA0 = 0U,
    MTK_TXQ_DATA1 = 1U,
    MTK_TXQ_CMD   = 2U,
    MTK_TXQ_FWDL  = 3U,
    MTK_TXQ_NUM   = 4U,
};

/* =========================================================================
 * Packed Hardware Descriptors & Firmware Download / MCU Wire Structures
 * ========================================================================= */
typedef struct __attribute__((packed)) {
    uint32_t sdp0;
    uint32_t ctrl;     /* [13:0] sdl1, [14] ls1, [15] burst, [29:16] sdl0, [30] ls0, [31] ddone */
    uint32_t sdp1;
    uint16_t sdp0_ext;
    uint16_t sdp1_ext;
} MtkPdmaTxd;

typedef struct __attribute__((packed)) {
    uint32_t sdp0;
    uint32_t ctrl;     /* [29:16] sdl0, [30] ls0, [31] ddone */
    uint32_t sdp1;     /* [3:0] sdp0_ext PA[35:32] */
    uint32_t rxinfo;
} MtkPdmaRxd;

MTK_WIFI_STATIC_ASSERT(sizeof(MtkPdmaTxd) == 16, "MtkPdmaTxd must be 16B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkPdmaRxd) == 16, "MtkPdmaRxd must be 16B");

#define PDMA_TXD_SDL0_SHIFT             16U
#define PDMA_TXD_SDL0_MASK              (0x3FFFU << 16)
#define PDMA_TXD_LS0                    (1U << 30)
#define PDMA_TXD_DDONE                  (1U << 31)

#define PDMA_RXD_SDL0_SHIFT             16U
#define PDMA_RXD_SDL0_MASK              (0x3FFFU << 16)
#define PDMA_RXD_LS0                    (1U << 30)
#define PDMA_RXD_DDONE                  (1U << 31)

typedef struct __attribute__((packed)) {
    uint16_t tx_byte_count;
    uint8_t  ether_offset;
    uint8_t  port_queue;
    uint8_t  wlan_idx;
    uint8_t  hdr_format;
    uint8_t  hdr_pad;
    uint8_t  own_mac;
    uint8_t  type_subtype;
    uint8_t  frag;
    uint8_t  rem_tx_time;
    uint8_t  pwr_opt;
    uint16_t tx_ctrl;
    uint16_t sn;
    uint32_t pn1;
    uint8_t  pid;
    uint8_t  tx_status;
    uint16_t pn2;
    uint16_t ant_id;
    uint16_t fixed_rate;
    uint16_t sw_tx_time;
    uint16_t pse_fid;
} MtkMacTxd;

typedef struct __attribute__((packed)) {
    uint32_t ptr0;
    uint16_t len0;
    uint16_t len1;
    uint32_t ptr1;
} MtkTxdPtrLen;

typedef struct __attribute__((packed)) {
    uint16_t     msdu_id[4];
    MtkTxdPtrLen ptr_len[2];
} MtkConnacAppend;

typedef struct __attribute__((packed)) {
    uint16_t rx_byte_count;
    uint16_t pkt_type;
    uint8_t  match_pkt;
    uint8_t  chan_freq;
    uint8_t  hdr_len;
    uint8_t  bssid_pf;
    uint8_t  wlan_idx;
    uint8_t  tid_sec_mode;
    uint16_t status_flag;
    uint32_t pf_info;
    uint32_t pf_info2;
} MtkMacRxd;

typedef struct __attribute__((packed)) {
    uint16_t frame_ctl;
    uint8_t  ta[6];
    uint16_t seq_frag;
    uint16_t qos;
    uint32_t htc;
} MtkRxStsGroup4;

typedef struct __attribute__((packed)) {
    uint8_t  pn[16];
} MtkRxStsGroup1;

typedef struct __attribute__((packed)) {
    uint32_t timestamp;
    uint32_t crc;
} MtkRxStsGroup2;

typedef struct __attribute__((packed)) {
    uint32_t rxv[6];
} MtkRxStsGroup3;

typedef struct __attribute__((packed)) {
    uint16_t buf_byte_count;
    uint16_t msdu_cnt_info;
    uint32_t txd_ver_info;
} MtkMsduReportHdr;

typedef struct __attribute__((packed)) {
    uint16_t msdu_id;
    uint16_t wlan_q_info;
} MtkMsduReportEntryV1;

MTK_WIFI_STATIC_ASSERT(sizeof(MtkMacTxd) == 32, "MtkMacTxd must be 32B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkConnacAppend) == 32, "MtkConnacAppend must be 32B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkMacRxd) == 20, "MtkMacRxd must be 20B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkRxStsGroup4) == 16, "MtkRxStsGroup4 must be 16B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkRxStsGroup1) == 16, "MtkRxStsGroup1 must be 16B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkRxStsGroup2) == 8, "MtkRxStsGroup2 must be 8B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkRxStsGroup3) == 24, "MtkRxStsGroup3 must be 24B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkMsduReportHdr) == 8, "MtkMsduReportHdr must be 8B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkMsduReportEntryV1) == 4, "MtkMsduReportEntryV1 must be 4B");

/* TXD_V1 / RXD_V1 bit definitions (CONNAC1x) */
#define TXD_PORT_LMAC                   0U
#define TXD_PORT_MCU                    (1U << 7)
#define TXD_QUEUE_SHIFT                 2U
#define TXD_MCU_Q0                      0U
#define TXD_MCU_Q1                      1U
#define TXD_LMAC_BMC0                   17U

#define TXD_HF_NON_80211                (0U << 5)
#define TXD_HF_CMD                      (1U << 5)
#define TXD_HF_80211_NORMAL             (2U << 5)
#define TXD_HF_LONG_FMT                 (1U << 7)
#define TXD_HF_ETH_II                   (1U << 4)

#define TXD_PKT_FT_CUT_THROUGH          0U
#define TXD_PKT_FT_TXD_PAYLOAD          1U
#define TXD_PKT_FT_CMD                  2U
#define TXD_PKT_FT_FWDL                 3U
#define TXD_OMAC_SHIFT                  2U

#define TXD_FRAG_BMC                    (1U << 2)
#define TXD_FRAG_BIP                    (1U << 3)
#define TXD_PWR_BA_DISABLE              (1U << 5)
#define TXD_PWR_FIXED_RATE              (1U << 7)

#define TXD_CTRL_NO_ACK                 (1U << 0)
#define TXD_CTRL_PROTECTED              (1U << 1)
#define TXD_CTRL_REM_CNT_SHIFT          11U

#define TXD_TXS_TO_MCU                  (1U << 1)
#define TXD_TXS_TO_HOST                 (1U << 2)

#define TXD_RATE_MODE_CCK               (0U << 6)
#define TXD_RATE_MODE_OFDM              (1U << 6)
#define TXD_RATE_CCK_1M                 (TXD_RATE_MODE_CCK | 0x00U)
#define TXD_RATE_OFDM_6M                (TXD_RATE_MODE_OFDM | 0x0BU)

#define TXD_MSDU_ID_VLD                 (1U << 15)
#define TXD_LEN_ML_V2                   (1U << 15)

#define RXD_PKT_TYPE_SHIFT              13U
#define RXD_PKT_TYPE_MASK               (0x7U << 13)
#define RXD_PKT_TYPE_DATA               2U
#define RXD_PKT_TYPE_MSDU_REPORT        6U
#define RXD_PKT_TYPE_SW_DEFINED         7U

#define RXD_SW_TYPE_MASK                0xE00FU
#define RXD_SW_TYPE_EVENT               0xE000U
#define RXD_SW_TYPE_FRAME               0xE001U

#define RXD_GROUP_VLD_1                 (1U << 9)
#define RXD_GROUP_VLD_2                 (1U << 10)
#define RXD_GROUP_VLD_3                 (1U << 11)
#define RXD_GROUP_VLD_4                 (1U << 12)

#define RXD_HDR_OFFSET_BIT              (1U << 6)
#define RXD_HDR_TRAN_BIT                (1U << 7)

#define RXD_STATUS_FCS_ERR              (1U << 1)
#define RXD_STATUS_CM                   (1U << 2)
#define RXD_STATUS_CLM                  (1U << 3)
#define RXD_STATUS_ICV_ERR              (1U << 4)
#define RXD_STATUS_TKIP_MIC_ERR         (1U << 5)
#define RXD_STATUS_NON_DATA             (1U << 13)

/* Firmware trailer & INIT FWDL wire protocol */
#define MTK_FW_MAX_SECTIONS             10U
#define MTK_FW_SCATTER_CHUNK            2048U

#define FW_FEAT_ENCRY                   (1U << 0)
#define FW_FEAT_KEY_MASK                (3U << 1)
#define FW_FEAT_COMPRESS                (1U << 3)
#define FW_FEAT_ENCRY_SCRAMBLE          (1U << 4)
#define FW_FEAT_OVERRIDE_RAM_ADDR       (1U << 5)
#define FW_FEAT_NOT_DOWNLOAD            (1U << 6)
#define FW_FEAT_DL_TO_EMI               (1U << 7)

#define DL_MODE_ENCRY                   (1U << 0)
#define DL_MODE_RESET_SEC_IV            (1U << 3)
#define DL_MODE_ENCRY_SCRAMBLE          (1U << 6)
#define DL_MODE_NEED_ACK                (1U << 31)

#define FW_START_OVERRIDE_ADDR          (1U << 0)

#define INIT_CMD_PQ_ID                  0x8000U
#define INIT_CMD_PDA_PQ_ID              0xF800U
#define INIT_CMD_PKT_TYPE_ID            0xA0U
#define INIT_PKT_FT_CMD                 0x02U
#define INIT_PKT_FT_PDA_FWDL            0x03U

#define INIT_CMD_ID_DOWNLOAD_CONFIG     1U
#define INIT_CMD_ID_WIFI_START          2U
#define INIT_EVT_ID_CMD_RESULT          1U

#define WIFI_CMD_PQ_ID                  0x8000U
#define WIFI_CMD_PKT_TYPE_ID            0xA0U
#define WIFI_CMD_S2D_H2N_H2C            0x03U

typedef struct __attribute__((packed)) {
    uint8_t  chip_info;
    uint8_t  eco_code;
    uint8_t  region_num;
    uint8_t  format_ver;
    uint8_t  format_flag;
    uint8_t  rsv[2];
    char     ram_version[10];
    char     ram_built_date[15];
    uint32_t crc;
} MtkFwTailerCommon;

typedef struct __attribute__((packed)) {
    uint32_t crc;
    uint32_t real_size;
    uint32_t block_size;
    uint8_t  rsv1[4];
    uint32_t addr;
    uint32_t len;
    uint8_t  feature_set;
    uint8_t  rsv2[15];
} MtkFwTailerRegion;

typedef struct __attribute__((packed)) {
    uint16_t hw_tx_byte_count;
    uint16_t hw_pq_id;
    uint8_t  hw_wlan_idx;
    uint8_t  hw_hdr_fmt;
    uint8_t  hw_hdr_pad;
    uint8_t  hw_pkt_ft;
    uint32_t hw_rsv[6];
    uint16_t cmd_tx_byte_count;
    uint16_t cmd_pq_id;
    uint8_t  cid;
    uint8_t  pkt_type_id;
    uint8_t  rsv0;
    uint8_t  seq_num;
    uint32_t rsv1[6];
} MtkInitTxHdr;

typedef struct __attribute__((packed)) {
    uint32_t addr;
    uint32_t len;
    uint32_t data_mode;
} MtkInitCmdDlCfg;

typedef struct __attribute__((packed)) {
    uint32_t override_flag;
    uint32_t addr;
} MtkInitCmdWifiStart;

typedef struct __attribute__((packed)) {
    uint16_t rx_byte_count;
    uint16_t pkt_type;
    uint8_t  eid;
    uint8_t  seq_num;
    uint8_t  rsv[2];
} MtkInitEvtHdr;

typedef struct __attribute__((packed)) {
    uint8_t  status;
    uint8_t  cid;
    uint8_t  rsv[2];
} MtkInitEvtCmdResult;

typedef struct __attribute__((packed)) {
    uint16_t hw_tx_byte_count;
    uint16_t hw_pq_id;
    uint8_t  hw_wlan_idx;
    uint8_t  hw_hdr_fmt;
    uint8_t  hw_hdr_pad;
    uint8_t  hw_pkt_ft;
    uint32_t hw_rsv[6];
    uint16_t length;
    uint16_t pq_id;
    uint8_t  cid;
    uint8_t  pkt_type_id;
    uint8_t  set_query;
    uint8_t  seq_num;
    uint8_t  d2b0_rev;
    uint8_t  ext_cid;
    uint8_t  s2d_index;
    uint8_t  ext_cmd_opt;
    uint8_t  cmd_ver;
    uint8_t  rsv2[3];
    uint32_t rsv3[4];
} MtkWifiCmdHdr;

typedef struct __attribute__((packed)) {
    uint16_t pkt_len;
    uint16_t pkt_type;
    uint8_t  eid;
    uint8_t  seq_num;
    uint8_t  evt_ver;
    uint8_t  rsv0;
    uint8_t  ext_eid;
    uint8_t  rsv1[2];
    uint8_t  s2d_index;
} MtkWifiEvtHdr;

MTK_WIFI_STATIC_ASSERT(sizeof(MtkFwTailerCommon) == 36, "MtkFwTailerCommon must be 36B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkFwTailerRegion) == 40, "MtkFwTailerRegion must be 40B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkInitTxHdr) == 64, "MtkInitTxHdr must be 64B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkInitCmdDlCfg) == 12, "MtkInitCmdDlCfg must be 12B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkInitCmdWifiStart) == 8, "MtkInitCmdWifiStart must be 8B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkInitEvtHdr) == 8, "MtkInitEvtHdr must be 8B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkInitEvtCmdResult) == 4, "MtkInitEvtCmdResult must be 4B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkWifiCmdHdr) == 64, "MtkWifiCmdHdr must be 64B");
MTK_WIFI_STATIC_ASSERT(sizeof(MtkWifiEvtHdr) == 12, "MtkWifiEvtHdr must be 12B");

/* =========================================================================
 * MMIO Accessors & DMA Barriers
 * ========================================================================= */
static inline uint32_t mtk_wf_rd32(volatile uint8_t *base, uint32_t off) {
    const volatile uint32_t *p = (const volatile uint32_t *)(base + off);
    const uint32_t v = *p;
#if defined(__aarch64__)
    __asm__ volatile("dsb ld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static inline void mtk_wf_wr32(volatile uint8_t *base, uint32_t off, uint32_t val) {
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    *(volatile uint32_t *)(base + off) = val;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline void mtk_wf_rmw32(volatile uint8_t *base, uint32_t off,
                                uint32_t mask, uint32_t val) {
    const uint32_t cur = mtk_wf_rd32(base, off);
    mtk_wf_wr32(base, off, (cur & ~mask) | (val & mask));
}

static inline void mtk_wf_dma_wmb(void) {
#if defined(__aarch64__)
    __asm__ volatile("dsb oshst" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

static inline void mtk_wf_dma_rmb(void) {
#if defined(__aarch64__)
    __asm__ volatile("dsb oshld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
}

/* =========================================================================
 * 6 MiB EMI Region 18 Pool, PDMA Rings & MSDU Cut-Through Tokens
 * ========================================================================= */
typedef struct {
    uint64_t phys;
    uint8_t *virt;
    size_t   size;
    size_t   offset;
} MtkWifiPool;

typedef struct {
    uint32_t    hw_idx;
    uint32_t    cnt;
    uint32_t    cidx;
    uint32_t    didx;
    MtkPdmaTxd *desc;
    uint64_t    desc_phys;
    uint8_t    *bufs;
    uint64_t    bufs_phys;
    uint32_t    buf_size;
} MtkWifiTxRing;

typedef struct {
    uint32_t    hw_idx;
    uint32_t    cnt;
    uint32_t    cidx;
    MtkPdmaRxd *desc;
    uint64_t    desc_phys;
    uint8_t    *bufs;
    uint64_t    bufs_phys;
    uint32_t    buf_size;
} MtkWifiRxRing;

typedef struct {
    uint8_t *virt;
    uint64_t phys;
    uint8_t  in_use;
} MtkWifiMsduToken;

typedef struct {
    volatile uint8_t *csr;
    MtkWifiPool       pool;
    MtkWifiTxRing     tx[MTK_TXQ_NUM];
    MtkWifiRxRing     rx[2];
    MtkWifiMsduToken  tokens[MTK_WIFI_MSDU_TOKEN_NUM];
    uint16_t          free_tokens[MTK_WIFI_MSDU_TOKEN_NUM];
    uint32_t          free_token_cnt;
    uint8_t           fw_own;
    int32_t           lp_refcnt;
    void            (*delay_us)(uint32_t us);
} MtkWifiHw;

static inline int mtk_wifi_pool_carve(MtkWifiPool *pool, size_t size,
                                      uint8_t **virt_out, uint64_t *phys_out) {
    if (!pool || !pool->virt || !virt_out || !phys_out) return -22;
    const size_t aligned = (size + 7U) & ~(size_t)7U;
    if (aligned < size || pool->offset > pool->size || aligned > pool->size - pool->offset) {
        return -12; /* -ENOMEM */
    }
    *virt_out = pool->virt + pool->offset;
    *phys_out = pool->phys + (uint64_t)pool->offset;
    pool->offset += aligned;
    return 0;
}

static inline int mtk_wifi_hw_init_pool(MtkWifiHw *wf, uint8_t *pool_virt,
                                        uint64_t pool_phys, size_t pool_size) {
    if (!wf || !pool_virt || pool_size < MTK_WIFI_EMI_POOL_MIN_SIZE) return -22;
    wf->pool.virt = pool_virt;
    wf->pool.phys = pool_phys;
    wf->pool.size = pool_size;
    wf->pool.offset = 0U;
    memset(pool_virt, 0, pool_size);

    static const uint32_t kTxHwMap[MTK_TXQ_NUM] = {
        WF_HW_TX_RING_DATA0,
        WF_HW_TX_RING_DATA1,
        WF_HW_TX_RING_CMD,
        WF_HW_TX_RING_FWDL,
    };

    for (uint32_t q = 0; q < MTK_TXQ_NUM; ++q) {
        uint8_t *v = NULL;
        const int rc = mtk_wifi_pool_carve(&wf->pool, MTK_WIFI_TX_RING_SIZE * sizeof(MtkPdmaTxd),
                                           &v, &wf->tx[q].desc_phys);
        if (rc != 0) return rc;
        wf->tx[q].hw_idx = kTxHwMap[q];
        wf->tx[q].cnt = MTK_WIFI_TX_RING_SIZE;
        wf->tx[q].cidx = 0U;
        wf->tx[q].didx = 0U;
        wf->tx[q].desc = (MtkPdmaTxd *)(void *)v;
        wf->tx[q].bufs = NULL;
        wf->tx[q].bufs_phys = 0ULL;
        wf->tx[q].buf_size = 0U;
    }

    {
        uint8_t *v0 = NULL;
        int rc = mtk_wifi_pool_carve(&wf->pool, MTK_WIFI_RX0_RING_SIZE * sizeof(MtkPdmaRxd),
                                     &v0, &wf->rx[0].desc_phys);
        if (rc != 0) return rc;
        wf->rx[0].hw_idx = WF_HW_RX_RING_DATA;
        wf->rx[0].cnt = MTK_WIFI_RX0_RING_SIZE;
        wf->rx[0].buf_size = MTK_WIFI_RX0_BUF_SIZE;
        wf->rx[0].desc = (MtkPdmaRxd *)(void *)v0;

        uint8_t *v1 = NULL;
        rc = mtk_wifi_pool_carve(&wf->pool, MTK_WIFI_RX1_RING_SIZE * sizeof(MtkPdmaRxd),
                                 &v1, &wf->rx[1].desc_phys);
        if (rc != 0) return rc;
        wf->rx[1].hw_idx = WF_HW_RX_RING_EVT;
        wf->rx[1].cnt = MTK_WIFI_RX1_RING_SIZE;
        wf->rx[1].buf_size = MTK_WIFI_RX1_BUF_SIZE;
        wf->rx[1].desc = (MtkPdmaRxd *)(void *)v1;
    }

    /* Shared 512 x 4096B buffer pool for CMD & FWDL (FWDL completes before CMD) */
    {
        uint8_t *cmd_v = NULL;
        uint64_t cmd_p = 0ULL;
        int rc = mtk_wifi_pool_carve(&wf->pool, MTK_WIFI_TX_RING_SIZE * MTK_WIFI_CMD_BUF_SIZE,
                                     &cmd_v, &cmd_p);
        if (rc != 0) return rc;
        wf->tx[MTK_TXQ_CMD].bufs = cmd_v;
        wf->tx[MTK_TXQ_CMD].bufs_phys = cmd_p;
        wf->tx[MTK_TXQ_CMD].buf_size = MTK_WIFI_CMD_BUF_SIZE;
        wf->tx[MTK_TXQ_FWDL].bufs = cmd_v;
        wf->tx[MTK_TXQ_FWDL].bufs_phys = cmd_p;
        wf->tx[MTK_TXQ_FWDL].buf_size = MTK_WIFI_CMD_BUF_SIZE;

        rc = mtk_wifi_pool_carve(&wf->pool, MTK_WIFI_RX0_RING_SIZE * MTK_WIFI_RX0_BUF_SIZE,
                                 &wf->rx[0].bufs, &wf->rx[0].bufs_phys);
        if (rc != 0) return rc;

        rc = mtk_wifi_pool_carve(&wf->pool, MTK_WIFI_RX1_RING_SIZE * MTK_WIFI_RX1_BUF_SIZE,
                                 &wf->rx[1].bufs, &wf->rx[1].bufs_phys);
        if (rc != 0) return rc;
    }

    wf->free_token_cnt = 0U;
    for (uint32_t i = 0; i < MTK_WIFI_MSDU_TOKEN_NUM; ++i) {
        const int rc = mtk_wifi_pool_carve(&wf->pool, MTK_WIFI_MSDU_BUF_SIZE,
                                           &wf->tokens[i].virt, &wf->tokens[i].phys);
        if (rc != 0) return rc;
        wf->tokens[i].in_use = 0U;
        wf->free_tokens[wf->free_token_cnt++] = (uint16_t)i;
    }

    wf->fw_own = 1U;
    wf->lp_refcnt = 0;
    return 0;
}

/* =========================================================================
 * Low-Power Ownership, DMASHDL & WPDMA Programming
 * ========================================================================= */
static inline void mtk_wifi_delay(const MtkWifiHw *wf, uint32_t us) {
    if (wf && wf->delay_us) wf->delay_us(us);
}

static inline int mtk_wifi_lp_own_get(MtkWifiHw *wf, uint32_t max_tries) {
    if (!wf || !wf->csr) return -22;
    wf->lp_refcnt++;
    if (!wf->fw_own) return 0;

    mtk_wf_wr32(wf->csr, WF_HIF_ON_LPCTL, WF_LPCTL_HOST_CLR_OWN);
    for (uint32_t i = 0; i < max_tries; ++i) {
        const uint32_t val = mtk_wf_rd32(wf->csr, WF_HIF_ON_LPCTL);
        if (val == 0xFFFFFFFFU) {
            wf->lp_refcnt--;
            return -19;
        }
        if (!(val & WF_LPCTL_HOST_SET_OWN)) {
            wf->fw_own = 0U;
            if (mtk_wf_rd32(wf->csr, WF_CONN_DUMMY_CR) == WF_DUMMY_RESET_VAL) {
                for (uint32_t q = 0; q < MTK_TXQ_NUM; ++q) wf->tx[q].didx = 0U;
                mtk_wf_wr32(wf->csr, WF_CONN_DUMMY_CR, WF_DUMMY_MAGIC_VAL);
            }
            return 0;
        }
        mtk_wifi_delay(wf, 1000U);
    }
    wf->lp_refcnt--;
    return -110;
}

static inline void mtk_wifi_lp_own_put(MtkWifiHw *wf, bool force_sleep) {
    if (!wf || !wf->csr) return;
    if (wf->lp_refcnt > 0) wf->lp_refcnt--;
    if (wf->lp_refcnt > 0 || wf->fw_own || !force_sleep) return;
    mtk_wf_wr32(wf->csr, WF_CONN_DUMMY_CR, WF_DUMMY_MAGIC_VAL);
    mtk_wf_wr32(wf->csr, WF_HIF_ON_LPCTL, WF_LPCTL_HOST_SET_OWN);
    wf->fw_own = 1U;
}

static inline void mtk_wifi_dmashdl_init(MtkWifiHw *wf) {
    mtk_wf_rmw32(wf->csr, WF_DMASHDL_PKT_MAX_SIZE, 0x0FFF0FFFU, 0x00180001U);
    mtk_wf_wr32(wf->csr, WF_DMASHDL_REFILL_CTRL, 0xFFFC0000U);
    mtk_wf_wr32(wf->csr, WF_DMASHDL_GROUP_CTRL(0), 0x0FFF0003U);
    mtk_wf_wr32(wf->csr, WF_DMASHDL_GROUP_CTRL(1), 0x0FFF0003U);
    for (uint32_t g = 2U; g <= 14U; ++g) {
        mtk_wf_wr32(wf->csr, WF_DMASHDL_GROUP_CTRL(g), 0U);
    }
    mtk_wf_wr32(wf->csr, WF_DMASHDL_Q_MAP0, 0x11110000U);
}

static inline void mtk_wifi_pdma_enable(MtkWifiHw *wf, bool en) {
    if (!en) {
        mtk_wf_wr32(wf->csr, WF_WPDMA_INT_MSK, 0U);
        mtk_wf_rmw32(wf->csr, WF_WPDMA_GLO_CFG, WF_GLO_TX_DMA_EN | WF_GLO_RX_DMA_EN, 0U);
        mtk_wf_wr32(wf->csr, WF_WPDMA_PAUSE_TX_Q, 0U);
        mtk_wf_wr32(wf->csr, WF_MCU2HOST_SW_INT_ENA, WF_MCU2HOST_ERR_MASK);
        mtk_wf_rmw32(wf->csr, WF_PDMA_APSRC_ACK_LOCK, (1U << 4), (1U << 4));
        for (uint32_t i = 0; i < 100U; ++i) {
            const uint32_t v = mtk_wf_rd32(wf->csr, WF_WPDMA_GLO_CFG);
            if (!(v & (WF_GLO_TX_DMA_BUSY | WF_GLO_RX_DMA_BUSY))) break;
            mtk_wifi_delay(wf, 1000U);
        }
        return;
    }
    mtk_wf_wr32(wf->csr, WF_WPDMA_INT_MSK, WF_INT_ALL_MASK);
    mtk_wf_rmw32(wf->csr, WF_WPDMA_GLO_CFG,
                 WF_GLO_TX_DMA_EN | WF_GLO_RX_DMA_EN | WF_GLO_BT_SIZE_MASK |
                 WF_GLO_TX_WB_DDONE | WF_GLO_MULTI_DMA_MASK |
                 WF_GLO_FIFO_LITTLE_ENDIAN | WF_GLO_ADDR_EXT_EN | WF_GLO_CLK_GATE_DIS,
                 WF_GLO_TX_DMA_EN | WF_GLO_RX_DMA_EN | WF_GLO_BT_SIZE_3 |
                 WF_GLO_TX_WB_DDONE | WF_GLO_MULTI_DMA_2 |
                 WF_GLO_FIFO_LITTLE_ENDIAN | WF_GLO_ADDR_EXT_EN | WF_GLO_CLK_GATE_DIS);
    mtk_wf_wr32(wf->csr, WF_WPDMA_PAUSE_TX_Q, 0U);
    mtk_wf_wr32(wf->csr, WF_MCU2HOST_SW_INT_ENA, WF_MCU2HOST_ERR_MASK);
    mtk_wf_rmw32(wf->csr, WF_PDMA_APSRC_ACK_LOCK, (1U << 4), (1U << 4));
    mtk_wf_wr32(wf->csr, WF_WPDMA_PAUSE_RX_Q_TH10, 0x00020002U);
    mtk_wf_wr32(wf->csr, WF_WPDMA_PAUSE_RX_Q_TH32, 0x00020002U);
}

static inline void mtk_wifi_pdma_fwdl_bypass(MtkWifiHw *wf, bool en) {
    mtk_wf_rmw32(wf->csr, WF_WPDMA_GLO_CFG, WF_GLO_BYPASS_DMASHDL_TX3,
                 en ? WF_GLO_BYPASS_DMASHDL_TX3 : 0U);
}

static inline int mtk_wifi_pdma_init(MtkWifiHw *wf, bool reset_hif) {
    if (!wf || !wf->csr) return -22;
    mtk_wf_wr32(wf->csr, WF_HIF_ON_IRQ_ENA, 1U);
    mtk_wifi_pdma_enable(wf, false);
    mtk_wf_wr32(wf->csr, WF_WPDMA_RST_PTR, 0xFFFFFFFFU);

    if (reset_hif) {
        mtk_wf_rmw32(wf->csr, WF_PDMA_SLP_PROT, WF_PDMA_SLP_PROT_EN, WF_PDMA_SLP_PROT_EN);
        for (uint32_t i = 0; i < 2000U; ++i) {
            if (mtk_wf_rd32(wf->csr, WF_PDMA_SLP_PROT) & WF_PDMA_SLP_PROT_RDY) break;
            mtk_wifi_delay(wf, 10U);
        }
        mtk_wf_wr32(wf->csr, WF_CONN_HIF_RST, 0x20U);
        mtk_wf_wr32(wf->csr, WF_CONN_HIF_RST, 0x30U);
        mtk_wf_rmw32(wf->csr, WF_PDMA_SLP_PROT, WF_PDMA_SLP_PROT_EN, 0U);
    }

    for (uint32_t q = 0; q < MTK_TXQ_NUM; ++q) {
        MtkWifiTxRing *r = &wf->tx[q];
        const uint32_t base = WF_TX_RING_BASE(r->hw_idx);
        for (uint32_t i = 0; i < r->cnt; ++i) {
            r->desc[i].sdp0 = 0U;
            r->desc[i].ctrl = PDMA_TXD_DDONE;
            r->desc[i].sdp1 = 0U;
            r->desc[i].sdp0_ext = 0U;
            r->desc[i].sdp1_ext = 0U;
        }
        mtk_wf_dma_wmb();
        r->cidx = 0U;
        r->didx = 0U;
        mtk_wf_wr32(wf->csr, base + WF_RING_CTRL0_BASE, (uint32_t)(r->desc_phys & 0xFFFFFFFFULL));
        mtk_wf_wr32(wf->csr, base + WF_RING_CTRL1_CNT, r->cnt);
        mtk_wf_wr32(wf->csr, base + WF_RING_CTRL2_CIDX, 0U);
        mtk_wf_wr32(wf->csr, WF_TX_RING_EXT(r->hw_idx), (uint32_t)((r->desc_phys >> 32) & 0xFULL));
    }

    for (uint32_t idx = 0; idx < 2U; ++idx) {
        MtkWifiRxRing *r = &wf->rx[idx];
        const uint32_t base = WF_RX_RING_BASE(r->hw_idx);
        for (uint32_t i = 0; i < r->cnt; ++i) {
            const uint64_t pa = r->bufs_phys + (uint64_t)i * (uint64_t)r->buf_size;
            r->desc[i].sdp0 = (uint32_t)(pa & 0xFFFFFFFFULL);
            r->desc[i].ctrl = (r->buf_size << PDMA_RXD_SDL0_SHIFT) & PDMA_RXD_SDL0_MASK;
            r->desc[i].sdp1 = (uint32_t)((pa >> 32) & 0xFULL);
            r->desc[i].rxinfo = 0U;
        }
        mtk_wf_dma_wmb();
        r->cidx = r->cnt - 1U;
        mtk_wf_wr32(wf->csr, base + WF_RING_CTRL0_BASE, (uint32_t)(r->desc_phys & 0xFFFFFFFFULL));
        mtk_wf_wr32(wf->csr, base + WF_RING_CTRL1_CNT, r->cnt);
        mtk_wf_wr32(wf->csr, base + WF_RING_CTRL2_CIDX, r->cidx);
        mtk_wf_wr32(wf->csr, WF_RX_RING_EXT(r->hw_idx), (uint32_t)((r->desc_phys >> 32) & 0xFULL));
    }

    mtk_wifi_dmashdl_init(wf);
    mtk_wifi_pdma_enable(wf, true);
    mtk_wf_wr32(wf->csr, WF_CONN_DUMMY_CR, WF_DUMMY_MAGIC_VAL);
    return 0;
}

/* =========================================================================
 * MSDU Token Pool, Raw TX Submit & RX Ring Poll
 * ========================================================================= */
static inline int mtk_wifi_token_alloc(MtkWifiHw *wf) {
    if (!wf || wf->free_token_cnt == 0U) return -28; /* -ENOSPC */
    const uint16_t id = wf->free_tokens[--wf->free_token_cnt];
    wf->tokens[id].in_use = 1U;
    return (int)id;
}

static inline void mtk_wifi_token_free(MtkWifiHw *wf, uint16_t token_id) {
    if (!wf || token_id >= MTK_WIFI_MSDU_TOKEN_NUM) return;
    if (wf->tokens[token_id].in_use && wf->free_token_cnt < MTK_WIFI_MSDU_TOKEN_NUM) {
        wf->tokens[token_id].in_use = 0U;
        wf->free_tokens[wf->free_token_cnt++] = token_id;
    }
}

static inline int mtk_wifi_tx_ring_submit_raw(MtkWifiHw *wf, uint32_t qid,
                                              const void *data, size_t len) {
    if (!wf || !wf->csr || qid >= MTK_TXQ_NUM || !data || len == 0U) return -22;
    MtkWifiTxRing *r = &wf->tx[qid];
    if (!r->bufs || len > r->buf_size) return -90; /* -EMSGSIZE */

    const uint32_t didx = mtk_wf_rd32(wf->csr, WF_TX_RING_BASE(r->hw_idx) + WF_RING_CTRL3_DIDX);
    r->didx = didx;
    const uint32_t next_idx = (r->cidx + 1U) % r->cnt;
    if (next_idx == didx) return -16; /* -EBUSY */

    const uint32_t idx = r->cidx;
    uint8_t *va = r->bufs + (size_t)idx * (size_t)r->buf_size;
    const uint64_t pa = r->bufs_phys + (uint64_t)idx * (uint64_t)r->buf_size;
    memcpy(va, data, len);

    r->desc[idx].sdp0 = (uint32_t)(pa & 0xFFFFFFFFULL);
    r->desc[idx].sdp0_ext = (uint16_t)((pa >> 32) & 0xFULL);
    r->desc[idx].sdp1 = 0U;
    r->desc[idx].sdp1_ext = 0U;
    r->desc[idx].ctrl = ((((uint32_t)len) << PDMA_TXD_SDL0_SHIFT) & PDMA_TXD_SDL0_MASK) | PDMA_TXD_LS0;

    mtk_wf_dma_wmb();
    r->cidx = next_idx;
    mtk_wf_wr32(wf->csr, WF_TX_RING_BASE(r->hw_idx) + WF_RING_CTRL2_CIDX, r->cidx);
    return 0;
}

static inline int mtk_wifi_tx_ring_submit_cut_through(MtkWifiHw *wf, uint32_t qid,
                                                      uint16_t token_id) {
    if (!wf || !wf->csr || qid >= MTK_TXQ_NUM || token_id >= MTK_WIFI_MSDU_TOKEN_NUM) {
        return -22;
    }
    MtkWifiTxRing *r = &wf->tx[qid];
    const uint64_t pa = wf->tokens[token_id].phys;
    const uint32_t didx = mtk_wf_rd32(wf->csr, WF_TX_RING_BASE(r->hw_idx) + WF_RING_CTRL3_DIDX);
    r->didx = didx;
    const uint32_t next_idx = (r->cidx + 1U) % r->cnt;
    if (next_idx == didx) return -16; /* -EBUSY */

    const uint32_t idx = r->cidx;
    /* Cut-through PDMA fetches 64B: 32B MtkMacTxd + 32B MtkConnacAppend */
    r->desc[idx].sdp0 = (uint32_t)(pa & 0xFFFFFFFFULL);
    r->desc[idx].sdp0_ext = (uint16_t)((pa >> 32) & 0xFULL);
    r->desc[idx].sdp1 = 0U;
    r->desc[idx].sdp1_ext = 0U;
    r->desc[idx].ctrl = ((64U << PDMA_TXD_SDL0_SHIFT) & PDMA_TXD_SDL0_MASK) | PDMA_TXD_LS0;

    mtk_wf_dma_wmb();
    r->cidx = next_idx;
    mtk_wf_wr32(wf->csr, WF_TX_RING_BASE(r->hw_idx) + WF_RING_CTRL2_CIDX, r->cidx);
    return 0;
}

/* Populate a 6 MiB EMI MSDU token with 32B TXD_V1 + 32B CONNAC_APPEND + Ethernet-II payload */
static inline int mtk_wifi_tx_build_eth_cut_through(MtkWifiHw *wf, uint16_t token_id,
                                                    uint8_t wlan_idx, uint8_t omac,
                                                    bool encrypted,
                                                    const uint8_t *eth_frame, size_t eth_len) {
    if (!wf || token_id >= MTK_WIFI_MSDU_TOKEN_NUM || !eth_frame ||
        eth_len < 14U || eth_len > (size_t)(MTK_WIFI_MSDU_BUF_SIZE - 64U)) {
        return -22;
    }
    MtkWifiMsduToken *tok = &wf->tokens[token_id];
    if (!tok->virt) return -22;

    MtkMacTxd *txd = (MtkMacTxd *)(void *)tok->virt;
    MtkConnacAppend *app = (MtkConnacAppend *)(void *)(tok->virt + 32U);
    const uint64_t payload_pa = tok->phys + 64ULL;
    const bool is_mcast = (eth_frame[0] & 0x01U) != 0U;

    memset(txd, 0, sizeof(*txd));
    txd->tx_byte_count = (uint16_t)(sizeof(*txd) + eth_len);
    txd->ether_offset = (uint8_t)(((14U - 2U) + 4U) >> 1);
    txd->port_queue = TXD_PORT_LMAC; /* LMAC WMM0 BE queue 0 */
    txd->wlan_idx = wlan_idx;
    txd->hdr_format = (uint8_t)(TXD_HF_LONG_FMT | TXD_HF_NON_80211 | TXD_HF_ETH_II);
    txd->own_mac = (uint8_t)(((omac & 0x3FU) << TXD_OMAC_SHIFT) | TXD_PKT_FT_CUT_THROUGH);
    if (is_mcast) txd->frag |= TXD_FRAG_BMC;

    uint16_t tx_ctrl = (uint16_t)(30U << TXD_CTRL_REM_CNT_SHIFT);
    if (is_mcast) tx_ctrl |= TXD_CTRL_NO_ACK;
    if (encrypted) tx_ctrl |= TXD_CTRL_PROTECTED;
    txd->tx_ctrl = tx_ctrl;

    memcpy(tok->virt + 64U, eth_frame, eth_len);

    memset(app, 0, sizeof(*app));
    app->msdu_id[0] = (uint16_t)(token_id | TXD_MSDU_ID_VLD);
    app->ptr_len[0].ptr0 = (uint32_t)(payload_pa & 0xFFFFFFFFULL);
    app->ptr_len[0].len0 = (uint16_t)((eth_len & 0x0FFFU) |
                                      (((uint32_t)((payload_pa >> 32) & 0x7ULL)) << 12) |
                                      TXD_LEN_ML_V2);
    mtk_wf_dma_wmb();
    return 0;
}

/* Build 32B TXD_V1 + raw 802.11 mgmt or EAPOL frame for MCU Ring 15 (store-and-forward) */
static inline size_t mtk_wifi_tx_build_mcu_80211(uint8_t *out, size_t cap,
                                                 uint8_t wlan_idx, uint8_t omac,
                                                 bool is_5g, bool no_ack, bool encrypted,
                                                 uint8_t pid,
                                                 const uint8_t *frame80211, size_t frame_len) {
    if (!out || !frame80211 || frame_len < 24U ||
        sizeof(MtkMacTxd) + frame_len > cap ||
        sizeof(MtkMacTxd) + frame_len > MTK_WIFI_CMD_BUF_SIZE) {
        return 0U;
    }
    const uint16_t fc = (uint16_t)((uint16_t)frame80211[0] | ((uint16_t)frame80211[1] << 8));
    const uint8_t ftype = (uint8_t)((fc >> 2) & 0x03U);
    const uint8_t stype = (uint8_t)((fc >> 4) & 0x0FU);
    const uint32_t hdr_len = (ftype == 2U && (stype & 0x08U)) ? 26U : 24U;
    if (frame_len < hdr_len) return 0U;

    MtkMacTxd *txd = (MtkMacTxd *)(void *)out;
    memset(txd, 0, sizeof(*txd));
    txd->tx_byte_count = (uint16_t)(sizeof(*txd) + frame_len);
    txd->ether_offset = (uint8_t)((4U + hdr_len + 6U) >> 1);
    txd->port_queue = (uint8_t)(TXD_PORT_MCU | (TXD_MCU_Q1 << TXD_QUEUE_SHIFT));
    txd->wlan_idx = wlan_idx;
    txd->hdr_format = (uint8_t)(TXD_HF_LONG_FMT | TXD_HF_80211_NORMAL | ((hdr_len >> 1) & 0x1FU));
    txd->own_mac = (uint8_t)(((omac & 0x3FU) << TXD_OMAC_SHIFT) | TXD_PKT_FT_CMD);
    txd->type_subtype = (uint8_t)((ftype << 4) | stype);
    txd->rem_tx_time = 62U;
    txd->pwr_opt = (uint8_t)(TXD_PWR_FIXED_RATE | TXD_PWR_BA_DISABLE);
    txd->fixed_rate = (uint16_t)(is_5g ? TXD_RATE_OFDM_6M : TXD_RATE_CCK_1M);

    uint16_t tx_ctrl = (uint16_t)(30U << TXD_CTRL_REM_CNT_SHIFT);
    if (no_ack || (frame80211[4] & 0x01U)) tx_ctrl |= TXD_CTRL_NO_ACK;
    if (encrypted) tx_ctrl |= TXD_CTRL_PROTECTED;
    txd->tx_ctrl = tx_ctrl;
    if (pid != 0U) {
        txd->pid = pid;
        txd->tx_status = TXD_TXS_TO_MCU;
    }

    memcpy(out + sizeof(*txd), frame80211, frame_len);
    if (encrypted) {
        out[sizeof(*txd) + 1U] |= 0x40U; /* IEEE 802.11 Protected bit */
    }
    return sizeof(*txd) + frame_len;
}

/* =========================================================================
 * RXD_V1 Classification, MSDU Token Completion & Frame Extraction
 * ========================================================================= */
enum {
    MTK_WIFI_RX_NONE        = 0U,
    MTK_WIFI_RX_MSDU_REPORT = 1U,
    MTK_WIFI_RX_MCU_EVENT   = 2U,
    MTK_WIFI_RX_ETH_DATA    = 3U, /* HW-translated 802.3 Ethernet-II frame */
    MTK_WIFI_RX_80211_FRAME = 4U, /* Raw 802.11 management or data frame */
};

typedef struct {
    uint8_t        kind;
    uint8_t        channel;
    int8_t         rssi_dbm;
    uint8_t        has_rssi;
    uint8_t        decrypted;
    const uint8_t *payload;
    size_t         payload_len;
    uint32_t       tokens_freed;
} MtkWifiRxParsed;

static inline uint32_t mtk_wifi_handle_msdu_report(MtkWifiHw *wf, const uint8_t *buf, size_t len) {
    if (!wf || !buf || len < sizeof(MtkMsduReportHdr)) return 0U;
    const MtkMsduReportHdr *hdr = (const MtkMsduReportHdr *)(const void *)buf;
    uint32_t cnt = (uint32_t)(hdr->msdu_cnt_info & 0x7FU);
    const uint32_t ver = (hdr->txd_ver_info >> 16) & 0x7U;
    uint32_t freed = 0U;

    if (ver == 0U) {
        const size_t max_ids = (len - sizeof(*hdr)) / sizeof(uint16_t);
        if (cnt > max_ids) cnt = (uint32_t)max_ids;
        const uint16_t *ids = (const uint16_t *)(const void *)(buf + sizeof(*hdr));
        for (uint32_t i = 0; i < cnt; ++i) {
            mtk_wifi_token_free(wf, ids[i]);
            freed++;
        }
        return freed;
    }

    const size_t max_ent = (len - sizeof(*hdr)) / sizeof(MtkMsduReportEntryV1);
    if (cnt > max_ent) cnt = (uint32_t)max_ent;
    const MtkMsduReportEntryV1 *ent =
        (const MtkMsduReportEntryV1 *)(const void *)(buf + sizeof(*hdr));
    for (uint32_t i = 0; i < cnt; ++i) {
        mtk_wifi_token_free(wf, (uint16_t)(ent[i].msdu_id & 0x7FFFU));
        freed++;
    }
    return freed;
}

static inline void mtk_wifi_rx_parse_buf(MtkWifiHw *wf, const uint8_t *buf, size_t len,
                                         MtkWifiRxParsed *out) {
    memset(out, 0, sizeof(*out));
    if (!buf || len < sizeof(MtkMsduReportHdr)) return;

    const MtkMacRxd *rxd = (const MtkMacRxd *)(const void *)buf;
    size_t rx_bytes = rxd->rx_byte_count;
    if (rx_bytes > len) rx_bytes = len;
    const uint16_t pkt_word = rxd->pkt_type;
    const uint16_t pkt_type = (uint16_t)((pkt_word & RXD_PKT_TYPE_MASK) >> RXD_PKT_TYPE_SHIFT);

    if (pkt_type == RXD_PKT_TYPE_MSDU_REPORT) {
        out->kind = MTK_WIFI_RX_MSDU_REPORT;
        out->tokens_freed = wf ? mtk_wifi_handle_msdu_report(wf, buf, rx_bytes) : 0U;
        return;
    }

    if (rx_bytes < sizeof(MtkMacRxd)) return;

    if (pkt_type == RXD_PKT_TYPE_SW_DEFINED) {
        const uint16_t sw = (uint16_t)(pkt_word & RXD_SW_TYPE_MASK);
        if (sw == RXD_SW_TYPE_EVENT) {
            out->kind = MTK_WIFI_RX_MCU_EVENT;
            out->payload = buf + sizeof(MtkMacRxd);
            out->payload_len = rx_bytes - sizeof(MtkMacRxd);
            return;
        }
        if (sw != RXD_SW_TYPE_FRAME) return;
    } else if (pkt_type != RXD_PKT_TYPE_DATA) {
        return;
    }

    const uint16_t sflag = rxd->status_flag;
    if (sflag & (RXD_STATUS_FCS_ERR | RXD_STATUS_ICV_ERR)) return;

    /* Optional groups appear strictly in hardware order: 4 -> 1 -> 2 -> 3 */
    size_t off = sizeof(MtkMacRxd);
    const MtkRxStsGroup3 *g3 = NULL;
    if (pkt_word & RXD_GROUP_VLD_4) {
        if (off + sizeof(MtkRxStsGroup4) > rx_bytes) return;
        off += sizeof(MtkRxStsGroup4);
    }
    if (pkt_word & RXD_GROUP_VLD_1) {
        if (off + sizeof(MtkRxStsGroup1) > rx_bytes) return;
        off += sizeof(MtkRxStsGroup1);
    }
    if (pkt_word & RXD_GROUP_VLD_2) {
        if (off + sizeof(MtkRxStsGroup2) > rx_bytes) return;
        off += sizeof(MtkRxStsGroup2);
    }
    if (pkt_word & RXD_GROUP_VLD_3) {
        if (off + sizeof(MtkRxStsGroup3) > rx_bytes) return;
        g3 = (const MtkRxStsGroup3 *)(const void *)(buf + off);
        off += sizeof(MtkRxStsGroup3);
    }
    if (rxd->hdr_len & RXD_HDR_OFFSET_BIT) off += 2U;
    if (off >= rx_bytes) return;

    out->channel = rxd->chan_freq;
    if (g3) {
        const uint32_t rcpi = g3->rxv[3] & 0xFFU;
        if (rcpi > 0U && rcpi <= 220U) {
            out->rssi_dbm = (int8_t)((int32_t)(rcpi / 2U) - 110);
            out->has_rssi = 1U;
        }
    }
    if (((rxd->tid_sec_mode >> 4) & 0x0FU) != 0U &&
        !(sflag & (RXD_STATUS_CM | RXD_STATUS_CLM))) {
        out->decrypted = 1U;
    }
    out->payload = buf + off;
    out->payload_len = rx_bytes - off;
    out->kind = (rxd->hdr_len & RXD_HDR_TRAN_BIT) ? MTK_WIFI_RX_ETH_DATA : MTK_WIFI_RX_80211_FRAME;
}

static inline int mtk_wifi_rx_ring_poll(MtkWifiHw *wf, uint32_t ring_idx,
                                        void *dst, size_t max_len, size_t *out_len) {
    if (!wf || !wf->csr || ring_idx >= 2U) return -22;
    MtkWifiRxRing *r = &wf->rx[ring_idx];
    const uint32_t next = (r->cidx + 1U) % r->cnt;
    const volatile MtkPdmaRxd *vdesc = (const volatile MtkPdmaRxd *)r->desc;
    const uint32_t ctrl = vdesc[next].ctrl;
    if (!(ctrl & PDMA_RXD_DDONE)) return -11; /* -EAGAIN */

    mtk_wf_dma_rmb();
    const uint32_t len = (ctrl & PDMA_RXD_SDL0_MASK) >> PDMA_RXD_SDL0_SHIFT;
    const uint8_t *va = r->bufs + (size_t)next * (size_t)r->buf_size;
    if (dst && max_len > 0U && len > 0U) {
        const size_t n = (len < max_len) ? (size_t)len : max_len;
        memcpy(dst, va, n);
    }
    if (out_len) *out_len = (size_t)len;

    r->desc[next].ctrl = (r->buf_size << PDMA_RXD_SDL0_SHIFT) & PDMA_RXD_SDL0_MASK;
    r->desc[next].rxinfo = 0U;
    mtk_wf_dma_wmb();
    r->cidx = next;
    mtk_wf_wr32(wf->csr, WF_RX_RING_BASE(r->hw_idx) + WF_RING_CTRL2_CIDX, r->cidx);
    return 0;
}

/* =========================================================================
 * Firmware Trailer Parser & INIT FWDL Packet Builders
 * ========================================================================= */
typedef struct {
    const MtkFwTailerCommon *common;
    const MtkFwTailerRegion *regions;
    uint32_t                 region_num;
    size_t                   data_total;
    uint32_t                 ram_entry;
} MtkWifiFwImage;

static inline int mtk_wifi_parse_fw_trailer(const uint8_t *fw, size_t fw_len,
                                            MtkWifiFwImage *out) {
    if (!fw || !out || fw_len < sizeof(MtkFwTailerCommon)) return -22;
    const MtkFwTailerCommon *common =
        (const MtkFwTailerCommon *)(const void *)(fw + fw_len - sizeof(MtkFwTailerCommon));
    if (common->region_num == 0U || common->region_num > MTK_FW_MAX_SECTIONS) return -22;

    const size_t tail_sz =
        sizeof(MtkFwTailerCommon) + (size_t)common->region_num * sizeof(MtkFwTailerRegion);
    if (fw_len < tail_sz) return -22;

    const MtkFwTailerRegion *regions =
        (const MtkFwTailerRegion *)(const void *)(fw + fw_len - tail_sz);
    size_t data_off = 0U;
    uint32_t ram_entry = 0U;
    const size_t payload_limit = fw_len - tail_sz;

    for (uint32_t i = 0; i < common->region_num; ++i) {
        const uint32_t r_len = regions[i].len;
        if ((size_t)r_len > payload_limit - data_off) return -22;
        if (regions[i].feature_set & FW_FEAT_OVERRIDE_RAM_ADDR) {
            ram_entry = regions[i].addr;
        }
        data_off += (size_t)r_len;
    }

    out->common = common;
    out->regions = regions;
    out->region_num = common->region_num;
    out->data_total = data_off;
    out->ram_entry = ram_entry;
    return 0;
}

static inline uint32_t mtk_wifi_fwdl_data_mode(uint8_t feat) {
    uint32_t mode = DL_MODE_NEED_ACK;
    if (feat & FW_FEAT_ENCRY) {
        mode |= DL_MODE_ENCRY | (uint32_t)(feat & FW_FEAT_KEY_MASK) | DL_MODE_RESET_SEC_IV;
        if (feat & FW_FEAT_ENCRY_SCRAMBLE) mode |= DL_MODE_ENCRY_SCRAMBLE;
    }
    return mode;
}

static inline size_t mtk_wifi_build_init_cmd(uint8_t *out, size_t cap, uint8_t cid, uint8_t seq,
                                             const void *payload, size_t payload_len) {
    const size_t raw_total = sizeof(MtkInitTxHdr) + payload_len;
    const size_t total = (raw_total + 3U) & ~(size_t)3U;
    if (!out || total > cap) return 0U;
    memset(out, 0, total);
    MtkInitTxHdr *hdr = (MtkInitTxHdr *)(void *)out;
    hdr->hw_tx_byte_count = (uint16_t)total;
    hdr->hw_pq_id = INIT_CMD_PQ_ID;
    hdr->hw_hdr_fmt = INIT_CMD_PKT_TYPE_ID;
    hdr->hw_pkt_ft = INIT_PKT_FT_CMD;
    hdr->cmd_tx_byte_count = (uint16_t)(total - 32U);
    hdr->cid = cid;
    hdr->pkt_type_id = INIT_CMD_PKT_TYPE_ID;
    hdr->seq_num = seq;
    if (payload_len > 0U && payload) memcpy(out + sizeof(MtkInitTxHdr), payload, payload_len);
    return total;
}

static inline size_t mtk_wifi_build_fwdl_chunk(uint8_t *out, size_t cap, uint8_t seq,
                                               const uint8_t *chunk, size_t chunk_len) {
    const size_t raw_total = sizeof(MtkInitTxHdr) + chunk_len;
    const size_t total = (raw_total + 3U) & ~(size_t)3U;
    if (!out || !chunk || chunk_len == 0U || total > cap) return 0U;
    memset(out, 0, sizeof(MtkInitTxHdr));
    MtkInitTxHdr *hdr = (MtkInitTxHdr *)(void *)out;
    hdr->hw_tx_byte_count = (uint16_t)total;
    hdr->hw_pq_id = INIT_CMD_PDA_PQ_ID;
    hdr->hw_hdr_fmt = INIT_CMD_PKT_TYPE_ID;
    hdr->hw_pkt_ft = INIT_PKT_FT_PDA_FWDL;
    hdr->cmd_tx_byte_count = (uint16_t)(total - 32U);
    hdr->cid = 0U;
    hdr->pkt_type_id = INIT_CMD_PKT_TYPE_ID;
    hdr->seq_num = seq;
    memcpy(out + sizeof(MtkInitTxHdr), chunk, chunk_len);
    if (total > raw_total) memset(out + raw_total, 0, total - raw_total);
    return total;
}

/* Deterministic locally-administered unicast MAC from 64-bit unique-chip-id */
static inline void mtk_wifi_derive_mac_from_seed(uint64_t seed, uint8_t mac[6]) {
    uint64_t h = 0xCBF29CE484222325ULL;
    for (unsigned i = 0; i < 8U; ++i) {
        h = (h ^ ((seed >> (8U * i)) & 0xFFULL)) * 0x100000001B3ULL;
    }
    for (unsigned i = 0; i < 6U; ++i) {
        mac[i] = (uint8_t)((h >> (8U * i)) & 0xFFULL);
    }
    mac[0] = (uint8_t)((mac[0] & 0xFEU) | 0x02U);
}

static inline bool mtk_wifi_mac_is_valid_unicast(const uint8_t mac[6]) {
    if (!mac) return false;
    if (mac[0] & 0x01U) return false; /* multicast */
    const uint8_t any = (uint8_t)(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]);
    const uint8_t all = (uint8_t)(mac[0] & mac[1] & mac[2] & mac[3] & mac[4] & mac[5]);
    return any != 0x00U && all != 0xFFU;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_WIFI_HW_H */
