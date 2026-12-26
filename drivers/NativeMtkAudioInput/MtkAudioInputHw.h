/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Pure-C11 / C++20 hardware control, register tables, PCM conversion, and
 * ZeroTimeStamp clock math for Coolpad CPDAY11 (MediaTek MT6789 + MT6358/MT6366):
 *   - Microphone Capture: MT6358/MT6366 ADC (AIN0 Main Mic / AIN2 Sub Mic, ACC,
 *       MICBIAS0 1.9V, PGA +24 dB) -> MTKAIF Protocol 1 -> AFE ADDA UL (48 kHz,
 *       35 Hz HPF IIR) -> AFE_CONN21/22 -> VUL12 (UL1, AFE_AGENT_ON bit 31).
 *   - Earpiece & Headphone Playback: DL2 (AFE_AGENT_ON bit 5) -> AFE_CONN3/4
 *       -> AFE ADDA DL (48 kHz, 2nd-order SDM) -> MTKAIF Protocol 1 ->
 *       MT6358/MT6366 DAC -> Receiver (Handset Earpiece) or Headphone L/R.
 *
 * Strictly non-overlapping with NativeMtkAudio (DL1 bit 4 -> I2S3 -> AW88394):
 *   - Uses atomic AFE_AGENT_ON_SET / CLR (0x1B04 / 0x1B08) for VUL12 & DL2.
 *   - Never clears AFE_DAC_CON0.AFE_ON or AUDIO_TOP_CON0.PDN_AFE / I2S3 bits.
 *   - Uses PIO MODE21/22 atomic SET/CLR for GPIO169..176 (never touches GPIO35/50..52/136..137).
 *
 * Zero XNU headers, zero floating-point, zero 128-bit division (__udivti3).
 * Verified against nura/mtk_g99-mainline (mt8186-afe-pcm.c, mt8186-dai-adda.c,
 * mt8186-reg.h, mt8186-mt6366-common.c, codecs/mt6358.c, codecs/mt6358.h) and
 * Coolpad CPDAY11 UCM2 (ucm2-HiFi.conf / ucm2-VoiceCall.conf / cpday11.dts).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. MT6789 Physical MMIO Windows (strictly non-I2C3 subset)
 * ========================================================================= */
enum {
    MTK_AUDIN_REG_TOPCKGEN = 0,
    MTK_AUDIN_REG_INFRA_AO = 1,
    MTK_AUDIN_REG_PIO      = 2,
    MTK_AUDIN_REG_SPM      = 3,
    MTK_AUDIN_REG_AFE      = 4,
    MTK_AUDIN_REG_COUNT    = 5
};

#define MTK_AUDIN_TOPCKGEN_PHYS     UINT64_C(0x10000000)
#define MTK_AUDIN_TOPCKGEN_SIZE     UINT64_C(0x00001000)
#define MTK_AUDIN_INFRA_AO_PHYS     UINT64_C(0x10001000)
#define MTK_AUDIN_INFRA_AO_SIZE     UINT64_C(0x00001000)
#define MTK_AUDIN_PIO_PHYS          UINT64_C(0x10005000)
#define MTK_AUDIN_PIO_SIZE          UINT64_C(0x00001000)
#define MTK_AUDIN_SPM_PHYS          UINT64_C(0x10006000)
#define MTK_AUDIN_SPM_SIZE          UINT64_C(0x00001000)
#define MTK_AUDIN_AFE_PHYS          UINT64_C(0x11210000)
#define MTK_AUDIN_AFE_SIZE          UINT64_C(0x00002000)

/* =========================================================================
 * 2. SPM Power Domain, infracfg_ao, topckgen & AP GPIO169..176 (MTKAIF)
 * ========================================================================= */
#define MTK_AUDIN_SPM_PWR_STATUS     UINT32_C(0x016C)
#define MTK_AUDIN_SPM_PWR_STATUS_2ND UINT32_C(0x0170)
#define MTK_AUDIN_SPM_AUDIO_PWR_CON  UINT32_C(0x0358)
#define MTK_AUDIN_SPM_AUDIO_STA_MASK (UINT32_C(1) << 22)
#define MTK_AUDIN_SPM_PWR_RST_B      (UINT32_C(1) << 0)
#define MTK_AUDIN_SPM_PWR_ISO        (UINT32_C(1) << 1)
#define MTK_AUDIN_SPM_PWR_ON         (UINT32_C(1) << 2)
#define MTK_AUDIN_SPM_PWR_ON_2ND     (UINT32_C(1) << 3)
#define MTK_AUDIN_SPM_PWR_CLK_DIS    (UINT32_C(1) << 4)
#define MTK_AUDIN_SPM_SRAM_PDN       (UINT32_C(1) << 8)
#define MTK_AUDIN_SPM_SRAM_ACK       (UINT32_C(1) << 12)

#define MTK_AUDIN_INFRA_DCM_CTRL     UINT32_C(0x0074)
#define MTK_AUDIN_INFRA_DCM_AUD_BIT  (UINT32_C(1) << 29)
#define MTK_AUDIN_INFRA_CG1_CLR      UINT32_C(0x008C)
#define MTK_AUDIN_INFRA_CG1_AUDIO    (UINT32_C(1) << 25)
#define MTK_AUDIN_INFRA_CG2_CLR      UINT32_C(0x00A8)
#define MTK_AUDIN_INFRA_CG2_AUD_26M  (UINT32_C(1) << 4)
#define MTK_AUDIN_INFRA_PROT_CLR     UINT32_C(0x0718)
#define MTK_AUDIN_INFRA_PROT_STA     UINT32_C(0x0724)
#define MTK_AUDIN_INFRA_PROT_MASK    UINT32_C(0x00000010)

#define MTK_AUDIN_TOP_CLK_UPD1       UINT32_C(0x0008)
#define MTK_AUDIN_TOP_UPD1_AUDIO     (UINT32_C(1) << 0)
#define MTK_AUDIN_TOP_UPD1_INTBUS    (UINT32_C(1) << 1)
#define MTK_AUDIN_TOP_CLK_CFG_7_CLR  UINT32_C(0x0088)  /* AUDIO_SEL [25:24], PDN b31 */
#define MTK_AUDIN_TOP_CLK_CFG_8_SET  UINT32_C(0x0094)  /* AUD_INTBUS_SEL [1:0]=1, PDN b7 */
#define MTK_AUDIN_TOP_CLK_CFG_8_CLR  UINT32_C(0x0098)

/* AP PIO (pio@10005000): GPIO169..172 (MOSI), GPIO173..176 (MISO) all func 1 */
#define MTK_AUDIN_PIO_DIN0           UINT32_C(0x0200)
#define MTK_AUDIN_PIO_MODE21         UINT32_C(0x0450)  /* GPIO168..175 */
#define MTK_AUDIN_PIO_MODE21_SET     UINT32_C(0x0454)
#define MTK_AUDIN_PIO_MODE21_CLR     UINT32_C(0x0458)
#define MTK_AUDIN_PIO_MODE22         UINT32_C(0x0460)  /* GPIO176..183 */
#define MTK_AUDIN_PIO_MODE22_SET     UINT32_C(0x0464)
#define MTK_AUDIN_PIO_MODE22_CLR     UINT32_C(0x0468)

/* GPIO169..172 = nibbles 1..4 of MODE21 */
#define MTK_AUDIN_GPIO_MOSI_MASK21   UINT32_C(0x000FFFF0)
#define MTK_AUDIN_GPIO_MOSI_FUNC21   UINT32_C(0x00011110)
/* GPIO173..175 = nibbles 5..7 of MODE21, GPIO176 = nibble 0 of MODE22 */
#define MTK_AUDIN_GPIO_MISO_MASK21   UINT32_C(0xFFF00000)
#define MTK_AUDIN_GPIO_MISO_FUNC21   UINT32_C(0x11100000)
#define MTK_AUDIN_GPIO_MISO_MASK22   UINT32_C(0x0000000F)
#define MTK_AUDIN_GPIO_MISO_FUNC22   UINT32_C(0x00000001)

/* =========================================================================
 * 3. MT6789 AFE Registers (0x11210000, size 0x2000) — UL1 (VUL12) & DL2 (ADDA)
 * ========================================================================= */
#define MTK_AFE_IN_AUDIO_TOP_CON0    UINT32_C(0x0000)
#define MTK_AFE_IN_TOP0_PDN_AFE      (UINT32_C(1) << 2)
#define MTK_AFE_IN_TOP0_PDN_ADC      (UINT32_C(1) << 24)
#define MTK_AFE_IN_TOP0_PDN_DAC      (UINT32_C(1) << 25)
#define MTK_AFE_IN_TOP0_PDN_PREDIS   (UINT32_C(1) << 26)
#define MTK_AFE_IN_TOP0_AHB_IDLE_EXT (UINT32_C(1) << 29)

#define MTK_AFE_IN_DAC_CON0          UINT32_C(0x0010)
#define MTK_AFE_IN_DAC_CON0_AFE_ON   (UINT32_C(1) << 0)

/* Crossbar interconnections (zero overlap with DL1->I2S3 on CONN0/1) */
#define MTK_AFE_IN_CONN3             UINT32_C(0x002C)  /* O_ADDA_DL_CH1 */
#define MTK_AFE_IN_CONN3_DL2_CH1     (UINT32_C(1) << 7)  /* I_DL2_CH1 = 7 */
#define MTK_AFE_IN_CONN4             UINT32_C(0x0030)  /* O_ADDA_DL_CH2 */
#define MTK_AFE_IN_CONN4_DL2_CH2     (UINT32_C(1) << 8)  /* I_DL2_CH2 = 8 */
#define MTK_AFE_IN_CONN21            UINT32_C(0x0470)  /* O_UL1_CH1 (VUL12) */
#define MTK_AFE_IN_CONN21_ADDA_CH1   (UINT32_C(1) << 3)  /* I_ADDA_UL_CH1 = 3 */
#define MTK_AFE_IN_CONN22            UINT32_C(0x0474)  /* O_UL1_CH2 (VUL12) */
#define MTK_AFE_IN_CONN22_ADDA_CH2   (UINT32_C(1) << 4)  /* I_ADDA_UL_CH2 = 4 */

#define MTK_AFE_IN_CONN_24BIT        UINT32_C(0x0048)
#define MTK_AFE_IN_CONN_24BIT_1      UINT32_C(0x0994)
#define MTK_AFE_IN_MEMIF_CON0        UINT32_C(0x08CC)
#define MTK_AFE_IN_MEMIF_CPU_HALIGN  (UINT32_C(1) << 1)

/* DL2 Memif (Earpiece / Headphone playback DMA) */
#define MTK_AFE_DL2_CON0             UINT32_C(0x0068)
#define MTK_AFE_DL2_BASE_MSB         UINT32_C(0x006C)
#define MTK_AFE_DL2_BASE             UINT32_C(0x0070)
#define MTK_AFE_DL2_CUR_MSB          UINT32_C(0x0074)
#define MTK_AFE_DL2_CUR              UINT32_C(0x0078)
#define MTK_AFE_DL2_END_MSB          UINT32_C(0x007C)
#define MTK_AFE_DL2_END              UINT32_C(0x0080)

