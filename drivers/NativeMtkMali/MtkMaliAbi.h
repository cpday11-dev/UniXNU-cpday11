/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Coolpad CPDAY11 (MT6789 / Mali-G57 MC2 Valhall Gen 1 JM) userspace <-> kernel
 * NativeMtkMaliAccelerator / NativeMtkMaliUserClient wire ABI.
 *
 * Pure C11 / C++20, zero XNU dependencies, fixed-size little-endian records for
 * IOConnectCallStructMethod() and IOConnectMapMemory64() on arm64 iPadOS 17.7.11.
 */
#ifndef CPDAY11_MTK_MALI_ABI_H
#define CPDAY11_MTK_MALI_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#define MTK_MALI_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#else
#define MTK_MALI_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

#define MTK_MALI_ABI_VERSION            1u
#define MTK_MALI_OPEN_TYPE              0x4D47u  /* 'MG': Mali GPU private open type */
#define MTK_MALI_METAL_PLUGIN_NAME      "NativeMaliMetal"

#define MTK_MALI_MAX_BO_BYTES           (UINT64_C(64) * 1024u * 1024u)
#define MTK_MALI_MAX_BOS_PER_CLIENT     64u
#define MTK_MALI_CLIENT_VA_BASE         UINT64_C(0x0000000010000000)
#define MTK_MALI_CLIENT_VA_SIZE         UINT64_C(0x00000000F0000000)

/* External method selectors on NativeMtkMaliUserClient (IOConnectCallStructMethod). */
enum MtkMaliSelector {
    MTK_MALI_SEL_GET_INFO         = 0u,  /* Output: MtkMaliGetInfoReply */
    MTK_MALI_SEL_BO_OP            = 1u,  /* Input: MtkMaliBoOpRequest, Output: MtkMaliBoOpReply */
    MTK_MALI_SEL_IMPORT_IOSURFACE = 2u,  /* Input: MtkMaliImportIOSurfaceRequest, Output: Reply */
    MTK_MALI_SEL_SUBMIT_JOB       = 3u,  /* Input: MtkMaliSubmitJobRequest, Output: Reply */
    MTK_MALI_SEL_SYNC             = 4u,  /* Input: MtkMaliSyncRequest, Output: MtkMaliSyncReply */
    MTK_MALI_SEL_COUNT            = 5u
};

/* Selector 0: GetInfo */
typedef struct MtkMaliGetInfoReply {
    uint32_t abi_version;      /* MTK_MALI_ABI_VERSION */
    uint32_t gpu_id;           /* e.g. 0x90930010 (Mali-G57 MC2 r0p1) */
    uint16_t product_id;       /* 0x9093 */
    uint8_t  major;
    uint8_t  minor;
    uint8_t  status;
    uint8_t  as_count;         /* Hardware AS count (8 on G57) */
    uint8_t  js_count;         /* Hardware JS count (3: JS0/JS1/JS2) */
    uint8_t  assigned_as;      /* AS slot bound to this user client (0..7) */
    uint32_t va_bits;          /* GPU MMU VA width (48) */
    uint32_t pa_bits;          /* GPU MMU PA width (40) */
    uint32_t max_opp_mhz;      /* MT6789 max OPP (1100 MHz) */
    uint32_t cur_opp_mhz;      /* Active MFGPLL frequency (MHz) */
    uint32_t as_present;       /* AS_PRESENT bitmask */
    uint32_t js_present;       /* JS_PRESENT bitmask */
    uint32_t mmu_features;     /* Raw MMU_FEATURES */
    uint32_t reserved;
    uint64_t shader_present;   /* SHADER_PRESENT mask (e.g. 0x3 for MC2) */
    uint64_t l2_present;       /* L2_PRESENT mask */
    uint64_t tiler_present;    /* TILER_PRESENT mask */
    uint64_t va_start;         /* Client GPU VA aperture base */
    uint64_t va_size;          /* Client GPU VA aperture size */
    uint64_t max_bo_bytes;     /* Per-BO maximum size in bytes */
} MtkMaliGetInfoReply;
MTK_MALI_STATIC_ASSERT(sizeof(MtkMaliGetInfoReply) == 96u, "MtkMaliGetInfoReply ABI mismatch");

