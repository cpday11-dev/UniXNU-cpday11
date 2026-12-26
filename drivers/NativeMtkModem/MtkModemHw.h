/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Pure C11 / C++20 Hardware & Protocol Layer for Coolpad CPDAY11
 * (MediaTek MT6789 / Helio G99) Gen95 MD1 Cellular Baseband Modem:
 *   - Hardware blocks verified against live CPDAY11 LK FDT & mainline mtk_ccci:
 *       * MD_RGU       @ 0x0D0CF000 (4 KiB, GIC SPI 110 / 0x6E)
 *       * SPM/SCPSYS   @ 0x10006000 (MD1 MTCMOS 0x300, EXT_BUCK_ISO 0x398,
 *                                    SRCLKEN_O1 0x008 bit 21, PWR_STATUS 0x16C/0x170)
 *       * INFRACFG_AO  @ 0x10001000 (CCIF/DPMAIF CGs, RST3 CCIF0 b8, MD bus-prot,
 *                                    INFRA_DPMAIF_CTRL 0x0C00)
 *       * PIO          @ 0x10005000 (SIM1 hot-plug GPIO23, SIM2 hot-plug GPIO24)
 *       * AP_CCIF0     @ 0x10209000 (4 KiB, GIC SPI 226/227, 512 B SRAM +0x100)
 *       * MD_CCIF0     @ 0x1020A000 (4 KiB)
 *       * DPMAIF v1    @ 0x10014000 (AO_UL +0x000, AO_DL +0x400),
 *                        0x1022D000 (PD_UL +0x000, PD_DL +0x100, PD_MISC +0x400),
 *                        0x1022C000 (PD_MD_MISC doorbell +0x1C),
 *                        0x1022E000 (PD_SRAM), GIC SPI 241 (0xF1)
 *   - LK reserved EMI defaults (live_lk_fdt.dts):
 *       * ccci_tag_mem @ 0xBF5F0000 (64 KiB)
 *       * ap_md_nc_smem@ 0x8E000000 (0x00E20000 B, MD view 0x40000000)
 *       * ap_md_c_smem @ 0x8C000000 (0x016A0000 B, MD view 0x48000000)
 *       * md_mem0      @ 0xDE000000 (0x01410000 B, EMI-MPU protected)
 *   - EL3 BL31 SiP SMC: MTK_SIP_KERNEL_CCCI_CONTROL (0xC2000505)
 *   - Gen95 CCCI 16 B framing, CCIF0 SMEM ringbuffers, HS1/HS2 feature
 *     negotiation, DPMAIF v1 DL (PIT+BAT+FRG) + SMEM UL DRB queues,
 *     MKIMG (modem_a.img) header parser, and Dual-SIM tray debouncer.
 *
 * Zero XNU headers, zero floating-point arithmetic, 100% host-testable.
 */

#ifndef MTK_MODEM_HW_H
#define MTK_MODEM_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Verified MT6789 Physical MMIO & EMI Addresses
 * ========================================================================= */
#define MTK_MODEM_MMIO_PAGE_SIZE        0x1000u

#define MTK_MD_RGU_PHYS                 0x0D0CF000ULL /* GIC SPI 110 (0x6E) */
#define MTK_INFRACFG_AO_PHYS            0x10001000ULL
#define MTK_PIO_PHYS                    0x10005000ULL
#define MTK_SPM_PHYS                    0x10006000ULL
#define MTK_DPMAIF_AO_PHYS              0x10014000ULL /* AO_UL +0x000, AO_DL +0x400 */
#define MTK_AP_CCIF0_PHYS               0x10209000ULL /* GIC SPI 226/227 (0xE2/0xE3) */
#define MTK_MD_CCIF0_PHYS               0x1020A000ULL
#define MTK_DPMAIF_PD_MD_MISC_PHYS      0x1022C000ULL
#define MTK_DPMAIF_PD_PHYS              0x1022D000ULL /* PD_UL +0x000, PD_DL +0x100, PD_MISC +0x400 */
#define MTK_DPMAIF_PD_SRAM_PHYS         0x1022E000ULL

/* Sub-window offsets inside 4 KiB pages */
#define MTK_DPMAIF_AO_UL_OFF            0x0000u
#define MTK_DPMAIF_AO_DL_OFF            0x0400u
#define MTK_DPMAIF_PD_UL_OFF            0x0000u
#define MTK_DPMAIF_PD_DL_OFF            0x0100u
#define MTK_DPMAIF_PD_MISC_OFF          0x0400u

/* Verified CPDAY11 live LK reserved-memory defaults (live_lk_fdt.dts) */
#define MTK_MD_DEFAULT_TAG_PHYS         0xBF5F0000ULL
#define MTK_MD_DEFAULT_TAG_SIZE         0x00010000u
#define MTK_MD_DEFAULT_NC_SMEM_PHYS     0x8E000000ULL
#define MTK_MD_DEFAULT_NC_SMEM_SIZE     0x00E20000u
#define MTK_MD_DEFAULT_C_SMEM_PHYS      0x8C000000ULL
#define MTK_MD_DEFAULT_C_SMEM_SIZE      0x016A0000u
#define MTK_MD_DEFAULT_IMG_PHYS         0xDE000000ULL
#define MTK_MD_DEFAULT_IMG_SIZE         0x01410000u

/* GIC SPI numbers (hardware reference) */
#define MTK_MODEM_SPI_WDT               110u
#define MTK_MODEM_SPI_CCIF0_DATA0       226u
#define MTK_MODEM_SPI_CCIF0_DATA1       227u
#define MTK_MODEM_SPI_DPMAIF            241u

/* =========================================================================
 * EL3 / BL31 SiP SMC Constants (MT6789 verified)
 * ========================================================================= */
#define MTK_SIP_KERNEL_CCCI_CONTROL     0xC2000505ULL
#define MTK_SMCCC_NOT_SUPPORTED         0xFFFFFFFFFFFFFFFFULL

#define MTK_CCCI_SMC_CLOCK_REQ          5u
#define MTK_CCCI_SMC_POWER_CONFIG       6u
#define MTK_CCCI_SMC_FLIGHT_MODE_SET    7u
#define MTK_CCCI_SMC_SCP_CLK_SET_DONE   13u

#define MTK_CCCI_PWR_KERNEL_BOOT_UP     0u
#define MTK_CCCI_PWR_CHECK_FLAG         2u
#define MTK_CCCI_PWR_CHECK_DONE         3u
#define MTK_CCCI_PWR_BOOT_STATUS        4u

/* =========================================================================
 * SPM / INFRACFG_AO / PIO Registers (MT6789 verified)
 * ========================================================================= */
#define MTK_SPM_POWERON_CONFIG_EN       0x0000u
#define MTK_SPM_POWERON_CONFIG_KEY      0x0B160001u
#define MTK_SPM_SRCLKEN_O1_REG          0x0008u
#define MTK_SPM_SRCLKEN_O1_MD_MASK      0x00200000u /* mediatek,srclken-o1 = <0x200000> */
#define MTK_SPM_PWR_STATUS              0x016Cu
#define MTK_SPM_PWR_STATUS_2ND          0x0170u
#define MTK_SPM_MD1_PWR_CON             0x0300u
#define MTK_SPM_EXT_BUCK_ISO            0x0398u

#define MTK_SPM_MD1_STA_BIT             (1u << 0)
#define MTK_SPM_PWR_RST_B_BIT           (1u << 0)
#define MTK_SPM_PWR_ON_BIT              (1u << 2)
#define MTK_SPM_MD1_EXT_BUCK_ISO_MASK   0x00000003u

/* INFRACFG_AO clock gates (SET gates OFF, CLR gates ON, STA reads 1=gated) */
#define MTK_IFRAO1_CG_SET               0x0088u
#define MTK_IFRAO1_CG_CLR               0x008Cu
#define MTK_IFRAO1_CG_STA               0x0094u
#define MTK_IFRAO1_CCIF_CLKS_MASK       ((1u << 12) | (1u << 13) | (1u << 23) | (1u << 26))

#define MTK_IFRAO2_CG_SET               0x00A4u
#define MTK_IFRAO2_CG_CLR               0x00A8u
#define MTK_IFRAO2_CG_STA               0x00ACu
#define MTK_IFRAO2_CLDMA_BCLK_BIT       (1u << 3)

#define MTK_IFRAO3_CG_SET               0x00C0u
#define MTK_IFRAO3_CG_CLR               0x00C4u
#define MTK_IFRAO3_CG_STA               0x00C8u
#define MTK_IFRAO3_CCIF_CLKS_MASK       ((1u << 10) | (1u << 29))
#define MTK_IFRAO3_DPMAIF_MAIN_BIT      (1u << 26)

/* INFRACFG_AO CCIF0 reset & MD bus protection & DPMAIF wakeup */
#define MTK_INFRA_AO_RST3_SET           0x0150u
#define MTK_INFRA_AO_RST3_CLR           0x0154u
#define MTK_INFRA_RST3_CCIF0_BIT        (1u << 8)

#define MTK_INFRA_BP0_SET               0x02A0u
#define MTK_INFRA_BP0_CLR               0x02A4u
#define MTK_INFRA_BP0_STA               0x0228u
#define MTK_INFRA_BP0_MD_MASK           0x00000080u

#define MTK_INFRA_BP1_SET               0x0B84u
#define MTK_INFRA_BP1_CLR               0x0B88u
#define MTK_INFRA_BP1_STA               0x0B90u
#define MTK_INFRA_BP1_MD_MASK           0x00008401u

#define MTK_INFRA_DPMAIF_CTRL           0x0C00u
#define MTK_INFRA_DPMAIF_IP_BUSY_MASK   (3u << 12)
#define MTK_INFRA_DPMAIF_MD2AP_WAKE_BIT (1u << 13)

/* PIO SIM1 / SIM2 hot-plug pins (pio@10005000 bank 0) */
#define MTK_PIO_DIN0                    0x0200u
#define MTK_GPIO_SIM1_HOTPLUG_PIN       23u
#define MTK_GPIO_SIM2_HOTPLUG_PIN       24u
#define MTK_GPIO_SIM1_HOTPLUG_BIT       (1u << 23)
#define MTK_GPIO_SIM2_HOTPLUG_BIT       (1u << 24)

/* =========================================================================
 * AP_CCIF0 / MD_CCIF0 Registers & Gen95 Queue Geometry
 * ========================================================================= */
#define MTK_APCCIF_CON                  0x0000u
#define MTK_APCCIF_BUSY                 0x0004u
#define MTK_APCCIF_START                0x0008u
#define MTK_APCCIF_TCHNUM               0x000Cu
#define MTK_APCCIF_RCHNUM               0x0010u
#define MTK_APCCIF_ACK                  0x0014u
#define MTK_APCCIF_IRQ0_MASK            0x0020u
#define MTK_APCCIF_IRQ1_MASK            0x0024u
#define MTK_APCCIF_CHDATA               0x0100u

#define MTK_CCIF_SRAM_SIZE              512u
#define MTK_CCIF_QUEUE_NUM              16u
#define MTK_CCIF_RINGQ_SRAM             15u
#define MTK_CCIF_H2D_EX_ACK             16u
#define MTK_CCIF_D2H_EX_INIT            16u
#define MTK_CCIF_D2H_EX_INIT_DONE       17u
#define MTK_CCIF_D2H_EX_CLEARQ_DONE     18u
#define MTK_CCIF_D2H_EX_ALLQ_RESET      19u
#define MTK_CCIF_AP_MD_PEER_WAKEUP      20u
#define MTK_CCIF_AP_MD_SEQ_ERR          21u
#define MTK_CCIF_AP_MD_DATA_NOTIFY      23u
#define MTK_CCIF_EXP_QUEUE_MASK         0xFFFF0000u

#define MTK_CCIF_AUD_QUEUE              0u
#define MTK_CCIF_RPC_QUEUE              1u
#define MTK_CCIF_FS_QUEUE               4u
#define MTK_CCIF_AT_QUEUE               5u

#define MTK_CCIF_RTBN_MAGIC             0x7274626Eu /* "rtbn" */

/* CCCI logical channels */
#define MTK_CCCI_CH_CONTROL_RX          0u
#define MTK_CCCI_CH_CONTROL_TX          1u
#define MTK_CCCI_CH_SYSTEM_RX           2u
#define MTK_CCCI_CH_SYSTEM_TX           3u
#define MTK_CCCI_CH_PCM_RX              4u
#define MTK_CCCI_CH_PCM_TX              5u
#define MTK_CCCI_CH_UART2_RX            10u
#define MTK_CCCI_CH_UART2_TX            12u
#define MTK_CCCI_CH_FS_RX               14u
#define MTK_CCCI_CH_FS_TX               15u
#define MTK_CCCI_CH_RPC_RX              32u
#define MTK_CCCI_CH_RPC_TX              33u
#define MTK_CCCI_CH_STATUS_RX           67u
#define MTK_CCCI_CH_STATUS_TX           68u
#define MTK_CCCI_MAX_CH                 256u

#define MTK_CCCI_SEQ_MASK               0x7FFFu
#define MTK_CCCI_ASSERT_BIT             0x8000u
#define MTK_CCCI_AT_MTU                 3456u
#define MTK_CCCI_MAX_PKT                3476u

/* Control channel message IDs */
#define MTK_CCCI_MD_INIT_START_BOOT     0x00000000u
#define MTK_CCCI_MD_EX                  0x00000004u
#define MTK_CCCI_DRV_VER_ERROR          0x00000005u
#define MTK_CCCI_MD_EX_REC_OK           0x00000006u
#define MTK_CCCI_MD_EX_PASS             0x00000008u
#define MTK_CCCI_MD_INIT_CHK_ID         0x5555FFFFu

/* Runtime feature handshake patterns & constants */
#define MTK_CCCI_MD_FEATURE_PATTERN     0x49434343u /* "ICCC" */
#define MTK_CCCI_AP_FEATURE_PATTERN     0x43434349u /* "CCCI" */
#define MTK_CCCI_FEATURE_COUNT          64u
#define MTK_CCCI_RT_FEATURE_MAX         50u

#define MTK_CCCI_FEAT_NOT_EXIST         0u
#define MTK_CCCI_FEAT_NOT_SUPPORT       1u
#define MTK_CCCI_FEAT_MUST_SUPPORT      2u
#define MTK_CCCI_FEAT_OPTIONAL          3u
#define MTK_CCCI_FEAT_BACKWARD_COMPAT   4u

#define MTK_CCCI_FEAT_MASK(v)           ((uint8_t)((v) & 0x0Fu))
#define MTK_CCCI_FEAT_VER(v)            ((uint8_t)(((v) >> 4) & 0x0Fu))
#define MTK_CCCI_FEAT_PACK(m, ver)      ((uint8_t)(((m) & 0x0Fu) | (((ver) & 0x0Fu) << 4)))

#define MTK_CCCI_SHM_SUPPORT_MULTI_MPU  2u
#define MTK_CCCI_MD_CCMNI_MTU           0x00000DF0u
#define MTK_CCCI_MD_WMID_DEFAULT        0x00000039u

/* Gen95 runtime feature IDs */
enum MtkCcciRtFeatId {
    MTK_RT_FEAT_BOOT_INFO        = 0,
    MTK_RT_FEAT_EXCEPTION_SHM    = 1,
    MTK_RT_FEAT_CCIF_SHM         = 2,
    MTK_RT_FEAT_SMART_LOG_SHM    = 3,
    MTK_RT_FEAT_MD1MD3_SHM       = 4,
    MTK_RT_FEAT_MISC_DMA_REMAP   = 5,
    MTK_RT_FEAT_MISC_RTC_32K     = 6,
    MTK_RT_FEAT_MISC_RANDOM_SEED = 7,
    MTK_RT_FEAT_MISC_GPS_COCLOCK = 8,
    MTK_RT_FEAT_MISC_SBP_ID      = 9,
    MTK_RT_FEAT_MISC_CCCI        = 10,
    MTK_RT_FEAT_MISC_CLIB_TIME   = 11,
    MTK_RT_FEAT_MISC_C2K         = 12,
    MTK_RT_FEAT_MD_IMAGE_START   = 13,
    MTK_RT_FEAT_CCISM_SHM        = 14,
    MTK_RT_FEAT_CCB_SHM          = 15,
    MTK_RT_FEAT_DHL_RAW_SHM      = 16,
    MTK_RT_FEAT_DT_NETD_SHM      = 17,
    MTK_RT_FEAT_DT_USB_SHM       = 18,
    MTK_RT_FEAT_EE_AFTER_EPOF    = 19,
    MTK_RT_FEAT_AP_CCMNI_MTU     = 20,
    MTK_RT_FEAT_LWA_SHM          = 25,
    MTK_RT_FEAT_AUDIO_RAW_SHM    = 26,
    MTK_RT_FEAT_MULTI_MD_MPU     = 27,
    MTK_RT_FEAT_CCISM_EXP_SHM    = 28,
    MTK_RT_FEAT_MD_CONSYS_SHM    = 30,
    MTK_RT_FEAT_MD_USIP_SHM      = 31,
    MTK_RT_FEAT_MD_MTEE_ENABLE   = 32,
    MTK_RT_FEAT_AMMS_DRDI_COPY   = 45,
    MTK_RT_FEAT_MD_DATA_SMEM     = 49
};

