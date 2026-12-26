/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * ARM Mali-G57 MC2 (Valhall Gen 1 JM, arch v9, id 0x9093 r0p1) hardware
 * descriptor & job-chain emitters for NativeMaliMetal.bundle.
 *
 * Pure C11 / C++20, zero Apple/XNU dependencies. Every offset, size, alignment,
 * and bitfield is verified directly against Mesa's Valhall v9 genxml:
 *   nura/repos/mali-panvk/src/panfrost/genxml/v9.xml
 *   nura/repos/mali-panvk/src/panfrost/lib/pan_fb.c
 *   nura/repos/mali-panvk/src/panfrost/lib/pan_desc.c
 */
#ifndef CPDAY11_VALHALL_V9_DESC_H
#define CPDAY11_VALHALL_V9_DESC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if !defined(CPDAY11_MALI_NO_STDLIB_HDRS)
#include <string.h>
#else
#ifdef __cplusplus
extern "C" {
#endif
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);
#ifdef __cplusplus
}
#endif
#endif

#ifdef __cplusplus
extern "C" {
#define VALHALL_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#else
#define VALHALL_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

/* ============================================================================
 * 1. Core Valhall v9 Architectural Constants (v9.xml)
 * ============================================================================ */

#define VALHALL_ARCH                    9u
#define VALHALL_PRODUCT_G57_MTK         0x9093u
#define VALHALL_JOB_ALIGN               128u
#define VALHALL_DESC_ALIGN_64           64u
#define VALHALL_DESC_ALIGN_32           32u
#define VALHALL_TILE_SHIFT              4u       /* 16x16 tiles (pan_pack_helpers.h:177) */
#define VALHALL_TILE_SIZE               16u
#define VALHALL_MAX_WG_SIZE             256u     /* PAN_MAX_HW_WORKGROUP_SIZE */

/* Job Type enum (v9.xml:37-48) */
#define VALHALL_JOB_TYPE_NULL           1u
#define VALHALL_JOB_TYPE_WRITE_VALUE    2u
#define VALHALL_JOB_TYPE_CACHE_FLUSH    3u
#define VALHALL_JOB_TYPE_COMPUTE        4u
#define VALHALL_JOB_TYPE_TILER          7u
#define VALHALL_JOB_TYPE_FRAGMENT       9u
#define VALHALL_JOB_TYPE_INDEXED_VERTEX 10u
#define VALHALL_JOB_TYPE_MALLOC_VERTEX  11u
#define VALHALL_JOB_TYPE_FULLSCREEN     12u

/* Write Value Type enum (v9.xml:1477-1485) */
#define VALHALL_WV_CYCLES               1u
#define VALHALL_WV_TIMESTAMP            2u
#define VALHALL_WV_ZERO                 3u
#define VALHALL_WV_IMM_8                4u
#define VALHALL_WV_IMM_16               5u
#define VALHALL_WV_IMM_32               6u
#define VALHALL_WV_IMM_64               7u

/* Descriptor Type enum (v9.xml:56-65) */
#define VALHALL_DESC_NULL               0u
#define VALHALL_DESC_SAMPLER            1u
#define VALHALL_DESC_TEXTURE            2u
#define VALHALL_DESC_ATTRIBUTE          5u
#define VALHALL_DESC_DEPTH_STENCIL      7u
#define VALHALL_DESC_SHADER             8u
#define VALHALL_DESC_BUFFER             9u
#define VALHALL_DESC_PLANE              10u

/* Buffer Type enum (v9.xml:67-72) */
#define VALHALL_BUF_TYPE_SIMPLE         1u
#define VALHALL_BUF_TYPE_TILER_HEAP     2u
#define VALHALL_BUF_TYPE_STRUCTURE      3u
#define VALHALL_BUF_TYPE_VERTEX_PACKET  4u

/* Shader Stage enum (v9.xml:50-54) */
#define VALHALL_STAGE_COMPUTE           1u
#define VALHALL_STAGE_FRAGMENT          2u
#define VALHALL_STAGE_VERTEX            3u

/* Draw Mode enum (v9.xml:74-89) */
#define VALHALL_DRAW_NONE               0u
#define VALHALL_DRAW_POINTS             1u
#define VALHALL_DRAW_LINES              2u
#define VALHALL_DRAW_LINE_STRIP         4u
#define VALHALL_DRAW_TRIANGLES          8u
#define VALHALL_DRAW_TRIANGLE_STRIP     10u

/* Index Type enum (v9.xml:443-448) */
#define VALHALL_INDEX_NONE              0u
#define VALHALL_INDEX_UINT8             1u
#define VALHALL_INDEX_UINT16            2u
#define VALHALL_INDEX_UINT32            3u

/* Block Format enum (v9.xml:411-418) */
#define VALHALL_BLOCK_NO_WRITE          0u
#define VALHALL_BLOCK_TILED_U           1u
#define VALHALL_BLOCK_LINEAR            2u
#define VALHALL_BLOCK_AFBC              12u

/* Tile Render Order enum (v9.xml:484-490) */
#define VALHALL_TILE_ORDER_Z            0u
#define VALHALL_TILE_ORDER_HORIZONTAL   1u
#define VALHALL_TILE_ORDER_VERTICAL     2u

/* Color Buffer Internal Format enum (v9.xml:970-987) */
#define VALHALL_CB_FMT_R8G8B8A8         1u
#define VALHALL_CB_FMT_R10G10B10A2      2u
#define VALHALL_CB_FMT_R16F             16u
#define VALHALL_CB_FMT_RG16F            17u
#define VALHALL_CB_FMT_RGBA16F          18u
#define VALHALL_CB_FMT_RAW8             32u
#define VALHALL_CB_FMT_RAW16            33u
#define VALHALL_CB_FMT_RAW32            34u

/* Color Writeback Format enum (v9.xml:989-1034) */
#define VALHALL_WB_FMT_R8               16u
#define VALHALL_WB_FMT_R8G8             17u
#define VALHALL_WB_FMT_R8G8B8           18u
#define VALHALL_WB_FMT_R8G8B8A8         19u
#define VALHALL_WB_FMT_R10G10B10A2      24u
#define VALHALL_WB_FMT_RGBA16F          19u  /* Float Color Format RGBA16F = 19 */

/* Channel & 12-bit Component Swizzle helper (v9.xml:16-23, pan_util.c:15-25) */
#define VALHALL_CH_R                    0u
#define VALHALL_CH_G                    1u
#define VALHALL_CH_B                    2u
#define VALHALL_CH_A                    3u
#define VALHALL_CH_0                    4u
#define VALHALL_CH_1                    5u

static inline uint32_t valhall_swizzle(uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3) {
    return ((c0 & 7u) << 0) | ((c1 & 7u) << 3) | ((c2 & 7u) << 6) | ((c3 & 7u) << 9);
}

#define VALHALL_SWIZZLE_RGBA            0x688u  /* R,G,B,A */
#define VALHALL_SWIZZLE_BGRA            0x60Au  /* B,G,R,A */
#define VALHALL_SWIZZLE_R001            0xB20u  /* R,0,0,1 */
#define VALHALL_SWIZZLE_RG01            0xB08u  /* R,G,0,1 */

/* Blend Mode enum (v9.xml:580-585) */
#define VALHALL_BLEND_MODE_SHADER       0u
#define VALHALL_BLEND_MODE_OPAQUE       1u
#define VALHALL_BLEND_MODE_FIXED        2u
#define VALHALL_BLEND_MODE_OFF          3u

/* Tie-Break Rule (v9.xml:1065-1074) */
#define VALHALL_TIE_BREAK_MINUS180_IN   2u

/* Z Internal Format (v9.xml:1090-1094) */
#define VALHALL_Z_FMT_D16               0u
#define VALHALL_Z_FMT_D24               1u
#define VALHALL_Z_FMT_D32               2u

/* Texture Dimension (v9.xml:467-473) */
#define VALHALL_TEX_DIM_CUBE            0u
#define VALHALL_TEX_DIM_1D              1u
#define VALHALL_TEX_DIM_2D              2u
#define VALHALL_TEX_DIM_3D              3u

/* Plane Type & Clump Enums (v9.xml:692-715) */
#define VALHALL_PLANE_NULL              0u
#define VALHALL_PLANE_GENERIC           1u
#define VALHALL_CLUMP_TILED_U           1u
#define VALHALL_CLUMP_LINEAR            2u
#define VALHALL_CLUMP_FMT_RAW8          0u
#define VALHALL_CLUMP_FMT_RAW16         1u
#define VALHALL_CLUMP_FMT_RAW32         2u
#define VALHALL_CLUMP_FMT_RAW64         3u
#define VALHALL_CLUMP_FMT_RAW128        4u

/* Wrap / Mipmap / Compare Enums (v9.xml:98-107, 420-482) */
#define VALHALL_WRAP_REPEAT             8u
#define VALHALL_WRAP_CLAMP_TO_EDGE      9u
#define VALHALL_MIPMAP_NEAREST          0u
#define VALHALL_MIPMAP_NONE             1u
#define VALHALL_FUNC_NEVER              0u
#define VALHALL_FUNC_ALWAYS             7u

/* 22-bit Valhall Pixel Format helpers (pan_format.h:323, v9.xml:115-340):
 *   bits [11:0]  = RGB Component Order (0=RGBA, 4=BGRA, 16=RGB1)
 *   bits [19:12] = Format enum (187=RGBA8_UNORM, 237=RGBA8_TB, 223=RGBA16F, 163=R8_UNORM, 171=RG8_UNORM)
 *   bit  [20]    = sRGB */
#define VALHALL_PIXFMT_RGBA8_UNORM      ((UINT32_C(187) << 12) | UINT32_C(0))
#define VALHALL_PIXFMT_RGBA8_SRGB       (VALHALL_PIXFMT_RGBA8_UNORM | (UINT32_C(1) << 20))
#define VALHALL_PIXFMT_BGRA8_UNORM      ((UINT32_C(187) << 12) | UINT32_C(4))
#define VALHALL_PIXFMT_BGRA8_SRGB       (VALHALL_PIXFMT_BGRA8_UNORM | (UINT32_C(1) << 20))
#define VALHALL_PIXFMT_R8_UNORM         ((UINT32_C(163) << 12) | UINT32_C(16))
#define VALHALL_PIXFMT_RG8_UNORM        ((UINT32_C(171) << 12) | UINT32_C(16))
#define VALHALL_PIXFMT_RGBA16F          ((UINT32_C(223) << 12) | UINT32_C(0))

/* Internal Conversion memory format for Blend / ST_TILE (pan_format.c:22-37) */
#define VALHALL_CONV_RGBA8_TB           ((UINT32_C(237) << 12) | UINT32_C(0))
#define VALHALL_CONV_RGBA8_TB_SRGB      (VALHALL_CONV_RGBA8_TB | (UINT32_C(1) << 20))
#define VALHALL_CONV_RGB10A2_TB         ((UINT32_C(238) << 12) | UINT32_C(0))
#define VALHALL_CONV_RGBA16F            ((UINT32_C(223) << 12) | UINT32_C(0))

/* Fixed-function 12-bit Blend Function encodings (v9.xml:532-569, pan_blend.c:329-427):
 *   A + (B * C): [1:0]=A, [3]=negA, [5:4]=B, [7]=negB, [10:8]=C, [11]=invC */
#define VALHALL_BLEND_FN_OPAQUE         UINT32_C(0x132) /* Src + Dst * 0 */
#define VALHALL_BLEND_FN_ALPHA_OVER     UINT32_C(0x503) /* Dst + (Src - Dst) * SrcA */
#define VALHALL_BLEND_FN_PREMUL_OVER    UINT32_C(0xD32) /* Src + Dst * (1 - SrcA) */
#define VALHALL_BLEND_EQ(rgb, alpha, mask) \
    (((rgb) & 0xFFFu) | (((alpha) & 0xFFFu) << 12) | (((mask) & 0xFu) << 28))

/* Resource Table size alignment (v9.xml:1523) */
#define VALHALL_RES_TABLE_ALIGN_ENTRIES 4u

static inline uint32_t valhall_f32_to_u32(float v) {
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

static inline uint32_t valhall_log2_u32(uint32_t v) {
    uint32_t l = 0u;
    while (v > 1u) {
        v >>= 1;
        ++l;
    }
    return l;
}

/* ============================================================================
 * 2. Packed Hardware Descriptor Structs (Exact v9.xml Layouts)
 * ============================================================================ */

/* Job Header (32 B, align 128 — v9.xml:1444-1458) */
typedef struct ValhallJobHeader {
    uint32_t exception_status;      /* word 0: 0 on submit; GPU writes 0x01 DONE */
    uint32_t first_incomplete_task; /* word 1 */
    uint64_t fault_pointer;         /* words 2..3 */
    uint32_t flags_and_index;       /* word 4: [7:1]=type, [8]=barrier, [11]=suppress_prefetch, [31:16]=idx */
    uint32_t dependencies;          /* word 5: [15:0]=dep1, [31:16]=dep2 */
    uint64_t next;                  /* words 6..7: 128B-aligned next job IOVA (or 0) */
} ValhallJobHeader;
VALHALL_STATIC_ASSERT(sizeof(ValhallJobHeader) == 32u, "ValhallJobHeader size mismatch");

/* Write Value Job (64 B, align 128 — v9.xml:1487-1508) */
typedef struct ValhallWriteValueJob {
    ValhallJobHeader hdr;           /* bytes 0..31 */
    uint64_t address;               /* bytes 32..39 */
    uint32_t write_type;            /* bytes 40..43 */
    uint32_t reserved;              /* bytes 44..47 */
    uint64_t immediate_value;       /* bytes 48..55 */
    uint64_t pad;                   /* bytes 56..63 */
} ValhallWriteValueJob;
VALHALL_STATIC_ASSERT(sizeof(ValhallWriteValueJob) == 64u, "ValhallWriteValueJob size mismatch");

/* Cache Flush Job (64 B, align 128 — v9.xml:1493-1513) */
typedef struct ValhallCacheFlushJob {
    ValhallJobHeader hdr;           /* bytes 0..31 */
    uint32_t flush_word0;           /* word 0: b0=SC_LS_CLN, b1=SC_LS_INV, b2=SC_OTH_INV, b16=JM_CLN, b17=JM_INV, b24=TIL_CLN, b25=TIL_INV */
    uint32_t flush_word1;           /* word 1: b0=L2_CLN, b1=L2_INV */
    uint32_t pad[6];                /* pad to 64 B */
} ValhallCacheFlushJob;
VALHALL_STATIC_ASSERT(sizeof(ValhallCacheFlushJob) == 64u, "ValhallCacheFlushJob size mismatch");

/* Fragment Job (64 B, align 128 — v9.xml:1460-1475) */
typedef struct ValhallFragmentJob {
    ValhallJobHeader hdr;           /* bytes 0..31 */
    uint32_t bound_min_xy;          /* word 0: [11:0]=min_x>>4, [27:16]=min_y>>4 */
    uint32_t bound_max_xy_flags;    /* word 1: [11:0]=max_x>>4, [27:16]=max_y>>4, [30:28]=order, [31]=has_tem */
    uint64_t framebuffer;           /* words 2..3: tagged Framebuffer Pointer */
    uint64_t tile_enable_map;       /* words 4..5 */
    uint32_t tem_row_stride;        /* word 6: [7:0] */
    uint32_t pad;                   /* word 7 */
} ValhallFragmentJob;
VALHALL_STATIC_ASSERT(sizeof(ValhallFragmentJob) == 64u, "ValhallFragmentJob size mismatch");

/* Framebuffer Parameters (64 B) + Padding (64 B) = MFBD (128 B, align 64 — v9.xml:1109-1150,1429-1435) */
typedef struct ValhallFramebufferDesc {
    uint32_t frame_modes;           /* word 0: [2:0]=pre0, [5:3]=pre1, [8:6]=post, [10:9]=downscale, [31:24]=layer */
    uint32_t reserved1;             /* word 1 */
    uint64_t frame_argument;        /* words 2..3 */
    uint64_t sample_locations;      /* words 4..5 */
    uint64_t frame_shader_dcds;     /* words 6..7 */
    uint32_t width_height;          /* word 8: [15:0]=width-1, [31:16]=height-1 */
    uint32_t bound_min_xy;          /* word 9: [15:0]=min_x_px, [31:16]=min_y_px */
    uint32_t bound_max_xy;          /* word 10: [15:0]=max_x_px, [31:16]=max_y_px */
    uint32_t sample_tile_rt;        /* word 11: samples, pattern, tie_break, tile_size, rt_count-1, cbuf_alloc>>10 */
    uint32_t zs_crc_flags;          /* word 12: s_clear, s/z enable, z_fmt, has_zs_crc, crc/empty_tile */
    uint32_t z_clear_f32;           /* word 13: IEEE-754 float Z clear */
    uint64_t tiler;                 /* words 14..15: Tiler Context GPU IOVA */
    uint32_t padding[16];           /* bytes 64..127: Framebuffer Padding (size=16 dwords) */
} ValhallFramebufferDesc;
VALHALL_STATIC_ASSERT(sizeof(ValhallFramebufferDesc) == 128u, "ValhallFramebufferDesc size mismatch");

/* RGB Render Target (64 B, align 64 — v9.xml:1244-1260) */
typedef struct ValhallRgbRenderTarget {
    uint32_t internal_cfg;          /* word 0: [15:4]=offset>>4, [24]=yuv, [25]=dither_clr, [31:26]=internal_fmt */
    uint32_t writeback_cfg;         /* word 1: [0]=wr_en, [7:3]=wb_fmt, [11:8]=blk_fmt, [13:12]=msaa, [14]=srgb, [15]=dither, [27:16]=swizzle, [31]=clean_tile_wr */
    uint32_t reserved[6];           /* words 2..7 */
    uint64_t wb_base;               /* words 8..9: RT Buffer Base IOVA */
    uint32_t wb_row_stride;         /* word 10: bytes per row */
    uint32_t wb_surface_stride;     /* word 11: bytes per slice (0 for 2D) */
    uint32_t clear_color[4];        /* words 12..15: RT Clear Color 0..3 */
} ValhallRgbRenderTarget;
VALHALL_STATIC_ASSERT(sizeof(ValhallRgbRenderTarget) == 64u, "ValhallRgbRenderTarget size mismatch");

/* Tiler Heap (32 B, align 32 — v9.xml:1372-1381) */
typedef struct ValhallTilerHeap {
    uint32_t header;                /* word 0: [3:0]=9(Buffer), [7:4]=2(TilerHeap), [9:8]=chunk_sz, [11:10]=part */
    uint32_t size;                  /* word 1: 4096-aligned heap size */
    uint64_t base;                  /* words 2..3 */
    uint64_t bottom;                /* words 4..5 */
    uint64_t top;                   /* words 6..7 */
} ValhallTilerHeap;
VALHALL_STATIC_ASSERT(sizeof(ValhallTilerHeap) == 32u, "ValhallTilerHeap size mismatch");

/* Tiler Context (192 B = 48 dwords, align 64 — v9.xml:1413-1427) */
typedef struct ValhallTilerContext {
    uint64_t polygon_list;          /* words 0..1 */
    uint32_t hierarchy_flags;       /* word 2: [12:0]=mask, [15:13]=sample_pat, [16]=upd_cost, [17]=dis_test, [18]=first_pv */
    uint32_t fb_wh;                 /* word 3: [15:0]=fb_w-1, [31:16]=fb_h-1 */
    uint32_t layers;                /* word 4: [7:0]=layer_count-1, [16:8]=layer_offset */
    uint32_t reserved5;             /* word 5 */
    uint64_t heap;                  /* words 6..7: Tiler Heap IOVA */
    uint32_t weights[8];            /* words 8..15 */
    uint32_t reserved16[16];        /* words 16..31 */
    uint32_t state[16];             /* words 32..47 */
} ValhallTilerContext;
VALHALL_STATIC_ASSERT(sizeof(ValhallTilerContext) == 192u, "ValhallTilerContext size mismatch");

/* Shader Program (32 B, align 32 — v9.xml:936-949) */
typedef struct ValhallShaderProgram {
    uint32_t header;                /* word 0: [3:0]=8(Shader), [7:4]=stage, [16]=sup_nan, [18:17]=ftz, [19]=sup_inf, [28]=helpers, [31:30]=reg_alloc */
    uint32_t preload;               /* word 1: [15:0]=R48..R63 preload mask */
    uint64_t binary;                /* words 2..3: Valhall shader binary GPU IOVA */
    uint32_t pad[4];                /* words 4..7 */
} ValhallShaderProgram;
VALHALL_STATIC_ASSERT(sizeof(ValhallShaderProgram) == 32u, "ValhallShaderProgram size mismatch");

/* Shader Environment (64 B, align 64 — v9.xml:1515-1524) */
typedef struct ValhallShaderEnv {
    uint32_t attribute_offset;      /* word 0 */
    uint32_t fau_count;             /* word 1: [7:0] */
    uint32_t reserved[6];           /* words 2..7 */
    uint64_t resources;             /* words 8..9 */
    uint64_t shader;                /* words 10..11: Shader Program IOVA */
    uint64_t thread_storage;        /* words 12..13: Local Storage IOVA */
    uint64_t fau;                   /* words 14..15: Push constants / FAU IOVA */
} ValhallShaderEnv;
VALHALL_STATIC_ASSERT(sizeof(ValhallShaderEnv) == 64u, "ValhallShaderEnv size mismatch");

/* Local Storage (32 B, align 64 — v9.xml:958-968) */
typedef struct ValhallLocalStorage {
    uint32_t tls_size;              /* word 0: [4:0] */
    uint32_t wls_cfg;               /* word 1: [4:0]=log2(wls_instances) (0x1F=none), [6:5]=base, [12:8]=scale */
    uint64_t tls_base_and_mode;     /* words 2..3: [47:0]=base, [63:60]=addr_mode */
    uint64_t wls_base;              /* words 4..5 */
    uint32_t pad[2];                /* words 6..7 */
} ValhallLocalStorage;
VALHALL_STATIC_ASSERT(sizeof(ValhallLocalStorage) == 32u, "ValhallLocalStorage size mismatch");

/* Buffer Descriptor (32 B, align 32 — v9.xml:621-636) */
typedef struct ValhallBufferDesc {
    uint32_t header;                /* word 0: [3:0]=9(Buffer), [7:4]=buffer_type */
    uint32_t size;                  /* word 1 */
    uint64_t address;               /* words 2..3 */
    uint32_t stride;                /* word 4 */
    uint32_t reserved[2];           /* words 5..6 */
    uint32_t conversion;            /* word 7 */
} ValhallBufferDesc;
VALHALL_STATIC_ASSERT(sizeof(ValhallBufferDesc) == 32u, "ValhallBufferDesc size mismatch");

/* Blend Descriptor (16 B, align 16 — v9.xml:610-619) */
typedef struct ValhallBlendDesc {
    uint32_t cfg;                   /* word 0: b0=load_dst, b8=a2o, b9=enable, b10=srgb, b11=round, [31:16]=const */
    uint32_t equation;              /* word 1: [11:0]=rgb, [23:12]=alpha, [31:28]=color_mask */
    uint32_t internal0;             /* word 2: [1:0]=mode, [4:3]=num_comps-1, [19:16]=rt */
    uint32_t internal1;             /* word 3: conversion / blend shader pc */
} ValhallBlendDesc;
VALHALL_STATIC_ASSERT(sizeof(ValhallBlendDesc) == 16u, "ValhallBlendDesc size mismatch");

/* Draw (DCD, 128 B, align 64 — v9.xml:1620-1631) */
typedef struct ValhallDrawDesc {
    uint32_t flags0;                /* word 0 */
    uint32_t flags1;                /* word 1: [15:0]=sample_mask, [23:16]=rt_mask */
    uint32_t vertex_array[3];       /* words 2..4 */
    uint32_t reserved5;             /* word 5 */
    uint32_t min_z_f32;             /* word 6 */
    uint32_t max_z_f32;             /* word 7 */
    uint32_t reserved8[2];          /* words 8..9 */
    uint64_t depth_stencil;         /* words 10..11 */
    uint64_t blend_ptr_and_count;   /* words 12..13: [3:0]=count, [63:4]=addr>>4 */
    uint64_t occlusion;             /* words 14..15 */
    ValhallShaderEnv shader;        /* words 16..31 (64 B) */
} ValhallDrawDesc;
VALHALL_STATIC_ASSERT(sizeof(ValhallDrawDesc) == 128u, "ValhallDrawDesc size mismatch");

/* Compute Job (128 B, align 128 — v9.xml:1526-1546) */
typedef struct ValhallComputeJob {
    ValhallJobHeader hdr;           /* bytes 0..31 */
    uint32_t wg_size_and_merge;     /* word 0: [9:0]=x-1, [19:10]=y-1, [29:20]=z-1, [31]=allow_merge */
    uint32_t task_cfg;              /* word 1: [13:0]=task_inc, [15:14]=task_axis */
    uint32_t wg_count_x;            /* word 2 */
    uint32_t wg_count_y;            /* word 3 */
    uint32_t wg_count_z;            /* word 4 */
    uint32_t offset_x;              /* word 5 */
    uint32_t offset_y;              /* word 6 */
    uint32_t offset_z;              /* word 7 */
    ValhallShaderEnv env;           /* bytes 64..127 */
} ValhallComputeJob;
VALHALL_STATIC_ASSERT(sizeof(ValhallComputeJob) == 128u, "ValhallComputeJob size mismatch");

/* Primitive Block (16 B — v9.xml:644-661) */
typedef struct ValhallPrimitive {
    uint32_t flags;                 /* word 0: [7:0]=draw_mode, [10:8]=index_type, [15]=allow_rot, [16]=lo_z_cull, [17]=hi_z_cull */
    int32_t  base_vertex_offset;    /* word 1 */
    uint32_t instance_offset;       /* word 2 */
    uint32_t index_count;           /* word 3 */
} ValhallPrimitive;
VALHALL_STATIC_ASSERT(sizeof(ValhallPrimitive) == 16u, "ValhallPrimitive size mismatch");

/* Tiler Job (256 B, align 128 — v9.xml:1681-1691) */
typedef struct ValhallTilerJob {
    ValhallJobHeader hdr;           /* bytes 0..31 */
    ValhallPrimitive prim;          /* bytes 32..47 */
    uint32_t instance_count;        /* bytes 48..51 */
    uint32_t vertex_count;          /* bytes 52..55 */
    uint64_t tiler;                 /* bytes 56..63 */
    uint32_t reserved64[10];        /* bytes 64..103 */
    uint32_t scissor_min_xy;        /* bytes 104..107 */
    uint32_t scissor_max_xy;        /* bytes 108..111 */
    uint64_t primitive_size;        /* bytes 112..119 */
    uint64_t indices;               /* bytes 120..127 */
    ValhallDrawDesc  draw;          /* bytes 128..255 */
} ValhallTilerJob;
VALHALL_STATIC_ASSERT(sizeof(ValhallTilerJob) == 256u, "ValhallTilerJob size mismatch");

/* Fullscreen Job (128 B, align 128 — v9.xml:1673-1679) */
typedef struct ValhallFullscreenJob {
    ValhallJobHeader hdr;           /* bytes 0..31 */
    ValhallPrimitive prim;          /* bytes 32..47 */
    uint64_t dcd;                   /* bytes 48..55 */
    uint64_t tiler;                 /* bytes 56..63 */
    uint32_t reserved64[10];        /* bytes 64..103 */
    uint32_t scissor_min_xy;        /* bytes 104..107 */
    uint32_t scissor_max_xy;        /* bytes 108..111 */
    uint32_t pad[4];                /* bytes 112..127 */
} ValhallFullscreenJob;
VALHALL_STATIC_ASSERT(sizeof(ValhallFullscreenJob) == 128u, "ValhallFullscreenJob size mismatch");

/* Resource Table Entry (16 B, align 64 — v9.xml:1548-1552) */
typedef struct ValhallResourceDesc {
    uint64_t addr_and_flags;        /* [55:0]=address, bit 56=contains_descriptors */
    uint64_t size;                  /* bytes */
} ValhallResourceDesc;
VALHALL_STATIC_ASSERT(sizeof(ValhallResourceDesc) == 16u, "ValhallResourceDesc size mismatch");

/* Generic Plane Descriptor (32 B, align 32 — v9.xml:831-840) */
typedef struct ValhallGenericPlaneDesc {
    uint32_t header;                /* [3:0]=10(Plane), [7:4]=1(Generic), [11:8]=ordering, [31:24]=clump_fmt */
    uint32_t size;                  /* plane size bytes */
    uint64_t pointer;               /* GPU IOVA */
    uint32_t row_stride;            /* bytes per row */
    uint32_t reserved5;
    uint32_t slice_stride;          /* bytes per slice */
    uint32_t reserved7;
} ValhallGenericPlaneDesc;
VALHALL_STATIC_ASSERT(sizeof(ValhallGenericPlaneDesc) == 32u, "ValhallGenericPlaneDesc size mismatch");

/* Texture Descriptor (32 B, align 32 — v9.xml:800-818) */
typedef struct ValhallTextureDesc {
    uint32_t header;                /* [3:0]=2(Texture), [6:4]=dim, [9]=norm_coords, [31:10]=pixfmt */
    uint32_t width_height;          /* [15:0]=w-1, [31:16]=h-1 */
    uint32_t swizzle_levels;        /* [11:0]=swizzle, [12]=interleave, [20:16]=levels-1, [28:24]=min_lvl */
    uint32_t lod_samples;           /* [12:0]=min_lod, [15:13]=log2(samples), [28:16]=max_lod */
    uint64_t surfaces;              /* ValhallGenericPlaneDesc GPU IOVA */
    uint32_t array_size;            /* [15:0]=array_size-1 */
    uint32_t depth;                 /* [15:0]=depth-1 */
} ValhallTextureDesc;
VALHALL_STATIC_ASSERT(sizeof(ValhallTextureDesc) == 32u, "ValhallTextureDesc size mismatch");

/* Sampler Descriptor (32 B, align 32 — v9.xml:663-690) */
typedef struct ValhallSamplerDesc {
    uint32_t flags;                 /* [3:0]=1(Sampler), wraps, filters, mipmap_mode */
    uint32_t lod_and_cmp;           /* [12:0]=min_lod, [15:13]=cmp_fn, [28:16]=max_lod */
    uint32_t bias_aniso_algo;       /* [15:0]=lod_bias, [20:16]=max_aniso-1, [25:24]=algo */
    uint32_t reserved3;
    uint32_t border_color[4];       /* RGBA border */
} ValhallSamplerDesc;
VALHALL_STATIC_ASSERT(sizeof(ValhallSamplerDesc) == 32u, "ValhallSamplerDesc size mismatch");

/* Depth/Stencil Descriptor (32 B, align 32 — v9.xml:1554-1581) */
typedef struct ValhallDepthStencilDesc {
    uint32_t stencil_ops;           /* [3:0]=7(Depth/stencil), stencil funcs/ops */
    uint32_t stencil_masks;         /* write/value masks */
    uint32_t stencil_ref;           /* front/back ref */
    uint32_t reserved3;
    uint32_t depth_cfg;             /* b22=depth_cull, [24:23]=clamp, [26:25]=src, b27=wr, [31:29]=func */
    uint32_t depth_units_f32;
    uint32_t depth_factor_f32;
    uint32_t depth_bias_clamp_f32;
} ValhallDepthStencilDesc;
VALHALL_STATIC_ASSERT(sizeof(ValhallDepthStencilDesc) == 32u, "ValhallDepthStencilDesc size mismatch");

/* Malloc Vertex Job (384 B, align 128 — v9.xml:1659-1671, panvk_v9_cmd_draw.c:956) */
typedef struct ValhallMallocVertexJob {
    ValhallJobHeader hdr;           /* bytes 0..31 (Job Type = 11) */
    ValhallPrimitive prim;          /* bytes 32..47 (bit 18 = secondary_shader) */
    uint32_t instance_count;        /* bytes 48..51 */
    uint32_t allocation;            /* bytes 52..55: [15:0]=pkt_stride, [31:16]=attr_stride */
    uint64_t tiler;                 /* bytes 56..63 */
    uint32_t reserved64[10];        /* bytes 64..103 */
    uint32_t scissor_min_xy;        /* bytes 104..107 */
    uint32_t scissor_max_xy;        /* bytes 108..111 */
    uint64_t primitive_size;        /* bytes 112..119 (f32 1.0 in low 32b) */
    uint64_t indices;               /* bytes 120..127 */
    ValhallDrawDesc  draw;          /* bytes 128..255 (vertex_array.packet = 1, shader = FS) */
    ValhallShaderEnv position;      /* bytes 256..319 (Vertex Position Shader) */
    ValhallShaderEnv varying;       /* bytes 320..383 (Vertex Varying Shader if secondary) */
} ValhallMallocVertexJob;
VALHALL_STATIC_ASSERT(sizeof(ValhallMallocVertexJob) == 384u, "ValhallMallocVertexJob size mismatch");

/* ============================================================================
 * 3. Descriptor & Job Chain Builders
 * ============================================================================ */

static inline void valhall_init_job_header(ValhallJobHeader *hdr,
                                           uint32_t job_type,
                                           uint16_t index,
                                           uint16_t dep1,
                                           uint16_t dep2,
                                           bool barrier,
                                           uint64_t next_iova) {
    memset(hdr, 0, sizeof(*hdr));
    /* Valhall v9 Job Header word 4: bit 0 is always 0 (all jobs 64-bit). */
    hdr->flags_and_index =
        ((job_type & 0x7Fu) << 1) |
        (barrier ? (UINT32_C(1) << 8) : 0u) |
        ((uint32_t)index << 16);
    hdr->dependencies = ((uint32_t)dep1) | ((uint32_t)dep2 << 16);
    hdr->next = next_iova;
}

static inline void valhall_emit_write_value_job(ValhallWriteValueJob *out,
                                                uint16_t index,
                                                uint16_t dep1,
                                                uint64_t next_iova,
                                                uint64_t dst_iova,
                                                uint32_t write_type,
                                                uint64_t immediate_value) {
    memset(out, 0, sizeof(*out));
    valhall_init_job_header(&out->hdr, VALHALL_JOB_TYPE_WRITE_VALUE,
                            index, dep1, 0u, true, next_iova);
    out->address = dst_iova;
    out->write_type = write_type;
    out->immediate_value = immediate_value;
}

static inline void valhall_emit_cache_flush_job(ValhallCacheFlushJob *out,
                                                uint16_t index,
                                                uint16_t dep1,
                                                uint64_t next_iova,
                                                bool clean_l2,
                                                bool inv_l2) {
    memset(out, 0, sizeof(*out));
    valhall_init_job_header(&out->hdr, VALHALL_JOB_TYPE_CACHE_FLUSH,
                            index, dep1, 0u, true, next_iova);
    out->flush_word0 = (UINT32_C(1) << 0) | (UINT32_C(1) << 1) | (UINT32_C(1) << 2) |
                       (UINT32_C(1) << 16) | (UINT32_C(1) << 17) |
                       (UINT32_C(1) << 24) | (UINT32_C(1) << 25);
    out->flush_word1 = (clean_l2 ? (UINT32_C(1) << 0) : 0u) |
                       (inv_l2 ? (UINT32_C(1) << 1) : 0u);
}

/* Framebuffer Pointer tag (v9.xml:1437-1442):
 * bit 0 = 1 (MFBD), bit 1 = has_zs_crc, bits [5:2] = rt_count - 1, bits [63:6] = addr >> 6 */
static inline uint64_t valhall_pack_fb_pointer(uint64_t mfbd_iova,
                                               uint32_t rt_count,
                                               bool has_zs_crc) {
    const uint32_t clamped = (rt_count == 0u) ? 1u : ((rt_count > 8u) ? 8u : rt_count);
    return (mfbd_iova & ~UINT64_C(0x3F)) |
           UINT64_C(1) |
           (has_zs_crc ? UINT64_C(2) : UINT64_C(0)) |
           ((uint64_t)((clamped - 1u) & 0xFu) << 2);
}

static inline uint32_t valhall_pack_rgba8_clear(double r, double g, double b, double a) {
    double ch[4] = { r, g, b, a };
    uint32_t out = 0u;
    for (uint32_t i = 0u; i < 4u; ++i) {
        double v = ch[i];
        if (v < 0.0) v = 0.0;
        if (v > 1.0) v = 1.0;
        const uint32_t u8 = (uint32_t)(v * 255.0 + 0.5);
        out |= ((u8 & 0xFFu) << (i * 8u));
    }
    return out;
}

static inline void valhall_emit_tiler_heap(ValhallTilerHeap *out,
                                           uint64_t heap_iova,
                                           uint32_t heap_size) {
    memset(out, 0, sizeof(*out));
    /* Type=9 (Buffer), BufferType=2 (TilerHeap), ChunkSize=0 (256 KiB), Partition=0 (Dynamic) */
    out->header = (VALHALL_DESC_BUFFER & 0xFu) |
                  ((VALHALL_BUF_TYPE_TILER_HEAP & 0xFu) << 4);
    out->size = heap_size & ~UINT32_C(0xFFF);
    out->base = heap_iova;
    out->bottom = heap_iova;
    out->top = heap_iova + out->size;
}

static inline void valhall_emit_tiler_context(ValhallTilerContext *out,
                                              uint64_t polygon_list_iova,
                                              uint64_t heap_desc_iova,
                                              uint32_t fb_width,
                                              uint32_t fb_height) {
    memset(out, 0, sizeof(*out));
    const uint32_t w = (fb_width > 0u) ? fb_width : 1u;
    const uint32_t h = (fb_height > 0u) ? fb_height : 1u;
    out->polygon_list = polygon_list_iova;
    out->hierarchy_flags = 0x00FFu;  /* Hierarchy levels 0..7 enabled, single-sampled */
    out->fb_wh = ((w - 1u) & 0xFFFFu) | (((h - 1u) & 0xFFFFu) << 16);
    out->layers = 0u;  /* Layer count = 1 (encoded as minus 1) */
    out->heap = heap_desc_iova;
}

static inline void valhall_emit_mfbd(ValhallFramebufferDesc *out,
                                     uint32_t width,
                                     uint32_t height,
                                     uint32_t rt_count,
                                     uint32_t cbuf_alloc_bytes,
                                     uint64_t tiler_ctx_iova,
                                     bool has_zs_crc) {
    memset(out, 0, sizeof(*out));
    const uint32_t w = (width > 0u) ? width : 1u;
    const uint32_t h = (height > 0u) ? height : 1u;
    const uint32_t rts = (rt_count == 0u) ? 1u : ((rt_count > 8u) ? 8u : rt_count);
    const uint32_t alloc_kb = (cbuf_alloc_bytes < 1024u) ? 1u : ((cbuf_alloc_bytes + 1023u) >> 10);

    out->width_height = ((w - 1u) & 0xFFFFu) | (((h - 1u) & 0xFFFFu) << 16);
    out->bound_min_xy = 0u;
    out->bound_max_xy = ((w - 1u) & 0xFFFFu) | (((h - 1u) & 0xFFFFu) << 16);

    /* word 11: SampleCount=log2(1)=0, Pattern=0, TieBreak=2, EffectiveTileSize=log2(16)=4,
     * PointSpriteOriginMaxY=1, RTCount=rts-1, ColorBufAlloc=alloc_kb */
    out->sample_tile_rt =
        ((VALHALL_TIE_BREAK_MINUS180_IN & 0x7u) << 6) |
        ((VALHALL_TILE_SHIFT & 0xFu) << 9) |
        (UINT32_C(1) << 15) |
        (((rts - 1u) & 0xFu) << 19) |
        ((alloc_kb & 0xFFu) << 24);

    out->zs_crc_flags =
        ((VALHALL_Z_FMT_D24 & 0x3u) << 16) |
        (has_zs_crc ? (UINT32_C(1) << 21) : 0u);
    out->z_clear_f32 = valhall_f32_to_u32(1.0f);
    out->tiler = tiler_ctx_iova;
}

static inline void valhall_emit_rgb_render_target(ValhallRgbRenderTarget *out,
                                                  uint64_t target_iova,
                                                  uint32_t row_stride,
                                                  uint32_t internal_fmt,
                                                  uint32_t wb_fmt,
                                                  uint32_t swizzle,
                                                  bool is_srgb,
                                                  bool write_enable,
                                                  bool clean_tile_write,
                                                  uint32_t clear_rgba_word) {
    memset(out, 0, sizeof(*out));
    out->internal_cfg = ((internal_fmt & 0x3Fu) << 26);
    out->writeback_cfg =
        (write_enable ? UINT32_C(1) : 0u) |
        ((wb_fmt & 0x1Fu) << 3) |
        ((VALHALL_BLOCK_LINEAR & 0xFu) << 8) |
        (is_srgb ? (UINT32_C(1) << 14) : 0u) |
        ((swizzle & 0xFFFu) << 16) |
        (clean_tile_write ? (UINT32_C(1) << 31) : 0u);
    out->wb_base = target_iova;
    out->wb_row_stride = row_stride;
    out->wb_surface_stride = 0u;
    out->clear_color[0] = clear_rgba_word;
    out->clear_color[1] = clear_rgba_word;
    out->clear_color[2] = clear_rgba_word;
    out->clear_color[3] = clear_rgba_word;
}

static inline void valhall_emit_fragment_job(ValhallFragmentJob *out,
                                             uint16_t index,
                                             uint16_t dep1,
                                             uint64_t next_iova,
                                             uint32_t width,
                                             uint32_t height,
                                             uint64_t mfbd_iova,
                                             uint32_t rt_count,
                                             bool has_zs_crc) {
    memset(out, 0, sizeof(*out));
    valhall_init_job_header(&out->hdr, VALHALL_JOB_TYPE_FRAGMENT,
                            index, dep1, 0u, false, next_iova);
    const uint32_t max_x_px = (width > 0u) ? (width - 1u) : 0u;
    const uint32_t max_y_px = (height > 0u) ? (height - 1u) : 0u;
    const uint32_t max_x_tile = (max_x_px >> VALHALL_TILE_SHIFT) & 0xFFFu;
    const uint32_t max_y_tile = (max_y_px >> VALHALL_TILE_SHIFT) & 0xFFFu;

    out->bound_min_xy = 0u;
    out->bound_max_xy_flags = max_x_tile | (max_y_tile << 16) |
                              ((VALHALL_TILE_ORDER_Z & 0x7u) << 28);
    out->framebuffer = valhall_pack_fb_pointer(mfbd_iova, rt_count, has_zs_crc);
}

static inline void valhall_emit_compute_job(ValhallComputeJob *out,
                                            uint16_t index,
                                            uint16_t dep1,
                                            uint64_t next_iova,
                                            uint32_t wg_x, uint32_t wg_y, uint32_t wg_z,
                                            uint32_t cnt_x, uint32_t cnt_y, uint32_t cnt_z,
                                            uint64_t shader_prog_iova,
                                            uint64_t resources_iova,
                                            uint64_t tls_iova,
                                            uint64_t fau_iova,
                                            uint32_t fau_count) {
    memset(out, 0, sizeof(*out));
    valhall_init_job_header(&out->hdr, VALHALL_JOB_TYPE_COMPUTE,
                            index, dep1, 0u, false, next_iova);
    const uint32_t lx = (wg_x > 0u ? wg_x : 1u) - 1u;
    const uint32_t ly = (wg_y > 0u ? wg_y : 1u) - 1u;
    const uint32_t lz = (wg_z > 0u ? wg_z : 1u) - 1u;
    out->wg_size_and_merge = (lx & 0x3FFu) | ((ly & 0x3FFu) << 10) | ((lz & 0x3FFu) << 20);
    out->task_cfg = 1u;  /* task_increment = 1, axis = X */
    out->wg_count_x = cnt_x;
    out->wg_count_y = cnt_y;
    out->wg_count_z = cnt_z;
    out->env.fau_count = fau_count & 0xFFu;
    out->env.resources = resources_iova;
    out->env.shader = shader_prog_iova;
    out->env.thread_storage = tls_iova;
    out->env.fau = fau_iova;
}

static inline void valhall_emit_shader_program(ValhallShaderProgram *out,
                                               uint32_t stage,
                                               uint64_t binary_iova,
                                               uint16_t preload_mask,
                                               bool reg_32_per_thread) {
    memset(out, 0, sizeof(*out));
    out->header = (VALHALL_DESC_SHADER & 0xFu) |
                  ((stage & 0xFu) << 4) |
                  (reg_32_per_thread ? (UINT32_C(2) << 30) : 0u);
    out->preload = preload_mask;
    out->binary = binary_iova;
}

static inline void valhall_emit_draw_desc(ValhallDrawDesc *out,
                                          uint64_t shader_prog_iova,
                                          uint64_t resources_iova,
                                          uint64_t tls_iova,
                                          uint64_t blend_iova,
                                          uint32_t blend_count,
                                          uint32_t rt_mask) {
    memset(out, 0, sizeof(*out));
    out->flags0 = (UINT32_C(1) << 0) | (UINT32_C(1) << 1) | (UINT32_C(1) << 6);
    out->flags1 = 0xFFFFu | ((rt_mask & 0xFFu) << 16);
    out->min_z_f32 = valhall_f32_to_u32(0.0f);
    out->max_z_f32 = valhall_f32_to_u32(1.0f);
    out->blend_ptr_and_count = (blend_iova & ~UINT64_C(0xF)) | (uint64_t)(blend_count & 0xFu);
    out->shader.resources = resources_iova;
    out->shader.shader = shader_prog_iova;
    out->shader.thread_storage = tls_iova;
}

static inline void valhall_emit_tiler_job(ValhallTilerJob *out,
                                          uint16_t index,
                                          uint16_t dep1,
                                          uint64_t next_iova,
                                          uint32_t draw_mode,
                                          uint32_t vertex_count,
                                          uint32_t instance_count,
                                          uint32_t fb_width,
                                          uint32_t fb_height,
                                          uint64_t tiler_ctx_iova,
                                          const ValhallDrawDesc *dcd) {
    memset(out, 0, sizeof(*out));
    valhall_init_job_header(&out->hdr, VALHALL_JOB_TYPE_TILER,
                            index, dep1, 0u, false, next_iova);
    out->prim.flags = (draw_mode & 0xFFu) |
                      (UINT32_C(1) << 15) | (UINT32_C(1) << 16) | (UINT32_C(1) << 17);
    out->prim.index_count = vertex_count;
    out->instance_count = (instance_count > 0u) ? instance_count : 1u;
    out->vertex_count = vertex_count;
    out->tiler = tiler_ctx_iova;
    out->scissor_min_xy = 0u;
    out->scissor_max_xy =
        (((fb_width > 0u ? fb_width - 1u : 0u) & 0xFFFFu)) |
        (((fb_height > 0u ? fb_height - 1u : 0u) & 0xFFFFu) << 16);
    if (dcd) {
        out->draw = *dcd;
    }
}

/* ============================================================================
 * 4. Self-Contained 2D Hardware Clear Job-Chain Layout (Zero-Shader JS0 Clear)
 *    Packs all descriptors into a single 4 KiB command BO:
 *      +0x000: ValhallTilerHeap       (32 B,  align 32)
 *      +0x040: ValhallTilerContext    (192 B, align 64)
 *      +0x100: ValhallFramebufferDesc (128 B, align 64)
 *      +0x180: ValhallRgbRenderTarget (64 B,  align 64)  [must immediately follow MFBD!]
 *      +0x200: ValhallFragmentJob     (64 B,  align 128) [JS0 head_iova]
 *      +0x800: Scratch polygon list   (2048 B)
 * ============================================================================ */

#define VALHALL_CLEAR_OFF_TILER_HEAP    0x000u
#define VALHALL_CLEAR_OFF_TILER_CTX     0x040u
#define VALHALL_CLEAR_OFF_MFBD          0x100u
#define VALHALL_CLEAR_OFF_RT0           0x180u
#define VALHALL_CLEAR_OFF_FRAG_JOB      0x200u
#define VALHALL_CLEAR_OFF_POLY_LIST     0x800u
#define VALHALL_CLEAR_CMD_BO_MIN_BYTES  4096u

typedef struct ValhallClear2DParams {
    uint64_t target_iova;
    uint32_t width;
    uint32_t height;
    uint32_t row_stride;
    uint32_t internal_fmt;
    uint32_t wb_fmt;
    uint32_t swizzle;
    bool     is_srgb;
    uint32_t clear_rgba_word;
} ValhallClear2DParams;

/* Returns GPU IOVA of the 128B-aligned Fragment Job head (for JS0), or 0 on bad args. */
static inline uint64_t valhall_build_2d_clear_chain(uint8_t *cmd_cpu,
                                                    uint64_t cmd_iova,
                                                    uint64_t cmd_size,
                                                    const ValhallClear2DParams *p) {
    if (!cmd_cpu || !p || cmd_iova == 0u || (cmd_iova & (VALHALL_JOB_ALIGN - 1u)) != 0u ||
        cmd_size < VALHALL_CLEAR_CMD_BO_MIN_BYTES || p->target_iova == 0u ||
        p->width == 0u || p->height == 0u || p->row_stride == 0u) {
        return 0u;
    }

    memset(cmd_cpu, 0, VALHALL_CLEAR_CMD_BO_MIN_BYTES);

    ValhallTilerHeap heap;
    valhall_emit_tiler_heap(&heap, cmd_iova + VALHALL_CLEAR_OFF_POLY_LIST, 4096u);
    memcpy(cmd_cpu + VALHALL_CLEAR_OFF_TILER_HEAP, &heap, sizeof(heap));

    ValhallTilerContext tctx;
    valhall_emit_tiler_context(&tctx,
                               cmd_iova + VALHALL_CLEAR_OFF_POLY_LIST,
                               cmd_iova + VALHALL_CLEAR_OFF_TILER_HEAP,
                               p->width, p->height);
    memcpy(cmd_cpu + VALHALL_CLEAR_OFF_TILER_CTX, &tctx, sizeof(tctx));

    /* Tile buffer allocation: 16x16 tiles * 4 B/px = 1024 B (1 KiB) for 32-bit RGBA8/BGRA8. */
    ValhallFramebufferDesc mfbd;
    valhall_emit_mfbd(&mfbd, p->width, p->height, 1u, 1024u,
                      cmd_iova + VALHALL_CLEAR_OFF_TILER_CTX, false);
    memcpy(cmd_cpu + VALHALL_CLEAR_OFF_MFBD, &mfbd, sizeof(mfbd));

    /* Clean Tile Write Enable = true forces Mali-G57 tile writeback of RT Clear Color
     * across every tile in the bounding box without any fragment shader! */
    ValhallRgbRenderTarget rt0;
    valhall_emit_rgb_render_target(&rt0,
                                   p->target_iova,
                                   p->row_stride,
                                   p->internal_fmt,
                                   p->wb_fmt,
                                   p->swizzle,
                                   p->is_srgb,
                                   true,
                                   true,
                                   p->clear_rgba_word);
    memcpy(cmd_cpu + VALHALL_CLEAR_OFF_RT0, &rt0, sizeof(rt0));

    ValhallFragmentJob fjob;
    valhall_emit_fragment_job(&fjob, 1u, 0u, 0u, p->width, p->height,
                              cmd_iova + VALHALL_CLEAR_OFF_MFBD, 1u, false);
    memcpy(cmd_cpu + VALHALL_CLEAR_OFF_FRAG_JOB, &fjob, sizeof(fjob));

    return cmd_iova + VALHALL_CLEAR_OFF_FRAG_JOB;
}

static inline void valhall_emit_resource_desc(ValhallResourceDesc *out,
                                              uint64_t table_iova,
                                              uint64_t size_bytes,
                                              bool contains_descriptors) {
    memset(out, 0, sizeof(*out));
    out->addr_and_flags = (table_iova & UINT64_C(0x00FFFFFFFFFFFFFF)) |
                          (contains_descriptors ? (UINT64_C(1) << 56) : UINT64_C(0));
    out->size = size_bytes;
}

static inline void valhall_emit_generic_plane(ValhallGenericPlaneDesc *out,
                                              uint64_t image_iova,
                                              uint32_t row_stride,
                                              uint32_t total_size,
                                              uint32_t clump_fmt) {
    memset(out, 0, sizeof(*out));
    out->header = (VALHALL_DESC_PLANE & 0xFu) |
                  ((VALHALL_PLANE_GENERIC & 0xFu) << 4) |
                  ((VALHALL_CLUMP_LINEAR & 0xFu) << 8) |
                  ((clump_fmt & 0xFFu) << 24);
    out->size = total_size;
    out->pointer = image_iova;
    out->row_stride = row_stride;
    out->slice_stride = total_size;
}

static inline void valhall_emit_texture_2d(ValhallTextureDesc *out,
                                           uint32_t width,
                                           uint32_t height,
                                           uint32_t pixfmt_22b,
                                           uint32_t swizzle_12b,
                                           uint64_t plane_desc_iova) {
    memset(out, 0, sizeof(*out));
    const uint32_t w = (width > 0u) ? width : 1u;
    const uint32_t h = (height > 0u) ? height : 1u;
    out->header = (VALHALL_DESC_TEXTURE & 0xFu) |
                  ((VALHALL_TEX_DIM_2D & 0x7u) << 4) |
                  ((pixfmt_22b & 0x3FFFFFu) << 10);
    out->width_height = ((w - 1u) & 0xFFFFu) | (((h - 1u) & 0xFFFFu) << 16);
    out->swizzle_levels = (swizzle_12b & 0xFFFu); /* linear: interleave=0, levels=1 (0) */
    out->lod_samples = 0u;                        /* 1 sample, lod [0..0] */
    out->surfaces = plane_desc_iova;
    out->array_size = 0u;
    out->depth = 0u;
}

static inline void valhall_emit_sampler_2d(ValhallSamplerDesc *out,
                                           bool nearest_filter,
                                           bool clamp_to_edge) {
    memset(out, 0, sizeof(*out));
    const uint32_t wrap = clamp_to_edge ? VALHALL_WRAP_CLAMP_TO_EDGE : VALHALL_WRAP_REPEAT;
    out->flags = (VALHALL_DESC_SAMPLER & 0xFu) |
                 ((wrap & 0xFu) << 8) |
                 ((wrap & 0xFu) << 12) |
                 ((wrap & 0xFu) << 16) |
                 (UINT32_C(1) << 21) | /* Round to nearest even */
                 (UINT32_C(1) << 23) | /* Seamless cube */
                 (UINT32_C(1) << 25) | /* Normalized coordinates */
                 (UINT32_C(1) << 26) | /* Clamp integer array indices */
                 (nearest_filter ? ((UINT32_C(1) << 27) | (UINT32_C(1) << 28)) : 0u) |
                 ((VALHALL_MIPMAP_NONE & 0x3u) << 30);
}

static inline void valhall_emit_depth_stencil_disabled(ValhallDepthStencilDesc *out) {
    memset(out, 0, sizeof(*out));
    out->stencil_ops = (VALHALL_DESC_DEPTH_STENCIL & 0xFu);
    out->depth_cfg = (UINT32_C(1) << 22) | /* Depth cull enable */
                     (UINT32_C(1) << 23) | /* Clamp [0, 1] */
                     (UINT32_C(2) << 25) | /* Depth source = Fixed function */
                     ((VALHALL_FUNC_ALWAYS & 0x7u) << 29);
}

static inline void valhall_emit_blend_desc(ValhallBlendDesc *out,
                                           uint32_t rt_index,
                                           uint32_t conv_mem_fmt,
                                           bool is_srgb,
                                           bool enable_alpha_blend,
                                           bool premultiplied_src) {
    memset(out, 0, sizeof(*out));
    const uint32_t fn = !enable_alpha_blend
                            ? VALHALL_BLEND_FN_OPAQUE
                            : (premultiplied_src ? VALHALL_BLEND_FN_PREMUL_OVER
                                                 : VALHALL_BLEND_FN_ALPHA_OVER);
    const uint32_t mode = enable_alpha_blend ? VALHALL_BLEND_MODE_FIXED
                                             : VALHALL_BLEND_MODE_OPAQUE;
    out->cfg = (enable_alpha_blend ? UINT32_C(1) : 0u) | /* Load Destination */
               (UINT32_C(1) << 9) |                      /* Enable */
               (is_srgb ? (UINT32_C(1) << 10) : 0u) |
               (UINT32_C(1) << 11);                      /* Round to FB precision */
    out->equation = VALHALL_BLEND_EQ(fn, fn, 0xFu);
    out->internal0 = (mode & 0x3u) |
                     (UINT32_C(3) << 3) |                /* num_comps = 4 (encoded minus 1) */
                     ((rt_index & 0xFu) << 16);
    out->internal1 = (conv_mem_fmt & 0x3FFFFFu);
}

static inline void valhall_emit_malloc_vertex_job(ValhallMallocVertexJob *out,
                                                  uint16_t index,
                                                  uint16_t dep1,
                                                  uint64_t next_iova,
                                                  uint32_t draw_mode,
                                                  uint32_t vertex_count,
                                                  uint32_t instance_count,
                                                  uint32_t varying_stride_bytes,
                                                  uint32_t scissor_min_x,
                                                  uint32_t scissor_min_y,
                                                  uint32_t scissor_max_x,
                                                  uint32_t scissor_max_y,
                                                  uint64_t tiler_ctx_iova,
                                                  const ValhallDrawDesc *dcd,
                                                  const ValhallShaderEnv *pos_env,
                                                  const ValhallShaderEnv *var_env) {
    memset(out, 0, sizeof(*out));
    valhall_init_job_header(&out->hdr, VALHALL_JOB_TYPE_MALLOC_VERTEX,
                            index, dep1, 0u, false, next_iova);
    const bool has_secondary = (var_env != NULL && var_env->shader != 0u && varying_stride_bytes > 0u);
    out->prim.flags = (draw_mode & 0xFFu) |
                      (UINT32_C(1) << 15) | /* Allow rotating primitives */
                      (UINT32_C(1) << 16) | /* Low Depth Cull */
                      (UINT32_C(1) << 17) | /* High Depth Cull */
                      (has_secondary ? (UINT32_C(1) << 18) : 0u);
    out->prim.index_count = vertex_count;
    out->instance_count = (instance_count > 0u) ? instance_count : 1u;
    const uint32_t attr_stride = has_secondary ? varying_stride_bytes : 0u;
    const uint32_t pkt_stride = attr_stride + 16u;
    out->allocation = (pkt_stride & 0xFFFFu) | ((attr_stride & 0xFFFFu) << 16);
    out->tiler = tiler_ctx_iova;
    out->scissor_min_xy = (scissor_min_x & 0xFFFFu) | ((scissor_min_y & 0xFFFFu) << 16);
    out->scissor_max_xy = (scissor_max_x & 0xFFFFu) | ((scissor_max_y & 0xFFFFu) << 16);
    out->primitive_size = (uint64_t)valhall_f32_to_u32(1.0f);
    if (dcd) {
        out->draw = *dcd;
        out->draw.vertex_array[0] |= UINT32_C(1); /* Malloc-vertex: packet = true */
    }
    if (pos_env) {
        out->position = *pos_env;
    }
    if (has_secondary) {
        out->varying = *var_env;
    }
}

/* ============================================================================
 * 5. Phase-4/5 Shader Compiler Plug-In Interface (AIR/MSL -> Valhall v9)
 *    Phase 4 attaches built-in verified Valhall v9 kernels (ValhallShaderBridge.c).
 *    Phase 5 connects Mesa Panfrost's Bifrost/Valhall backend (libpanfrost_compiler.a):
 *      pan_preprocess_nir(nir, 9) -> pan_postprocess_nir() -> pan_shader_compile(arch=9)
 * ============================================================================ */

/* Shader pipeline role tags (matches AirBuiltinRole for built-in fast paths) */
#define VALHALL_SHADER_ROLE_CUSTOM           0u
#define VALHALL_SHADER_ROLE_SOLID_2D_VS      1u
#define VALHALL_SHADER_ROLE_SOLID_2D_FS      2u
#define VALHALL_SHADER_ROLE_TEX2D_QUAD_VS    3u
#define VALHALL_SHADER_ROLE_TEX2D_QUAD_FS    4u
#define VALHALL_SHADER_ROLE_TILE_STORE_FS    5u
#define VALHALL_SHADER_ROLE_COMPUTE_FILL_U32 6u
#define VALHALL_SHADER_ROLE_COMPUTE_COPY_2D  7u

typedef struct ValhallCompiledShader {
    uint32_t stage;                    /* VALHALL_STAGE_{VERTEX,FRAGMENT,COMPUTE} */
    uint32_t binary_bytes;             /* Primary Valhall v9 binary bytes (128B aligned) */
    uint8_t *binary_data;              /* Compiler-owned or heap binary (freed via free_shader) */
    uint32_t tls_size;                 /* Required thread-local storage bytes */
    uint32_t wls_size;                 /* Required workgroup-local storage bytes */
    uint32_t fau_count;                /* FAU 64-bit slot count */
    uint16_t preload_mask;             /* R48..R63 preload bitmask */
    bool     reg_32_per_thread;        /* True -> 32 regs/thread, False -> 64 regs/thread */
    /* Phase-4 IDVS secondary varying shader & pipeline metadata */
    uint32_t secondary_binary_bytes;   /* Optional IDVS Varying shader bytes (0 if none) */
    uint8_t *secondary_binary_data;    /* Optional IDVS Varying shader binary */
    uint16_t secondary_preload_mask;   /* Preload mask for secondary Varying shader */
    uint32_t varying_stride;           /* Bytes/vertex in IDVS varying packet (0 or 16) */
    uint32_t shader_role;              /* VALHALL_SHADER_ROLE_* */
    bool     uses_textures;            /* True -> requires FS resource table [Texture, Sampler] */
    bool     uses_tile_store;          /* True -> uses ST_TILE directly (u0 = pixel_idx|conv) */
    bool     owns_binary_buffers;      /* True -> free_shader() frees heap buffers */
} ValhallCompiledShader;

typedef struct ValhallShaderCompilerOps {
    void *ctx;
    uint32_t target_arch;        /* 9 for Valhall Gen 1 (Mali-G57 0x9093) */
    uint32_t target_product_id;  /* 0x9093 */
    int (*compile_air_bitcode)(void *ctx,
                               const void *air_bytes,
                               size_t air_size,
                               const char *entry_name,
                               uint32_t stage,
                               ValhallCompiledShader *out_shader);
    int (*compile_msl_source)(void *ctx,
                              const char *msl_source,
                              size_t msl_len,
                              const char *entry_name,
                              uint32_t stage,
                              ValhallCompiledShader *out_shader);
    void (*free_shader)(void *ctx, ValhallCompiledShader *shader);
} ValhallShaderCompilerOps;

#ifdef __cplusplus
}
#endif

#endif  /* CPDAY11_VALHALL_V9_DESC_H */
