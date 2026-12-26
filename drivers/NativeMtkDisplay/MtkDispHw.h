/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Pure C11 / C++20 Hardware Abstraction for the MediaTek MT6789 (Helio G99)
 * Display Subsystem (MMSYS, DISP_MUTEX0, DISP_OVL0, DISP_OVL0_2L, DISP_RDMA0,
 * DSI0) paired with the Coolpad CPDAY11 Ilitek IL79505A 720x1158 DSI panel.
 *
 * Zero XNU headers, zero floating-point arithmetic, 100% host-testable against
 * mock MMIO register banks.
 *
 * Every physical base address, clock-gate bit, register offset, and panel DCS
 * timing below is verified against CPDAY11 stock_base.dts, clk-mt6789-mm.c,
 * mt6789-mmsys.h, mtk-mutex.c, mtk_disp_ovl.c, mtk_disp_rdma.c, mtk_dsi.c,
 * and panel-ilitek-il79505a.c.
 */

#ifndef MTK_DISP_HW_H
#define MTK_DISP_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Verified MT6789 Physical MMIO Bases & GIC SPI Numbers (stock_base.dts)
 * ------------------------------------------------------------------------- */
#define MTK_DISP_MMIO_SIZE              0x1000u

#define MTK_MMSYS_PHYS                  0x14000000ULL
#define MTK_DISP_MUTEX0_PHYS            0x14001000ULL  /* GIC SPI 285 (0x11D) */
#define MTK_DISP_OVL0_PHYS              0x14005000ULL  /* GIC SPI 287 (0x11F), 4 layers */
#define MTK_DISP_OVL0_2L_PHYS           0x14006000ULL  /* GIC SPI 288 (0x120), 2 layers */
#define MTK_DISP_RDMA0_PHYS             0x14007000ULL  /* GIC SPI 289 (0x121) */
#define MTK_DSI0_PHYS                   0x14013000ULL  /* GIC SPI 301 (0x12D) */

#define MTK_DISP_MUTEX0_SPI             285u
#define MTK_DISP_OVL0_SPI               287u
#define MTK_DISP_OVL0_2L_SPI            288u
#define MTK_DISP_RDMA0_SPI              289u
#define MTK_DSI0_SPI                    301u

/* -------------------------------------------------------------------------
 * MMSYS / dispsys_config@14000000 (clk-mt6789-mm.c, mt6789-mmsys.h)
 * Active-low clock gates: bit == 0 means clock ON, bit == 1 means GATED.
 * ------------------------------------------------------------------------- */
#define MTK_MMSYS_CG_CON0               0x0100u
#define MTK_MMSYS_CG_SET0               0x0104u
#define MTK_MMSYS_CG_CLR0               0x0108u
#define MTK_MMSYS_CG_CON1               0x01A0u
#define MTK_MMSYS_CG_SET1               0x01A4u
#define MTK_MMSYS_CG_CLR1               0x01A8u

#define MTK_MM0_CG_DISP_MUTEX0          (1u << 0)
#define MTK_MM0_CG_APB_BUS              (1u << 1)
#define MTK_MM0_CG_DISP_OVL0            (1u << 2)
#define MTK_MM0_CG_DISP_RDMA0           (1u << 3)
#define MTK_MM0_CG_DISP_OVL0_2L         (1u << 4)
#define MTK_MM0_CG_DSI0                 (1u << 19)

#define MTK_MM1_CG_DSI0_DSI_DOMAIN      (1u << 0)
#define MTK_MM1_CG_DISP_26M             (1u << 10)

#define MTK_MMSYS_OVL_CON               0x0F04u
#define MTK_MMSYS_OVL0_GO_BLEND         (1u << 0)
#define MTK_MMSYS_OVL0_GO_BG            (1u << 1)
#define MTK_MMSYS_OVL0_2L_GO_BLEND      (1u << 2)
#define MTK_MMSYS_OVL0_2L_GO_BG         (1u << 3)
#define MTK_MMSYS_RDMA0_SOUT_SEL        0x0F0Cu
#define MTK_MMSYS_OVL0_2L_MOUT_EN       0x0F14u
#define MTK_MMSYS_OVL0_MOUT_EN          0x0F18u
#define MTK_MMSYS_RDMA0_SEL_IN          0x0F28u
#define MTK_MMSYS_DSI0_SEL_IN           0x0F30u

/* -------------------------------------------------------------------------
 * DISP_MUTEX0@14001000 (mtk-mutex.c: MT8183/MT6789 layout)
 * ------------------------------------------------------------------------- */
#define MTK_MUTEX_INTEN                 0x0000u
#define MTK_MUTEX_INTSTA                0x0004u
#define MTK_MUTEX_EN(n)                 (0x0020u + 0x20u * (n))
#define MTK_MUTEX_GET(n)                (0x0024u + 0x20u * (n))
#define MTK_MUTEX_RST(n)                (0x0028u + 0x20u * (n))
#define MTK_MUTEX_SOF(n)                (0x002Cu + 0x20u * (n))
#define MTK_MUTEX_MOD0(n)               (0x0030u + 0x20u * (n))
#define MTK_MUTEX_MOD1(n)               (0x0034u + 0x20u * (n))

#define MTK_MUTEX_INT_MUTEX             (1u << 1)

#define MTK_MUTEX_MOD0_OVL0             (1u << 0)
#define MTK_MUTEX_MOD0_OVL0_2L          (1u << 1)
#define MTK_MUTEX_MOD0_RDMA0            (1u << 2)
#define MTK_MUTEX_MOD0_DSI0             (1u << 14)

