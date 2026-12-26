// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure-C11 / C++20 hardware engine for Coolpad CPDAY11 (MediaTek MT6789):
//   - Direct-MMIO VDEC (0x16020000, zero VCU firmware: H.264 / HEVC / VP8 / VP9)
//   - Direct-MMIO VENC (0x17020000, H.264 / HEVC) & JPGENC (0x17030000)
//   - MDPSYS (0x1F000000: RDMA0 -> RSZ0 -> WROT0 hardware YUV<->RGB CSC & scaler)
//   - SPM POWER_DOMAIN_VDEC (0x340 b16) & POWER_DOMAIN_VENC (0x348 b18) + infra bus-prot
//   - SMI LARB2 (0x1F002000), LARB4 (0x1602E000), LARB7 (0x17010000)
//   - Pure-integer MM21 (16x32 Y / 16x16 UV tiled) -> linear NV12 detiler
//   - Pure-integer BT.601 / BT.709 NV12 -> BGRA8 CSC fallback
//
// Zero XNU headers, zero floating-point arithmetic, zero 128-bit division.
// Every MMIO address, SPM control/bus-prot bit, clock mux/gate, LARB OSTD entry,
// and register offset is verified against nura/repos/linux (cpday11-7.4):
//   - drivers/media/platform/mediatek/vdec_mt6789/{mt6789_vdec_regs.h,mt6789_vdec_mm21.c,mt6789_vdec_h264.c}
//   - drivers/media/platform/mediatek/venc_mt6789/mt6789_venc_regs.h
//   - drivers/media/platform/mediatek/jpeg/mtk_jpeg_enc_hw.h
//   - drivers/media/platform/mediatek/mdp3/mdp_reg_{rdma,rsz,wrot}.h
//   - drivers/pmdomain/mediatek/mt6789-pm-domains.h
//   - drivers/clk/mediatek/clk-mt6789-{topckgen,vdec,venc,mdp}.c
//   - drivers/memory/mtk-smi.c
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 1. MT6789 VCodec / MDP Physical MMIO Windows (16 regions)
// ============================================================================
enum {
    MTK_VCODEC_REG_TOPCKGEN      = 0,
    MTK_VCODEC_REG_INFRA_AO      = 1,
    MTK_VCODEC_REG_SPM           = 2,
    MTK_VCODEC_REG_VDEC_SOC_GCON = 3,
    MTK_VCODEC_REG_VDEC_CORE     = 4,
    MTK_VCODEC_REG_LARB4         = 5,
    MTK_VCODEC_REG_VDECSYS       = 6,
    MTK_VCODEC_REG_VENCSYS       = 7,
    MTK_VCODEC_REG_LARB7         = 8,
    MTK_VCODEC_REG_VENC_CORE     = 9,
    MTK_VCODEC_REG_JPGENC        = 10,
    MTK_VCODEC_REG_MDPSYS        = 11,
    MTK_VCODEC_REG_MDP_MUTEX     = 12,
    MTK_VCODEC_REG_LARB2         = 13,
    MTK_VCODEC_REG_MDP_RDMA0     = 14,
    MTK_VCODEC_REG_MDP_RSZ0      = 15,
    MTK_VCODEC_REG_MDP_WROT0     = 16,
    MTK_VCODEC_REG_COUNT         = 17
};

#define MTK_VCODEC_TOPCKGEN_PHYS      UINT64_C(0x10000000)
#define MTK_VCODEC_TOPCKGEN_SIZE      UINT64_C(0x00001000)
#define MTK_VCODEC_INFRA_AO_PHYS      UINT64_C(0x10001000)
#define MTK_VCODEC_INFRA_AO_SIZE      UINT64_C(0x00001000)
#define MTK_VCODEC_SPM_PHYS           UINT64_C(0x10006000)
#define MTK_VCODEC_SPM_SIZE           UINT64_C(0x00001000)
#define MTK_VCODEC_VDEC_SOC_GCON_PHYS UINT64_C(0x1600F000)
#define MTK_VCODEC_VDEC_SOC_GCON_SIZE UINT64_C(0x00001000)
#define MTK_VCODEC_VDEC_CORE_PHYS     UINT64_C(0x16020000)
#define MTK_VCODEC_VDEC_CORE_SIZE     UINT64_C(0x0000A000)
#define MTK_VCODEC_LARB4_PHYS         UINT64_C(0x1602E000)
#define MTK_VCODEC_LARB4_SIZE         UINT64_C(0x00001000)
#define MTK_VCODEC_VDECSYS_PHYS       UINT64_C(0x1602F000)
#define MTK_VCODEC_VDECSYS_SIZE       UINT64_C(0x00001000)
#define MTK_VCODEC_VENCSYS_PHYS       UINT64_C(0x17000000)
#define MTK_VCODEC_VENCSYS_SIZE       UINT64_C(0x00001000)
#define MTK_VCODEC_LARB7_PHYS         UINT64_C(0x17010000)
#define MTK_VCODEC_LARB7_SIZE         UINT64_C(0x00001000)
#define MTK_VCODEC_VENC_CORE_PHYS     UINT64_C(0x17020000)
#define MTK_VCODEC_VENC_CORE_SIZE     UINT64_C(0x00002000)
#define MTK_VCODEC_JPGENC_PHYS        UINT64_C(0x17030000)
#define MTK_VCODEC_JPGENC_SIZE        UINT64_C(0x00001000)
#define MTK_VCODEC_MDPSYS_PHYS        UINT64_C(0x1F000000)
#define MTK_VCODEC_MDPSYS_SIZE        UINT64_C(0x00001000)
#define MTK_VCODEC_MDP_MUTEX_PHYS     UINT64_C(0x1F001000)
#define MTK_VCODEC_MDP_MUTEX_SIZE     UINT64_C(0x00001000)
#define MTK_VCODEC_LARB2_PHYS         UINT64_C(0x1F002000)
#define MTK_VCODEC_LARB2_SIZE         UINT64_C(0x00001000)
#define MTK_VCODEC_MDP_RDMA0_PHYS     UINT64_C(0x1F003000)
#define MTK_VCODEC_MDP_RDMA0_SIZE     UINT64_C(0x00001000)
#define MTK_VCODEC_MDP_RSZ0_PHYS      UINT64_C(0x1F008000)
#define MTK_VCODEC_MDP_RSZ0_SIZE      UINT64_C(0x00001000)
#define MTK_VCODEC_MDP_WROT0_PHYS     UINT64_C(0x1F00A000)
#define MTK_VCODEC_MDP_WROT0_SIZE     UINT64_C(0x00001000)

#define MTK_VCODEC_VDEC_GIC_SPI       UINT32_C(458)  // 0x1CA
#define MTK_VCODEC_VENC_GIC_SPI       UINT32_C(342)  // 0x156
#define MTK_VCODEC_JPGENC_GIC_SPI     UINT32_C(343)  // 0x157

// ============================================================================
// 2. SPM Power Domains (VDEC, VENC, DISP) & infracfg_ao Bus Protection
// ============================================================================
#define MTK_VC_SPM_PWR_STATUS         UINT32_C(0x016C)
#define MTK_VC_SPM_PWR_STATUS_2ND     UINT32_C(0x0170)
#define MTK_VC_SPM_VDEC_PWR_CON       UINT32_C(0x0340)
#define MTK_VC_SPM_VENC_PWR_CON       UINT32_C(0x0348)
#define MTK_VC_SPM_DISP_PWR_CON       UINT32_C(0x0354)

#define MTK_VC_SPM_VDEC_STA_BIT       (UINT32_C(1) << 16)
#define MTK_VC_SPM_VENC_STA_BIT       (UINT32_C(1) << 18)
#define MTK_VC_SPM_DISP_STA_BIT       (UINT32_C(1) << 21)

#define MTK_VC_SPM_PWR_RST_B          (UINT32_C(1) << 0)
#define MTK_VC_SPM_PWR_ISO            (UINT32_C(1) << 1)
#define MTK_VC_SPM_PWR_ON             (UINT32_C(1) << 2)
#define MTK_VC_SPM_PWR_ON_2ND         (UINT32_C(1) << 3)
#define MTK_VC_SPM_PWR_CLK_DIS        (UINT32_C(1) << 4)
#define MTK_VC_SPM_SRAM_PDN           (UINT32_C(1) << 8)
#define MTK_VC_SPM_SRAM_ACK           (UINT32_C(1) << 12)

// infracfg_ao@10001000 bus protection (mt6789-pm-domains.h)
#define MTK_VC_INFRA_PROT_SET         UINT32_C(0x02D4)
#define MTK_VC_INFRA_PROT_CLR         UINT32_C(0x02D8)
#define MTK_VC_INFRA_PROT_STA         UINT32_C(0x02EC)
#define MTK_VC_VDEC_BP_STEP0          UINT32_C(0x01000000)
#define MTK_VC_VDEC_BP_STEP1          UINT32_C(0x02000000)
#define MTK_VC_VENC_BP_STEP0          UINT32_C(0x04000000)
#define MTK_VC_VENC_BP_STEP1          UINT32_C(0x08000000)

// ============================================================================
// 3. Clocks: topckgen@10000000, vdecsys@1602F000, vencsys@17000000, mdpsys@1F000000
// ============================================================================
#define MTK_VC_TOP_CLK_CFG_UPD0       UINT32_C(0x0004)
#define MTK_VC_TOP_CLK_CFG_UPD1       UINT32_C(0x0008)
#define MTK_VC_TOP_UPD0_MDP_BIT       (UINT32_C(1) << 5)
#define MTK_VC_TOP_UPD1_VENC_BIT      (UINT32_C(1) << 25)
#define MTK_VC_TOP_UPD1_VDEC_BIT      (UINT32_C(1) << 26)

