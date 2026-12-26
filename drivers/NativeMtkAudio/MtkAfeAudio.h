// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure-C11 / C++20 hardware control, register tables, PCM conversion, and
// ZeroTimeStamp clock math for Coolpad CPDAY11 (MediaTek MT6789) Audio:
//   AFE DL1 (48 kHz stereo S32_LE) -> I2S3 (BCLK=3.072 MHz, MCLK=6.144 MHz)
//   -> Awinic AW88394 Smart PA @ I2C3 0x34 (DSP-bypass 47-reg mode).
//
// Zero XNU headers, zero floating-point, zero 128-bit division (__udivti3).
// Every register offset, bitfield, clock divider, pinmux tuple, and AW88394
// register value is verified directly against nura/mtk_g99-mainline and
// nura/pmaports/device/testing/device-coolpad-cpday11/aw88395_acf.bin.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 1. MT6789 Audio Physical MMIO Windows
// ============================================================================
enum {
    MTK_AUDIO_REG_TOPCKGEN = 0,
    MTK_AUDIO_REG_INFRA_AO = 1,
    MTK_AUDIO_REG_PIO      = 2,
    MTK_AUDIO_REG_SPM      = 3,
    MTK_AUDIO_REG_APMIXED  = 4,
    MTK_AUDIO_REG_APDMA    = 5,
    MTK_AUDIO_REG_I2C3     = 6,
    MTK_AUDIO_REG_IMP_IIC  = 7,
    MTK_AUDIO_REG_AFE      = 8,
    MTK_AUDIO_REG_IOCFG_BM = 9,
    MTK_AUDIO_REG_IOCFG_LM = 10,
    MTK_AUDIO_REG_COUNT    = 11
};

#define MTK_AUDIO_TOPCKGEN_PHYS   UINT64_C(0x10000000)
#define MTK_AUDIO_TOPCKGEN_SIZE   UINT64_C(0x00001000)
#define MTK_AUDIO_INFRA_AO_PHYS   UINT64_C(0x10001000)
#define MTK_AUDIO_INFRA_AO_SIZE   UINT64_C(0x00001000)
#define MTK_AUDIO_PIO_PHYS        UINT64_C(0x10005000)
#define MTK_AUDIO_PIO_SIZE        UINT64_C(0x00001000)
#define MTK_AUDIO_SPM_PHYS        UINT64_C(0x10006000)
#define MTK_AUDIO_SPM_SIZE        UINT64_C(0x00001000)
#define MTK_AUDIO_APMIXED_PHYS    UINT64_C(0x1000C000)
#define MTK_AUDIO_APMIXED_SIZE    UINT64_C(0x00001000)
#define MTK_AUDIO_APDMA_PHYS      UINT64_C(0x10217000)
#define MTK_AUDIO_APDMA_SIZE      UINT64_C(0x00001000)
#define MTK_AUDIO_APDMA_I2C3_OFF  UINT32_C(0x00000280)
#define MTK_AUDIO_I2C3_PHYS       UINT64_C(0x11015000)
#define MTK_AUDIO_I2C3_SIZE       UINT64_C(0x00001000)
#define MTK_AUDIO_IMP_IIC_C_PHYS  UINT64_C(0x1101B000)
#define MTK_AUDIO_IMP_IIC_C_SIZE  UINT64_C(0x00001000)
// MT6789 AFE spans 0x2000 bytes because AFE_AGENT_ON lives at +0x1B00.
#define MTK_AUDIO_AFE_PHYS        UINT64_C(0x11210000)
#define MTK_AUDIO_AFE_SIZE        UINT64_C(0x00002000)
#define MTK_AUDIO_IOCFG_BM_PHYS   UINT64_C(0x11D10000)
#define MTK_AUDIO_IOCFG_BM_SIZE   UINT64_C(0x00001000)
#define MTK_AUDIO_IOCFG_LM_PHYS   UINT64_C(0x11E20000)
#define MTK_AUDIO_IOCFG_LM_SIZE   UINT64_C(0x00001000)

// ============================================================================
// 2. SPM MT6789_POWER_DOMAIN_AUDIO (KEEP_DEFAULT_OFF) & infracfg_ao Bus Prot
// ============================================================================
#define MTK_SPM_PWR_STATUS        UINT32_C(0x016C)
#define MTK_SPM_PWR_STATUS_2ND    UINT32_C(0x0170)
#define MTK_SPM_AUDIO_PWR_CON     UINT32_C(0x0358)
#define MTK_SPM_AUDIO_STA_MASK    (UINT32_C(1) << 22)

#define MTK_SPM_PWR_RST_B_BIT     (UINT32_C(1) << 0)
#define MTK_SPM_PWR_ISO_BIT       (UINT32_C(1) << 1)
#define MTK_SPM_PWR_ON_BIT        (UINT32_C(1) << 2)
#define MTK_SPM_PWR_ON_2ND_BIT    (UINT32_C(1) << 3)
#define MTK_SPM_PWR_CLK_DIS_BIT   (UINT32_C(1) << 4)
#define MTK_SPM_AUDIO_SRAM_PDN    (UINT32_C(1) << 8)
#define MTK_SPM_AUDIO_SRAM_ACK    (UINT32_C(1) << 12)

// infracfg_ao@10001000 bus protection & clock gates
#define MTK_INFRA_PERI_BUS_DCM_CTRL  UINT32_C(0x0074)
#define MTK_INFRA_PERI_DCM_AUD_BIT   (UINT32_C(1) << 29)
#define MTK_INFRA_CG0_CLR            UINT32_C(0x0084)
#define MTK_INFRA_CG0_I2C_PSEUDO     (UINT32_C(1) << 11)
#define MTK_INFRA_CG0_APDMA_PSEUDO   (UINT32_C(1) << 12)
#define MTK_INFRA_CG1_CLR            UINT32_C(0x008C)
#define MTK_INFRA_CG1_AUDIO          (UINT32_C(1) << 25)
#define MTK_INFRA_CG2_CLR            UINT32_C(0x00A8)
#define MTK_INFRA_CG2_AUDIO_26M      (UINT32_C(1) << 4)
#define MTK_INFRA_CG5_CLR            UINT32_C(0x00D4)
#define MTK_INFRA_CG5_AP_DMA         (UINT32_C(1) << 31)

#define MTK_INFRA_AUDIO_PROT_SET     UINT32_C(0x0714)
#define MTK_INFRA_AUDIO_PROT_CLR     UINT32_C(0x0718)
#define MTK_INFRA_AUDIO_PROT_STA     UINT32_C(0x0724)
#define MTK_INFRA_AUDIO_PROT_MASK    UINT32_C(0x00000010)

// imp_iic_wrap_c@1101B000 active-low I2C3 gate
#define MTK_IMP_IIC_CG_STA           UINT32_C(0x0E00)
#define MTK_IMP_IIC_CG_CLR           UINT32_C(0x0E04)
#define MTK_IMP_IIC_CG_SET           UINT32_C(0x0E08)
#define MTK_IMP_IIC_C_I2C3_BIT       (UINT32_C(1) << 0)

// ============================================================================
// 3. APLL2 (196.608 MHz) & topckgen Audio / I2S3 / I2C Clocks
// ============================================================================
// apmixedsys@1000C000 APLL2 (clk-mt6789-apmixed.c & clk-pll.c):
//   fin=26 MHz, postdiv=8 (val=3 -> VCO=1572.864 MHz), pcwbits=32, ibits=8:
//   PCW = floor((196608000 * 8 * 2^24) / 26000000) = 0x3C7EA932
//   f_out = 26 MHz * 0x3C7EA932 / 2^24 / 8 = 196,608,000.00 Hz
#define MTK_APMIXED_AP_PLL_CON6      UINT32_C(0x000C)
#define MTK_APMIXED_APLL2_TUNER_EN   (UINT32_C(1) << 5)
#define MTK_APMIXED_APLL2_TUNER_CON0 UINT32_C(0x0044)
#define MTK_APMIXED_APLL2_CON0       UINT32_C(0x032C)
#define MTK_APMIXED_APLL2_EN_BIT     (UINT32_C(1) << 0)
#define MTK_APMIXED_APLL2_CON1       UINT32_C(0x0330)
#define MTK_APMIXED_APLL2_PD_SHIFT   24u
#define MTK_APMIXED_APLL2_PD_MASK    (UINT32_C(0x7) << 24)
#define MTK_APMIXED_APLL2_PD_DIV8    (UINT32_C(3) << 24)
#define MTK_APMIXED_APLL2_PCW_CHG    (UINT32_C(1) << 31)
#define MTK_APMIXED_APLL2_CON2       UINT32_C(0x0334)
#define MTK_APMIXED_APLL2_PCW_196M   UINT32_C(0x3C7EA932)
#define MTK_APMIXED_APLL2_TUNER_196M UINT32_C(0x3C7EA933)
#define MTK_APMIXED_APLL2_CON3       UINT32_C(0x033C)
#define MTK_APMIXED_APLL2_PWR_ON     (UINT32_C(1) << 0)
#define MTK_APMIXED_APLL2_ISO_EN     (UINT32_C(1) << 1)

// topckgen@10000000 muxes & audio divider (clk-mt6789-topckgen.c)
#define MTK_TOP_CLK_CFG_UPDATE1      UINT32_C(0x0008)
#define MTK_TOP_UPD1_AUDIO_BIT       (UINT32_C(1) << 0)
#define MTK_TOP_UPD1_AUD_INTBUS_BIT  (UINT32_C(1) << 1)
#define MTK_TOP_UPD1_I2C_BIT         (UINT32_C(1) << 10)
#define MTK_TOP_UPD1_AUD_ENGEN2_BIT  (UINT32_C(1) << 18)
#define MTK_TOP_UPD1_AUD_2_BIT       (UINT32_C(1) << 22)
#define MTK_TOP_UPD1_AUDIO_H_BIT     (UINT32_C(1) << 29)

#define MTK_TOP_CLK_CFG_7            UINT32_C(0x0080)  // AUDIO_SEL [25:24], PDN b31
#define MTK_TOP_CLK_CFG_7_SET        UINT32_C(0x0084)
#define MTK_TOP_CLK_CFG_7_CLR        UINT32_C(0x0088)
#define MTK_TOP_CLK_CFG_8            UINT32_C(0x0090)  // AUD_INTBUS_SEL [1:0], PDN b7
#define MTK_TOP_CLK_CFG_8_SET        UINT32_C(0x0094)
#define MTK_TOP_CLK_CFG_8_CLR        UINT32_C(0x0098)
#define MTK_TOP_CLK_CFG_10           UINT32_C(0x00B0)  // I2C_SEL [9:8], PDN b15
#define MTK_TOP_CLK_CFG_10_SET       UINT32_C(0x00B4)
#define MTK_TOP_CLK_CFG_10_CLR       UINT32_C(0x00B8)
#define MTK_TOP_CLK_CFG_12           UINT32_C(0x00D0)  // AUD_ENGEN2_SEL [9:8], PDN b15
#define MTK_TOP_CLK_CFG_12_SET       UINT32_C(0x00D4)
#define MTK_TOP_CLK_CFG_12_CLR       UINT32_C(0x00D8)
#define MTK_TOP_CLK_CFG_13           UINT32_C(0x00E0)  // AUD_2_SEL [8], PDN b15
#define MTK_TOP_CLK_CFG_13_SET       UINT32_C(0x00E4)
#define MTK_TOP_CLK_CFG_13_CLR       UINT32_C(0x00E8)
#define MTK_TOP_CLK_CFG_15           UINT32_C(0x0100)  // AUDIO_H_SEL [1:0], PDN b7
#define MTK_TOP_CLK_CFG_15_SET       UINT32_C(0x0104)
#define MTK_TOP_CLK_CFG_15_CLR       UINT32_C(0x0108)