/* VUL12 (UL1) Memif (Microphone capture DMA) */
#define MTK_AFE_VUL12_CON0           UINT32_C(0x0374)
#define MTK_AFE_VUL12_BASE_MSB       UINT32_C(0x0378)
#define MTK_AFE_VUL12_BASE           UINT32_C(0x037C)
#define MTK_AFE_VUL12_CUR_MSB        UINT32_C(0x0380)
#define MTK_AFE_VUL12_CUR            UINT32_C(0x0384)
#define MTK_AFE_VUL12_END_MSB        UINT32_C(0x0388)
#define MTK_AFE_VUL12_END            UINT32_C(0x038C)

/* Common memif CON0 fields (DL2 & VUL12) */
#define MTK_AFE_IN_RATE_48K          UINT32_C(10)       /* 0xA */
#define MTK_AFE_MEMIF_MODE_SHIFT     24u
#define MTK_AFE_MEMIF_MODE_MASK      (UINT32_C(0xF) << 24)
#define MTK_AFE_MEMIF_MINLEN_MASK    (UINT32_C(0xF) << 20)
#define MTK_AFE_MEMIF_PBUF_MASK      (UINT32_C(0x3) << 12)
#define MTK_AFE_VUL12_4CH_EN_BIT     (UINT32_C(1) << 11)
#define MTK_AFE_MEMIF_MONO_BIT       (UINT32_C(1) << 8)
#define MTK_AFE_MEMIF_HALIGN_BIT     (UINT32_C(1) << 4)
#define MTK_AFE_MEMIF_HD_MODE_MASK   UINT32_C(0x3)
#define MTK_AFE_MEMIF_HD_24_IN_32    UINT32_C(0x1)      /* S32_LE MSB-aligned */

/* MT6789 atomic memif agent enable (AFE_AGENT_ON@0x1B00, SET=0x1B04, CLR=0x1B08) */
#define MTK_AFE_IN_AGENT_ON          UINT32_C(0x1B00)
#define MTK_AFE_IN_AGENT_ON_SET      UINT32_C(0x1B04)
#define MTK_AFE_IN_AGENT_ON_CLR      UINT32_C(0x1B08)
#define MTK_AFE_IN_AGENT_DL2_BIT     (UINT32_C(1) << 5)
#define MTK_AFE_IN_AGENT_VUL12_BIT   (UINT32_C(1) << 31)

/* AFE ADDA Digital Interface (mt8186-dai-adda.c) */
#define MTK_AFE_ADDA_DL_SRC2_CON0    UINT32_C(0x0108)
#define MTK_AFE_ADDA_DL_SRC2_CON1    UINT32_C(0x010C)
#define MTK_AFE_ADDA_UL_SRC_CON0     UINT32_C(0x0114)
#define MTK_AFE_ADDA_UL_SRC_CON1     UINT32_C(0x0118)
#define MTK_AFE_ADDA_TOP_CON0        UINT32_C(0x0120)
#define MTK_AFE_ADDA_UL_DL_CON0      UINT32_C(0x0124)
#define MTK_AFE_ADDA_PREDIS_CON0     UINT32_C(0x0260)
#define MTK_AFE_ADDA_PREDIS_CON1     UINT32_C(0x0264)
#define MTK_AFE_ADDA_IIR_COEF_02_01  UINT32_C(0x0290)
#define MTK_AFE_ADDA_IIR_COEF_04_03  UINT32_C(0x0294)
#define MTK_AFE_ADDA_IIR_COEF_06_05  UINT32_C(0x0298)
#define MTK_AFE_ADDA_IIR_COEF_08_07  UINT32_C(0x029C)
#define MTK_AFE_ADDA_IIR_COEF_10_09  UINT32_C(0x02A0)
#define MTK_AFE_ADDA_DL_SDM_DCCOMP   UINT32_C(0x0C50)
#define MTK_AFE_ADDA_DL_SDM_DITHER   UINT32_C(0x0C70)
#define MTK_AFE_ADDA_DL_SDM_AUTORST  UINT32_C(0x0C74)
#define MTK_AFE_ADDA_MTKAIF_CFG0     UINT32_C(0x0E00)
#define MTK_AFE_ADDA_MTKAIF_RX_CFG0  UINT32_C(0x0E20)
#define MTK_AFE_ADDA_MTKAIF_RX_CFG2  UINT32_C(0x0E28)
#define MTK_AFE_AUD_PAD_TOP          UINT32_C(0x0E40)

/* ADDA bitfields */
#define MTK_ADDA_DL_RATE_48K         UINT32_C(8)
#define MTK_ADDA_DL_OUT_UP8X         UINT32_C(3)
#define MTK_ADDA_DL_MUTE_CH1_OFF     (UINT32_C(1) << 12)
#define MTK_ADDA_DL_MUTE_CH2_OFF     (UINT32_C(1) << 11)
#define MTK_ADDA_DL_GAIN_ON          (UINT32_C(1) << 1)
#define MTK_ADDA_DL_SRC_ON           (UINT32_C(1) << 0)
#define MTK_ADDA_DL_GAIN_NORMAL      UINT32_C(0xF74F)
#define MTK_ADDA_SDM_LEVEL_NORMAL    UINT32_C(0x1D)
#define MTK_ADDA_SDM_USE_3RD         (UINT32_C(1) << 28)
#define MTK_ADDA_SDM_DITHER_64TAP    (UINT32_C(1) << 20)
#define MTK_ADDA_SDM_USE_NEW_2ND     (UINT32_C(1) << 28)
#define MTK_ADDA_SDM_AUTORST_TH      UINT32_C(0x00190000)
#define MTK_ADDA_SDM_AUTORST_ON      (UINT32_C(1) << 31)

#define MTK_ADDA_UL_RATE_48K         UINT32_C(3)
#define MTK_ADDA_UL_IIR_ON           (UINT32_C(1) << 10)
#define MTK_ADDA_UL_SRC_ON           (UINT32_C(1) << 0)
#define MTK_ADDA_AFE_ON              (UINT32_C(1) << 0)
#define MTK_AUD_PAD_TOP_PROTO1_ON    UINT32_C(0x0031)
#define MTK_AUD_PAD_TOP_PROTO1_OFF   UINT32_C(0x0030)

/* =========================================================================
 * 4. MT6358 / MT6366 PMIC Audio Codec Registers (via mtk_pwrap_{read,write}16)
 * ========================================================================= */
#define MT6358_REG_DRV_CON3          UINT16_C(0x003C)
#define MT6358_REG_GPIO_DIR0         UINT16_C(0x0088)
#define MT6358_REG_GPIO_MODE2        UINT16_C(0x00D8)  /* MOSI */
#define MT6358_REG_GPIO_MODE2_SET    UINT16_C(0x00DA)
#define MT6358_REG_GPIO_MODE2_CLR    UINT16_C(0x00DC)
#define MT6358_REG_GPIO_MODE3        UINT16_C(0x00DE)  /* MISO */
#define MT6358_REG_GPIO_MODE3_SET    UINT16_C(0x00E0)
#define MT6358_REG_GPIO_MODE3_CLR    UINT16_C(0x00E2)
#define MT6358_REG_DCXO_CW14         UINT16_C(0x07AC)
#define MT6358_REG_LDO_VAUD28_CON0   UINT16_C(0x1AC4)
#define MT6358_REG_AUD_TOP_CKPDN0    UINT16_C(0x220C)
#define MT6358_REG_AUDNCP_CLKDIV0    UINT16_C(0x223A)
#define MT6358_REG_AUDNCP_CLKDIV1    UINT16_C(0x223C)
#define MT6358_REG_AUDNCP_CLKDIV2    UINT16_C(0x223E)
#define MT6358_REG_AUDNCP_CLKDIV3    UINT16_C(0x2240)
#define MT6358_REG_AUDNCP_CLKDIV4    UINT16_C(0x2242)
#define MT6358_REG_AFE_UL_DL_CON0    UINT16_C(0x2288)
#define MT6358_REG_AFE_DL_SRC2_CON0L UINT16_C(0x228A)
#define MT6358_REG_AFE_UL_SRC_CON0H  UINT16_C(0x228C)
#define MT6358_REG_AFE_UL_SRC_CON0L  UINT16_C(0x228E)
#define MT6358_REG_AFE_TOP_CON0      UINT16_C(0x2290)
#define MT6358_REG_AUDIO_TOP_CON0    UINT16_C(0x2292)
#define MT6358_REG_AFUNC_AUD_CON0    UINT16_C(0x2296)
#define MT6358_REG_AFUNC_AUD_CON2    UINT16_C(0x229A)
#define MT6358_REG_AFE_MTKAIF_CFG0   UINT16_C(0x22B4)
#define MT6358_REG_AFE_AUD_PAD_TOP   UINT16_C(0x22CC)
#define MT6358_REG_AUDENC_ANA_CON0   UINT16_C(0x2388)
#define MT6358_REG_AUDENC_ANA_CON1   UINT16_C(0x238A)
#define MT6358_REG_AUDENC_ANA_CON3   UINT16_C(0x238E)
#define MT6358_REG_AUDENC_ANA_CON6   UINT16_C(0x2394)
#define MT6358_REG_AUDENC_ANA_CON9   UINT16_C(0x239A)
#define MT6358_REG_AUDENC_ANA_CON10  UINT16_C(0x239C)
#define MT6358_REG_AUDDEC_ANA_CON0   UINT16_C(0x2408)
#define MT6358_REG_AUDDEC_ANA_CON1   UINT16_C(0x240A)
#define MT6358_REG_AUDDEC_ANA_CON2   UINT16_C(0x240C)
#define MT6358_REG_AUDDEC_ANA_CON4   UINT16_C(0x2410)
#define MT6358_REG_AUDDEC_ANA_CON6   UINT16_C(0x2414)
#define MT6358_REG_AUDDEC_ANA_CON7   UINT16_C(0x2416)
#define MT6358_REG_AUDDEC_ANA_CON9   UINT16_C(0x241A)
#define MT6358_REG_AUDDEC_ANA_CON10  UINT16_C(0x241C)
#define MT6358_REG_AUDDEC_ANA_CON11  UINT16_C(0x241E)
#define MT6358_REG_AUDDEC_ANA_CON12  UINT16_C(0x2420)
#define MT6358_REG_AUDDEC_ANA_CON13  UINT16_C(0x2422)
#define MT6358_REG_AUDDEC_ANA_CON14  UINT16_C(0x2424)
#define MT6358_REG_AUDDEC_ANA_CON15  UINT16_C(0x2426)
#define MT6358_REG_ZCD_CON0          UINT16_C(0x2488)
#define MT6358_REG_ZCD_CON2          UINT16_C(0x248C)  /* Headphone L/R gain */
#define MT6358_REG_ZCD_CON3          UINT16_C(0x248E)  /* Handset/Earpiece gain */
#define MT6358_REG_ACCDET_CON13      UINT16_C(0x2522)

