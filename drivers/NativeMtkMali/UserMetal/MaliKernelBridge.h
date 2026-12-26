/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Userspace IOKit transport wrapper over MtkMaliAbi.h for NativeMaliMetal.bundle.
 * Wraps MTK_MALI_OPEN_TYPE ('MG' = 0x4D47) and Selectors 0..4 with an injectable
 * transport vtable so both live iPadOS IOKit.framework and host ASan/UBSan tests
 * share the exact same kernel-ABI client code.
 */
#ifndef CPDAY11_MALI_KERNEL_BRIDGE_H
#define CPDAY11_MALI_KERNEL_BRIDGE_H

#include "../MtkMaliAbi.h"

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
#endif

typedef struct MaliKernelTransport {
    void *ctx;
    int (*call_struct)(void *ctx,
                       uint32_t selector,
                       const void *in_buf,
                       size_t in_size,
                       void *out_buf,
                       size_t *out_size);
    int (*map_memory)(void *ctx,
                      uint32_t map_token,
                      uint64_t *out_addr,
                      uint64_t *out_size);
    int (*unmap_memory)(void *ctx,
                        uint32_t map_token,
                        uint64_t addr);
    void (*close_conn)(void *ctx);
} MaliKernelTransport;

typedef struct MaliKernelClient {
    MaliKernelTransport ops;
    MtkMaliGetInfoReply info;
    bool connected;
} MaliKernelClient;

typedef struct MaliMappedBo {
    uint64_t handle;
    uint64_t gpu_iova;
    uint64_t size_bytes;
    uint64_t cpu_addr;
    uint32_t map_token;
    uint32_t page_count;
    uint32_t iosurface_id;
    bool     is_imported;
    bool     is_mapped;
} MaliMappedBo;

static inline int mali_kc_init(MaliKernelClient *kc, const MaliKernelTransport *ops) {
    if (!kc || !ops || !ops->call_struct) {
        return -1;
    }
    memset(kc, 0, sizeof(*kc));
    kc->ops = *ops;
    size_t out_sz = sizeof(kc->info);
    const int rc = kc->ops.call_struct(kc->ops.ctx, MTK_MALI_SEL_GET_INFO,
                                       NULL, 0u, &kc->info, &out_sz);
    if (rc != 0 || out_sz != sizeof(kc->info) ||
        kc->info.abi_version != MTK_MALI_ABI_VERSION) {
        return (rc != 0) ? rc : -2;
    }
    kc->connected = true;
    return 0;
}

static inline void mali_kc_close(MaliKernelClient *kc) {
    if (!kc) {
        return;
    }
    if (kc->connected && kc->ops.close_conn) {
        kc->ops.close_conn(kc->ops.ctx);
    }
    kc->connected = false;
}

static inline int mali_kc_alloc_bo(MaliKernelClient *kc,
                                   uint64_t size_bytes,
                                   uint64_t align_bytes,
                                   uint32_t flags,
                                   bool map_cpu,
                                   MaliMappedBo *out_bo) {
    if (!kc || !kc->connected || !out_bo || size_bytes == 0u) {
        return -1;
    }
    memset(out_bo, 0, sizeof(*out_bo));

    /* Round size up to 4 KiB page multiple. */
    const uint64_t aligned_sz = (size_bytes + UINT64_C(4095)) & ~UINT64_C(4095);
    MtkMaliBoOpRequest req;
    memset(&req, 0, sizeof(req));
    req.op = MTK_MALI_BO_OP_ALLOC;
    req.flags = flags;
    req.size_bytes = aligned_sz;
    req.align_bytes = align_bytes;

    MtkMaliBoOpReply rep;
    memset(&rep, 0, sizeof(rep));
    size_t out_sz = sizeof(rep);
    int rc = kc->ops.call_struct(kc->ops.ctx, MTK_MALI_SEL_BO_OP,
                                 &req, sizeof(req), &rep, &out_sz);
    if (rc != 0 || out_sz != sizeof(rep) || rep.handle == 0u) {
        return (rc != 0) ? rc : -2;
    }

    out_bo->handle = rep.handle;
    out_bo->gpu_iova = rep.gpu_iova;
    out_bo->size_bytes = rep.size_bytes;
    out_bo->map_token = rep.map_token;
    out_bo->page_count = rep.page_count;

    if (map_cpu && kc->ops.map_memory && rep.map_token != 0u) {
        uint64_t mapped_addr = 0u;
        uint64_t mapped_sz = 0u;
        rc = kc->ops.map_memory(kc->ops.ctx, rep.map_token, &mapped_addr, &mapped_sz);
        if (rc != 0 || mapped_addr == 0u || mapped_sz < rep.size_bytes) {
            /* Clean up kernel BO on CPU map failure. */
            MtkMaliBoOpRequest freq;
            memset(&freq, 0, sizeof(freq));
            freq.op = MTK_MALI_BO_OP_FREE;
            freq.handle = rep.handle;
            MtkMaliBoOpReply frep;
            size_t fsz = sizeof(frep);
            (void)kc->ops.call_struct(kc->ops.ctx, MTK_MALI_SEL_BO_OP,
                                      &freq, sizeof(freq), &frep, &fsz);
            memset(out_bo, 0, sizeof(*out_bo));
            return (rc != 0) ? rc : -3;
        }
        out_bo->cpu_addr = mapped_addr;
        out_bo->is_mapped = true;
    }
    return 0;
}