#define MTK_MUTEX_SOF_SINGLE            0u
#define MTK_MUTEX_SOF_DSI0              (1u | (1u << 6))

/* -------------------------------------------------------------------------
 * DISP_OVL0@14005000 & DISP_OVL0_2L@14006000 (mtk_disp_ovl.c: MT6789)
 * ------------------------------------------------------------------------- */
#define MTK_OVL_INTEN                   0x0004u
#define MTK_OVL_FME_CPL_INT             (1u << 1)
#define MTK_OVL_INTSTA                  0x0008u
#define MTK_OVL_EN                      0x000Cu
#define MTK_OVL_EN_BIT                  (1u << 0)
#define MTK_OVL_BYPASS_SHADOW           (1u << 22)
#define MTK_OVL_RST                     0x0014u
#define MTK_OVL_ROI_SIZE                0x0020u
#define MTK_OVL_DATAPATH_CON            0x0024u
#define MTK_OVL_ROI_BGCLR               0x0028u
#define MTK_OVL_ROI_BGCLR_OPAQUE_BLACK  0xFF000000u
#define MTK_OVL_SRC_CON                 0x002Cu
#define MTK_OVL_FORCE_RELAY_MODE        (1u << 8)

#define MTK_OVL_L_CON(n)                (0x0030u + 0x20u * (n))
#define MTK_OVL_L_SRC_SIZE(n)           (0x0038u + 0x20u * (n))
#define MTK_OVL_L_OFFSET(n)             (0x003Cu + 0x20u * (n))
#define MTK_OVL_L_PITCH_MSB(n)          (0x0040u + 0x20u * (n))
#define MTK_OVL_L_PITCH(n)              (0x0044u + 0x20u * (n))
#define MTK_OVL_L_ADDR(n)               (0x0F40u + 0x20u * (n))

#define MTK_OVL_CON_ALPHA_MASK          0x000000FFu
#define MTK_OVL_CON_AEN                 (1u << 8)
#define MTK_OVL_CON_CLRFMT_MASK         (0xFu << 12)
#define MTK_OVL_CON_CLRFMT_MAN          (1u << 23)
#define MTK_OVL_CON_BYTE_SWAP           (1u << 24)
#define MTK_OVL_CON_RGB_SWAP            (1u << 25)
#define MTK_OVL_CON_FMT_CLEAR_MASK      (MTK_OVL_CON_CLRFMT_MASK | MTK_OVL_CON_CLRFMT_MAN | \
                                         MTK_OVL_CON_BYTE_SWAP | MTK_OVL_CON_RGB_SWAP)

#define MTK_OVL_CLRFMT_ARGB8888         (2u << 12)
#define MTK_OVL_CLRFMT_RGBA8888         (3u << 12)
#define MTK_OVL_CLRFMT_ABGR8888         (MTK_OVL_CLRFMT_ARGB8888 | MTK_OVL_CON_BYTE_SWAP)
#define MTK_OVL_CLRFMT_BGRA8888         (MTK_OVL_CLRFMT_RGBA8888 | MTK_OVL_CON_BYTE_SWAP)

#define MTK_OVL_PITCH_LSB_MASK          0x0000FFFFu
#define MTK_OVL_CONST_BLEND             (1u << 28)

/* Pixel format FourCCs (matching NativeDpuBackend.h / IOSurface) */
#define MTK_DISP_FMT_KEEP               0u
#define MTK_DISP_FMT_BGRA8              0x42475241u  /* 'BGRA' (LE: B,G,R,A -> MTK ARGB8888) */
#define MTK_DISP_FMT_RGBA8              0x52474241u  /* 'RGBA' (LE: R,G,B,A -> MTK ABGR8888) */
#define MTK_DISP_FMT_ARGB8              0x41524742u  /* 'ARGB' (LE: A,R,G,B -> MTK BGRA8888) */

/* -------------------------------------------------------------------------
 * DISP_RDMA0@14007000 (mtk_disp_rdma.c)
 * ------------------------------------------------------------------------- */
#define MTK_RDMA_INT_ENABLE             0x0000u
#define MTK_RDMA_INT_STATUS             0x0004u
#define MTK_RDMA_REG_UPDATE_INT         (1u << 0)
#define MTK_RDMA_FRAME_START_INT        (1u << 1)
#define MTK_RDMA_FRAME_END_INT          (1u << 2)
#define MTK_RDMA_EOF_ABNORMAL_INT       (1u << 3)
#define MTK_RDMA_FIFO_UNDERFLOW_INT     (1u << 4)
#define MTK_RDMA_TARGET_LINE_INT        (1u << 5)
#define MTK_RDMA_GLOBAL_CON             0x0010u
#define MTK_RDMA_ENGINE_EN              (1u << 0)
#define MTK_RDMA_SIZE_CON_0             0x0014u
#define MTK_RDMA_SIZE_CON_1             0x0018u
#define MTK_RDMA_SHADOW_UPDATE          0x00BCu
#define MTK_RDMA_BYPASS_SHADOW          (1u << 1)

/* -------------------------------------------------------------------------
 * DSI0@14013000 (mtk_dsi.c: mt6789_dsi_driver_data)
 * ------------------------------------------------------------------------- */
#define MTK_DSI_START                   0x0000u
#define MTK_DSI_INTEN                   0x0008u
#define MTK_DSI_INTSTA                  0x000Cu
#define MTK_DSI_LPRX_RD_RDY_INT         (1u << 0)
#define MTK_DSI_CMD_DONE_INT            (1u << 1)
#define MTK_DSI_TE_RDY_INT              (1u << 2)
#define MTK_DSI_VM_DONE_INT             (1u << 3)
#define MTK_DSI_EXT_TE_RDY_INT          (1u << 4)
#define MTK_DSI_BUSY                    (1u << 31)

