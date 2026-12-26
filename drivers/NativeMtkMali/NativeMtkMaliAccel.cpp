// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789 / Helio G99, ARM Mali-G57 MC2 Valhall Gen 1 JM
// id 0x9093 r0p1 @ 0x13000000) Phase-2 IOAcceleratorES Subclass & IOUserClient.
//
// Strictly gated behind boot-arg `mtk-mali-accel=1` (opt-in, default off so Phase-1
// NativeMtkMaliService stays 100% untouched by default).
//
// Architecture (iPadOS 17.7.11 / 21H461 arm64 non-PAC):
//   - NativeMtkMaliAccelerator : public IOAcceleratorES
//       * Subclasses audited 136-byte, 168-slot prelinked com.apple.iokit.IOGPUFamily
//         IOAcceleratorES via deferred metaclass registration (0 __DATA,__mod_init_func)
//         and non-PAC _vm_kernel_slide jump thunks (mali-accel-bindings.o).
//       * Publishes MetalPluginName = "NativeMaliMetal" and NativeSandboxGrantProcess (OSString).
//       * Refuses standard IOGPUDeviceCreate (type 1 / any type != 'MG' 0x4D47) cleanly
//         with kIOReturnUnsupported; accepts private open type 0x4D47 ('MG').
//       * Serializes GPU power-refcounting, AS0..AS7 MMU management, 3-slot Valhall JM
//         submission (JS0 fragment / JS1 vertex+tiler+compute / JS2 compute), and
//         soft-reset hang recovery through an IOWorkLoop + IOCommandGate.
//   - NativeMtkMaliUserClient : public IOUserClient
//       * Exact 186-slot IOUserClient vtable (0 shifted slots).
//       * Per-client hardware AS slot (AS0..AS7), 4 KiB ARMv8 LPAE page table,
//         MtkMaliVaAllocator, and BO table (owned DMA BOs + imported IOSurfaces).
//       * Selectors 0..4: GetInfo, AllocBO/FreeBO, ImportIOSurface, SubmitJob,
//         WaitFence/SyncBO + clientMemoryForType BO mapping.
//
// Strictly zero floating-point arithmetic.

#include "MtkMaliAbi.h"
#include "MtkMaliHw.h"
#include "OriginalIOAcceleratorESABI.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
bool mtk_pwrap_available(void);
bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val);
bool mtk_pwrap_write16(uint16_t reg, uint16_t val);
void clean_dcache64(addr64_t addr, unsigned count, int phys);
void flush_dcache64(addr64_t addr, unsigned count, int phys);

// Shared Phase-1 stage & stats (defined in NativeMtkMali.cpp).
extern volatile uint32_t native_mtk_mali_stage;
extern volatile uint32_t native_mtk_mali_stats[16];

// Phase-2 accelerator telemetry:
//   [0] client_opens        [1] foreign_opens       [2] last_foreign_type
//   [3] active_clients      [4] active_as_mask      [5] bo_allocs
//   [6] bo_frees            [7] iosurface_imports   [8] jobs_submitted
//   [9] jobs_completed      [10] jobs_failed        [11] hang_recoveries
//   [12] last_js_slot       [13] last_job_rc        [14] sync_calls
//   [15] fence_lo
volatile uint32_t native_mtk_mali_accel_stats[16] = {};
}