/* Verified MT6789 Gen95 NC/C-SMEM default layout */
#define MTK_MD_NC_SMEM_MD_BASE          0x40000000u
#define MTK_MD_C_SMEM_MD_BASE           0x48000000u

#define MTK_NC_OFF_MDCCCI_DBG           0x00800000u
#define MTK_NC_OFF_MDSS_DBG             0x00800800u
#define MTK_NC_SZ_MDSS_DBG              0x00003800u
#define MTK_NC_SZ_EE_TOTAL              0x00010000u
#define MTK_NC_OFF_RUNTIME_AP           0x0080E800u
#define MTK_NC_SZ_RUNTIME_AP            0x00000800u
#define MTK_NC_OFF_RUNTIME_MD           0x0080F000u
#define MTK_NC_SZ_RUNTIME_MD            0x00000800u
#define MTK_NC_OFF_DBM                  0x0080FE00u
#define MTK_NC_SZ_DBM_BODY              160u
#define MTK_NC_OFF_CCISM_SCP            0x00810000u
#define MTK_NC_SZ_CCISM_SCP             0x00008000u
#define MTK_NC_OFF_CCB_CTRL             0x00818000u
#define MTK_NC_SZ_CCB_CTRL              0x00001000u
#define MTK_NC_OFF_NETD                 0x00819000u
#define MTK_NC_SZ_NETD                  0x00002000u
#define MTK_NC_OFF_USB                  0x0081B000u
#define MTK_NC_SZ_USB                   0x00001000u
#define MTK_NC_OFF_AUDIO                0x0081C000u
#define MTK_NC_SZ_AUDIO                 0x0000D000u
#define MTK_NC_OFF_CCISM_MCU            0x00829000u
#define MTK_NC_SZ_CCISM_MCU             0x000B4280u
#define MTK_NC_OFF_CCISM_MCU_EXP        0x008DD400u
#define MTK_NC_SZ_CCISM_MCU_EXP         0x0001E400u
#define MTK_NC_OFF_MD_DRDI              0x00900000u
#define MTK_NC_SZ_MD_DRDI               0x00010000u
#define MTK_NC_OFF_MD_DATA              0x00910000u
#define MTK_NC_SZ_MD_DATA               0x00500000u

#define MTK_C_OFF_CCB_DATA              0x00000000u
#define MTK_C_SZ_CCB_DATA               0x0017C000u
#define MTK_C_OFF_DHL_RAW               0x00200000u
#define MTK_C_SZ_DHL_RAW                0x01400000u
#define MTK_C_OFF_CONSYS                0x01600000u
#define MTK_C_SZ_CONSYS                 0x00040000u
#define MTK_C_OFF_USIP                  0x01640000u
#define MTK_C_SZ_USIP                   0x00060000u

#define MTK_CCCI_DBM_GUARD              0x44444444u
#define MTK_CCCI_CCB_GUARD_INIT         0xEEFF0011u

/* Ringbuffer framing constants */
#define MTK_CCCI_RBF_HEADER_MAGIC       0xEE0000EEu
#define MTK_CCCI_RBF_FOOTER_MAGIC       0xFF0000FFu
#define MTK_CCCI_PKG_HEADER_MAGIC       0xAABBAABBu
#define MTK_CCCI_PKG_FOOTER_MAGIC       0xCCDDEEFFu
#define MTK_CCCI_RBF_CTL_LEN            40u

#define MTK_RBF_OFF_RX_READ             0x08u
#define MTK_RBF_OFF_RX_WRITE            0x0Cu
#define MTK_RBF_OFF_RX_LEN              0x10u
#define MTK_RBF_OFF_TX_READ             0x14u
#define MTK_RBF_OFF_TX_WRITE            0x18u
#define MTK_RBF_OFF_TX_LEN              0x1Cu
#define MTK_RBF_OFF_DATA                0x20u

/* LK SMEM user IDs */
enum MtkSmemUserId {
    MTK_SMEM_USER_RAW_DBM          = 0,
    MTK_SMEM_USER_CCB_DHL          = 1,
    MTK_SMEM_USER_RAW_CCB_CTRL     = 4,
    MTK_SMEM_USER_RAW_DHL          = 5,
    MTK_SMEM_USER_RAW_NETD         = 7,
    MTK_SMEM_USER_RAW_USB          = 8,
    MTK_SMEM_USER_RAW_AUDIO        = 9,
    MTK_SMEM_USER_RAW_MDCCCI_DBG   = 12,
    MTK_SMEM_USER_RAW_MDSS_DBG     = 13,
    MTK_SMEM_USER_RAW_RUNTIME_DATA = 14,
    MTK_SMEM_USER_CCISM_SCP        = 16,
    MTK_SMEM_USER_CCISM_MCU        = 19,
    MTK_SMEM_USER_CCISM_MCU_EXP    = 20,
    MTK_SMEM_USER_RAW_MD_CONSYS    = 22,
    MTK_SMEM_USER_RAW_USIP         = 24,
    MTK_SMEM_USER_MD_DRDI          = 41,
    MTK_SMEM_USER_MD_DATA          = 42
};

/* =========================================================================
 * DPMAIF v1 Hardware Registers & Descriptors (MT6789 verified)
 * ========================================================================= */
/* AO_DL (+0x400 inside 0x10014000) */
#define MTK_DPMAIF_AO_DL_PKTINFO_CON0       (MTK_DPMAIF_AO_DL_OFF + 0x0000u)
#define MTK_DPMAIF_AO_DL_PKTINFO_CON1       (MTK_DPMAIF_AO_DL_OFF + 0x0004u)
#define MTK_DPMAIF_AO_DL_PKTINFO_CON2       (MTK_DPMAIF_AO_DL_OFF + 0x0008u)
#define MTK_DPMAIF_AO_DL_RDY_CHK_THRES      (MTK_DPMAIF_AO_DL_OFF + 0x000Cu)
#define MTK_DPMAIF_AO_DL_BAT_STA2           (MTK_DPMAIF_AO_DL_OFF + 0x0018u)
#define MTK_DPMAIF_AO_DL_PIT_STA2           (MTK_DPMAIF_AO_DL_OFF + 0x0028u)
#define MTK_DPMAIF_AO_DL_RDY_CHK_FRG_THRES  (MTK_DPMAIF_AO_DL_OFF + 0x0030u)

/* PD_UL (+0x000 inside 0x1022D000) */
#define MTK_DPMAIF_PD_UL_CHNL_ARB0          (MTK_DPMAIF_PD_UL_OFF + 0x0010u)
#define MTK_DPMAIF_PD_UL_CHNL_CON0(q)       (MTK_DPMAIF_PD_UL_OFF + 0x0020u + 0x10u * (q))
#define MTK_DPMAIF_PD_UL_CHNL_CON1(q)       (MTK_DPMAIF_PD_UL_OFF + 0x0024u + 0x10u * (q))

/* PD_DL (+0x100 inside 0x1022D000) */
#define MTK_DPMAIF_PD_DL_BAT_INIT           (MTK_DPMAIF_PD_DL_OFF + 0x0000u)
#define MTK_DPMAIF_PD_DL_BAT_ADD            (MTK_DPMAIF_PD_DL_OFF + 0x0004u)
#define MTK_DPMAIF_PD_DL_BAT_INIT_CON0      (MTK_DPMAIF_PD_DL_OFF + 0x0008u)
#define MTK_DPMAIF_PD_DL_BAT_INIT_CON1      (MTK_DPMAIF_PD_DL_OFF + 0x000Cu)
#define MTK_DPMAIF_PD_DL_PIT_INIT           (MTK_DPMAIF_PD_DL_OFF + 0x0020u)
#define MTK_DPMAIF_PD_DL_PIT_ADD            (MTK_DPMAIF_PD_DL_OFF + 0x0024u)
#define MTK_DPMAIF_PD_DL_PIT_INIT_CON0      (MTK_DPMAIF_PD_DL_OFF + 0x0028u)
#define MTK_DPMAIF_PD_DL_PIT_INIT_CON1      (MTK_DPMAIF_PD_DL_OFF + 0x002Cu)
#define MTK_DPMAIF_PD_DL_PIT_INIT_CON3      (MTK_DPMAIF_PD_DL_OFF + 0x0034u)
#define MTK_DPMAIF_PD_DL_DBG_STA1           (MTK_DPMAIF_PD_DL_OFF + 0x00B4u)

/* PD_MISC (+0x400 inside 0x1022D000) */
#define MTK_DPMAIF_PD_AP_UL_L2TISAR0        (MTK_DPMAIF_PD_MISC_OFF + 0x0000u)
#define MTK_DPMAIF_PD_AP_UL_L2TIMR0         (MTK_DPMAIF_PD_MISC_OFF + 0x0004u)
#define MTK_DPMAIF_PD_AP_UL_L2TICR0         (MTK_DPMAIF_PD_MISC_OFF + 0x0008u)
#define MTK_DPMAIF_PD_AP_UL_L2TISR0         (MTK_DPMAIF_PD_MISC_OFF + 0x000Cu)
#define MTK_DPMAIF_PD_AP_DL_L2TISAR0        (MTK_DPMAIF_PD_MISC_OFF + 0x0050u)
#define MTK_DPMAIF_PD_AP_DL_L2TIMR0         (MTK_DPMAIF_PD_MISC_OFF + 0x0054u)
#define MTK_DPMAIF_PD_AP_DL_L2TIMCR0        (MTK_DPMAIF_PD_MISC_OFF + 0x0058u)
#define MTK_DPMAIF_PD_AP_DL_L2TIMSR0        (MTK_DPMAIF_PD_MISC_OFF + 0x005Cu)
#define MTK_DPMAIF_PD_AP_IP_BUSY            (MTK_DPMAIF_PD_MISC_OFF + 0x0060u)
#define MTK_DPMAIF_PD_AP_DLUL_IP_BUSY_MASK  (MTK_DPMAIF_PD_MISC_OFF + 0x0064u)
#define MTK_DPMAIF_PD_AP_CG_EN              (MTK_DPMAIF_PD_MISC_OFF + 0x0068u)
#define MTK_DPMAIF_PD_AP_CODA_VER           (MTK_DPMAIF_PD_MISC_OFF + 0x006Cu)

/* PD_MD_MISC (0x1022C000) */
#define MTK_DPMAIF_PD_MD_L1TISR0            0x001Cu
#define MTK_DPMAIF_MD_SMEM_UL_DOORBELL      0x00000003u

/* DPMAIF bitfields */
#define MTK_DPMAIF_DL_ADD_UPDATE            (1u << 31)
#define MTK_DPMAIF_DL_ADD_NOT_READY         (1u << 31)
#define MTK_DPMAIF_DL_BAT_FRG_ADD           (1u << 16)
#define MTK_DPMAIF_DL_BAT_INIT_ALLSET       (1u << 0)
#define MTK_DPMAIF_DL_BAT_FRG_INIT          (1u << 16)
#define MTK_DPMAIF_DL_BAT_INIT_EN           (1u << 31)
#define MTK_DPMAIF_DL_BAT_INIT_NOT_READY    (1u << 31)
#define MTK_DPMAIF_DL_PIT_INIT_ALLSET       (1u << 0)
#define MTK_DPMAIF_DL_PIT_INIT_EN           (1u << 31)
#define MTK_DPMAIF_DL_PIT_INIT_NOT_READY    (1u << 31)
#define MTK_DPMAIF_BAT_EN_BIT               (1u << 16)
#define MTK_DPMAIF_PIT_EN_BIT               (1u << 0)
#define MTK_DPMAIF_CHKSUM_ON_BIT            (1u << 31)
#define MTK_DPMAIF_PKT_ALIGN_EN_BIT         (1u << 23)
#define MTK_DPMAIF_FRG_FEAT_EN_BIT          (1u << 28)

#define MTK_DPMAIF_UL_L2INTR_EN_MSK         0x000FFF0Fu
#define MTK_DPMAIF_DL_INT_QDONE_BIT         (1u << 0)
#define MTK_DPMAIF_DL_INT_SKB_LEN_ERR       (1u << 1)
#define MTK_DPMAIF_DL_INT_MTU_ERR           (1u << 6)
#define MTK_DPMAIF_DL_L2INTR_EN_MSK         (MTK_DPMAIF_DL_INT_QDONE_BIT | \
                                             MTK_DPMAIF_DL_INT_SKB_LEN_ERR | \
                                             MTK_DPMAIF_DL_INT_MTU_ERR)

/* DPMAIF ring geometry */
#define MTK_DPMAIF_MAX_NETIF                21u
#define MTK_DPMAIF_HW_TXQ_NUM               4u
#define MTK_DPMAIF_HW_DRB_CNT               2048u
#define MTK_DPMAIF_BAT_CNT                  1024u
#define MTK_DPMAIF_PIT_CNT                  (MTK_DPMAIF_BAT_CNT * 2u)
#define MTK_DPMAIF_PKT_SZ                   (128u * 13u) /* 1664 B */
#define MTK_DPMAIF_FRG_SZ                   (128u * 15u) /* 1920 B */
#define MTK_DPMAIF_HW_MTU                   (3u * 1024u + 8u)
#define MTK_DPMAIF_BAT_REMAIN               64u
#define MTK_DPMAIF_CHK_PIT_NUM              6u
#define MTK_DPMAIF_CHK_BAT_NUM              3u
#define MTK_DPMAIF_CHK_FRG_NUM              3u

#define MTK_DPMAIF_SMEM_UL_QNUM             3u
#define MTK_DPMAIF_SMEM_UL_QSIZE            1024u
#define MTK_DPMAIF_SMEM_SLOT_SZ             1600u

#define MTK_DPMAIF_DES_PT_PD                0u
#define MTK_DPMAIF_DES_PT_MSG               1u
#define MTK_DPMAIF_DRB_DTYP_PD              0u
#define MTK_DPMAIF_DRB_DTYP_MSG             1u

/* MKIMG header magic (stock/modem_a.img) */
#define MTK_MKIMG_MAGIC                     0x58881688u
#define MTK_MKIMG_EXT_MAGIC                 0x58891689u

/* =========================================================================
 * Packed Wire Structures (exact Gen95 / MT6789 layout)
 * ========================================================================= */
#if defined(__GNUC__) || defined(__clang__)
#define MTK_MODEM_PACKED __attribute__((packed))
#else
#define MTK_MODEM_PACKED
#endif

typedef struct MTK_MODEM_PACKED MtkMkimgHeader {
    uint32_t magic;
    uint32_t dsize;
    char     name[32];
    uint32_t maddr;
    uint32_t mode;
    uint32_t ext_magic;
    uint32_t hdr_size;
    uint32_t hdr_version;
    uint32_t img_type;
    uint32_t img_list_end;
    uint32_t align_size;
    uint32_t dsize_extend;
    uint32_t maddr_extend;
} MtkMkimgHeader;

typedef struct MTK_MODEM_PACKED MtkCcciHeader {
    uint32_t data[2];
    uint16_t channel;
    uint16_t seq_assert;
    uint32_t reserved;
} MtkCcciHeader;

typedef struct MTK_MODEM_PACKED MtkCcciMdQuery {
    uint32_t head_pattern;
    uint8_t  feature_set[MTK_CCCI_FEATURE_COUNT];
    uint32_t tail_pattern;
    uint8_t  reserved[152];
} MtkCcciMdQuery;

typedef struct MTK_MODEM_PACKED MtkCcciApQueryV2_1 {
    uint32_t head_pattern;
    uint8_t  feature_set[MTK_CCCI_FEATURE_COUNT];
    uint32_t share_memory_support;
    uint32_t ap_runtime_data_addr;
    uint32_t ap_runtime_data_size;
    uint32_t md_runtime_data_addr;
    uint32_t md_runtime_data_size;
    uint32_t noncached_mpu_start_addr;
    uint32_t noncached_mpu_total_size;
    uint32_t cached_mpu_start_addr;
    uint32_t cached_mpu_total_size;
    uint32_t reserve_addr[12];
    uint32_t tail_pattern;
} MtkCcciApQueryV2_1;