/* MT6358 codec bitfields */
#define MT6358_DCXO_XO_AUDIO_EN      (UINT16_C(1) << 13)
#define MT6358_VAUD28_EN_BIT         (UINT16_C(1) << 0)
#define MT6358_CKPDN_AUDNCP          (UINT16_C(1) << 6)
#define MT6358_CKPDN_ZCD13M          (UINT16_C(1) << 5)
#define MT6358_CKPDN_AUDIF           (UINT16_C(1) << 2)
#define MT6358_CKPDN_AUD             (UINT16_C(1) << 1)
#define MT6358_AUDTOP_PDN_AFE        (UINT16_C(1) << 7)
#define MT6358_AUDTOP_PDN_DAC        (UINT16_C(1) << 6)
#define MT6358_AUDTOP_PDN_ADC        (UINT16_C(1) << 5)
#define MT6358_AUDTOP_PDN_I2S_DL     (UINT16_C(1) << 3)
#define MT6358_AUDTOP_PWR_CLK_DIS    (UINT16_C(1) << 2)
#define MT6358_AUDTOP_PDN_RESERVED   (UINT16_C(1) << 0)

#define MT6358_PGA_MUX_AIN0          UINT16_C(1)       /* CPDAY11 Main Mic */
#define MT6358_PGA_MUX_AIN2          UINT16_C(3)       /* CPDAY11 Sub Mic */
#define MT6358_ADC_MUX_PREAMP        UINT16_C(2)
#define MT6358_PGA_GAIN_DEFAULT      UINT16_C(4)       /* +24 dB per ucm2-HiFi.conf */
#define MT6358_PGA_GAIN_MAX          UINT16_C(4)

/* MT6358 DL PGA gain indices (inverted: 0 = +8 dB, 8 = 0 dB, 18 = -10 dB, 0x1F = -40 dB) */
#define MT6358_DL_GAIN_8DB           UINT16_C(0)
#define MT6358_DL_GAIN_0DB           UINT16_C(8)
#define MT6358_DL_GAIN_N10DB         UINT16_C(18)
#define MT6358_DL_GAIN_N40DB         UINT16_C(0x1F)
#define MT6358_DL_GAIN_N40DB_STEREO  ((UINT16_C(0x1F) << 7) | UINT16_C(0x1F))
#define MT6358_DL_GAIN_STEREO_MASK   UINT16_C(0x0F9F)

/* =========================================================================
 * 5. Stream Parameters, Input/Output Routing Enums & Error Codes
 * ========================================================================= */
#define MTK_AUDIN_SAMPLE_RATE        UINT32_C(48000)
#define MTK_AUDIN_CHANNELS           UINT32_C(2)
#define MTK_AUDIN_RING_FRAMES        UINT32_C(4096)
#define MTK_AUDIN_COREAUDIO_BYTES    (MTK_AUDIN_RING_FRAMES * MTK_AUDIN_CHANNELS * UINT32_C(2))
#define MTK_AUDIN_DMA_BYTES          (MTK_AUDIN_RING_FRAMES * MTK_AUDIN_CHANNELS * UINT32_C(4))
#define MTK_AUDIN_DMA_PHYS_MASK      UINT64_C(0x00000003FFFFFFFF)  /* 34-bit MT6789 AFE DMA */
#define MTK_AUDIN_IN_LATENCY_FRAMES  UINT32_C(256)
#define MTK_AUDIN_IN_SAFETY_FRAMES   UINT32_C(384)
#define MTK_AUDIN_OUT_LATENCY_FRAMES UINT32_C(512)
#define MTK_AUDIN_OUT_SAFETY_FRAMES  UINT32_C(640)
#define MTK_AUDIN_FEED_AHEAD_FRAMES  UINT32_C(384)

enum MtkAudInMicSource {
    MTK_AUDIN_MIC_MAIN_AIN0 = 0,     /* Bottom Main Mic -> AIN0 */
    MTK_AUDIN_MIC_SUB_AIN2  = 1      /* Front/Sub Mic   -> AIN2 */
};

enum MtkAudInOutputRoute {
    MTK_AUDIN_OUT_NONE      = 0,
    MTK_AUDIN_OUT_EARPIECE  = 1,     /* Handset Receiver (RCV Mux) */
    MTK_AUDIN_OUT_HEADPHONE = 2      /* Headphone L/R (HPL/HPR Mux) */
};

enum MtkAudInError {
    MTK_AUDIN_OK          = 0,
    MTK_AUDIN_ERR_INVAL   = -1,
    MTK_AUDIN_ERR_NO_HW   = -2,
    MTK_AUDIN_ERR_NO_PMIC = -3,
    MTK_AUDIN_ERR_SPM     = -4,
    MTK_AUDIN_ERR_PMIC_IO = -5
};

/* =========================================================================
 * 6. Hardware Ops & State Structures
 * ========================================================================= */
typedef struct MtkAudInOps {
    void *ctx;
    uint32_t (*read32)(void *ctx, unsigned region, uint32_t off);
    void (*write32)(void *ctx, unsigned region, uint32_t off, uint32_t val);
    bool (*pmic_avail)(void *ctx);
    bool (*pmic_read16)(void *ctx, uint16_t reg, uint16_t *out_val);
    bool (*pmic_write16)(void *ctx, uint16_t reg, uint16_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    uint64_t (*now_us)(void *ctx);
} MtkAudInOps;

typedef struct MtkAudInHw {
    MtkAudInOps ops;
    bool initialized;
    bool spm_powered;
    bool codec_ready;

    /* Capture (UL1 / VUL12) state */
    bool ul_running;
    uint64_t ul_dma_phys;
    uint32_t ul_dma_bytes;
    uint32_t mic_source;       /* MtkAudInMicSource */
    uint16_t mic_pga_gain;     /* 0..4 (0..+24 dB) */

    /* Downlink (DL2 -> ADDA) state */
    bool dl_running;
    uint64_t dl_dma_phys;
    uint32_t dl_dma_bytes;
    uint32_t dl_route;         /* MtkAudInOutputRoute */
    uint32_t dl_volume_0_100;  /* 0..100 */
    uint16_t dl_pga_reg;       /* MT6358 gain index (0..18 or 0x1F) */

    /* Diagnostics */
    uint32_t pmic_io_errors;
    uint32_t ul_starts;
    uint32_t dl_starts;
} MtkAudInHw;

/* =========================================================================
 * 7. Low-Level Register & PMIC Helpers
 * ========================================================================= */
static inline uint32_t
mtk_audin_r32(const MtkAudInHw *hw, unsigned region, uint32_t off)
{
    return hw->ops.read32(hw->ops.ctx, region, off);
}

static inline void
mtk_audin_w32(const MtkAudInHw *hw, unsigned region, uint32_t off, uint32_t val)
{
    hw->ops.write32(hw->ops.ctx, region, off, val);
}

static inline void
mtk_audin_rmw32(const MtkAudInHw *hw, unsigned region, uint32_t off,
                uint32_t clr, uint32_t set)
{
    const uint32_t cur = mtk_audin_r32(hw, region, off);
    mtk_audin_w32(hw, region, off, (cur & ~clr) | set);
}

static inline void
mtk_audin_delay(const MtkAudInHw *hw, uint32_t us)
{
    if (hw->ops.delay_us != NULL && us > 0u) {
        hw->ops.delay_us(hw->ops.ctx, us);
    }
}

static inline uint64_t
mtk_audin_now_us(const MtkAudInHw *hw)
{
    return (hw->ops.now_us != NULL) ? hw->ops.now_us(hw->ops.ctx) : UINT64_C(0);
}

static inline bool
mtk_audin_pmic_r16(MtkAudInHw *hw, uint16_t reg, uint16_t *out)
{
    if (!hw->ops.pmic_read16(hw->ops.ctx, reg, out)) {
        hw->pmic_io_errors++;
        return false;
    }
    return true;
}

static inline bool
mtk_audin_pmic_w16(MtkAudInHw *hw, uint16_t reg, uint16_t val)
{
    if (!hw->ops.pmic_write16(hw->ops.ctx, reg, val)) {
        hw->pmic_io_errors++;
        return false;
    }
    return true;
}

static inline bool
mtk_audin_pmic_rmw16(MtkAudInHw *hw, uint16_t reg, uint16_t mask, uint16_t val)
{
    uint16_t cur = 0u;
    if (!mtk_audin_pmic_r16(hw, reg, &cur)) {
        return false;
    }
    const uint16_t next = (uint16_t)((cur & (uint16_t)(~mask)) | (val & mask));
    return mtk_audin_pmic_w16(hw, reg, next);
}

static inline bool
mtk_audin_ops_valid(const MtkAudInHw *hw)
{
    return hw != NULL &&
           hw->ops.read32 != NULL && hw->ops.write32 != NULL &&
           hw->ops.pmic_avail != NULL &&
           hw->ops.pmic_read16 != NULL && hw->ops.pmic_write16 != NULL &&
           hw->ops.now_us != NULL;
}

/* =========================================================================
 * 8. QEMU / Dead-Bus Hardware Guard (Read-Only Probe, 0 Writes on Failure)
 * ========================================================================= */
static inline bool
mtk_audin_hw_present(const MtkAudInHw *hw)
{
    if (!mtk_audin_ops_valid(hw)) {
        return false;
    }
    const uint32_t spm_sta = mtk_audin_r32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_PWR_STATUS);
    if (spm_sta == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    const uint32_t pio_din = mtk_audin_r32(hw, MTK_AUDIN_REG_PIO, MTK_AUDIN_PIO_DIN0);
    if (pio_din == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    if (!hw->ops.pmic_avail(hw->ops.ctx)) {
        return false;
    }
    return true;
}

/* =========================================================================
 * 9. SPM Audio Power Domain, Clocks, and MT6358 Base Init
 * ========================================================================= */
static inline int
mtk_audin_ensure_spm_and_clocks(MtkAudInHw *hw)
{
    /* Enable topckgen AUDIO_SEL (26M) + AUD_INTBUS_SEL (MAINPLL_D4_D4) & infracfg audio CGs
     * strictly BEFORE checking/powering SPM MT6789_POWER_DOMAIN_AUDIO. */
    mtk_audin_w32(hw, MTK_AUDIN_REG_TOPCKGEN, MTK_AUDIN_TOP_CLK_CFG_7_CLR,
                  (UINT32_C(0x3) << 24) | (UINT32_C(1) << 31));
    mtk_audin_w32(hw, MTK_AUDIN_REG_TOPCKGEN, MTK_AUDIN_TOP_CLK_CFG_8_CLR,
                  UINT32_C(0x3) | (UINT32_C(1) << 7));
    mtk_audin_w32(hw, MTK_AUDIN_REG_TOPCKGEN, MTK_AUDIN_TOP_CLK_CFG_8_SET, UINT32_C(1));
    mtk_audin_w32(hw, MTK_AUDIN_REG_TOPCKGEN, MTK_AUDIN_TOP_CLK_UPD1,
                  MTK_AUDIN_TOP_UPD1_AUDIO | MTK_AUDIN_TOP_UPD1_INTBUS);

    mtk_audin_w32(hw, MTK_AUDIN_REG_INFRA_AO, MTK_AUDIN_INFRA_CG1_CLR, MTK_AUDIN_INFRA_CG1_AUDIO);
    mtk_audin_w32(hw, MTK_AUDIN_REG_INFRA_AO, MTK_AUDIN_INFRA_CG2_CLR, MTK_AUDIN_INFRA_CG2_AUD_26M);

    /* Power on SPM AUDIO domain if not already active (e.g. if NativeMtkAudio hasn't run) */
    const uint32_t s1_init = mtk_audin_r32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_PWR_STATUS);
    const uint32_t s2_init = mtk_audin_r32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_PWR_STATUS_2ND);
    if ((s1_init & MTK_AUDIN_SPM_AUDIO_STA_MASK) == 0u ||
        (s2_init & MTK_AUDIN_SPM_AUDIO_STA_MASK) == 0u) {
        mtk_audin_rmw32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_AUDIO_PWR_CON,
                        0u, MTK_AUDIN_SPM_PWR_ON);
        mtk_audin_rmw32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_AUDIO_PWR_CON,
                        0u, MTK_AUDIN_SPM_PWR_ON_2ND);

        const uint64_t deadline = mtk_audin_now_us(hw) + UINT64_C(10000);
        for (;;) {
            const uint32_t s1 = mtk_audin_r32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_PWR_STATUS);
            const uint32_t s2 = mtk_audin_r32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_PWR_STATUS_2ND);
            if (s1 == UINT32_C(0xFFFFFFFF) || s2 == UINT32_C(0xFFFFFFFF)) {
                return MTK_AUDIN_ERR_NO_HW;
            }
            if ((s1 & MTK_AUDIN_SPM_AUDIO_STA_MASK) != 0u &&
                (s2 & MTK_AUDIN_SPM_AUDIO_STA_MASK) != 0u) {
                break;
            }
            if (mtk_audin_now_us(hw) >= deadline) {
                return MTK_AUDIN_ERR_SPM;
            }
            mtk_audin_delay(hw, 10u);
        }

        mtk_audin_rmw32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_AUDIO_PWR_CON,
                        MTK_AUDIN_SPM_PWR_CLK_DIS, 0u);
        mtk_audin_rmw32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_AUDIO_PWR_CON,
                        MTK_AUDIN_SPM_PWR_ISO, 0u);
        mtk_audin_rmw32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_AUDIO_PWR_CON,
                        0u, MTK_AUDIN_SPM_PWR_RST_B);
        mtk_audin_rmw32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_AUDIO_PWR_CON,
                        MTK_AUDIN_SPM_SRAM_PDN, 0u);

        const uint64_t sram_dl = mtk_audin_now_us(hw) + UINT64_C(10000);
        for (;;) {
            const uint32_t con = mtk_audin_r32(hw, MTK_AUDIN_REG_SPM, MTK_AUDIN_SPM_AUDIO_PWR_CON);
            if (con == UINT32_C(0xFFFFFFFF)) {
                return MTK_AUDIN_ERR_NO_HW;
            }
            if ((con & MTK_AUDIN_SPM_SRAM_ACK) == 0u) {
                break;
            }
            if (mtk_audin_now_us(hw) >= sram_dl) {
                return MTK_AUDIN_ERR_SPM;
            }
            mtk_audin_delay(hw, 10u);
        }

        mtk_audin_w32(hw, MTK_AUDIN_REG_INFRA_AO, MTK_AUDIN_INFRA_PROT_CLR,
                      MTK_AUDIN_INFRA_PROT_MASK);
        const uint64_t prot_dl = mtk_audin_now_us(hw) + UINT64_C(10000);
        for (;;) {
            const uint32_t sta = mtk_audin_r32(hw, MTK_AUDIN_REG_INFRA_AO,
                                               MTK_AUDIN_INFRA_PROT_STA);
            if (sta == UINT32_C(0xFFFFFFFF)) {
                return MTK_AUDIN_ERR_NO_HW;
            }
            if ((sta & MTK_AUDIN_INFRA_PROT_MASK) == 0u) {
                break;
            }
            if (mtk_audin_now_us(hw) >= prot_dl) {
                return MTK_AUDIN_ERR_SPM;
            }
            mtk_audin_delay(hw, 10u);
        }
    }

    /* Post-SPM AFE internal clocks & 24-bit crossbar setup (preserving NativeMtkAudio bits) */
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_INFRA_AO, MTK_AUDIN_INFRA_DCM_CTRL,
                    0u, MTK_AUDIN_INFRA_DCM_AUD_BIT);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_AUDIO_TOP_CON0,
                    MTK_AFE_IN_TOP0_PDN_AFE | MTK_AFE_IN_TOP0_PDN_ADC |
                    MTK_AFE_IN_TOP0_PDN_DAC | MTK_AFE_IN_TOP0_PDN_PREDIS,
                    MTK_AFE_IN_TOP0_AHB_IDLE_EXT);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_MEMIF_CON0,
                    MTK_AFE_IN_MEMIF_CPU_HALIGN, 0u);
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN_24BIT, UINT32_C(0xFFFFFFFF));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN_24BIT_1, UINT32_C(0xFFFFFFFF));

    hw->spm_powered = true;
    return MTK_AUDIN_OK;
}