// APLL_I2S3_MCK_SEL (0x320 b19 = 1 -> aud_2_sel), APLL12_CK_DIV3 (0x320 b3 PDN, 0x328[31:24]=31 -> /32 = 6.144 MHz)
#define MTK_TOP_CLK_AUDDIV_0         UINT32_C(0x0320)
#define MTK_TOP_AUDDIV0_DIV3_PDN     (UINT32_C(1) << 3)
#define MTK_TOP_AUDDIV0_I2S3_MCK_SEL (UINT32_C(1) << 19)
#define MTK_TOP_CLK_AUDDIV_2         UINT32_C(0x0328)
#define MTK_TOP_AUDDIV2_DIV3_SHIFT   24u
#define MTK_TOP_AUDDIV2_DIV3_MASK    (UINT32_C(0xFF) << 24)
#define MTK_TOP_AUDDIV2_DIV3_VAL_6M  (UINT32_C(31) << 24)

// ============================================================================
// 4. Pinmux (pio@10005000, iocfg_bm@11D10000, iocfg_lm@11E20000)
// ============================================================================
#define MTK_PIO_DIR1                 UINT32_C(0x0010)  // GPIO32..63 (GPIO35 = b3)
#define MTK_PIO_DIR1_SET             UINT32_C(0x0014)
#define MTK_PIO_DOUT1                UINT32_C(0x0110)
#define MTK_PIO_DOUT1_SET            UINT32_C(0x0114)
#define MTK_PIO_DOUT1_CLR            UINT32_C(0x0118)
#define MTK_PIO_DIN0                 UINT32_C(0x0200)
#define MTK_PIO_MODE4                UINT32_C(0x0340)  // GPIO32..39 (GPIO35 = [15:12])
#define MTK_PIO_MODE4_SET            UINT32_C(0x0344)
#define MTK_PIO_MODE4_CLR            UINT32_C(0x0348)
#define MTK_PIO_MODE6                UINT32_C(0x0360)  // GPIO48..55 (50=[11:8], 51=[15:12], 52=[19:16])
#define MTK_PIO_MODE6_SET            UINT32_C(0x0364)
#define MTK_PIO_MODE6_CLR            UINT32_C(0x0368)
#define MTK_PIO_MODE17               UINT32_C(0x0410)  // GPIO136..143 (136=[3:0], 137=[7:4])
#define MTK_PIO_MODE17_SET           UINT32_C(0x0414)
#define MTK_PIO_MODE17_CLR           UINT32_C(0x0418)

#define MTK_GPIO35_BIT               (UINT32_C(1) << 3)
#define MTK_GPIO35_MODE_MASK         UINT32_C(0x0000F000)
#define MTK_GPIO50_52_MODE_MASK      UINT32_C(0x000FFF00)
#define MTK_GPIO50_52_MODE_I2S3      UINT32_C(0x00022200)  // func 2 on GPIO50/51/52
#define MTK_GPIO136_137_MODE_MASK    UINT32_C(0x000000FF)
#define MTK_GPIO136_137_MODE_I2C3    UINT32_C(0x00000011)  // func 1 on GPIO136/137

// iocfg_bm@11D10000 (GPIO50=b1, GPIO51=b0, GPIO52=b2)
#define MTK_IOCFG_BM_PD              UINT32_C(0x0030)
#define MTK_IOCFG_BM_PU              UINT32_C(0x0040)
#define MTK_IOCFG_BM_I2S3_MASK       UINT32_C(0x00000007)

// iocfg_lm@11E20000 (GPIO136 SCL3, GPIO137 SDA3)
#define MTK_IOCFG_LM_IES136          UINT32_C(0x00D0)  // b30
#define MTK_IOCFG_LM_IES137          UINT32_C(0x00E0)  // b4
#define MTK_IOCFG_LM_PD              UINT32_C(0x0100)  // b18 (136), b24 (137)
#define MTK_IOCFG_LM_PU              UINT32_C(0x0140)  // b18 (136), b24 (137)
#define MTK_IOCFG_LM_SMT136          UINT32_C(0x01E0)  // b28
#define MTK_IOCFG_LM_SMT137          UINT32_C(0x01F0)  // b1

// ============================================================================
// 5. I2C3 (mt_i2c_regs_v3 @ 0x11015000) & APDMA Handshake Reset (+0x280)
// ============================================================================
#define MTK_I2C_REG_DATA_PORT        UINT32_C(0x0000)
#define MTK_I2C_REG_INTR_MASK        UINT32_C(0x0008)
#define MTK_I2C_REG_INTR_STAT        UINT32_C(0x000C)
#define MTK_I2C_REG_CONTROL          UINT32_C(0x0010)
#define MTK_I2C_REG_TRANSFER_LEN     UINT32_C(0x0014)
#define MTK_I2C_REG_TRANSAC_LEN      UINT32_C(0x0018)
#define MTK_I2C_REG_DELAY_LEN        UINT32_C(0x001C)
#define MTK_I2C_REG_TIMING           UINT32_C(0x0020)
#define MTK_I2C_REG_START            UINT32_C(0x0024)
#define MTK_I2C_REG_EXT_CONF         UINT32_C(0x0028)
#define MTK_I2C_REG_LTIMING          UINT32_C(0x002C)
#define MTK_I2C_REG_HS               UINT32_C(0x0030)
#define MTK_I2C_REG_IO_CONFIG        UINT32_C(0x0034)
#define MTK_I2C_REG_FIFO_ADDR_CLR    UINT32_C(0x0038)
#define MTK_I2C_REG_SDA_TIMING       UINT32_C(0x003C)
#define MTK_I2C_REG_TRANSFER_LEN_AUX UINT32_C(0x0044)
#define MTK_I2C_REG_CLOCK_DIV        UINT32_C(0x0048)
#define MTK_I2C_REG_SOFT_RESET       UINT32_C(0x0050)
#define MTK_I2C_REG_SCL_MIS_COMP     UINT32_C(0x0090)
#define MTK_I2C_REG_SLAVE_ADDR       UINT32_C(0x0094)

#define MTK_I2C_INTR_TRANSAC_COMP    (UINT16_C(1) << 0)
#define MTK_I2C_INTR_ACKERR          (UINT16_C(1) << 1)
#define MTK_I2C_INTR_HS_NACKERR      (UINT16_C(1) << 2)
#define MTK_I2C_INTR_ARB_LOST        (UINT16_C(1) << 3)
#define MTK_I2C_INTR_RS_TRANSFER     (UINT16_C(1) << 4)
#define MTK_I2C_INTR_ALL             UINT16_C(0x001F)

#define MTK_I2C_CTRL_RS              (UINT16_C(1) << 1)
#define MTK_I2C_CTRL_CLK_EXT_EN      (UINT16_C(1) << 3)
#define MTK_I2C_CTRL_DIR_CHANGE      (UINT16_C(1) << 4)
#define MTK_I2C_CTRL_ACKERR_DET_EN   (UINT16_C(1) << 5)

#define MTK_I2C_START_TRANSAC        UINT16_C(0x0001)
#define MTK_I2C_START_RS_MUL_TRIG    (UINT16_C(1) << 14)
#define MTK_I2C_IO_OPEN_DRAIN        UINT16_C(0x0003)
#define MTK_I2C_SOFT_RST             UINT16_C(0x0001)
#define MTK_I2C_HANDSHAKE_RST        UINT16_C(0x0020)

#define MTK_APDMA_REG_RST            UINT32_C(0x000C)
#define MTK_APDMA_WARM_RST           UINT32_C(0x0001)
#define MTK_APDMA_HARD_RST           UINT32_C(0x0002)
#define MTK_APDMA_HANDSHAKE_RST      UINT32_C(0x0004)

// ============================================================================
// 6. AFE (0x11210000, size 0x2000) — DL1 -> I2S3 (48 kHz stereo S32_LE)
// ============================================================================
#define MTK_AFE_AUDIO_TOP_CON0       UINT32_C(0x0000)
#define MTK_AFE_TOP0_PDN_AFE         (UINT32_C(1) << 2)
#define MTK_AFE_TOP0_PDN_24M         (UINT32_C(1) << 9)
#define MTK_AFE_TOP0_PDN_APLL2_TUNER (UINT32_C(1) << 18)
#define MTK_AFE_TOP0_AHB_IDLE_EXT    (UINT32_C(1) << 29)

#define MTK_AFE_AUDIO_TOP_CON1       UINT32_C(0x0004)
#define MTK_AFE_TOP1_I2S3_BCLK_CG    (UINT32_C(1) << 6)
#define MTK_AFE_TOP1_I2S4_BCLK_CG    (UINT32_C(1) << 7)

#define MTK_AFE_DAC_CON0             UINT32_C(0x0010)
#define MTK_AFE_DAC_CON0_AFE_ON      (UINT32_C(1) << 0)

#define MTK_AFE_CONN0                UINT32_C(0x0020)
#define MTK_AFE_CONN0_DL1_CH1_BIT    (UINT32_C(1) << 5)   // I_DL1_CH1 -> O_I2S3_CH1
#define MTK_AFE_CONN1                UINT32_C(0x0024)
#define MTK_AFE_CONN1_DL1_CH2_BIT    (UINT32_C(1) << 6)   // I_DL1_CH2 -> O_I2S3_CH2

// MT8186/MT6789 DAI_I2S3 uses AFE_I2S_CON3 (+0x0040) with I2S4_* bitfields.
#define MTK_AFE_I2S_CON3             UINT32_C(0x0040)
#define MTK_AFE_I2S_CON3_EN          (UINT32_C(1) << 0)
#define MTK_AFE_I2S_CON3_WLEN_32     (UINT32_C(1) << 1)
#define MTK_AFE_I2S_CON3_FMT_I2S     (UINT32_C(1) << 3)
#define MTK_AFE_I2S_CON3_RATE_SHIFT  8u
#define MTK_AFE_I2S_CON3_RATE_MASK   (UINT32_C(0xF) << 8)
#define MTK_AFE_I2S_CON3_HD_EN       (UINT32_C(1) << 12)
#define MTK_AFE_I2S_CON3_CFG_MASK    UINT32_C(0xFFFFEFFA)

#define MTK_AFE_CONN_24BIT           UINT32_C(0x0048)
#define MTK_AFE_DL1_CON0             UINT32_C(0x004C)
#define MTK_AFE_DL1_BASE_MSB         UINT32_C(0x0050)
#define MTK_AFE_DL1_BASE             UINT32_C(0x0054)
#define MTK_AFE_DL1_CUR_MSB          UINT32_C(0x0058)
#define MTK_AFE_DL1_CUR              UINT32_C(0x005C)
#define MTK_AFE_DL1_END_MSB          UINT32_C(0x0060)
#define MTK_AFE_DL1_END              UINT32_C(0x0064)

#define MTK_AFE_DAC_MON              UINT32_C(0x02EC)
#define MTK_AFE_APLL2_TUNER_CFG      UINT32_C(0x03F4)
#define MTK_AFE_MEMIF_CON0           UINT32_C(0x08CC)
#define MTK_AFE_MEMIF_CPU_HD_ALIGN   (UINT32_C(1) << 1)
#define MTK_AFE_CONN_24BIT_1         UINT32_C(0x0994)
#define MTK_AFE_HD_ENGEN_ENABLE      UINT32_C(0x0DD0)
#define MTK_AFE_HD_ENGEN_24M_ON      (UINT32_C(1) << 1)

// MT6789-specific memif enable register (mt8186-afe-pcm.c:2878 mt6789_afe_soc_data)
#define MTK_AFE_AGENT_ON             UINT32_C(0x1B00)
#define MTK_AFE_AGENT_ON_SET         UINT32_C(0x1B04)
#define MTK_AFE_AGENT_ON_CLR         UINT32_C(0x1B08)
#define MTK_AFE_AGENT_DL1_ON_BIT     (UINT32_C(1) << 4)