typedef struct MTK_MODEM_PACKED MtkCcciSramLayout {
    MtkCcciHeader      dl_header;
    MtkCcciMdQuery     md_rt_data;
    MtkCcciHeader      up_header;
    MtkCcciApQueryV2_1 ap_rt_data;
} MtkCcciSramLayout;

typedef struct MTK_MODEM_PACKED MtkCcciRtFeature {
    uint8_t  feature_id;
    uint8_t  support_info;
    uint8_t  reserved[2];
    uint32_t data_len;
} MtkCcciRtFeature;

typedef struct MTK_MODEM_PACKED MtkCcciRtBootInfo {
    uint32_t boot_channel;
    uint32_t booting_start_id;
    uint32_t boot_attributes;
    uint32_t boot_ready_id;
} MtkCcciRtBootInfo;

typedef struct MTK_MODEM_PACKED MtkCcciRtShm {
    uint32_t addr;
    uint32_t size;
} MtkCcciRtShm;

typedef struct MTK_MODEM_PACKED MtkCcciRtMisc {
    uint32_t feature[4];
} MtkCcciRtMisc;

typedef struct MTK_MODEM_PACKED MtkCcciCcbHdr {
    uint32_t dl_guard_band;
    uint32_t dl_alloc_index;
    uint32_t dl_free_index;
    uint32_t dl_read_index;
    uint32_t dl_write_index;
    uint32_t dl_page_size;
    uint32_t dl_data_buffer_size;
    uint32_t dl_guard_band_e;
    uint32_t ul_guard_band;
    uint32_t ul_alloc_index;
    uint32_t ul_free_index;
    uint32_t ul_read_index;
    uint32_t ul_write_index;
    uint32_t ul_page_size;
    uint32_t ul_data_buffer_size;
    uint32_t ul_guard_band_e;
} MtkCcciCcbHdr;

typedef struct MTK_MODEM_PACKED MtkLkTagV1 {
    char     name[16];
    uint32_t data_off;
    uint32_t data_sz;
    uint32_t next_off;
} MtkLkTagV1;

typedef struct MTK_MODEM_PACKED MtkLkTagV2 {
    char     name[64];
    uint32_t data_off;
    uint32_t data_sz;
    uint32_t next_off;
} MtkLkTagV2;

typedef struct MTK_MODEM_PACKED MtkLkNcSmemNode {
    uint32_t ap_offset;
    uint32_t md_offset;
    uint32_t size;
    uint32_t id;
} MtkLkNcSmemNode;

typedef struct MTK_MODEM_PACKED MtkLkRtSmemRegion {
    uint64_t base_ap_view_phy;
    uint64_t base_ap_view_vir;
    uint32_t id;
    uint32_t ap_offset;
    uint32_t size;
    uint32_t align;
    uint32_t flags;
    uint32_t md_offset;
} MtkLkRtSmemRegion;

typedef struct MTK_MODEM_PACKED MtkLkCsmemItem {
    uint64_t csmem_buffer_addr;
    uint32_t md_offset;
    uint32_t csmem_buffer_size;
    uint32_t item_cnt;
} MtkLkCsmemItem;

/* DPMAIF v1 hardware descriptors */
typedef struct MTK_MODEM_PACKED MtkDpmaifPit {
    uint32_t w0;
    uint32_t w1;
    uint32_t w2;
} MtkDpmaifPit;

typedef struct MTK_MODEM_PACKED MtkDpmaifBat {
    uint32_t addr_lo;
    uint32_t addr_hi;
} MtkDpmaifBat;

typedef struct MTK_MODEM_PACKED MtkDpmaifDrb {
    uint32_t w0;
    uint32_t w1;
} MtkDpmaifDrb;

typedef struct MTK_MODEM_PACKED MtkDpmaifSmemQinfo {
    uint32_t rd;
    uint32_t wr;
    uint32_t rel;
    uint32_t sz;
} MtkDpmaifSmemQinfo;

/* Legacy CLDMA 16-byte GPD descriptor (Gen93/Gen95 reference parity) */
typedef struct MTK_MODEM_PACKED MtkCldmaGpd {
    uint8_t  flags;          /* bit0=HWO, bit1=BDP, bit2=BPS, bit7=IOC */
    uint8_t  checksum;       /* ~(sum of first 12 bytes with csum=0) */
    uint16_t data_allow_len;
    uint32_t next_gpd_ptr;
    uint32_t data_buff_ptr;
    uint16_t data_len;
    uint8_t  debug_id;
    uint8_t  ext_hi;         /* upper address bits [35:32] */
} MtkCldmaGpd;

#ifdef __cplusplus
static_assert(sizeof(MtkCcciHeader) == 16, "MtkCcciHeader must be 16 B");
static_assert(sizeof(MtkCcciMdQuery) == 224, "MtkCcciMdQuery must be 224 B");
static_assert(sizeof(MtkCcciApQueryV2_1) == 156, "MtkCcciApQueryV2_1 must be 156 B");
static_assert(offsetof(MtkCcciSramLayout, up_header) == 240, "up_header must be at +240");
static_assert(sizeof(MtkCcciSramLayout) <= MTK_CCIF_SRAM_SIZE, "SRAM layout fits in 512 B");
static_assert(sizeof(MtkCcciCcbHdr) == 64, "CCB header must be 64 B");
static_assert(sizeof(MtkLkNcSmemNode) == 16, "LK nc node must be 16 B");
static_assert(sizeof(MtkLkRtSmemRegion) == 40, "LK rt region must be 40 B");
static_assert(sizeof(MtkLkCsmemItem) == 20, "LK csmem item must be 20 B");
static_assert(sizeof(MtkDpmaifPit) == 12, "DPMAIF PIT must be 12 B");
static_assert(sizeof(MtkDpmaifBat) == 8, "DPMAIF BAT must be 8 B");
static_assert(sizeof(MtkDpmaifDrb) == 8, "DPMAIF DRB must be 8 B");
static_assert(sizeof(MtkDpmaifSmemQinfo) == 16, "DPMAIF SMEM qinfo must be 16 B");
static_assert(sizeof(MtkCldmaGpd) == 16, "CLDMA GPD must be 16 B");
#else
_Static_assert(sizeof(MtkCcciHeader) == 16, "MtkCcciHeader must be 16 B");
_Static_assert(sizeof(MtkCcciMdQuery) == 224, "MtkCcciMdQuery must be 224 B");
_Static_assert(sizeof(MtkCcciApQueryV2_1) == 156, "MtkCcciApQueryV2_1 must be 156 B");
_Static_assert(offsetof(MtkCcciSramLayout, up_header) == 240, "up_header must be at +240");
_Static_assert(sizeof(MtkCcciSramLayout) <= MTK_CCIF_SRAM_SIZE, "SRAM layout fits in 512 B");
_Static_assert(sizeof(MtkCcciCcbHdr) == 64, "CCB header must be 64 B");
_Static_assert(sizeof(MtkLkNcSmemNode) == 16, "LK nc node must be 16 B");
_Static_assert(sizeof(MtkLkRtSmemRegion) == 40, "LK rt region must be 40 B");
_Static_assert(sizeof(MtkLkCsmemItem) == 20, "LK csmem item must be 20 B");
_Static_assert(sizeof(MtkDpmaifPit) == 12, "DPMAIF PIT must be 12 B");
_Static_assert(sizeof(MtkDpmaifBat) == 8, "DPMAIF BAT must be 8 B");
_Static_assert(sizeof(MtkDpmaifDrb) == 8, "DPMAIF DRB must be 8 B");
_Static_assert(sizeof(MtkDpmaifSmemQinfo) == 16, "DPMAIF SMEM qinfo must be 16 B");
_Static_assert(sizeof(MtkCldmaGpd) == 16, "CLDMA GPD must be 16 B");
#endif

/* =========================================================================
 * Driver State & I/O Callback Contract
 * ========================================================================= */
typedef enum MtkModemState {
    MTK_MODEM_STATE_INIT      = 0,
    MTK_MODEM_STATE_ABSENT    = 1,
    MTK_MODEM_STATE_PROBED    = 2,
    MTK_MODEM_STATE_PARKED    = 3,
    MTK_MODEM_STATE_BOOTING   = 4,
    MTK_MODEM_STATE_HS1_DONE  = 5,
    MTK_MODEM_STATE_READY     = 6,
    MTK_MODEM_STATE_EXCEPTION = 7,
    MTK_MODEM_STATE_FAILED    = 8
} MtkModemState;

typedef struct MtkModemSmcRes {
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
} MtkModemSmcRes;

typedef struct MtkCcciSmemRegion {
    uint32_t ap_off;
    uint32_t md_addr;
    uint32_t size;
} MtkCcciSmemRegion;

typedef struct MtkCcciSmemLayout {
    MtkCcciSmemRegion mdccci_dbg;
    MtkCcciSmemRegion mdss_dbg;
    uint32_t          ee_total_size;
    MtkCcciSmemRegion runtime_ap;
    MtkCcciSmemRegion runtime_md;
    MtkCcciSmemRegion dbm;
    MtkCcciSmemRegion ccism_scp;
    MtkCcciSmemRegion ccb_ctrl;
    MtkCcciSmemRegion netd;
    MtkCcciSmemRegion usb;
    MtkCcciSmemRegion audio;
    MtkCcciSmemRegion ccism_mcu;
    MtkCcciSmemRegion ccism_mcu_exp;
    MtkCcciSmemRegion md_drdi;
    MtkCcciSmemRegion md_data;
    MtkCcciSmemRegion ccb_data;
    MtkCcciSmemRegion dhl_raw;
    MtkCcciSmemRegion consys;
    MtkCcciSmemRegion usip;
    bool              from_lk_tags;
} MtkCcciSmemLayout;

typedef struct MtkCcciRingbuf {
    uint32_t smem_off;   /* byte offset inside nc_smem */
    uint32_t rx_len;
    uint32_t tx_len;
} MtkCcciRingbuf;

typedef struct MtkSimDebounce {
    bool     valid;
    bool     present;
    bool     raw_prev;
    uint32_t stable_cnt;
    uint32_t edges;
} MtkSimDebounce;

typedef struct MtkModemIoOps {
    uint32_t (*spm_read32)(void *ctx, uint32_t off);
    void     (*spm_write32)(void *ctx, uint32_t off, uint32_t val);
    uint32_t (*infra_read32)(void *ctx, uint32_t off);
    void     (*infra_write32)(void *ctx, uint32_t off, uint32_t val);
    uint32_t (*pio_read32)(void *ctx, uint32_t off);
    uint32_t (*ccif_ap_read32)(void *ctx, uint32_t off);
    void     (*ccif_ap_write32)(void *ctx, uint32_t off, uint32_t val);
    uint32_t (*ccif_md_read32)(void *ctx, uint32_t off);
    void     (*ccif_md_write32)(void *ctx, uint32_t off, uint32_t val);
    uint32_t (*dp_ao_read32)(void *ctx, uint32_t off);
    void     (*dp_ao_write32)(void *ctx, uint32_t off, uint32_t val);
    uint32_t (*dp_pd_read32)(void *ctx, uint32_t off);
    void     (*dp_pd_write32)(void *ctx, uint32_t off, uint32_t val);
    void     (*dp_md_misc_write32)(void *ctx, uint32_t off, uint32_t val);
    void     (*nc_smem_read)(void *ctx, uint32_t off, void *dst, uint32_t len);
    void     (*nc_smem_write)(void *ctx, uint32_t off, const void *src, uint32_t len);
    void     (*nc_smem_zero)(void *ctx, uint32_t off, uint32_t len);
    MtkModemSmcRes (*smc)(void *ctx, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3);
    void     (*delay_us)(void *ctx, uint32_t us);
    uint32_t (*rand_u32)(void *ctx);
    uint64_t (*epoch_sec)(void *ctx);
    void     *ctx;
} MtkModemIoOps;

typedef struct MtkDpmaifState {
    bool     hw_present;
    bool     started;
    uint32_t coda_ver;
    uint32_t smem_qinfo_off[MTK_DPMAIF_SMEM_UL_QNUM];
    uint32_t smem_drb_off[MTK_DPMAIF_SMEM_UL_QNUM];
    uint32_t smem_buf_off[MTK_DPMAIF_SMEM_UL_QNUM];
    uint32_t smem_buf_md_pa[MTK_DPMAIF_SMEM_UL_QNUM];
    uint32_t smem_buf_wr[MTK_DPMAIF_SMEM_UL_QNUM];
    uint16_t pit_rd_idx;
    uint16_t bat_wr_idx;
    uint16_t bat_rel_idx;
    uint16_t frg_wr_idx;
    uint16_t frg_rel_idx;
    uint8_t  cur_chn_idx;
    uint8_t  cur_csum;
    uint32_t tx_pkts;
    uint32_t rx_pkts;
    uint32_t tx_drops;
    uint32_t rx_drops;
} MtkDpmaifState;

typedef struct MtkModemHwState {
    MtkModemIoOps     ops;
    MtkModemState     state;
    bool              hw_present;
    bool              smc_supported;
    bool              lk_verified;
    uint32_t          lk_tag_count;
    bool              sim_active_low;
    uint64_t          boot_status0;
    uint64_t          boot_status1;
    uint64_t          nc_smem_phys;
    uint32_t          nc_smem_size;
    uint64_t          c_smem_phys;
    uint32_t          c_smem_size;
    uint64_t          md_img_phys;
    uint32_t          md_img_size;
    MtkCcciSmemLayout smem;
    MtkCcciRingbuf    rb_normal[MTK_CCIF_QUEUE_NUM];
    MtkCcciRingbuf    rb_exp[MTK_CCIF_QUEUE_NUM];
    uint16_t          tx_seq[MTK_CCCI_MAX_CH];
    MtkSimDebounce    sim1;
    MtkSimDebounce    sim2;
    MtkDpmaifState    dpmaif;
    uint32_t          ccif_rx_pkts;
    uint32_t          ccif_tx_pkts;
    uint32_t          at_rx_pkts;
    uint32_t          at_tx_pkts;
    uint32_t          fs_rx_pkts;
    uint32_t          fs_tx_pkts;
    uint32_t          rpc_rx_pkts;
    uint32_t          rpc_tx_pkts;
    uint32_t          hs1_done;
    uint32_t          hs2_done;
    uint32_t          ex_count;
} MtkModemHwState;

/* =========================================================================
 * Static Gen95 Queue & CCB Tables
 * ========================================================================= */
static inline uint32_t mtk_ccif_rx_qsize(uint32_t q)
{
    static const uint32_t kRx[MTK_CCIF_QUEUE_NUM] = {
        80u * 1024u, 80u * 1024u, 40u * 1024u, 80u * 1024u,
        20u * 1024u, 20u * 1024u, 64u * 1024u,  0u,
         8u * 1024u,  0u,          0u,          0u,
         0u,          0u,          0u,          0u
    };
    return (q < MTK_CCIF_QUEUE_NUM) ? kRx[q] : 0u;
}

static inline uint32_t mtk_ccif_tx_qsize(uint32_t q)
{
    static const uint32_t kTx[MTK_CCIF_QUEUE_NUM] = {
        128u * 1024u, 40u * 1024u,  8u * 1024u, 40u * 1024u,
         20u * 1024u, 20u * 1024u, 64u * 1024u,  0u,
          8u * 1024u,  0u,          0u,          0u,
          0u,          0u,          0u,          0u
    };
    return (q < MTK_CCIF_QUEUE_NUM) ? kTx[q] : 0u;
}

static inline uint32_t mtk_ccif_exp_qsize(uint32_t q)
{
    static const uint32_t kExp[MTK_CCIF_QUEUE_NUM] = {
        12u * 1024u, 32u * 1024u, 8u * 1024u, 0u,
         0u,          0u,         8u * 1024u, 0u,
         0u,          0u,         0u,         0u,
         0u,          0u,         0u,         0u
    };
    return (q < MTK_CCIF_QUEUE_NUM) ? kExp[q] : 0u;
}

static inline uint32_t mtk_modem_align8(uint32_t n)
{
    return (n + 7u) & ~7u;
}

static inline uint32_t mtk_dp_ring_next(uint32_t sz, uint32_t idx, uint32_t cnt)
{
    idx += cnt;
    if (sz > 0u && idx >= sz) {
        idx -= sz;
    }
    return idx;
}

static inline uint32_t mtk_dp_ring_readable(uint32_t sz, uint32_t rd, uint32_t wr)
{
    return (wr >= rd) ? (wr - rd) : (sz + wr - rd);
}

static inline uint32_t mtk_dp_ring_writeable(uint32_t sz, uint32_t rel, uint32_t wr)
{
    return (wr < rel) ? (rel - wr - 1u) : (sz + rel - wr - 1u);
}

