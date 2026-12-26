/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Coolpad CPDAY11 NativeMtkCamera IOKit UserClient ABI & iPadOS 21H461 Audit.
 *
 * Verified against ipsw_cache/ipsw/21H461/kernelcache.decompressed and
 * stage8_esp/EFI/UniXNU/Payloads/kernel.macho:
 *   - 21H461 (iPad7,1 / A10X) ships com.apple.driver.AppleH9CameraInterface
 *     (AppleH9CamIn + AppleH9CamInUserClient), using IOSurface-backed shared
 *     memory buffers with entitlement com.apple.camera.iokit-user-access.
 *   - AppleH9CameraInterface is NOT prelinked in UniXNU Stage 7+/8 kernels
 *     (while IOSurfaceRoot IS prelinked), so NativeMtkCameraService and
 *     NativeMtkCameraUserClient register with 0 metaclass collisions and 0
 *     extra prelinked Apple kexts.
 */
#ifndef MTK_CAM_ABI_H
#define MTK_CAM_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
#define MTK_CAM_ABI_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define MTK_CAM_ABI_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#define MTK_CAM_ABI_VERSION             1U
#define MTK_CAM_OPEN_TYPE               0x43414D31U /* 'CAM1' */

enum {
    MTK_CAM_SEL_GET_INFO         = 0U,
    MTK_CAM_SEL_POWER_SLOT       = 1U,
    MTK_CAM_SEL_CONFIGURE_STREAM = 2U,
    MTK_CAM_SEL_SET_STREAM       = 3U,
    MTK_CAM_SEL_POLL_FRAME       = 4U,
    MTK_CAM_SEL_COUNT            = 5U,
};

typedef struct {
    uint32_t model;
    uint16_t chip_id;
    uint8_t  i2c_addr;
    uint8_t  csi_lanes;
    uint8_t  csi_dt;
    uint8_t  streaming;
    uint16_t max_width;
    uint16_t max_height;
    uint16_t reserved;
} MtkCamSlotDesc;

typedef struct {
    uint32_t       abi_version;
    uint32_t       camsys_powered;
    uint32_t       active_slot;
    uint32_t       ring_buf_bytes;
    MtkCamSlotDesc slots[3];
} MtkCamInfoResp;

typedef struct {
    uint32_t slot;
    uint32_t power_on;
} MtkCamPowerReq;

typedef struct {
    uint32_t slot;
    uint32_t width;
    uint32_t height;
    uint32_t test_pattern;
} MtkCamConfigReq;

typedef struct {
    uint32_t slot;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t frame_bytes;
    uint32_t ring_buf_count;
} MtkCamConfigResp;

typedef struct {
    uint32_t slot;
    uint32_t enable;
    uint32_t test_pattern;
    uint32_t reserved;
} MtkCamStreamReq;

typedef struct {
    uint32_t frame_ready;
    uint32_t buf_index;
    uint32_t frame_seq;
    uint32_t frame_bytes;
    uint64_t timestamp_ns;
} MtkCamFrameResp;

MTK_CAM_ABI_ASSERT(sizeof(MtkCamSlotDesc) == 16, "MtkCamSlotDesc must be 16B");
MTK_CAM_ABI_ASSERT(sizeof(MtkCamInfoResp) == 64, "MtkCamInfoResp must be 64B");
MTK_CAM_ABI_ASSERT(sizeof(MtkCamPowerReq) == 8, "MtkCamPowerReq must be 8B");
MTK_CAM_ABI_ASSERT(sizeof(MtkCamConfigReq) == 16, "MtkCamConfigReq must be 16B");
MTK_CAM_ABI_ASSERT(sizeof(MtkCamConfigResp) == 24, "MtkCamConfigResp must be 24B");
MTK_CAM_ABI_ASSERT(sizeof(MtkCamStreamReq) == 16, "MtkCamStreamReq must be 16B");
MTK_CAM_ABI_ASSERT(sizeof(MtkCamFrameResp) == 24, "MtkCamFrameResp must be 24B");

#ifdef __cplusplus
}
#endif

#endif /* MTK_CAM_ABI_H */