// AFE_DL1_CON0 bitfields (mt8186-reg.h & mt8186-afe-control.c)
#define MTK_AFE_RATE_48K             UINT32_C(10)         // 0xA
#define MTK_AFE_DL1_MODE_SHIFT       24u
#define MTK_AFE_DL1_MODE_MASK        (UINT32_C(0xF) << 24)
#define MTK_AFE_DL1_MINLEN_SHIFT     20u
#define MTK_AFE_DL1_MINLEN_MASK      (UINT32_C(0xF) << 20)
#define MTK_AFE_DL1_PBUF_SHIFT       12u
#define MTK_AFE_DL1_PBUF_MASK        (UINT32_C(0x3) << 12)
#define MTK_AFE_DL1_MONO_BIT         (UINT32_C(1) << 8)
#define MTK_AFE_DL1_HALIGN_BIT       (UINT32_C(1) << 4)
#define MTK_AFE_DL1_HD_MODE_MASK     UINT32_C(0x3)
#define MTK_AFE_DL1_HD_MODE_24_IN_32 UINT32_C(0x1)        // memif_32bit_supported=0 + HALIGN=1 -> S32_LE MSB

// ============================================================================
// 7. Awinic AW88394 Smart PA @ I2C3 0x34 (DSP-bypass 47-reg table)
// ============================================================================
#define MTK_AW88394_I2C_ADDR         UINT8_C(0x34)
#define MTK_AW88394_CHIP_ID          UINT16_C(0x2049)

#define MTK_AW88394_REG_ID           UINT8_C(0x00)
#define MTK_AW88394_REG_SYSST        UINT8_C(0x01)
#define MTK_AW88394_REG_SYSINT       UINT8_C(0x02)
#define MTK_AW88394_REG_SYSCTRL      UINT8_C(0x04)
#define MTK_AW88394_REG_SYSCTRL2     UINT8_C(0x05)
#define MTK_AW88394_REG_I2SCFG1      UINT8_C(0x07)
#define MTK_AW88394_REG_HAGCCFG7     UINT8_C(0x0F)
#define MTK_AW88394_REG_PLLCTRL1     UINT8_C(0x52)

// SYSST (0x01) bits
#define MTK_AW88394_SYSST_PLLS       (UINT16_C(1) << 0)
#define MTK_AW88394_SYSST_CLKS       (UINT16_C(1) << 4)
#define MTK_AW88394_SYSST_SWS        (UINT16_C(1) << 8)
#define MTK_AW88394_SYSST_BSTS       (UINT16_C(1) << 9)
#define MTK_AW88394_SYSST_PLL_OK     UINT16_C(0x0011)     // CLKS | PLLS
#define MTK_AW88394_SYSST_AMP_OK     UINT16_C(0x0311)     // BSTS | SWS | CLKS | PLLS

// SYSCTRL (0x04) bits
#define MTK_AW88394_SYSCTRL_PWDN     (UINT16_C(1) << 0)
#define MTK_AW88394_SYSCTRL_AMPPD    (UINT16_C(1) << 1)
#define MTK_AW88394_SYSCTRL_DSPBY    (UINT16_C(1) << 2)
#define MTK_AW88394_SYSCTRL_HMUTE    (UINT16_C(1) << 8)

// I2SCFG1 (0x07), HAGCCFG7 (0x0F), PLLCTRL1 (0x52) bits
#define MTK_AW88394_I2SCFG1_I2STXEN  (UINT16_C(1) << 0)
#define MTK_AW88394_HAGCCFG7_DSP_CTL (UINT16_C(1) << 15)
#define MTK_AW88394_PLLCTRL1_CCO_MUX (UINT16_C(1) << 14)

typedef struct MtkAw88394RegPair {
    uint8_t reg;
    uint16_t val;
} MtkAw88394RegPair;

// Exact 47-register Music profile extracted byte-for-byte from Coolpad CPDAY11
// aw88395_acf.bin @ 0x026C (188 bytes, sub-bin #0 for AW88394 @ 0x34).
// Note: entry [46] (REG 0x04 = 0x4640) is written with DSPBY|HMUTE|AMPPD|PWDN
// forced during init (0x4747), and transitions cleanly through PWDN=0 -> PLL lock
// -> AMPPD=0 -> BSTS/SWS lock -> HMUTE=0 (0x4644) strictly AFTER I2S3 starts.
#define MTK_AW88394_MUSIC_REG_COUNT 47u
static const MtkAw88394RegPair kMtkAw88394MusicRegs[MTK_AW88394_MUSIC_REG_COUNT] = {
    { 0x2Eu, 0x0000u }, { 0x03u, 0xFFFFu }, { 0x05u, 0x0808u }, { 0x06u, 0x0CE8u },
    { 0x07u, 0x0103u }, { 0x08u, 0x0060u }, { 0x09u, 0x8B9Bu }, { 0x0Au, 0x0964u },
    { 0x0Bu, 0x2590u }, { 0x0Cu, 0x1C64u }, { 0x0Du, 0x001Bu }, { 0x0Eu, 0x4A07u },
    { 0x0Fu, 0x5080u }, { 0x10u, 0xABABu }, { 0x11u, 0x2F00u }, { 0x12u, 0x2101u },
    { 0x13u, 0x900Bu }, { 0x38u, 0x0020u }, { 0x43u, 0x0000u }, { 0x44u, 0x0000u },
    { 0x47u, 0x00A0u }, { 0x50u, 0xFF40u }, { 0x51u, 0x40E8u }, { 0x52u, 0x5F08u },
    { 0x53u, 0x0002u }, { 0x54u, 0xB002u }, { 0x55u, 0x14D0u }, { 0x56u, 0x1129u },
    { 0x57u, 0x1884u }, { 0x58u, 0x20FFu }, { 0x59u, 0x2C39u }, { 0x60u, 0x0F0Du },
    { 0x61u, 0x6927u }, { 0x62u, 0x8850u }, { 0x63u, 0x4029u }, { 0x64u, 0xC78Fu },
    { 0x65u, 0x801Au }, { 0x66u, 0x15ACu }, { 0x67u, 0x460Cu }, { 0x68u, 0xC989u },
    { 0x69u, 0x3541u }, { 0x6Au, 0x4DB8u }, { 0x6Bu, 0xD6F9u }, { 0x6Cu, 0x7ACEu },
    { 0x6Du, 0xEC7Cu }, { 0x6Eu, 0x000Cu }, { 0x04u, 0x4640u }
};

// ============================================================================
// 8. Audio Stream Parameters & Error Codes
// ============================================================================
#define MTK_AUDIO_SAMPLE_RATE        UINT32_C(48000)
#define MTK_AUDIO_CHANNELS           UINT32_C(2)
#define MTK_AUDIO_RING_FRAMES        UINT32_C(4096)
#define MTK_AUDIO_COREAUDIO_BYTES    (MTK_AUDIO_RING_FRAMES * MTK_AUDIO_CHANNELS * UINT32_C(2))
#define MTK_AUDIO_DMA_BYTES          (MTK_AUDIO_RING_FRAMES * MTK_AUDIO_CHANNELS * UINT32_C(4))
#define MTK_AUDIO_OUT_LATENCY_FRAMES UINT32_C(512)
#define MTK_AUDIO_OUT_SAFETY_FRAMES  UINT32_C(640)   // 13.33 ms (256-frame headroom above feed-ahead)
#define MTK_AUDIO_FEED_AHEAD_FRAMES  UINT32_C(384)   // 8.00 ms (1.6x 5 ms poll, <= safety offset)
#define MTK_AUDIO_DMA_PHYS_MASK      UINT64_C(0x00000003FFFFFFFF)  // 34-bit MT6789 AFE DMA

enum MtkAudioError {
    MTK_AUDIO_OK            = 0,
    MTK_AUDIO_ERR_INVAL     = -1,
    MTK_AUDIO_ERR_NO_HW     = -2,   // 0xFFFFFFFF MMIO (e.g. QEMU virt)
    MTK_AUDIO_ERR_SPM       = -3,   // SPM power domain or bus-prot timeout
    MTK_AUDIO_ERR_I2C_NACK  = -4,
    MTK_AUDIO_ERR_I2C_ARB   = -5,
    MTK_AUDIO_ERR_I2C_TMO   = -6,
    MTK_AUDIO_ERR_CHIP_ID   = -7,   // AW88394 ID != 0x2049
    MTK_AUDIO_ERR_PLL_LOCK  = -8,   // AW88394 SYSST & 0x0011 != 0x0011
    MTK_AUDIO_ERR_AMP_READY = -9    // AW88394 SYSST & 0x0311 != 0x0311
};