// CLK_CFG_1 (0x0020): MDP_SEL [11:8], PDN b15 -> parent 3 = mainpll_d4_d2 (273 MHz, always-on)
#define MTK_VC_TOP_CLK_CFG_1          UINT32_C(0x0020)
#define MTK_VC_TOP_CLK_CFG_1_SET      UINT32_C(0x0024)
#define MTK_VC_TOP_CLK_CFG_1_CLR      UINT32_C(0x0028)
#define MTK_VC_TOP_MDP_SEL_SHIFT      8u
#define MTK_VC_TOP_MDP_SEL_MASK       (UINT32_C(0xF) << 8)
#define MTK_VC_TOP_MDP_PDN_BIT        (UINT32_C(1) << 15)
#define MTK_VC_TOP_MDP_PARENT_SAFE    UINT32_C(3)   // mainpll_d4_d2

// CLK_CFG_14 (0x00F0): VENC_SEL [3:0] PDN b7; VDEC_SEL [11:8] PDN b15
#define MTK_VC_TOP_CLK_CFG_14         UINT32_C(0x00F0)
#define MTK_VC_TOP_CLK_CFG_14_SET     UINT32_C(0x00F4)
#define MTK_VC_TOP_CLK_CFG_14_CLR     UINT32_C(0x00F8)
#define MTK_VC_TOP_VENC_SEL_MASK      UINT32_C(0xF)
#define MTK_VC_TOP_VENC_PDN_BIT       (UINT32_C(1) << 7)
#define MTK_VC_TOP_VENC_PARENT_SAFE   UINT32_C(4)   // mainpll_d4_d2
#define MTK_VC_TOP_VDEC_SEL_SHIFT     8u
#define MTK_VC_TOP_VDEC_SEL_MASK      (UINT32_C(0xF) << 8)
#define MTK_VC_TOP_VDEC_PDN_BIT       (UINT32_C(1) << 15)
#define MTK_VC_TOP_VDEC_PARENT_SAFE   UINT32_C(7)   // mainpll_d4_d2

// vdecsys@1602F000 (clk-mt6789-vdec.c: SET=0x0/0x8, CLR=0x4/0xC, inverted enable bits)
#define MTK_VDEC_GCON_CKEN_SET        UINT32_C(0x0000)  // b0 VDEC, b4 ACTIVE, b8 ENG
#define MTK_VDEC_GCON_CKEN_CLR        UINT32_C(0x0004)
#define MTK_VDEC_GCON_LARB_SET        UINT32_C(0x0008)  // b0 LARB1_CKEN
#define MTK_VDEC_GCON_LARB_CLR        UINT32_C(0x000C)
#define MTK_VDEC_GCON_SRAM_CFG        UINT32_C(0x0018)
#define MTK_VDEC_GCON_MINI_MDP        UINT32_C(0x0190)
#define MTK_VDEC_GCON_LAT_SET         UINT32_C(0x0200)
#define MTK_VDEC_GCON_LAT_CLR         UINT32_C(0x0204)
#define MTK_VDEC_GCON_ALL_CKEN        (UINT32_C(1) | (UINT32_C(1) << 4) | (UINT32_C(1) << 8))

// VDEC_SOC_GCON@1600F000
#define MTK_VDEC_SOC_GCON_CKEN        UINT32_C(0x0000)
#define MTK_VDEC_SOC_GCON_CTRL        UINT32_C(0x00F0)

// vencsys@17000000 (clk-mt6789-venc.c: STA=0x0, SET=0x4 enable, CLR=0x8 disable)
#define MTK_VENC_SYS_CG_STA           UINT32_C(0x0000)
#define MTK_VENC_SYS_CG_SET           UINT32_C(0x0004)
#define MTK_VENC_SYS_CG_CLR           UINT32_C(0x0008)
#define MTK_VENC_CG_LARB_BIT          (UINT32_C(1) << 0)
#define MTK_VENC_CG_VENC_BIT          (UINT32_C(1) << 4)
#define MTK_VENC_CG_JPGENC_BIT        (UINT32_C(1) << 8)
#define MTK_VENC_CG_GALS_BIT          (UINT32_C(1) << 28)
#define MTK_VENC_CG_ALL               (MTK_VENC_CG_LARB_BIT | MTK_VENC_CG_VENC_BIT | \
                                       MTK_VENC_CG_JPGENC_BIT | MTK_VENC_CG_GALS_BIT)

// mdpsys@1F000000 (clk-mt6789-mdp.c: active-low CG0 STA=0x100 SET=0x104 CLR=0x108)
#define MTK_MDP_SYS_CG0_STA           UINT32_C(0x0100)
#define MTK_MDP_SYS_CG0_SET           UINT32_C(0x0104)
#define MTK_MDP_SYS_CG0_CLR           UINT32_C(0x0108)
#define MTK_MDP_CG0_RDMA0_BIT         (UINT32_C(1) << 0)
#define MTK_MDP_CG0_SMI0_BIT          (UINT32_C(1) << 6)
#define MTK_MDP_CG0_APB_BIT           (UINT32_C(1) << 7)
#define MTK_MDP_CG0_WROT0_BIT         (UINT32_C(1) << 8)
#define MTK_MDP_CG0_RSZ0_BIT          (UINT32_C(1) << 9)
#define MTK_MDP_CG0_MUTEX0_BIT        (UINT32_C(1) << 11)
#define MTK_MDP_CG0_PIPE_MASK         (MTK_MDP_CG0_RDMA0_BIT | MTK_MDP_CG0_SMI0_BIT | \
                                       MTK_MDP_CG0_APB_BIT | MTK_MDP_CG0_WROT0_BIT | \
                                       MTK_MDP_CG0_RSZ0_BIT | MTK_MDP_CG0_MUTEX0_BIT)

// ============================================================================
// 4. SMI LARB2 / LARB4 / LARB7 (mtk-smi.c mtk_smi_larb_mt6789_ostd)
// ============================================================================
#define MTK_SMI_LARB_SW_FLAG          UINT32_C(0x0040)
#define MTK_SMI_LARB_SW_FLAG_1        UINT32_C(0x0001)
#define MTK_SMI_LARB_OSTDL_PORT(i)    (UINT32_C(0x0200) + (((uint32_t)(i) & 0x1Fu) << 2))
#define MTK_SMI_LARB_NONSEC_CON(i)    (UINT32_C(0x0380) + (((uint32_t)(i) & 0x1Fu) << 2))
#define MTK_SMI_F_MMU_EN              (UINT32_C(1) << 0)

#define MTK_LARB2_PORT_COUNT          5u
#define MTK_LARB4_PORT_COUNT          14u
#define MTK_LARB7_PORT_COUNT          13u

static const uint8_t kMtkLarb2Ostd[MTK_LARB2_PORT_COUNT] = {
    0x06u, 0x06u, 0x06u, 0x06u, 0x01u
};
static const uint8_t kMtkLarb4Ostd[MTK_LARB4_PORT_COUNT] = {
    0x28u, 0x01u, 0x0Cu, 0x01u, 0x01u, 0x01u, 0x01u,
    0x01u, 0x01u, 0x02u, 0x18u, 0x01u, 0x02u, 0x02u
};
static const uint8_t kMtkLarb7Ostd[MTK_LARB7_PORT_COUNT] = {
    0x01u, 0x03u, 0x01u, 0x01u, 0x01u, 0x03u, 0x02u,
    0x0Du, 0x07u, 0x05u, 0x03u, 0x01u, 0x05u
};

// ============================================================================
// 5. Direct-MMIO VDEC (0x16020000, size 0xA000) Sub-Blocks & Registers
// ============================================================================
#define MTK_VDEC_VLD_OFF              UINT32_C(0x0000)
#define MTK_VDEC_VLD_TOP_OFF          UINT32_C(0x0800)
#define MTK_VDEC_MC_OFF               UINT32_C(0x1000)
#define MTK_VDEC_AVC_VLD_OFF          UINT32_C(0x2000)
#define MTK_VDEC_MV_OFF               UINT32_C(0x3000)
#define MTK_VDEC_PP_OFF               UINT32_C(0x4000)
#define MTK_VDEC_MISC_OFF             UINT32_C(0x5000)
#define MTK_VDEC_VP8_VLD2_OFF         UINT32_C(0x6800)
#define MTK_VDEC_VP8_VLD_OFF          UINT32_C(0x7800)
#define MTK_VDEC_HEVC_VLD_OFF         UINT32_C(0x8000)
#define MTK_VDEC_VP9_VLD_OFF          UINT32_C(0x8400)
#define MTK_VDEC_UFO_OFF              UINT32_C(0x9800)

// VDEC_VLD (0x0000)
#define MTK_VDEC_VLD_RPTR             UINT32_C(0x00B0)
#define MTK_VDEC_VLD_VSTART           UINT32_C(0x00B4)
#define MTK_VDEC_VLD_VEND             UINT32_C(0x00B8)
#define MTK_VDEC_VLD_FETCH_CFG        UINT32_C(0x00C0)
#define MTK_VDEC_VLD_INPUT_STATUS     UINT32_C(0x00F4)
#define MTK_VDEC_VLD_SOFT_RESET       UINT32_C(0x0108)
#define MTK_VDEC_VLD_WPTR             UINT32_C(0x0110)

// VDEC_VLD_TOP (0x0800)
#define MTK_VDEC_VLDTOP_PIC_CFG       UINT32_C(0x005C)
#define MTK_VDEC_VLDTOP_PIC_MB_SIZE   UINT32_C(0x0068)

// VDEC_MC (0x1000)
#define MTK_VDEC_MC_PIC_WIDTH         UINT32_C(0x0208)
#define MTK_VDEC_MC_PIC_HEIGHT        UINT32_C(0x020C)
#define MTK_VDEC_MC_PP_ENABLE         UINT32_C(0x0220)
#define MTK_VDEC_MC_PP_Y_ADDR         UINT32_C(0x0224)
#define MTK_VDEC_MC_PP_C_ADDR         UINT32_C(0x0228)
#define MTK_VDEC_MC_PP_MB_WIDTH       UINT32_C(0x022C)
#define MTK_VDEC_MC_PP_OUT_ENABLE     UINT32_C(0x0250)
#define MTK_VDEC_MC_PP_X_END          UINT32_C(0x0260)
#define MTK_VDEC_MC_PP_Y_END          UINT32_C(0x0264)
#define MTK_VDEC_MC_UFO_EN            UINT32_C(0x057C)
#define MTK_VDEC_MC_MV_PRED_ADDR      UINT32_C(0x0A20)
#define MTK_VDEC_MC_PP_WRAP_ADDR      UINT32_C(0x0A24)

