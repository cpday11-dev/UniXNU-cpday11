// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Fixed-size IOUserClient ABI for Coolpad CPDAY11 NativeMtkVcodec.
// Pure C11 / C++20, zero XNU headers.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MTK_VCODEC_ABI_VERSION      UINT32_C(1)
#define MTK_VCODEC_OPEN_TYPE        UINT32_C(0x56434F44)  // 'VCOD'
#define MTK_VCODEC_SCRATCH_BYTES    UINT32_C(0x00400000)  // 4 MiB coherent DMA arena

// Capability bits in MtkVcodecInfoResp.codec_mask
#define MTK_VCODEC_CAP_H264_DEC     (UINT32_C(1) << 0)
#define MTK_VCODEC_CAP_HEVC_DEC     (UINT32_C(1) << 1)
#define MTK_VCODEC_CAP_VP8_DEC      (UINT32_C(1) << 2)
#define MTK_VCODEC_CAP_VP9_DEC      (UINT32_C(1) << 3)
#define MTK_VCODEC_CAP_H264_ENC     (UINT32_C(1) << 4)
#define MTK_VCODEC_CAP_HEVC_ENC     (UINT32_C(1) << 5)
#define MTK_VCODEC_CAP_JPEG_ENC     (UINT32_C(1) << 6)
#define MTK_VCODEC_CAP_MDP_CSC      (UINT32_C(1) << 7)

// IOUserClient externalMethod selectors
enum MtkVcodecSelector {
    MTK_VCODEC_SEL_GET_INFO         = 0,
    MTK_VCODEC_SEL_POWER_DOMAIN     = 1,
    MTK_VCODEC_SEL_VDEC_SLICE       = 2,
    MTK_VCODEC_SEL_VENC_FRAME       = 3,
    MTK_VCODEC_SEL_MDP_CSC_SCALE    = 4,
    MTK_VCODEC_SEL_MM21_DETILE      = 5,
    MTK_VCODEC_SEL_COUNT            = 6
};

// Domain selector for MTK_VCODEC_SEL_POWER_DOMAIN
enum MtkVcodecDomainId {
    MTK_VCODEC_DOM_VDEC             = 0,
    MTK_VCODEC_DOM_VENC             = 1,
    MTK_VCODEC_DOM_MDP              = 2
};

typedef struct MtkVcodecInfoResp {
    uint32_t abi_version;
    uint32_t codec_mask;
    uint32_t selftest_mask;         // bit0=VDEC, bit1=VENC, bit2=JPGENC, bit3=MDP
    uint32_t max_width;
    uint32_t max_height;
    uint32_t vdec_powered;
    uint32_t venc_powered;
    uint32_t mdp_ready;
    uint64_t scratch_phys;          // Base physical address of coherent DMA arena
    uint32_t scratch_size;          // Size in bytes (4 MiB)
    uint32_t reserved[5];
} MtkVcodecInfoResp;

typedef struct MtkVcodecPowerReq {
    uint32_t domain_id;             // MtkVcodecDomainId
    uint32_t enable;                // 0 = off, 1 = on
} MtkVcodecPowerReq;

typedef struct MtkVcodecVdecSliceReq {
    uint32_t codec;                 // MtkVcodecCodec (0..3)
    uint32_t width;
    uint32_t height;
    uint32_t bs_off;                // Offset inside coherent scratch arena (64B aligned)
    uint32_t bs_size;
    uint32_t y_off;                 // Output Y offset inside scratch arena
    uint32_t uv_off;                // Output UV offset inside scratch arena
    uint32_t mv_off;                // Optional MV pred offset (0 = unused)
    uint32_t wrap_off;              // Optional PP wrap offset (0 = unused)
    uint32_t timeout_us;            // Poll timeout (clamped to [1000, 1000000])
} MtkVcodecVdecSliceReq;

typedef struct MtkVcodecVdecSliceResp {
    int32_t  hw_rc;
    uint32_t irq_status;
    uint32_t err_status;
    uint32_t reserved;
} MtkVcodecVdecSliceResp;

typedef struct MtkVcodecVencFrameReq {
    uint32_t codec;                 // H264(0), HEVC(1), JPEG(4)
    uint32_t width;
    uint32_t height;
    uint32_t bitrate_bps;
    uint32_t scan_type;
    uint32_t src_y_off;
    uint32_t src_u_off;
    uint32_t src_v_off;
    uint32_t dst_bs_off;
    uint32_t dst_bs_size;
    uint32_t rec_y_off;
    uint32_t rec_c_off;
    uint32_t rcpu_code_off;
    uint32_t rcpu_info_off;
    uint32_t timeout_us;
    uint32_t reserved;
} MtkVcodecVencFrameReq;

typedef struct MtkVcodecVencFrameResp {
    int32_t  hw_rc;
    uint32_t bytes_written;
    uint32_t irq_status;
    uint32_t reserved;
} MtkVcodecVencFrameResp;

typedef struct MtkVcodecMdpReq {
    uint32_t src_fmt;               // MTK_VCODEC_FMT_NV12 or BGRA8888
    uint32_t dst_fmt;               // MTK_VCODEC_FMT_BGRA8888 or NV12
    uint32_t src_w;
    uint32_t src_h;
    uint32_t src_y_stride;
    uint32_t src_uv_stride;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t dst_stride;
    uint32_t src_y_off;
    uint32_t src_uv_off;
    uint32_t dst_off;
    uint32_t dst_uv_off;
    uint32_t flags;                 // bit0: bt709, bit1: force_sw_csc
} MtkVcodecMdpReq;

typedef struct MtkVcodecMm21DetileReq {
    uint32_t src_y_off;
    uint32_t src_uv_off;
    uint32_t src_aligned_w;
    uint32_t src_aligned_h;
    uint32_t dst_y_off;
    uint32_t dst_y_stride;
    uint32_t dst_uv_off;
    uint32_t dst_uv_stride;
    uint32_t copy_w;
    uint32_t copy_h;
} MtkVcodecMm21DetileReq;

#define MTK_VCODEC_MDP_FLAG_BT709       (UINT32_C(1) << 0)
#define MTK_VCODEC_MDP_FLAG_FORCE_SW    (UINT32_C(1) << 1)

#ifdef __cplusplus
static_assert(sizeof(MtkVcodecInfoResp) == 64u, "MtkVcodecInfoResp size mismatch");
static_assert(sizeof(MtkVcodecPowerReq) == 8u, "MtkVcodecPowerReq size mismatch");
static_assert(sizeof(MtkVcodecVdecSliceReq) == 40u, "MtkVcodecVdecSliceReq size mismatch");
static_assert(sizeof(MtkVcodecVdecSliceResp) == 16u, "MtkVcodecVdecSliceResp size mismatch");
static_assert(sizeof(MtkVcodecVencFrameReq) == 64u, "MtkVcodecVencFrameReq size mismatch");
static_assert(sizeof(MtkVcodecVencFrameResp) == 16u, "MtkVcodecVencFrameResp size mismatch");
static_assert(sizeof(MtkVcodecMdpReq) == 56u, "MtkVcodecMdpReq size mismatch");
static_assert(sizeof(MtkVcodecMm21DetileReq) == 40u, "MtkVcodecMm21DetileReq size mismatch");
#endif

#ifdef __cplusplus
}
#endif