#define MTK_DSI_CON_CTRL                0x0010u
#define MTK_DSI_RESET                   (1u << 0)
#define MTK_DSI_EN                      (1u << 1)
#define MTK_DSI_DPHY_RESET              (1u << 2)
#define MTK_DSI_CM_WAIT_FIFO_FULL_EN    (1u << 27)

#define MTK_DSI_MODE_CTRL               0x0014u
#define MTK_DSI_MODE_MASK               0x00000003u
#define MTK_DSI_CMD_MODE                0u
#define MTK_DSI_SYNC_PULSE_MODE         1u
#define MTK_DSI_SYNC_EVENT_MODE         2u
#define MTK_DSI_BURST_MODE              3u

#define MTK_DSI_SIZE_CON                0x0038u
#define MTK_DSI_CMDQ_SIZE               0x0060u
#define MTK_DSI_CMDQ_SIZE_MASK          0x0000003Fu
#define MTK_DSI_CMDQ_SIZE_SEL           (1u << 15)
#define MTK_DSI_RACK                    0x0084u
#define MTK_DSI_RACK_BIT                (1u << 0)
#define MTK_DSI_SHADOW_DEBUG            0x0190u  /* MT6789-specific offset */
#define MTK_DSI_VM_CMD_CON              0x0200u
#define MTK_DSI_CMDQ_BASE               0x0D00u

/* DSI CMDQ word0 encoding (mtk_dsi.c: mtk_dsi_cmdq) */
#define MTK_DSI_CMDQ_SHORT_LP           0x00u
#define MTK_DSI_CMDQ_HSTX               (1u << 3)
#define MTK_MIPI_DSI_DCS_SHORT_WRITE_0  0x05u
#define MTK_MIPI_DSI_DCS_SHORT_WRITE_1  0x15u

/* Verified IL79505A DCS commands & timings (panel-ilitek-il79505a.c) */
#define MTK_DCS_ENTER_SLEEP_MODE        0x10u
#define MTK_DCS_EXIT_SLEEP_MODE         0x11u
#define MTK_DCS_SET_DISPLAY_OFF         0x28u
#define MTK_DCS_SET_DISPLAY_ON          0x29u
#define MTK_IL79505A_DISPLAY_OFF_MS     20u
#define MTK_IL79505A_SLEEP_IN_MS        120u
#define MTK_IL79505A_SLEEP_OUT_MS       120u
#define MTK_IL79505A_DISPLAY_ON_MS      20u

/* -------------------------------------------------------------------------
 * MMIO Ops & Driver State
 * ------------------------------------------------------------------------- */
typedef enum MtkDispBlock {
    MTK_DISP_BLK_MMSYS   = 0,
    MTK_DISP_BLK_MUTEX0  = 1,
    MTK_DISP_BLK_OVL0    = 2,
    MTK_DISP_BLK_OVL0_2L = 3,
    MTK_DISP_BLK_RDMA0   = 4,
    MTK_DISP_BLK_DSI0    = 5,
    MTK_DISP_BLK_COUNT   = 6
} MtkDispBlock;

typedef enum MtkDispStatus {
    MTK_DISP_OK            = 0,
    MTK_DISP_ERR_DEAD_BUS  = -1,
    MTK_DISP_ERR_INVALID   = -2,
    MTK_DISP_ERR_TIMEOUT   = -3,
    MTK_DISP_ERR_UNMAPPED  = -4,
    MTK_DISP_ERR_NO_LAYER  = -5,
    MTK_DISP_ERR_ADDR_64   = -6,
    MTK_DISP_ERR_VERIFY    = -7
} MtkDispStatus;

