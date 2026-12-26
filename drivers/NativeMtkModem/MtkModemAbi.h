/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Fixed-size UserClient ABI for Coolpad CPDAY11 NativeMtkModem (MT6789 MD1).
 * Shared between kernel NativeMtkModemUserClient and future iPadOS userspace
 * modem helpers (ccci_fsd / mtk_atd / CommCenter bridge).
 *
 * Pure C11 / C++20, zero XNU headers, zero floating-point types.
 */

#ifndef MTK_MODEM_ABI_H
#define MTK_MODEM_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MTK_MODEM_ABI_MAGIC             0x4D444D31u /* 'MDM1' */
#define MTK_MODEM_ABI_VERSION           1u

#define MTK_MODEM_UC_TYPE_CONTROL       0u

/* NativeMtkModemUserClient externalMethod selectors */
enum MtkModemSelector {
    MTK_MODEM_SEL_GET_INFO       = 0, /* read-only:  -> MtkModemInfoV1 (96 B) */
    MTK_MODEM_SEL_GET_SIM_STATUS = 1, /* read-only:  -> MtkModemSimStatusV1 (32 B) */
    MTK_MODEM_SEL_START_BOOT     = 2, /* admin-only: triggers MD1 boot -> scalar[0]=rc */
    MTK_MODEM_SEL_SEND_AT        = 3, /* admin-only: raw AT bytes -> CCIF0 Q5 ch=12 */
    MTK_MODEM_SEL_RECV_AT        = 4, /* read-only:  pop buffered AT RX bytes */
    MTK_MODEM_SEL_SEND_CCCI      = 5, /* admin-only: MtkModemCcciMsgHdr + payload -> Q */
    MTK_MODEM_SEL_RECV_CCCI      = 6, /* read-only:  pop FS/RPC/CTRL RX packet */
    MTK_MODEM_SEL_GET_STATS      = 7  /* read-only:  -> MtkModemStatsV1 (64 B) */
};

typedef struct MtkModemInfoV1 {
    uint32_t magic;
    uint32_t version;
    uint32_t state;
    uint32_t flags;             /* bit0=hw_present, bit1=smc, bit2=lk_verified, bit3=dpmaif, bit4=net_up */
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
    uint32_t sim_mask;          /* bit0=sim1_present, bit1=sim2_present */
    uint64_t boot_status0;
    uint64_t boot_status1;
    uint32_t reserved[2];
} MtkModemInfoV1;

typedef struct MtkModemSimStatusV1 {
    uint32_t magic;
    uint32_t active_low;
    uint32_t sim1_present;
    uint32_t sim2_present;
    uint32_t sim1_edges;
    uint32_t sim2_edges;
    uint32_t reserved[2];
} MtkModemSimStatusV1;

typedef struct MtkModemStatsV1 {
    uint32_t magic;
    uint32_t state;
    uint32_t ccif_rx_pkts;
    uint32_t ccif_tx_pkts;
    uint32_t at_rx_pkts;
    uint32_t at_tx_pkts;
    uint32_t fs_rx_pkts;
    uint32_t fs_tx_pkts;
    uint32_t rpc_rx_pkts;
    uint32_t rpc_tx_pkts;
    uint32_t dpmaif_tx_pkts;
    uint32_t dpmaif_rx_pkts;
    uint32_t dpmaif_tx_drops;
    uint32_t dpmaif_rx_drops;
    uint32_t ex_count;
    uint32_t reserved;
} MtkModemStatsV1;

typedef struct MtkModemCcciMsgHdr {
    uint32_t queue;
    uint16_t channel;
    uint16_t payload_len;
    uint32_t reserved;
} MtkModemCcciMsgHdr;

#ifdef __cplusplus
static_assert(sizeof(MtkModemInfoV1) == 96, "MtkModemInfoV1 must be 96 B");
static_assert(sizeof(MtkModemSimStatusV1) == 32, "MtkModemSimStatusV1 must be 32 B");
static_assert(sizeof(MtkModemStatsV1) == 64, "MtkModemStatsV1 must be 64 B");
static_assert(sizeof(MtkModemCcciMsgHdr) == 12, "MtkModemCcciMsgHdr must be 12 B");
#else
_Static_assert(sizeof(MtkModemInfoV1) == 96, "MtkModemInfoV1 must be 96 B");
_Static_assert(sizeof(MtkModemSimStatusV1) == 32, "MtkModemSimStatusV1 must be 32 B");
_Static_assert(sizeof(MtkModemStatsV1) == 64, "MtkModemStatsV1 must be 64 B");
_Static_assert(sizeof(MtkModemCcciMsgHdr) == 12, "MtkModemCcciMsgHdr must be 12 B");
#endif

#ifdef __cplusplus
}
#endif

#endif /* MTK_MODEM_ABI_H */