static inline uint32_t mtk_dp_ring_releasable(uint32_t sz, uint32_t rel, uint32_t rd)
{
    return (rel <= rd) ? (rd - rel) : (sz + rd - rel);
}

/* =========================================================================
 * MKIMG (stock/modem_a.img) Header Parser & CLDMA GPD Checksum Helper
 * ========================================================================= */
static inline bool mtk_mkimg_parse_header(const uint8_t *buf, size_t len,
                                          MtkMkimgHeader *out_hdr,
                                          uint32_t *out_next_off)
{
    if (!buf || len < sizeof(MtkMkimgHeader) || !out_hdr) {
        return false;
    }
    MtkMkimgHeader hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != MTK_MKIMG_MAGIC) {
        return false;
    }
    uint32_t hsz = (hdr.ext_magic == MTK_MKIMG_EXT_MAGIC && hdr.hdr_size >= sizeof(hdr))
                       ? hdr.hdr_size
                       : 512u;
    uint32_t step = hsz + hdr.dsize;
    if (step < hsz) {
        return false;
    }
    if (hdr.align_size > 1u && (hdr.align_size & (hdr.align_size - 1u)) == 0u) {
        uint32_t mask = hdr.align_size - 1u;
        uint32_t aligned = (step + mask) & ~mask;
        if (aligned < step) {
            return false;
        }
        step = aligned;
    }
    *out_hdr = hdr;
    if (out_next_off) {
        *out_next_off = step;
    }
    return true;
}

static inline uint8_t mtk_cldma_gpd_checksum(const MtkCldmaGpd *gpd)
{
    uint8_t bytes[12];
    memcpy(bytes, gpd, sizeof(bytes));
    bytes[1] = 0u;
    uint32_t sum = 0u;
    for (size_t i = 0u; i < sizeof(bytes); ++i) {
        sum += bytes[i];
    }
    return (uint8_t)(0xFFu - (sum & 0xFFu));
}

static inline bool mtk_cldma_gpd_verify(const MtkCldmaGpd *gpd)
{
    if (!gpd) {
        return false;
    }
    return gpd->checksum == mtk_cldma_gpd_checksum(gpd);
}

/* =========================================================================
 * SMEM Default Layout & LK ccci_tag_mem Parser (v1 16B & v2 64B)
 * ========================================================================= */
static inline void mtk_modem_init_smem_defaults(MtkCcciSmemLayout *s)
{
    memset(s, 0, sizeof(*s));
    s->mdccci_dbg.ap_off    = MTK_NC_OFF_MDCCCI_DBG;
    s->mdccci_dbg.md_addr   = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_MDCCCI_DBG;
    s->mdccci_dbg.size      = 0x800u;

    s->mdss_dbg.ap_off      = MTK_NC_OFF_MDSS_DBG;
    s->mdss_dbg.md_addr     = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_MDSS_DBG;
    s->mdss_dbg.size        = MTK_NC_SZ_MDSS_DBG;

    s->ee_total_size        = MTK_NC_SZ_EE_TOTAL;

    s->runtime_ap.ap_off    = MTK_NC_OFF_RUNTIME_AP;
    s->runtime_ap.md_addr   = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_RUNTIME_AP;
    s->runtime_ap.size      = MTK_NC_SZ_RUNTIME_AP;

    s->runtime_md.ap_off    = MTK_NC_OFF_RUNTIME_MD;
    s->runtime_md.md_addr   = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_RUNTIME_MD;
    s->runtime_md.size      = MTK_NC_SZ_RUNTIME_MD;

    s->dbm.ap_off           = MTK_NC_OFF_DBM;
    s->dbm.md_addr          = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_DBM;
    s->dbm.size             = MTK_NC_SZ_DBM_BODY + 16u;

    s->ccism_scp.ap_off     = MTK_NC_OFF_CCISM_SCP;
    s->ccism_scp.md_addr    = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_CCISM_SCP;
    s->ccism_scp.size       = MTK_NC_SZ_CCISM_SCP;

    s->ccb_ctrl.ap_off      = MTK_NC_OFF_CCB_CTRL;
    s->ccb_ctrl.md_addr     = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_CCB_CTRL;
    s->ccb_ctrl.size        = MTK_NC_SZ_CCB_CTRL;

    s->netd.ap_off          = MTK_NC_OFF_NETD;
    s->netd.md_addr         = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_NETD;
    s->netd.size            = MTK_NC_SZ_NETD;

    s->usb.ap_off           = MTK_NC_OFF_USB;
    s->usb.md_addr          = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_USB;
    s->usb.size             = MTK_NC_SZ_USB;

    s->audio.ap_off         = MTK_NC_OFF_AUDIO;
    s->audio.md_addr        = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_AUDIO;
    s->audio.size           = MTK_NC_SZ_AUDIO;

    s->ccism_mcu.ap_off     = MTK_NC_OFF_CCISM_MCU;
    s->ccism_mcu.md_addr    = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_CCISM_MCU;
    s->ccism_mcu.size       = MTK_NC_SZ_CCISM_MCU;

    s->ccism_mcu_exp.ap_off  = MTK_NC_OFF_CCISM_MCU_EXP;
    s->ccism_mcu_exp.md_addr = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_CCISM_MCU_EXP;
    s->ccism_mcu_exp.size    = MTK_NC_SZ_CCISM_MCU_EXP;

    s->md_drdi.ap_off       = MTK_NC_OFF_MD_DRDI;
    s->md_drdi.md_addr      = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_MD_DRDI;
    s->md_drdi.size         = MTK_NC_SZ_MD_DRDI;

    s->md_data.ap_off       = MTK_NC_OFF_MD_DATA;
    s->md_data.md_addr      = MTK_MD_NC_SMEM_MD_BASE + MTK_NC_OFF_MD_DATA;
    s->md_data.size         = MTK_NC_SZ_MD_DATA;

    s->ccb_data.ap_off      = MTK_C_OFF_CCB_DATA;
    s->ccb_data.md_addr     = MTK_MD_C_SMEM_MD_BASE + MTK_C_OFF_CCB_DATA;
    s->ccb_data.size        = MTK_C_SZ_CCB_DATA;

    s->dhl_raw.ap_off       = MTK_C_OFF_DHL_RAW;
    s->dhl_raw.md_addr      = MTK_MD_C_SMEM_MD_BASE + MTK_C_OFF_DHL_RAW;
    s->dhl_raw.size         = MTK_C_SZ_DHL_RAW;

    s->consys.ap_off        = MTK_C_OFF_CONSYS;
    s->consys.md_addr       = MTK_MD_C_SMEM_MD_BASE + MTK_C_OFF_CONSYS;
    s->consys.size          = MTK_C_SZ_CONSYS;

    s->usip.ap_off          = MTK_C_OFF_USIP;
    s->usip.md_addr         = MTK_MD_C_SMEM_MD_BASE + MTK_C_OFF_USIP;
    s->usip.size            = MTK_C_SZ_USIP;
}

static inline bool mtk_modem_tag_name_valid(const char *name, size_t max_len)
{
    size_t len = 0u;
    for (size_t i = 0u; i < max_len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c == 0u) {
            break;
        }
        if (c < 0x20u || c > 0x7Eu) {
            return false;
        }
        ++len;
    }
    return len >= 3u && len < max_len;
}

static inline bool mtk_modem_tag_eq(const char *name, size_t max_len, const char *lit)
{
    size_t i = 0u;
    while (i < max_len && lit[i] != '\0') {
        if (name[i] != lit[i]) {
            return false;
        }
        ++i;
    }
    return (i < max_len && name[i] == '\0' && lit[i] == '\0');
}

static inline void mtk_modem_apply_lk_smem(MtkCcciSmemLayout *s, uint32_t id,
                                           uint32_t ap_off, uint32_t md_addr,
                                           uint32_t size, bool is_cache,
                                           bool *saw_dhl_raw)
{
    if (size == 0u) {
        return;
    }
    MtkCcciSmemRegion r;
    r.ap_off  = ap_off;
    r.md_addr = md_addr;
    r.size    = size;

    if (!is_cache) {
        switch (id) {
        case MTK_SMEM_USER_RAW_DBM:          s->dbm = r; break;
        case MTK_SMEM_USER_RAW_CCB_CTRL:     s->ccb_ctrl = r; break;
        case MTK_SMEM_USER_RAW_NETD:         s->netd = r; break;
        case MTK_SMEM_USER_RAW_USB:          s->usb = r; break;
        case MTK_SMEM_USER_RAW_AUDIO:        s->audio = r; break;
        case MTK_SMEM_USER_RAW_MDCCCI_DBG:   s->mdccci_dbg = r; break;
        case MTK_SMEM_USER_RAW_MDSS_DBG:     s->mdss_dbg = r; break;
        case MTK_SMEM_USER_RAW_RUNTIME_DATA:
            if (size >= MTK_NC_SZ_RUNTIME_AP + MTK_NC_SZ_RUNTIME_MD) {
                s->runtime_ap.ap_off  = ap_off;
                s->runtime_ap.md_addr = md_addr;
                s->runtime_ap.size    = MTK_NC_SZ_RUNTIME_AP;
                s->runtime_md.ap_off  = ap_off + MTK_NC_SZ_RUNTIME_AP;
                s->runtime_md.md_addr = md_addr + MTK_NC_SZ_RUNTIME_AP;
                s->runtime_md.size    = MTK_NC_SZ_RUNTIME_MD;
            }
            break;
        case MTK_SMEM_USER_CCISM_SCP:        s->ccism_scp = r; break;
        case MTK_SMEM_USER_CCISM_MCU:        s->ccism_mcu = r; break;
        case MTK_SMEM_USER_CCISM_MCU_EXP:    s->ccism_mcu_exp = r; break;
        case MTK_SMEM_USER_MD_DRDI:          s->md_drdi = r; break;
        case MTK_SMEM_USER_MD_DATA:          s->md_data = r; break;
        default: break;
        }
        s->from_lk_tags = true;
        return;
    }

    switch (id) {
    case MTK_SMEM_USER_CCB_DHL:
        if (size >= MTK_C_SZ_CCB_DATA) {
            s->ccb_data.ap_off  = ap_off;
            s->ccb_data.md_addr = md_addr;
            s->ccb_data.size    = MTK_C_SZ_CCB_DATA;
            if (!(*saw_dhl_raw) && size > MTK_C_OFF_DHL_RAW) {
                s->dhl_raw.ap_off  = ap_off + MTK_C_OFF_DHL_RAW;
                s->dhl_raw.md_addr = md_addr + MTK_C_OFF_DHL_RAW;
                s->dhl_raw.size    = size - MTK_C_OFF_DHL_RAW;
            }
        } else {
            s->ccb_data = r;
        }
        break;
    case MTK_SMEM_USER_RAW_DHL:
        s->dhl_raw = r;
        *saw_dhl_raw = true;
        break;
    case MTK_SMEM_USER_RAW_MD_CONSYS:
        s->consys = r;
        break;
    case MTK_SMEM_USER_RAW_USIP:
        s->usip = r;
        break;
    default:
        break;
    }
    s->from_lk_tags = true;
}

static inline uint32_t mtk_modem_parse_lk_tags(MtkModemHwState *s,
                                               const uint8_t *tag_mem,
                                               uint32_t tag_size)
{
    if (!s || !tag_mem || tag_size < sizeof(MtkLkTagV1)) {
        return 0u;
    }

    bool found_md = false;
    bool saw_dhl_raw = false;
    uint32_t cnt = 0u;
    uint32_t nc_layout_off = 0u, nc_layout_sz = 0u, nc_layout_num = 0u;
    uint32_t nc_ext_off = 0u, nc_ext_sz = 0u, nc_ext_num = 0u;
    uint32_t c_layout_off = 0u, c_layout_sz = 0u, c_layout_num = 0u;
    uint32_t c_legacy_off = 0u, c_legacy_sz = 0u;
    uint32_t cache_md_offset = MTK_MD_C_SMEM_MD_BASE - MTK_MD_NC_SMEM_MD_BASE;

    for (uint32_t pass = 0u; pass < 2u && cnt == 0u; ++pass) {
        const bool is_v2 = (pass == 1u);
        const uint32_t hdr_sz = is_v2 ? (uint32_t)sizeof(MtkLkTagV2)
                                      : (uint32_t)sizeof(MtkLkTagV1);
        const size_t name_sz = is_v2 ? 64u : 16u;
        uint32_t off = 0u;

        while (cnt < 64u && off <= tag_size && tag_size - off >= hdr_sz) {
            MtkLkTagV1 v1;
            MtkLkTagV2 v2;
            const char *tname;
            uint32_t d_off, d_sz, next_off;

            if (is_v2) {
                memcpy(&v2, tag_mem + off, sizeof(v2));
                tname = v2.name;
                d_off = v2.data_off;
                d_sz = v2.data_sz;
                next_off = v2.next_off;
            } else {
                memcpy(&v1, tag_mem + off, sizeof(v1));
                tname = v1.name;
                d_off = v1.data_off;
                d_sz = v1.data_sz;
                next_off = v1.next_off;
            }

            if (!mtk_modem_tag_name_valid(tname, name_sz)) {
                break;
            }
            if (d_off < off + hdr_sz || d_off > tag_size || d_sz > tag_size - d_off) {
                break;
            }

            ++cnt;
            if (mtk_modem_tag_eq(tname, name_sz, "md1_chk") ||
                mtk_modem_tag_eq(tname, name_sz, "hdr_tbl_inf") ||
                mtk_modem_tag_eq(tname, name_sz, "md1img")) {
                found_md = true;
            }

            if (mtk_modem_tag_eq(tname, name_sz, "nc_smem_layout_num") && d_sz >= 4u) {
                memcpy(&nc_layout_num, tag_mem + d_off, 4u);
            } else if (mtk_modem_tag_eq(tname, name_sz, "nc_smem_layout")) {
                nc_layout_off = d_off;
                nc_layout_sz = d_sz;
            } else if (mtk_modem_tag_eq(tname, name_sz, "nc_smem_info_ext_num") && d_sz >= 4u) {
                memcpy(&nc_ext_num, tag_mem + d_off, 4u);
            } else if (mtk_modem_tag_eq(tname, name_sz, "nc_smem_info_ext")) {
                nc_ext_off = d_off;
                nc_ext_sz = d_sz;
            } else if (mtk_modem_tag_eq(tname, name_sz, "c_smem_layout_num") && d_sz >= 4u) {
                memcpy(&c_layout_num, tag_mem + d_off, 4u);
            } else if (mtk_modem_tag_eq(tname, name_sz, "c_smem_layout")) {
                c_layout_off = d_off;
                c_layout_sz = d_sz;
            } else if (mtk_modem_tag_eq(tname, name_sz, "md1_bank4_cache_layout")) {
                c_legacy_off = d_off;
                c_legacy_sz = d_sz;
            } else if ((mtk_modem_tag_eq(tname, name_sz, "md1_smem_cahce_offset") ||
                        mtk_modem_tag_eq(tname, name_sz, "md1_bank4_cache_offset")) &&
                       d_sz >= 4u) {
                memcpy(&cache_md_offset, tag_mem + d_off, 4u);
            }

            if (next_off <= off || next_off >= tag_size) {
                break;
            }
            off = next_off;
        }
    }

    if (nc_layout_sz >= (uint32_t)sizeof(MtkLkRtSmemRegion)) {
        uint32_t count = nc_layout_sz / (uint32_t)sizeof(MtkLkRtSmemRegion);
        if (nc_layout_num > 0u && nc_layout_num < count) {
            count = nc_layout_num;
        }
        for (uint32_t i = 0u; i < count; ++i) {
            MtkLkRtSmemRegion reg;
            memcpy(&reg, tag_mem + nc_layout_off + i * (uint32_t)sizeof(reg), sizeof(reg));
            mtk_modem_apply_lk_smem(&s->smem, reg.id, reg.ap_offset,
                                    MTK_MD_NC_SMEM_MD_BASE + reg.md_offset,
                                    reg.size, false, &saw_dhl_raw);
        }
    } else if (nc_ext_sz >= (uint32_t)sizeof(MtkLkNcSmemNode)) {
        uint32_t count = nc_ext_sz / (uint32_t)sizeof(MtkLkNcSmemNode);
        if (nc_ext_num > 0u && nc_ext_num < count) {
            count = nc_ext_num;
        }
        for (uint32_t i = 0u; i < count; ++i) {
            MtkLkNcSmemNode node;
            memcpy(&node, tag_mem + nc_ext_off + i * (uint32_t)sizeof(node), sizeof(node));
            mtk_modem_apply_lk_smem(&s->smem, node.id, node.ap_offset,
                                    MTK_MD_NC_SMEM_MD_BASE + node.md_offset,
                                    node.size, false, &saw_dhl_raw);
        }
    }

    if (c_layout_sz >= (uint32_t)sizeof(MtkLkRtSmemRegion)) {
        uint32_t count = c_layout_sz / (uint32_t)sizeof(MtkLkRtSmemRegion);
        if (c_layout_num > 0u && c_layout_num < count) {
            count = c_layout_num;
        }
        for (uint32_t i = 0u; i < count; ++i) {
            MtkLkRtSmemRegion reg;
            memcpy(&reg, tag_mem + c_layout_off + i * (uint32_t)sizeof(reg), sizeof(reg));
            mtk_modem_apply_lk_smem(&s->smem, reg.id, reg.ap_offset,
                                    MTK_MD_NC_SMEM_MD_BASE + reg.md_offset,
                                    reg.size, true, &saw_dhl_raw);
        }
    } else if (c_legacy_sz >= (uint32_t)sizeof(MtkLkCsmemItem)) {
        uint32_t count = c_legacy_sz / (uint32_t)sizeof(MtkLkCsmemItem);
        for (uint32_t i = 0u; i < count; ++i) {
            MtkLkCsmemItem item;
            memcpy(&item, tag_mem + c_legacy_off + i * (uint32_t)sizeof(item), sizeof(item));
            uint32_t ap_off = 0u;
            if (item.csmem_buffer_addr >= s->c_smem_phys) {
                ap_off = (uint32_t)(item.csmem_buffer_addr - s->c_smem_phys);
            }
            mtk_modem_apply_lk_smem(&s->smem, item.item_cnt, ap_off,
                                    MTK_MD_NC_SMEM_MD_BASE + cache_md_offset + item.md_offset,
                                    item.csmem_buffer_size, true, &saw_dhl_raw);
        }
    }

    /* Always preserve Gen95 EE total size 0x10000 (stock ccci_md_all.ko parity). */
    s->smem.ee_total_size = MTK_NC_SZ_EE_TOTAL;
    s->lk_tag_count = cnt;
    s->lk_verified = found_md;
    return cnt;
}