typedef struct MtkDispIoOps {
    uint32_t (*read32)(void *ctx, MtkDispBlock blk, uint32_t off);
    void (*write32)(void *ctx, MtkDispBlock blk, uint32_t off, uint32_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    void (*sleep_ms)(void *ctx, uint32_t ms);
    void *ctx;
} MtkDispIoOps;

typedef struct MtkDispHwState {
    MtkDispIoOps ops;
    bool block_present[MTK_DISP_BLK_COUNT];
    uint32_t cg_con0;
    uint32_t cg_con1;
    uint32_t mmsys_ovl_con;

    /* Discovered active scanout overlay & layer */
    MtkDispBlock active_ovl;
    uint32_t active_layer;
    uint32_t roi_width;
    uint32_t roi_height;
    uint32_t saved_ovl_con;
    uint32_t saved_ovl_pitch;
    uint32_t current_addr;
    uint32_t current_stride;
    bool active_ovl_found;
    bool ovl_bypass_shadow;
    bool alpha_bypass_enabled;

    /* DSI0 sleep/wake state */
    uint32_t saved_dsi_mode;
    bool panel_sleeping;

    /* VSync telemetry */
    uint64_t vsync_count;
    uint64_t flip_count;
    uint32_t mutex_timeouts;
    uint32_t dsi_cmd_count;
} MtkDispHwState;

/* -------------------------------------------------------------------------
 * Helper Inlines
 * ------------------------------------------------------------------------- */
static inline uint32_t mtk_disp_rd(const MtkDispHwState *s, MtkDispBlock blk, uint32_t off)
{
    if (!s || blk >= MTK_DISP_BLK_COUNT || !s->block_present[blk] || !s->ops.read32) {
        return 0xFFFFFFFFu;
    }
    return s->ops.read32(s->ops.ctx, blk, off);
}

static inline void mtk_disp_wr(const MtkDispHwState *s, MtkDispBlock blk, uint32_t off, uint32_t val)
{
    if (!s || blk >= MTK_DISP_BLK_COUNT || !s->block_present[blk] || !s->ops.write32) {
        return;
    }
    s->ops.write32(s->ops.ctx, blk, off, val);
}

static inline void mtk_disp_delay_us(const MtkDispHwState *s, uint32_t us)
{
    if (s && s->ops.delay_us) {
        s->ops.delay_us(s->ops.ctx, us);
    }
}

static inline void mtk_disp_sleep_ms(const MtkDispHwState *s, uint32_t ms)
{
    if (s && s->ops.sleep_ms) {
        s->ops.sleep_ms(s->ops.ctx, ms);
    } else if (s && s->ops.delay_us) {
        s->ops.delay_us(s->ops.ctx, ms * 1000u);
    }
}

/* -------------------------------------------------------------------------
 * Stage 1: Safe QEMU Dead-Bus Guard on MMSYS@14000000
 * Never reads any other 0x1400xxxx submodule until MMSYS CG_CON0 proves
 * live display clocks are running on real MT6789 silicon.
 * ------------------------------------------------------------------------- */
static inline bool mtk_disp_mmsys_probe_alive(uint32_t cg0, uint32_t cg1,
                                              uint32_t ovl_con,
                                              uint32_t mout0, uint32_t mout2l)
{
    if (cg0 == 0xFFFFFFFFu || cg1 == 0xFFFFFFFFu) {
        return false;
    }
    if (cg0 == 0u && cg1 == 0u && ovl_con == 0u && mout0 == 0u && mout2l == 0u) {
        return false;
    }
    /* APB_BUS, MUTEX0, RDMA0, and at least one of OVL0/OVL0_2L must be un-gated (bit == 0). */
    if ((cg0 & (MTK_MM0_CG_APB_BUS | MTK_MM0_CG_DISP_MUTEX0 | MTK_MM0_CG_DISP_RDMA0)) != 0u) {
        return false;
    }
    if ((cg0 & MTK_MM0_CG_DISP_OVL0) != 0u && (cg0 & MTK_MM0_CG_DISP_OVL0_2L) != 0u) {
        return false;
    }
    return true;
}

static inline bool mtk_disp_cg0_block_enabled(uint32_t cg0, MtkDispBlock blk)
{
    switch (blk) {
    case MTK_DISP_BLK_MMSYS:   return true;
    case MTK_DISP_BLK_MUTEX0:  return (cg0 & MTK_MM0_CG_DISP_MUTEX0) == 0u;
    case MTK_DISP_BLK_OVL0:    return (cg0 & MTK_MM0_CG_DISP_OVL0) == 0u;
    case MTK_DISP_BLK_OVL0_2L: return (cg0 & MTK_MM0_CG_DISP_OVL0_2L) == 0u;
    case MTK_DISP_BLK_RDMA0:   return (cg0 & MTK_MM0_CG_DISP_RDMA0) == 0u;
    case MTK_DISP_BLK_DSI0:    return (cg0 & MTK_MM0_CG_DSI0) == 0u;
    default:                   return false;
    }
}

static inline int mtk_disp_probe_mmsys(MtkDispHwState *s)
{
    if (!s || !s->block_present[MTK_DISP_BLK_MMSYS] || !s->ops.read32) {
        return MTK_DISP_ERR_UNMAPPED;
    }
    const uint32_t cg0 = mtk_disp_rd(s, MTK_DISP_BLK_MMSYS, MTK_MMSYS_CG_CON0);
    const uint32_t cg1 = mtk_disp_rd(s, MTK_DISP_BLK_MMSYS, MTK_MMSYS_CG_CON1);
    const uint32_t ovl_con = mtk_disp_rd(s, MTK_DISP_BLK_MMSYS, MTK_MMSYS_OVL_CON);
    const uint32_t mout0 = mtk_disp_rd(s, MTK_DISP_BLK_MMSYS, MTK_MMSYS_OVL0_MOUT_EN);
    const uint32_t mout2l = mtk_disp_rd(s, MTK_DISP_BLK_MMSYS, MTK_MMSYS_OVL0_2L_MOUT_EN);

    s->cg_con0 = cg0;
    s->cg_con1 = cg1;
    s->mmsys_ovl_con = ovl_con;

    if (!mtk_disp_mmsys_probe_alive(cg0, cg1, ovl_con, mout0, mout2l)) {
        return MTK_DISP_ERR_DEAD_BUS;
    }
    return MTK_DISP_OK;
}

/* -------------------------------------------------------------------------
 * Stage 2: Active OVL0 / OVL0_2L Scanout Discovery
 * Prefers the layer whose OVL_L_ADDR matches hint_fb_phys (from PE_state.video),
 * otherwise picks the first enabled layer with a valid non-zero scanout address.
 * ------------------------------------------------------------------------- */
static inline int mtk_disp_discover_active_ovl(MtkDispHwState *s, uint64_t hint_fb_phys)
{
    if (!s) {
        return MTK_DISP_ERR_INVALID;
    }
    s->active_ovl_found = false;

    const MtkDispBlock candidates[2] = { MTK_DISP_BLK_OVL0, MTK_DISP_BLK_OVL0_2L };
    const uint32_t max_layers[2] = { 4u, 2u };
    const uint32_t hint32 = (hint_fb_phys != 0ULL && hint_fb_phys <= 0xFFFFFFFFULL)
                                ? (uint32_t)hint_fb_phys
                                : 0u;

    bool have_fallback = false;
    MtkDispBlock fb_blk = MTK_DISP_BLK_OVL0;
    uint32_t fb_layer = 0u;
    uint32_t fb_en = 0u;
    uint32_t fb_roi = 0u;
    uint32_t fb_addr = 0u;
    uint32_t fb_con = 0u;
    uint32_t fb_pitch = 0u;

    for (unsigned c = 0u; c < 2u; ++c) {
        const MtkDispBlock blk = candidates[c];
        if (!s->block_present[blk] || !mtk_disp_cg0_block_enabled(s->cg_con0, blk)) {
            continue;
        }
        const uint32_t en = mtk_disp_rd(s, blk, MTK_OVL_EN);
        if (en == 0xFFFFFFFFu || (en & MTK_OVL_EN_BIT) == 0u) {
            continue;
        }
        const uint32_t src_con = mtk_disp_rd(s, blk, MTK_OVL_SRC_CON);
        const uint32_t roi = mtk_disp_rd(s, blk, MTK_OVL_ROI_SIZE);
        const uint32_t roi_w = roi & 0x1FFFu;
        const uint32_t roi_h = (roi >> 16) & 0x1FFFu;
        if (roi_w == 0u || roi_h == 0u) {
            continue;
        }
        for (uint32_t layer = 0u; layer < max_layers[c]; ++layer) {
            if ((src_con & (1u << layer)) == 0u) {
                continue;
            }
            const uint32_t addr = mtk_disp_rd(s, blk, MTK_OVL_L_ADDR(layer));
            const uint32_t con = mtk_disp_rd(s, blk, MTK_OVL_L_CON(layer));
            const uint32_t pitch = mtk_disp_rd(s, blk, MTK_OVL_L_PITCH(layer));
            if (addr == 0u || addr == 0xFFFFFFFFu) {
                continue;
            }
            if (hint32 != 0u && addr == hint32) {
                s->active_ovl = blk;
                s->active_layer = layer;
                s->roi_width = roi_w;
                s->roi_height = roi_h;
                s->saved_ovl_con = con;
                s->saved_ovl_pitch = pitch;
                s->current_addr = addr;
                s->current_stride = pitch & MTK_OVL_PITCH_LSB_MASK;
                s->ovl_bypass_shadow = (en & MTK_OVL_BYPASS_SHADOW) != 0u;
                s->alpha_bypass_enabled =
                    ((con & MTK_OVL_CON_AEN) == 0u) &&
                    ((con & MTK_OVL_CON_ALPHA_MASK) == 0xFFu) &&
                    ((pitch & MTK_OVL_CONST_BLEND) != 0u);
                s->active_ovl_found = true;
                return MTK_DISP_OK;
            }
            if (!have_fallback) {
                have_fallback = true;
                fb_blk = blk;
                fb_layer = layer;
                fb_en = en;
                fb_roi = roi;
                fb_addr = addr;
                fb_con = con;
                fb_pitch = pitch;
            }
        }
    }

    if (!have_fallback) {
        return MTK_DISP_ERR_NO_LAYER;
    }

    s->active_ovl = fb_blk;
    s->active_layer = fb_layer;
    s->roi_width = fb_roi & 0x1FFFu;
    s->roi_height = (fb_roi >> 16) & 0x1FFFu;
    s->saved_ovl_con = fb_con;
    s->saved_ovl_pitch = fb_pitch;
    s->current_addr = fb_addr;
    s->current_stride = fb_pitch & MTK_OVL_PITCH_LSB_MASK;
    s->ovl_bypass_shadow = (fb_en & MTK_OVL_BYPASS_SHADOW) != 0u;
    s->alpha_bypass_enabled =
        ((fb_con & MTK_OVL_CON_AEN) == 0u) &&
        ((fb_con & MTK_OVL_CON_ALPHA_MASK) == 0xFFu) &&
        ((fb_pitch & MTK_OVL_CONST_BLEND) != 0u);
    s->active_ovl_found = true;
    return MTK_DISP_OK;
}

/* -------------------------------------------------------------------------
 * DISP_MUTEX0 Atomic Shadow Lock / Release (mtk-mutex.c:1085-1098)
 * ------------------------------------------------------------------------- */
static inline int mtk_disp_mutex0_acquire(MtkDispHwState *s, uint32_t timeout_us)
{
    if (!s || !s->block_present[MTK_DISP_BLK_MUTEX0]) {
        return MTK_DISP_ERR_UNMAPPED;
    }
    mtk_disp_wr(s, MTK_DISP_BLK_MUTEX0, MTK_MUTEX_EN(0u), 1u);
    mtk_disp_wr(s, MTK_DISP_BLK_MUTEX0, MTK_MUTEX_GET(0u), 1u);

    uint32_t elapsed = 0u;
    for (;;) {
        const uint32_t val = mtk_disp_rd(s, MTK_DISP_BLK_MUTEX0, MTK_MUTEX_GET(0u));
        if ((val & MTK_MUTEX_INT_MUTEX) != 0u) {
            return MTK_DISP_OK;
        }
        if (elapsed >= timeout_us) {
            mtk_disp_wr(s, MTK_DISP_BLK_MUTEX0, MTK_MUTEX_GET(0u), 0u);
            s->mutex_timeouts += 1u;
            return MTK_DISP_ERR_TIMEOUT;
        }
        mtk_disp_delay_us(s, 10u);
        elapsed += 10u;
    }
}

static inline void mtk_disp_mutex0_release(const MtkDispHwState *s)
{
    if (!s || !s->block_present[MTK_DISP_BLK_MUTEX0]) {
        return;
    }
    mtk_disp_wr(s, MTK_DISP_BLK_MUTEX0, MTK_MUTEX_GET(0u), 0u);
}

/* -------------------------------------------------------------------------
 * Feature 1: Hardware OVL0 / OVL0_2L Constant-Alpha Bypass
 * Clears OVL_CON_AEN (bit 8), sets constant alpha = 0xFF, sets OVL_CONST_BLEND
 * (bit 28 of OVL_L_PITCH) so OVL completely ignores per-pixel alpha in memory
 * (mtk_disp_ovl.c:568-575), and sets ROI_BGCLR to opaque black 0xFF000000.
 * ------------------------------------------------------------------------- */
static inline int mtk_disp_ovl_set_alpha_bypass(MtkDispHwState *s, bool enable)
{
    if (!s || !s->active_ovl_found) {
        return MTK_DISP_ERR_NO_LAYER;
    }
    const MtkDispBlock ovl = s->active_ovl;
    const uint32_t layer = s->active_layer;

    bool locked = false;
    if (!s->ovl_bypass_shadow && s->block_present[MTK_DISP_BLK_MUTEX0]) {
        const int rc = mtk_disp_mutex0_acquire(s, 10000u);
        if (rc != MTK_DISP_OK) {
            return rc;
        }
        locked = true;
    }

    uint32_t con = mtk_disp_rd(s, ovl, MTK_OVL_L_CON(layer));
    uint32_t pitch = mtk_disp_rd(s, ovl, MTK_OVL_L_PITCH(layer));
    if (enable) {
        con = (con & ~(MTK_OVL_CON_AEN | MTK_OVL_CON_ALPHA_MASK)) | 0xFFu;
        pitch |= MTK_OVL_CONST_BLEND;
    } else {
        con = (con & ~(MTK_OVL_CON_AEN | MTK_OVL_CON_ALPHA_MASK)) |
              (s->saved_ovl_con & (MTK_OVL_CON_AEN | MTK_OVL_CON_ALPHA_MASK));
        pitch = (pitch & ~MTK_OVL_CONST_BLEND) | (s->saved_ovl_pitch & MTK_OVL_CONST_BLEND);
    }

    mtk_disp_wr(s, ovl, MTK_OVL_ROI_BGCLR, MTK_OVL_ROI_BGCLR_OPAQUE_BLACK);
    mtk_disp_wr(s, ovl, MTK_OVL_L_CON(layer), con);
    mtk_disp_wr(s, ovl, MTK_OVL_L_PITCH(layer), pitch);

    if (locked) {
        mtk_disp_mutex0_release(s);
    }

    const uint32_t verify_con = mtk_disp_rd(s, ovl, MTK_OVL_L_CON(layer));
    const uint32_t verify_pitch = mtk_disp_rd(s, ovl, MTK_OVL_L_PITCH(layer));
    if (enable) {
        if ((verify_con & MTK_OVL_CON_AEN) != 0u ||
            (verify_con & MTK_OVL_CON_ALPHA_MASK) != 0xFFu ||
            (verify_pitch & MTK_OVL_CONST_BLEND) == 0u) {
            return MTK_DISP_ERR_VERIFY;
        }
        s->alpha_bypass_enabled = true;
    } else {
        s->alpha_bypass_enabled = false;
    }
    return MTK_DISP_OK;
}

/* -------------------------------------------------------------------------
 * Feature 2: Atomic Scanout Address Flip (OVL_L_ADDR + DISP_MUTEX0 commit)
 * ------------------------------------------------------------------------- */
static inline bool mtk_disp_fourcc_to_ovl_fmt(uint32_t fourcc, uint32_t *out_fmt)
{
    if (!out_fmt) {
        return false;
    }
    switch (fourcc) {
    case MTK_DISP_FMT_BGRA8:
        *out_fmt = MTK_OVL_CLRFMT_ARGB8888;
        return true;
    case MTK_DISP_FMT_RGBA8:
        *out_fmt = MTK_OVL_CLRFMT_ABGR8888;
        return true;
    case MTK_DISP_FMT_ARGB8:
        *out_fmt = MTK_OVL_CLRFMT_BGRA8888;
        return true;
    default:
        return false;
    }
}

static inline int mtk_disp_flip_scanout(MtkDispHwState *s, uint64_t phys_addr,
                                        uint32_t stride_bytes, uint32_t fourcc)
{
    if (!s || !s->active_ovl_found) {
        return MTK_DISP_ERR_NO_LAYER;
    }
    /* MT6789 OVL_L_ADDR is 32-bit; refuse >4 GiB or unaligned addresses safely. */
    if (phys_addr == 0ULL || (phys_addr & 0xFULL) != 0ULL) {
        return MTK_DISP_ERR_INVALID;
    }
    if (phys_addr > 0xFFFFFFFFULL) {
        return MTK_DISP_ERR_ADDR_64;
    }
    if (stride_bytes != 0u) {
        const uint32_t min_stride = s->roi_width * 4u;
        if (stride_bytes < min_stride || stride_bytes > MTK_OVL_PITCH_LSB_MASK ||
            (stride_bytes & 0x3u) != 0u) {
            return MTK_DISP_ERR_INVALID;
        }
    }
    uint32_t fmt_bits = 0u;
    if (fourcc != MTK_DISP_FMT_KEEP && !mtk_disp_fourcc_to_ovl_fmt(fourcc, &fmt_bits)) {
        return MTK_DISP_ERR_INVALID;
    }

    const MtkDispBlock ovl = s->active_ovl;
    const uint32_t layer = s->active_layer;

    bool locked = false;
    if (!s->ovl_bypass_shadow && s->block_present[MTK_DISP_BLK_MUTEX0]) {
        const int rc = mtk_disp_mutex0_acquire(s, 10000u);
        if (rc != MTK_DISP_OK) {
            return rc;
        }
        locked = true;
    }

    if (fourcc != MTK_DISP_FMT_KEEP) {
        uint32_t con = mtk_disp_rd(s, ovl, MTK_OVL_L_CON(layer));
        con = (con & ~MTK_OVL_CON_FMT_CLEAR_MASK) | fmt_bits;
        mtk_disp_wr(s, ovl, MTK_OVL_L_CON(layer), con);
    }
    if (stride_bytes != 0u) {
        uint32_t pitch = mtk_disp_rd(s, ovl, MTK_OVL_L_PITCH(layer));
        pitch = (pitch & ~MTK_OVL_PITCH_LSB_MASK) | (stride_bytes & MTK_OVL_PITCH_LSB_MASK);
        mtk_disp_wr(s, ovl, MTK_OVL_L_PITCH(layer), pitch);
        s->current_stride = stride_bytes;
    }
    mtk_disp_wr(s, ovl, MTK_OVL_L_ADDR(layer), (uint32_t)phys_addr);

    if (locked) {
        mtk_disp_mutex0_release(s);
    }

    s->current_addr = (uint32_t)phys_addr;
    s->flip_count += 1ULL;
    return MTK_DISP_OK;
}

/* -------------------------------------------------------------------------
 * Feature 3: Hardware VSync / Frame-Done Status & Wait (RDMA0 + DSI0)
 * ------------------------------------------------------------------------- */
static inline void mtk_disp_rdma_enable_vsync_irq(const MtkDispHwState *s, bool enable)
{
    if (!s || !s->block_present[MTK_DISP_BLK_RDMA0]) {
        return;
    }
    uint32_t en = mtk_disp_rd(s, MTK_DISP_BLK_RDMA0, MTK_RDMA_INT_ENABLE);
    if (enable) {
        mtk_disp_wr(s, MTK_DISP_BLK_RDMA0, MTK_RDMA_INT_STATUS, 0u);
        en |= MTK_RDMA_FRAME_END_INT;
    } else {
        en &= ~MTK_RDMA_FRAME_END_INT;
    }
    mtk_disp_wr(s, MTK_DISP_BLK_RDMA0, MTK_RDMA_INT_ENABLE, en);
}

static inline bool mtk_disp_poll_vsync_once(MtkDispHwState *s,
                                            uint32_t *out_rdma_sta,
                                            uint32_t *out_dsi_sta)
{
    bool fired = false;
    uint32_t rdma_sta = 0u;
    uint32_t dsi_sta = 0u;

    if (s && s->block_present[MTK_DISP_BLK_RDMA0]) {
        rdma_sta = mtk_disp_rd(s, MTK_DISP_BLK_RDMA0, MTK_RDMA_INT_STATUS);
        if (rdma_sta != 0xFFFFFFFFu &&
            (rdma_sta & (MTK_RDMA_FRAME_END_INT | MTK_RDMA_FRAME_START_INT)) != 0u) {
            mtk_disp_wr(s, MTK_DISP_BLK_RDMA0, MTK_RDMA_INT_STATUS, 0u);
            fired = true;
        }
    }
    if (s && s->block_present[MTK_DISP_BLK_DSI0]) {
        dsi_sta = mtk_disp_rd(s, MTK_DISP_BLK_DSI0, MTK_DSI_INTSTA);
        const uint32_t mask = MTK_DSI_VM_DONE_INT | MTK_DSI_TE_RDY_INT;
        if (dsi_sta != 0xFFFFFFFFu && (dsi_sta & mask) != 0u) {
            mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_RACK, MTK_DSI_RACK_BIT);
            mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_INTSTA, dsi_sta & ~mask);
            fired = true;
        }
    }
    if (out_rdma_sta) {
        *out_rdma_sta = rdma_sta;
    }
    if (out_dsi_sta) {
        *out_dsi_sta = dsi_sta;
    }
    if (fired && s) {
        s->vsync_count += 1ULL;
    }
    return fired;
}