// ============================================================================
// 9. Hardware Abstraction & Register Operations
// ============================================================================
typedef struct MtkAudioOps {
    void *ctx;
    uint32_t (*read32)(void *ctx, unsigned region, uint32_t off);
    void (*write32)(void *ctx, unsigned region, uint32_t off, uint32_t val);
    uint16_t (*read16)(void *ctx, unsigned region, uint32_t off);
    void (*write16)(void *ctx, unsigned region, uint32_t off, uint16_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    uint64_t (*now_us)(void *ctx);
} MtkAudioOps;

typedef struct MtkAudioI2cTiming {
    uint16_t timing;
    uint16_t ltiming;
    uint16_t ext_conf;
    uint16_t sda_timing;
    uint16_t clock_div;
    uint16_t hs;
} MtkAudioI2cTiming;

typedef struct MtkAudioHw {
    MtkAudioOps ops;
    MtkAudioI2cTiming i2c_timing;
    uint64_t dma_phys_base;
    uint32_t dma_ring_bytes;
    uint16_t aw_chip_id;
    uint16_t aw_sysctrl_base;   // Base REG 0x04 with DSPBY=1 (0x4644)
    uint16_t last_i2c_stat;
    uint16_t last_aw_sysst;
    bool spm_powered;
    bool clocks_ready;
    bool aw_initialized;
    bool stream_running;
    bool aw_unmuted;
} MtkAudioHw;

static inline uint32_t mtk_aud_r32(const MtkAudioHw *hw, unsigned reg, uint32_t off) {
    return hw->ops.read32(hw->ops.ctx, reg, off);
}

static inline void mtk_aud_w32(const MtkAudioHw *hw, unsigned reg, uint32_t off, uint32_t val) {
    hw->ops.write32(hw->ops.ctx, reg, off, val);
}

static inline void mtk_aud_rmw32(const MtkAudioHw *hw, unsigned reg, uint32_t off,
                                 uint32_t clear_mask, uint32_t set_mask) {
    const uint32_t cur = mtk_aud_r32(hw, reg, off);
    mtk_aud_w32(hw, reg, off, (cur & ~clear_mask) | set_mask);
}

static inline uint16_t mtk_aud_r16(const MtkAudioHw *hw, unsigned reg, uint32_t off) {
    return hw->ops.read16(hw->ops.ctx, reg, off);
}

static inline void mtk_aud_w16(const MtkAudioHw *hw, unsigned reg, uint32_t off, uint16_t val) {
    hw->ops.write16(hw->ops.ctx, reg, off, val);
}

static inline void mtk_aud_delay(const MtkAudioHw *hw, uint32_t us) {
    if (hw->ops.delay_us && us > 0u) {
        hw->ops.delay_us(hw->ops.ctx, us);
    }
}

static inline uint64_t mtk_aud_now_us(const MtkAudioHw *hw) {
    return hw->ops.now_us ? hw->ops.now_us(hw->ops.ctx) : UINT64_C(0);
}

static inline bool mtk_audio_ops_valid(const MtkAudioHw *hw) {
    return hw != NULL &&
           hw->ops.read32 != NULL && hw->ops.write32 != NULL &&
           hw->ops.read16 != NULL && hw->ops.write16 != NULL &&
           hw->ops.now_us != NULL;
}

// Clean QEMU / non-MT6789 detection: reads SPM PWR_STATUS and PIO DIN0.
static inline bool mtk_audio_hw_present(const MtkAudioHw *hw) {
    if (!mtk_audio_ops_valid(hw)) {
        return false;
    }
    const uint32_t spm_sta = mtk_aud_r32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_PWR_STATUS);
    if (spm_sta == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    const uint32_t pio_din = mtk_aud_r32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_DIN0);
    if (pio_din == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    return true;
}

// Exact MT6789 400 kHz Fast-Mode timing tuples (clock-div=1, timing_adjust=1, ltiming_adjust=1).
static inline MtkAudioI2cTiming mtk_audio_i2c_timing_for_sel(uint32_t sel) {
    MtkAudioI2cTiming t;
    switch (sel & 0x3u) {
        case 0u:  // 26.0 MHz XO -> 393.9 kHz
            t.timing = 0x001Bu; t.ltiming = 0x0025u; t.ext_conf = 0x1301u;
            t.sda_timing = 0x100Au; t.clock_div = 0u; t.hs = 0u;
            break;
        case 1u:  // 68.25 MHz -> 396.8 kHz
            t.timing = 0x040Cu; t.ltiming = 0x0114u; t.ext_conf = 0x3201u;
            t.sda_timing = 0x1005u; t.clock_div = 0u; t.hs = 0u;
            break;
        default:  // 124.8 MHz -> 400.0 kHz
            t.timing = 0x0419u; t.ltiming = 0x0123u; t.ext_conf = 0x5801u;
            t.sda_timing = 0x100Au; t.clock_div = 0u; t.hs = 0u;
            break;
    }
    return t;
}

// Power on SPM MT6789_POWER_DOMAIN_AUDIO (matches mtk-pm-domains.c scpsys_power_on).
static inline int mtk_audio_spm_power_on(MtkAudioHw *hw) {
    if (!mtk_audio_hw_present(hw)) {
        return MTK_AUDIO_ERR_NO_HW;
    }
    // 1. Subsys power on: PWR_ON -> PWR_ON_2ND
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_AUDIO_PWR_CON, 0u, MTK_SPM_PWR_ON_BIT);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_AUDIO_PWR_CON, 0u, MTK_SPM_PWR_ON_2ND_BIT);

    // 2. Poll PWR_STATUS & PWR_STATUS_2ND bit 22 == 1 (bounded 10 ms)
    const uint64_t pwr_deadline = mtk_aud_now_us(hw) + UINT64_C(10000);
    for (;;) {
        const uint32_t s1 = mtk_aud_r32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_PWR_STATUS);
        const uint32_t s2 = mtk_aud_r32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_PWR_STATUS_2ND);
        if (s1 == UINT32_C(0xFFFFFFFF) || s2 == UINT32_C(0xFFFFFFFF)) {
            return MTK_AUDIO_ERR_NO_HW;
        }
        if ((s1 & MTK_SPM_AUDIO_STA_MASK) != 0u && (s2 & MTK_SPM_AUDIO_STA_MASK) != 0u) {
            break;
        }
        if (mtk_aud_now_us(hw) >= pwr_deadline) {
            return MTK_AUDIO_ERR_SPM;
        }
        mtk_aud_delay(hw, 10u);
    }

    // 3. Clear CLK_DIS, clear ISO, assert RST_B
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_AUDIO_PWR_CON, MTK_SPM_PWR_CLK_DIS_BIT, 0u);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_AUDIO_PWR_CON, MTK_SPM_PWR_ISO_BIT, 0u);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_AUDIO_PWR_CON, 0u, MTK_SPM_PWR_RST_B_BIT);

    // 4. Enable SRAM (clear SRAM_PDN b8, poll SRAM_PDN_ACK b12 == 0)
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_AUDIO_PWR_CON, MTK_SPM_AUDIO_SRAM_PDN, 0u);
    const uint64_t sram_deadline = mtk_aud_now_us(hw) + UINT64_C(10000);
    for (;;) {
        const uint32_t con = mtk_aud_r32(hw, MTK_AUDIO_REG_SPM, MTK_SPM_AUDIO_PWR_CON);
        if (con == UINT32_C(0xFFFFFFFF)) {
            return MTK_AUDIO_ERR_NO_HW;
        }
        if ((con & MTK_SPM_AUDIO_SRAM_ACK) == 0u) {
            break;
        }
        if (mtk_aud_now_us(hw) >= sram_deadline) {
            return MTK_AUDIO_ERR_SPM;
        }
        mtk_aud_delay(hw, 10u);
    }

    // 5. Release infracfg_ao audio bus protection (write 0x10 to CLR @ 0x718, poll STA @ 0x724)
    mtk_aud_w32(hw, MTK_AUDIO_REG_INFRA_AO, MTK_INFRA_AUDIO_PROT_CLR, MTK_INFRA_AUDIO_PROT_MASK);
    const uint64_t prot_deadline = mtk_aud_now_us(hw) + UINT64_C(10000);
    for (;;) {
        const uint32_t sta = mtk_aud_r32(hw, MTK_AUDIO_REG_INFRA_AO, MTK_INFRA_AUDIO_PROT_STA);
        if (sta == UINT32_C(0xFFFFFFFF)) {
            return MTK_AUDIO_ERR_NO_HW;
        }
        if ((sta & MTK_INFRA_AUDIO_PROT_MASK) == 0u) {
            break;
        }
        if (mtk_aud_now_us(hw) >= prot_deadline) {
            return MTK_AUDIO_ERR_SPM;
        }
        mtk_aud_delay(hw, 10u);
    }

    hw->spm_powered = true;
    return MTK_AUDIO_OK;
}

// Configure APLL2 @ 196.608 MHz, topckgen audio & I2S3 MCLK (6.144 MHz),
// topckgen I2C_SEL (26 MHz XO, matching NativeIlitekTouch), infracfg_ao audio
// & I2C/APDMA gates, and imp_iic_wrap_c I2C3 gate.
static inline int mtk_audio_configure_clocks(MtkAudioHw *hw) {
    if (!mtk_audio_ops_valid(hw)) {
        return MTK_AUDIO_ERR_INVAL;
    }

    // 1. APLL2 = 196.608 MHz (mtk_pll_set_rate_regs + mtk_pll_prepare)
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_APMIXED, MTK_APMIXED_AP_PLL_CON6,
                  MTK_APMIXED_APLL2_TUNER_EN, 0u);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_APMIXED, MTK_APMIXED_APLL2_CON1,
                  MTK_APMIXED_APLL2_PD_MASK, MTK_APMIXED_APLL2_PD_DIV8);
    mtk_aud_w32(hw, MTK_AUDIO_REG_APMIXED, MTK_APMIXED_APLL2_CON2, MTK_APMIXED_APLL2_PCW_196M);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_APMIXED, MTK_APMIXED_APLL2_CON1, 0u, MTK_APMIXED_APLL2_PCW_CHG);
    mtk_aud_w32(hw, MTK_AUDIO_REG_APMIXED, MTK_APMIXED_APLL2_TUNER_CON0, MTK_APMIXED_APLL2_TUNER_196M);

    mtk_aud_rmw32(hw, MTK_AUDIO_REG_APMIXED, MTK_APMIXED_APLL2_CON3, 0u, MTK_APMIXED_APLL2_PWR_ON);
    mtk_aud_delay(hw, 1u);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_APMIXED, MTK_APMIXED_APLL2_CON3, MTK_APMIXED_APLL2_ISO_EN, 0u);
    mtk_aud_delay(hw, 1u);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_APMIXED, MTK_APMIXED_APLL2_CON0, 0u, MTK_APMIXED_APLL2_EN_BIT);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_APMIXED, MTK_APMIXED_AP_PLL_CON6, 0u, MTK_APMIXED_APLL2_TUNER_EN);
    mtk_aud_delay(hw, 25u);

    // 2. topckgen muxes (CLR -> SET -> UPDATE1)
    // AUDIO_SEL = 0 (26M), PDN b31 = 0
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_7_CLR,
                (UINT32_C(0x3) << 24) | (UINT32_C(1) << 31));
    // AUD_INTBUS_SEL = 1 (MAINPLL_D4_D4), PDN b7 = 0
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_8_CLR,
                UINT32_C(0x3) | (UINT32_C(1) << 7));
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_8_SET, UINT32_C(1));
    // I2C_SEL = 0 (26M XO — identical to NativeIlitekTouch so I2C0 & I2C3 agree), PDN b15 = 0
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_10_CLR,
                (UINT32_C(0x3) << 8) | (UINT32_C(1) << 15));
    // AUD_ENGEN2_SEL = 3 (APLL2_D8 = 24.576 MHz), PDN b15 = 0
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_12_CLR,
                (UINT32_C(0x3) << 8) | (UINT32_C(1) << 15));
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_12_SET, UINT32_C(3) << 8);
    // AUD_2_SEL = 1 (APLL2 = 196.608 MHz), PDN b15 = 0
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_13_CLR,
                (UINT32_C(1) << 8) | (UINT32_C(1) << 15));
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_13_SET, UINT32_C(1) << 8);
    // AUDIO_H_SEL = 3 (APLL2), PDN b7 = 0
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_15_CLR,
                UINT32_C(0x3) | (UINT32_C(1) << 7));
    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_15_SET, UINT32_C(3));

    mtk_aud_w32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_UPDATE1,
                MTK_TOP_UPD1_AUDIO_BIT | MTK_TOP_UPD1_AUD_INTBUS_BIT |
                MTK_TOP_UPD1_I2C_BIT | MTK_TOP_UPD1_AUD_ENGEN2_BIT |
                MTK_TOP_UPD1_AUD_2_BIT | MTK_TOP_UPD1_AUDIO_H_BIT);

    // 3. I2S3 MCLK = 196.608 MHz / 32 = 6.144 MHz (128 * 48 kHz)
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_AUDDIV_2,
                  MTK_TOP_AUDDIV2_DIV3_MASK, MTK_TOP_AUDDIV2_DIV3_VAL_6M);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_AUDDIV_0,
                  MTK_TOP_AUDDIV0_DIV3_PDN, MTK_TOP_AUDDIV0_I2S3_MCK_SEL);

    // 4. infracfg_ao & imp_iic_wrap_c active-low clock gates
    // Note: CLK_TOP_AUD_INTBUS_SEL, CLK_IFRAO_AUDIO, and CLK_IFRAO_AUDIO_26M_BCLK
    // must be ungated BEFORE MT6789_POWER_DOMAIN_AUDIO SPM power-on (mt6789.dtsi:537-545,
    // mtk-pm-domains.c:707). PERI_BUS_DCM_CTRL bit 29 is set AFTER SPM power-on alongside
    // AUDIO_TOP_CON0 AHB_IDLE_EXT (mt8186-afe-pcm.c:2799-2800).
    mtk_aud_w32(hw, MTK_AUDIO_REG_INFRA_AO, MTK_INFRA_CG0_CLR,
                MTK_INFRA_CG0_I2C_PSEUDO | MTK_INFRA_CG0_APDMA_PSEUDO);
    mtk_aud_w32(hw, MTK_AUDIO_REG_INFRA_AO, MTK_INFRA_CG1_CLR, MTK_INFRA_CG1_AUDIO);
    mtk_aud_w32(hw, MTK_AUDIO_REG_INFRA_AO, MTK_INFRA_CG2_CLR, MTK_INFRA_CG2_AUDIO_26M);
    mtk_aud_w32(hw, MTK_AUDIO_REG_INFRA_AO, MTK_INFRA_CG5_CLR, MTK_INFRA_CG5_AP_DMA);
    mtk_aud_w32(hw, MTK_AUDIO_REG_IMP_IIC, MTK_IMP_IIC_CG_CLR, MTK_IMP_IIC_C_I2C3_BIT);

    // Capture exact I2C3 timing tuple from CLK_CFG_10[9:8] (sel=0 -> 26 MHz XO).
    const uint32_t cfg10 = mtk_aud_r32(hw, MTK_AUDIO_REG_TOPCKGEN, MTK_TOP_CLK_CFG_10);
    const uint32_t sel = (cfg10 != UINT32_C(0xFFFFFFFF)) ? ((cfg10 >> 8) & 0x3u) : 0u;
    hw->i2c_timing = mtk_audio_i2c_timing_for_sel(sel);
    hw->clocks_ready = true;
    mtk_aud_delay(hw, 50u);
    return MTK_AUDIO_OK;
}