static inline void
mtk_audin_ap_gpio_mosi(const MtkAudInHw *hw, bool enable)
{
    mtk_audin_w32(hw, MTK_AUDIN_REG_PIO, MTK_AUDIN_PIO_MODE21_CLR, MTK_AUDIN_GPIO_MOSI_MASK21);
    if (enable) {
        mtk_audin_w32(hw, MTK_AUDIN_REG_PIO, MTK_AUDIN_PIO_MODE21_SET, MTK_AUDIN_GPIO_MOSI_FUNC21);
    }
}

static inline void
mtk_audin_ap_gpio_miso(const MtkAudInHw *hw, bool enable)
{
    mtk_audin_w32(hw, MTK_AUDIN_REG_PIO, MTK_AUDIN_PIO_MODE21_CLR, MTK_AUDIN_GPIO_MISO_MASK21);
    mtk_audin_w32(hw, MTK_AUDIN_REG_PIO, MTK_AUDIN_PIO_MODE22_CLR, MTK_AUDIN_GPIO_MISO_MASK22);
    if (enable) {
        mtk_audin_w32(hw, MTK_AUDIN_REG_PIO, MTK_AUDIN_PIO_MODE21_SET, MTK_AUDIN_GPIO_MISO_FUNC21);
        mtk_audin_w32(hw, MTK_AUDIN_REG_PIO, MTK_AUDIN_PIO_MODE22_SET, MTK_AUDIN_GPIO_MISO_FUNC22);
    }
}

static inline bool
mtk_audin_pmic_gpio_mosi(MtkAudInHw *hw, bool enable)
{
    if (enable) {
        return mtk_audin_pmic_rmw16(hw, MT6358_REG_GPIO_MODE2_CLR, 0x01F8u, 0x01F8u) &&
               mtk_audin_pmic_w16(hw, MT6358_REG_GPIO_MODE2_SET, 0x0249u) &&
               mtk_audin_pmic_w16(hw, MT6358_REG_GPIO_MODE2, 0x0249u);
    }
    return mtk_audin_pmic_rmw16(hw, MT6358_REG_GPIO_MODE2_CLR, 0x01F8u, 0x01F8u) &&
           mtk_audin_pmic_rmw16(hw, MT6358_REG_GPIO_MODE2, 0x01F8u, 0x0000u) &&
           mtk_audin_pmic_rmw16(hw, MT6358_REG_GPIO_DIR0, (uint16_t)(0xFu << 8), 0x0000u);
}

static inline bool
mtk_audin_pmic_gpio_miso(MtkAudInHw *hw, bool enable)
{
    if (enable) {
        return mtk_audin_pmic_w16(hw, MT6358_REG_GPIO_MODE3_CLR, 0xFFFFu) &&
               mtk_audin_pmic_w16(hw, MT6358_REG_GPIO_MODE3_SET, 0x0249u) &&
               mtk_audin_pmic_w16(hw, MT6358_REG_GPIO_MODE3, 0x0249u);
    }
    return mtk_audin_pmic_w16(hw, MT6358_REG_GPIO_MODE3_CLR, 0xFFFFu) &&
           mtk_audin_pmic_w16(hw, MT6358_REG_GPIO_MODE3, 0x0000u) &&
           mtk_audin_pmic_rmw16(hw, MT6358_REG_GPIO_DIR0, (uint16_t)(0xFu << 12), 0x0000u);
}

/* Map CoreAudio volume [0..100] -> MT6358 DL PGA gain index:
 *   0   -> 0x1F (-40 dB mute)
 *   1..100 -> 18 (-10 dB) .. 0 (+8 dB) linearly */
static inline uint16_t
mtk_audin_volume_to_dl_pga(uint32_t vol_0_100)
{
    if (vol_0_100 == 0u) {
        return MT6358_DL_GAIN_N40DB;
    }
    if (vol_0_100 >= 100u) {
        return MT6358_DL_GAIN_8DB;
    }
    const uint32_t step = (vol_0_100 * 18u + 50u) / 100u;
    return (uint16_t)(18u - ((step > 18u) ? 18u : step));
}

static inline bool
mtk_audin_pmic_codec_base_init(MtkAudInHw *hw)
{
    /* Matches mt6358_codec_init_reg() + VAUD28 enable */
    bool ok = true;
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_LDO_VAUD28_CON0,
                               MT6358_VAUD28_EN_BIT, MT6358_VAUD28_EN_BIT);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON0,
                               (uint16_t)((1u << 12) | (1u << 13)),
                               (uint16_t)((1u << 12) | (1u << 13)));
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON6,
                               (uint16_t)(1u << 4), (uint16_t)(1u << 4));
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON7,
                               (uint16_t)(1u << 4), (uint16_t)(1u << 4));
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_ACCDET_CON13, 0x700Eu);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_DRV_CON3, 0x8888u);
    ok &= mtk_audin_pmic_gpio_mosi(hw, false);
    ok &= mtk_audin_pmic_gpio_miso(hw, false);
    return ok;
}