namespace {

struct AccelRegionSpec {
    uint64_t phys;
    uint64_t size;
};

static constexpr AccelRegionSpec kAccelRegions[MTK_MALI_REG_COUNT] = {
    { MTK_MALI_TOPCKGEN_PHYS,    MTK_MALI_TOPCKGEN_SIZE    },
    { MTK_MALI_INFRACFG_AO_PHYS, MTK_MALI_INFRACFG_AO_SIZE },
    { MTK_MALI_SPM_PHYS,         MTK_MALI_SPM_SIZE         },
    { MTK_MALI_APMIXEDSYS_PHYS,  MTK_MALI_APMIXEDSYS_SIZE  },
    { MTK_MALI_MFGCFG_PHYS,      MTK_MALI_MFGCFG_SIZE      },
    { MTK_MALI_GPU_PHYS,         MTK_MALI_GPU_SIZE         },
};

static constexpr uint64_t kMaliPhysMask40 = UINT64_C(0x000000FFFFFFF000);
static constexpr uint32_t kSelfTestPtPages = 8u;
static constexpr uint32_t kClientPtPages = 64u;  // 256 KiB contiguous LPAE pool per client
static constexpr uint64_t kSelfTestIova = UINT64_C(0x0000000010000000);
static constexpr uint32_t kMaxCacheChunk = UINT32_C(0x10000000);

struct AccelMmioCtx {
    volatile uint8_t *bases[MTK_MALI_REG_COUNT];
    uint64_t sizes[MTK_MALI_REG_COUNT];
    bool usePwrap;
};

static uint32_t accelMmioRead32(void *rawCtx, uint32_t region, uint32_t offset) {
    AccelMmioCtx *c = static_cast<AccelMmioCtx *>(rawCtx);
    if (!c || region >= MTK_MALI_REG_COUNT || !c->bases[region] ||
        (offset & 3u) != 0u || static_cast<uint64_t>(offset) + 4u > c->sizes[region]) {
        return UINT32_C(0xFFFFFFFF);
    }
    const uint32_t val = *reinterpret_cast<volatile uint32_t *>(c->bases[region] + offset);
    __asm__ volatile("dsb ld" ::: "memory");
    return val;
}

static void accelMmioWrite32(void *rawCtx, uint32_t region, uint32_t offset, uint32_t val) {
    AccelMmioCtx *c = static_cast<AccelMmioCtx *>(rawCtx);
    if (!c || region >= MTK_MALI_REG_COUNT || !c->bases[region] ||
        (offset & 3u) != 0u || static_cast<uint64_t>(offset) + 4u > c->sizes[region]) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(c->bases[region] + offset) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static bool accelPmicRead16(void *rawCtx, uint16_t reg, uint16_t *outVal) {
    AccelMmioCtx *c = static_cast<AccelMmioCtx *>(rawCtx);
    if (!c || !c->usePwrap) {
        return false;
    }
    return mtk_pwrap_read16(reg, outVal);
}

static bool accelPmicWrite16(void *rawCtx, uint16_t reg, uint16_t val) {
    AccelMmioCtx *c = static_cast<AccelMmioCtx *>(rawCtx);
    if (!c || !c->usePwrap) {
        return false;
    }
    return mtk_pwrap_write16(reg, val);
}

static void accelDelayUs(void *, uint32_t us) {
    if (us >= 1000u) {
        IOSleep((us + 999u) / 1000u);
    } else if (us > 0u) {
        IODelay(us);
    }
}

static uint64_t accelNowUs(void *) {
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

static void accelCacheCleanPhys(void *, uint64_t phys, uint64_t bytes) {
    if (phys == 0u || bytes == 0u) {
        return;
    }
    uint64_t off = 0u;
    while (off < bytes) {
        const uint64_t rem = bytes - off;
        const uint32_t chunk = (rem > kMaxCacheChunk) ? kMaxCacheChunk : static_cast<uint32_t>(rem);
        clean_dcache64(static_cast<addr64_t>(phys + off), chunk, 1);
        off += chunk;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void accelCacheFlushPhys(void *, uint64_t phys, uint64_t bytes) {
    if (phys == 0u || bytes == 0u) {
        return;
    }
    uint64_t off = 0u;
    while (off < bytes) {
        const uint64_t rem = bytes - off;
        const uint32_t chunk = (rem > kMaxCacheChunk) ? kMaxCacheChunk : static_cast<uint32_t>(rem);
        flush_dcache64(static_cast<addr64_t>(phys + off), chunk, 1);
        off += chunk;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

// Maintain contiguous physical runs inside a page list to minimize dcache calls.
static uint64_t maintainPageList(const uint64_t *pages,
                                 uint32_t startPage,
                                 uint32_t pageCount,
                                 bool invalidate) {
    if (!pages || pageCount == 0u) {
        return 0u;
    }
    uint64_t total = 0u;
    uint32_t i = 0u;
    while (i < pageCount) {
        const uint64_t runBase = pages[startPage + i];
        uint32_t runPages = 1u;
        while ((i + runPages) < pageCount &&
               pages[startPage + i + runPages] ==
                   runBase + (static_cast<uint64_t>(runPages) * MALI_PAGE_SIZE)) {
            ++runPages;
        }
        const uint64_t runBytes = static_cast<uint64_t>(runPages) * MALI_PAGE_SIZE;
        if (invalidate) {
            accelCacheFlushPhys(nullptr, runBase, runBytes);
        } else {
            accelCacheCleanPhys(nullptr, runBase, runBytes);
        }
        total += runBytes;
        i += runPages;
    }
    return total;
}

static bool extractPhysPages(IOMemoryDescriptor *desc,
                             uint64_t sizeBytes,
                             uint32_t paBits,
                             uint64_t *outPages,
                             uint32_t expectedPages) {
    if (!desc || !outPages || sizeBytes == 0u || (sizeBytes & MALI_PAGE_MASK) != 0u) {
        return false;
    }
    uint32_t pageIdx = 0u;
    uint64_t offset = 0u;
    while (offset < sizeBytes) {
        IOByteCount segLen = 0u;
        const IOPhysicalAddress segPhys = desc->getPhysicalSegment(
            static_cast<IOByteCount>(offset), &segLen, kIOMemoryMapperNone);
        const uint64_t pa = static_cast<uint64_t>(segPhys);
        if (pa == 0u || (pa & MALI_PAGE_MASK) != 0u || segLen < MALI_PAGE_SIZE) {
            return false;
        }
        uint64_t usable = static_cast<uint64_t>(segLen) & (~MALI_PAGE_MASK);
        if (usable > sizeBytes - offset) {
            usable = sizeBytes - offset;
        }
        const uint64_t segEnd = pa + usable;
        if (segEnd < pa || (paBits < 64u && ((segEnd - 1u) >> paBits) != 0u)) {
            return false;
        }
        const uint32_t segPages = static_cast<uint32_t>(usable >> MALI_PAGE_SHIFT);
        if (pageIdx + segPages > expectedPages) {
            return false;
        }
        for (uint32_t p = 0u; p < segPages; ++p) {
            outPages[pageIdx++] = pa + (static_cast<uint64_t>(p) * MALI_PAGE_SIZE);
        }
        offset += usable;
    }
    return pageIdx == expectedPages;
}

}  // namespace

class NativeMtkMaliUserClient;

// ============================================================================
// NativeMtkMaliAccelerator : public IOAcceleratorES
// Exact 168-slot vtable (0 added virtual methods, 0 shifted slots).
// ============================================================================

class NativeMtkMaliAccelerator : public IOAcceleratorES {
    OSDeclareDefaultStructors(NativeMtkMaliAccelerator)

public:
    bool init(OSDictionary *dictionary = nullptr) APPLE_KEXT_OVERRIDE;
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free(void) APPLE_KEXT_OVERRIDE;
    IOReturn newUserClient(task_t owningTask,
                           void *securityID,
                           UInt32 type,
                           OSDictionary *properties,
                           IOUserClient **handler) APPLE_KEXT_OVERRIDE;

    // Non-virtual internal API used by NativeMtkMaliUserClient (serialized on IOWorkLoop).
    void copyGpuInfo(MtkMaliGpuInfo *outInfo, uint32_t *outFreqHz) const;
    IOReturn acquireClientAs(uint64_t ptPoolPa,
                             uint32_t ptPoolPages,
                             uint32_t vaBits,
                             uint32_t paBits,
                             uint32_t *outAsNr);
    void releaseClientAs(uint32_t asNr);
    IOReturn flushClientAs(uint32_t asNr,
                           uint64_t iova,
                           uint64_t sizeBytes,
                           uint64_t ptPoolPa,
                           uint32_t ptUsedPages,
                           bool flushMem);
    IOReturn submitJob(uint32_t asNr,
                       uint32_t jsSlot,
                       uint64_t headIova,
                       uint64_t affinityMask,
                       uint32_t timeoutUs,
                       bool flushL2,
                       MtkMaliJmResult *outJmRes,
                       uint64_t *outFence);
    void queryFenceState(uint64_t *outFence, uint64_t *outCycles);

private:
    struct AsBinding {
        bool     active;
        uint64_t ptPoolPa;
        uint32_t ptPoolPages;
        uint32_t vaBits;
        uint32_t paBits;
    };

    struct AcquireArgs {
        uint64_t ptPoolPa;
        uint32_t ptPoolPages;
        uint32_t vaBits;
        uint32_t paBits;
        uint32_t *outAsNr;
    };

    struct FlushArgs {
        uint32_t asNr;
        uint64_t iova;
        uint64_t sizeBytes;
        uint64_t ptPoolPa;
        uint32_t ptUsedPages;
        bool     flushMem;
    };

    struct SubmitArgs {
        uint32_t         asNr;
        uint32_t         jsSlot;
        uint64_t         headIova;
        uint64_t         affinityMask;
        uint32_t         timeoutUs;
        bool             flushL2;
        MtkMaliJmResult *outJmRes;
        uint64_t        *outFence;
    };

    struct FenceArgs {
        uint64_t *outFence;
        uint64_t *outCycles;
    };

    static IOReturn acquireAsAction(OSObject *owner, void *a0, void *, void *, void *);
    static IOReturn releaseAsAction(OSObject *owner, void *a0, void *, void *, void *);
    static IOReturn flushAsAction(OSObject *owner, void *a0, void *, void *, void *);
    static IOReturn submitJobAction(OSObject *owner, void *a0, void *, void *, void *);
    static IOReturn queryFenceAction(OSObject *owner, void *a0, void *, void *, void *);
    static IOReturn shutdownAction(OSObject *owner, void *, void *, void *, void *);

    bool mapAllMmio();
    void unmapAllMmio();
    int ensureHardwarePoweredLocked();
    void powerDownHardwareLocked();
    int rebindAllActiveAsLocked();
    void runBootSelfTest();
    void publishProperties();

    IOMemoryDescriptor *regDescs[MTK_MALI_REG_COUNT] = {};
    IOMemoryMap *regMaps[MTK_MALI_REG_COUNT] = {};
    AccelMmioCtx mmioCtx = {};
    MtkMaliOps hwOps = {};

    IOWorkLoop *workLoop = nullptr;
    IOCommandGate *commandGate = nullptr;

    MtkMaliPmicState pmicState = {};
    MtkMaliGpuInfo gpuInfo = {};
    MtkMaliAsPool asPool = {};
    AsBinding asBindings[MTK_MALI_MAX_AS] = {};
    MtkMaliSelfTestResult selfTestRes = {};

    uint64_t completedFence = 0u;
    uint64_t lastCycles = 0u;
    uint32_t activeClients = 0u;
    uint32_t actualFreqHz = 0u;
    uint32_t selfTestJs = 1u;
    bool diagEnabled = false;
    bool selfTestEnabled = true;
    bool selfTestPassed = false;
    bool subsysPowered = false;
    bool coresPowered = false;
    bool stopping = false;
};

// ============================================================================
// NativeMtkMaliUserClient : public IOUserClient
// Exact 186-slot IOUserClient vtable (0 added virtual methods, 0 shifted slots).
// ============================================================================

class NativeMtkMaliUserClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeMtkMaliUserClient)

public:
    bool initWithTask(task_t owningTask,
                      void *securityToken,
                      UInt32 type,
                      OSDictionary *properties) APPLE_KEXT_OVERRIDE;
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free(void) APPLE_KEXT_OVERRIDE;
    IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
    IOReturn clientDied(void) APPLE_KEXT_OVERRIDE;
    IOReturn externalMethod(uint32_t selector,
                            IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch,
                            OSObject *target,
                            void *reference) APPLE_KEXT_OVERRIDE;
    IOReturn clientMemoryForType(UInt32 type,
                                 IOOptionBits *options,
                                 IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;

    // Non-virtual kernel-internal helper for importing an IOMemoryDescriptor directly.
    IOReturn importMemoryDescriptor(IOMemoryDescriptor *desc,
                                    bool alreadyPrepared,
                                    uint32_t iosurfaceId,
                                    uint32_t flags,
                                    uint64_t alignBytes,
                                    MtkMaliImportIOSurfaceReply *reply);

private:
    struct BoEntry {
        bool                inUse;
        bool                isImported;
        bool                isWriteCombine;
        bool                prepared;
        uint64_t            handle;
        uint32_t            mapToken;
        uint32_t            iosurfaceId;
        uint32_t            flags;
        uint32_t            pageCount;
        uint64_t            gpuIova;
        uint64_t            sizeBytes;
        IOMemoryDescriptor *desc;
        uint64_t           *physPages;
    };

    IOReturn handleGetInfo(IOExternalMethodArguments *args);
    IOReturn handleBoOp(IOExternalMethodArguments *args);
    IOReturn handleAllocBo(const MtkMaliBoOpRequest *req, MtkMaliBoOpReply *reply);
    IOReturn handleFreeBo(const MtkMaliBoOpRequest *req, MtkMaliBoOpReply *reply);
    IOReturn handleImportIOSurface(IOExternalMethodArguments *args);
    IOReturn handleSubmitJob(IOExternalMethodArguments *args);
    IOReturn handleSync(IOExternalMethodArguments *args);

    BoEntry *findBoLocked(uint64_t handle);
    BoEntry *findFreeBoLocked();
    void releaseBoLocked(BoEntry *bo, bool flushGpuTlb);
    void teardownClient();

    task_t owningTask = nullptr;
    NativeMtkMaliAccelerator *accelerator = nullptr;
    IOLock *clientLock = nullptr;

    IOBufferMemoryDescriptor *ptPoolMem = nullptr;
    uint64_t *ptPoolVa = nullptr;
    uint64_t ptPoolPa = 0u;
    MtkMaliLpaeTable lpaeTable = {};
    MtkMaliVaAllocator vaAlloc = {};

    BoEntry bos[MTK_MALI_MAX_BOS_PER_CLIENT] = {};
    uint64_t nextHandle = 1u;
    uint32_t nextMapToken = 1u;
    uint32_t assignedAs = MTK_MALI_MAX_AS;
    uint32_t openType = 0u;
    bool asAcquired = false;
    bool closed = false;
    bool ptDirty = false;
};

OSDefineMetaClassAndStructors(NativeMtkMaliUserClient, IOUserClient)

// ============================================================================
// NativeMtkMaliAccelerator Implementation
// ============================================================================

bool NativeMtkMaliAccelerator::init(OSDictionary *dictionary) {
    if (!IOService::init(dictionary)) {
        return false;
    }
    memset(&mmioCtx, 0, sizeof(mmioCtx));
    memset(&hwOps, 0, sizeof(hwOps));
    memset(&pmicState, 0, sizeof(pmicState));
    memset(&gpuInfo, 0, sizeof(gpuInfo));
    memset(&asPool, 0, sizeof(asPool));
    memset(asBindings, 0, sizeof(asBindings));
    memset(&selfTestRes, 0, sizeof(selfTestRes));
    return true;
}

bool NativeMtkMaliAccelerator::mapAllMmio() {
    for (uint32_t i = 0u; i < MTK_MALI_REG_COUNT; ++i) {
        regDescs[i] = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kAccelRegions[i].phys),
            static_cast<IOByteCount>(kAccelRegions[i].size),
            kIODirectionInOut);
        if (!regDescs[i]) {
            unmapAllMmio();
            return false;
        }
        regMaps[i] = regDescs[i]->map(kIOMapInhibitCache);
        if (!regMaps[i]) {
            unmapAllMmio();
            return false;
        }
        mmioCtx.bases[i] = reinterpret_cast<volatile uint8_t *>(regMaps[i]->getVirtualAddress());
        mmioCtx.sizes[i] = kAccelRegions[i].size;
        if (!mmioCtx.bases[i]) {
            unmapAllMmio();
            return false;
        }
    }
    return true;
}

void NativeMtkMaliAccelerator::unmapAllMmio() {
    for (uint32_t i = 0u; i < MTK_MALI_REG_COUNT; ++i) {
        mmioCtx.bases[i] = nullptr;
        mmioCtx.sizes[i] = 0u;
        OSSafeReleaseNULL(regMaps[i]);
        OSSafeReleaseNULL(regDescs[i]);
    }
}

int NativeMtkMaliAccelerator::ensureHardwarePoweredLocked() {
    if (subsysPowered && coresPowered) {
        return MTK_MALI_OK;
    }
    if (!subsysPowered) {
        int rc = mtk_mali_subsystem_power_on(&hwOps, MTK_MALI_SAFE_FREQ_HZ,
                                             &pmicState, &actualFreqHz);
        if (rc != MTK_MALI_OK) {
            return rc;
        }
        subsysPowered = true;
        native_mtk_mali_stats[15] =
            ((pmicState.vsram_uv / 1000u) << 16) | ((pmicState.vgpu_uv / 1000u) & 0xFFFFu);

        rc = mtk_mali_gpu_soft_reset(&hwOps);
        if (rc != MTK_MALI_OK) {
            powerDownHardwareLocked();
            return rc;
        }
        if (gpuInfo.gpu_id == 0u) {
            rc = mtk_mali_gpu_probe_info(&hwOps, &gpuInfo);
            if (rc != MTK_MALI_OK) {
                powerDownHardwareLocked();
                return rc;
            }
        }
    }
    if (!coresPowered) {
        const int rc = mtk_mali_gpu_power_on_cores(&hwOps, &gpuInfo);
        if (rc != MTK_MALI_OK) {
            powerDownHardwareLocked();
            return rc;
        }
        coresPowered = true;
    }
    return MTK_MALI_OK;
}

void NativeMtkMaliAccelerator::powerDownHardwareLocked() {
    if (subsysPowered && coresPowered) {
        for (uint32_t i = 0u; i < MTK_MALI_MAX_AS; ++i) {
            if (asBindings[i].active) {
                (void)mtk_mali_mmu_disable_as(&hwOps, i);
            }
        }
    }
    if (coresPowered) {
        (void)mtk_mali_gpu_power_off_cores(&hwOps, &gpuInfo);
        coresPowered = false;
    }
    if (subsysPowered) {
        (void)mtk_mali_subsystem_power_off(&hwOps, &pmicState);
        subsysPowered = false;
    }
}

int NativeMtkMaliAccelerator::rebindAllActiveAsLocked() {
    int firstErr = MTK_MALI_OK;
    for (uint32_t i = 0u; i < MTK_MALI_MAX_AS; ++i) {
        if (!asBindings[i].active) {
            continue;
        }
        accelCacheCleanPhys(nullptr, asBindings[i].ptPoolPa,
                            static_cast<uint64_t>(asBindings[i].ptPoolPages) * MALI_PAGE_SIZE);
        MtkMaliLpaeTable pt = {};
        pt.pool_pa = asBindings[i].ptPoolPa;
        pt.pool_pages = asBindings[i].ptPoolPages;
        pt.va_bits = asBindings[i].vaBits;
        pt.pa_bits = asBindings[i].paBits;
        const int rc = mtk_mali_mmu_enable_as(&hwOps, i, &pt, false);
        if (rc != MTK_MALI_OK && firstErr == MTK_MALI_OK) {
            firstErr = rc;
        }
    }
    return firstErr;
}

void NativeMtkMaliAccelerator::runBootSelfTest() {
    const IOOptionBits dmaOpts = static_cast<IOOptionBits>(kIODirectionOutIn) |
                                 static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    const uint64_t ptBytes = static_cast<uint64_t>(kSelfTestPtPages) * MALI_PAGE_SIZE;

    IOBufferMemoryDescriptor *ptMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dmaOpts, static_cast<mach_vm_size_t>(ptBytes),
        static_cast<mach_vm_address_t>(kMaliPhysMask40));
    IOBufferMemoryDescriptor *stMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dmaOpts, static_cast<mach_vm_size_t>(MALI_PAGE_SIZE),
        static_cast<mach_vm_address_t>(kMaliPhysMask40));

    if (!ptMem || !stMem) {
        OSSafeReleaseNULL(stMem);
        OSSafeReleaseNULL(ptMem);
        IOLog("NativeMtkMaliAccelerator: self-test DMA allocation failed\n");
        return;
    }

    uint64_t *ptVa = static_cast<uint64_t *>(ptMem->getBytesNoCopy());
    uint8_t *stVa = static_cast<uint8_t *>(stMem->getBytesNoCopy());
    IOByteCount ptSegLen = 0u;
    IOByteCount stSegLen = 0u;
    const uint64_t ptPa = static_cast<uint64_t>(ptMem->getPhysicalSegment(0u, &ptSegLen));
    const uint64_t stPa = static_cast<uint64_t>(stMem->getPhysicalSegment(0u, &stSegLen));

    MtkMaliLpaeTable pt = {};
    if (ptVa && stVa && ptPa != 0u && stPa != 0u && ptSegLen >= ptBytes &&
        stSegLen >= MALI_PAGE_SIZE &&
        mtk_mali_lpae_init(&pt, ptVa, ptPa, kSelfTestPtPages, gpuInfo.va_bits, gpuInfo.pa_bits)) {
        accelCacheCleanPhys(nullptr, ptPa, ptBytes);
        int rc = mtk_mali_mmu_enable_as(&hwOps, 0u, &pt, false);
        if (rc == MTK_MALI_OK) {
            rc = mtk_mali_run_write_value_selftest(&hwOps, 0u, selfTestJs, &pt, stVa, stPa,
                                                   kSelfTestIova, gpuInfo.shader_present,
                                                   &selfTestRes);
            (void)mtk_mali_mmu_disable_as(&hwOps, 0u);
        }
        native_mtk_mali_stats[8] = static_cast<uint32_t>(rc);
        native_mtk_mali_stats[9] = selfTestRes.job_rawstat;
        native_mtk_mali_stats[10] = selfTestRes.mmu_rawstat;
        native_mtk_mali_stats[11] = selfTestRes.js_status;
        native_mtk_mali_stats[12] = selfTestRes.job1_status;
        native_mtk_mali_stats[13] = selfTestRes.job2_status;
        native_mtk_mali_stats[14] = static_cast<uint32_t>(selfTestRes.observed_cycles);
        if (rc == MTK_MALI_OK) {
            selfTestPassed = true;
            native_mtk_mali_stage = 5u;
            native_mtk_mali_stats[0] = 5u;
            IOLog("NativeMtkMaliAccelerator: JS%u WRITE_VALUE self-test PASS "
                  "(magic=0x%016llx cycles=%llu elapsed=%llu us)\n",
                  selfTestJs,
                  static_cast<unsigned long long>(selfTestRes.observed_magic),
                  static_cast<unsigned long long>(selfTestRes.observed_cycles),
                  static_cast<unsigned long long>(selfTestRes.elapsed_us));
        } else {
            IOLog("NativeMtkMaliAccelerator: JS%u WRITE_VALUE self-test FAIL rc=%d\n",
                  selfTestJs, rc);
        }
    }

    OSSafeReleaseNULL(stMem);
    OSSafeReleaseNULL(ptMem);
}

void NativeMtkMaliAccelerator::publishProperties() {
    setName("NativeMtkMaliAccelerator");
    setProperty("compatible", "mediatek,mt6789-mali");
    setProperty("model", "ARM Mali-G57 MC2 (Valhall Gen 1 JM)");
    setProperty("MetalPluginName", MTK_MALI_METAL_PLUGIN_NAME);
    // Explicit comma-separated iPadOS 17 process allowlist parsed by
    // UniXNU zzw-native-adreno-sandbox-grant.patch's native_sandbox_grant()
    // (exact 16-char proc_selfname prefix match; wildcard "*" is not supported
    // in 21H461's patch).
    static constexpr const char kNativeSandboxGrantProcesses[] =
        "backboardd,SpringBoard,WindowServer,iconservicesagent,mediaserverd,"
        "MTLCompilerService,PosterBoard,Preferences,Settings,MobileSafari,"
        "com.apple.WebKit,MobileSlideShow,Spotlight,Camera,RenderBox,QuartzCore,"
        "CoreAnimation,cpday11-ctl,mali-test";
    setProperty("NativeSandboxGrantProcess", kNativeSandboxGrantProcesses);

    static constexpr uint32_t kArmVendorId = 0x13B5u;
    if (OSData *vid = OSData::withBytes(&kArmVendorId, sizeof(kArmVendorId))) {
        setProperty("vendor-id", vid);
        vid->release();
    }
    if (OSData *did = OSData::withBytes(&gpuInfo.gpu_id, sizeof(gpuInfo.gpu_id))) {
        setProperty("device-id", did);
        did->release();
    }

    setProperty("gpu-id", gpuInfo.gpu_id, 32u);
    setProperty("shader-present", gpuInfo.shader_present, 64u);
    setProperty("l2-present", gpuInfo.l2_present, 64u);
    setProperty("tiler-present", gpuInfo.tiler_present, 64u);
    setProperty("as-present", gpuInfo.as_present, 32u);
    setProperty("js-present", gpuInfo.js_present, 32u);
    setProperty("mmu-va-bits", gpuInfo.va_bits, 32u);
    setProperty("mmu-pa-bits", gpuInfo.pa_bits, 32u);
    setProperty("mfgpll-khz", actualFreqHz / 1000u, 32u);
    setProperty("mali-max-opp-mhz", MTK_MALI_MAX_OPP_MHZ, 32u);
    setProperty("mali-abi-version", MTK_MALI_ABI_VERSION, 32u);
    setProperty("mali-open-type", MTK_MALI_OPEN_TYPE, 32u);
    setProperty("vgpu-mv", pmicState.vgpu_uv / 1000u, 32u);
    setProperty("vsram-gpu-mv", pmicState.vsram_uv / 1000u, 32u);
    setProperty("selftest-js", selfTestJs, 32u);
    setProperty("selftest-passed", selfTestPassed);
    setProperty("selftest-cycles", selfTestRes.observed_cycles, 64u);
}

bool NativeMtkMaliAccelerator::start(IOService *provider) {
    if (!IOService::start(provider)) {
        return false;
    }

    uint32_t diagArg = 0u;
    uint32_t selftestArg = 1u;
    uint32_t jsArg = 1u;
    PE_parse_boot_argn("mtk-mali-diag", &diagArg, sizeof(diagArg));
    PE_parse_boot_argn("mtk-mali-selftest", &selftestArg, sizeof(selftestArg));
    PE_parse_boot_argn("mtk-mali-js", &jsArg, sizeof(jsArg));
    diagEnabled = (diagArg != 0u);
    selfTestEnabled = (selftestArg != 0u);
    selfTestJs = (jsArg == 2u) ? 2u : 1u;

    if (!mapAllMmio()) {
        IOLog("NativeMtkMaliAccelerator: failed to map MT6789 MMIO windows\n");
        return false;
    }

    mmioCtx.usePwrap = mtk_pwrap_available();
    hwOps.ctx = &mmioCtx;
    hwOps.mmio_read32 = &accelMmioRead32;
    hwOps.mmio_write32 = &accelMmioWrite32;
    hwOps.pmic_read16 = mmioCtx.usePwrap ? &accelPmicRead16 : nullptr;
    hwOps.pmic_write16 = mmioCtx.usePwrap ? &accelPmicWrite16 : nullptr;
    hwOps.delay_us = &accelDelayUs;
    hwOps.now_us = &accelNowUs;
    hwOps.cache_clean = &accelCacheCleanPhys;
    hwOps.cache_invalidate = &accelCacheFlushPhys;

    workLoop = IOWorkLoop::workLoop();
    commandGate = workLoop ? IOCommandGate::commandGate(this) : nullptr;
    if (!workLoop || !commandGate || workLoop->addEventSource(commandGate) != kIOReturnSuccess) {
        IOLog("NativeMtkMaliAccelerator: failed creating IOWorkLoop/IOCommandGate\n");
        OSSafeReleaseNULL(commandGate);
        OSSafeReleaseNULL(workLoop);
        unmapAllMmio();
        return false;
    }

    const int rc = ensureHardwarePoweredLocked();
    if (rc != MTK_MALI_OK) {
        if (rc == MTK_MALI_ERR_NO_HW) {
            native_mtk_mali_stage = 2u;
            native_mtk_mali_stats[0] = 2u;
        }
        IOLog("NativeMtkMaliAccelerator: hardware bring-up failed (rc=%d)\n", rc);
        workLoop->removeEventSource(commandGate);
        OSSafeReleaseNULL(commandGate);
        OSSafeReleaseNULL(workLoop);
        unmapAllMmio();
        return false;
    }

    mtk_mali_as_pool_init(&asPool, gpuInfo.as_present);

    native_mtk_mali_stage = 4u;
    native_mtk_mali_stats[0] = 4u;
    native_mtk_mali_stats[1] = gpuInfo.gpu_id;
    native_mtk_mali_stats[2] = static_cast<uint32_t>(gpuInfo.shader_present);
    native_mtk_mali_stats[3] = static_cast<uint32_t>(gpuInfo.l2_present);
    native_mtk_mali_stats[4] = static_cast<uint32_t>(gpuInfo.tiler_present);
    native_mtk_mali_stats[5] = gpuInfo.mmu_features;
    native_mtk_mali_stats[6] = gpuInfo.as_present;
    native_mtk_mali_stats[7] = gpuInfo.js_present;

    IOLog("NativeMtkMaliAccelerator: IOAcceleratorES Mali-G57 id=0x%04x r%up%u.%u "
          "shader=0x%llx l2=0x%llx tiler=0x%llx as=0x%x js=0x%x va=%u pa=%u "
          "plugin=%s open_type=0x%x\n",
          gpuInfo.product_id, gpuInfo.major, gpuInfo.minor, gpuInfo.status,
          static_cast<unsigned long long>(gpuInfo.shader_present),
          static_cast<unsigned long long>(gpuInfo.l2_present),
          static_cast<unsigned long long>(gpuInfo.tiler_present),
          gpuInfo.as_present, gpuInfo.js_present, gpuInfo.va_bits, gpuInfo.pa_bits,
          MTK_MALI_METAL_PLUGIN_NAME, MTK_MALI_OPEN_TYPE);

    if (selfTestEnabled) {
        runBootSelfTest();
    }

    // Idle power-down until the first NativeMtkMaliUserClient opens.
    powerDownHardwareLocked();

    publishProperties();
    registerService();
    native_mtk_mali_stage = 6u;
    native_mtk_mali_stats[0] = 6u;
    return true;
}

IOReturn NativeMtkMaliAccelerator::newUserClient(task_t owningTask,
                                                 void *securityID,
                                                 UInt32 type,
                                                 OSDictionary *properties,
                                                 IOUserClient **handler) {
    if (!handler) {
        return kIOReturnBadArgument;
    }
    *handler = nullptr;
    if (stopping || !commandGate) {
        return kIOReturnNotReady;
    }

    // Refuse standard IOGPUDeviceCreate (type 1 / API-tagged type 1) and any
    // non-private open types cleanly so Apple's IOGPU library never mistakes
    // NativeMtkMaliAccelerator for an Apple AGX kernel client.
    if (type != MTK_MALI_OPEN_TYPE) {
        __atomic_add_fetch(&native_mtk_mali_accel_stats[1], 1u, __ATOMIC_RELAXED);
        native_mtk_mali_accel_stats[2] = type;
        if (diagEnabled) {
            IOLog("NativeMtkMaliAccelerator: refusing foreign open type=0x%x\n",
                  static_cast<unsigned>(type));
        }
        return kIOReturnUnsupported;
    }

    NativeMtkMaliUserClient *client = new NativeMtkMaliUserClient;
    if (!client) {
        return kIOReturnNoMemory;
    }
    if (!client->initWithTask(owningTask, securityID, type, properties)) {
        client->release();
        return kIOReturnBadArgument;
    }
    if (!client->attach(this)) {
        client->release();
        return kIOReturnInternalError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnNoResources;
    }

    __atomic_add_fetch(&native_mtk_mali_accel_stats[0], 1u, __ATOMIC_RELAXED);
    *handler = client;
    return kIOReturnSuccess;
}

void NativeMtkMaliAccelerator::copyGpuInfo(MtkMaliGpuInfo *outInfo, uint32_t *outFreqHz) const {
    if (outInfo) {
        *outInfo = gpuInfo;
    }
    if (outFreqHz) {
        *outFreqHz = actualFreqHz;
    }
}

IOReturn NativeMtkMaliAccelerator::acquireAsAction(OSObject *owner,
                                                   void *a0,
                                                   void *,
                                                   void *,
                                                   void *) {
    auto *self = static_cast<NativeMtkMaliAccelerator *>(owner);
    auto *args = static_cast<AcquireArgs *>(a0);
    if (!self || !args || !args->outAsNr || self->stopping) {
        return kIOReturnNotReady;
    }

    uint32_t asNr = 0u;
    if (!mtk_mali_as_pool_alloc(&self->asPool, &asNr)) {
        return kIOReturnNoResources;
    }

    const int pwrRc = self->ensureHardwarePoweredLocked();
    if (pwrRc != MTK_MALI_OK) {
        (void)mtk_mali_as_pool_free(&self->asPool, asNr);
        return kIOReturnIOError;
    }

    accelCacheCleanPhys(nullptr, args->ptPoolPa,
                        static_cast<uint64_t>(args->ptPoolPages) * MALI_PAGE_SIZE);
    MtkMaliLpaeTable pt = {};
    pt.pool_pa = args->ptPoolPa;
    pt.pool_pages = args->ptPoolPages;
    pt.va_bits = args->vaBits;
    pt.pa_bits = args->paBits;

    const int mmuRc = mtk_mali_mmu_enable_as(&self->hwOps, asNr, &pt, false);
    if (mmuRc != MTK_MALI_OK) {
        (void)mtk_mali_as_pool_free(&self->asPool, asNr);
        if (self->activeClients == 0u) {
            self->powerDownHardwareLocked();
        }
        return kIOReturnIOError;
    }

    self->asBindings[asNr].active = true;
    self->asBindings[asNr].ptPoolPa = args->ptPoolPa;
    self->asBindings[asNr].ptPoolPages = args->ptPoolPages;
    self->asBindings[asNr].vaBits = args->vaBits;
    self->asBindings[asNr].paBits = args->paBits;
    self->activeClients++;
    native_mtk_mali_accel_stats[3] = self->activeClients;
    native_mtk_mali_accel_stats[4] = self->asPool.active_mask;
    *args->outAsNr = asNr;
    return kIOReturnSuccess;
}

IOReturn NativeMtkMaliAccelerator::acquireClientAs(uint64_t ptPoolPa,
                                                   uint32_t ptPoolPages,
                                                   uint32_t vaBits,
                                                   uint32_t paBits,
                                                   uint32_t *outAsNr) {
    if (!commandGate || !outAsNr || ptPoolPa == 0u || ptPoolPages == 0u) {
        return kIOReturnBadArgument;
    }
    AcquireArgs args = { ptPoolPa, ptPoolPages, vaBits, paBits, outAsNr };
    return commandGate->runAction(&NativeMtkMaliAccelerator::acquireAsAction, &args);
}

IOReturn NativeMtkMaliAccelerator::releaseAsAction(OSObject *owner,
                                                   void *a0,
                                                   void *,
                                                   void *,
                                                   void *) {
    auto *self = static_cast<NativeMtkMaliAccelerator *>(owner);
    const uint32_t asNr = *static_cast<uint32_t *>(a0);
    if (!self || asNr >= MTK_MALI_MAX_AS || !self->asBindings[asNr].active) {
        return kIOReturnSuccess;
    }
    if (self->subsysPowered && self->coresPowered) {
        (void)mtk_mali_mmu_disable_as(&self->hwOps, asNr);
    }
    memset(&self->asBindings[asNr], 0, sizeof(self->asBindings[asNr]));
    (void)mtk_mali_as_pool_free(&self->asPool, asNr);
    if (self->activeClients > 0u) {
        self->activeClients--;
    }
    native_mtk_mali_accel_stats[3] = self->activeClients;
    native_mtk_mali_accel_stats[4] = self->asPool.active_mask;
    if (self->activeClients == 0u) {
        self->powerDownHardwareLocked();
    }
    return kIOReturnSuccess;
}

void NativeMtkMaliAccelerator::releaseClientAs(uint32_t asNr) {
    if (!commandGate || asNr >= MTK_MALI_MAX_AS) {
        return;
    }
    (void)commandGate->runAction(&NativeMtkMaliAccelerator::releaseAsAction, &asNr);
}

IOReturn NativeMtkMaliAccelerator::flushAsAction(OSObject *owner,
                                                 void *a0,
                                                 void *,
                                                 void *,
                                                 void *) {
    auto *self = static_cast<NativeMtkMaliAccelerator *>(owner);
    auto *args = static_cast<FlushArgs *>(a0);
    if (!self || !args || args->asNr >= MTK_MALI_MAX_AS || !self->asBindings[args->asNr].active) {
        return kIOReturnNotReady;
    }
    if (args->ptPoolPa != 0u && args->ptUsedPages > 0u) {
        accelCacheCleanPhys(nullptr, args->ptPoolPa,
                            static_cast<uint64_t>(args->ptUsedPages) * MALI_PAGE_SIZE);
    }
    if (!self->subsysPowered || !self->coresPowered) {
        return kIOReturnSuccess;
    }
    const uint32_t cmd = args->flushMem ? MALI_AS_COMMAND_FLUSH_MEM : MALI_AS_COMMAND_FLUSH_PT;
    const int rc = mtk_mali_mmu_op_region(&self->hwOps, args->asNr, args->iova,
                                          args->sizeBytes, cmd);
    return (rc == MTK_MALI_OK) ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn NativeMtkMaliAccelerator::flushClientAs(uint32_t asNr,
                                                 uint64_t iova,
                                                 uint64_t sizeBytes,
                                                 uint64_t ptPoolPa,
                                                 uint32_t ptUsedPages,
                                                 bool flushMem) {
    if (!commandGate) {
        return kIOReturnNotReady;
    }
    FlushArgs args = { asNr, iova, sizeBytes, ptPoolPa, ptUsedPages, flushMem };
    return commandGate->runAction(&NativeMtkMaliAccelerator::flushAsAction, &args);
}

IOReturn NativeMtkMaliAccelerator::submitJobAction(OSObject *owner,
                                                   void *a0,
                                                   void *,
                                                   void *,
                                                   void *) {
    auto *self = static_cast<NativeMtkMaliAccelerator *>(owner);
    auto *args = static_cast<SubmitArgs *>(a0);
    if (!self || !args || !args->outJmRes || !args->outFence || self->stopping) {
        return kIOReturnNotReady;
    }
    if (args->asNr >= MTK_MALI_MAX_AS || !self->asBindings[args->asNr].active ||
        args->jsSlot > 2u) {
        return kIOReturnBadArgument;
    }
    if ((self->gpuInfo.js_present & (UINT32_C(1) << args->jsSlot)) == 0u) {
        return kIOReturnUnsupported;
    }

    const int pwrRc = self->ensureHardwarePoweredLocked();
    if (pwrRc != MTK_MALI_OK) {
        return kIOReturnIOError;
    }

    __atomic_add_fetch(&native_mtk_mali_accel_stats[8], 1u, __ATOMIC_RELAXED);
    native_mtk_mali_accel_stats[12] = args->jsSlot;

    const uint64_t affinity =
        (args->affinityMask != 0u) ? (args->affinityMask & self->gpuInfo.shader_present)
                                   : self->gpuInfo.shader_present;
    const uint64_t effAff = (affinity != 0u) ? affinity : self->gpuInfo.shader_present;

    const int rc = mtk_mali_jm_submit_chain(&self->hwOps,
                                            args->asNr,
                                            args->jsSlot,
                                            args->headIova,
                                            effAff,
                                            args->timeoutUs,
                                            args->flushL2,
                                            args->outJmRes);
    native_mtk_mali_accel_stats[13] = static_cast<uint32_t>(rc);
    if (args->outJmRes->gpu_cycles != 0u) {
        self->lastCycles = args->outJmRes->gpu_cycles;
    }

    if (rc == MTK_MALI_OK) {
        self->completedFence++;
        __atomic_add_fetch(&native_mtk_mali_accel_stats[9], 1u, __ATOMIC_RELAXED);
        native_mtk_mali_accel_stats[15] = static_cast<uint32_t>(self->completedFence);
        *args->outFence = self->completedFence;
        return kIOReturnSuccess;
    }

    // Hang or GPU/MMU fault: hard-stop stalled slot, soft-reset GPU, re-power cores,
    // and re-enable every active client's AS page table so future submissions stay healthy.
    __atomic_add_fetch(&native_mtk_mali_accel_stats[10], 1u, __ATOMIC_RELAXED);
    const int recRc = mtk_mali_gpu_recover_from_hang(&self->hwOps, &self->gpuInfo, args->jsSlot);
    if (recRc == MTK_MALI_OK) {
        (void)self->rebindAllActiveAsLocked();
        args->outJmRes->recovered = true;
        __atomic_add_fetch(&native_mtk_mali_accel_stats[11], 1u, __ATOMIC_RELAXED);
    }
    IOLog("NativeMtkMaliAccelerator: JS%u AS%u fault/hang rc=%d js_sta=0x%x job_raw=0x%x "
          "mmu_raw=0x%x as_flt=0x%x@0x%llx recovery=%d\n",
          args->jsSlot, args->asNr, rc,
          args->outJmRes->js_status, args->outJmRes->job_rawstat,
          args->outJmRes->mmu_rawstat, args->outJmRes->as_fault_status,
          static_cast<unsigned long long>(args->outJmRes->as_fault_address),
          recRc);
    *args->outFence = self->completedFence;
    return (rc == MTK_MALI_ERR_JOB_TIMEOUT) ? kIOReturnTimeout : kIOReturnIOError;
}

IOReturn NativeMtkMaliAccelerator::submitJob(uint32_t asNr,
                                             uint32_t jsSlot,
                                             uint64_t headIova,
                                             uint64_t affinityMask,
                                             uint32_t timeoutUs,
                                             bool flushL2,
                                             MtkMaliJmResult *outJmRes,
                                             uint64_t *outFence) {
    if (!commandGate || !outJmRes || !outFence) {
        return kIOReturnBadArgument;
    }
    SubmitArgs args = {
        asNr, jsSlot, headIova, affinityMask, timeoutUs, flushL2, outJmRes, outFence
    };
    return commandGate->runAction(&NativeMtkMaliAccelerator::submitJobAction, &args);
}

IOReturn NativeMtkMaliAccelerator::queryFenceAction(OSObject *owner,
                                                    void *a0,
                                                    void *,
                                                    void *,
                                                    void *) {
    auto *self = static_cast<NativeMtkMaliAccelerator *>(owner);
    auto *args = static_cast<FenceArgs *>(a0);
    if (!self || !args) {
        return kIOReturnBadArgument;
    }
    if (args->outFence) {
        *args->outFence = self->completedFence;
    }
    if (args->outCycles) {
        if (self->subsysPowered && self->coresPowered) {
            const uint64_t c = mtk_mali_read_cycle_count(&self->hwOps);
            if (c != 0u) {
                self->lastCycles = c;
            }
        }
        *args->outCycles = self->lastCycles;
    }
    return kIOReturnSuccess;
}

void NativeMtkMaliAccelerator::queryFenceState(uint64_t *outFence, uint64_t *outCycles) {
    if (!commandGate) {
        if (outFence) *outFence = 0u;
        if (outCycles) *outCycles = 0u;
        return;
    }
    FenceArgs args = { outFence, outCycles };
    (void)commandGate->runAction(&NativeMtkMaliAccelerator::queryFenceAction, &args);
}

IOReturn NativeMtkMaliAccelerator::shutdownAction(OSObject *owner, void *, void *, void *, void *) {
    auto *self = static_cast<NativeMtkMaliAccelerator *>(owner);
    if (self) {
        self->stopping = true;
        self->powerDownHardwareLocked();
    }
    return kIOReturnSuccess;
}

void NativeMtkMaliAccelerator::stop(IOService *provider) {
    if (commandGate) {
        (void)commandGate->runAction(&NativeMtkMaliAccelerator::shutdownAction);
    } else {
        stopping = true;
        powerDownHardwareLocked();
    }
    if (workLoop && commandGate) {
        workLoop->removeEventSource(commandGate);
    }
    OSSafeReleaseNULL(commandGate);
    OSSafeReleaseNULL(workLoop);
    unmapAllMmio();
    IOService::stop(provider);
}

void NativeMtkMaliAccelerator::free(void) {
    if (workLoop && commandGate) {
        workLoop->removeEventSource(commandGate);
    }
    OSSafeReleaseNULL(commandGate);
    OSSafeReleaseNULL(workLoop);
    powerDownHardwareLocked();
    unmapAllMmio();
    IOService::free();
}

// ============================================================================
// NativeMtkMaliUserClient Implementation
// ============================================================================

bool NativeMtkMaliUserClient::initWithTask(task_t task,
                                           void *securityToken,
                                           UInt32 type,
                                           OSDictionary *properties) {
    if (!IOUserClient::initWithTask(task, securityToken, type, properties)) {
        return false;
    }
    owningTask = task;
    openType = type;
    memset(&lpaeTable, 0, sizeof(lpaeTable));
    memset(&vaAlloc, 0, sizeof(vaAlloc));
    memset(bos, 0, sizeof(bos));
    nextHandle = 1u;
    nextMapToken = 1u;
    assignedAs = MTK_MALI_MAX_AS;
    asAcquired = false;
    closed = false;
    ptDirty = false;
    return true;
}

bool NativeMtkMaliUserClient::start(IOService *provider) {
    if (!IOUserClient::start(provider)) {
        return false;
    }
    accelerator = OSDynamicCast(NativeMtkMaliAccelerator, provider);
    if (!accelerator) {
        return false;
    }
    clientLock = IOLockAlloc();
    if (!clientLock) {
        return false;
    }

    MtkMaliGpuInfo info = {};
    accelerator->copyGpuInfo(&info, nullptr);

    const IOOptionBits ptOpts = static_cast<IOOptionBits>(kIODirectionOutIn) |
                                static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    const uint64_t ptBytes = static_cast<uint64_t>(kClientPtPages) * MALI_PAGE_SIZE;
    ptPoolMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, ptOpts, static_cast<mach_vm_size_t>(ptBytes),
        static_cast<mach_vm_address_t>(kMaliPhysMask40));
    if (!ptPoolMem) {
        teardownClient();
        return false;
    }
    ptPoolVa = static_cast<uint64_t *>(ptPoolMem->getBytesNoCopy());
    IOByteCount segLen = 0u;
    const IOPhysicalAddress segPa = ptPoolMem->getPhysicalSegment(0u, &segLen);
    if (!ptPoolVa || segPa == 0u || segLen < ptBytes ||
        (static_cast<uint64_t>(segPa) & MALI_PAGE_MASK) != 0u) {
        teardownClient();
        return false;
    }
    ptPoolPa = static_cast<uint64_t>(segPa);

    if (!mtk_mali_lpae_init(&lpaeTable, ptPoolVa, ptPoolPa, kClientPtPages,
                            info.va_bits, info.pa_bits) ||
        !mtk_mali_va_init(&vaAlloc, MTK_MALI_CLIENT_VA_BASE, MTK_MALI_CLIENT_VA_SIZE)) {
        teardownClient();
        return false;
    }

    if (accelerator->acquireClientAs(ptPoolPa, kClientPtPages,
                                     info.va_bits, info.pa_bits,
                                     &assignedAs) != kIOReturnSuccess) {
        teardownClient();
        return false;
    }
    asAcquired = true;
    return true;
}

NativeMtkMaliUserClient::BoEntry *NativeMtkMaliUserClient::findBoLocked(uint64_t handle) {
    if (handle == 0u) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < MTK_MALI_MAX_BOS_PER_CLIENT; ++i) {
        if (bos[i].inUse && bos[i].handle == handle) {
            return &bos[i];
        }
    }
    return nullptr;
}