// Configure pinmux & IOCFG for I2S3 (GPIO50/51/52), I2C3 (GPIO136/137), and AW88394 RST (GPIO35).
static inline void mtk_audio_configure_pins(const MtkAudioHw *hw) {
    // GPIO50/51/52 -> func 2 (I2S3_DO, I2S3_BCK, I2S3_LRCK), bias-disable per DTS.
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_MODE6_CLR, MTK_GPIO50_52_MODE_MASK);
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_MODE6_SET, MTK_GPIO50_52_MODE_I2S3);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_IOCFG_BM, MTK_IOCFG_BM_PU, MTK_IOCFG_BM_I2S3_MASK, 0u);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_IOCFG_BM, MTK_IOCFG_BM_PD, MTK_IOCFG_BM_I2S3_MASK, 0u);

    // GPIO136/137 -> func 1 (SCL3, SDA3), IES=1, SMT=1, PU=1, PD=0 per DTS.
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_MODE17_CLR, MTK_GPIO136_137_MODE_MASK);
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_MODE17_SET, MTK_GPIO136_137_MODE_I2C3);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_IOCFG_LM, MTK_IOCFG_LM_IES136, 0u, UINT32_C(1) << 30);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_IOCFG_LM, MTK_IOCFG_LM_IES137, 0u, UINT32_C(1) << 4);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_IOCFG_LM, MTK_IOCFG_LM_SMT136, 0u, UINT32_C(1) << 28);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_IOCFG_LM, MTK_IOCFG_LM_SMT137, 0u, UINT32_C(1) << 1);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_IOCFG_LM, MTK_IOCFG_LM_PD,
                  (UINT32_C(1) << 18) | (UINT32_C(1) << 24), 0u);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_IOCFG_LM, MTK_IOCFG_LM_PU,
                  0u, (UINT32_C(1) << 18) | (UINT32_C(1) << 24));

    // GPIO35 -> func 0 (GPIO output for AW88394 reset-gpios).
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_MODE4_CLR, MTK_GPIO35_MODE_MASK);
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_DIR1_SET, MTK_GPIO35_BIT);
    mtk_aud_delay(hw, 50u);
}

// AW88394 hardware reset pulse on GPIO35 (matches aw88395.c:447-455: 0 -> 1ms -> 1 -> 2ms).
static inline void mtk_audio_aw88394_hw_reset(const MtkAudioHw *hw) {
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_MODE4_CLR, MTK_GPIO35_MODE_MASK);
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_DIR1_SET, MTK_GPIO35_BIT);
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_DOUT1_CLR, MTK_GPIO35_BIT);
    mtk_aud_delay(hw, 1000u);
    mtk_aud_w32(hw, MTK_AUDIO_REG_PIO, MTK_PIO_DOUT1_SET, MTK_GPIO35_BIT);
    mtk_aud_delay(hw, 2000u);
}

// Reset MT6789 I2C3 (mt_i2c_regs_v3) + APDMA channel sync handshake and load 400 kHz timing.
static inline void mtk_audio_i2c3_reset(const MtkAudioHw *hw) {
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_START, 0u);
    const uint16_t pending = mtk_aud_r16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_STAT);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_STAT, pending);

    // APDMA + I2C3 handshake reset (matches i2c-mt65xx.c mtk_i2c_init_hw)
    mtk_aud_w32(hw, MTK_AUDIO_REG_APDMA, MTK_AUDIO_APDMA_I2C3_OFF + MTK_APDMA_REG_RST,
                MTK_APDMA_WARM_RST);
    mtk_aud_delay(hw, 10u);
    mtk_aud_w32(hw, MTK_AUDIO_REG_APDMA, MTK_AUDIO_APDMA_I2C3_OFF + MTK_APDMA_REG_RST, 0u);
    mtk_aud_delay(hw, 10u);
    mtk_aud_w32(hw, MTK_AUDIO_REG_APDMA, MTK_AUDIO_APDMA_I2C3_OFF + MTK_APDMA_REG_RST,
                MTK_APDMA_HANDSHAKE_RST | MTK_APDMA_HARD_RST);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_SOFT_RESET,
                (uint16_t)(MTK_I2C_HANDSHAKE_RST | MTK_I2C_SOFT_RST));
    mtk_aud_delay(hw, 10u);
    mtk_aud_w32(hw, MTK_AUDIO_REG_APDMA, MTK_AUDIO_APDMA_I2C3_OFF + MTK_APDMA_REG_RST, 0u);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_SOFT_RESET, 0u);

    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_IO_CONFIG, MTK_I2C_IO_OPEN_DRAIN);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_CLOCK_DIV, hw->i2c_timing.clock_div);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_SCL_MIS_COMP, 0u);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_SDA_TIMING, hw->i2c_timing.sda_timing);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_TIMING, hw->i2c_timing.timing);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_HS, hw->i2c_timing.hs);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_LTIMING, hw->i2c_timing.ltiming);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_EXT_CONF,
                hw->i2c_timing.ext_conf ? hw->i2c_timing.ext_conf : UINT16_C(0x1800));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_CONTROL,
                (uint16_t)(MTK_I2C_CTRL_ACKERR_DET_EN | MTK_I2C_CTRL_CLK_EXT_EN));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_DELAY_LEN, UINT16_C(0x0002));
}

static inline int mtk_audio_i2c3_poll(MtkAudioHw *hw, uint32_t timeout_us) {
    const uint64_t deadline = mtk_aud_now_us(hw) + (uint64_t)timeout_us;
    const uint16_t done_mask = (uint16_t)(MTK_I2C_INTR_TRANSAC_COMP |
                                          MTK_I2C_INTR_ACKERR |
                                          MTK_I2C_INTR_HS_NACKERR |
                                          MTK_I2C_INTR_ARB_LOST);
    uint16_t stat = 0u;
    for (;;) {
        stat = mtk_aud_r16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_STAT);
        if (stat == UINT16_C(0xFFFF)) {
            hw->last_i2c_stat = stat;
            return MTK_AUDIO_ERR_NO_HW;
        }
        if ((stat & done_mask) != 0u) {
            break;
        }
        if (mtk_aud_now_us(hw) >= deadline) {
            hw->last_i2c_stat = stat;
            mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_MASK, 0u);
            mtk_audio_i2c3_reset(hw);
            return MTK_AUDIO_ERR_I2C_TMO;
        }
        mtk_aud_delay(hw, 20u);
    }
    hw->last_i2c_stat = stat;
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_MASK, 0u);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_STAT, stat);
    if ((stat & (MTK_I2C_INTR_ACKERR | MTK_I2C_INTR_HS_NACKERR)) != 0u) {
        mtk_audio_i2c3_reset(hw);
        return MTK_AUDIO_ERR_I2C_NACK;
    }
    if ((stat & MTK_I2C_INTR_ARB_LOST) != 0u) {
        mtk_audio_i2c3_reset(hw);
        return MTK_AUDIO_ERR_I2C_ARB;
    }
    return MTK_AUDIO_OK;
}

// Polled PIO 16-bit big-endian register write to AW88394 (3 bytes: [reg, hi, lo]).
static inline int mtk_audio_i2c3_write_reg16(MtkAudioHw *hw, uint8_t addr7,
                                             uint8_t reg, uint16_t val) {
    if (!mtk_audio_ops_valid(hw)) {
        return MTK_AUDIO_ERR_INVAL;
    }
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_CONTROL,
                (uint16_t)(MTK_I2C_CTRL_ACKERR_DET_EN | MTK_I2C_CTRL_CLK_EXT_EN));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_SLAVE_ADDR, (uint16_t)((uint16_t)addr7 << 1));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_STAT, MTK_I2C_INTR_ALL);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_FIFO_ADDR_CLR, UINT16_C(0x0001));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_MASK, MTK_I2C_INTR_ALL);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_TRANSFER_LEN, UINT16_C(3));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_TRANSAC_LEN, UINT16_C(1));

    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_DATA_PORT, (uint16_t)reg);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_DATA_PORT, (uint16_t)((val >> 8) & 0xFFu));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_DATA_PORT, (uint16_t)(val & 0xFFu));

    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_START,
                (uint16_t)(MTK_I2C_START_TRANSAC | MTK_I2C_START_RS_MUL_TRIG));
    return mtk_audio_i2c3_poll(hw, 5000u);
}

// Polled PIO WRRD repeated-start 16-bit big-endian register read (1B write + 2B read).
static inline int mtk_audio_i2c3_read_reg16(MtkAudioHw *hw, uint8_t addr7,
                                            uint8_t reg, uint16_t *out_val) {
    if (!mtk_audio_ops_valid(hw) || !out_val) {
        return MTK_AUDIO_ERR_INVAL;
    }
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_CONTROL,
                (uint16_t)(MTK_I2C_CTRL_ACKERR_DET_EN | MTK_I2C_CTRL_CLK_EXT_EN |
                           MTK_I2C_CTRL_DIR_CHANGE | MTK_I2C_CTRL_RS));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_SLAVE_ADDR, (uint16_t)((uint16_t)addr7 << 1));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_STAT, MTK_I2C_INTR_ALL);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_FIFO_ADDR_CLR, UINT16_C(0x0001));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_INTR_MASK, MTK_I2C_INTR_ALL);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_TRANSFER_LEN, UINT16_C(1));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_TRANSFER_LEN_AUX, UINT16_C(2));
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_TRANSAC_LEN, UINT16_C(2));

    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_DATA_PORT, (uint16_t)reg);
    mtk_aud_w16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_START,
                (uint16_t)(MTK_I2C_START_TRANSAC | MTK_I2C_START_RS_MUL_TRIG));

    const int rc = mtk_audio_i2c3_poll(hw, 5000u);
    if (rc != MTK_AUDIO_OK) {
        return rc;
    }
    const uint16_t hi = (uint16_t)(mtk_aud_r16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_DATA_PORT) & 0xFFu);
    const uint16_t lo = (uint16_t)(mtk_aud_r16(hw, MTK_AUDIO_REG_I2C3, MTK_I2C_REG_DATA_PORT) & 0xFFu);
    *out_val = (uint16_t)((hi << 8) | lo);
    return MTK_AUDIO_OK;
}

static inline int mtk_audio_aw88394_update_bits(MtkAudioHw *hw, uint8_t reg,
                                                uint16_t clear_mask, uint16_t set_mask) {
    uint16_t cur = 0u;
    const int rc = mtk_audio_i2c3_read_reg16(hw, MTK_AW88394_I2C_ADDR, reg, &cur);
    if (rc != MTK_AUDIO_OK) {
        return rc;
    }
    const uint16_t next = (uint16_t)((cur & (uint16_t)(~clear_mask)) | set_mask);
    return mtk_audio_i2c3_write_reg16(hw, MTK_AW88394_I2C_ADDR, reg, next);
}