// VDEC_AVC_VLD (0x2000)
#define MTK_VDEC_AVCVLD_CFG           UINT32_C(0x0084)
#define MTK_VDEC_AVCVLD_TRIG          UINT32_C(0x028C)

// VDEC_MISC (0x5000)
#define MTK_VDEC_MISC_GCON            UINT32_C(0x0000)
#define MTK_VDEC_MISC_CTRL            UINT32_C(0x0004)
#define MTK_VDEC_MISC_SRAM_EN         UINT32_C(0x0084)
#define MTK_VDEC_MISC_IRQ_STATUS      UINT32_C(0x00A4)
#define MTK_VDEC_MISC_IRQ_BIT_DONE    (UINT32_C(1) << 16)
#define MTK_VDEC_MISC_IRQ_CLR_SET     UINT32_C(0x0011)
#define MTK_VDEC_MISC_IRQ_CLR_BIT     UINT32_C(0x0010)
#define MTK_VDEC_MISC_CRC_CFG         UINT32_C(0x00C8)
#define MTK_VDEC_MISC_BUS_CFG         UINT32_C(0x00CC)
#define MTK_VDEC_MISC_LAT_CFG         UINT32_C(0x00EC)
#define MTK_VDEC_MISC_PP_EN           UINT32_C(0x00F0)
#define MTK_VDEC_MISC_RESET_CTRL      UINT32_C(0x00F4)
#define MTK_VDEC_MISC_DCM_CFG         UINT32_C(0x0160)
#define MTK_VDEC_MISC_ERR_MASK        UINT32_C(0x0178)
#define MTK_VDEC_MISC_ERR_STATUS      UINT32_C(0x019C)

// VDEC_VP8_VLD (0x7800) / VDEC_HEVC_VLD (0x8000)
#define MTK_VDEC_VP8VLD_ENABLE        UINT32_C(0x00A4)
#define MTK_VDEC_VP8VLD_TRIG          UINT32_C(0x00B8)
#define MTK_VDEC_HEVCVLD_CFG          UINT32_C(0x0084)
#define MTK_VDEC_HEVCVLD_TRIG         UINT32_C(0x00A8)

// ============================================================================
// 6. Direct-MMIO VENC (0x17020000) & JPGENC (0x17030000) Registers
// ============================================================================
#define MTK_VENC_HW_MODE_SEL          UINT32_C(0x0000)
#define MTK_VENC_ENC_CFG0             UINT32_C(0x0004)
#define MTK_VENC_ENC_CFG1             UINT32_C(0x0008)
#define MTK_VENC_PIC_CTRL             UINT32_C(0x0010)
#define MTK_VENC_PIC_MB_SIZE          UINT32_C(0x0024)
#define MTK_VENC_SRC_CFG              UINT32_C(0x0028)
#define MTK_VENC_PIC_MB_NUM           UINT32_C(0x002C)
#define MTK_VENC_PROFILE_LEVEL        UINT32_C(0x0030)
#define MTK_VENC_RC_BITRATE           UINT32_C(0x0048)
#define MTK_VENC_TRIGGER              UINT32_C(0x0058)
#define MTK_VENC_IRQ_STATUS           UINT32_C(0x005C)
#define MTK_VENC_IRQ_ACK              UINT32_C(0x0060)
#define MTK_VENC_BS_ADDR              UINT32_C(0x0064)
#define MTK_VENC_BS_SIZE              UINT32_C(0x0068)
#define MTK_VENC_SRC_Y_ADDR           UINT32_C(0x006C)
#define MTK_VENC_SRC_U_ADDR           UINT32_C(0x0070)
#define MTK_VENC_REC_LUMA_ADDR        UINT32_C(0x0074)
#define MTK_VENC_REC_CHROMA_ADDR      UINT32_C(0x0078)
#define MTK_VENC_RCPU_CODE_ADDR       UINT32_C(0x008C)
#define MTK_VENC_RCPU_INFO_ADDR       UINT32_C(0x0090)
#define MTK_VENC_SRC_V_ADDR           UINT32_C(0x0094)
#define MTK_VENC_BS_BYTE_CNT          UINT32_C(0x0098)
#define MTK_VENC_IRQ_ENABLE           UINT32_C(0x00A4)
#define MTK_VENC_SW_RESET             UINT32_C(0x00A8)
#define MTK_VENC_CLOCK_GATE           UINT32_C(0x00EC)
#define MTK_VENC_RGB_CSC_CFG          UINT32_C(0x0144)
#define MTK_VENC_GCE_CTRL             UINT32_C(0x1030)

#define MTK_VENC_TRIG_SPS             (UINT32_C(1) << 0)
#define MTK_VENC_TRIG_PPS             (UINT32_C(1) << 1)
#define MTK_VENC_TRIG_FRAME           (UINT32_C(1) << 2)
#define MTK_VENC_TRIG_VPS             (UINT32_C(1) << 5)
#define MTK_VENC_IRQ_FRAME_DONE       (UINT32_C(1) << 2)
#define MTK_VENC_IRQ_EN_H264          UINT32_C(0x0000003F)
#define MTK_VENC_IRQ_EN_HEVC          UINT32_C(0x000000BF)
#define MTK_VENC_SCAN_NV12            UINT32_C(0)
#define MTK_VENC_SCAN_I420            UINT32_C(3)
#define MTK_VENC_SCAN_NV21            UINT32_C(4)

// JPGENC@17030000 (mtk_jpeg_enc_hw.h)
#define MTK_JPGENC_RSTB               UINT32_C(0x0100)
#define MTK_JPGENC_CTRL               UINT32_C(0x0104)
#define MTK_JPGENC_QUALITY            UINT32_C(0x0108)
#define MTK_JPGENC_BLK_NUM            UINT32_C(0x010C)
#define MTK_JPGENC_BLK_CNT            UINT32_C(0x0110)
#define MTK_JPGENC_INT_STS            UINT32_C(0x011C)
#define MTK_JPGENC_DST_ADDR0          UINT32_C(0x0120)
#define MTK_JPGENC_DMA_ADDR0          UINT32_C(0x0124)
#define MTK_JPGENC_CTRL_ENABLE        (UINT32_C(1) << 0)
#define MTK_JPGENC_CTRL_INT_EN        (UINT32_C(1) << 2)
#define MTK_JPGENC_CTRL_NV12          (UINT32_C(2) << 3)
#define MTK_JPGENC_CTRL_FILE_FMT      (UINT32_C(1) << 5)
#define MTK_JPGENC_INT_DONE           (UINT32_C(1) << 0)

// ============================================================================
// 7. MDP3 Pipeline Registers (RDMA0, RSZ0, WROT0, MUTEX)
// ============================================================================
#define MTK_MDP_RDMA_EN               UINT32_C(0x0000)
#define MTK_MDP_RDMA_RESET            UINT32_C(0x0008)
#define MTK_MDP_RDMA_SRC_CON          UINT32_C(0x0030)
#define MTK_MDP_RDMA_MF_BKGD_BYTE     UINT32_C(0x0060)
#define MTK_MDP_RDMA_MF_BKGD_PXL      UINT32_C(0x0068)
#define MTK_MDP_RDMA_MF_SRC_SIZE      UINT32_C(0x0070)
#define MTK_MDP_RDMA_MF_CLIP_SIZE     UINT32_C(0x0078)
#define MTK_MDP_RDMA_SF_BKGD_BYTE     UINT32_C(0x0090)
#define MTK_MDP_RDMA_TRANSFORM_0      UINT32_C(0x0200)
#define MTK_MDP_RDMA_SRC_BASE_0       UINT32_C(0x0F00)
#define MTK_MDP_RDMA_SRC_BASE_1       UINT32_C(0x0F08)
#define MTK_MDP_RDMA_SRC_BASE_2       UINT32_C(0x0F10)

#define MTK_MDP_RDMA_FMT_BGRA8888     UINT32_C(0x00000002)
#define MTK_MDP_RDMA_FMT_NV12         UINT32_C(0x0000000C)
#define MTK_MDP_RDMA_XFORM_TRANS_EN   (UINT32_C(1) << 16)
#define MTK_MDP_RDMA_XFORM_BT601_Y2R  (UINT32_C(6) << 24)
#define MTK_MDP_RDMA_XFORM_BT709_Y2R  (UINT32_C(7) << 24)

#define MTK_MDP_PRZ_ENABLE            UINT32_C(0x0000)
#define MTK_MDP_PRZ_CONTROL_1         UINT32_C(0x0004)
#define MTK_MDP_PRZ_CONTROL_2         UINT32_C(0x0008)
#define MTK_MDP_PRZ_INPUT_IMAGE       UINT32_C(0x0010)
#define MTK_MDP_PRZ_OUTPUT_IMAGE      UINT32_C(0x0014)
#define MTK_MDP_PRZ_HORIZ_STEP        UINT32_C(0x0018)
#define MTK_MDP_PRZ_VERT_STEP         UINT32_C(0x001C)

#define MTK_MDP_WROT_VIDO_CTRL        UINT32_C(0x0000)
#define MTK_MDP_WROT_SOFT_RST         UINT32_C(0x0010)
#define MTK_MDP_WROT_SOFT_RST_STAT    UINT32_C(0x0014)
#define MTK_MDP_WROT_TAR_SIZE         UINT32_C(0x0024)
#define MTK_MDP_WROT_STRIDE           UINT32_C(0x0030)
#define MTK_MDP_WROT_STRIDE_C         UINT32_C(0x003C)
#define MTK_MDP_WROT_DITHER           UINT32_C(0x0054)
#define MTK_MDP_WROT_RSV_1            UINT32_C(0x0070)
#define MTK_MDP_WROT_IN_SIZE          UINT32_C(0x0078)
#define MTK_MDP_WROT_ROT_EN           UINT32_C(0x007C)
#define MTK_MDP_WROT_MAT_CTRL         UINT32_C(0x0084)
#define MTK_MDP_WROT_BASE_ADDR        UINT32_C(0x0F00)
#define MTK_MDP_WROT_BASE_ADDR_C      UINT32_C(0x0F04)
#define MTK_MDP_WROT_BASE_ADDR_V      UINT32_C(0x0F08)