NativeMtkMaliUserClient::BoEntry *NativeMtkMaliUserClient::findFreeBoLocked() {
    for (uint32_t i = 0u; i < MTK_MALI_MAX_BOS_PER_CLIENT; ++i) {
        if (!bos[i].inUse) {
            return &bos[i];
        }
    }
    return nullptr;
}

void NativeMtkMaliUserClient::releaseBoLocked(BoEntry *bo, bool flushGpuTlb) {
    if (!bo || !bo->inUse) {
        return;
    }
    if (bo->gpuIova != 0u && bo->pageCount > 0u) {
        (void)mtk_mali_lpae_unmap_pages(&lpaeTable, bo->gpuIova, bo->pageCount);
        (void)mtk_mali_va_free(&vaAlloc, bo->gpuIova, bo->sizeBytes);
        ptDirty = true;
        if (flushGpuTlb && accelerator && asAcquired) {
            (void)accelerator->flushClientAs(assignedAs, bo->gpuIova, bo->sizeBytes,
                                             ptPoolPa, lpaeTable.used_pages, true);
            ptDirty = false;
        }
    }
    if (bo->desc) {
        if (bo->prepared) {
            bo->desc->complete();
            bo->prepared = false;
        }
        bo->desc->release();
        bo->desc = nullptr;
    }
    if (bo->physPages) {
        IODeleteData(bo->physPages, uint64_t, bo->pageCount);
        bo->physPages = nullptr;
    }
    memset(bo, 0, sizeof(*bo));
}