static inline bool
mtk_audin_pmic_common_clk_on(MtkAudInHw *hw, bool for_dl, bool for_ul)
{
    bool ok = true;
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_DCXO_CW14,
                               MT6358_DCXO_XO_AUDIO_EN, MT6358_DCXO_XO_AUDIO_EN);
    /* Clear RG_AUDGLB_PWRDN_VA28 (bit 4) */
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON13, (uint16_t)(1u << 4), 0u);
    /* CLKSQ from internal DCXO (bit 1 = 0, bit 0 = 1) */
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDENC_ANA_CON6, 0x0003u, 0x0001u);

    uint16_t ck_clr = (uint16_t)(MT6358_CKPDN_AUD | MT6358_CKPDN_AUDIF);
    if (for_dl) {
        ck_clr = (uint16_t)(ck_clr | MT6358_CKPDN_AUDNCP | MT6358_CKPDN_ZCD13M);
    }
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUD_TOP_CKPDN0, ck_clr, 0u);
    mtk_audin_delay(hw, 250u);

    uint16_t top_clr = (uint16_t)(MT6358_AUDTOP_PDN_AFE | MT6358_AUDTOP_PWR_CLK_DIS);
    if (for_dl) {
        top_clr = (uint16_t)(top_clr | MT6358_AUDTOP_PDN_DAC);
    }
    if (for_ul) {
        top_clr = (uint16_t)(top_clr | MT6358_AUDTOP_PDN_ADC |
                             MT6358_AUDTOP_PDN_I2S_DL | MT6358_AUDTOP_PDN_RESERVED);
    }
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDIO_TOP_CON0, top_clr, 0u);
    mtk_audin_delay(hw, 250u);

    /* Ensure normal data path (not sine-gen) and PMIC AFE_ON */
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AFE_TOP_CON0, 0x0003u, 0x0000u);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AFE_UL_DL_CON0, 0x0001u, 0x0001u);
    return ok;
}

static inline void
mtk_audin_pmic_common_clk_maybe_off(MtkAudInHw *hw)
{
    if (hw->ul_running || hw->dl_running) {
        return;
    }
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AFE_UL_DL_CON0, 0x0001u, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDIO_TOP_CON0,
                               (uint16_t)(MT6358_AUDTOP_PDN_AFE | MT6358_AUDTOP_PDN_DAC |
                                          MT6358_AUDTOP_PDN_ADC | MT6358_AUDTOP_PWR_CLK_DIS),
                               (uint16_t)(MT6358_AUDTOP_PDN_AFE | MT6358_AUDTOP_PDN_DAC |
                                          MT6358_AUDTOP_PDN_ADC | MT6358_AUDTOP_PWR_CLK_DIS));
    mtk_audin_delay(hw, 250u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUD_TOP_CKPDN0,
                               (uint16_t)(MT6358_CKPDN_AUD | MT6358_CKPDN_AUDIF |
                                          MT6358_CKPDN_AUDNCP | MT6358_CKPDN_ZCD13M),
                               (uint16_t)(MT6358_CKPDN_AUD | MT6358_CKPDN_AUDIF |
                                          MT6358_CKPDN_AUDNCP | MT6358_CKPDN_ZCD13M));
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDENC_ANA_CON6, 0x0001u, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON13,
                               (uint16_t)(1u << 4), (uint16_t)(1u << 4));
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_DCXO_CW14, MT6358_DCXO_XO_AUDIO_EN, 0u);
}

/* =========================================================================
 * 10. Public Hardware Init
 * ========================================================================= */
static inline int
mtk_audin_hw_init(MtkAudInHw *hw, uint32_t default_mic, uint32_t default_out)
{
    if (!mtk_audin_ops_valid(hw)) {
        return MTK_AUDIN_ERR_INVAL;
    }
    if (!mtk_audin_hw_present(hw)) {
        return hw->ops.pmic_avail(hw->ops.ctx) ? MTK_AUDIN_ERR_NO_HW : MTK_AUDIN_ERR_NO_PMIC;
    }

    int rc = mtk_audin_ensure_spm_and_clocks(hw);
    if (rc != MTK_AUDIN_OK) {
        return rc;
    }

    if (!mtk_audin_pmic_codec_base_init(hw)) {
        return MTK_AUDIN_ERR_PMIC_IO;
    }

    hw->mic_source = (default_mic == MTK_AUDIN_MIC_SUB_AIN2)
        ? (uint32_t)MTK_AUDIN_MIC_SUB_AIN2 : (uint32_t)MTK_AUDIN_MIC_MAIN_AIN0;
    hw->mic_pga_gain = MT6358_PGA_GAIN_DEFAULT;
    hw->dl_route = (default_out <= (uint32_t)MTK_AUDIN_OUT_HEADPHONE)
        ? default_out : (uint32_t)MTK_AUDIN_OUT_EARPIECE;
    hw->dl_volume_0_100 = 80u;
    hw->dl_pga_reg = mtk_audin_volume_to_dl_pga(hw->dl_volume_0_100);
    hw->codec_ready = true;
    hw->initialized = true;
    return MTK_AUDIN_OK;
}

/* =========================================================================
 * 11. Microphone Capture Path (MT6358 AIN0/AIN2 ACC -> ADDA UL -> VUL12/UL1)
 * ========================================================================= */
static inline bool
mtk_audin_pmic_set_mic_input(MtkAudInHw *hw, uint32_t mic_source, uint16_t pga_gain)
{
    const uint16_t mux = (mic_source == (uint32_t)MTK_AUDIN_MIC_SUB_AIN2)
        ? MT6358_PGA_MUX_AIN2 : MT6358_PGA_MUX_AIN0;
    const uint16_t gain = (pga_gain > MT6358_PGA_GAIN_MAX) ? MT6358_PGA_GAIN_MAX : pga_gain;
    hw->mic_source = (mic_source == (uint32_t)MTK_AUDIN_MIC_SUB_AIN2)
        ? (uint32_t)MTK_AUDIN_MIC_SUB_AIN2 : (uint32_t)MTK_AUDIN_MIC_MAIN_AIN0;
    hw->mic_pga_gain = gain;

    if (!hw->ul_running) {
        return true;
    }
    const uint16_t ana_val = (uint16_t)(
        (1u << 0) |                         /* RG_AUDPREAMPL/R ON */
        ((uint32_t)(mux & 0x3u) << 6) |     /* INPUTSEL: AIN0 (1) or AIN2 (3) */
        ((uint32_t)(gain & 0x7u) << 8) |    /* GAIN: 0..4 (+0..+24 dB) */
        (1u << 12) |                        /* RG_AUDADCL/R PWRUP */
        ((uint32_t)MT6358_ADC_MUX_PREAMP << 13));
    return mtk_audin_pmic_w16(hw, MT6358_REG_AUDENC_ANA_CON0, ana_val) &&
           mtk_audin_pmic_w16(hw, MT6358_REG_AUDENC_ANA_CON1, ana_val);
}

static inline int
mtk_audin_start_capture(MtkAudInHw *hw, uint64_t dma_phys, uint32_t dma_bytes)
{
    if (!hw || !hw->initialized || !hw->codec_ready) {
        return MTK_AUDIN_ERR_INVAL;
    }
    if (dma_phys == 0u || dma_bytes < 64u || (dma_bytes & 15u) != 0u ||
        (dma_phys + (uint64_t)dma_bytes - 1u) > MTK_AUDIN_DMA_PHYS_MASK) {
        return MTK_AUDIN_ERR_INVAL;
    }

    const uint64_t end_phys = dma_phys + (uint64_t)dma_bytes - 1u;
    hw->ul_dma_phys = dma_phys;
    hw->ul_dma_bytes = dma_bytes;

    /* 1. AP MTKAIF MISO GPIOs (GPIO173..176 -> func 1) + AFE clocks */
    mtk_audin_ap_gpio_miso(hw, true);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_AUDIO_TOP_CON0,
                    MTK_AFE_IN_TOP0_PDN_AFE | MTK_AFE_IN_TOP0_PDN_ADC,
                    MTK_AFE_IN_TOP0_AHB_IDLE_EXT);

    /* 2. PMIC MT6358 clocks, ADC supply, MICBIAS0 (1.9V), ACC PGA/ADC & MTKAIF TX (Proto 1) */
    bool ok = true;
    ok &= mtk_audin_pmic_common_clk_on(hw, false, true);
    ok &= mtk_audin_pmic_gpio_miso(hw, true);
    /* ADC CLKGEN (13M) + LCLDO_ENC 1.8V + remote sense */
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON13, (uint16_t)(1u << 5), (uint16_t)(1u << 5));
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDENC_ANA_CON3, 0x0000u);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON14, 0x2500u, 0x0100u);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON14, 0x2500u, 0x2500u);
    /* MICBIAS0 = 1.9V, ACC mode (matches ucm2-HiFi.conf) */
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDENC_ANA_CON9, 0xFF00u, 0x0000u);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDENC_ANA_CON9, 0x00FFu, 0x0021u);

    const uint16_t mux = (hw->mic_source == (uint32_t)MTK_AUDIN_MIC_SUB_AIN2)
        ? MT6358_PGA_MUX_AIN2 : MT6358_PGA_MUX_AIN0;
    const uint16_t gain = (hw->mic_pga_gain > MT6358_PGA_GAIN_MAX)
        ? MT6358_PGA_GAIN_MAX : hw->mic_pga_gain;
    const uint16_t ana_val = (uint16_t)(
        (1u << 0) | ((uint32_t)(mux & 0x3u) << 6) | ((uint32_t)(gain & 0x7u) << 8) |
        (1u << 12) | ((uint32_t)MT6358_ADC_MUX_PREAMP << 13));
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDENC_ANA_CON0, ana_val);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDENC_ANA_CON1, ana_val);

    /* MTKAIF Protocol 1 TX FIFO & UL SRC ON */
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AFE_MTKAIF_CFG0, 0x0000u);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AFE_AUD_PAD_TOP, 0xFF00u, 0x3100u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AFE_UL_SRC_CON0H, 0x0000u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AFE_UL_SRC_CON0L, 0x0001u);
    if (!ok) {
        return MTK_AUDIN_ERR_PMIC_IO;
    }

    /* 3. AFE ADDA UL (48 kHz + 35 Hz HPF IIR + MTKAIF Protocol 1) */
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_IIR_COEF_02_01, UINT32_C(0x00000000));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_IIR_COEF_04_03, UINT32_C(0x00003FB8));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_IIR_COEF_06_05, UINT32_C(0x3FB80000));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_IIR_COEF_08_07, UINT32_C(0x3FB80000));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_IIR_COEF_10_09, UINT32_C(0x0000C048));

    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_TOP_CON0, UINT32_C(1), 0u);
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_MTKAIF_CFG0, UINT32_C(0));
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_MTKAIF_RX_CFG0, UINT32_C(1), 0u);
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_AUD_PAD_TOP, MTK_AUD_PAD_TOP_PROTO1_ON);

    const uint32_t ul_src = (MTK_ADDA_UL_RATE_48K << 17) | MTK_ADDA_UL_IIR_ON | MTK_ADDA_UL_SRC_ON;
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_UL_SRC_CON0, ul_src);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_UL_DL_CON0, 0u, MTK_ADDA_AFE_ON);

    /* 4. AFE Crossbar: ADDA_UL_CH1/2 -> UL1_CH1/2 (AFE_CONN21 b3, AFE_CONN22 b4) */
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN21, 0u, MTK_AFE_IN_CONN21_ADDA_CH1);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN22, 0u, MTK_AFE_IN_CONN22_ADDA_CH2);

    /* 5. VUL12 34-bit DMA ring + 48 kHz 2-ch S32_LE MSB */
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_VUL12_BASE, (uint32_t)(dma_phys & UINT32_C(0xFFFFFFFF)));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_VUL12_BASE_MSB, (uint32_t)(dma_phys >> 32));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_VUL12_END, (uint32_t)(end_phys & UINT32_C(0xFFFFFFFF)));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_VUL12_END_MSB, (uint32_t)(end_phys >> 32));

    const uint32_t vul_clr = MTK_AFE_MEMIF_MODE_MASK | MTK_AFE_VUL12_4CH_EN_BIT |
                             MTK_AFE_MEMIF_MONO_BIT | MTK_AFE_MEMIF_HALIGN_BIT |
                             MTK_AFE_MEMIF_HD_MODE_MASK;
    const uint32_t vul_set = (MTK_AFE_IN_RATE_48K << MTK_AFE_MEMIF_MODE_SHIFT) |
                             MTK_AFE_MEMIF_HALIGN_BIT | MTK_AFE_MEMIF_HD_24_IN_32;
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_VUL12_CON0, vul_clr, vul_set);

    /* 6. Enable AFE master (non-destructive OR) + atomic VUL12 agent bit 31 */
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_DAC_CON0, 0u, MTK_AFE_IN_DAC_CON0_AFE_ON);
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_AGENT_ON_SET, MTK_AFE_IN_AGENT_VUL12_BIT);

    hw->ul_running = true;
    hw->ul_starts++;
    return MTK_AUDIN_OK;
}