static inline int mtk_disp_wait_vsync(MtkDispHwState *s, uint32_t timeout_us)
{
    if (!s || (!s->block_present[MTK_DISP_BLK_RDMA0] && !s->block_present[MTK_DISP_BLK_DSI0])) {
        return MTK_DISP_ERR_UNMAPPED;
    }
    uint32_t elapsed = 0u;
    for (;;) {
        if (mtk_disp_poll_vsync_once(s, NULL, NULL)) {
            return MTK_DISP_OK;
        }
        if (elapsed >= timeout_us) {
            return MTK_DISP_ERR_TIMEOUT;
        }
        mtk_disp_delay_us(s, 250u);
        elapsed += 250u;
    }
}

/* -------------------------------------------------------------------------
 * Feature 4: DSI0 LP Short DCS Transfer & IL79505A Panel Sleep / Wake
 * Keeps AVDD/AVEE powered and DSI lanes in LP11 so wake restores instantly
 * with DCS 0x11 + 0x29 without needing a full 195-cmd cold panel init.
 * ------------------------------------------------------------------------- */
static inline int mtk_disp_dsi_wait_idle(const MtkDispHwState *s, uint32_t timeout_us)
{
    uint32_t elapsed = 0u;
    for (;;) {
        const uint32_t sta = mtk_disp_rd(s, MTK_DISP_BLK_DSI0, MTK_DSI_INTSTA);
        if (sta != 0xFFFFFFFFu && (sta & MTK_DSI_BUSY) == 0u) {
            return MTK_DISP_OK;
        }
        if (elapsed >= timeout_us) {
            return MTK_DISP_ERR_TIMEOUT;
        }
        mtk_disp_delay_us(s, 50u);
        elapsed += 50u;
    }
}