void NativeMtkMaliUserClient::teardownClient() {
    if (clientLock) {
        IOLockLock(clientLock);
        closed = true;
        for (uint32_t i = 0u; i < MTK_MALI_MAX_BOS_PER_CLIENT; ++i) {
            if (bos[i].inUse) {
                releaseBoLocked(&bos[i], false);
            }
        }
        if (asAcquired && accelerator) {
            accelerator->releaseClientAs(assignedAs);
            asAcquired = false;
            assignedAs = MTK_MALI_MAX_AS;
        }
        IOLockUnlock(clientLock);
    } else if (asAcquired && accelerator) {
        accelerator->releaseClientAs(assignedAs);
        asAcquired = false;
        assignedAs = MTK_MALI_MAX_AS;
    }
    ptPoolVa = nullptr;
    ptPoolPa = 0u;
    OSSafeReleaseNULL(ptPoolMem);
    accelerator = nullptr;
}

IOReturn NativeMtkMaliUserClient::clientClose(void) {
    teardownClient();
    terminate();
    return kIOReturnSuccess;
}

IOReturn NativeMtkMaliUserClient::clientDied(void) {
    return clientClose();
}

void NativeMtkMaliUserClient::stop(IOService *provider) {
    teardownClient();
    IOUserClient::stop(provider);
}