static inline void
mtk_audin_stop_capture(MtkAudInHw *hw)
{
    if (!hw || !mtk_audin_ops_valid(hw) || !hw->ul_running) {
        return;
    }
    /* 1. Atomic stop VUL12 agent + clear UL1 crossbar & ADDA UL */
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_AGENT_ON_CLR, MTK_AFE_IN_AGENT_VUL12_BIT);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN21, MTK_AFE_IN_CONN21_ADDA_CH1, 0u);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN22, MTK_AFE_IN_CONN22_ADDA_CH2, 0u);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_UL_SRC_CON0, MTK_ADDA_UL_SRC_ON, 0u);
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_AUD_PAD_TOP, MTK_AUD_PAD_TOP_PROTO1_OFF);
    mtk_audin_delay(hw, 130u);
    mtk_audin_ap_gpio_miso(hw, false);

    if (!hw->dl_running) {
        mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_UL_DL_CON0, MTK_ADDA_AFE_ON, 0u);
    }

    /* 2. Power down PMIC UL SRC, MTKAIF TX, PGA/ADC, MICBIAS0, LCLDO_ENC & MISO pins */
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AFE_UL_SRC_CON0L, 0x0001u, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AFE_AUD_PAD_TOP, 0xFF00u, 0x3000u);
    (void)mtk_audin_pmic_w16(hw, MT6358_REG_AUDENC_ANA_CON0, 0x0000u);
    (void)mtk_audin_pmic_w16(hw, MT6358_REG_AUDENC_ANA_CON1, 0x0000u);
    (void)mtk_audin_pmic_w16(hw, MT6358_REG_AUDENC_ANA_CON9, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON14, 0x2500u, 0x0100u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON14, 0x2500u, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON13, (uint16_t)(1u << 5), 0u);
    (void)mtk_audin_pmic_gpio_miso(hw, false);

    hw->ul_running = false;
    mtk_audin_pmic_common_clk_maybe_off(hw);
}

/* =========================================================================
 * 12. Earpiece & Headphone Downlink Path (DL2 -> ADDA DL -> MT6358 RCV / HP)
 * ========================================================================= */
static inline bool
mtk_audin_pmic_ncp_on(MtkAudInHw *hw)
{
    bool ok = true;
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON2, 0x4000u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDNCP_CLKDIV1, 0x0001u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDNCP_CLKDIV2, 0x002Cu); /* 26M/43 = 604 kHz */
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDNCP_CLKDIV0, 0x0001u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDNCP_CLKDIV4, 0x0003u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDNCP_CLKDIV3, 0x0000u);
    mtk_audin_delay(hw, 260u);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON14, 0x1055u, 0x1055u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON15, 0x0001u);
    mtk_audin_delay(hw, 110u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_ZCD_CON0, 0x0000u);
    return ok;
}

static inline void
mtk_audin_pmic_ncp_off(MtkAudInHw *hw)
{
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON12,
                               (uint16_t)(1u << 8), (uint16_t)(1u << 8));
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON15, 0x0001u, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON14, 0x1055u, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDNCP_CLKDIV3, 0x0001u, 0x0001u);
}

static inline void
mtk_audin_pmic_hp_pull_down(MtkAudInHw *hw, bool enable)
{
    if (enable) {
        for (uint16_t i = 0u; i <= 6u; ++i) {
            (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON4, 0x0007u, i);
            mtk_audin_delay(hw, 600u);
        }
    } else {
        for (uint16_t i = 6u; i >= 1u; --i) {
            (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON4, 0x0007u, i);
            mtk_audin_delay(hw, 600u);
        }
    }
}

static inline void
mtk_audin_pmic_hp_stage_ramp(MtkAudInHw *hw, bool up)
{
    for (uint16_t i = 0u; i <= 7u; ++i) {
        const uint16_t st = up ? i : (uint16_t)(7u - i);
        const uint16_t val = (uint16_t)(((uint32_t)st << 8) | ((uint32_t)st << 11));
        (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON1, 0x3F00u, val);
        mtk_audin_delay(hw, 100u);
    }
}

static inline bool
mtk_audin_pmic_apply_dl_volume(MtkAudInHw *hw, uint32_t vol_0_100)
{
    const uint32_t clamped = (vol_0_100 > 100u) ? 100u : vol_0_100;
    const uint16_t pga = mtk_audin_volume_to_dl_pga(clamped);
    hw->dl_volume_0_100 = clamped;
    hw->dl_pga_reg = pga;
    if (!hw->dl_running) {
        return true;
    }
    if (hw->dl_route == (uint32_t)MTK_AUDIN_OUT_HEADPHONE) {
        const uint16_t st = (uint16_t)(((uint32_t)pga << 7) | pga);
        return mtk_audin_pmic_rmw16(hw, MT6358_REG_ZCD_CON2, MT6358_DL_GAIN_STEREO_MASK, st);
    }
    if (hw->dl_route == (uint32_t)MTK_AUDIN_OUT_EARPIECE) {
        return mtk_audin_pmic_w16(hw, MT6358_REG_ZCD_CON3, pga);
    }
    return true;
}

static inline bool
mtk_audin_pmic_rcv_on(MtkAudInHw *hw)
{
    bool ok = mtk_audin_pmic_ncp_on(hw);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON6, 0x0010u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON12, 0x0055u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON11, 0x4900u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON12, 0x0055u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON6, 0x0090u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON9, 0x0000u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON10, 0x0000u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON6, 0x0092u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON6, 0x0093u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_ZCD_CON3, hw->dl_pga_reg);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON13, 0x0001u, 0x0001u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x0009u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON9, 0x0001u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON6, 0x009Bu);
    return ok;
}

static inline void
mtk_audin_pmic_rcv_off(MtkAudInHw *hw)
{
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON6, 0x000Cu, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x000Fu, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON13, 0x0001u, 0x0000u);
    (void)mtk_audin_pmic_w16(hw, MT6358_REG_ZCD_CON3, MT6358_DL_GAIN_N40DB);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON6, 0x0003u, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON9, 0xFF00u, 0x0200u);
    mtk_audin_pmic_ncp_off(hw);
}

static inline bool
mtk_audin_pmic_hp_on(MtkAudInHw *hw)
{
    mtk_audin_pmic_hp_pull_down(hw, true);
    bool ok = mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON4,
                                   (uint16_t)(1u << 6), (uint16_t)(1u << 6));
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_ZCD_CON2, MT6358_DL_GAIN_N40DB_STEREO);
    ok &= mtk_audin_pmic_ncp_on(hw);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x3000u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON12, 0x0055u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON11, 0x4900u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON2, 0x4033u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON1, 0x000Cu);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON1, 0x003Cu);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON9, 0x0C00u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x30C0u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x30F0u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON1, 0x00FCu);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON9, 0x0E00u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON9, 0x0200u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON10, 0x0000u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON1, 0x00FFu);
    mtk_audin_pmic_hp_stage_ramp(hw, true);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON1, 0x3FCFu);
    const uint16_t gain_st = (uint16_t)(((uint32_t)hw->dl_pga_reg << 7) | hw->dl_pga_reg);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_ZCD_CON2, MT6358_DL_GAIN_STEREO_MASK, gain_st);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON1, 0x3FC3u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON1, 0x3F03u);
    mtk_audin_delay(hw, 110u);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON13, 0x0001u, 0x0001u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x30FFu);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON9, 0xF201u);
    mtk_audin_delay(hw, 110u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x32FFu);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x3AFFu);
    mtk_audin_pmic_hp_pull_down(hw, false);
    return ok;
}

static inline void
mtk_audin_pmic_hp_off(MtkAudInHw *hw)
{
    mtk_audin_pmic_hp_pull_down(hw, true);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x0F00u, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON9, 0x0001u, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x000Fu, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON13, 0x0001u, 0x0000u);
    (void)mtk_audin_pmic_w16(hw, MT6358_REG_ZCD_CON2, MT6358_DL_GAIN_N40DB_STEREO);
    mtk_audin_pmic_hp_stage_ramp(hw, false);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON1, 0x00FFu, 0x0000u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON0, 0x00F0u, 0x0000u);
    (void)mtk_audin_pmic_w16(hw, MT6358_REG_AUDDEC_ANA_CON9, 0x0000u);
    mtk_audin_pmic_ncp_off(hw);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON2, (uint16_t)(1u << 14), 0u);
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AUDDEC_ANA_CON4, (uint16_t)(1u << 6), 0u);
    mtk_audin_pmic_hp_pull_down(hw, false);
}