#define MTK_MDP_WROT_FMT_BGRA8888     UINT32_C(0x00000002)
#define MTK_MDP_WROT_FMT_NV12         UINT32_C(0x0000000C)
#define MTK_MDP_WROT_ALPHA_OPAQUE     UINT32_C(0xFF000000)

#define MTK_MDP_MUTEX_EN(n)           (UINT32_C(0x0020) + UINT32_C(0x20) * (uint32_t)(n))
#define MTK_MDP_MUTEX_MOD0(n)         (UINT32_C(0x0030) + UINT32_C(0x20) * (uint32_t)(n))

// ============================================================================
// 8. Codec Enums, Error Codes & Hardware Context
// ============================================================================
#define MTK_VCODEC_MIN_W              UINT32_C(16)
#define MTK_VCODEC_MIN_H              UINT32_C(16)
#define MTK_VCODEC_MAX_W              UINT32_C(2560)
#define MTK_VCODEC_MAX_H              UINT32_C(1440)
#define MTK_MDP_MAX_DIM               UINT32_C(4096)

enum MtkVcodecCodec {
    MTK_VCODEC_CODEC_H264   = 0,
    MTK_VCODEC_CODEC_HEVC   = 1,
    MTK_VCODEC_CODEC_VP8    = 2,
    MTK_VCODEC_CODEC_VP9    = 3,
    MTK_VCODEC_CODEC_JPEG   = 4
};

enum MtkVcodecPixelFmt {
    MTK_VCODEC_FMT_NV12     = 0,
    MTK_VCODEC_FMT_MM21     = 1,
    MTK_VCODEC_FMT_BGRA8888 = 2
};

enum MtkVcodecError {
    MTK_VCODEC_OK           = 0,
    MTK_VCODEC_ERR_INVAL    = -1,
    MTK_VCODEC_ERR_NO_HW    = -2,   // 0xFFFFFFFF MMIO (QEMU / non-MTK)
    MTK_VCODEC_ERR_SPM_TMO  = -3,   // SPM power domain or bus-prot timeout
    MTK_VCODEC_ERR_DISP_OFF = -4,   // POWER_DOMAIN_DISP off (MDP inaccessible)
    MTK_VCODEC_ERR_RESET    = -5,   // VDEC/VENC/MDP reset timeout
    MTK_VCODEC_ERR_IRQ_TMO  = -6,   // Job completion timeout
    MTK_VCODEC_ERR_SELFTEST = -7
};

typedef struct MtkVcodecOps {
    void *ctx;
    uint32_t (*read32)(void *ctx, unsigned region, uint32_t off);
    void (*write32)(void *ctx, unsigned region, uint32_t off, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    uint64_t (*now_us)(void *ctx);
} MtkVcodecOps;

typedef struct MtkVdecSliceParams {
    uint32_t codec;         // MtkVcodecCodec (H264/HEVC/VP8/VP9)
    uint32_t width;
    uint32_t height;
    uint64_t bs_phys;       // Bitstream physical address (64-byte aligned, <= 32-bit)
    uint32_t bs_size;
    uint64_t y_phys;        // Output Y physical address
    uint64_t uv_phys;       // Output UV physical address
    uint64_t mv_phys;       // Optional MV pred buffer phys
    uint64_t wrap_phys;     // Optional PP wrap buffer phys
} MtkVdecSliceParams;

typedef struct MtkVencFrameParams {
    uint32_t codec;         // H264 / HEVC / JPEG
    uint32_t width;
    uint32_t height;
    uint32_t bitrate_bps;
    uint32_t scan_type;     // MTK_VENC_SCAN_{NV12,I420,NV21}
    uint64_t src_y_phys;
    uint64_t src_u_phys;
    uint64_t src_v_phys;
    uint64_t dst_bs_phys;
    uint32_t dst_bs_size;
    uint64_t rec_y_phys;
    uint64_t rec_c_phys;
    uint64_t rcpu_code_phys;
    uint64_t rcpu_info_phys;
} MtkVencFrameParams;

typedef struct MtkMdpCscScaleParams {
    uint32_t src_fmt;       // MTK_VCODEC_FMT_NV12 or BGRA8888
    uint32_t dst_fmt;       // MTK_VCODEC_FMT_BGRA8888 or NV12
    uint32_t src_w;
    uint32_t src_h;
    uint32_t src_y_stride;
    uint32_t src_uv_stride;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t dst_stride;
    uint64_t src_y_phys;
    uint64_t src_uv_phys;
    uint64_t dst_phys;
    uint64_t dst_uv_phys;
    bool bt709;             // false = BT.601, true = BT.709
} MtkMdpCscScaleParams;

typedef struct MtkVcodecHw {
    MtkVcodecOps ops;
    bool vdec_powered;
    bool venc_powered;
    bool mdp_ready;
    uint32_t selftest_mask;  // bit0=VDEC, bit1=VENC, bit2=JPGENC, bit3=MDP
    uint32_t last_vdec_irq;
    uint32_t last_vdec_err;
    uint32_t last_venc_irq;
} MtkVcodecHw;

// ============================================================================
// 9. Low-Level MMIO Helpers & Strict QEMU Dead-Bus Guard
// ============================================================================
static inline uint32_t mtk_vc_r32(const MtkVcodecHw *hw, unsigned region, uint32_t off) {
    return hw->ops.read32(hw->ops.ctx, region, off);
}

static inline void mtk_vc_w32(const MtkVcodecHw *hw, unsigned region, uint32_t off, uint32_t v) {
    hw->ops.write32(hw->ops.ctx, region, off, v);
}

static inline void mtk_vc_rmw32(const MtkVcodecHw *hw, unsigned region, uint32_t off,
                                uint32_t clr_mask, uint32_t set_mask) {
    const uint32_t cur = mtk_vc_r32(hw, region, off);
    mtk_vc_w32(hw, region, off, (cur & ~clr_mask) | set_mask);
}

static inline void mtk_vc_delay(const MtkVcodecHw *hw, uint32_t us) {
    if (hw->ops.delay_us && us > 0u) {
        hw->ops.delay_us(hw->ops.ctx, us);
    }
}

static inline uint64_t mtk_vc_now_us(const MtkVcodecHw *hw) {
    return hw->ops.now_us ? hw->ops.now_us(hw->ops.ctx) : UINT64_C(0);
}

static inline bool mtk_vc_ops_valid(const MtkVcodecHw *hw) {
    return hw != NULL && hw->ops.read32 != NULL && hw->ops.write32 != NULL &&
           hw->ops.now_us != NULL;
}

static inline void mtk_vcodec_hw_init_struct(MtkVcodecHw *hw, MtkVcodecOps ops) {
    if (!hw) {
        return;
    }
    memset(hw, 0, sizeof(*hw));
    hw->ops = ops;
}

// Strict read-only QEMU / non-MT6789 guard before ANY MMIO write:
// rejects BOTH 0xFFFFFFFF and QEMU virt's 0x00000000 VIRT_PCIE_MMIO reads
// (on real MT6789, SPM PWR_STATUS always has active domains e.g. DISP BIT(21)).
static inline bool mtk_vcodec_hw_present(const MtkVcodecHw *hw) {
    if (!mtk_vc_ops_valid(hw)) {
        return false;
    }
    const uint32_t pwr = mtk_vc_r32(hw, MTK_VCODEC_REG_SPM, MTK_VC_SPM_PWR_STATUS);
    if (pwr == UINT32_C(0x00000000) || pwr == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    const uint32_t cfg14 = mtk_vc_r32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_14);
    if (cfg14 == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    return true;
}

static inline bool mtk_vc_poll_eq(const MtkVcodecHw *hw, unsigned region, uint32_t off,
                                  uint32_t mask, uint32_t expected, uint32_t timeout_us) {
    const uint64_t deadline = mtk_vc_now_us(hw) + (uint64_t)timeout_us;
    for (;;) {
        const uint32_t v = mtk_vc_r32(hw, region, off);
        if (v == UINT32_C(0xFFFFFFFF)) {
            return false;
        }
        if ((v & mask) == expected) {
            return true;
        }
        if (mtk_vc_now_us(hw) >= deadline) {
            return false;
        }
        mtk_vc_delay(hw, 10u);
    }
}

static inline void mtk_vc_configure_larb(const MtkVcodecHw *hw, unsigned larb_region,
                                         const uint8_t *ostd, uint32_t port_count,
                                         bool disable_mmu) {
    mtk_vc_w32(hw, larb_region, MTK_SMI_LARB_SW_FLAG, MTK_SMI_LARB_SW_FLAG_1);
    for (uint32_t i = 0u; i < port_count; ++i) {
        mtk_vc_w32(hw, larb_region, MTK_SMI_LARB_OSTDL_PORT(i), (uint32_t)ostd[i]);
        if (disable_mmu) {
            mtk_vc_rmw32(hw, larb_region, MTK_SMI_LARB_NONSEC_CON(i), MTK_SMI_F_MMU_EN, 0u);
        }
    }
}

// ============================================================================
// 10. SPM Power-On / Power-Off (VDEC & VENC) + MDP Clock Setup
// ============================================================================
static inline int mtk_vc_spm_domain_on(const MtkVcodecHw *hw, uint32_t ctl_off,
                                       uint32_t sta_bit, uint32_t bp0, uint32_t bp1) {
    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, 0u, MTK_VC_SPM_PWR_ON);
    if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_SPM, MTK_VC_SPM_PWR_STATUS, sta_bit, sta_bit, 5000u)) {
        return MTK_VCODEC_ERR_SPM_TMO;
    }
    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, 0u, MTK_VC_SPM_PWR_ON_2ND);
    if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_SPM, MTK_VC_SPM_PWR_STATUS_2ND, sta_bit, sta_bit, 5000u)) {
        return MTK_VCODEC_ERR_SPM_TMO;
    }
    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, MTK_VC_SPM_PWR_CLK_DIS, 0u);
    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, MTK_VC_SPM_PWR_ISO, 0u);
    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, 0u, MTK_VC_SPM_PWR_RST_B);

    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, MTK_VC_SPM_SRAM_PDN, 0u);
    if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_SPM, ctl_off, MTK_VC_SPM_SRAM_ACK, 0u, 5000u)) {
        return MTK_VCODEC_ERR_SPM_TMO;
    }

    // Release infracfg_ao bus protection in reverse order (step 1 then step 0,
    // matching mtk-pm-domains.c scpsys_bus_protect_disable with BUS_PROT_WR_IGN).
    mtk_vc_w32(hw, MTK_VCODEC_REG_INFRA_AO, MTK_VC_INFRA_PROT_CLR, bp1);
    mtk_vc_w32(hw, MTK_VCODEC_REG_INFRA_AO, MTK_VC_INFRA_PROT_CLR, bp0);
    mtk_vc_delay(hw, 20u);
    return MTK_VCODEC_OK;
}