void NativeMtkMaliUserClient::free(void) {
    teardownClient();
    if (clientLock) {
        IOLockFree(clientLock);
        clientLock = nullptr;
    }
    IOUserClient::free();
}

IOReturn NativeMtkMaliUserClient::clientMemoryForType(UInt32 type,
                                                      IOOptionBits *options,
                                                      IOMemoryDescriptor **memory) {
    if (!options || !memory || type == 0u || !clientLock) {
        return kIOReturnBadArgument;
    }
    *memory = nullptr;
    IOLockLock(clientLock);
    if (closed) {
        IOLockUnlock(clientLock);
        return kIOReturnNotReady;
    }
    for (uint32_t i = 0u; i < MTK_MALI_MAX_BOS_PER_CLIENT; ++i) {
        if (bos[i].inUse && !bos[i].isImported && bos[i].mapToken == type && bos[i].desc) {
            *options = bos[i].isWriteCombine ? static_cast<IOOptionBits>(kIOMapWriteCombineCache) : 0u;
            bos[i].desc->retain();
            *memory = bos[i].desc;
            IOLockUnlock(clientLock);
            return kIOReturnSuccess;
        }
    }
    IOLockUnlock(clientLock);
    return kIOReturnBadArgument;
}

IOReturn NativeMtkMaliUserClient::handleGetInfo(IOExternalMethodArguments *args) {
    if (!args->structureOutput || args->structureOutputSize < sizeof(MtkMaliGetInfoReply)) {
        return kIOReturnBadArgument;
    }
    MtkMaliGpuInfo info = {};
    uint32_t freqHz = 0u;
    accelerator->copyGpuInfo(&info, &freqHz);

    MtkMaliGetInfoReply reply = {};
    reply.abi_version = MTK_MALI_ABI_VERSION;
    reply.gpu_id = info.gpu_id;
    reply.product_id = info.product_id;
    reply.major = info.major;
    reply.minor = info.minor;
    reply.status = info.status;
    reply.as_count = static_cast<uint8_t>(mtk_mali_popcount32(info.as_present));
    reply.js_count = static_cast<uint8_t>(mtk_mali_popcount32(info.js_present));
    reply.assigned_as = static_cast<uint8_t>(assignedAs);
    reply.va_bits = info.va_bits;
    reply.pa_bits = info.pa_bits;
    reply.max_opp_mhz = MTK_MALI_MAX_OPP_MHZ;
    reply.cur_opp_mhz = freqHz / 1000000u;
    reply.as_present = info.as_present;
    reply.js_present = info.js_present;
    reply.mmu_features = info.mmu_features;
    reply.shader_present = info.shader_present;
    reply.l2_present = info.l2_present;
    reply.tiler_present = info.tiler_present;
    reply.va_start = MTK_MALI_CLIENT_VA_BASE;
    reply.va_size = MTK_MALI_CLIENT_VA_SIZE;
    reply.max_bo_bytes = MTK_MALI_MAX_BO_BYTES;

    memcpy(args->structureOutput, &reply, sizeof(reply));
    args->structureOutputSize = sizeof(reply);
    return kIOReturnSuccess;
}