static inline int
mtk_audin_start_playback(MtkAudInHw *hw, uint32_t route, uint64_t dma_phys, uint32_t dma_bytes)
{
    if (!hw || !hw->initialized || !hw->codec_ready ||
        (route != (uint32_t)MTK_AUDIN_OUT_EARPIECE &&
         route != (uint32_t)MTK_AUDIN_OUT_HEADPHONE)) {
        return MTK_AUDIN_ERR_INVAL;
    }
    if (dma_phys == 0u || dma_bytes < 64u || (dma_bytes & 15u) != 0u ||
        (dma_phys + (uint64_t)dma_bytes - 1u) > MTK_AUDIN_DMA_PHYS_MASK) {
        return MTK_AUDIN_ERR_INVAL;
    }

    const uint64_t end_phys = dma_phys + (uint64_t)dma_bytes - 1u;
    hw->dl_dma_phys = dma_phys;
    hw->dl_dma_bytes = dma_bytes;
    hw->dl_route = route;

    /* 1. AP MTKAIF MOSI GPIOs (GPIO169..172 -> func 1) + AFE DAC clocks */
    mtk_audin_ap_gpio_mosi(hw, true);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_AUDIO_TOP_CON0,
                    MTK_AFE_IN_TOP0_PDN_AFE | MTK_AFE_IN_TOP0_PDN_DAC |
                    MTK_AFE_IN_TOP0_PDN_PREDIS,
                    MTK_AFE_IN_TOP0_AHB_IDLE_EXT);

    /* 2. AFE ADDA DL (48 kHz, UP_SAMPLING_RATE_X8, 2nd-order SDM, normal gain -0.3 dB) */
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_PREDIS_CON0, 0u);
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_PREDIS_CON1, 0u);
    const uint32_t dl_src0 = (MTK_ADDA_DL_RATE_48K << 28) |
                             (MTK_ADDA_DL_OUT_UP8X << 24) |
                             MTK_ADDA_DL_MUTE_CH1_OFF |
                             MTK_ADDA_DL_MUTE_CH2_OFF |
                             MTK_ADDA_DL_GAIN_ON |
                             MTK_ADDA_DL_SRC_ON;
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_DL_SRC2_CON0, dl_src0);
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_DL_SRC2_CON1,
                  MTK_ADDA_DL_GAIN_NORMAL << 16);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_DL_SDM_DCCOMP,
                    UINT32_C(0x3F) | MTK_ADDA_SDM_USE_3RD, MTK_ADDA_SDM_LEVEL_NORMAL);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_DL_SDM_DITHER,
                    0u, MTK_ADDA_SDM_DITHER_64TAP);
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_DL_SDM_AUTORST,
                  MTK_ADDA_SDM_AUTORST_TH | MTK_ADDA_SDM_USE_NEW_2ND | MTK_ADDA_SDM_AUTORST_ON);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_UL_DL_CON0, 0u, MTK_ADDA_AFE_ON);

    /* 3. AFE Crossbar: DL2_CH1/2 -> ADDA_DL_CH1/2 (AFE_CONN3 b7, AFE_CONN4 b8) */
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN3, 0u, MTK_AFE_IN_CONN3_DL2_CH1);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN4, 0u, MTK_AFE_IN_CONN4_DL2_CH2);

    /* 4. DL2 34-bit DMA ring + 48 kHz 2-ch S32_LE MSB */
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_DL2_BASE, (uint32_t)(dma_phys & UINT32_C(0xFFFFFFFF)));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_DL2_BASE_MSB, (uint32_t)(dma_phys >> 32));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_DL2_END, (uint32_t)(end_phys & UINT32_C(0xFFFFFFFF)));
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_DL2_END_MSB, (uint32_t)(end_phys >> 32));

    const uint32_t dl2_clr = MTK_AFE_MEMIF_MODE_MASK | MTK_AFE_MEMIF_MINLEN_MASK |
                             MTK_AFE_MEMIF_PBUF_MASK | MTK_AFE_MEMIF_MONO_BIT |
                             MTK_AFE_MEMIF_HALIGN_BIT | MTK_AFE_MEMIF_HD_MODE_MASK;
    const uint32_t dl2_set = (MTK_AFE_IN_RATE_48K << MTK_AFE_MEMIF_MODE_SHIFT) |
                             MTK_AFE_MEMIF_HALIGN_BIT | MTK_AFE_MEMIF_HD_24_IN_32;
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_DL2_CON0, dl2_clr, dl2_set);

    /* 5. Enable AFE master + atomic DL2 agent bit 5 */
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_DAC_CON0, 0u, MTK_AFE_IN_DAC_CON0_AFE_ON);
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_AGENT_ON_SET, MTK_AFE_IN_AGENT_DL2_BIT);

    /* 6. PMIC MT6358 DL clocks, scrambler, MOSI GPIOs & Receiver or Headphone analog stage */
    bool ok = true;
    ok &= mtk_audin_pmic_common_clk_on(hw, true, false);
    ok &= mtk_audin_pmic_gpio_mosi(hw, true);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AFUNC_AUD_CON2, 0x0006u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AFUNC_AUD_CON0, 0xCBA1u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AFUNC_AUD_CON2, 0x0003u);
    ok &= mtk_audin_pmic_w16(hw, MT6358_REG_AFUNC_AUD_CON2, 0x000Bu);
    ok &= mtk_audin_pmic_rmw16(hw, MT6358_REG_AFE_DL_SRC2_CON0L, 0x0001u, 0x0001u);

    if (route == (uint32_t)MTK_AUDIN_OUT_HEADPHONE) {
        ok &= mtk_audin_pmic_hp_on(hw);
    } else {
        ok &= mtk_audin_pmic_rcv_on(hw);
    }
    if (!ok) {
        mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_AGENT_ON_CLR, MTK_AFE_IN_AGENT_DL2_BIT);
        return MTK_AUDIN_ERR_PMIC_IO;
    }

    hw->dl_running = true;
    hw->dl_starts++;
    return MTK_AUDIN_OK;
}

static inline void
mtk_audin_stop_playback(MtkAudInHw *hw)
{
    if (!hw || !mtk_audin_ops_valid(hw) || !hw->dl_running) {
        return;
    }
    /* 1. Analog mute/shutdown FIRST to prevent pops */
    if (hw->dl_route == (uint32_t)MTK_AUDIN_OUT_HEADPHONE) {
        mtk_audin_pmic_hp_off(hw);
    } else if (hw->dl_route == (uint32_t)MTK_AUDIN_OUT_EARPIECE) {
        mtk_audin_pmic_rcv_off(hw);
    }
    (void)mtk_audin_pmic_rmw16(hw, MT6358_REG_AFE_DL_SRC2_CON0L, 0x0001u, 0x0000u);
    (void)mtk_audin_pmic_w16(hw, MT6358_REG_AFUNC_AUD_CON2, 0x0000u);
    (void)mtk_audin_pmic_w16(hw, MT6358_REG_AFUNC_AUD_CON0, 0xCBA0u);
    (void)mtk_audin_pmic_gpio_mosi(hw, false);

    /* 2. Atomic stop DL2 agent + ADDA DL + crossbar */
    mtk_audin_w32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_AGENT_ON_CLR, MTK_AFE_IN_AGENT_DL2_BIT);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN3, MTK_AFE_IN_CONN3_DL2_CH1, 0u);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_IN_CONN4, MTK_AFE_IN_CONN4_DL2_CH2, 0u);
    mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_DL_SRC2_CON0, MTK_ADDA_DL_SRC_ON, 0u);
    mtk_audin_delay(hw, 130u);
    mtk_audin_ap_gpio_mosi(hw, false);

    if (!hw->ul_running) {
        mtk_audin_rmw32(hw, MTK_AUDIN_REG_AFE, MTK_AFE_ADDA_UL_DL_CON0, MTK_ADDA_AFE_ON, 0u);
    }

    hw->dl_running = false;
    mtk_audin_pmic_common_clk_maybe_off(hw);
}

/* =========================================================================
 * 13. Hardware DMA Cursor Reads (34-bit VUL12_CUR & DL2_CUR)
 * ========================================================================= */
static inline bool
mtk_audin_read_cursor_frame(const MtkAudInHw *hw, bool is_ul, uint32_t *out_frame)
{
    if (!hw || !out_frame) {
        return false;
    }
    const bool running = is_ul ? hw->ul_running : hw->dl_running;
    const uint64_t base = is_ul ? hw->ul_dma_phys : hw->dl_dma_phys;
    const uint32_t bytes = is_ul ? hw->ul_dma_bytes : hw->dl_dma_bytes;
    if (!running || bytes < 8u) {
        return false;
    }
    const uint32_t reg_lo = is_ul ? MTK_AFE_VUL12_CUR : MTK_AFE_DL2_CUR;
    const uint32_t reg_hi = is_ul ? MTK_AFE_VUL12_CUR_MSB : MTK_AFE_DL2_CUR_MSB;
    const uint32_t lo = mtk_audin_r32(hw, MTK_AUDIN_REG_AFE, reg_lo);
    const uint32_t hi = mtk_audin_r32(hw, MTK_AUDIN_REG_AFE, reg_hi);
    if (lo == UINT32_C(0xFFFFFFFF) || hi == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    const uint64_t cur = ((uint64_t)(hi & UINT32_C(0x3)) << 32) | (uint64_t)lo;
    if (cur < base || cur >= base + (uint64_t)bytes) {
        return false;
    }
    *out_frame = (uint32_t)((cur - base) >> 3); /* 8 bytes per stereo S32_LE frame */
    return true;
}

/* =========================================================================
 * 14. Pure-Integer PCM Conversion (0 FP) & ZeroTimeStamp Clock Math (0 __udivti3)
 * ========================================================================= */

/* Linear-in-dB Q15 gain table: vol [0..100] -> -36 dB..0 dB (vol==0 -> mute) */
static const uint16_t kMtkAudInGainQ15[101] = {
        0u,   542u,   565u,   589u,   614u,   640u,   667u,   695u,   725u,   756u,
      788u,   821u,   856u,   892u,   930u,   970u,  1011u,  1054u,  1098u,  1145u,
     1193u,  1244u,  1297u,  1352u,  1409u,  1469u,  1531u,  1596u,  1664u,  1734u,
     1808u,  1885u,  1965u,  2048u,  2135u,  2225u,  2320u,  2418u,  2521u,  2628u,
     2739u,  2855u,  2976u,  3103u,  3234u,  3372u,  3515u,  3664u,  3819u,  3981u,
     4150u,  4326u,  4509u,  4701u,  4900u,  5108u,  5325u,  5550u,  5786u,  6031u,
     6287u,  6554u,  6832u,  7121u,  7423u,  7738u,  8066u,  8408u,  8765u,  9136u,
     9524u,  9928u, 10349u, 10788u, 11245u, 11722u, 12219u, 12737u, 13278u, 13841u,
    14428u, 15040u, 15678u, 16343u, 17036u, 17758u, 18511u, 19296u, 20115u, 20968u,
    21857u, 22784u, 23750u, 24757u, 25807u, 26901u, 28042u, 29231u, 30471u, 31763u,
    32768u
};

static inline uint16_t
mtk_audin_volume_q15(uint32_t vol_0_100)
{
    return kMtkAudInGainQ15[(vol_0_100 > 100u) ? 100u : vol_0_100];
}

/* Convert captured AFE VUL12 S32_LE MSB frames -> CoreAudio S16_LE frames */
static inline void
mtk_audin_s32msb_to_s16(const int32_t *src_s32, int16_t *dst_s16, uint32_t frames)
{
    const uint32_t samples = frames * MTK_AUDIN_CHANNELS;
    for (uint32_t i = 0u; i < samples; ++i) {
        dst_s16[i] = (int16_t)(src_s32[i] >> 16);
    }
}

/* Convert CoreAudio S16_LE frames -> AFE DL2 S32_LE MSB frames with Q15 volume */
static inline void
mtk_audin_s16_to_s32msb_vol(const int16_t *src_s16, int32_t *dst_s32,
                            uint32_t frames, uint32_t vol_0_100)
{
    const int64_t g = (int64_t)mtk_audin_volume_q15(vol_0_100);
    const uint32_t samples = frames * MTK_AUDIN_CHANNELS;
    for (uint32_t i = 0u; i < samples; ++i) {
        const int64_t scaled = ((int64_t)src_s16[i] * g) << 1; /* Q15 * S16 -> S32 MSB */
        int32_t out;
        if (scaled > INT32_MAX) {
            out = INT32_MAX;
        } else if (scaled < INT32_MIN) {
            out = INT32_MIN;
        } else {
            out = (int32_t)scaled;
        }
        dst_s32[i] = out;
    }
}

/* Exact 64x64 / 64 floor muldiv without 128-bit division (__udivti3) */
static inline uint64_t
mtk_audin_muldiv64_floor(uint64_t a, uint64_t b, uint64_t den)
{
    if (den == 0u || a == 0u || b == 0u) {
        return 0u;
    }
    const uint64_t q = a / den;
    const uint64_t r = a % den;
    if (r <= (UINT64_MAX / b)) {
        return q * b + ((r * b) / den);
    }
    /* Compute exact 128-bit product p = r * b = (hi << 64) | lo via 32-bit limbs */
    const uint64_t r0 = r & UINT32_C(0xFFFFFFFF);
    const uint64_t r1 = r >> 32;
    const uint64_t b0 = b & UINT32_C(0xFFFFFFFF);
    const uint64_t b1 = b >> 32;
    const uint64_t p00 = r0 * b0;
    const uint64_t p01 = r0 * b1;
    const uint64_t p10 = r1 * b0;
    const uint64_t p11 = r1 * b1;
    const uint64_t mid = (p00 >> 32) + (p01 & UINT32_C(0xFFFFFFFF)) + (p10 & UINT32_C(0xFFFFFFFF));
    const uint64_t lo = (p00 & UINT32_C(0xFFFFFFFF)) | (mid << 32);
    const uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);

    /* Divide (hi:lo) by den using binary long division (r < den => hi < den) */
    uint64_t rem = hi;
    uint64_t quo = 0u;
    for (int bit = 63; bit >= 0; --bit) {
        const uint64_t carry = rem >> 63;
        rem = (rem << 1) | ((lo >> (unsigned)bit) & UINT64_C(1));
        if (carry != 0u || rem >= den) {
            rem -= den;
            quo |= (UINT64_C(1) << (unsigned)bit);
        }
    }
    return q * b + quo;
}