/* Selector 1: AllocBO / FreeBO */
enum MtkMaliBoOp {
    MTK_MALI_BO_OP_ALLOC = 1u,
    MTK_MALI_BO_OP_FREE  = 2u
};

enum MtkMaliBoFlags {
    MTK_MALI_BO_FLAG_CONTIGUOUS    = (1u << 0),  /* Single contiguous DMA span */
    MTK_MALI_BO_FLAG_WRITE_COMBINE = (1u << 1),  /* CPU WC mapping via clientMemoryForType */
    MTK_MALI_BO_FLAG_EXEC          = (1u << 2),  /* Allow GPU shader instruction fetch */
    MTK_MALI_BO_FLAG_READONLY      = (1u << 3)   /* GPU read-only PTE */
};

typedef struct MtkMaliBoOpRequest {
    uint32_t op;               /* MTK_MALI_BO_OP_ALLOC or MTK_MALI_BO_OP_FREE */
    uint32_t flags;            /* MtkMaliBoFlags (ALLOC only) */
    uint64_t handle;           /* BO handle (FREE only; 0 for ALLOC) */
    uint64_t size_bytes;       /* 4 KiB multiple <= MTK_MALI_MAX_BO_BYTES (ALLOC) */
    uint64_t align_bytes;      /* 0 -> 4 KiB, power-of-two <= 2 MiB (ALLOC) */
} MtkMaliBoOpRequest;
MTK_MALI_STATIC_ASSERT(sizeof(MtkMaliBoOpRequest) == 32u, "MtkMaliBoOpRequest ABI mismatch");

typedef struct MtkMaliBoOpReply {
    uint64_t handle;           /* Nonzero BO handle (ALLOC) or freed handle (FREE) */
    uint64_t gpu_iova;         /* 4 KiB-aligned GPU IOVA in client's AS */
    uint64_t size_bytes;       /* Allocated size in bytes */
    uint32_t map_token;        /* Pass as type to IOConnectMapMemory64 / clientMemoryForType */
    uint32_t page_count;       /* Number of 4 KiB pages mapped into LPAE table */
} MtkMaliBoOpReply;
MTK_MALI_STATIC_ASSERT(sizeof(MtkMaliBoOpReply) == 32u, "MtkMaliBoOpReply ABI mismatch");

/* Selector 2: ImportIOSurface */
enum MtkMaliImportFlags {
    MTK_MALI_IMPORT_FLAG_READONLY = (1u << 0),  /* GPU read-only mapping */
    MTK_MALI_IMPORT_FLAG_NO_CLEAN = (1u << 1),  /* Skip initial clean_dcache64 */
    MTK_MALI_IMPORT_FLAG_COHERENT = (1u << 2)   /* Map LPAE PTE cacheable (only if coherent) */
};

typedef struct MtkMaliImportIOSurfaceRequest {
    uint32_t iosurface_id;     /* Caller's IOSurfaceID tag (metadata / diagnostics) */
    uint32_t flags;            /* MtkMaliImportFlags */
    uint64_t user_va;          /* 4 KiB-aligned base VA in calling task (IOSurfaceGetBaseAddress) */
    uint64_t size_bytes;       /* 4 KiB multiple (IOSurfaceGetAllocSize) */
    uint64_t align_bytes;      /* 0 -> 4 KiB, power-of-two <= 2 MiB */
} MtkMaliImportIOSurfaceRequest;
MTK_MALI_STATIC_ASSERT(sizeof(MtkMaliImportIOSurfaceRequest) == 32u,
                       "MtkMaliImportIOSurfaceRequest ABI mismatch");

typedef struct MtkMaliImportIOSurfaceReply {
    uint64_t handle;           /* BO handle usable with FreeBO / SyncBO */
    uint64_t gpu_iova;         /* 4 KiB-aligned GPU IOVA in client's AS */
    uint64_t size_bytes;       /* Imported size in bytes */
    uint32_t iosurface_id;     /* Echoed IOSurfaceID */
    uint32_t page_count;       /* Wired & mapped 4 KiB page count */
} MtkMaliImportIOSurfaceReply;
MTK_MALI_STATIC_ASSERT(sizeof(MtkMaliImportIOSurfaceReply) == 32u,
                       "MtkMaliImportIOSurfaceReply ABI mismatch");