static inline int mtk_disp_dsi_send_dcs_short_lp(MtkDispHwState *s, uint8_t dcs_cmd)
{
    if (!s || !s->block_present[MTK_DISP_BLK_DSI0]) {
        return MTK_DISP_ERR_UNMAPPED;
    }
    int rc = mtk_disp_dsi_wait_idle(s, 30000u);
    if (rc != MTK_DISP_OK) {
        return rc;
    }

    /* Clear stale CMD_DONE before triggering CMDQ. */
    const uint32_t old_sta = mtk_disp_rd(s, MTK_DISP_BLK_DSI0, MTK_DSI_INTSTA);
    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_INTSTA, old_sta & ~MTK_DSI_CMD_DONE_INT);

    /* MT6789 CMDQ slot 0 @ 0xD00: config=SHORT_LP(0), data_id=0x05, data0=dcs_cmd, data1=0 */
    const uint32_t cmdq_word =
        ((uint32_t)dcs_cmd << 16) |
        ((uint32_t)MTK_MIPI_DSI_DCS_SHORT_WRITE_0 << 8) |
        MTK_DSI_CMDQ_SHORT_LP;
    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_CMDQ_BASE, cmdq_word);
    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_CMDQ_SIZE, MTK_DSI_CMDQ_SIZE_SEL | 1u);

    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_START, 0u);
    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_START, 1u);

    uint32_t elapsed = 0u;
    for (;;) {
        const uint32_t sta = mtk_disp_rd(s, MTK_DISP_BLK_DSI0, MTK_DSI_INTSTA);
        if (sta != 0xFFFFFFFFu && (sta & MTK_DSI_CMD_DONE_INT) != 0u) {
            mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_RACK, MTK_DSI_RACK_BIT);
            mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_INTSTA, sta & ~MTK_DSI_CMD_DONE_INT);
            s->dsi_cmd_count += 1u;
            return MTK_DISP_OK;
        }
        if (elapsed >= 50000u) {
            return MTK_DISP_ERR_TIMEOUT;
        }
        mtk_disp_delay_us(s, 50u);
        elapsed += 50u;
    }
}