IOReturn NativeMtkMaliUserClient::handleAllocBo(const MtkMaliBoOpRequest *req,
                                                MtkMaliBoOpReply *reply) {
    if (!req || !reply || req->size_bytes == 0u ||
        (req->size_bytes & MALI_PAGE_MASK) != 0u || req->size_bytes > MTK_MALI_MAX_BO_BYTES) {
        return kIOReturnBadArgument;
    }
    const uint32_t validFlags = MTK_MALI_BO_FLAG_CONTIGUOUS | MTK_MALI_BO_FLAG_WRITE_COMBINE |
                                MTK_MALI_BO_FLAG_EXEC | MTK_MALI_BO_FLAG_READONLY;
    if ((req->flags & (~validFlags)) != 0u) {
        return kIOReturnBadArgument;
    }

    const uint32_t pageCount = static_cast<uint32_t>(req->size_bytes >> MALI_PAGE_SHIFT);
    const bool contiguous = (req->flags & MTK_MALI_BO_FLAG_CONTIGUOUS) != 0u;
    const bool writeCombine = (req->flags & MTK_MALI_BO_FLAG_WRITE_COMBINE) != 0u;

    MtkMaliGpuInfo info = {};
    accelerator->copyGpuInfo(&info, nullptr);

    // Allocate & wire DMA memory outside clientLock and workLoop.
    IOBufferMemoryDescriptor *buf = nullptr;
    if (contiguous) {
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
        if (writeCombine) {
            opts |= static_cast<IOOptionBits>(kIOMapWriteCombineCache);
        }
        buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            nullptr, opts, static_cast<mach_vm_size_t>(req->size_bytes),
            static_cast<mach_vm_address_t>(kMaliPhysMask40));
    } else {
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                            static_cast<IOOptionBits>(kIOMemoryPageable);
        if (writeCombine) {
            opts |= static_cast<IOOptionBits>(kIOMapWriteCombineCache);
        }
        buf = IOBufferMemoryDescriptor::inTaskWithOptions(
            nullptr, opts, static_cast<vm_size_t>(req->size_bytes),
            static_cast<vm_size_t>(MALI_PAGE_SIZE));
    }
    if (!buf) {
        return kIOReturnNoMemory;
    }
    if (buf->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        buf->release();
        return kIOReturnNoMemory;
    }

    uint64_t *pages = IONewData(uint64_t, pageCount);
    if (!pages) {
        buf->complete();
        buf->release();
        return kIOReturnNoMemory;
    }
    if (!extractPhysPages(buf, req->size_bytes, info.pa_bits, pages, pageCount)) {
        IODeleteData(pages, uint64_t, pageCount);
        buf->complete();
        buf->release();
        return kIOReturnUnsupported;
    }

    // Clean CPU zero-fill so non-coherent Mali-G57 observes zeros immediately.
    if (!writeCombine) {
        (void)maintainPageList(pages, 0u, pageCount, false);
    }

    uint32_t mapFlags = MALI_MAP_READ;
    if ((req->flags & MTK_MALI_BO_FLAG_READONLY) == 0u) {
        mapFlags |= MALI_MAP_WRITE;
    }
    if ((req->flags & MTK_MALI_BO_FLAG_EXEC) == 0u) {
        mapFlags |= MALI_MAP_NOEXEC;
    }

    IOLockLock(clientLock);
    if (closed || !asAcquired) {
        IOLockUnlock(clientLock);
        IODeleteData(pages, uint64_t, pageCount);
        buf->complete();
        buf->release();
        return kIOReturnNotReady;
    }
    BoEntry *slot = findFreeBoLocked();
    uint64_t iova = 0u;
    if (!slot || !mtk_mali_va_alloc(&vaAlloc, req->size_bytes, req->align_bytes, &iova)) {
        IOLockUnlock(clientLock);
        IODeleteData(pages, uint64_t, pageCount);
        buf->complete();
        buf->release();
        return kIOReturnNoResources;
    }
    if (!mtk_mali_lpae_map_pages(&lpaeTable, iova, pages, pageCount, mapFlags)) {
        (void)mtk_mali_va_free(&vaAlloc, iova, req->size_bytes);
        IOLockUnlock(clientLock);
        IODeleteData(pages, uint64_t, pageCount);
        buf->complete();
        buf->release();
        return kIOReturnNoMemory;
    }

    uint32_t token = nextMapToken++;
    if (token == 0u) {
        token = nextMapToken++;
    }
    slot->inUse = true;
    slot->isImported = false;
    slot->isWriteCombine = writeCombine;
    slot->prepared = true;
    slot->handle = nextHandle++;
    slot->mapToken = token;
    slot->iosurfaceId = 0u;
    slot->flags = req->flags;
    slot->pageCount = pageCount;
    slot->gpuIova = iova;
    slot->sizeBytes = req->size_bytes;
    slot->desc = buf;
    slot->physPages = pages;
    ptDirty = true;

    const IOReturn flushRc = accelerator->flushClientAs(assignedAs, iova, req->size_bytes,
                                                        ptPoolPa, lpaeTable.used_pages, false);
    if (flushRc == kIOReturnSuccess) {
        ptDirty = false;
    }

    reply->handle = slot->handle;
    reply->gpu_iova = slot->gpuIova;
    reply->size_bytes = slot->sizeBytes;
    reply->map_token = slot->mapToken;
    reply->page_count = slot->pageCount;
    IOLockUnlock(clientLock);

    __atomic_add_fetch(&native_mtk_mali_accel_stats[5], 1u, __ATOMIC_RELAXED);
    return kIOReturnSuccess;
}