static inline int mali_kc_import_iosurface(MaliKernelClient *kc,
                                           uint32_t iosurface_id,
                                           uint64_t user_va,
                                           uint64_t size_bytes,
                                           uint32_t flags,
                                           MaliMappedBo *out_bo) {
    if (!kc || !kc->connected || !out_bo || user_va == 0u || size_bytes == 0u) {
        return -1;
    }
    memset(out_bo, 0, sizeof(*out_bo));

    const uint64_t aligned_sz = (size_bytes + UINT64_C(4095)) & ~UINT64_C(4095);
    MtkMaliImportIOSurfaceRequest req;
    memset(&req, 0, sizeof(req));
    req.iosurface_id = iosurface_id;
    req.flags = flags;
    req.user_va = user_va;
    req.size_bytes = aligned_sz;
    req.align_bytes = 0u;

    MtkMaliImportIOSurfaceReply rep;
    memset(&rep, 0, sizeof(rep));
    size_t out_sz = sizeof(rep);
    const int rc = kc->ops.call_struct(kc->ops.ctx, MTK_MALI_SEL_IMPORT_IOSURFACE,
                                       &req, sizeof(req), &rep, &out_sz);
    if (rc != 0 || out_sz != sizeof(rep) || rep.handle == 0u) {
        return (rc != 0) ? rc : -2;
    }

    out_bo->handle = rep.handle;
    out_bo->gpu_iova = rep.gpu_iova;
    out_bo->size_bytes = rep.size_bytes;
    out_bo->cpu_addr = user_va;
    out_bo->page_count = rep.page_count;
    out_bo->iosurface_id = rep.iosurface_id;
    out_bo->is_imported = true;
    out_bo->is_mapped = false;
    return 0;
}

static inline int mali_kc_free_bo(MaliKernelClient *kc, MaliMappedBo *bo) {
    if (!kc || !kc->connected || !bo || bo->handle == 0u) {
        return -1;
    }
    if (bo->is_mapped && !bo->is_imported && kc->ops.unmap_memory && bo->cpu_addr != 0u) {
        (void)kc->ops.unmap_memory(kc->ops.ctx, bo->map_token, bo->cpu_addr);
        bo->is_mapped = false;
        bo->cpu_addr = 0u;
    }
    MtkMaliBoOpRequest req;
    memset(&req, 0, sizeof(req));
    req.op = MTK_MALI_BO_OP_FREE;
    req.handle = bo->handle;
    MtkMaliBoOpReply rep;
    memset(&rep, 0, sizeof(rep));
    size_t out_sz = sizeof(rep);
    const int rc = kc->ops.call_struct(kc->ops.ctx, MTK_MALI_SEL_BO_OP,
                                       &req, sizeof(req), &rep, &out_sz);
    memset(bo, 0, sizeof(*bo));
    return rc;
}

static inline int mali_kc_submit_job(MaliKernelClient *kc,
                                     uint32_t js_slot,
                                     uint64_t head_iova,
                                     uint64_t bo_handle,
                                     uint32_t flags,
                                     uint32_t timeout_us,
                                     MtkMaliSubmitJobReply *out_reply) {
    if (!kc || !kc->connected || !out_reply || js_slot > 2u || head_iova == 0u ||
        (head_iova & UINT64_C(0x7F)) != 0u) {
        return -1;
    }
    MtkMaliSubmitJobRequest req;
    memset(&req, 0, sizeof(req));
    req.js_slot = js_slot;
    req.flags = flags;
    req.head_iova = head_iova;
    req.affinity_mask = 0u;
    req.bo_handle = bo_handle;
    req.timeout_us = timeout_us;

    memset(out_reply, 0, sizeof(*out_reply));
    size_t out_sz = sizeof(*out_reply);
    return kc->ops.call_struct(kc->ops.ctx, MTK_MALI_SEL_SUBMIT_JOB,
                               &req, sizeof(req), out_reply, &out_sz);
}

static inline int mali_kc_sync(MaliKernelClient *kc,
                               uint32_t op,
                               uint64_t fence,
                               uint64_t bo_handle,
                               uint64_t offset_bytes,
                               uint64_t size_bytes,
                               MtkMaliSyncReply *out_reply) {
    if (!kc || !kc->connected) {
        return -1;
    }
    MtkMaliSyncRequest req;
    memset(&req, 0, sizeof(req));
    req.op = op;
    req.fence = fence;
    req.bo_handle = bo_handle;
    req.offset_bytes = offset_bytes;
    req.size_bytes = size_bytes;

    MtkMaliSyncReply local_rep;
    MtkMaliSyncReply *rep = out_reply ? out_reply : &local_rep;
    memset(rep, 0, sizeof(*rep));
    size_t out_sz = sizeof(*rep);
    return kc->ops.call_struct(kc->ops.ctx, MTK_MALI_SEL_SYNC,
                               &req, sizeof(req), rep, &out_sz);
}

#ifdef __cplusplus
}
#endif

#endif  /* CPDAY11_MALI_KERNEL_BRIDGE_H */