static inline int mtk_disp_panel_sleep(MtkDispHwState *s)
{
    if (!s || !s->block_present[MTK_DISP_BLK_DSI0]) {
        return MTK_DISP_ERR_UNMAPPED;
    }
    if (s->panel_sleeping) {
        return MTK_DISP_OK;
    }
    const uint32_t mode = mtk_disp_rd(s, MTK_DISP_BLK_DSI0, MTK_DSI_MODE_CTRL);
    if (mode == 0xFFFFFFFFu) {
        return MTK_DISP_ERR_DEAD_BUS;
    }
    if ((mode & MTK_DSI_MODE_MASK) != MTK_DSI_CMD_MODE) {
        s->saved_dsi_mode = mode;
        mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_START, 0u);
        mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_MODE_CTRL, MTK_DSI_CMD_MODE);
        const int rc = mtk_disp_dsi_wait_idle(s, 40000u);
        if (rc != MTK_DISP_OK) {
            mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_MODE_CTRL, mode);
            mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_START, 1u);
            return rc;
        }
    } else if (s->saved_dsi_mode == 0u) {
        s->saved_dsi_mode = MTK_DSI_BURST_MODE;
    }

    int rc = mtk_disp_dsi_send_dcs_short_lp(s, MTK_DCS_SET_DISPLAY_OFF);
    if (rc != MTK_DISP_OK) {
        return rc;
    }
    mtk_disp_sleep_ms(s, MTK_IL79505A_DISPLAY_OFF_MS);

    rc = mtk_disp_dsi_send_dcs_short_lp(s, MTK_DCS_ENTER_SLEEP_MODE);
    if (rc != MTK_DISP_OK) {
        return rc;
    }
    mtk_disp_sleep_ms(s, MTK_IL79505A_SLEEP_IN_MS);

    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_START, 0u);
    s->panel_sleeping = true;
    return MTK_DISP_OK;
}