IOReturn NativeMtkMaliUserClient::handleFreeBo(const MtkMaliBoOpRequest *req,
                                               MtkMaliBoOpReply *reply) {
    if (!req || !reply || req->handle == 0u) {
        return kIOReturnBadArgument;
    }
    IOLockLock(clientLock);
    if (closed) {
        IOLockUnlock(clientLock);
        return kIOReturnNotReady;
    }
    BoEntry *bo = findBoLocked(req->handle);
    if (!bo) {
        IOLockUnlock(clientLock);
        return kIOReturnNotFound;
    }
    reply->handle = bo->handle;
    reply->gpu_iova = bo->gpuIova;
    reply->size_bytes = bo->sizeBytes;
    reply->map_token = 0u;
    reply->page_count = bo->pageCount;
    releaseBoLocked(bo, true);
    IOLockUnlock(clientLock);

    __atomic_add_fetch(&native_mtk_mali_accel_stats[6], 1u, __ATOMIC_RELAXED);
    return kIOReturnSuccess;
}

IOReturn NativeMtkMaliUserClient::handleBoOp(IOExternalMethodArguments *args) {
    if (!args->structureInput || args->structureInputSize != sizeof(MtkMaliBoOpRequest) ||
        !args->structureOutput || args->structureOutputSize < sizeof(MtkMaliBoOpReply)) {
        return kIOReturnBadArgument;
    }
    MtkMaliBoOpRequest req = {};
    MtkMaliBoOpReply reply = {};
    memcpy(&req, args->structureInput, sizeof(req));

    IOReturn rc = kIOReturnUnsupported;
    if (req.op == MTK_MALI_BO_OP_ALLOC) {
        rc = handleAllocBo(&req, &reply);
    } else if (req.op == MTK_MALI_BO_OP_FREE) {
        rc = handleFreeBo(&req, &reply);
    } else {
        return kIOReturnBadArgument;
    }
    if (rc == kIOReturnSuccess) {
        memcpy(args->structureOutput, &reply, sizeof(reply));
        args->structureOutputSize = sizeof(reply);
    }
    return rc;
}

IOReturn NativeMtkMaliUserClient::importMemoryDescriptor(IOMemoryDescriptor *desc,
                                                         bool alreadyPrepared,
                                                         uint32_t iosurfaceId,
                                                         uint32_t flags,
                                                         uint64_t alignBytes,
                                                         MtkMaliImportIOSurfaceReply *reply) {
    if (!desc || !reply) {
        return kIOReturnBadArgument;
    }
    const uint64_t sizeBytes = static_cast<uint64_t>(desc->getLength());
    if (sizeBytes == 0u || (sizeBytes & MALI_PAGE_MASK) != 0u ||
        sizeBytes > MTK_MALI_MAX_BO_BYTES) {
        return kIOReturnBadArgument;
    }

    const uint32_t pageCount = static_cast<uint32_t>(sizeBytes >> MALI_PAGE_SHIFT);
    MtkMaliGpuInfo info = {};
    accelerator->copyGpuInfo(&info, nullptr);

    bool wePrepared = false;
    if (!alreadyPrepared) {
        if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
            return kIOReturnNotPermitted;
        }
        wePrepared = true;
    }

    uint64_t *pages = IONewData(uint64_t, pageCount);
    if (!pages) {
        if (wePrepared) {
            desc->complete();
        }
        return kIOReturnNoMemory;
    }
    if (!extractPhysPages(desc, sizeBytes, info.pa_bits, pages, pageCount)) {
        IODeleteData(pages, uint64_t, pageCount);
        if (wePrepared) {
            desc->complete();
        }
        return kIOReturnUnsupported;
    }

    // Publish owner CPU writes to RAM before non-coherent Mali-G57 accesses the IOSurface.
    if ((flags & MTK_MALI_IMPORT_FLAG_NO_CLEAN) == 0u) {
        (void)maintainPageList(pages, 0u, pageCount, false);
    }

    uint32_t mapFlags = MALI_MAP_READ | MALI_MAP_NOEXEC;
    if ((flags & MTK_MALI_IMPORT_FLAG_READONLY) == 0u) {
        mapFlags |= MALI_MAP_WRITE;
    }
    if ((flags & MTK_MALI_IMPORT_FLAG_COHERENT) != 0u) {
        mapFlags |= MALI_MAP_CACHED;
    }

    IOLockLock(clientLock);
    if (closed || !asAcquired) {
        IOLockUnlock(clientLock);
        IODeleteData(pages, uint64_t, pageCount);
        if (wePrepared) {
            desc->complete();
        }
        return kIOReturnNotReady;
    }
    BoEntry *slot = findFreeBoLocked();
    uint64_t iova = 0u;
    if (!slot || !mtk_mali_va_alloc(&vaAlloc, sizeBytes, alignBytes, &iova)) {
        IOLockUnlock(clientLock);
        IODeleteData(pages, uint64_t, pageCount);
        if (wePrepared) {
            desc->complete();
        }
        return kIOReturnNoResources;
    }
    if (!mtk_mali_lpae_map_pages(&lpaeTable, iova, pages, pageCount, mapFlags)) {
        (void)mtk_mali_va_free(&vaAlloc, iova, sizeBytes);
        IOLockUnlock(clientLock);
        IODeleteData(pages, uint64_t, pageCount);
        if (wePrepared) {
            desc->complete();
        }
        return kIOReturnNoMemory;
    }

    desc->retain();
    slot->inUse = true;
    slot->isImported = true;
    slot->isWriteCombine = false;
    // Only mark prepared if WE called desc->prepare() so releaseBoLocked()
    // never completes a caller-owned IOMemoryDescriptor::prepare().
    slot->prepared = wePrepared;
    slot->handle = nextHandle++;
    slot->mapToken = 0u;  // Imported IOSurfaces are not re-mapped via clientMemoryForType
    slot->iosurfaceId = iosurfaceId;
    slot->flags = flags;
    slot->pageCount = pageCount;
    slot->gpuIova = iova;
    slot->sizeBytes = sizeBytes;
    slot->desc = desc;
    slot->physPages = pages;
    ptDirty = true;

    const IOReturn flushRc = accelerator->flushClientAs(assignedAs, iova, sizeBytes,
                                                        ptPoolPa, lpaeTable.used_pages, false);
    if (flushRc == kIOReturnSuccess) {
        ptDirty = false;
    }

    reply->handle = slot->handle;
    reply->gpu_iova = slot->gpuIova;
    reply->size_bytes = slot->sizeBytes;
    reply->iosurface_id = slot->iosurfaceId;
    reply->page_count = slot->pageCount;
    IOLockUnlock(clientLock);

    __atomic_add_fetch(&native_mtk_mali_accel_stats[7], 1u, __ATOMIC_RELAXED);
    return kIOReturnSuccess;
}

IOReturn NativeMtkMaliUserClient::handleImportIOSurface(IOExternalMethodArguments *args) {
    if (!args->structureInput || args->structureInputSize != sizeof(MtkMaliImportIOSurfaceRequest) ||
        !args->structureOutput || args->structureOutputSize < sizeof(MtkMaliImportIOSurfaceReply)) {
        return kIOReturnBadArgument;
    }
    MtkMaliImportIOSurfaceRequest req = {};
    MtkMaliImportIOSurfaceReply reply = {};
    memcpy(&req, args->structureInput, sizeof(req));

    const uint32_t validFlags = MTK_MALI_IMPORT_FLAG_READONLY | MTK_MALI_IMPORT_FLAG_NO_CLEAN |
                                MTK_MALI_IMPORT_FLAG_COHERENT;
    if (!owningTask || req.user_va == 0u || (req.user_va & MALI_PAGE_MASK) != 0u ||
        req.size_bytes == 0u || (req.size_bytes & MALI_PAGE_MASK) != 0u ||
        req.size_bytes > MTK_MALI_MAX_BO_BYTES ||
        req.size_bytes > (~UINT64_C(0) - req.user_va) ||
        (req.flags & (~validFlags)) != 0u) {
        return kIOReturnBadArgument;
    }

    // Pin the calling task's IOSurface pages via kIOMemoryPersistent (UniXNU 21H461
    // proven pattern so VM objects stay alive safely if userspace unmaps early).
    const IODirection dir =
        (req.flags & MTK_MALI_IMPORT_FLAG_READONLY) ? kIODirectionOut : kIODirectionInOut;
    const IOOptionBits baseOpts =
        static_cast<IOOptionBits>(dir) | static_cast<IOOptionBits>(kIOMemoryMapperNone);
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withAddressRange(
        static_cast<mach_vm_address_t>(req.user_va),
        static_cast<mach_vm_size_t>(req.size_bytes),
        baseOpts | static_cast<IOOptionBits>(kIOMemoryPersistent),
        owningTask);
    if (!desc) {
        desc = IOMemoryDescriptor::withAddressRange(
            static_cast<mach_vm_address_t>(req.user_va),
            static_cast<mach_vm_size_t>(req.size_bytes),
            baseOpts,
            owningTask);
    }
    if (!desc) {
        return kIOReturnNoMemory;
    }

    const IOReturn rc = importMemoryDescriptor(desc, false, req.iosurface_id, req.flags,
                                               req.align_bytes, &reply);
    desc->release();
    if (rc == kIOReturnSuccess) {
        memcpy(args->structureOutput, &reply, sizeof(reply));
        args->structureOutputSize = sizeof(reply);
    }
    return rc;
}