// Probe AW88394@0x34 (ID == 0x2049) and program the exact 47-reg DSP-bypass
// table while keeping the amplifier muted & powered down (HMUTE|AMPPD|PWDN=1)
// until I2S3 clocks are actively running.
static inline int mtk_audio_aw88394_init(MtkAudioHw *hw) {
    if (!mtk_audio_ops_valid(hw)) {
        return MTK_AUDIO_ERR_INVAL;
    }
    mtk_audio_aw88394_hw_reset(hw);

    uint16_t id = 0u;
    int rc = mtk_audio_i2c3_read_reg16(hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_ID, &id);
    if (rc != MTK_AUDIO_OK) {
        return rc;
    }
    hw->aw_chip_id = id;
    if (id != MTK_AW88394_CHIP_ID) {
        return MTK_AUDIO_ERR_CHIP_ID;
    }

    hw->aw_sysctrl_base = (uint16_t)(0x4640u | MTK_AW88394_SYSCTRL_DSPBY);
    for (uint32_t i = 0u; i < MTK_AW88394_MUSIC_REG_COUNT; ++i) {
        const uint8_t reg = kMtkAw88394MusicRegs[i].reg;
        uint16_t val = kMtkAw88394MusicRegs[i].val;
        if (reg == MTK_AW88394_REG_I2SCFG1) {
            // Playback-only path on CPDAY11 (I2S3_DI is not muxed).
            val = (uint16_t)(val & (uint16_t)(~MTK_AW88394_I2SCFG1_I2STXEN));
        } else if (reg == MTK_AW88394_REG_HAGCCFG7) {
            // Disable DSP AGC control when running DSP-bypass.
            val = (uint16_t)(val & (uint16_t)(~MTK_AW88394_HAGCCFG7_DSP_CTL));
        } else if (reg == MTK_AW88394_REG_SYSCTRL) {
            // Force DSP-bypass (bit 2) and keep muted + powered down until I2S3 clocks run.
            hw->aw_sysctrl_base = (uint16_t)((val | MTK_AW88394_SYSCTRL_DSPBY) &
                                             (uint16_t)(~(MTK_AW88394_SYSCTRL_HMUTE |
                                                          MTK_AW88394_SYSCTRL_AMPPD |
                                                          MTK_AW88394_SYSCTRL_PWDN)));
            val = (uint16_t)(hw->aw_sysctrl_base | MTK_AW88394_SYSCTRL_HMUTE |
                             MTK_AW88394_SYSCTRL_AMPPD | MTK_AW88394_SYSCTRL_PWDN);
        }
        rc = mtk_audio_i2c3_write_reg16(hw, MTK_AW88394_I2C_ADDR, reg, val);
        if (rc != MTK_AUDIO_OK) {
            return rc;
        }
    }

    // Clear latched interrupts (double read matches aw_dev_clear_int_status).
    uint16_t irq_st = 0u;
    (void)mtk_audio_i2c3_read_reg16(hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSINT, &irq_st);
    (void)mtk_audio_i2c3_read_reg16(hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSINT, &irq_st);

    hw->aw_initialized = true;
    hw->aw_unmuted = false;
    return MTK_AUDIO_OK;
}

static inline int mtk_audio_aw88394_poll_sysst(MtkAudioHw *hw, uint16_t mask,
                                               uint16_t expected, uint32_t tries) {
    uint16_t st = 0u;
    for (uint32_t i = 0u; i < tries; ++i) {
        const int rc = mtk_audio_i2c3_read_reg16(hw, MTK_AW88394_I2C_ADDR,
                                                 MTK_AW88394_REG_SYSST, &st);
        if (rc != MTK_AUDIO_OK) {
            return rc;
        }
        hw->last_aw_sysst = st;
        if ((st & mask) == expected) {
            return MTK_AUDIO_OK;
        }
        mtk_aud_delay(hw, 2000u);
    }
    return MTK_AUDIO_ERR_PLL_LOCK;
}

// Unmute AW88394 strictly AFTER AFE I2S3 clocks are running (matches aw88395_dev_start
// in DSP-bypass mode, including CCO_MUX mode-2 PLL recovery).
static inline int mtk_audio_aw88394_unmute(MtkAudioHw *hw) {
    if (!hw || !hw->aw_initialized || !hw->stream_running) {
        return MTK_AUDIO_ERR_INVAL;
    }
    const uint16_t base = hw->aw_sysctrl_base ? hw->aw_sysctrl_base
                                              : (uint16_t)(0x4640u | MTK_AW88394_SYSCTRL_DSPBY);

    // 1. Clear PWDN (keep DSPBY=1, HMUTE=1, AMPPD=1) and wait 2 ms.
    int rc = mtk_audio_i2c3_write_reg16(
        hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSCTRL,
        (uint16_t)(base | MTK_AW88394_SYSCTRL_HMUTE | MTK_AW88394_SYSCTRL_AMPPD));
    if (rc != MTK_AUDIO_OK) {
        return rc;
    }
    mtk_aud_delay(hw, 2000u);

    // 2. Verify I2S clock & PLL lock (SYSST & 0x0011 == 0x0011), with mode-2 CCO_MUX fallback.
    rc = mtk_audio_aw88394_poll_sysst(hw, MTK_AW88394_SYSST_PLL_OK,
                                      MTK_AW88394_SYSST_PLL_OK, 10u);
    if (rc != MTK_AUDIO_OK) {
        // Mode-2 recovery: CCO_MUX = 0 (divided) -> poll -> CCO_MUX = 1 (bypass) -> poll.
        uint16_t pll1 = 0u;
        if (mtk_audio_i2c3_read_reg16(hw, MTK_AW88394_I2C_ADDR,
                                      MTK_AW88394_REG_PLLCTRL1, &pll1) == MTK_AUDIO_OK &&
            (pll1 & MTK_AW88394_PLLCTRL1_CCO_MUX) != 0u) {
            (void)mtk_audio_aw88394_update_bits(hw, MTK_AW88394_REG_PLLCTRL1,
                                                MTK_AW88394_PLLCTRL1_CCO_MUX, 0u);
            (void)mtk_audio_aw88394_poll_sysst(hw, MTK_AW88394_SYSST_PLL_OK,
                                               MTK_AW88394_SYSST_PLL_OK, 5u);
            (void)mtk_audio_aw88394_update_bits(hw, MTK_AW88394_REG_PLLCTRL1,
                                                MTK_AW88394_PLLCTRL1_CCO_MUX,
                                                MTK_AW88394_PLLCTRL1_CCO_MUX);
            mtk_aud_delay(hw, 2000u);
            rc = mtk_audio_aw88394_poll_sysst(hw, MTK_AW88394_SYSST_PLL_OK,
                                              MTK_AW88394_SYSST_PLL_OK, 10u);
        }
    }
    if (rc != MTK_AUDIO_OK) {
        (void)mtk_audio_i2c3_write_reg16(
            hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSCTRL,
            (uint16_t)(base | MTK_AW88394_SYSCTRL_HMUTE |
                       MTK_AW88394_SYSCTRL_AMPPD | MTK_AW88394_SYSCTRL_PWDN));
        return MTK_AUDIO_ERR_PLL_LOCK;
    }

    // 3. Clear AMPPD (keep DSPBY=1, HMUTE=1) and wait 1 ms for boost & switching.
    rc = mtk_audio_i2c3_write_reg16(hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSCTRL,
                                    (uint16_t)(base | MTK_AW88394_SYSCTRL_HMUTE));
    if (rc != MTK_AUDIO_OK) {
        return rc;
    }
    mtk_aud_delay(hw, 1000u);

    // 4. Verify BSTS | SWS | CLKS | PLLS (0x0311).
    rc = mtk_audio_aw88394_poll_sysst(hw, MTK_AW88394_SYSST_AMP_OK,
                                      MTK_AW88394_SYSST_AMP_OK, 10u);
    if (rc != MTK_AUDIO_OK) {
        (void)mtk_audio_i2c3_write_reg16(
            hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSCTRL,
            (uint16_t)(base | MTK_AW88394_SYSCTRL_HMUTE |
                       MTK_AW88394_SYSCTRL_AMPPD | MTK_AW88394_SYSCTRL_PWDN));
        return MTK_AUDIO_ERR_AMP_READY;
    }

    // 5. Unmute (HMUTE=0, AMPPD=0, PWDN=0, DSPBY=1) and clear latched interrupts.
    rc = mtk_audio_i2c3_write_reg16(hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSCTRL, base);
    if (rc != MTK_AUDIO_OK) {
        return rc;
    }
    uint16_t irq_st = 0u;
    (void)mtk_audio_i2c3_read_reg16(hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSINT, &irq_st);
    (void)mtk_audio_i2c3_read_reg16(hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSINT, &irq_st);

    hw->aw_unmuted = true;
    return MTK_AUDIO_OK;
}

// Mute & power down AW88394 cleanly BEFORE stopping I2S3 clocks (matches aw88395_dev_stop).
static inline int mtk_audio_aw88394_mute(MtkAudioHw *hw) {
    if (!hw || !hw->aw_initialized) {
        return MTK_AUDIO_OK;
    }
    const uint16_t base = hw->aw_sysctrl_base ? hw->aw_sysctrl_base
                                              : (uint16_t)(0x4640u | MTK_AW88394_SYSCTRL_DSPBY);

    int rc = mtk_audio_i2c3_write_reg16(hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSCTRL,
                                        (uint16_t)(base | MTK_AW88394_SYSCTRL_HMUTE));
    mtk_aud_delay(hw, 4000u);
    (void)mtk_audio_i2c3_write_reg16(
        hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSCTRL,
        (uint16_t)(base | MTK_AW88394_SYSCTRL_HMUTE | MTK_AW88394_SYSCTRL_AMPPD));
    mtk_aud_delay(hw, 1000u);
    (void)mtk_audio_i2c3_write_reg16(
        hw, MTK_AW88394_I2C_ADDR, MTK_AW88394_REG_SYSCTRL,
        (uint16_t)(base | MTK_AW88394_SYSCTRL_HMUTE |
                   MTK_AW88394_SYSCTRL_AMPPD | MTK_AW88394_SYSCTRL_PWDN));
    hw->aw_unmuted = false;
    return rc;
}

// Full one-time hardware probe & bringup (keeps speaker muted & DL1/I2S3 idle).
static inline int mtk_audio_hw_init(MtkAudioHw *hw) {
    if (!mtk_audio_ops_valid(hw)) {
        return MTK_AUDIO_ERR_INVAL;
    }
    if (!mtk_audio_hw_present(hw)) {
        return MTK_AUDIO_ERR_NO_HW;
    }
    // Enable APLL2 + topckgen (incl. AUD_INTBUS_SEL) + infracfg_ao (incl. AUDIO &
    // AUDIO_26M) clocks BEFORE SPM MT6789_POWER_DOMAIN_AUDIO power-on, matching
    // mt6789.dtsi:537-545 and mtk-pm-domains.c:707 scpsys_power_on().
    int rc = mtk_audio_configure_clocks(hw);
    if (rc != MTK_AUDIO_OK) {
        return rc;
    }
    rc = mtk_audio_spm_power_on(hw);
    if (rc != MTK_AUDIO_OK) {
        return rc;
    }
    mtk_audio_configure_pins(hw);
    mtk_audio_i2c3_reset(hw);

    // Enable audio sys DCM and AFE internal clocks & APLL2 tuner AFTER SPM power-on
    // (mt8186-afe-pcm.c:2799-2807 & mt8186-afe-clk.c:429-433).
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_INFRA_AO, MTK_INFRA_PERI_BUS_DCM_CTRL,
                  0u, MTK_INFRA_PERI_DCM_AUD_BIT);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_AUDIO_TOP_CON0,
                  MTK_AFE_TOP0_PDN_AFE | MTK_AFE_TOP0_PDN_24M | MTK_AFE_TOP0_PDN_APLL2_TUNER,
                  MTK_AFE_TOP0_AHB_IDLE_EXT);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_AUDIO_TOP_CON1,
                  MTK_AFE_TOP1_I2S3_BCLK_CG | MTK_AFE_TOP1_I2S4_BCLK_CG, 0u);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_APLL2_TUNER_CFG, UINT32_C(0xFFF7), UINT32_C(0x0634));
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_APLL2_TUNER_CFG, UINT32_C(0x1), UINT32_C(0x1));
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_HD_ENGEN_ENABLE,
                  MTK_AFE_HD_ENGEN_24M_ON, MTK_AFE_HD_ENGEN_24M_ON);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_MEMIF_CON0, MTK_AFE_MEMIF_CPU_HD_ALIGN, 0u);
    mtk_aud_w32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_CONN_24BIT, UINT32_C(0xFFFFFFFF));
    mtk_aud_w32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_CONN_24BIT_1, UINT32_C(0xFFFFFFFF));

    // Probe and initialize AW88394 in DSP-bypass muted/powered-down state.
    rc = mtk_audio_aw88394_init(hw);
    if (rc != MTK_AUDIO_OK) {
        return rc;
    }
    return MTK_AUDIO_OK;
}