static inline int mtk_disp_panel_wake(MtkDispHwState *s)
{
    if (!s || !s->block_present[MTK_DISP_BLK_DSI0]) {
        return MTK_DISP_ERR_UNMAPPED;
    }
    if (!s->panel_sleeping) {
        return MTK_DISP_OK;
    }

    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_MODE_CTRL, MTK_DSI_CMD_MODE);
    int rc = mtk_disp_dsi_send_dcs_short_lp(s, MTK_DCS_EXIT_SLEEP_MODE);
    if (rc != MTK_DISP_OK) {
        return rc;
    }
    mtk_disp_sleep_ms(s, MTK_IL79505A_SLEEP_OUT_MS);

    rc = mtk_disp_dsi_send_dcs_short_lp(s, MTK_DCS_SET_DISPLAY_ON);
    if (rc != MTK_DISP_OK) {
        return rc;
    }
    mtk_disp_sleep_ms(s, MTK_IL79505A_DISPLAY_ON_MS);

    const uint32_t restore_mode =
        (s->saved_dsi_mode & MTK_DSI_MODE_MASK) != MTK_DSI_CMD_MODE
            ? s->saved_dsi_mode
            : MTK_DSI_BURST_MODE;
    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_MODE_CTRL, restore_mode);
    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_START, 0u);
    mtk_disp_wr(s, MTK_DISP_BLK_DSI0, MTK_DSI_START, 1u);

    s->panel_sleeping = false;
    return MTK_DISP_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_DISP_HW_H */