static inline int mtk_vc_spm_domain_off(const MtkVcodecHw *hw, uint32_t ctl_off,
                                        uint32_t sta_bit, uint32_t bp0, uint32_t bp1) {
    // Assert infracfg_ao bus protection step 0 then step 1 and wait for ack.
    mtk_vc_w32(hw, MTK_VCODEC_REG_INFRA_AO, MTK_VC_INFRA_PROT_SET, bp0);
    if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_INFRA_AO, MTK_VC_INFRA_PROT_STA, bp0, bp0, 5000u)) {
        return MTK_VCODEC_ERR_SPM_TMO;
    }
    mtk_vc_w32(hw, MTK_VCODEC_REG_INFRA_AO, MTK_VC_INFRA_PROT_SET, bp1);
    if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_INFRA_AO, MTK_VC_INFRA_PROT_STA, bp1, bp1, 5000u)) {
        return MTK_VCODEC_ERR_SPM_TMO;
    }

    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, 0u, MTK_VC_SPM_SRAM_PDN);
    if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_SPM, ctl_off, MTK_VC_SPM_SRAM_ACK,
                        MTK_VC_SPM_SRAM_ACK, 5000u)) {
        return MTK_VCODEC_ERR_SPM_TMO;
    }
    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, 0u, MTK_VC_SPM_PWR_ISO);
    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, 0u, MTK_VC_SPM_PWR_CLK_DIS);
    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off, MTK_VC_SPM_PWR_RST_B, 0u);
    mtk_vc_rmw32(hw, MTK_VCODEC_REG_SPM, ctl_off,
                 MTK_VC_SPM_PWR_ON | MTK_VC_SPM_PWR_ON_2ND, 0u);
    if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_SPM, MTK_VC_SPM_PWR_STATUS, sta_bit, 0u, 5000u)) {
        return MTK_VCODEC_ERR_SPM_TMO;
    }
    return MTK_VCODEC_OK;
}

static inline int mtk_vdec_power_on(MtkVcodecHw *hw) {
    if (!mtk_vcodec_hw_present(hw)) {
        return MTK_VCODEC_ERR_NO_HW;
    }
    if (hw->vdec_powered) {
        return MTK_VCODEC_OK;
    }
    // Ungate CLK_TOP_VDEC_SEL -> always-on mainpll_d4_d2 (index 7).
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_14_CLR,
               MTK_VC_TOP_VDEC_SEL_MASK | MTK_VC_TOP_VDEC_PDN_BIT);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_14_SET,
               MTK_VC_TOP_VDEC_PARENT_SAFE << MTK_VC_TOP_VDEC_SEL_SHIFT);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_UPD1, MTK_VC_TOP_UPD1_VDEC_BIT);

    const int rc = mtk_vc_spm_domain_on(hw, MTK_VC_SPM_VDEC_PWR_CON, MTK_VC_SPM_VDEC_STA_BIT,
                                        MTK_VC_VDEC_BP_STEP0, MTK_VC_VDEC_BP_STEP1);
    if (rc != MTK_VCODEC_OK) {
        return rc;
    }

    // Enable vdecsys & VDEC_SOC_GCON clock gates + configure SMI LARB4.
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDECSYS, MTK_VDEC_GCON_LARB_SET, UINT32_C(1));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDECSYS, MTK_VDEC_GCON_CKEN_SET, MTK_VDEC_GCON_ALL_CKEN);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_SOC_GCON, MTK_VDEC_SOC_GCON_CKEN, UINT32_C(1));
    mtk_vc_configure_larb(hw, MTK_VCODEC_REG_LARB4, kMtkLarb4Ostd, MTK_LARB4_PORT_COUNT, true);
    hw->vdec_powered = true;
    return MTK_VCODEC_OK;
}

static inline int mtk_vdec_power_off(MtkVcodecHw *hw) {
    if (!mtk_vc_ops_valid(hw)) {
        return MTK_VCODEC_ERR_INVAL;
    }
    if (!hw->vdec_powered) {
        return MTK_VCODEC_OK;
    }
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDECSYS, MTK_VDEC_GCON_CKEN_CLR, MTK_VDEC_GCON_ALL_CKEN);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDECSYS, MTK_VDEC_GCON_LARB_CLR, UINT32_C(1));
    const int rc = mtk_vc_spm_domain_off(hw, MTK_VC_SPM_VDEC_PWR_CON, MTK_VC_SPM_VDEC_STA_BIT,
                                         MTK_VC_VDEC_BP_STEP0, MTK_VC_VDEC_BP_STEP1);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_14_SET, MTK_VC_TOP_VDEC_PDN_BIT);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_UPD1, MTK_VC_TOP_UPD1_VDEC_BIT);
    hw->vdec_powered = false;
    return rc;
}

static inline int mtk_venc_power_on(MtkVcodecHw *hw) {
    if (!mtk_vcodec_hw_present(hw)) {
        return MTK_VCODEC_ERR_NO_HW;
    }
    if (hw->venc_powered) {
        return MTK_VCODEC_OK;
    }
    // Ungate CLK_TOP_VENC_SEL -> always-on mainpll_d4_d2 (index 4).
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_14_CLR,
               MTK_VC_TOP_VENC_SEL_MASK | MTK_VC_TOP_VENC_PDN_BIT);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_14_SET, MTK_VC_TOP_VENC_PARENT_SAFE);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_UPD1, MTK_VC_TOP_UPD1_VENC_BIT);

    const int rc = mtk_vc_spm_domain_on(hw, MTK_VC_SPM_VENC_PWR_CON, MTK_VC_SPM_VENC_STA_BIT,
                                        MTK_VC_VENC_BP_STEP0, MTK_VC_VENC_BP_STEP1);
    if (rc != MTK_VCODEC_OK) {
        return rc;
    }
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENCSYS, MTK_VENC_SYS_CG_SET, MTK_VENC_CG_ALL);
    mtk_vc_configure_larb(hw, MTK_VCODEC_REG_LARB7, kMtkLarb7Ostd, MTK_LARB7_PORT_COUNT, true);
    hw->venc_powered = true;
    return MTK_VCODEC_OK;
}

static inline int mtk_venc_power_off(MtkVcodecHw *hw) {
    if (!mtk_vc_ops_valid(hw)) {
        return MTK_VCODEC_ERR_INVAL;
    }
    if (!hw->venc_powered) {
        return MTK_VCODEC_OK;
    }
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENCSYS, MTK_VENC_SYS_CG_CLR, MTK_VENC_CG_ALL);
    const int rc = mtk_vc_spm_domain_off(hw, MTK_VC_SPM_VENC_PWR_CON, MTK_VC_SPM_VENC_STA_BIT,
                                         MTK_VC_VENC_BP_STEP0, MTK_VC_VENC_BP_STEP1);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_14_SET, MTK_VC_TOP_VENC_PDN_BIT);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_UPD1, MTK_VC_TOP_UPD1_VENC_BIT);
    hw->venc_powered = false;
    return rc;
}

static inline int mtk_mdp_enable_clocks(MtkVcodecHw *hw) {
    if (!mtk_vcodec_hw_present(hw)) {
        return MTK_VCODEC_ERR_NO_HW;
    }
    // mdpsys shares POWER_DOMAIN_DISP (already powered on by LK/display); never touch if OFF.
    const uint32_t pwr = mtk_vc_r32(hw, MTK_VCODEC_REG_SPM, MTK_VC_SPM_PWR_STATUS);
    if ((pwr & MTK_VC_SPM_DISP_STA_BIT) == 0u) {
        return MTK_VCODEC_ERR_DISP_OFF;
    }
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_1_CLR,
               MTK_VC_TOP_MDP_SEL_MASK | MTK_VC_TOP_MDP_PDN_BIT);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_1_SET,
               MTK_VC_TOP_MDP_PARENT_SAFE << MTK_VC_TOP_MDP_SEL_SHIFT);
    mtk_vc_w32(hw, MTK_VCODEC_REG_TOPCKGEN, MTK_VC_TOP_CLK_CFG_UPD0, MTK_VC_TOP_UPD0_MDP_BIT);

    mtk_vc_w32(hw, MTK_VCODEC_REG_MDPSYS, MTK_MDP_SYS_CG0_CLR, MTK_MDP_CG0_PIPE_MASK);
    mtk_vc_configure_larb(hw, MTK_VCODEC_REG_LARB2, kMtkLarb2Ostd, MTK_LARB2_PORT_COUNT, true);
    hw->mdp_ready = true;
    return MTK_VCODEC_OK;
}