/* =========================================================================
 * QEMU Dead-Bus Guard & EL3 SMC Wrapper
 * ========================================================================= */
static inline bool mtk_modem_probe_hardware(MtkModemHwState *s)
{
    if (!s || !s->ops.spm_read32 || !s->ops.ccif_ap_read32) {
        return false;
    }

    /* Read-only probe: never write any register until hardware is confirmed alive. */
    const uint32_t pwr_sta = s->ops.spm_read32(s->ops.ctx, MTK_SPM_PWR_STATUS);
    const uint32_t pwr_2nd = s->ops.spm_read32(s->ops.ctx, MTK_SPM_PWR_STATUS_2ND);
    const uint32_t ccif_con = s->ops.ccif_ap_read32(s->ops.ctx, MTK_APCCIF_CON);
    const uint32_t ccif_rch = s->ops.ccif_ap_read32(s->ops.ctx, MTK_APCCIF_RCHNUM);

    if ((pwr_sta == 0xFFFFFFFFu && pwr_2nd == 0xFFFFFFFFu) ||
        (pwr_sta == 0u && pwr_2nd == 0u && ccif_con == 0u && ccif_rch == 0u) ||
        (ccif_con == 0xFFFFFFFFu && ccif_rch == 0xFFFFFFFFu)) {
        s->hw_present = false;
        s->smc_supported = false;
        s->state = MTK_MODEM_STATE_ABSENT;
        return false;
    }

    if (s->ops.dp_pd_read32) {
        const uint32_t coda = s->ops.dp_pd_read32(s->ops.ctx, MTK_DPMAIF_PD_AP_CODA_VER);
        s->dpmaif.coda_ver = coda;
        s->dpmaif.hw_present = (coda != 0u && coda != 0xFFFFFFFFu);
    }

    s->hw_present = true;
    s->state = MTK_MODEM_STATE_PROBED;

    if (s->ops.smc) {
        MtkModemSmcRes res = s->ops.smc(s->ops.ctx,
                                        MTK_SIP_KERNEL_CCCI_CONTROL,
                                        MTK_CCCI_SMC_POWER_CONFIG,
                                        MTK_CCCI_PWR_BOOT_STATUS, 0ULL);
        if (res.a0 != MTK_SMCCC_NOT_SUPPORTED && (int64_t)res.a0 >= 0) {
            s->smc_supported = true;
            s->boot_status0 = res.a1;
            s->boot_status1 = res.a2;
        }
    }

    return true;
}

/* =========================================================================
 * Dual-SIM Tray Presence (GPIO23 SIM1, GPIO24 SIM2) with 2-Sample Debounce
 * ========================================================================= */
static inline bool mtk_modem_debounce_sim(MtkSimDebounce *db, bool raw_present)
{
    if (!db->valid) {
        db->valid = true;
        db->present = raw_present;
        db->raw_prev = raw_present;
        db->stable_cnt = 1u;
        return false;
    }
    if (raw_present == db->raw_prev) {
        if (db->stable_cnt < 2u) {
            db->stable_cnt++;
        }
        if (db->stable_cnt >= 2u && raw_present != db->present) {
            db->present = raw_present;
            db->edges++;
            return true;
        }
    } else {
        db->raw_prev = raw_present;
        db->stable_cnt = 1u;
    }
    return false;
}

static inline uint32_t mtk_modem_poll_sim_trays(MtkModemHwState *s)
{
    if (!s || !s->ops.pio_read32) {
        return 0u;
    }
    const uint32_t din0 = s->ops.pio_read32(s->ops.ctx, MTK_PIO_DIN0);
    if (din0 == 0xFFFFFFFFu) {
        return 0u;
    }
    const bool b1 = (din0 & MTK_GPIO_SIM1_HOTPLUG_BIT) != 0u;
    const bool b2 = (din0 & MTK_GPIO_SIM2_HOTPLUG_BIT) != 0u;
    const bool p1 = s->sim_active_low ? !b1 : b1;
    const bool p2 = s->sim_active_low ? !b2 : b2;

    uint32_t changed = 0u;
    if (mtk_modem_debounce_sim(&s->sim1, p1)) {
        changed |= 1u;
    }
    if (mtk_modem_debounce_sim(&s->sim2, p2)) {
        changed |= 2u;
    }
    return changed;
}

/* =========================================================================
 * CCIF0 Ringbuffer Helpers (non-cacheable SMEM)
 * ========================================================================= */
static inline uint32_t mtk_smem_read32(const MtkModemHwState *s, uint32_t off)
{
    uint32_t v = 0u;
    s->ops.nc_smem_read(s->ops.ctx, off, &v, 4u);
    return v;
}

static inline void mtk_smem_write32(const MtkModemHwState *s, uint32_t off, uint32_t v)
{
    s->ops.nc_smem_write(s->ops.ctx, off, &v, 4u);
}

static inline void mtk_rbf_read_wrap(const MtkModemHwState *s, uint32_t base_off,
                                     uint32_t buflen, uint32_t pos,
                                     void *dst, uint32_t len)
{
    if (pos + len <= buflen) {
        s->ops.nc_smem_read(s->ops.ctx, base_off + pos, dst, len);
        return;
    }
    uint32_t first = buflen - pos;
    s->ops.nc_smem_read(s->ops.ctx, base_off + pos, dst, first);
    s->ops.nc_smem_read(s->ops.ctx, base_off, (uint8_t *)dst + first, len - first);
}

static inline void mtk_rbf_write_wrap(const MtkModemHwState *s, uint32_t base_off,
                                      uint32_t buflen, uint32_t pos,
                                      const void *src, uint32_t len)
{
    if (pos + len <= buflen) {
        s->ops.nc_smem_write(s->ops.ctx, base_off + pos, src, len);
        return;
    }
    uint32_t first = buflen - pos;
    s->ops.nc_smem_write(s->ops.ctx, base_off + pos, src, first);
    s->ops.nc_smem_write(s->ops.ctx, base_off, (const uint8_t *)src + first, len - first);
}

static inline bool mtk_ccci_rb_create(const MtkModemHwState *s,
                                      MtkCcciRingbuf *rb, uint32_t smem_off,
                                      uint32_t rx_size, uint32_t tx_size)
{
    if (!s || !rb || !s->ops.nc_smem_write || !s->ops.nc_smem_zero) {
        return false;
    }
    const uint32_t total = MTK_CCCI_RBF_CTL_LEN + rx_size + tx_size;
    if (smem_off > s->nc_smem_size || total > s->nc_smem_size - smem_off) {
        return false;
    }
    const uint32_t ftr_off = smem_off + MTK_RBF_OFF_DATA + rx_size + tx_size;
    s->ops.nc_smem_zero(s->ops.ctx, smem_off, total);
    mtk_smem_write32(s, smem_off + 0x00u, MTK_CCCI_RBF_HEADER_MAGIC);
    mtk_smem_write32(s, smem_off + 0x04u, MTK_CCCI_RBF_HEADER_MAGIC);
    mtk_smem_write32(s, smem_off + MTK_RBF_OFF_RX_READ, 0u);
    mtk_smem_write32(s, smem_off + MTK_RBF_OFF_RX_WRITE, 0u);
    mtk_smem_write32(s, smem_off + MTK_RBF_OFF_RX_LEN, rx_size);
    mtk_smem_write32(s, smem_off + MTK_RBF_OFF_TX_READ, 0u);
    mtk_smem_write32(s, smem_off + MTK_RBF_OFF_TX_WRITE, 0u);
    mtk_smem_write32(s, smem_off + MTK_RBF_OFF_TX_LEN, tx_size);
    mtk_smem_write32(s, ftr_off, MTK_CCCI_RBF_FOOTER_MAGIC);
    mtk_smem_write32(s, ftr_off + 4u, MTK_CCCI_RBF_FOOTER_MAGIC);

    rb->smem_off = smem_off;
    rb->rx_len = rx_size;
    rb->tx_len = tx_size;
    return true;
}

static inline int32_t mtk_ccci_rb_readable(const MtkModemHwState *s,
                                           const MtkCcciRingbuf *rb)
{
    if (!s || !rb || rb->rx_len == 0u || !s->ops.nc_smem_read) {
        return -11; /* EAGAIN */
    }
    const uint32_t rd = mtk_smem_read32(s, rb->smem_off + MTK_RBF_OFF_RX_READ);
    const uint32_t wr = mtk_smem_read32(s, rb->smem_off + MTK_RBF_OFF_RX_WRITE);
    const uint32_t len = rb->rx_len;

    if (rd >= len || wr >= len) {
        return -71; /* EPROTO */
    }
    const uint32_t avail = (wr >= rd) ? (wr - rd) : (len - rd + wr);
    if (avail < 8u + (uint32_t)sizeof(MtkCcciHeader) + 8u) {
        return -11;
    }

    const uint32_t rx_off = rb->smem_off + MTK_RBF_OFF_DATA;
    uint32_t hdr[2];
    mtk_rbf_read_wrap(s, rx_off, len, rd, hdr, 8u);
    if (hdr[0] != MTK_CCCI_PKG_HEADER_MAGIC) {
        return -71;
    }
    const uint32_t pkt_len = hdr[1];
    if (pkt_len == 0u || pkt_len > len) {
        return -71;
    }
    const uint32_t total_len = mtk_modem_align8(8u + pkt_len + 8u);
    if (total_len > avail || total_len > len) {
        return -71;
    }

    uint32_t ftr[2];
    const uint32_t ftr_pos = (rd + total_len - 8u) % len;
    mtk_rbf_read_wrap(s, rx_off, len, ftr_pos, ftr, 8u);
    if (ftr[0] != MTK_CCCI_PKG_FOOTER_MAGIC || ftr[1] != MTK_CCCI_PKG_FOOTER_MAGIC) {
        return -71;
    }
    return (int32_t)pkt_len;
}

static inline int32_t mtk_ccci_rb_read(const MtkModemHwState *s,
                                       const MtkCcciRingbuf *rb,
                                       void *dst, uint32_t max_len)
{
    const int32_t r = mtk_ccci_rb_readable(s, rb);
    if (r < 0) {
        return r;
    }
    const uint32_t pkt_len = (uint32_t)r;
    const uint32_t len = rb->rx_len;
    const uint32_t rd = mtk_smem_read32(s, rb->smem_off + MTK_RBF_OFF_RX_READ);
    const uint32_t rx_off = rb->smem_off + MTK_RBF_OFF_DATA;

    const uint32_t copy_len = (pkt_len < max_len) ? pkt_len : max_len;
    const uint32_t data_pos = (rd + 8u) % len;
    if (dst && copy_len > 0u) {
        mtk_rbf_read_wrap(s, rx_off, len, data_pos, dst, copy_len);
    }

    const uint32_t total_len = mtk_modem_align8(8u + pkt_len + 8u);
    const uint32_t new_rd = (rd + total_len) % len;
    mtk_smem_write32(s, rb->smem_off + MTK_RBF_OFF_RX_READ, new_rd);
    return (int32_t)pkt_len;
}

static inline int32_t mtk_ccci_rb_write(const MtkModemHwState *s,
                                        const MtkCcciRingbuf *rb,
                                        const void *src, uint32_t len)
{
    if (!s || !rb || rb->tx_len == 0u || !src || len == 0u || !s->ops.nc_smem_write) {
        return -22; /* EINVAL */
    }
    const uint32_t rd = mtk_smem_read32(s, rb->smem_off + MTK_RBF_OFF_TX_READ);
    const uint32_t wr = mtk_smem_read32(s, rb->smem_off + MTK_RBF_OFF_TX_WRITE);
    const uint32_t tx_len = rb->tx_len;
    if (rd >= tx_len || wr >= tx_len) {
        return -71;
    }

    const uint32_t aligned_payload = mtk_modem_align8(len);
    const uint32_t total_len = 8u + aligned_payload + 8u;
    uint32_t free_sz;
    if (rd == wr) {
        free_sz = tx_len - 1u;
    } else if (rd < wr) {
        free_sz = (tx_len - wr - 1u) + rd;
    } else {
        free_sz = rd - wr - 1u;
    }
    if (total_len >= free_sz) {
        return -28; /* ENOSPC */
    }

    const uint32_t tx_off = rb->smem_off + MTK_RBF_OFF_DATA + rb->rx_len;
    uint32_t pos = wr;
    const uint32_t hdr[2] = { MTK_CCCI_PKG_HEADER_MAGIC, len };
    const uint32_t ftr[2] = { MTK_CCCI_PKG_FOOTER_MAGIC, MTK_CCCI_PKG_FOOTER_MAGIC };

    mtk_rbf_write_wrap(s, tx_off, tx_len, pos, hdr, 8u);
    pos = (pos + 8u) % tx_len;

    mtk_rbf_write_wrap(s, tx_off, tx_len, pos, src, len);
    pos = (pos + aligned_payload) % tx_len;

    mtk_rbf_write_wrap(s, tx_off, tx_len, pos, ftr, 8u);
    pos = (pos + 8u) % tx_len;

    mtk_smem_write32(s, rb->smem_off + MTK_RBF_OFF_TX_WRITE, pos);
    return (int32_t)len;
}

/* =========================================================================
 * CCIF0 SRAM, Doorbell, SMEM Ring Init & CCCI Header Framer
 * ========================================================================= */
static inline void mtk_ccif_read_sram(const MtkModemHwState *s, uint32_t off,
                                      void *dst, uint32_t len)
{
    uint32_t words = len / 4u;
    uint8_t *out = (uint8_t *)dst;
    for (uint32_t i = 0u; i < words; ++i) {
        uint32_t w = s->ops.ccif_ap_read32(s->ops.ctx, MTK_APCCIF_CHDATA + off + i * 4u);
        memcpy(out + i * 4u, &w, 4u);
    }
}

static inline void mtk_ccif_write_sram(const MtkModemHwState *s, uint32_t off,
                                       const void *src, uint32_t len)
{
    uint32_t words = len / 4u;
    const uint8_t *in = (const uint8_t *)src;
    for (uint32_t i = 0u; i < words; ++i) {
        uint32_t w = 0u;
        memcpy(&w, in + i * 4u, 4u);
        s->ops.ccif_ap_write32(s->ops.ctx, MTK_APCCIF_CHDATA + off + i * 4u, w);
    }
}

static inline int32_t mtk_ccif_ring_doorbell(const MtkModemHwState *s, uint32_t ch)
{
    if (!s || !s->ops.ccif_ap_read32 || !s->ops.ccif_ap_write32 || ch >= 32u) {
        return -22;
    }
    const uint32_t bit = (1u << ch);
    const uint32_t busy = s->ops.ccif_ap_read32(s->ops.ctx, MTK_APCCIF_BUSY);
    if ((busy & bit) != 0u) {
        return -16; /* EBUSY — MD already has a pending doorbell for this queue */
    }
    s->ops.ccif_ap_write32(s->ops.ctx, MTK_APCCIF_BUSY, bit);
    s->ops.ccif_ap_write32(s->ops.ctx, MTK_APCCIF_TCHNUM, ch);
    return 0;
}