// Start AFE DL1 -> I2S3 (48 kHz stereo S32_LE) and THEN unmute AW88394.
static inline int mtk_audio_start_stream(MtkAudioHw *hw, uint64_t dma_phys, uint32_t dma_bytes) {
    if (!hw || !hw->aw_initialized || !hw->clocks_ready) {
        return MTK_AUDIO_ERR_INVAL;
    }
    if (dma_phys == 0u || dma_bytes < 64u || (dma_bytes & 15u) != 0u ||
        (dma_phys + (uint64_t)dma_bytes - 1u) > MTK_AUDIO_DMA_PHYS_MASK) {
        return MTK_AUDIO_ERR_INVAL;
    }

    const uint64_t end_phys = dma_phys + (uint64_t)dma_bytes - 1u;
    hw->dma_phys_base = dma_phys;
    hw->dma_ring_bytes = dma_bytes;

    // 1. Crossbar: DL1_CH1 -> I2S3_CH1 (CONN0 b5), DL1_CH2 -> I2S3_CH2 (CONN1 b6).
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_CONN0, 0u, MTK_AFE_CONN0_DL1_CH1_BIT);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_CONN1, 0u, MTK_AFE_CONN1_DL1_CH2_BIT);

    // 2. DL1 DMA base/end (34-bit) & format: 48 kHz, stereo, 32 B pbuf/minlen, MSB-aligned S32_LE.
    mtk_aud_w32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_DL1_BASE, (uint32_t)(dma_phys & UINT32_C(0xFFFFFFFF)));
    mtk_aud_w32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_DL1_BASE_MSB, (uint32_t)(dma_phys >> 32));
    mtk_aud_w32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_DL1_END, (uint32_t)(end_phys & UINT32_C(0xFFFFFFFF)));
    mtk_aud_w32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_DL1_END_MSB, (uint32_t)(end_phys >> 32));

    const uint32_t dl1_clear = MTK_AFE_DL1_MODE_MASK | MTK_AFE_DL1_MINLEN_MASK |
                               MTK_AFE_DL1_PBUF_MASK | MTK_AFE_DL1_MONO_BIT |
                               MTK_AFE_DL1_HALIGN_BIT | MTK_AFE_DL1_HD_MODE_MASK;
    const uint32_t dl1_set = (MTK_AFE_RATE_48K << MTK_AFE_DL1_MODE_SHIFT) |
                             MTK_AFE_DL1_HALIGN_BIT |
                             MTK_AFE_DL1_HD_MODE_24_IN_32;
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_DL1_CON0, dl1_clear, dl1_set);

    // 3. I2S3 (AFE_I2S_CON3): 48 kHz, I2S format, 32-bit slot, HD_EN=1, EN=1.
    const uint32_t i2s3_cfg = (MTK_AFE_RATE_48K << MTK_AFE_I2S_CON3_RATE_SHIFT) |
                              MTK_AFE_I2S_CON3_FMT_I2S |
                              MTK_AFE_I2S_CON3_WLEN_32;
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_I2S_CON3, MTK_AFE_I2S_CON3_CFG_MASK, i2s3_cfg);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_I2S_CON3, 0u, MTK_AFE_I2S_CON3_HD_EN);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_I2S_CON3, 0u, MTK_AFE_I2S_CON3_EN);

    // 4. Enable AFE master (AFE_DAC_CON0 b0) and MT6789 DL1 agent (AFE_AGENT_ON b4).
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_DAC_CON0, 0u, MTK_AFE_DAC_CON0_AFE_ON);
    mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_AGENT_ON, 0u, MTK_AFE_AGENT_DL1_ON_BIT);

    hw->stream_running = true;
    // Allow I2S3 BCLK/LRCK to run cleanly before powering up AW88394 PLL.
    mtk_aud_delay(hw, 1000u);

    // 5. Unmute AW88394 strictly AFTER I2S3 clocks are active.
    const int rc = mtk_audio_aw88394_unmute(hw);
    if (rc != MTK_AUDIO_OK) {
        // Roll back DL1 & I2S3 cleanly so hardware isn't left running on PA failure.
        mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_AGENT_ON, MTK_AFE_AGENT_DL1_ON_BIT, 0u);
        mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_I2S_CON3,
                      MTK_AFE_I2S_CON3_EN | MTK_AFE_I2S_CON3_HD_EN, 0u);
        mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_CONN0, MTK_AFE_CONN0_DL1_CH1_BIT, 0u);
        mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_CONN1, MTK_AFE_CONN1_DL1_CH2_BIT, 0u);
        hw->stream_running = false;
        return rc;
    }
    return MTK_AUDIO_OK;
}

// Mute AW88394 strictly FIRST, then stop DL1 agent, I2S3, and crossbar.
static inline void mtk_audio_stop_stream(MtkAudioHw *hw) {
    if (!hw || !mtk_audio_ops_valid(hw)) {
        return;
    }
    if (hw->aw_unmuted || hw->aw_initialized) {
        (void)mtk_audio_aw88394_mute(hw);
    }
    if (hw->stream_running) {
        mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_AGENT_ON, MTK_AFE_AGENT_DL1_ON_BIT, 0u);
        mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_I2S_CON3,
                      MTK_AFE_I2S_CON3_EN | MTK_AFE_I2S_CON3_HD_EN, 0u);
        mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_CONN0, MTK_AFE_CONN0_DL1_CH1_BIT, 0u);
        mtk_aud_rmw32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_CONN1, MTK_AFE_CONN1_DL1_CH2_BIT, 0u);
        hw->stream_running = false;
    }
}

// Read live AFE_DL1_CUR hardware DMA position as stereo 32-bit frame index [0 .. ring_frames - 1].
static inline bool mtk_audio_read_dl1_cursor_frame(const MtkAudioHw *hw, uint32_t *out_frame) {
    if (!hw || !out_frame || !hw->stream_running || hw->dma_ring_bytes < 8u) {
        return false;
    }
    const uint32_t lo = mtk_aud_r32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_DL1_CUR);
    const uint32_t hi = mtk_aud_r32(hw, MTK_AUDIO_REG_AFE, MTK_AFE_DL1_CUR_MSB);
    if (lo == UINT32_C(0xFFFFFFFF) || hi == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    const uint64_t cur = ((uint64_t)hi << 32) | (uint64_t)lo;
    if (cur < hw->dma_phys_base || cur >= hw->dma_phys_base + (uint64_t)hw->dma_ring_bytes) {
        return false;
    }
    const uint64_t byte_off = cur - hw->dma_phys_base;
    *out_frame = (uint32_t)(byte_off / UINT64_C(8));
    return true;
}

// ============================================================================
// 10. Pure-C Volume Scaling, 16->32-bit Ring Conversion & ZTS Clock Math
// ============================================================================
// Exact linear-in-dB 10^((-36 + 0.36 * v) / 20) * 32768 for v = 0..100 (0 = mute, 100 = 0 dB).
static const uint16_t kMtkAudioVolumeQ15[101] = {
       0u,   541u,   564u,   588u,   613u,   639u,   666u,   694u,   724u,   754u,
     786u,   819u,   854u,   890u,   928u,   967u,  1008u,  1051u,  1095u,  1141u,
    1190u,  1240u,  1293u,  1347u,  1404u,  1464u,  1526u,  1590u,  1657u,  1728u,
    1801u,  1877u,  1956u,  2039u,  2125u,  2215u,  2309u,  2407u,  2509u,  2615u,
    2726u,  2841u,  2961u,  3086u,  3217u,  3353u,  3495u,  3643u,  3797u,  3958u,
    4125u,  4300u,  4482u,  4671u,  4869u,  5075u,  5290u,  5514u,  5747u,  5990u,
    6244u,  6508u,  6783u,  7070u,  7370u,  7682u,  8007u,  8345u,  8699u,  9067u,
    9450u,  9850u, 10267u, 10702u, 11154u, 11627u, 12119u, 12631u, 13166u, 13723u,
   14304u, 14909u, 15540u, 16198u, 16883u, 17597u, 18342u, 19118u, 19927u, 20771u,
   21650u, 22566u, 23521u, 24516u, 25553u, 26635u, 27762u, 28937u, 30161u, 31438u,
   32768u
};

static inline uint32_t mtk_audio_volume_q15(uint32_t vol_0_100) {
    if (vol_0_100 >= 100u) {
        return UINT32_C(32768);
    }
    return (uint32_t)kMtkAudioVolumeQ15[vol_0_100];
}

// Convert a single 16-bit signed PCM sample with Q15 volume gain [0..32768] into
// an MSB-aligned 32-bit word for MT6789 AFE DL1 (HD_MODE=1, HALIGN=1 -> bits [31:16]).
// Uses unsigned shift to avoid C/C++ signed left-shift UB on negative samples.
static inline int32_t mtk_audio_scale_s16_to_s32(int16_t sample, uint32_t gain_q15) {
    if (gain_q15 == 0u) {
        return 0;
    }
    int64_t scaled = ((int64_t)sample * (int64_t)gain_q15) / INT64_C(32768);
    if (scaled > INT64_C(32767)) {
        scaled = INT64_C(32767);
    } else if (scaled < INT64_C(-32768)) {
        scaled = INT64_C(-32768);
    }
    const uint32_t u16 = (uint32_t)(uint16_t)(int16_t)scaled;
    return (int32_t)(u16 << 16);
}

typedef struct MtkAudioDirtyRanges {
    uint32_t count;
    uint32_t off[2];
    uint32_t len[2];
} MtkAudioDirtyRanges;

// Copy `frame_count` stereo frames from CoreAudio S16_LE ring into AFE S32_LE DMA ring
// starting at `start_frame` (wrapping modulo power-of-two `ring_frames`), scaling by
// `vol_0_100`, optionally zeroing consumed CoreAudio ring frames, and reporting up to
// 2 contiguous byte spans in `dma_ring` for dcache flush.
static inline uint32_t mtk_audio_copy_s16_to_s32_ring(
    int16_t *ca_ring,
    int32_t *dma_ring,
    uint32_t ring_frames,
    uint64_t start_frame,
    uint32_t frame_count,
    uint32_t vol_0_100,
    bool zero_consumed_src,
    MtkAudioDirtyRanges *dirty_out) {
    if (dirty_out) {
        dirty_out->count = 0u;
    }
    if (!ca_ring || !dma_ring || ring_frames == 0u ||
        (ring_frames & (ring_frames - 1u)) != 0u || frame_count == 0u) {
        return 0u;
    }
    if (frame_count > ring_frames) {
        frame_count = ring_frames;
    }
    const uint32_t mask = ring_frames - 1u;
    const uint32_t start_slot = (uint32_t)(start_frame & (uint64_t)mask);
    const uint32_t gain = mtk_audio_volume_q15(vol_0_100);

    for (uint32_t i = 0u; i < frame_count; ++i) {
        const uint32_t slot = (start_slot + i) & mask;
        const size_t idx = (size_t)slot * 2u;
        const int16_t l = ca_ring[idx];
        const int16_t r = ca_ring[idx + 1u];
        dma_ring[idx]      = mtk_audio_scale_s16_to_s32(l, gain);
        dma_ring[idx + 1u] = mtk_audio_scale_s16_to_s32(r, gain);
        if (zero_consumed_src) {
            ca_ring[idx]      = 0;
            ca_ring[idx + 1u] = 0;
        }
    }

    if (dirty_out) {
        const uint32_t first_frames = (start_slot + frame_count <= ring_frames)
                                          ? frame_count
                                          : (ring_frames - start_slot);
        dirty_out->off[0] = start_slot * 8u;
        dirty_out->len[0] = first_frames * 8u;
        dirty_out->count = 1u;
        if (first_frames < frame_count) {
            dirty_out->off[1] = 0u;
            dirty_out->len[1] = (frame_count - first_frames) * 8u;
            dirty_out->count = 2u;
        }
    }
    return frame_count;
}

typedef struct MtkAudioRingFeedState {
    uint32_t last_hw_slot;
    uint64_t total_hw_frames;
    uint64_t dma_write_frame;
    bool hw_cursor_seen;
} MtkAudioRingFeedState;

static inline void mtk_audio_feed_reset(MtkAudioRingFeedState *st) {
    if (!st) {
        return;
    }
    st->last_hw_slot = 0u;
    st->total_hw_frames = 0u;
    st->dma_write_frame = 0u;
    st->hw_cursor_seen = false;
}