// ============================================================================
// 11. Direct-MMIO VDEC Engine (H.264 / HEVC / VP8 / VP9) & IRQ Clear
// ============================================================================
static inline uint32_t mtk_vdec_ack_irq(MtkVcodecHw *hw) {
    const uint32_t sta = mtk_vc_r32(hw, MTK_VCODEC_REG_VDEC_CORE,
                                    MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_IRQ_STATUS);
    hw->last_vdec_irq = sta;
    if ((sta & MTK_VDEC_MISC_IRQ_BIT_DONE) != 0u) {
        // Exact MT6789 VDEC IRQ clear handshake (mt6789_vdec_drv.c:282-286).
        mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE,
                   MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_IRQ_STATUS,
                   sta | MTK_VDEC_MISC_IRQ_CLR_SET);
        const uint32_t mid = mtk_vc_r32(hw, MTK_VCODEC_REG_VDEC_CORE,
                                        MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_IRQ_STATUS);
        mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE,
                   MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_IRQ_STATUS,
                   mid & ~MTK_VDEC_MISC_IRQ_CLR_BIT);
    }
    return sta;
}

static inline int mtk_vdec_hw_reset(MtkVcodecHw *hw) {
    if (!hw || !hw->vdec_powered) {
        return MTK_VCODEC_ERR_NO_HW;
    }
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_RESET_CTRL, 0u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_VLD_OFF + MTK_VDEC_VLD_SOFT_RESET, 0x101u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_SRAM_EN, 2u);
    const uint32_t gcon = mtk_vc_r32(hw, MTK_VCODEC_REG_VDEC_CORE,
                                     MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_GCON);
    if (gcon == UINT32_C(0xFFFFFFFF)) {
        return MTK_VCODEC_ERR_NO_HW;
    }
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_GCON,
               (gcon & UINT32_C(0xFFC00000)) | UINT32_C(0x00801FF0));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_CRC_CFG, 0xFFF7u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_BUS_CFG,
               UINT32_C(0x51E30182));  // UFO disabled
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_ERR_MASK,
               UINT32_C(0xFFFFFE60));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_SRAM_EN, 2u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_VLD_OFF + MTK_VDEC_VLD_SOFT_RESET, 0u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_LAT_CFG, 1u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_CTRL, 0x10u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_DCM_CFG,
               UINT32_C(0x0065FF10));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_UFO_EN, 0u);
    return MTK_VCODEC_OK;
}

static inline int mtk_vdec_program_slice(MtkVcodecHw *hw, const MtkVdecSliceParams *p) {
    if (!hw || !hw->vdec_powered || !p) {
        return MTK_VCODEC_ERR_INVAL;
    }
    if (p->width < MTK_VCODEC_MIN_W || p->width > MTK_VCODEC_MAX_W ||
        p->height < MTK_VCODEC_MIN_H || p->height > MTK_VCODEC_MAX_H ||
        p->bs_size == 0u || p->bs_phys == 0u || p->y_phys == 0u || p->uv_phys == 0u) {
        return MTK_VCODEC_ERR_INVAL;
    }
    if ((p->bs_phys >> 32) != 0u || (p->y_phys >> 32) != 0u || (p->uv_phys >> 32) != 0u) {
        return MTK_VCODEC_ERR_INVAL;  // Direct-phys VDEC DMA requires 32-bit addresses
    }

    const int rst_rc = mtk_vdec_hw_reset(hw);
    if (rst_rc != MTK_VCODEC_OK) {
        return rst_rc;
    }

    const uint32_t align_w = (p->width + 15u) & ~15u;
    const uint32_t align_h = (p->height + 31u) & ~31u;
    const uint32_t mb_w = align_w >> 4;
    const uint32_t mb_h = (p->height + 15u) >> 4;

    // Bitstream ring addresses (VSTART/VEND store phys >> 6).
    const uint32_t bs_start = (uint32_t)p->bs_phys;
    const uint32_t bs_end = bs_start + ((p->bs_size + 63u) & ~63u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_VLD_OFF + MTK_VDEC_VLD_FETCH_CFG, 0x40000u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_VLD_OFF + MTK_VDEC_VLD_VSTART, bs_start >> 6);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_VLD_OFF + MTK_VDEC_VLD_VEND, bs_end >> 6);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_VLD_OFF + MTK_VDEC_VLD_RPTR, bs_start);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_VLD_OFF + MTK_VDEC_VLD_WPTR, bs_end);

    // Picture dimensions & PP output buffer (MM21 16x32 Y + 16x16 UV).
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_VLD_TOP_OFF + MTK_VDEC_VLDTOP_PIC_MB_SIZE,
               ((mb_h - 1u) << 16) | (mb_w - 1u));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PIC_WIDTH, align_w);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PIC_HEIGHT, align_h);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PP_ENABLE, 1u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PP_Y_ADDR,
               (uint32_t)(p->y_phys >> 9));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PP_C_ADDR,
               (uint32_t)(p->uv_phys >> 8));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PP_MB_WIDTH, mb_w);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PP_OUT_ENABLE, 1u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PP_X_END, mb_w - 1u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PP_Y_END, mb_h - 1u);
    if (p->mv_phys != 0u) {
        mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_MV_PRED_ADDR,
                   (uint32_t)(p->mv_phys >> 4));
    }
    if (p->wrap_phys != 0u) {
        mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE, MTK_VDEC_MC_OFF + MTK_VDEC_MC_PP_WRAP_ADDR,
                   (uint32_t)(p->wrap_phys >> 4));
    }

    // Codec-specific VLD arm & trigger.
    switch (p->codec) {
        case MTK_VCODEC_CODEC_H264:
            mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE,
                       MTK_VDEC_AVC_VLD_OFF + MTK_VDEC_AVCVLD_CFG, UINT32_C(0x6600E007));
            mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE,
                       MTK_VDEC_AVC_VLD_OFF + MTK_VDEC_AVCVLD_TRIG, 1u);
            break;
        case MTK_VCODEC_CODEC_HEVC:
            mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE,
                       MTK_VDEC_HEVC_VLD_OFF + MTK_VDEC_HEVCVLD_CFG, UINT32_C(0x00000001));
            mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE,
                       MTK_VDEC_HEVC_VLD_OFF + MTK_VDEC_HEVCVLD_TRIG, 1u);
            break;
        case MTK_VCODEC_CODEC_VP8:
            mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE,
                       MTK_VDEC_VP8_VLD_OFF + MTK_VDEC_VP8VLD_ENABLE, 1u);
            mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE,
                       MTK_VDEC_VP8_VLD_OFF + MTK_VDEC_VP8VLD_TRIG, 1u);
            break;
        case MTK_VCODEC_CODEC_VP9:
            mtk_vc_w32(hw, MTK_VCODEC_REG_VDEC_CORE,
                       MTK_VDEC_VP9_VLD_OFF + MTK_VDEC_HEVCVLD_CFG, UINT32_C(0x00000001));
            break;
        default:
            return MTK_VCODEC_ERR_INVAL;
    }
    return MTK_VCODEC_OK;
}

static inline int mtk_vdec_poll_done(MtkVcodecHw *hw, uint32_t timeout_us) {
    if (!hw || !hw->vdec_powered) {
        return MTK_VCODEC_ERR_NO_HW;
    }
    if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_VDEC_CORE,
                        MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_IRQ_STATUS,
                        MTK_VDEC_MISC_IRQ_BIT_DONE, MTK_VDEC_MISC_IRQ_BIT_DONE, timeout_us)) {
        hw->last_vdec_err = mtk_vc_r32(hw, MTK_VCODEC_REG_VDEC_CORE,
                                       MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_ERR_STATUS);
        return MTK_VCODEC_ERR_IRQ_TMO;
    }
    (void)mtk_vdec_ack_irq(hw);
    hw->last_vdec_err = mtk_vc_r32(hw, MTK_VCODEC_REG_VDEC_CORE,
                                   MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_ERR_STATUS);
    return MTK_VCODEC_OK;
}

// ============================================================================
// 12. Direct-MMIO VENC (0x17020000) & JPGENC (0x17030000)
// ============================================================================
static inline int mtk_venc_program_frame(MtkVcodecHw *hw, const MtkVencFrameParams *p) {
    if (!hw || !hw->venc_powered || !p) {
        return MTK_VCODEC_ERR_INVAL;
    }
    if (p->width < MTK_VCODEC_MIN_W || p->width > MTK_VCODEC_MAX_W ||
        p->height < MTK_VCODEC_MIN_H || p->height > MTK_VCODEC_MAX_H ||
        p->src_y_phys == 0u || p->dst_bs_phys == 0u || p->dst_bs_size < 128u) {
        return MTK_VCODEC_ERR_INVAL;
    }

    if (p->codec == MTK_VCODEC_CODEC_JPEG) {
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_RSTB, 0u);
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_RSTB, 1u);
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_QUALITY, 0x02u);  // Q90
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_DST_ADDR0, (uint32_t)p->dst_bs_phys);
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_DMA_ADDR0, (uint32_t)p->src_y_phys);
        const uint32_t mcu_w = (p->width + 15u) >> 4;
        const uint32_t mcu_h = (p->height + 15u) >> 4;
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_BLK_NUM, (mcu_w * mcu_h) - 1u);
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_CTRL,
                   MTK_JPGENC_CTRL_ENABLE | MTK_JPGENC_CTRL_INT_EN |
                   MTK_JPGENC_CTRL_NV12 | MTK_JPGENC_CTRL_FILE_FMT);
        return MTK_VCODEC_OK;
    }

    if (p->codec != MTK_VCODEC_CODEC_H264 && p->codec != MTK_VCODEC_CODEC_HEVC) {
        return MTK_VCODEC_ERR_INVAL;
    }
    const uint32_t mb_w = (p->width + 15u) >> 4;
    const uint32_t mb_h = (p->height + 15u) >> 4;

    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_SW_RESET, 1u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_SW_RESET, 0u);
    const uint32_t stale = mtk_vc_r32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_IRQ_STATUS);
    if (stale != 0u && stale != UINT32_C(0xFFFFFFFF)) {
        mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_IRQ_ACK, stale);
    }

    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_PIC_MB_SIZE, (mb_h << 16) | mb_w);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_PIC_MB_NUM, mb_w * mb_h);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_RGB_CSC_CFG, 0u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_SRC_CFG, (p->scan_type & 0x7u) << 29);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_RC_BITRATE,
               p->bitrate_bps ? p->bitrate_bps : UINT32_C(4000000));

    // MT6789 VENC DMA addresses store dma_addr >> 4; BS_SIZE stores bytes >> 7.
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_BS_ADDR, (uint32_t)(p->dst_bs_phys >> 4));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_BS_SIZE, p->dst_bs_size >> 7);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_SRC_Y_ADDR, (uint32_t)(p->src_y_phys >> 4));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_SRC_U_ADDR, (uint32_t)(p->src_u_phys >> 4));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_SRC_V_ADDR, (uint32_t)(p->src_v_phys >> 4));
    if (p->rec_y_phys != 0u) {
        mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_REC_LUMA_ADDR,
                   (uint32_t)(p->rec_y_phys >> 4));
    }
    if (p->rec_c_phys != 0u) {
        mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_REC_CHROMA_ADDR,
                   (uint32_t)(p->rec_c_phys >> 4));
    }
    if (p->rcpu_code_phys != 0u) {
        mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_RCPU_CODE_ADDR,
                   (uint32_t)(p->rcpu_code_phys >> 4));
    }
    if (p->rcpu_info_phys != 0u) {
        mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_RCPU_INFO_ADDR,
                   (uint32_t)(p->rcpu_info_phys >> 4));
    }

    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_IRQ_ENABLE,
               (p->codec == MTK_VCODEC_CODEC_HEVC) ? MTK_VENC_IRQ_EN_HEVC : MTK_VENC_IRQ_EN_H264);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_HW_MODE_SEL,
               (p->codec == MTK_VCODEC_CODEC_HEVC) ? UINT32_C(3) : UINT32_C(0));
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_GCE_CTRL, 0u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_CLOCK_GATE, 1u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_TRIGGER, MTK_VENC_TRIG_FRAME);
    return MTK_VCODEC_OK;
}