static inline void mtk_modem_enable_ccif_clocks(const MtkModemHwState *s)
{
    if (!s || !s->ops.infra_write32) {
        return;
    }
    s->ops.infra_write32(s->ops.ctx, MTK_IFRAO1_CG_CLR, MTK_IFRAO1_CCIF_CLKS_MASK);
    s->ops.infra_write32(s->ops.ctx, MTK_IFRAO3_CG_CLR, MTK_IFRAO3_CCIF_CLKS_MASK);
}

static inline void mtk_ccif_hw_reset(MtkModemHwState *s)
{
    if (!s || !s->ops.ccif_ap_write32 || !s->ops.ccif_md_write32) {
        return;
    }
    if (s->ops.infra_write32) {
        s->ops.infra_write32(s->ops.ctx, MTK_INFRA_AO_RST3_SET, MTK_INFRA_RST3_CCIF0_BIT);
        if (s->ops.delay_us) {
            s->ops.delay_us(s->ops.ctx, 15u);
        }
        s->ops.infra_write32(s->ops.ctx, MTK_INFRA_AO_RST3_CLR, MTK_INFRA_RST3_CCIF0_BIT);
    }

    for (uint32_t off = 0u; off < MTK_CCIF_SRAM_SIZE; off += 4u) {
        s->ops.ccif_ap_write32(s->ops.ctx, MTK_APCCIF_CHDATA + off, 0u);
        s->ops.ccif_md_write32(s->ops.ctx, MTK_APCCIF_CHDATA + off, 0u);
    }

    /* Gen95 bootup trace / MDSS_DBG footer at tail of CCIF0 SRAM */
    s->ops.ccif_ap_write32(s->ops.ctx,
                           MTK_APCCIF_CHDATA + MTK_CCIF_SRAM_SIZE - 12u,
                           MTK_CCIF_RTBN_MAGIC);
    s->ops.ccif_ap_write32(s->ops.ctx,
                           MTK_APCCIF_CHDATA + MTK_CCIF_SRAM_SIZE - 8u,
                           s->smem.mdss_dbg.md_addr);
    s->ops.ccif_ap_write32(s->ops.ctx,
                           MTK_APCCIF_CHDATA + MTK_CCIF_SRAM_SIZE - 4u,
                           s->smem.mdss_dbg.size);

    s->ops.ccif_ap_write32(s->ops.ctx, MTK_APCCIF_ACK, 0xFFFFFFFFu);
    memset(s->tx_seq, 0, sizeof(s->tx_seq));
}

static inline bool mtk_modem_init_smem_and_rings(MtkModemHwState *s)
{
    if (!s || !s->ops.nc_smem_write || !s->ops.nc_smem_zero) {
        return false;
    }
    const MtkCcciSmemLayout *sm = &s->smem;

    if (sm->md_drdi.ap_off > sm->mdccci_dbg.ap_off &&
        sm->md_drdi.ap_off <= s->nc_smem_size) {
        s->ops.nc_smem_zero(s->ops.ctx, sm->mdccci_dbg.ap_off,
                            sm->md_drdi.ap_off - sm->mdccci_dbg.ap_off);
    }

    /* DBM header/tail guard pattern */
    uint32_t dbm_body = MTK_NC_SZ_DBM_BODY;
    if (sm->dbm.size >= 16u && (sm->dbm.size - 16u) < dbm_body) {
        dbm_body = sm->dbm.size - 16u;
    }
    mtk_smem_write32(s, sm->dbm.ap_off + 0u, MTK_CCCI_DBM_GUARD);
    mtk_smem_write32(s, sm->dbm.ap_off + 4u, MTK_CCCI_DBM_GUARD);
    s->ops.nc_smem_zero(s->ops.ctx, sm->dbm.ap_off + 8u, dbm_body);
    mtk_smem_write32(s, sm->dbm.ap_off + 8u + dbm_body, MTK_CCCI_DBM_GUARD);
    mtk_smem_write32(s, sm->dbm.ap_off + 12u + dbm_body, MTK_CCCI_DBM_GUARD);

    /* Gen95 CCB control headers (20 channels) */
    static const struct { uint32_t dl_p, ul_p, dl_b, ul_b; } kCcb[20] = {
        {  1024u,  1024u,  32768u,  32768u },
        { 20480u,   128u, 122880u,    128u },
        {   512u,  1024u,  36864u,  32768u },
        {   512u,   128u,  32768u,    128u },
        {   512u,   128u,  32768u,    128u },
        {   512u,   128u, 131072u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    128u,    128u },
        {   128u,   128u,    640u,    128u },
        {   512u,  1024u,  16384u,  16384u },
        { 66560u, 66560u, 532480u, 532480u }
    };
    for (uint32_t i = 0u; i < 20u; ++i) {
        MtkCcciCcbHdr ch;
        memset(&ch, 0, sizeof(ch));
        ch.dl_page_size        = kCcb[i].dl_p;
        ch.dl_data_buffer_size = kCcb[i].dl_b;
        ch.dl_guard_band_e     = MTK_CCCI_CCB_GUARD_INIT;
        ch.ul_page_size        = kCcb[i].ul_p;
        ch.ul_data_buffer_size = kCcb[i].ul_b;
        ch.ul_guard_band_e     = MTK_CCCI_CCB_GUARD_INIT;
        s->ops.nc_smem_write(s->ops.ctx,
                             sm->ccb_ctrl.ap_off + i * (uint32_t)sizeof(ch),
                             &ch, (uint32_t)sizeof(ch));
    }

    /* Normal CCIF0 ringbuffers */
    uint32_t off = 0u;
    for (uint32_t q = 0u; q < MTK_CCIF_QUEUE_NUM; ++q) {
        const uint32_t rx_sz = mtk_ccif_rx_qsize(q);
        const uint32_t tx_sz = mtk_ccif_tx_qsize(q);
        const uint32_t q_total = MTK_CCCI_RBF_CTL_LEN + rx_sz + tx_sz;
        if (off + q_total > sm->ccism_mcu.size) {
            return false;
        }
        if (!mtk_ccci_rb_create(s, &s->rb_normal[q],
                                sm->ccism_mcu.ap_off + off, rx_sz, tx_sz)) {
            return false;
        }
        off += q_total;
    }

    /* Exception CCIF0 ringbuffers */
    off = 0u;
    for (uint32_t q = 0u; q < MTK_CCIF_QUEUE_NUM; ++q) {
        const uint32_t esz = mtk_ccif_exp_qsize(q);
        const uint32_t q_total = MTK_CCCI_RBF_CTL_LEN + esz * 2u;
        if (off + q_total > sm->ccism_mcu_exp.size) {
            break;
        }
        if (!mtk_ccci_rb_create(s, &s->rb_exp[q],
                                sm->ccism_mcu_exp.ap_off + off, esz, esz)) {
            return false;
        }
        off += q_total;
    }
    return true;
}

static inline void mtk_ccci_frame_header(MtkModemHwState *s, MtkCcciHeader *hdr,
                                         uint16_t channel, uint32_t total_len,
                                         uint32_t reserved)
{
    hdr->data[0] = 0u;
    hdr->data[1] = total_len;
    hdr->channel = channel;
    hdr->reserved = reserved;

    uint16_t seq = (uint16_t)(s->tx_seq[channel & 0xFFu]++ & MTK_CCCI_SEQ_MASK);
    bool assert_bit = true;
    if ((channel == MTK_CCCI_CH_RPC_TX || channel == MTK_CCCI_CH_FS_TX) &&
        s->state != MTK_MODEM_STATE_HS1_DONE) {
        assert_bit = false;
    }
    hdr->seq_assert = (uint16_t)(seq | (assert_bit ? MTK_CCCI_ASSERT_BIT : 0u));
}

static inline int32_t mtk_ccci_tx_send(MtkModemHwState *s, uint32_t q,
                                       uint8_t *pkt_buf, uint32_t len)
{
    if (!s || q >= MTK_CCIF_QUEUE_NUM || !pkt_buf || len < sizeof(MtkCcciHeader)) {
        return -22;
    }
    MtkCcciHeader hdr;
    memcpy(&hdr, pkt_buf, sizeof(hdr));
    if (hdr.channel >= MTK_CCCI_MAX_CH) {
        return -22;
    }
    mtk_ccci_frame_header(s, &hdr, hdr.channel, hdr.data[1], hdr.reserved);
    memcpy(pkt_buf, &hdr, sizeof(hdr));

    const int32_t wr = mtk_ccci_rb_write(s, &s->rb_normal[q], pkt_buf, len);
    if (wr != (int32_t)len) {
        return (wr < 0) ? wr : -5;
    }
    s->ccif_tx_pkts++;
    const int32_t db = mtk_ccif_ring_doorbell(s, q);
    if (db < 0 && db != -16) {
        return db;
    }
    return 0;
}

/* =========================================================================
 * Gen95 HS1 / HS2 Runtime Feature Negotiation
 * ========================================================================= */
static inline void mtk_ccci_config_ap_features(uint8_t ap_feats[MTK_CCCI_FEATURE_COUNT])
{
    static const uint8_t kSupported[] = {
        MTK_RT_FEAT_BOOT_INFO,        MTK_RT_FEAT_EXCEPTION_SHM,
        MTK_RT_FEAT_CCIF_SHM,         MTK_RT_FEAT_MISC_DMA_REMAP,
        MTK_RT_FEAT_MISC_RTC_32K,     MTK_RT_FEAT_MISC_RANDOM_SEED,
        MTK_RT_FEAT_MISC_GPS_COCLOCK, MTK_RT_FEAT_MISC_SBP_ID,
        MTK_RT_FEAT_MISC_CCCI,        MTK_RT_FEAT_MISC_CLIB_TIME,
        MTK_RT_FEAT_MISC_C2K,         MTK_RT_FEAT_MD_IMAGE_START,
        MTK_RT_FEAT_CCISM_SHM,        MTK_RT_FEAT_CCB_SHM,
        MTK_RT_FEAT_DHL_RAW_SHM,      MTK_RT_FEAT_DT_NETD_SHM,
        MTK_RT_FEAT_DT_USB_SHM,       MTK_RT_FEAT_EE_AFTER_EPOF,
        MTK_RT_FEAT_AP_CCMNI_MTU,     MTK_RT_FEAT_LWA_SHM,
        MTK_RT_FEAT_AUDIO_RAW_SHM,    MTK_RT_FEAT_MULTI_MD_MPU,
        MTK_RT_FEAT_CCISM_EXP_SHM,    MTK_RT_FEAT_MD_CONSYS_SHM,
        MTK_RT_FEAT_MD_USIP_SHM,      MTK_RT_FEAT_MD_MTEE_ENABLE,
        MTK_RT_FEAT_AMMS_DRDI_COPY,   MTK_RT_FEAT_MD_DATA_SMEM
    };
    memset(ap_feats, 0, MTK_CCCI_FEATURE_COUNT);
    for (uint32_t i = 0u; i < MTK_CCCI_RT_FEATURE_MAX; ++i) {
        ap_feats[i] = MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_NOT_SUPPORT, 0u);
    }
    for (size_t i = 0u; i < sizeof(kSupported); ++i) {
        ap_feats[kSupported[i]] = MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_MUST_SUPPORT, 0u);
    }
}

static inline bool mtk_ccci_append_rt(uint8_t *buf, uint32_t max_sz,
                                      uint32_t *pos, const MtkCcciRtFeature *ft,
                                      const void *payload)
{
    if (*pos + (uint32_t)sizeof(*ft) + ft->data_len > max_sz) {
        return false;
    }
    memcpy(buf + *pos, ft, sizeof(*ft));
    *pos += (uint32_t)sizeof(*ft);
    if (ft->data_len > 0u && payload) {
        memcpy(buf + *pos, payload, ft->data_len);
        *pos += ft->data_len;
    }
    return true;
}