IOReturn NativeMtkMaliUserClient::handleSubmitJob(IOExternalMethodArguments *args) {
    if (!args->structureInput || args->structureInputSize != sizeof(MtkMaliSubmitJobRequest) ||
        !args->structureOutput || args->structureOutputSize < sizeof(MtkMaliSubmitJobReply)) {
        return kIOReturnBadArgument;
    }
    MtkMaliSubmitJobRequest req = {};
    MtkMaliSubmitJobReply reply = {};
    memcpy(&req, args->structureInput, sizeof(req));

    const uint32_t validFlags = MTK_MALI_SUBMIT_FLAG_FLUSH_L2 | MTK_MALI_SUBMIT_FLAG_CLEAN_BO |
                                MTK_MALI_SUBMIT_FLAG_INVAL_BO;
    if (req.js_slot > 2u || req.head_iova == 0u ||
        (req.head_iova & (MALI_V9_JOB_ALIGN - 1u)) != 0u ||
        (req.flags & (~validFlags)) != 0u || req.reserved != 0u) {
        return kIOReturnBadArgument;
    }

    IOLockLock(clientLock);
    if (closed || !asAcquired) {
        IOLockUnlock(clientLock);
        return kIOReturnNotReady;
    }

    // Ensure the submitted Valhall v9 descriptor head lies inside a live client GPU mapping.
    if (!mtk_mali_va_contains(&vaAlloc, req.head_iova, sizeof(MtkMaliV9WriteValueJob))) {
        IOLockUnlock(clientLock);
        return kIOReturnBadArgument;
    }

    if ((req.flags & MTK_MALI_SUBMIT_FLAG_CLEAN_BO) != 0u) {
        if (req.bo_handle != 0u) {
            BoEntry *bo = findBoLocked(req.bo_handle);
            if (!bo) {
                IOLockUnlock(clientLock);
                return kIOReturnNotFound;
            }
            if (!bo->isWriteCombine) {
                (void)maintainPageList(bo->physPages, 0u, bo->pageCount, false);
            }
        } else {
            for (uint32_t i = 0u; i < MTK_MALI_MAX_BOS_PER_CLIENT; ++i) {
                if (bos[i].inUse && !bos[i].isWriteCombine) {
                    (void)maintainPageList(bos[i].physPages, 0u, bos[i].pageCount, false);
                }
            }
        }
    }

    if (ptDirty) {
        (void)accelerator->flushClientAs(assignedAs, 0u, ~UINT64_C(0),
                                         ptPoolPa, lpaeTable.used_pages, false);
        ptDirty = false;
    }

    MtkMaliJmResult jmRes = {};
    uint64_t fence = 0u;
    const IOReturn rc = accelerator->submitJob(
        assignedAs, req.js_slot, req.head_iova, req.affinity_mask, req.timeout_us,
        (req.flags & MTK_MALI_SUBMIT_FLAG_FLUSH_L2) != 0u, &jmRes, &fence);

    if ((req.flags & MTK_MALI_SUBMIT_FLAG_INVAL_BO) != 0u) {
        if (req.bo_handle != 0u) {
            BoEntry *bo = findBoLocked(req.bo_handle);
            if (bo && !bo->isWriteCombine) {
                (void)maintainPageList(bo->physPages, 0u, bo->pageCount, true);
            }
        } else {
            for (uint32_t i = 0u; i < MTK_MALI_MAX_BOS_PER_CLIENT; ++i) {
                if (bos[i].inUse && !bos[i].isWriteCombine) {
                    (void)maintainPageList(bos[i].physPages, 0u, bos[i].pageCount, true);
                }
            }
        }
    }
    IOLockUnlock(clientLock);

    reply.fence = fence;
    reply.gpu_cycles = jmRes.gpu_cycles;
    reply.elapsed_us = jmRes.elapsed_us;
    reply.js_status = jmRes.js_status;
    reply.job_rawstat = jmRes.job_rawstat;
    reply.mmu_rawstat = jmRes.mmu_rawstat;
    reply.recovered = jmRes.recovered ? 1u : 0u;
    memcpy(args->structureOutput, &reply, sizeof(reply));
    args->structureOutputSize = sizeof(reply);
    return rc;
}

IOReturn NativeMtkMaliUserClient::handleSync(IOExternalMethodArguments *args) {
    if (!args->structureInput || args->structureInputSize != sizeof(MtkMaliSyncRequest) ||
        !args->structureOutput || args->structureOutputSize < sizeof(MtkMaliSyncReply)) {
        return kIOReturnBadArgument;
    }
    MtkMaliSyncRequest req = {};
    MtkMaliSyncReply reply = {};
    memcpy(&req, args->structureInput, sizeof(req));
    if (req.flags != 0u ||
        req.op < MTK_MALI_SYNC_WAIT_FENCE || req.op > MTK_MALI_SYNC_WAIT_AND_BO_TO_CPU) {
        return kIOReturnBadArgument;
    }

    __atomic_add_fetch(&native_mtk_mali_accel_stats[14], 1u, __ATOMIC_RELAXED);

    uint64_t completedFence = 0u;
    uint64_t cycles = 0u;
    accelerator->queryFenceState(&completedFence, &cycles);
    reply.completed_fence = completedFence;
    reply.gpu_cycles = cycles;

    if (req.op == MTK_MALI_SYNC_WAIT_FENCE || req.op == MTK_MALI_SYNC_WAIT_AND_BO_TO_CPU) {
        if (req.fence > completedFence) {
            memcpy(args->structureOutput, &reply, sizeof(reply));
            args->structureOutputSize = sizeof(reply);
            return kIOReturnTimeout;
        }
        if (req.op == MTK_MALI_SYNC_WAIT_FENCE) {
            memcpy(args->structureOutput, &reply, sizeof(reply));
            args->structureOutputSize = sizeof(reply);
            return kIOReturnSuccess;
        }
    }

    if (req.bo_handle == 0u || (req.offset_bytes & MALI_PAGE_MASK) != 0u ||
        (req.size_bytes & MALI_PAGE_MASK) != 0u) {
        return kIOReturnBadArgument;
    }

    IOLockLock(clientLock);
    if (closed) {
        IOLockUnlock(clientLock);
        return kIOReturnNotReady;
    }
    BoEntry *bo = findBoLocked(req.bo_handle);
    if (!bo) {
        IOLockUnlock(clientLock);
        return kIOReturnNotFound;
    }
    if (req.offset_bytes >= bo->sizeBytes) {
        IOLockUnlock(clientLock);
        return kIOReturnBadArgument;
    }
    const uint64_t maxLen = bo->sizeBytes - req.offset_bytes;
    const uint64_t syncLen = (req.size_bytes == 0u) ? maxLen : req.size_bytes;
    if (syncLen == 0u || syncLen > maxLen) {
        IOLockUnlock(clientLock);
        return kIOReturnBadArgument;
    }
    const uint32_t startPage = static_cast<uint32_t>(req.offset_bytes >> MALI_PAGE_SHIFT);
    const uint32_t countPages = static_cast<uint32_t>(syncLen >> MALI_PAGE_SHIFT);
    const bool toCpu =
        (req.op == MTK_MALI_SYNC_BO_TO_CPU || req.op == MTK_MALI_SYNC_WAIT_AND_BO_TO_CPU);
    reply.synced_bytes = maintainPageList(bo->physPages, startPage, countPages, toCpu);
    IOLockUnlock(clientLock);

    memcpy(args->structureOutput, &reply, sizeof(reply));
    args->structureOutputSize = sizeof(reply);
    return kIOReturnSuccess;
}

IOReturn NativeMtkMaliUserClient::externalMethod(uint32_t selector,
                                                 IOExternalMethodArguments *arguments,
                                                 IOExternalMethodDispatch *,
                                                 OSObject *,
                                                 void *) {
    if (!arguments || !accelerator || !clientLock || closed) {
        return kIOReturnNotReady;
    }
    arguments->scalarOutputCount = 0u;
    switch (selector) {
        case MTK_MALI_SEL_GET_INFO:
            return handleGetInfo(arguments);
        case MTK_MALI_SEL_BO_OP:
            return handleBoOp(arguments);
        case MTK_MALI_SEL_IMPORT_IOSURFACE:
            return handleImportIOSurface(arguments);
        case MTK_MALI_SEL_SUBMIT_JOB:
            return handleSubmitJob(arguments);
        case MTK_MALI_SEL_SYNC:
            return handleSync(arguments);
        default:
            return kIOReturnUnsupported;
    }
}

// ============================================================================
// Deferred MetaClass Registration against Prelinked com.apple.iokit.IOGPUFamily
// __DATA,__mod_init_func is stripped and __GLOBAL__sub_I_NativeMtkMaliAccel.cpp
// is globalized by scripts/build-native-mtk-mali.py; NativeMtkMaliInit.cpp
// invokes it strictly AFTER loading com.apple.iokit.IOGPUFamily and verifying
// sizeof(IOAcceleratorES) == 136 when mtk-mali-accel=1 is enabled.
// ============================================================================

static const OSMetaClass *gOriginalIOAcceleratorESClass = nullptr;

extern "C" void native_mtk_mali_accel_set_super_metaclass(const OSMetaClass *mc) {
    gOriginalIOAcceleratorESClass = mc;
}

extern "C" IOService *native_mtk_mali_accel_allocate(void) {
    return OSDynamicCast(IOService, OSMetaClass::allocClassWithName("NativeMtkMaliAccelerator"));
}

NativeMtkMaliAccelerator::MetaClass NativeMtkMaliAccelerator::gMetaClass;
const OSMetaClass *const NativeMtkMaliAccelerator::metaClass =
    &NativeMtkMaliAccelerator::gMetaClass;
NativeMtkMaliAccelerator::NativeMtkMaliAccelerator(const OSMetaClass *meta)
    : IOAcceleratorES(meta) {}
NativeMtkMaliAccelerator::~NativeMtkMaliAccelerator() {}
const OSMetaClass *NativeMtkMaliAccelerator::getMetaClass() const {
    return &gMetaClass;
}
NativeMtkMaliAccelerator::MetaClass::MetaClass()
    : OSMetaClass("NativeMtkMaliAccelerator", gOriginalIOAcceleratorESClass,
                  sizeof(NativeMtkMaliAccelerator)) {}
OSDefineDefaultStructors(NativeMtkMaliAccelerator, IOAcceleratorES)