static inline int mtk_venc_poll_done(MtkVcodecHw *hw, uint32_t codec,
                                     uint32_t timeout_us, uint32_t *out_bytes) {
    if (!hw || !hw->venc_powered) {
        return MTK_VCODEC_ERR_NO_HW;
    }
    if (codec == MTK_VCODEC_CODEC_JPEG) {
        if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_INT_STS,
                            MTK_JPGENC_INT_DONE, MTK_JPGENC_INT_DONE, timeout_us)) {
            return MTK_VCODEC_ERR_IRQ_TMO;
        }
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_INT_STS, 0u);
        if (out_bytes) {
            *out_bytes = mtk_vc_r32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_BLK_CNT);
        }
        return MTK_VCODEC_OK;
    }
    if (!mtk_vc_poll_eq(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_IRQ_STATUS,
                        MTK_VENC_IRQ_FRAME_DONE, MTK_VENC_IRQ_FRAME_DONE, timeout_us)) {
        return MTK_VCODEC_ERR_IRQ_TMO;
    }
    const uint32_t sta = mtk_vc_r32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_IRQ_STATUS);
    hw->last_venc_irq = sta;
    mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_IRQ_ACK, sta);
    if (out_bytes) {
        *out_bytes = mtk_vc_r32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_BS_BYTE_CNT);
    }
    return MTK_VCODEC_OK;
}

// ============================================================================
// 13. MDP3 Hardware CSC & Scaling Setup (RDMA0 -> RSZ0 -> WROT0)
// ============================================================================
// Pure-integer 15-bit fractional PRZ coefficient step (zero FP, zero 128-bit div).
static inline uint32_t mtk_mdp_calc_rsz_step(uint32_t src_dim, uint32_t dst_dim) {
    if (src_dim <= 1u || dst_dim <= 1u) {
        return UINT32_C(1) << 15;
    }
    const uint64_t num = ((uint64_t)(src_dim - 1u) << 15) + ((uint64_t)(dst_dim - 1u) >> 1);
    return (uint32_t)(num / (uint64_t)(dst_dim - 1u));
}

static inline int mtk_mdp_configure_csc_scale(MtkVcodecHw *hw, const MtkMdpCscScaleParams *p) {
    if (!hw || !p) {
        return MTK_VCODEC_ERR_INVAL;
    }
    if (p->src_w < MTK_VCODEC_MIN_W || p->src_h < MTK_VCODEC_MIN_H ||
        p->dst_w < MTK_VCODEC_MIN_W || p->dst_h < MTK_VCODEC_MIN_H ||
        p->src_w > MTK_MDP_MAX_DIM || p->src_h > MTK_MDP_MAX_DIM ||
        p->dst_w > MTK_MDP_MAX_DIM || p->dst_h > MTK_MDP_MAX_DIM ||
        p->src_y_phys == 0u || p->dst_phys == 0u) {
        return MTK_VCODEC_ERR_INVAL;
    }
    if (!hw->mdp_ready) {
        const int rc = mtk_mdp_enable_clocks(hw);
        if (rc != MTK_VCODEC_OK) {
            return rc;
        }
    }

    // 1. Configure MDP_RDMA0 (NV12 / BGRA8888 input + YUV->RGB CSC matrix).
    const bool src_is_yuv = (p->src_fmt == MTK_VCODEC_FMT_NV12);
    const bool dst_is_yuv = (p->dst_fmt == MTK_VCODEC_FMT_NV12);
    const uint32_t rdma_fmt = src_is_yuv ? MTK_MDP_RDMA_FMT_NV12 : MTK_MDP_RDMA_FMT_BGRA8888;
    const uint32_t y_stride = p->src_y_stride ? p->src_y_stride : (src_is_yuv ? p->src_w : p->src_w * 4u);
    const uint32_t uv_stride = p->src_uv_stride ? p->src_uv_stride : p->src_w;

    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_EN, 0u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_SRC_CON, rdma_fmt);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_MF_BKGD_BYTE, y_stride & 0x1FFFFFu);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_MF_BKGD_PXL, p->src_w & 0x1FFFFFu);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_SF_BKGD_BYTE, uv_stride & 0x1FFFFFu);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_MF_SRC_SIZE,
               ((p->src_h & 0x1FFFu) << 16) | (p->src_w & 0x1FFFu));
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_MF_CLIP_SIZE,
               ((p->src_h & 0x1FFFu) << 16) | (p->src_w & 0x1FFFu));
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_SRC_BASE_0, (uint32_t)p->src_y_phys);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_SRC_BASE_1, (uint32_t)p->src_uv_phys);

    uint32_t xform = 0u;
    if (src_is_yuv && !dst_is_yuv) {
        xform = MTK_MDP_RDMA_XFORM_TRANS_EN |
                (p->bt709 ? MTK_MDP_RDMA_XFORM_BT709_Y2R : MTK_MDP_RDMA_XFORM_BT601_Y2R);
    }
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_TRANSFORM_0, xform);

    // 2. Configure MDP_RSZ0 (scaling enable + integer 15-bit step).
    const bool h_scale = (p->src_w != p->dst_w);
    const bool v_scale = (p->src_h != p->dst_h);
    const uint32_t h_step = mtk_mdp_calc_rsz_step(p->src_w, p->dst_w) & 0x007FFFFFu;
    const uint32_t v_step = mtk_mdp_calc_rsz_step(p->src_h, p->dst_h) & 0x007FFFFFu;
    const uint32_t rsz_ctl1 = (h_scale ? UINT32_C(1) : 0u) | (v_scale ? UINT32_C(2) : 0u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RSZ0, MTK_MDP_PRZ_INPUT_IMAGE,
               ((p->src_h & 0xFFFFu) << 16) | (p->src_w & 0xFFFFu));
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RSZ0, MTK_MDP_PRZ_OUTPUT_IMAGE,
               ((p->dst_h & 0xFFFFu) << 16) | (p->dst_w & 0xFFFFu));
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RSZ0, MTK_MDP_PRZ_HORIZ_STEP, h_step);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RSZ0, MTK_MDP_PRZ_VERT_STEP, v_step);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RSZ0, MTK_MDP_PRZ_CONTROL_1, rsz_ctl1);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RSZ0, MTK_MDP_PRZ_ENABLE, 1u);

    // 3. Configure MDP_WROT0 (target surface + opaque 0xFF alpha for BGRA8888).
    const uint32_t wrot_fmt = dst_is_yuv ? MTK_MDP_WROT_FMT_NV12 : MTK_MDP_WROT_FMT_BGRA8888;
    const uint32_t dst_stride = p->dst_stride ? p->dst_stride : (dst_is_yuv ? p->dst_w : p->dst_w * 4u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_VIDO_CTRL, wrot_fmt);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_IN_SIZE,
               ((p->dst_h & 0x1FFFu) << 16) | (p->dst_w & 0x1FFFu));
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_TAR_SIZE,
               ((p->dst_h & 0x1FFFu) << 16) | (p->dst_w & 0x1FFFu));
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_STRIDE, dst_stride & 0xFFFFu);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_STRIDE_C,
               dst_is_yuv ? (dst_stride & 0xFFFFu) : 0u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_MAT_CTRL,
               (!src_is_yuv && dst_is_yuv) ? (p->bt709 ? UINT32_C(0x31) : UINT32_C(0x21)) : 0u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_DITHER, MTK_MDP_WROT_ALPHA_OPAQUE);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_RSV_1, UINT32_C(1) << 31);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_BASE_ADDR, (uint32_t)p->dst_phys);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_BASE_ADDR_C, (uint32_t)p->dst_uv_phys);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_WROT0, MTK_MDP_WROT_ROT_EN, 1u);
    mtk_vc_w32(hw, MTK_VCODEC_REG_MDP_RDMA0, MTK_MDP_RDMA_EN, 1u);
    return MTK_VCODEC_OK;
}