static inline int32_t mtk_ccci_prepare_and_send_hs2(MtkModemHwState *s,
                                                    const MtkCcciMdQuery *md_q,
                                                    uint8_t rt_scratch[MTK_NC_SZ_RUNTIME_AP])
{
    if (!s || !md_q || !rt_scratch) {
        return -22;
    }
    if (md_q->head_pattern != MTK_CCCI_MD_FEATURE_PATTERN ||
        md_q->tail_pattern != MTK_CCCI_MD_FEATURE_PATTERN) {
        return -71;
    }

    uint8_t ap_feats[MTK_CCCI_FEATURE_COUNT];
    mtk_ccci_config_ap_features(ap_feats);
    memset(rt_scratch, 0, MTK_NC_SZ_RUNTIME_AP);

    uint32_t pos = 0u;
    for (uint32_t i = 0u; i < MTK_CCCI_FEATURE_COUNT; ++i) {
        MtkCcciRtFeature ft;
        memset(&ft, 0, sizeof(ft));
        ft.feature_id = (uint8_t)i;

        const uint8_t md_m = MTK_CCCI_FEAT_MASK(md_q->feature_set[i]);
        const uint8_t md_v = MTK_CCCI_FEAT_VER(md_q->feature_set[i]);
        const uint8_t ap_m = MTK_CCCI_FEAT_MASK(ap_feats[i]);
        const uint8_t ap_v = MTK_CCCI_FEAT_VER(ap_feats[i]);

        if (md_m == MTK_CCCI_FEAT_MUST_SUPPORT && ap_m < MTK_CCCI_FEAT_MUST_SUPPORT) {
            return -95; /* EOPNOTSUPP */
        }

        if (md_m == MTK_CCCI_FEAT_NOT_EXIST || md_m == MTK_CCCI_FEAT_MUST_SUPPORT) {
            ft.support_info = md_q->feature_set[i];
        } else if (md_m == MTK_CCCI_FEAT_OPTIONAL) {
            ft.support_info = (md_v == ap_v && ap_m >= MTK_CCCI_FEAT_MUST_SUPPORT)
                                  ? MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_MUST_SUPPORT, ap_v)
                                  : MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_NOT_SUPPORT, ap_v);
        } else if (md_m == MTK_CCCI_FEAT_BACKWARD_COMPAT) {
            ft.support_info = (md_v >= ap_v && ap_m >= MTK_CCCI_FEAT_MUST_SUPPORT)
                                  ? MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_MUST_SUPPORT, ap_v)
                                  : MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_NOT_SUPPORT, ap_v);
        } else {
            ft.support_info = MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_NOT_SUPPORT, 0u);
        }

        MtkCcciRtBootInfo binfo;
        MtkCcciRtShm shm;
        MtkCcciRtMisc misc;
        uint32_t u32_val = 0u;
        const void *payload = NULL;
        memset(&binfo, 0, sizeof(binfo));
        memset(&shm, 0, sizeof(shm));
        memset(&misc, 0, sizeof(misc));

        if (MTK_CCCI_FEAT_MASK(ft.support_info) == MTK_CCCI_FEAT_MUST_SUPPORT) {
            switch (i) {
            case MTK_RT_FEAT_BOOT_INFO:
                binfo.boot_channel = MTK_CCCI_CH_CONTROL_RX;
                ft.data_len = (uint32_t)sizeof(binfo);
                payload = &binfo;
                break;
            case MTK_RT_FEAT_EXCEPTION_SHM:
                shm.addr = s->smem.mdccci_dbg.md_addr;
                shm.size = s->smem.ee_total_size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_CCIF_SHM:
                shm.addr = s->smem.ccism_mcu.md_addr;
                shm.size = s->smem.ccism_mcu.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_CCISM_SHM:
                shm.addr = s->smem.ccism_scp.md_addr;
                shm.size = s->smem.ccism_scp.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_CCB_SHM:
                misc.feature[0] = s->smem.ccb_ctrl.md_addr;
                misc.feature[1] = s->smem.ccb_ctrl.size;
                misc.feature[2] = s->smem.ccb_data.md_addr;
                misc.feature[3] = s->smem.ccb_data.size;
                ft.data_len = (uint32_t)sizeof(misc);
                payload = &misc;
                break;
            case MTK_RT_FEAT_DHL_RAW_SHM:
                shm.addr = s->smem.dhl_raw.md_addr;
                shm.size = s->smem.dhl_raw.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_DT_NETD_SHM:
                shm.addr = s->smem.netd.md_addr;
                shm.size = s->smem.netd.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_DT_USB_SHM:
                shm.addr = s->smem.usb.md_addr;
                shm.size = s->smem.usb.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_AUDIO_RAW_SHM:
                shm.addr = s->smem.audio.md_addr;
                shm.size = s->smem.audio.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_CCISM_EXP_SHM:
                shm.addr = s->smem.ccism_mcu_exp.md_addr;
                shm.size = s->smem.ccism_mcu_exp.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_MD_CONSYS_SHM:
                shm.addr = s->smem.consys.md_addr;
                shm.size = s->smem.consys.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_MD_USIP_SHM:
                shm.addr = s->smem.usip.md_addr;
                shm.size = s->smem.usip.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_AMMS_DRDI_COPY:
                shm.addr = s->smem.md_drdi.md_addr;
                shm.size = s->smem.md_drdi.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_MD_DATA_SMEM:
                shm.addr = s->smem.md_data.md_addr;
                shm.size = s->smem.md_data.size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_MD_IMAGE_START:
                shm.addr = (uint32_t)s->md_img_phys;
                shm.size = s->md_img_size;
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_LWA_SHM:
                ft.data_len = (uint32_t)sizeof(shm);
                payload = &shm;
                break;
            case MTK_RT_FEAT_MISC_RANDOM_SEED:
                misc.feature[0] = s->ops.rand_u32 ? s->ops.rand_u32(s->ops.ctx) : 0x5A5AA5A5u;
                ft.data_len = (uint32_t)sizeof(misc);
                payload = &misc;
                break;
            case MTK_RT_FEAT_MISC_SBP_ID:
                misc.feature[0] = 0u;
                misc.feature[1] = MTK_CCCI_MD_WMID_DEFAULT;
                ft.data_len = (uint32_t)sizeof(misc);
                payload = &misc;
                break;
            case MTK_RT_FEAT_MISC_CCCI:
                misc.feature[0] = (1u << 0) | (1u << 1);
                ft.data_len = (uint32_t)sizeof(misc);
                payload = &misc;
                break;
            case MTK_RT_FEAT_MISC_CLIB_TIME: {
                const uint64_t sec = s->ops.epoch_sec ? s->ops.epoch_sec(s->ops.ctx) : 0ULL;
                misc.feature[0] = (uint32_t)(sec & 0xFFFFFFFFULL);
                misc.feature[1] = (uint32_t)(sec >> 32);
                ft.data_len = (uint32_t)sizeof(misc);
                payload = &misc;
                break;
            }
            case MTK_RT_FEAT_MISC_DMA_REMAP:
            case MTK_RT_FEAT_MISC_RTC_32K:
            case MTK_RT_FEAT_MISC_GPS_COCLOCK:
            case MTK_RT_FEAT_MISC_C2K:
            case MTK_RT_FEAT_EE_AFTER_EPOF:
                ft.data_len = (uint32_t)sizeof(misc);
                payload = &misc;
                break;
            case MTK_RT_FEAT_AP_CCMNI_MTU:
                u32_val = MTK_CCCI_MD_CCMNI_MTU;
                ft.data_len = 4u;
                payload = &u32_val;
                break;
            case MTK_RT_FEAT_MD_MTEE_ENABLE:
                u32_val = 0u;
                ft.data_len = 4u;
                payload = &u32_val;
                break;
            case MTK_RT_FEAT_MULTI_MD_MPU:
                ft.data_len = 0u;
                break;
            default:
                ft.support_info = MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_NOT_SUPPORT, 0u);
                ft.data_len = 0u;
                break;
            }
        }

        if (!mtk_ccci_append_rt(rt_scratch, MTK_NC_SZ_RUNTIME_AP, &pos, &ft, payload)) {
            return -28;
        }
    }

    s->ops.nc_smem_write(s->ops.ctx, s->smem.runtime_ap.ap_off, rt_scratch, pos);

    MtkCcciHeader up_hdr;
    MtkCcciApQueryV2_1 ap_q;
    memset(&up_hdr, 0, sizeof(up_hdr));
    memset(&ap_q, 0, sizeof(ap_q));

    up_hdr.data[0] = 0u;
    up_hdr.data[1] = (uint32_t)(sizeof(up_hdr) + sizeof(ap_q));
    up_hdr.channel = MTK_CCCI_CH_CONTROL_TX;
    up_hdr.reserved = MTK_CCCI_MD_INIT_CHK_ID;

    ap_q.head_pattern = MTK_CCCI_AP_FEATURE_PATTERN;
    ap_q.feature_set[1] = MTK_CCCI_FEAT_PACK(0u, 1u);
    ap_q.share_memory_support = MTK_CCCI_SHM_SUPPORT_MULTI_MPU;
    ap_q.ap_runtime_data_addr = s->smem.runtime_ap.md_addr;
    ap_q.ap_runtime_data_size = s->smem.runtime_ap.size;
    ap_q.md_runtime_data_addr = s->smem.runtime_md.md_addr;
    ap_q.md_runtime_data_size = s->smem.runtime_md.size;
    ap_q.noncached_mpu_start_addr = MTK_MD_NC_SMEM_MD_BASE;
    ap_q.noncached_mpu_total_size = s->nc_smem_size;
    ap_q.cached_mpu_start_addr = MTK_MD_C_SMEM_MD_BASE;
    ap_q.cached_mpu_total_size = s->c_smem_size;
    ap_q.tail_pattern = MTK_CCCI_AP_FEATURE_PATTERN;

    mtk_ccif_write_sram(s, (uint32_t)offsetof(MtkCcciSramLayout, up_header),
                        &up_hdr, (uint32_t)sizeof(up_hdr));
    mtk_ccif_write_sram(s, (uint32_t)offsetof(MtkCcciSramLayout, ap_rt_data),
                        &ap_q, (uint32_t)sizeof(ap_q));

    return mtk_ccif_ring_doorbell(s, MTK_CCIF_RINGQ_SRAM);
}

static inline int32_t mtk_ccci_handle_sram_hs1(MtkModemHwState *s,
                                               uint8_t rt_scratch[MTK_NC_SZ_RUNTIME_AP])
{
    MtkCcciHeader dl_hdr;
    MtkCcciMdQuery md_q;
    mtk_ccif_read_sram(s, (uint32_t)offsetof(MtkCcciSramLayout, dl_header),
                       &dl_hdr, (uint32_t)sizeof(dl_hdr));
    mtk_ccif_read_sram(s, (uint32_t)offsetof(MtkCcciSramLayout, md_rt_data),
                       &md_q, (uint32_t)sizeof(md_q));

    if (dl_hdr.channel == MTK_CCCI_CH_CONTROL_RX &&
        dl_hdr.data[1] == MTK_CCCI_MD_INIT_START_BOOT &&
        dl_hdr.reserved == MTK_CCCI_MD_INIT_CHK_ID) {
        s->hs1_done = 1u;
        s->state = MTK_MODEM_STATE_HS1_DONE;
        const int32_t rc = mtk_ccci_prepare_and_send_hs2(s, &md_q, rt_scratch);
        if (rc != 0) {
            s->state = MTK_MODEM_STATE_FAILED;
        }
        return rc;
    }
    return 0;
}

/* =========================================================================
 * MD1 Power Sequence (MTK_SCPD_MODEM_PWRSEQ) & Safe Park / Boot
 * ========================================================================= */
static inline bool mtk_modem_poll_reg_mask(uint32_t (*rd)(void *, uint32_t),
                                           void *ctx, uint32_t off,
                                           uint32_t mask, uint32_t want,
                                           void (*delay_us)(void *, uint32_t),
                                           uint32_t max_iters)
{
    for (uint32_t i = 0u; i < max_iters; ++i) {
        if ((rd(ctx, off) & mask) == want) {
            return true;
        }
        if (delay_us) {
            delay_us(ctx, 10u);
        }
    }
    return ((rd(ctx, off) & mask) == want);
}

static inline bool mtk_modem_md1_is_on(const MtkModemHwState *s)
{
    const uint32_t p1 = s->ops.spm_read32(s->ops.ctx, MTK_SPM_PWR_STATUS);
    const uint32_t p2 = s->ops.spm_read32(s->ops.ctx, MTK_SPM_PWR_STATUS_2ND);
    return ((p1 & MTK_SPM_MD1_STA_BIT) != 0u) && ((p2 & MTK_SPM_MD1_STA_BIT) != 0u);
}

static inline int32_t mtk_modem_md1_power_off_safe(MtkModemHwState *s)
{
    if (!s || !s->hw_present || !s->ops.spm_read32 || !s->ops.spm_write32 ||
        !s->ops.infra_read32 || !s->ops.infra_write32) {
        return -19;
    }
    /*
     * CRITICAL HARDWARE GUARD (verified in mainline mtk_ccci_core.c:1581):
     * BL31 has no EL3 MD-stop SMC. Cutting MD MTCMOS while CCIF0 already has
     * active traffic hangs TOP_AXI_PROT_EN_MD permanently.
     */
    if (s->ops.ccif_ap_read32 &&
        s->ops.ccif_ap_read32(s->ops.ctx, MTK_APCCIF_RCHNUM) != 0u) {
        return -16; /* EBUSY — refuse unsafe power-off */
    }

    /* Step 1: assert INFRA bus protection (BP0 + BP1) */
    s->ops.infra_write32(s->ops.ctx, MTK_INFRA_BP0_SET, MTK_INFRA_BP0_MD_MASK);
    if (!mtk_modem_poll_reg_mask(s->ops.infra_read32, s->ops.ctx, MTK_INFRA_BP0_STA,
                                 MTK_INFRA_BP0_MD_MASK, MTK_INFRA_BP0_MD_MASK,
                                 s->ops.delay_us, 1000u)) {
        return -110;
    }
    s->ops.infra_write32(s->ops.ctx, MTK_INFRA_BP1_SET, MTK_INFRA_BP1_MD_MASK);
    if (!mtk_modem_poll_reg_mask(s->ops.infra_read32, s->ops.ctx, MTK_INFRA_BP1_STA,
                                 MTK_INFRA_BP1_MD_MASK, MTK_INFRA_BP1_MD_MASK,
                                 s->ops.delay_us, 1000u)) {
        return -110;
    }

    /* Step 2: set EXT_BUCK_ISO */
    const uint32_t iso = s->ops.spm_read32(s->ops.ctx, MTK_SPM_EXT_BUCK_ISO);
    s->ops.spm_write32(s->ops.ctx, MTK_SPM_EXT_BUCK_ISO,
                       iso | MTK_SPM_MD1_EXT_BUCK_ISO_MASK);

    /* Step 3: MTK_SCPD_MODEM_PWRSEQ off (clear PWR_ON, then PWR_RST_B) */
    uint32_t con = s->ops.spm_read32(s->ops.ctx, MTK_SPM_MD1_PWR_CON);
    con &= ~MTK_SPM_PWR_ON_BIT;
    s->ops.spm_write32(s->ops.ctx, MTK_SPM_MD1_PWR_CON, con);
    con &= ~MTK_SPM_PWR_RST_B_BIT;
    s->ops.spm_write32(s->ops.ctx, MTK_SPM_MD1_PWR_CON, con);

    for (uint32_t i = 0u; i < 1000u; ++i) {
        if (!mtk_modem_md1_is_on(s)) {
            if (s->ops.smc && s->smc_supported) {
                (void)s->ops.smc(s->ops.ctx, MTK_SIP_KERNEL_CCCI_CONTROL,
                                 MTK_CCCI_SMC_FLIGHT_MODE_SET, 0ULL, 0ULL);
            }
            s->state = MTK_MODEM_STATE_PARKED;
            return 0;
        }
        if (s->ops.delay_us) {
            s->ops.delay_us(s->ops.ctx, 10u);
        }
    }
    return -110;
}

static inline int32_t mtk_modem_md1_power_on(MtkModemHwState *s)
{
    if (!s || !s->hw_present || !s->ops.spm_read32 || !s->ops.spm_write32 ||
        !s->ops.infra_read32 || !s->ops.infra_write32) {
        return -19;
    }

    /* Unlock SPM and assert SRCLKEN_O1 for MD */
    s->ops.spm_write32(s->ops.ctx, MTK_SPM_POWERON_CONFIG_EN, MTK_SPM_POWERON_CONFIG_KEY);
    const uint32_t srclken = s->ops.spm_read32(s->ops.ctx, MTK_SPM_SRCLKEN_O1_REG);
    s->ops.spm_write32(s->ops.ctx, MTK_SPM_SRCLKEN_O1_REG,
                       srclken | MTK_SPM_SRCLKEN_O1_MD_MASK);

    /* Clear EXT_BUCK_ISO */
    const uint32_t iso = s->ops.spm_read32(s->ops.ctx, MTK_SPM_EXT_BUCK_ISO);
    s->ops.spm_write32(s->ops.ctx, MTK_SPM_EXT_BUCK_ISO,
                       iso & ~MTK_SPM_MD1_EXT_BUCK_ISO_MASK);

    /* MTK_SCPD_MODEM_PWRSEQ on (set PWR_RST_B, then PWR_ON) */
    uint32_t con = s->ops.spm_read32(s->ops.ctx, MTK_SPM_MD1_PWR_CON);
    con |= MTK_SPM_PWR_RST_B_BIT;
    s->ops.spm_write32(s->ops.ctx, MTK_SPM_MD1_PWR_CON, con);
    con |= MTK_SPM_PWR_ON_BIT;
    s->ops.spm_write32(s->ops.ctx, MTK_SPM_MD1_PWR_CON, con);

    bool acked = false;
    for (uint32_t i = 0u; i < 1000u; ++i) {
        if (mtk_modem_md1_is_on(s)) {
            acked = true;
            break;
        }
        if (s->ops.delay_us) {
            s->ops.delay_us(s->ops.ctx, 10u);
        }
    }
    if (!acked) {
        return -110;
    }

    /* Release INFRA bus protection (BP1 then BP0) */
    s->ops.infra_write32(s->ops.ctx, MTK_INFRA_BP1_CLR, MTK_INFRA_BP1_MD_MASK);
    s->ops.infra_write32(s->ops.ctx, MTK_INFRA_BP0_CLR, MTK_INFRA_BP0_MD_MASK);
    return 0;
}

static inline int32_t mtk_modem_start_boot(MtkModemHwState *s)
{
    if (!s || !s->hw_present || !s->smc_supported || !s->ops.smc) {
        return -19;
    }
    s->state = MTK_MODEM_STATE_BOOTING;
    mtk_modem_enable_ccif_clocks(s);
    mtk_ccif_hw_reset(s);

    (void)s->ops.smc(s->ops.ctx, MTK_SIP_KERNEL_CCCI_CONTROL,
                     MTK_CCCI_SMC_FLIGHT_MODE_SET, 0ULL, 0ULL);

    const int32_t pwr = mtk_modem_md1_power_on(s);
    if (pwr != 0) {
        s->state = MTK_MODEM_STATE_FAILED;
        return pwr;
    }

    /* Release MD boot slave via EL3 (writes 1 to 0x20000024) */
    MtkModemSmcRes res = s->ops.smc(s->ops.ctx, MTK_SIP_KERNEL_CCCI_CONTROL,
                                    MTK_CCCI_SMC_POWER_CONFIG,
                                    MTK_CCCI_PWR_KERNEL_BOOT_UP, 0ULL);
    if (res.a0 == MTK_SMCCC_NOT_SUPPORTED || (int64_t)res.a0 < 0) {
        s->state = MTK_MODEM_STATE_FAILED;
        return -13;
    }
    s->boot_status0 = res.a1;
    s->boot_status1 = res.a2;
    return 0;
}

/* =========================================================================
 * DPMAIF v1 + SMEM UL Data-Plane Engine
 * ========================================================================= */
static inline void mtk_dpmaif_init_smem_ul(MtkModemHwState *s)
{
    if (!s || !s->ops.nc_smem_write || !s->ops.nc_smem_zero) {
        return;
    }
    const uint32_t base_off = s->smem.md_data.ap_off;
    const uint32_t md_pa    = s->smem.md_data.md_addr;
    const uint32_t sz       = s->smem.md_data.size;
    if (base_off > s->nc_smem_size || sz > s->nc_smem_size - base_off) {
        return;
    }

    s->ops.nc_smem_zero(s->ops.ctx, base_off, sz);
    uint32_t pos = 0u;
    for (uint32_t i = 0u; i < MTK_DPMAIF_SMEM_UL_QNUM; ++i) {
        s->dpmaif.smem_qinfo_off[i] = base_off + pos;
        mtk_smem_write32(s, base_off + pos + (uint32_t)offsetof(MtkDpmaifSmemQinfo, sz),
                         MTK_DPMAIF_SMEM_UL_QSIZE);
        s->dpmaif.smem_buf_wr[i] = 0u;
        pos += (uint32_t)sizeof(MtkDpmaifSmemQinfo);
    }
    for (uint32_t i = 0u; i < MTK_DPMAIF_SMEM_UL_QNUM; ++i) {
        s->dpmaif.smem_drb_off[i] = base_off + pos;
        pos += MTK_DPMAIF_SMEM_UL_QSIZE * (uint32_t)sizeof(MtkDpmaifDrb) * 2u;
    }
    for (uint32_t i = 0u; i < MTK_DPMAIF_SMEM_UL_QNUM; ++i) {
        s->dpmaif.smem_buf_off[i] = base_off + pos;
        s->dpmaif.smem_buf_md_pa[i] = md_pa + pos;
        pos += MTK_DPMAIF_SMEM_UL_QSIZE * MTK_DPMAIF_SMEM_SLOT_SZ;
    }
}