/* Selector 3: SubmitJob (Valhall v9 JM 128B-aligned chain on JS0/JS1/JS2) */
enum MtkMaliSubmitFlags {
    MTK_MALI_SUBMIT_FLAG_FLUSH_L2      = (1u << 0),  /* Clean+inv GPU L2 before submit */
    MTK_MALI_SUBMIT_FLAG_CLEAN_BO      = (1u << 1),  /* Clean bo_handle (or all non-WC BOs if 0) before submit */
    MTK_MALI_SUBMIT_FLAG_INVAL_BO      = (1u << 2)   /* Flush/inv bo_handle (or all non-WC BOs if 0) after finish */
};

typedef struct MtkMaliSubmitJobRequest {
    uint32_t js_slot;          /* 0=fragment, 1=vertex+tiler+compute, 2=compute */
    uint32_t flags;            /* MtkMaliSubmitFlags */
    uint64_t head_iova;        /* 128B-aligned Valhall v9 job descriptor head IOVA */
    uint64_t affinity_mask;    /* 0 -> full shader_present mask */
    uint64_t bo_handle;        /* Optional primary BO handle for CLEAN_BO / INVAL_BO */
    uint32_t timeout_us;       /* 0 -> 500000 us; capped at 2000000 us */
    uint32_t reserved;
} MtkMaliSubmitJobRequest;
MTK_MALI_STATIC_ASSERT(sizeof(MtkMaliSubmitJobRequest) == 40u,
                       "MtkMaliSubmitJobRequest ABI mismatch");

typedef struct MtkMaliSubmitJobReply {
    uint64_t fence;            /* Monotonic completed fence ID */
    uint64_t gpu_cycles;       /* Mali GPU_CYCLE_COUNT snapshot */
    uint64_t elapsed_us;       /* Execution duration in microseconds */
    uint32_t js_status;        /* Raw JS_STATUS register */
    uint32_t job_rawstat;      /* Raw JOB_INT_RAWSTAT */
    uint32_t mmu_rawstat;      /* Raw MMU_INT_RAWSTAT */
    uint32_t recovered;        /* 1 if hang/fault recovery ran, else 0 */
} MtkMaliSubmitJobReply;
MTK_MALI_STATIC_ASSERT(sizeof(MtkMaliSubmitJobReply) == 40u,
                       "MtkMaliSubmitJobReply ABI mismatch");

/* Selector 4: WaitFence / SyncBO */
enum MtkMaliSyncOp {
    MTK_MALI_SYNC_WAIT_FENCE          = 1u,  /* Check/wait for fence completion */
    MTK_MALI_SYNC_BO_TO_GPU           = 2u,  /* clean_dcache64 on BO physical spans */
    MTK_MALI_SYNC_BO_TO_CPU           = 3u,  /* flush_dcache64 on BO physical spans */
    MTK_MALI_SYNC_WAIT_AND_BO_TO_CPU  = 4u   /* Wait fence, then flush_dcache64 on BO */
};

typedef struct MtkMaliSyncRequest {
    uint32_t op;               /* MtkMaliSyncOp */
    uint32_t flags;            /* Reserved (must be 0) */
    uint64_t fence;            /* Target fence (WAIT_FENCE / WAIT_AND_BO_TO_CPU) */
    uint64_t bo_handle;        /* Target BO handle (BO_TO_GPU / BO_TO_CPU / combined) */
    uint64_t offset_bytes;     /* 4 KiB-aligned byte offset inside BO (0 = start) */
    uint64_t size_bytes;       /* 4 KiB-aligned byte count (0 = to end of BO) */
} MtkMaliSyncRequest;
MTK_MALI_STATIC_ASSERT(sizeof(MtkMaliSyncRequest) == 40u, "MtkMaliSyncRequest ABI mismatch");

typedef struct MtkMaliSyncReply {
    uint64_t completed_fence;  /* Latest retired GPU fence */
    uint64_t gpu_cycles;       /* Current GPU cycle counter (if powered, else last) */
    uint64_t synced_bytes;     /* Total bytes cache-maintained */
} MtkMaliSyncReply;
MTK_MALI_STATIC_ASSERT(sizeof(MtkMaliSyncReply) == 24u, "MtkMaliSyncReply ABI mismatch");

#ifdef __cplusplus
}
#endif

#endif  /* CPDAY11_MTK_MALI_ABI_H */