// ============================================================================
// 14. Hardware Self-Test & Idle Power-Down Verification
// ============================================================================
// Non-destructively powers on VDEC & VENC, verifies live MMIO reset/register
// roundtrip on VDEC, VENC, JPGENC, and MDP (if DISP is on), then ALWAYS powers
// VDEC & VENC back OFF to preserve battery at idle.
static inline int mtk_vcodec_run_selftest(MtkVcodecHw *hw) {
    if (!mtk_vcodec_hw_present(hw)) {
        return MTK_VCODEC_ERR_NO_HW;
    }
    uint32_t mask = 0u;

    // 1. VDEC self-test (power on -> reset -> readback CRC_CFG=0xFFF7 -> power off).
    if (mtk_vdec_power_on(hw) == MTK_VCODEC_OK) {
        if (mtk_vdec_hw_reset(hw) == MTK_VCODEC_OK) {
            const uint32_t crc = mtk_vc_r32(hw, MTK_VCODEC_REG_VDEC_CORE,
                                            MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_CRC_CFG);
            if (crc != UINT32_C(0xFFFFFFFF) && (crc & 0xFFFFu) == 0xFFF7u) {
                mask |= (UINT32_C(1) << 0);
            }
        }
        (void)mtk_vdec_power_off(hw);
    }

    // 2. VENC + JPGENC self-test (power on -> reset -> readback -> power off).
    if (mtk_venc_power_on(hw) == MTK_VCODEC_OK) {
        mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_SW_RESET, 1u);
        mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_SW_RESET, 0u);
        mtk_vc_w32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_IRQ_ENABLE, MTK_VENC_IRQ_EN_H264);
        const uint32_t irq_en = mtk_vc_r32(hw, MTK_VCODEC_REG_VENC_CORE, MTK_VENC_IRQ_ENABLE);
        if (irq_en != UINT32_C(0xFFFFFFFF) && (irq_en & MTK_VENC_IRQ_EN_H264) == MTK_VENC_IRQ_EN_H264) {
            mask |= (UINT32_C(1) << 1);
        }
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_RSTB, 0u);
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_RSTB, 1u);
        mtk_vc_w32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_QUALITY, 0x02u);
        const uint32_t jq = mtk_vc_r32(hw, MTK_VCODEC_REG_JPGENC, MTK_JPGENC_QUALITY);
        if (jq != UINT32_C(0xFFFFFFFF) && (jq & 0x1Fu) == 0x02u) {
            mask |= (UINT32_C(1) << 2);
        }
        (void)mtk_venc_power_off(hw);
    }

    // 3. MDP probe (only if POWER_DOMAIN_DISP is active).
    if (mtk_mdp_enable_clocks(hw) == MTK_VCODEC_OK) {
        const uint32_t cg0 = mtk_vc_r32(hw, MTK_VCODEC_REG_MDPSYS, MTK_MDP_SYS_CG0_STA);
        if (cg0 != UINT32_C(0xFFFFFFFF)) {
            mask |= (UINT32_C(1) << 3);
        }
    }

    hw->selftest_mask = mask;
    return (mask != 0u) ? MTK_VCODEC_OK : MTK_VCODEC_ERR_SELFTEST;
}

// ============================================================================
// 15. Pure-Integer MM21 (16x32 Y / 16x16 UV) -> Linear NV12 Detiler
//     (Direct port of nura/repos/linux vdec_mt6789/mt6789_vdec_mm21.c)
// ============================================================================
static inline void mtk_vc_copy16(uint8_t *dst, const uint8_t *src) {
    uint64_t a = 0u, b = 0u;
    memcpy(&a, src, 8u);
    memcpy(&b, src + 8u, 8u);
    memcpy(dst, &a, 8u);
    memcpy(dst + 8u, &b, 8u);
}

static inline void mtk_vdec_mm21_to_nv12(const uint8_t *src_y, const uint8_t *src_uv,
                                         uint32_t src_aligned_w, uint32_t src_aligned_h,
                                         uint8_t *dst_y, uint32_t dst_y_stride,
                                         uint8_t *dst_uv, uint32_t dst_uv_stride,
                                         uint32_t copy_w, uint32_t copy_h) {
    if (!src_y || !src_uv || !dst_y || !dst_uv ||
        src_aligned_w < 16u || src_aligned_h < 32u || copy_w == 0u || copy_h == 0u) {
        return;
    }
    if (copy_w > src_aligned_w) copy_w = src_aligned_w;
    if (copy_h > src_aligned_h) copy_h = src_aligned_h;

    const uint32_t tiles_x = src_aligned_w >> 4;
    const uint32_t copy_tiles_x_raw = (copy_w + 15u) >> 4;
    const uint32_t copy_tiles_x = (copy_tiles_x_raw < tiles_x) ? copy_tiles_x_raw : tiles_x;
    const uint32_t full_tiles_x = copy_w >> 4;
    const uint32_t rem_x = copy_w & 15u;

    // Detile Y plane: 16x32 byte tiles (512 B each).
    for (uint32_t ty = 0u; (ty << 5) < copy_h; ++ty) {
        const uint32_t y0 = ty << 5;
        const uint32_t rows = ((copy_h - y0) < 32u) ? (copy_h - y0) : 32u;
        const uint8_t *tile_row = src_y + (size_t)ty * (size_t)tiles_x * 512u;
        uint8_t *dst_band = dst_y + (size_t)y0 * (size_t)dst_y_stride;

        for (uint32_t tx = 0u; tx < full_tiles_x; ++tx) {
            const uint8_t *tile = tile_row + (size_t)tx * 512u;
            uint8_t *d = dst_band + ((size_t)tx << 4);
            for (uint32_t r = 0u; r < rows; ++r) {
                mtk_vc_copy16(d, tile + ((size_t)r << 4));
                d += dst_y_stride;
            }
        }
        if (rem_x != 0u && full_tiles_x < copy_tiles_x) {
            const uint8_t *tile = tile_row + (size_t)full_tiles_x * 512u;
            uint8_t *d = dst_band + ((size_t)full_tiles_x << 4);
            for (uint32_t r = 0u; r < rows; ++r) {
                memcpy(d, tile + ((size_t)r << 4), rem_x);
                d += dst_y_stride;
            }
        }
    }

    // Detile UV plane: 16x16 byte tiles (256 B each, height = ceil(copy_h/2)).
    const uint32_t uv_h = (copy_h + 1u) >> 1;
    const uint32_t uv_w = (copy_w + 1u) & ~1u;
    const uint32_t uv_full_tiles_x = uv_w >> 4;
    const uint32_t uv_rem_x = uv_w & 15u;
    const uint32_t uv_copy_tiles_raw = (uv_w + 15u) >> 4;
    const uint32_t uv_copy_tiles_x = (uv_copy_tiles_raw < tiles_x) ? uv_copy_tiles_raw : tiles_x;

    for (uint32_t ty = 0u; (ty << 4) < uv_h; ++ty) {
        const uint32_t y0 = ty << 4;
        const uint32_t rows = ((uv_h - y0) < 16u) ? (uv_h - y0) : 16u;
        const uint8_t *tile_row = src_uv + (size_t)ty * (size_t)tiles_x * 256u;
        uint8_t *dst_band = dst_uv + (size_t)y0 * (size_t)dst_uv_stride;

        for (uint32_t tx = 0u; tx < uv_full_tiles_x; ++tx) {
            const uint8_t *tile = tile_row + (size_t)tx * 256u;
            uint8_t *d = dst_band + ((size_t)tx << 4);
            for (uint32_t r = 0u; r < rows; ++r) {
                mtk_vc_copy16(d, tile + ((size_t)r << 4));
                d += dst_uv_stride;
            }
        }
        if (uv_rem_x != 0u && uv_full_tiles_x < uv_copy_tiles_x) {
            const uint8_t *tile = tile_row + (size_t)uv_full_tiles_x * 256u;
            uint8_t *d = dst_band + ((size_t)uv_full_tiles_x << 4);
            for (uint32_t r = 0u; r < rows; ++r) {
                memcpy(d, tile + ((size_t)r << 4), uv_rem_x);
                d += dst_uv_stride;
            }
        }
    }
}

// ============================================================================
// 16. Pure-Integer BT.601 / BT.709 NV12 -> BGRA8888 Software CSC Fallback
// ============================================================================
static inline uint8_t mtk_vc_clamp_u8(int32_t v) {
    if (v <= 0) return 0u;
    if (v >= 255) return 255u;
    return (uint8_t)v;
}

static inline void mtk_vcodec_nv12_to_bgra8_sw(const uint8_t *src_y, uint32_t y_stride,
                                               const uint8_t *src_uv, uint32_t uv_stride,
                                               uint8_t *dst_bgra, uint32_t dst_stride,
                                               uint32_t w, uint32_t h, bool bt709) {
    if (!src_y || !src_uv || !dst_bgra || w == 0u || h == 0u) {
        return;
    }
    // 8-bit fixed-point limited-range YUV -> full-range RGB coefficients.
    const int32_t cy  = 298;
    const int32_t crv = bt709 ? 459 : 409;
    const int32_t cgu = bt709 ? -55 : -100;
    const int32_t cgv = bt709 ? -136 : -208;
    const int32_t cbu = bt709 ? 541 : 516;

    for (uint32_t y = 0u; y < h; ++y) {
        const uint8_t *yp = src_y + (size_t)y * y_stride;
        const uint8_t *uvp = src_uv + (size_t)(y >> 1) * uv_stride;
        uint8_t *dp = dst_bgra + (size_t)y * dst_stride;
        for (uint32_t x = 0u; x < w; ++x) {
            const int32_t c = (int32_t)yp[x] - 16;
            const uint32_t uv_idx = (x & ~1u);
            const int32_t d = (int32_t)uvp[uv_idx] - 128;
            const int32_t e = (int32_t)uvp[uv_idx + 1u] - 128;
            const int32_t y_term = cy * c + 128;
            const uint8_t r = mtk_vc_clamp_u8((y_term + crv * e) >> 8);
            const uint8_t g = mtk_vc_clamp_u8((y_term + cgu * d + cgv * e) >> 8);
            const uint8_t b = mtk_vc_clamp_u8((y_term + cbu * d) >> 8);
            dp[x * 4u + 0u] = b;
            dp[x * 4u + 1u] = g;
            dp[x * 4u + 2u] = r;
            dp[x * 4u + 3u] = 0xFFu;
        }
    }
}

#ifdef __cplusplus
}
#endif