static inline int32_t mtk_dpmaif_hw_init_rings(MtkModemHwState *s,
                                               uint64_t pit_dma,
                                               uint64_t bat_dma,
                                               uint64_t frg_dma,
                                               const uint64_t hw_drb_dma[MTK_DPMAIF_HW_TXQ_NUM])
{
    if (!s || !s->dpmaif.hw_present || !s->ops.dp_ao_read32 || !s->ops.dp_ao_write32 ||
        !s->ops.dp_pd_read32 || !s->ops.dp_pd_write32) {
        return -19;
    }

    /* Enable DPMAIF clocks + INFRACFG_AO busy/wake control */
    if (s->ops.infra_read32 && s->ops.infra_write32) {
        uint32_t ctrl = s->ops.infra_read32(s->ops.ctx, MTK_INFRA_DPMAIF_CTRL);
        ctrl = (ctrl | MTK_INFRA_DPMAIF_IP_BUSY_MASK) & ~MTK_INFRA_DPMAIF_MD2AP_WAKE_BIT;
        s->ops.infra_write32(s->ops.ctx, MTK_INFRA_DPMAIF_CTRL, ctrl);
        s->ops.infra_write32(s->ops.ctx, MTK_IFRAO2_CG_CLR, MTK_IFRAO2_CLDMA_BCLK_BIT);
        s->ops.infra_write32(s->ops.ctx, MTK_IFRAO3_CG_CLR, MTK_IFRAO3_DPMAIF_MAIN_BIT);
    }

    /* Interrupt mask setup */
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_AP_UL_L2TISAR0, 0xFFFFFFFFu);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_AP_UL_L2TICR0, MTK_DPMAIF_UL_L2INTR_EN_MSK);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_AP_UL_L2TISR0, ~MTK_DPMAIF_UL_L2INTR_EN_MSK);
    if (!mtk_modem_poll_reg_mask(s->ops.dp_pd_read32, s->ops.ctx,
                                 MTK_DPMAIF_PD_AP_UL_L2TIMR0,
                                 MTK_DPMAIF_UL_L2INTR_EN_MSK, 0u,
                                 s->ops.delay_us, 1000u)) {
        return -110;
    }

    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_AP_DL_L2TISAR0, 0xFFFFFFFFu);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_AP_DL_L2TIMCR0, MTK_DPMAIF_DL_L2INTR_EN_MSK);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_AP_DL_L2TIMSR0, ~MTK_DPMAIF_DL_L2INTR_EN_MSK);
    if (!mtk_modem_poll_reg_mask(s->ops.dp_pd_read32, s->ops.ctx,
                                 MTK_DPMAIF_PD_AP_DL_L2TIMR0,
                                 MTK_DPMAIF_DL_L2INTR_EN_MSK, 0u,
                                 s->ops.delay_us, 1000u)) {
        return -110;
    }

    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_AP_IP_BUSY, 0xFFFFFFFFu);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_AP_DLUL_IP_BUSY_MASK, 0u);

    /* AO_DL BAT / PIT geometry */
    uint32_t v = s->ops.dp_ao_read32(s->ops.ctx, MTK_DPMAIF_AO_DL_PKTINFO_CON0);
    v &= ~0xFFFFFF00u;
    v |= ((MTK_DPMAIF_BAT_REMAIN / 16u) << 8) | (1u << 16);
    s->ops.dp_ao_write32(s->ops.ctx, MTK_DPMAIF_AO_DL_PKTINFO_CON0, v);
    s->ops.dp_ao_write32(s->ops.ctx, MTK_DPMAIF_AO_DL_PKTINFO_CON1, MTK_DPMAIF_HW_MTU);

    v = s->ops.dp_ao_read32(s->ops.ctx, MTK_DPMAIF_AO_DL_PKTINFO_CON2);
    v &= ~(0xFF000000u | 0x0001FF00u | 0x000000FFu);
    v |= (MTK_DPMAIF_CHK_PIT_NUM << 24) | ((MTK_DPMAIF_PKT_SZ / 128u) << 8);
    s->ops.dp_ao_write32(s->ops.ctx, MTK_DPMAIF_AO_DL_PKTINFO_CON2, v);

    v = s->ops.dp_ao_read32(s->ops.ctx, MTK_DPMAIF_AO_DL_RDY_CHK_THRES);
    v &= ~((3u << 22) | (0x3Fu << 16) | 0x7Fu);
    v |= MTK_DPMAIF_PKT_ALIGN_EN_BIT | (MTK_DPMAIF_CHK_BAT_NUM << 16) |
         ((~MTK_DPMAIF_DL_L2INTR_EN_MSK) & 0x7Fu) | MTK_DPMAIF_CHKSUM_ON_BIT;
    s->ops.dp_ao_write32(s->ops.ctx, MTK_DPMAIF_AO_DL_RDY_CHK_THRES, v);

    /* Main BAT base/size + init */
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_BAT_INIT_CON0,
                         (uint32_t)(bat_dma & 0xFFFFFFFFULL));
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_BAT_INIT_CON1,
                         (((uint32_t)(bat_dma >> 32) & 0xFFu) << 24) | MTK_DPMAIF_BAT_CNT);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_BAT_INIT,
                         MTK_DPMAIF_DL_BAT_INIT_ALLSET | MTK_DPMAIF_DL_BAT_INIT_EN);
    if (!mtk_modem_poll_reg_mask(s->ops.dp_pd_read32, s->ops.ctx,
                                 MTK_DPMAIF_PD_DL_BAT_INIT,
                                 MTK_DPMAIF_DL_BAT_INIT_NOT_READY, 0u,
                                 s->ops.delay_us, 1000u)) {
        return -110;
    }

    /* PIT base/size + enable + init */
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_PIT_INIT_CON0,
                         (uint32_t)(pit_dma & 0xFFFFFFFFULL));
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_PIT_INIT_CON1,
                         (((uint32_t)(pit_dma >> 32) & 0xFFu) << 24) | MTK_DPMAIF_PIT_CNT);
    v = s->ops.dp_pd_read32(s->ops.ctx, MTK_DPMAIF_PD_DL_PIT_INIT_CON3);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_PIT_INIT_CON3, v | MTK_DPMAIF_PIT_EN_BIT);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_PIT_INIT,
                         MTK_DPMAIF_DL_PIT_INIT_ALLSET | MTK_DPMAIF_DL_PIT_INIT_EN);
    if (!mtk_modem_poll_reg_mask(s->ops.dp_pd_read32, s->ops.ctx,
                                 MTK_DPMAIF_PD_DL_PIT_INIT,
                                 MTK_DPMAIF_DL_PIT_INIT_NOT_READY, 0u,
                                 s->ops.delay_us, 1000u)) {
        return -110;
    }

    /* Fragment BAT base/size + init */
    v = MTK_DPMAIF_FRG_FEAT_EN_BIT | ((MTK_DPMAIF_FRG_SZ / 128u) << 8) | MTK_DPMAIF_CHK_FRG_NUM;
    s->ops.dp_ao_write32(s->ops.ctx, MTK_DPMAIF_AO_DL_RDY_CHK_FRG_THRES, v);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_BAT_INIT_CON0,
                         (uint32_t)(frg_dma & 0xFFFFFFFFULL));
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_BAT_INIT_CON1,
                         (((uint32_t)(frg_dma >> 32) & 0xFFu) << 24) | MTK_DPMAIF_BAT_CNT);
    s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_DL_BAT_INIT,
                         MTK_DPMAIF_DL_BAT_INIT_ALLSET | MTK_DPMAIF_DL_BAT_FRG_INIT |
                         MTK_DPMAIF_DL_BAT_INIT_EN);
    if (!mtk_modem_poll_reg_mask(s->ops.dp_pd_read32, s->ops.ctx,
                                 MTK_DPMAIF_PD_DL_BAT_INIT,
                                 MTK_DPMAIF_DL_BAT_INIT_NOT_READY, 0u,
                                 s->ops.delay_us, 1000u)) {
        return -110;
    }

    /* HW UL DRB rings (parity with stock MT6789) */
    if (hw_drb_dma) {
        const uint32_t words = (MTK_DPMAIF_HW_DRB_CNT * (uint32_t)sizeof(MtkDpmaifDrb)) / 4u;
        for (uint32_t q = 0u; q < MTK_DPMAIF_HW_TXQ_NUM; ++q) {
            s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_UL_CHNL_CON0(q),
                                 (uint32_t)(hw_drb_dma[q] & 0xFFFFFFFFULL));
            s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_UL_CHNL_CON1(q),
                                 (((uint32_t)(hw_drb_dma[q] >> 32) & 0xFFu) << 24) |
                                 (words & 0xFFFFu));
            uint32_t arb = s->ops.dp_pd_read32(s->ops.ctx, MTK_DPMAIF_PD_UL_CHNL_ARB0);
            arb |= (1u << q) | (1u << (q + 8u));
            s->ops.dp_pd_write32(s->ops.ctx, MTK_DPMAIF_PD_UL_CHNL_ARB0, arb);
        }
    }

    s->dpmaif.pit_rd_idx = 0u;
    s->dpmaif.bat_wr_idx = 0u;
    s->dpmaif.bat_rel_idx = 0u;
    s->dpmaif.frg_wr_idx = 0u;
    s->dpmaif.frg_rel_idx = 0u;
    s->dpmaif.started = true;
    return 0;
}

static inline uint32_t mtk_dpmaif_smem_reclaim(MtkModemHwState *s, uint32_t q)
{
    if (!s || q >= MTK_DPMAIF_SMEM_UL_QNUM || !s->ops.nc_smem_read || !s->ops.nc_smem_write) {
        return 0u;
    }
    const uint32_t qoff = s->dpmaif.smem_qinfo_off[q];
    const uint32_t rd  = mtk_smem_read32(s, qoff + (uint32_t)offsetof(MtkDpmaifSmemQinfo, rd));
    const uint32_t rel = mtk_smem_read32(s, qoff + (uint32_t)offsetof(MtkDpmaifSmemQinfo, rel));
    const uint32_t sz  = mtk_smem_read32(s, qoff + (uint32_t)offsetof(MtkDpmaifSmemQinfo, sz));
    if (sz == 0u || rd >= sz || rel >= sz) {
        return 0u;
    }
    const uint32_t freed = mtk_dp_ring_releasable(sz, rel, rd);
    if (freed > 0u) {
        mtk_smem_write32(s, qoff + (uint32_t)offsetof(MtkDpmaifSmemQinfo, rel), rd);
    }
    return freed;
}

static inline int32_t mtk_dpmaif_smem_tx_enqueue(MtkModemHwState *s,
                                                 uint32_t if_id,
                                                 const uint8_t *pkt,
                                                 uint32_t pkt_len)
{
    if (!s || !pkt || pkt_len == 0u || pkt_len > MTK_DPMAIF_SMEM_SLOT_SZ ||
        if_id >= MTK_DPMAIF_MAX_NETIF || !s->ops.nc_smem_write) {
        return -22;
    }
    (void)mtk_dpmaif_smem_reclaim(s, 0u);

    const uint32_t qoff = s->dpmaif.smem_qinfo_off[0];
    const uint32_t wr  = mtk_smem_read32(s, qoff + (uint32_t)offsetof(MtkDpmaifSmemQinfo, wr));
    const uint32_t rel = mtk_smem_read32(s, qoff + (uint32_t)offsetof(MtkDpmaifSmemQinfo, rel));
    const uint32_t sz  = mtk_smem_read32(s, qoff + (uint32_t)offsetof(MtkDpmaifSmemQinfo, sz));
    if (sz == 0u || wr >= sz || rel >= sz) {
        s->dpmaif.tx_drops++;
        return -71;
    }
    if (mtk_dp_ring_writeable(sz, rel, wr) < 2u) {
        s->dpmaif.tx_drops++;
        return -16; /* EBUSY */
    }

    const uint32_t buf_idx = s->dpmaif.smem_buf_wr[0];
    s->dpmaif.smem_buf_wr[0] = mtk_dp_ring_next(MTK_DPMAIF_SMEM_UL_QSIZE, buf_idx, 1u);

    s->ops.nc_smem_write(s->ops.ctx,
                         s->dpmaif.smem_buf_off[0] + buf_idx * MTK_DPMAIF_SMEM_SLOT_SZ,
                         pkt, pkt_len);
    const uint64_t buf_md_pa = (uint64_t)s->dpmaif.smem_buf_md_pa[0] +
                               (uint64_t)buf_idx * (uint64_t)MTK_DPMAIF_SMEM_SLOT_SZ;

    MtkDpmaifDrb msg_drb;
    msg_drb.w0 = (MTK_DPMAIF_DRB_DTYP_MSG & 0x3u) | (1u << 2) | ((pkt_len & 0xFFFFu) << 16);
    msg_drb.w1 = (if_id & 0xFFu) << 16;
    s->ops.nc_smem_write(s->ops.ctx,
                         s->dpmaif.smem_drb_off[0] + wr * (uint32_t)sizeof(msg_drb),
                         &msg_drb, (uint32_t)sizeof(msg_drb));

    const uint32_t next_idx = mtk_dp_ring_next(sz, wr, 1u);
    MtkDpmaifDrb pd_drb;
    pd_drb.w0 = (MTK_DPMAIF_DRB_DTYP_PD & 0x3u) |
                (((uint32_t)(buf_md_pa >> 32) & 0xFFu) << 8) |
                ((pkt_len & 0xFFFFu) << 16);
    pd_drb.w1 = (uint32_t)(buf_md_pa & 0xFFFFFFFFULL);
    s->ops.nc_smem_write(s->ops.ctx,
                         s->dpmaif.smem_drb_off[0] + next_idx * (uint32_t)sizeof(pd_drb),
                         &pd_drb, (uint32_t)sizeof(pd_drb));

    mtk_smem_write32(s, qoff + (uint32_t)offsetof(MtkDpmaifSmemQinfo, wr),
                     mtk_dp_ring_next(sz, next_idx, 1u));
    if (s->ops.dp_md_misc_write32) {
        s->ops.dp_md_misc_write32(s->ops.ctx, MTK_DPMAIF_PD_MD_L1TISR0,
                                  MTK_DPMAIF_MD_SMEM_UL_DOORBELL);
    }
    s->dpmaif.tx_pkts++;
    return 0;
}

typedef struct MtkDpmaifPitDecoded {
    bool     is_msg;
    bool     more;
    bool     is_frag;
    uint8_t  chn_idx;
    uint8_t  csum;
    uint16_t bid;
    uint16_t data_len;
    uint64_t data_phy;
} MtkDpmaifPitDecoded;

static inline MtkDpmaifPitDecoded mtk_dpmaif_decode_pit(const MtkDpmaifPit *pit)
{
    MtkDpmaifPitDecoded d;
    memset(&d, 0, sizeof(d));
    d.is_msg = ((pit->w0 & 0x1u) == MTK_DPMAIF_DES_PT_MSG);
    if (d.is_msg) {
        d.csum    = (uint8_t)((pit->w0 >> 2) & 0x3u);
        d.chn_idx = (uint8_t)((pit->w0 >> 16) & 0xFFu);
    } else {
        d.more     = ((pit->w0 & (1u << 1)) != 0u);
        d.is_frag  = ((pit->w0 & (1u << 2)) != 0u);
        d.bid      = (uint16_t)((pit->w0 >> 3) & 0x1FFFu);
        d.data_len = (uint16_t)((pit->w0 >> 16) & 0xFFFFu);
        d.data_phy = (((uint64_t)(pit->w2 & 0xFFu)) << 32) | (uint64_t)pit->w1;
    }
    return d;
}

static inline uint8_t mtk_modem_ip_version(const uint8_t *pkt, uint32_t len)
{
    if (!pkt || len < 20u) {
        return 0u;
    }
    const uint8_t ver = (uint8_t)(pkt[0] >> 4);
    if (ver == 4u && len >= 20u) {
        return 4u;
    }
    if (ver == 6u && len >= 40u) {
        return 6u;
    }
    return 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_MODEM_HW_H */