// Advance monotonic hardware frame counter from a wrapped ring slot [0 .. ring_frames - 1].
static inline uint32_t mtk_audio_feed_advance_cursor(MtkAudioRingFeedState *st,
                                                     uint32_t hw_slot,
                                                     uint32_t ring_frames) {
    if (!st || ring_frames == 0u || (ring_frames & (ring_frames - 1u)) != 0u) {
        return 0u;
    }
    const uint32_t mask = ring_frames - 1u;
    const uint32_t cur = hw_slot & mask;
    if (!st->hw_cursor_seen) {
        st->last_hw_slot = cur;
        st->total_hw_frames = (uint64_t)cur;
        st->hw_cursor_seen = true;
        return cur;
    }
    const uint32_t delta = (cur - st->last_hw_slot) & mask;
    st->last_hw_slot = cur;
    st->total_hw_frames += (uint64_t)delta;
    return delta;
}

// Feed upcoming frames [dma_write_frame .. total_hw_frames + lead_frames) from ca_ring -> dma_ring.
static inline uint32_t mtk_audio_feed_step(MtkAudioRingFeedState *st,
                                           int16_t *ca_ring,
                                           int32_t *dma_ring,
                                           uint32_t ring_frames,
                                           uint32_t lead_frames,
                                           uint32_t vol_0_100,
                                           MtkAudioDirtyRanges *dirty_out) {
    if (dirty_out) {
        dirty_out->count = 0u;
    }
    if (!st || ring_frames == 0u || lead_frames == 0u || lead_frames >= ring_frames) {
        return 0u;
    }
    if (st->dma_write_frame < st->total_hw_frames) {
        st->dma_write_frame = st->total_hw_frames;
    }
    const uint64_t target = st->total_hw_frames + (uint64_t)lead_frames;
    if (target <= st->dma_write_frame) {
        return 0u;
    }
    uint64_t want = target - st->dma_write_frame;
    if (want > (uint64_t)ring_frames) {
        want = (uint64_t)ring_frames;
    }
    const uint32_t copied = mtk_audio_copy_s16_to_s32_ring(
        ca_ring, dma_ring, ring_frames, st->dma_write_frame,
        (uint32_t)want, vol_0_100, true, dirty_out);
    st->dma_write_frame += (uint64_t)copied;
    return copied;
}

// ============================================================================
// 11. Overflow-Safe GCD Timebase & ZeroTimeStamp Clock State (zero __udivti3)
// ============================================================================
typedef struct MtkAudioTimebase {
    uint64_t ticks_num;  // reduced numerator for ticks-per-frame
    uint64_t ticks_den;  // reduced denominator for ticks-per-frame
} MtkAudioTimebase;

typedef struct MtkAudioClockState {
    uint64_t anchor_host;
    uint64_t wrap_count;
    uint64_t last_status_host;
    uint64_t prev_dma_frames;
    uint64_t prev_dma_host;
    uint64_t last_dma_host;
    bool dma_active;
} MtkAudioClockState;

static inline uint64_t mtk_audio_gcd64(uint64_t a, uint64_t b) {
    while (b != 0u) {
        const uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a ? a : UINT64_C(1);
}

static inline uint64_t mtk_audio_muldiv64_floor(uint64_t a, uint64_t b, uint64_t c) {
    if (c == 0u || a == 0u || b == 0u) {
        return 0u;
    }
    const uint64_t q = a / c;
    const uint64_t r = a % c;
    uint64_t rem_q = 0u;
    if (r <= UINT64_MAX / b) {
        rem_q = (r * b) / c;
    } else {
        uint64_t acc = 0u;
        uint64_t cur = r % c;
        uint64_t mult = b;
        while (mult != 0u) {
            if ((mult & 1u) != 0u) {
                if (acc >= c - cur) {
                    acc -= (c - cur);
                    ++rem_q;
                } else {
                    acc += cur;
                }
            }
            mult >>= 1u;
            if (mult != 0u) {
                if (cur >= c - cur) {
                    cur -= (c - cur);
                    rem_q += mult;
                } else {
                    cur <<= 1u;
                }
            }
        }
    }
    return q * b + rem_q;
}

static inline bool mtk_audio_timebase_init(uint32_t rate_hz, uint32_t tb_numer,
                                           uint32_t tb_denom, MtkAudioTimebase *out) {
    if (!rate_hz || !tb_numer || !tb_denom || !out) {
        return false;
    }
    const uint64_t num = UINT64_C(1000000000) * (uint64_t)tb_denom;
    const uint64_t den = (uint64_t)rate_hz * (uint64_t)tb_numer;
    const uint64_t g = mtk_audio_gcd64(num, den);
    out->ticks_num = num / g;
    out->ticks_den = den / g;
    return out->ticks_num != 0u && out->ticks_den != 0u;
}

static inline uint64_t mtk_audio_ticks_to_frames(uint64_t ticks, const MtkAudioTimebase *tb) {
    if (!tb || !tb->ticks_num || !tb->ticks_den) {
        return 0u;
    }
    return mtk_audio_muldiv64_floor(ticks, tb->ticks_den, tb->ticks_num);
}

static inline uint64_t mtk_audio_frames_to_ticks(uint64_t frames, const MtkAudioTimebase *tb) {
    if (!tb || !tb->ticks_num || !tb->ticks_den) {
        return 0u;
    }
    return mtk_audio_muldiv64_floor(frames, tb->ticks_num, tb->ticks_den);
}

static inline void mtk_audio_clock_reset(MtkAudioClockState *st, uint64_t now_host) {
    if (!st) {
        return;
    }
    st->anchor_host = now_host;
    st->wrap_count = 0u;
    st->last_status_host = now_host;
    st->prev_dma_frames = 0u;
    st->prev_dma_host = now_host;
    st->last_dma_host = 0u;
    st->dma_active = false;
}

// Emit a hardware-DMA-locked ZeroTimeStamp whenever cumulative AFE_DL1_CUR frames
// cross a 4096-frame ring wrap boundary, interpolating wrap_host linearly.
static inline bool mtk_audio_clock_on_dma(MtkAudioClockState *st,
                                          uint64_t dma_frames, uint64_t now_host,
                                          uint64_t *out_sample_time,
                                          uint64_t *out_host_time) {
    if (!st || !now_host || !out_sample_time || !out_host_time) {
        return false;
    }
    if (now_host < st->anchor_host) {
        return false;
    }
    if (!st->dma_active || dma_frames < st->prev_dma_frames || now_host < st->prev_dma_host) {
        st->prev_dma_frames = dma_frames;
        st->prev_dma_host = now_host;
        st->last_dma_host = now_host;
        st->dma_active = true;
        return false;
    }

    bool emitted = false;
    const uint64_t max_wraps = (UINT64_MAX / (uint64_t)MTK_AUDIO_RING_FRAMES) - UINT64_C(4);
    const uint64_t next_wrap = st->wrap_count + UINT64_C(1);
    if (st->wrap_count < max_wraps &&
        dma_frames >= next_wrap * (uint64_t)MTK_AUDIO_RING_FRAMES &&
        dma_frames > st->prev_dma_frames) {
        uint64_t wraps = dma_frames / (uint64_t)MTK_AUDIO_RING_FRAMES;
        if (wraps > max_wraps) {
            wraps = max_wraps;
        }
        const uint64_t target_sample = wraps * (uint64_t)MTK_AUDIO_RING_FRAMES;
        uint64_t wrap_host = now_host;
        if (target_sample > st->prev_dma_frames && target_sample <= dma_frames &&
            now_host >= st->prev_dma_host) {
            const uint64_t df = dma_frames - st->prev_dma_frames;
            const uint64_t dt = now_host - st->prev_dma_host;
            const uint64_t step = target_sample - st->prev_dma_frames;
            wrap_host = st->prev_dma_host + mtk_audio_muldiv64_floor(dt, step, df);
        }
        if (wrap_host > now_host) {
            wrap_host = now_host;
        }
        if (wrap_host <= st->last_status_host) {
            wrap_host = st->last_status_host + UINT64_C(1);
        }
        st->wrap_count = wraps;
        st->last_status_host = wrap_host;
        *out_sample_time = target_sample;
        *out_host_time = wrap_host;
        emitted = true;
    }

    st->prev_dma_frames = dma_frames;
    st->prev_dma_host = now_host;
    st->last_dma_host = now_host;
    return emitted;
}

// Fallback software ZTS tick (only fires if DMA cursor has been idle >= 250 ms).
static inline bool mtk_audio_clock_tick(MtkAudioClockState *st,
                                        const MtkAudioTimebase *tb,
                                        uint64_t now_host,
                                        uint64_t *out_sample_time,
                                        uint64_t *out_host_time) {
    if (!st || !tb || !out_sample_time || !out_host_time) {
        return false;
    }
    const uint64_t dma_idle_ticks = mtk_audio_frames_to_ticks(MTK_AUDIO_SAMPLE_RATE / 4u, tb);
    if (st->dma_active && now_host >= st->last_dma_host &&
        (now_host - st->last_dma_host) < dma_idle_ticks) {
        return false;
    }
    if (now_host <= st->anchor_host) {
        return false;
    }
    const uint64_t elapsed_frames = mtk_audio_ticks_to_frames(now_host - st->anchor_host, tb);
    const uint64_t max_wraps = (UINT64_MAX / (uint64_t)MTK_AUDIO_RING_FRAMES) - UINT64_C(4);
    uint64_t wraps = elapsed_frames / (uint64_t)MTK_AUDIO_RING_FRAMES;
    if (wraps > max_wraps) {
        wraps = max_wraps;
    }
    if (wraps <= st->wrap_count) {
        return false;
    }
    st->wrap_count = wraps;
    const uint64_t sample_time = wraps * (uint64_t)MTK_AUDIO_RING_FRAMES;
    uint64_t host_time = st->anchor_host + mtk_audio_frames_to_ticks(sample_time, tb);
    if (host_time > now_host) {
        host_time = now_host;
    }
    if (host_time <= st->last_status_host) {
        host_time = st->last_status_host + UINT64_C(1);
    }
    st->last_status_host = host_time;
    *out_sample_time = sample_time;
    *out_host_time = host_time;
    return true;
}

// Compensate for AFE_DL1_CUR advance that occurred while AW88394 was locking/unmuting
// during mtk_audio_start_stream(): back-date frame-0 ZeroTimeStamp to
//   zero_host = now_host - frames_to_ticks(init_slot, tb)
// seed feedState at init_slot (so pump does not copy/zero ahead of CoreAudio), and
// seed clockState with (init_slot, now_host) so wrap #1 lands at exact 4096-frame cadence.
static inline uint64_t mtk_audio_anchor_on_start(MtkAudioRingFeedState *feed,
                                                 MtkAudioClockState *clk,
                                                 const MtkAudioTimebase *tb,
                                                 uint64_t now_host,
                                                 bool have_cursor,
                                                 uint32_t init_slot,
                                                 uint32_t ring_frames) {
    mtk_audio_feed_reset(feed);
    uint32_t clamped_slot = 0u;
    if (have_cursor && ring_frames > 0u && (ring_frames & (ring_frames - 1u)) == 0u) {
        clamped_slot = init_slot & (ring_frames - 1u);
    }
    const uint64_t back_ticks = (have_cursor && clamped_slot > 0u)
                                    ? mtk_audio_frames_to_ticks((uint64_t)clamped_slot, tb)
                                    : UINT64_C(0);
    const uint64_t zero_host = (now_host > back_ticks)
                                   ? (now_host - back_ticks)
                                   : UINT64_C(1);
    mtk_audio_clock_reset(clk, zero_host);
    if (have_cursor && clamped_slot > 0u) {
        (void)mtk_audio_feed_advance_cursor(feed, clamped_slot, ring_frames);
        if (feed) {
            feed->dma_write_frame = (uint64_t)clamped_slot;
        }
        uint64_t dummy_s = 0u;
        uint64_t dummy_h = 0u;
        (void)mtk_audio_clock_on_dma(clk, (uint64_t)clamped_slot, now_host, &dummy_s, &dummy_h);
    }
    return zero_host;
}

#ifdef __cplusplus
}  // extern "C"
#endif