typedef struct MtkAudInTimebase {
    uint32_t rate_hz;
    uint32_t tb_numer;
    uint32_t tb_denom;
    uint64_t ticks_per_sec;
} MtkAudInTimebase;

typedef struct MtkAudInRingState {
    uint32_t last_hw_slot;
    uint32_t sw_slot;
    uint64_t total_hw_frames;
    uint64_t last_zts_wrap;
    uint64_t start_host_ticks;
    uint32_t wrap_count;
    bool cursor_seeded;
} MtkAudInRingState;

typedef struct MtkAudInDirtyRanges {
    uint32_t count;
    uint32_t off[2];
    uint32_t len[2];
} MtkAudInDirtyRanges;

static inline bool
mtk_audin_timebase_init(uint32_t rate_hz, uint32_t tb_numer, uint32_t tb_denom,
                        MtkAudInTimebase *out)
{
    if (!out || rate_hz == 0u || tb_numer == 0u || tb_denom == 0u) {
        return false;
    }
    out->rate_hz = rate_hz;
    out->tb_numer = tb_numer;
    out->tb_denom = tb_denom;
    out->ticks_per_sec = (UINT64_C(1000000000) * (uint64_t)tb_denom) / (uint64_t)tb_numer;
    return out->ticks_per_sec > 0u;
}

static inline void
mtk_audin_ring_reset(MtkAudInRingState *st, uint64_t now_ticks, bool have_cursor, uint32_t slot)
{
    memset(st, 0, sizeof(*st));
    st->start_host_ticks = now_ticks;
    st->cursor_seeded = have_cursor;
    st->last_hw_slot = have_cursor ? slot : 0u;
    st->sw_slot = st->last_hw_slot;
}

static inline uint32_t
mtk_audin_advance_cursor(MtkAudInRingState *st, uint32_t hw_slot, uint32_t ring_frames)
{
    if (!st || ring_frames == 0u) {
        return 0u;
    }
    hw_slot %= ring_frames;
    if (!st->cursor_seeded) {
        st->cursor_seeded = true;
        st->last_hw_slot = hw_slot;
        st->sw_slot = hw_slot;
        return 0u;
    }
    const uint32_t delta = (hw_slot >= st->last_hw_slot)
        ? (hw_slot - st->last_hw_slot)
        : (ring_frames - st->last_hw_slot + hw_slot);
    st->last_hw_slot = hw_slot;
    st->total_hw_frames += (uint64_t)delta;
    return delta;
}

/* Compute DMA byte ranges that hardware wrote since sw_slot (call BEFORE cache invalidate) */
static inline uint32_t
mtk_audin_capture_prepare(const MtkAudInRingState *st, uint32_t ring_frames,
                          MtkAudInDirtyRanges *inv_ranges)
{
    if (inv_ranges != NULL) {
        inv_ranges->count = 0u;
    }
    if (!st || ring_frames == 0u || !st->cursor_seeded) {
        return 0u;
    }
    const uint32_t avail = (st->last_hw_slot >= st->sw_slot)
        ? (st->last_hw_slot - st->sw_slot)
        : (ring_frames - st->sw_slot + st->last_hw_slot);
    if (avail == 0u) {
        return 0u;
    }
    const uint32_t first = ((st->sw_slot + avail) <= ring_frames)
        ? avail : (ring_frames - st->sw_slot);
    const uint32_t second = avail - first;
    if (inv_ranges != NULL) {
        inv_ranges->off[0] = st->sw_slot * MTK_AUDIN_CHANNELS * 4u;
        inv_ranges->len[0] = first * MTK_AUDIN_CHANNELS * 4u;
        inv_ranges->count = 1u;
        if (second > 0u) {
            inv_ranges->off[1] = 0u;
            inv_ranges->len[1] = second * MTK_AUDIN_CHANNELS * 4u;
            inv_ranges->count = 2u;
        }
    }
    return avail;
}

/* Capture step: drain newly captured DMA frames [sw_slot .. last_hw_slot) into CoreAudio S16 ring */
static inline uint32_t
mtk_audin_capture_step(MtkAudInRingState *st, const int32_t *dma_s32, int16_t *ca_s16,
                       uint32_t ring_frames, MtkAudInDirtyRanges *inv_ranges)
{
    const uint32_t avail = mtk_audin_capture_prepare(st, ring_frames, inv_ranges);
    if (avail == 0u || !dma_s32 || !ca_s16) {
        return 0u;
    }

    const uint32_t first = ((st->sw_slot + avail) <= ring_frames)
        ? avail : (ring_frames - st->sw_slot);
    const uint32_t second = avail - first;

    mtk_audin_s32msb_to_s16(dma_s32 + (size_t)st->sw_slot * MTK_AUDIN_CHANNELS,
                            ca_s16 + (size_t)st->sw_slot * MTK_AUDIN_CHANNELS, first);
    if (second > 0u) {
        mtk_audin_s32msb_to_s16(dma_s32, ca_s16, second);
    }

    st->sw_slot = (st->sw_slot + avail) % ring_frames;
    return avail;
}

/* Playback step: copy feed-ahead frames from CoreAudio S16 ring -> DL2 DMA S32 ring */
static inline uint32_t
mtk_audin_playback_step(MtkAudInRingState *st, const int16_t *ca_s16, int32_t *dma_s32,
                        uint32_t ring_frames, uint32_t feed_ahead, uint32_t vol_0_100,
                        MtkAudInDirtyRanges *dirty_ranges)
{
    if (dirty_ranges != NULL) {
        dirty_ranges->count = 0u;
    }
    if (!st || !ca_s16 || !dma_s32 || ring_frames == 0u || feed_ahead >= ring_frames) {
        return 0u;
    }
    const uint32_t target = (st->last_hw_slot + feed_ahead) % ring_frames;
    const uint32_t todo = (target >= st->sw_slot)
        ? (target - st->sw_slot)
        : (ring_frames - st->sw_slot + target);
    if (todo == 0u || todo > (ring_frames / 2u)) {
        /* Resync cleanly on underrun/startup */
        st->sw_slot = st->last_hw_slot;
        return 0u;
    }

    const uint32_t first = ((st->sw_slot + todo) <= ring_frames)
        ? todo : (ring_frames - st->sw_slot);
    const uint32_t second = todo - first;

    mtk_audin_s16_to_s32msb_vol(ca_s16 + (size_t)st->sw_slot * MTK_AUDIN_CHANNELS,
                                dma_s32 + (size_t)st->sw_slot * MTK_AUDIN_CHANNELS,
                                first, vol_0_100);
    if (second > 0u) {
        mtk_audin_s16_to_s32msb_vol(ca_s16, dma_s32, second, vol_0_100);
    }

    if (dirty_ranges != NULL) {
        dirty_ranges->off[0] = st->sw_slot * MTK_AUDIN_CHANNELS * 4u;
        dirty_ranges->len[0] = first * MTK_AUDIN_CHANNELS * 4u;
        dirty_ranges->count = 1u;
        if (second > 0u) {
            dirty_ranges->off[1] = 0u;
            dirty_ranges->len[1] = second * MTK_AUDIN_CHANNELS * 4u;
            dirty_ranges->count = 2u;
        }
    }

    st->sw_slot = (st->sw_slot + todo) % ring_frames;
    return todo;
}

/* Compute ZeroTimeStamp on DMA ring wrap boundaries (locked to real AFE cursor) */
static inline bool
mtk_audin_zts_update(MtkAudInRingState *st, const MtkAudInTimebase *tb,
                     uint64_t now_ticks, uint32_t ring_frames,
                     uint64_t *out_sample_time, uint64_t *out_host_time)
{
    if (!st || !tb || ring_frames == 0u || !out_sample_time || !out_host_time) {
        return false;
    }
    const uint64_t wraps = st->total_hw_frames / (uint64_t)ring_frames;
    if (wraps <= st->last_zts_wrap) {
        return false;
    }
    const uint64_t boundary_frames = wraps * (uint64_t)ring_frames;
    const uint64_t overshoot_frames = st->total_hw_frames - boundary_frames;
    const uint64_t overshoot_ticks = mtk_audin_muldiv64_floor(
        overshoot_frames, tb->ticks_per_sec, (uint64_t)tb->rate_hz);
    st->last_zts_wrap = wraps;
    st->wrap_count++;
    *out_sample_time = boundary_frames;
    *out_host_time = (now_ticks >= overshoot_ticks) ? (now_ticks - overshoot_ticks) : now_ticks;
    return true;
}

#ifdef __cplusplus
}
#endif
