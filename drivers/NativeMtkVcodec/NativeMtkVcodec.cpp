// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// NativeMtkVcodec — Coolpad CPDAY11 (MediaTek MT6789) Video Codec & MDP Driver:
//   - Direct-MMIO VDEC (0x16020000: H.264/HEVC/VP8/VP9, zero VCU firmware)
//   - Direct-MMIO VENC (0x17020000: H.264/HEVC) & JPGENC (0x17030000)
//   - MDPSYS (0x1F000000: RDMA0 -> RSZ0 -> WROT0 hardware CSC & scaler)
//   - NativeMtkVcodecService : public IOService (slot-21 init(OSDictionary*))
//   - NativeMtkVcodecUserClient : public IOUserClient (selectors 0..5, coherent DMA arena)
//
// Zero __DATA,__mod_init_func after objcopy strip; zero FP/NEON instructions;
// strict QEMU dead-bus guard; powers down VDEC & VENC immediately at idle.

#include "MtkVcodecAbi.h"
#include "MtkVcodecHw.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
// stage: 0 not started, 1 disabled, 2 QEMU/no MT6789 MMIO, 3 online (idle powered down)
volatile uint32_t native_mtk_vcodec_stage = 0u;
// stats[0]=stage, [1]=selftest_mask, [2]=vdec_jobs, [3]=venc_jobs,
//      [4]=mdp_jobs, [5]=mm21_detiles, [6]=vdec_powered, [7]=venc_powered
volatile int32_t  native_mtk_vcodec_stats[8] = {0, 0, 0, 0, 0, 0, 0, 0};

bool     mtk_vcodec_available(void);
uint32_t mtk_vcodec_selftest_mask(void);
void     mtk_vcodec_mm21_to_nv12(const uint8_t *src_y, const uint8_t *src_uv,
                                 uint32_t src_aligned_w, uint32_t src_aligned_h,
                                 uint8_t *dst_y, uint32_t dst_y_stride,
                                 uint8_t *dst_uv, uint32_t dst_uv_stride,
                                 uint32_t copy_w, uint32_t copy_h);
}

class NativeMtkVcodecService;

namespace {

struct VcodecMmioCtx {
    volatile uint8_t *base[MTK_VCODEC_REG_COUNT];
};

static const uint64_t kRegionPhys[MTK_VCODEC_REG_COUNT] = {
    MTK_VCODEC_TOPCKGEN_PHYS,
    MTK_VCODEC_INFRA_AO_PHYS,
    MTK_VCODEC_SPM_PHYS,
    MTK_VCODEC_VDEC_SOC_GCON_PHYS,
    MTK_VCODEC_VDEC_CORE_PHYS,
    MTK_VCODEC_LARB4_PHYS,
    MTK_VCODEC_VDECSYS_PHYS,
    MTK_VCODEC_VENCSYS_PHYS,
    MTK_VCODEC_LARB7_PHYS,
    MTK_VCODEC_VENC_CORE_PHYS,
    MTK_VCODEC_JPGENC_PHYS,
    MTK_VCODEC_MDPSYS_PHYS,
    MTK_VCODEC_MDP_MUTEX_PHYS,
    MTK_VCODEC_LARB2_PHYS,
    MTK_VCODEC_MDP_RDMA0_PHYS,
    MTK_VCODEC_MDP_RSZ0_PHYS,
    MTK_VCODEC_MDP_WROT0_PHYS,
};

static const uint64_t kRegionSize[MTK_VCODEC_REG_COUNT] = {
    MTK_VCODEC_TOPCKGEN_SIZE,
    MTK_VCODEC_INFRA_AO_SIZE,
    MTK_VCODEC_SPM_SIZE,
    MTK_VCODEC_VDEC_SOC_GCON_SIZE,
    MTK_VCODEC_VDEC_CORE_SIZE,
    MTK_VCODEC_LARB4_SIZE,
    MTK_VCODEC_VDECSYS_SIZE,
    MTK_VCODEC_VENCSYS_SIZE,
    MTK_VCODEC_LARB7_SIZE,
    MTK_VCODEC_VENC_CORE_SIZE,
    MTK_VCODEC_JPGENC_SIZE,
    MTK_VCODEC_MDPSYS_SIZE,
    MTK_VCODEC_MDP_MUTEX_SIZE,
    MTK_VCODEC_LARB2_SIZE,
    MTK_VCODEC_MDP_RDMA0_SIZE,
    MTK_VCODEC_MDP_RSZ0_SIZE,
    MTK_VCODEC_MDP_WROT0_SIZE,
};

static uint32_t vcMmioRead32(void *ctx, unsigned region, uint32_t off) {
    const VcodecMmioCtx *m = static_cast<const VcodecMmioCtx *>(ctx);
    if (!m || region >= MTK_VCODEC_REG_COUNT || !m->base[region]) {
        return UINT32_C(0xFFFFFFFF);
    }
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(m->base[region] + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static void vcMmioWrite32(void *ctx, unsigned region, uint32_t off, uint32_t val) {
    const VcodecMmioCtx *m = static_cast<const VcodecMmioCtx *>(ctx);
    if (!m || region >= MTK_VCODEC_REG_COUNT || !m->base[region]) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(m->base[region] + off) = val;
}

static void vcDelayUs(void *ctx, uint32_t us) {
    (void)ctx;
    IODelay(us);
}

static uint64_t vcNowUs(void *ctx) {
    (void)ctx;
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

static IOMemoryMap *mapDeviceMmio(uint64_t phys, uint64_t size) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    if (!mem) {
        return nullptr;
    }
    IOMemoryMap *map = mem->map(kIOMapInhibitCache);
    mem->release();
    return map;
}

static bool rangeInsideArena(uint32_t off, uint64_t len, uint32_t arenaSize) {
    if (len == 0u || off > arenaSize) {
        return false;
    }
    return len <= static_cast<uint64_t>(arenaSize - off);
}

static IOLock *gVcodecLock = nullptr;
static NativeMtkVcodecService *gActiveVcodec = nullptr;

} // namespace

// ============================================================================
// NativeMtkVcodecUserClient : public IOUserClient
// ============================================================================
class NativeMtkVcodecUserClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeMtkVcodecUserClient);

public:
    virtual bool initWithTask(task_t owningTask, void *securityID,
                              UInt32 type, OSDictionary *properties) override;
    virtual bool start(IOService *provider) override;
    virtual IOReturn clientClose() override;
    virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
                                         IOMemoryDescriptor **memory) override;
    virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                    IOExternalMethodDispatch *dispatch,
                                    OSObject *target, void *reference) override;

private:
    NativeMtkVcodecService *owner = nullptr;
    bool administrator = false;
};

// ============================================================================
// NativeMtkVcodecService : public IOService
// ============================================================================
class NativeMtkVcodecService : public IOService {
    OSDeclareDefaultStructors(NativeMtkVcodecService);

public:
    virtual bool init(OSDictionary *dictionary = nullptr) override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual void free() override;
    virtual IOReturn newUserClient(task_t owningTask, void *securityID,
                                   UInt32 type, OSDictionary *properties,
                                   IOUserClient **handler) override;

    IOReturn getInfo(MtkVcodecInfoResp *out);
    IOReturn setPowerDomain(const MtkVcodecPowerReq *req);
    IOReturn submitVdecSlice(const MtkVcodecVdecSliceReq *req, MtkVcodecVdecSliceResp *resp);
    IOReturn submitVencFrame(const MtkVcodecVencFrameReq *req, MtkVcodecVencFrameResp *resp);
    IOReturn submitMdpCscScale(const MtkVcodecMdpReq *req);
    IOReturn runMm21Detile(const MtkVcodecMm21DetileReq *req);
    IOReturn mapScratchArena(IOOptionBits *options, IOMemoryDescriptor **memory);
    void onClientClosed();

    uint32_t selftestMask() const { return hw.selftest_mask; }

private:
    bool allocScratchArena();
    void freeScratchArena();
    void releaseMappings();
    void syncDomainStatsLocked();

    IOMemoryMap *maps[MTK_VCODEC_REG_COUNT] = {};
    VcodecMmioCtx mmioCtx = {};
    MtkVcodecHw hw = {};
    IOBufferMemoryDescriptor *scratchDesc = nullptr;
    uint8_t *scratchVirt = nullptr;
    uint64_t scratchPhys = 0u;
    uint32_t scratchSize = 0u;
    bool scratchPrepared = false;
    bool diagEnabled = false;
};

OSDefineMetaClassAndStructors(NativeMtkVcodecUserClient, IOUserClient);
OSDefineMetaClassAndStructors(NativeMtkVcodecService, IOService);

bool NativeMtkVcodecUserClient::initWithTask(task_t owningTask, void *securityID,
                                             UInt32 type, OSDictionary *properties) {
    if (type != 0u && type != MTK_VCODEC_OPEN_TYPE) {
        return false;
    }
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
        return false;
    }
    owner = nullptr;
    administrator = (clientHasPrivilege(owningTask, kIOClientPrivilegeAdministrator) == kIOReturnSuccess);
    return true;
}

bool NativeMtkVcodecUserClient::start(IOService *provider) {
    if (!IOUserClient::start(provider)) {
        return false;
    }
    owner = OSDynamicCast(NativeMtkVcodecService, provider);
    return owner != nullptr;
}

IOReturn NativeMtkVcodecUserClient::clientClose() {
    if (owner) {
        owner->onClientClosed();
        owner = nullptr;
    }
    terminate();
    return kIOReturnSuccess;
}

IOReturn NativeMtkVcodecUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
                                                        IOMemoryDescriptor **memory) {
    if (!administrator) {
        return kIOReturnNotPrivileged;
    }
    if (!owner || type != 0u || !options || !memory) {
        return kIOReturnUnsupported;
    }
    return owner->mapScratchArena(options, memory);
}

IOReturn NativeMtkVcodecUserClient::externalMethod(uint32_t selector,
                                                   IOExternalMethodArguments *args,
                                                   IOExternalMethodDispatch *,
                                                   OSObject *, void *) {
    if (!owner || !args) {
        return kIOReturnBadArgument;
    }
    switch (selector) {
        case MTK_VCODEC_SEL_GET_INFO:
            if (!args->structureOutput || args->structureOutputSize < sizeof(MtkVcodecInfoResp)) {
                return kIOReturnBadArgument;
            }
            args->structureOutputSize = sizeof(MtkVcodecInfoResp);
            return owner->getInfo(static_cast<MtkVcodecInfoResp *>(args->structureOutput));

        case MTK_VCODEC_SEL_POWER_DOMAIN:
            if (!administrator) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize != sizeof(MtkVcodecPowerReq)) {
                return kIOReturnBadArgument;
            }
            return owner->setPowerDomain(
                static_cast<const MtkVcodecPowerReq *>(args->structureInput));

        case MTK_VCODEC_SEL_VDEC_SLICE:
            if (!administrator) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize != sizeof(MtkVcodecVdecSliceReq) ||
                !args->structureOutput || args->structureOutputSize < sizeof(MtkVcodecVdecSliceResp)) {
                return kIOReturnBadArgument;
            }
            args->structureOutputSize = sizeof(MtkVcodecVdecSliceResp);
            return owner->submitVdecSlice(
                static_cast<const MtkVcodecVdecSliceReq *>(args->structureInput),
                static_cast<MtkVcodecVdecSliceResp *>(args->structureOutput));

        case MTK_VCODEC_SEL_VENC_FRAME:
            if (!administrator) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize != sizeof(MtkVcodecVencFrameReq) ||
                !args->structureOutput || args->structureOutputSize < sizeof(MtkVcodecVencFrameResp)) {
                return kIOReturnBadArgument;
            }
            args->structureOutputSize = sizeof(MtkVcodecVencFrameResp);
            return owner->submitVencFrame(
                static_cast<const MtkVcodecVencFrameReq *>(args->structureInput),
                static_cast<MtkVcodecVencFrameResp *>(args->structureOutput));

        case MTK_VCODEC_SEL_MDP_CSC_SCALE:
            if (!administrator) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize != sizeof(MtkVcodecMdpReq)) {
                return kIOReturnBadArgument;
            }
            return owner->submitMdpCscScale(
                static_cast<const MtkVcodecMdpReq *>(args->structureInput));

        case MTK_VCODEC_SEL_MM21_DETILE:
            if (!administrator) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize != sizeof(MtkVcodecMm21DetileReq)) {
                return kIOReturnBadArgument;
            }
            return owner->runMm21Detile(
                static_cast<const MtkVcodecMm21DetileReq *>(args->structureInput));

        default:
            return kIOReturnUnsupported;
    }
}

bool NativeMtkVcodecService::init(OSDictionary *dictionary) {
    if (!IOService::init(dictionary)) {
        return false;
    }
    memset(&mmioCtx, 0, sizeof(mmioCtx));
    memset(&hw, 0, sizeof(hw));
    scratchDesc = nullptr;
    scratchVirt = nullptr;
    scratchPhys = 0u;
    scratchSize = 0u;
    scratchPrepared = false;
    diagEnabled = false;
    for (unsigned i = 0u; i < MTK_VCODEC_REG_COUNT; ++i) {
        maps[i] = nullptr;
    }
    return true;
}

void NativeMtkVcodecService::releaseMappings() {
    for (unsigned i = 0u; i < MTK_VCODEC_REG_COUNT; ++i) {
        mmioCtx.base[i] = nullptr;
        if (maps[i]) {
            maps[i]->release();
            maps[i] = nullptr;
        }
    }
}

bool NativeMtkVcodecService::allocScratchArena() {
    if (scratchDesc) {
        return true;
    }
    // Physically contiguous, 32-bit DMA-reachable Normal Non-Cacheable (Write-Combine) arena:
    // uses kIOMapWriteCombineCache (MAIR_WRITECOMB=0x44) instead of kIOMapInhibitCache
    // (Device-nGnRnE) so ARMv8 DC ZVA (_bzero/memset) and unaligned CPU/userspace accesses
    // never fault on real silicon.
    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
            static_cast<IOOptionBits>(kIOMapWriteCombineCache),
        MTK_VCODEC_SCRATCH_BYTES,
        UINT64_C(0x00000000FFFFF000));
    if (!desc) {
        return false;
    }
    if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        desc->release();
        return false;
    }
    IOByteCount segLen = 0u;
    const addr64_t phys = desc->getPhysicalSegment(0u, &segLen, kIOMemoryMapperNone);
    if (phys == 0u || segLen < MTK_VCODEC_SCRATCH_BYTES || (phys >> 32) != 0u) {
        desc->complete(kIODirectionInOut);
        desc->release();
        return false;
    }
    scratchDesc = desc;
    scratchVirt = static_cast<uint8_t *>(desc->getBytesNoCopy());
    scratchPhys = static_cast<uint64_t>(phys);
    scratchSize = MTK_VCODEC_SCRATCH_BYTES;
    scratchPrepared = true;
    memset(scratchVirt, 0, scratchSize);
    return true;
}

void NativeMtkVcodecService::freeScratchArena() {
    if (scratchDesc) {
        if (scratchPrepared) {
            scratchDesc->complete(kIODirectionInOut);
            scratchPrepared = false;
        }
        scratchDesc->release();
        scratchDesc = nullptr;
    }
    scratchVirt = nullptr;
    scratchPhys = 0u;
    scratchSize = 0u;
}

void NativeMtkVcodecService::syncDomainStatsLocked() {
    native_mtk_vcodec_stats[6] = hw.vdec_powered ? 1 : 0;
    native_mtk_vcodec_stats[7] = hw.venc_powered ? 1 : 0;
}

bool NativeMtkVcodecService::start(IOService *provider) {
    if (!IOService::start(provider)) {
        return false;
    }

    uint32_t diagArg = 0u;
    PE_parse_boot_argn("mtk-vcodec-diag", &diagArg, sizeof(diagArg));
    diagEnabled = (diagArg != 0u);

    uint32_t selfTestArg = 1u;
    PE_parse_boot_argn("mtk-vcodec-selftest", &selfTestArg, sizeof(selfTestArg));

    if (!gVcodecLock) {
        gVcodecLock = IOLockAlloc();
        if (!gVcodecLock) {
            return false;
        }
    }

    for (unsigned i = 0u; i < MTK_VCODEC_REG_COUNT; ++i) {
        maps[i] = mapDeviceMmio(kRegionPhys[i], kRegionSize[i]);
        if (!maps[i]) {
            IOLog("NativeMtkVcodec: failed to map MMIO region %u (0x%llx)\n",
                  i, static_cast<unsigned long long>(kRegionPhys[i]));
            releaseMappings();
            return false;
        }
        mmioCtx.base[i] = reinterpret_cast<volatile uint8_t *>(maps[i]->getVirtualAddress());
    }

    MtkVcodecOps ops;
    ops.ctx = &mmioCtx;
    ops.read32 = &vcMmioRead32;
    ops.write32 = &vcMmioWrite32;
    ops.delay_us = &vcDelayUs;
    ops.now_us = &vcNowUs;
    mtk_vcodec_hw_init_struct(&hw, ops);

    // Strict QEMU / non-MT6789 guard before ANY MMIO write.
    if (!mtk_vcodec_hw_present(&hw)) {
        native_mtk_vcodec_stage = 2u;
        native_mtk_vcodec_stats[0] = 2;
        if (diagEnabled) {
            IOLog("NativeMtkVcodec: MT6789 SPM/TOPCKGEN absent (QEMU/non-MTK), staying inactive\n");
        }
        releaseMappings();
        return false;
    }

    IOLockLock(gVcodecLock);
    if (selfTestArg != 0u) {
        (void)mtk_vcodec_run_selftest(&hw);
    }
    // Always guarantee VDEC & VENC are powered DOWN at idle after self-test.
    (void)mtk_vdec_power_off(&hw);
    (void)mtk_venc_power_off(&hw);
    syncDomainStatsLocked();
    gActiveVcodec = this;
    IOLockUnlock(gVcodecLock);

    native_mtk_vcodec_stage = 3u;
    native_mtk_vcodec_stats[0] = 3;
    native_mtk_vcodec_stats[1] = static_cast<int32_t>(hw.selftest_mask);

    setProperty("NativeSandboxGrantProcess",
                "videocodecd,mediaserverd,VTDecoderXPCService,VTEncoderXPCService");
    setProperty("VcodecEngine", "MT6789-VDEC-VENC-JPGENC-MDP");
    setProperty("SupportedCodecs", "H264,HEVC,VP8,VP9,JPEG,MDP-CSC");
    setProperty("VdecHwPresent", (hw.selftest_mask & (1u << 0)) != 0u);
    setProperty("VencHwPresent", (hw.selftest_mask & (1u << 1)) != 0u);
    setProperty("JpgencHwPresent", (hw.selftest_mask & (1u << 2)) != 0u);
    setProperty("MdpHwPresent", (hw.selftest_mask & (1u << 3)) != 0u);
    setProperty("SelfTestMask", static_cast<uint64_t>(hw.selftest_mask), 32);
    setProperty("IdlePowerDownActive", (!hw.vdec_powered && !hw.venc_powered));
    setProperty("MaxWidth", static_cast<uint64_t>(MTK_VCODEC_MAX_W), 32);
    setProperty("MaxHeight", static_cast<uint64_t>(MTK_VCODEC_MAX_H), 32);

    IOLog("NativeMtkVcodec: MT6789 VDEC/VENC/JPGENC/MDP ready (selftest=0x%x "
          "vdec=%u venc=%u jpg=%u mdp=%u idle_pd=1)\n",
          static_cast<unsigned>(hw.selftest_mask),
          static_cast<unsigned>((hw.selftest_mask >> 0) & 1u),
          static_cast<unsigned>((hw.selftest_mask >> 1) & 1u),
          static_cast<unsigned>((hw.selftest_mask >> 2) & 1u),
          static_cast<unsigned>((hw.selftest_mask >> 3) & 1u));

    registerService();
    return true;
}

void NativeMtkVcodecService::stop(IOService *provider) {
    if (gVcodecLock) {
        IOLockLock(gVcodecLock);
        if (gActiveVcodec == this) {
            gActiveVcodec = nullptr;
        }
        (void)mtk_vdec_power_off(&hw);
        (void)mtk_venc_power_off(&hw);
        syncDomainStatsLocked();
        IOLockUnlock(gVcodecLock);
    }
    IOService::stop(provider);
}

void NativeMtkVcodecService::free() {
    freeScratchArena();
    releaseMappings();
    IOService::free();
}

IOReturn NativeMtkVcodecService::newUserClient(task_t owningTask, void *securityID,
                                               UInt32 type, OSDictionary *properties,
                                               IOUserClient **handler) {
    if (!handler) {
        return kIOReturnBadArgument;
    }
    NativeMtkVcodecUserClient *uc = OSTypeAlloc(NativeMtkVcodecUserClient);
    if (!uc) {
        return kIOReturnNoMemory;
    }
    if (!uc->initWithTask(owningTask, securityID, type, properties)) {
        uc->release();
        return kIOReturnBadArgument;
    }
    if (!uc->attach(this)) {
        uc->release();
        return kIOReturnError;
    }
    if (!uc->start(this)) {
        uc->detach(this);
        uc->release();
        return kIOReturnError;
    }
    *handler = uc;
    return kIOReturnSuccess;
}

void NativeMtkVcodecService::onClientClosed() {
    IOLockLock(gVcodecLock);
    (void)mtk_vdec_power_off(&hw);
    (void)mtk_venc_power_off(&hw);
    syncDomainStatsLocked();
    IOLockUnlock(gVcodecLock);
}

IOReturn NativeMtkVcodecService::getInfo(MtkVcodecInfoResp *out) {
    if (!out) return kIOReturnBadArgument;
    memset(out, 0, sizeof(*out));
    IOLockLock(gVcodecLock);
    out->abi_version = MTK_VCODEC_ABI_VERSION;
    out->codec_mask = MTK_VCODEC_CAP_H264_DEC | MTK_VCODEC_CAP_HEVC_DEC |
                      MTK_VCODEC_CAP_VP8_DEC | MTK_VCODEC_CAP_VP9_DEC |
                      MTK_VCODEC_CAP_H264_ENC | MTK_VCODEC_CAP_HEVC_ENC |
                      MTK_VCODEC_CAP_JPEG_ENC | MTK_VCODEC_CAP_MDP_CSC;
    out->selftest_mask = hw.selftest_mask;
    out->max_width = MTK_VCODEC_MAX_W;
    out->max_height = MTK_VCODEC_MAX_H;
    out->vdec_powered = hw.vdec_powered ? 1u : 0u;
    out->venc_powered = hw.venc_powered ? 1u : 0u;
    out->mdp_ready = hw.mdp_ready ? 1u : 0u;
    out->scratch_phys = scratchPhys;
    out->scratch_size = scratchSize;
    IOLockUnlock(gVcodecLock);
    return kIOReturnSuccess;
}

IOReturn NativeMtkVcodecService::setPowerDomain(const MtkVcodecPowerReq *req) {
    if (!req) return kIOReturnBadArgument;
    IOLockLock(gVcodecLock);
    int rc = MTK_VCODEC_ERR_INVAL;
    if (req->domain_id == MTK_VCODEC_DOM_VDEC) {
        rc = req->enable ? mtk_vdec_power_on(&hw) : mtk_vdec_power_off(&hw);
    } else if (req->domain_id == MTK_VCODEC_DOM_VENC) {
        rc = req->enable ? mtk_venc_power_on(&hw) : mtk_venc_power_off(&hw);
    } else if (req->domain_id == MTK_VCODEC_DOM_MDP) {
        rc = req->enable ? mtk_mdp_enable_clocks(&hw) : MTK_VCODEC_OK;
    }
    syncDomainStatsLocked();
    IOLockUnlock(gVcodecLock);
    return (rc == MTK_VCODEC_OK) ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn NativeMtkVcodecService::mapScratchArena(IOOptionBits *options,
                                                 IOMemoryDescriptor **memory) {
    IOLockLock(gVcodecLock);
    if (!allocScratchArena()) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnNoMemory;
    }
    *options = kIOMapWriteCombineCache;
    scratchDesc->retain();
    *memory = scratchDesc;
    IOLockUnlock(gVcodecLock);
    return kIOReturnSuccess;
}

IOReturn NativeMtkVcodecService::submitVdecSlice(const MtkVcodecVdecSliceReq *req,
                                                 MtkVcodecVdecSliceResp *resp) {
    if (!req || !resp) return kIOReturnBadArgument;
    memset(resp, 0, sizeof(*resp));

    IOLockLock(gVcodecLock);
    if (!allocScratchArena()) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnNoMemory;
    }
    const uint32_t alignW = (req->width + 15u) & ~15u;
    const uint32_t alignH = (req->height + 31u) & ~31u;
    const uint64_t yBytes = static_cast<uint64_t>(alignW) * static_cast<uint64_t>(alignH);
    const uint64_t uvBytes = yBytes >> 1;
    if ((req->bs_off & 63u) != 0u ||
        !rangeInsideArena(req->bs_off, req->bs_size, scratchSize) ||
        !rangeInsideArena(req->y_off, yBytes, scratchSize) ||
        !rangeInsideArena(req->uv_off, uvBytes, scratchSize)) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnBadArgument;
    }

    const bool wasPowered = hw.vdec_powered;
    int rc = mtk_vdec_power_on(&hw);
    if (rc == MTK_VCODEC_OK) {
        MtkVdecSliceParams p;
        memset(&p, 0, sizeof(p));
        p.codec = req->codec;
        p.width = req->width;
        p.height = req->height;
        p.bs_phys = scratchPhys + req->bs_off;
        p.bs_size = req->bs_size;
        p.y_phys = scratchPhys + req->y_off;
        p.uv_phys = scratchPhys + req->uv_off;
        p.mv_phys = (req->mv_off != 0u && req->mv_off < scratchSize) ? (scratchPhys + req->mv_off) : 0u;
        p.wrap_phys = (req->wrap_off != 0u && req->wrap_off < scratchSize) ? (scratchPhys + req->wrap_off) : 0u;
        __asm__ volatile("dsb sy" ::: "memory");
        rc = mtk_vdec_program_slice(&hw, &p);
        if (rc == MTK_VCODEC_OK) {
            uint32_t tmo = req->timeout_us;
            if (tmo < 1000u) tmo = 1000u;
            if (tmo > 1000000u) tmo = 1000000u;
            rc = mtk_vdec_poll_done(&hw, tmo);
        }
    }
    resp->hw_rc = rc;
    resp->irq_status = hw.last_vdec_irq;
    resp->err_status = hw.last_vdec_err;
    if (!wasPowered) {
        (void)mtk_vdec_power_off(&hw);
    }
    syncDomainStatsLocked();
    if (rc == MTK_VCODEC_OK) {
        native_mtk_vcodec_stats[2] += 1;
    }
    IOLockUnlock(gVcodecLock);
    return (rc == MTK_VCODEC_OK) ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn NativeMtkVcodecService::submitVencFrame(const MtkVcodecVencFrameReq *req,
                                                 MtkVcodecVencFrameResp *resp) {
    if (!req || !resp) return kIOReturnBadArgument;
    memset(resp, 0, sizeof(*resp));

    IOLockLock(gVcodecLock);
    if (!allocScratchArena()) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnNoMemory;
    }
    const uint64_t yBytes = static_cast<uint64_t>(req->width) * static_cast<uint64_t>(req->height);
    if (!rangeInsideArena(req->src_y_off, yBytes, scratchSize) ||
        !rangeInsideArena(req->dst_bs_off, req->dst_bs_size, scratchSize)) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnBadArgument;
    }

    const bool wasPowered = hw.venc_powered;
    int rc = mtk_venc_power_on(&hw);
    uint32_t bytesOut = 0u;
    if (rc == MTK_VCODEC_OK) {
        MtkVencFrameParams p;
        memset(&p, 0, sizeof(p));
        p.codec = req->codec;
        p.width = req->width;
        p.height = req->height;
        p.bitrate_bps = req->bitrate_bps;
        p.scan_type = req->scan_type;
        p.src_y_phys = scratchPhys + req->src_y_off;
        p.src_u_phys = (req->src_u_off < scratchSize) ? (scratchPhys + req->src_u_off) : 0u;
        p.src_v_phys = (req->src_v_off < scratchSize) ? (scratchPhys + req->src_v_off) : 0u;
        p.dst_bs_phys = scratchPhys + req->dst_bs_off;
        p.dst_bs_size = req->dst_bs_size;
        p.rec_y_phys = (req->rec_y_off != 0u && req->rec_y_off < scratchSize) ? (scratchPhys + req->rec_y_off) : 0u;
        p.rec_c_phys = (req->rec_c_off != 0u && req->rec_c_off < scratchSize) ? (scratchPhys + req->rec_c_off) : 0u;
        p.rcpu_code_phys = (req->rcpu_code_off != 0u && req->rcpu_code_off < scratchSize) ? (scratchPhys + req->rcpu_code_off) : 0u;
        p.rcpu_info_phys = (req->rcpu_info_off != 0u && req->rcpu_info_off < scratchSize) ? (scratchPhys + req->rcpu_info_off) : 0u;
        __asm__ volatile("dsb sy" ::: "memory");
        rc = mtk_venc_program_frame(&hw, &p);
        if (rc == MTK_VCODEC_OK) {
            uint32_t tmo = req->timeout_us;
            if (tmo < 1000u) tmo = 1000u;
            if (tmo > 1000000u) tmo = 1000000u;
            rc = mtk_venc_poll_done(&hw, req->codec, tmo, &bytesOut);
        }
    }
    resp->hw_rc = rc;
    resp->bytes_written = bytesOut;
    resp->irq_status = hw.last_venc_irq;
    if (!wasPowered) {
        (void)mtk_venc_power_off(&hw);
    }
    syncDomainStatsLocked();
    if (rc == MTK_VCODEC_OK) {
        native_mtk_vcodec_stats[3] += 1;
    }
    IOLockUnlock(gVcodecLock);
    return (rc == MTK_VCODEC_OK) ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn NativeMtkVcodecService::submitMdpCscScale(const MtkVcodecMdpReq *req) {
    if (!req) return kIOReturnBadArgument;
    IOLockLock(gVcodecLock);
    if (!allocScratchArena()) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnNoMemory;
    }
    const bool srcYuv = (req->src_fmt == MTK_VCODEC_FMT_NV12);
    const bool dstYuv = (req->dst_fmt == MTK_VCODEC_FMT_NV12);
    const uint32_t srcStride = req->src_y_stride ? req->src_y_stride : (srcYuv ? req->src_w : req->src_w * 4u);
    const uint32_t uvStride = req->src_uv_stride ? req->src_uv_stride : req->src_w;
    const uint32_t dstStride = req->dst_stride ? req->dst_stride : (dstYuv ? req->dst_w : req->dst_w * 4u);
    const uint64_t srcBytes = static_cast<uint64_t>(srcStride) * req->src_h;
    const uint64_t uvBytes = static_cast<uint64_t>(uvStride) * ((req->src_h + 1u) >> 1);
    const uint64_t dstBytes = static_cast<uint64_t>(dstStride) * req->dst_h;
    if (!rangeInsideArena(req->src_y_off, srcBytes, scratchSize) ||
        !rangeInsideArena(req->dst_off, dstBytes, scratchSize) ||
        (srcYuv && !rangeInsideArena(req->src_uv_off, uvBytes, scratchSize))) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnBadArgument;
    }

    int rc = MTK_VCODEC_OK;
    if ((req->flags & MTK_VCODEC_MDP_FLAG_FORCE_SW) != 0u &&
        srcYuv && !dstYuv && req->src_w == req->dst_w && req->src_h == req->dst_h) {
        mtk_vcodec_nv12_to_bgra8_sw(
            scratchVirt + req->src_y_off, srcStride,
            scratchVirt + req->src_uv_off, uvStride,
            scratchVirt + req->dst_off, dstStride,
            req->src_w, req->src_h,
            (req->flags & MTK_VCODEC_MDP_FLAG_BT709) != 0u);
    } else {
        MtkMdpCscScaleParams p;
        memset(&p, 0, sizeof(p));
        p.src_fmt = req->src_fmt;
        p.dst_fmt = req->dst_fmt;
        p.src_w = req->src_w;
        p.src_h = req->src_h;
        p.src_y_stride = srcStride;
        p.src_uv_stride = uvStride;
        p.dst_w = req->dst_w;
        p.dst_h = req->dst_h;
        p.dst_stride = dstStride;
        p.src_y_phys = scratchPhys + req->src_y_off;
        p.src_uv_phys = srcYuv ? (scratchPhys + req->src_uv_off) : 0u;
        p.dst_phys = scratchPhys + req->dst_off;
        p.dst_uv_phys = dstYuv ? (scratchPhys + req->dst_uv_off) : 0u;
        p.bt709 = (req->flags & MTK_VCODEC_MDP_FLAG_BT709) != 0u;
        __asm__ volatile("dsb sy" ::: "memory");
        rc = mtk_mdp_configure_csc_scale(&hw, &p);
    }
    if (rc == MTK_VCODEC_OK) {
        native_mtk_vcodec_stats[4] += 1;
    }
    IOLockUnlock(gVcodecLock);
    return (rc == MTK_VCODEC_OK) ? kIOReturnSuccess : kIOReturnIOError;
}

IOReturn NativeMtkVcodecService::runMm21Detile(const MtkVcodecMm21DetileReq *req) {
    if (!req) return kIOReturnBadArgument;
    IOLockLock(gVcodecLock);
    if (!allocScratchArena()) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnNoMemory;
    }
    if (req->src_aligned_w < 16u || req->src_aligned_h < 32u ||
        (req->src_aligned_w & 15u) != 0u || (req->src_aligned_h & 31u) != 0u ||
        req->copy_w == 0u || req->copy_h == 0u ||
        req->copy_w > req->src_aligned_w || req->copy_h > req->src_aligned_h ||
        req->dst_y_stride < req->copy_w || req->dst_uv_stride < ((req->copy_w + 1u) & ~1u)) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnBadArgument;
    }
    const uint64_t srcYBytes = static_cast<uint64_t>(req->src_aligned_w) * req->src_aligned_h;
    const uint64_t srcUvBytes = srcYBytes >> 1;
    const uint64_t dstYBytes = static_cast<uint64_t>(req->dst_y_stride) * req->copy_h;
    const uint64_t dstUvBytes = static_cast<uint64_t>(req->dst_uv_stride) * ((req->copy_h + 1u) >> 1);
    if (!rangeInsideArena(req->src_y_off, srcYBytes, scratchSize) ||
        !rangeInsideArena(req->src_uv_off, srcUvBytes, scratchSize) ||
        !rangeInsideArena(req->dst_y_off, dstYBytes, scratchSize) ||
        !rangeInsideArena(req->dst_uv_off, dstUvBytes, scratchSize)) {
        IOLockUnlock(gVcodecLock);
        return kIOReturnBadArgument;
    }
    mtk_vdec_mm21_to_nv12(
        scratchVirt + req->src_y_off, scratchVirt + req->src_uv_off,
        req->src_aligned_w, req->src_aligned_h,
        scratchVirt + req->dst_y_off, req->dst_y_stride,
        scratchVirt + req->dst_uv_off, req->dst_uv_stride,
        req->copy_w, req->copy_h);
    native_mtk_vcodec_stats[5] += 1;
    IOLockUnlock(gVcodecLock);
    return kIOReturnSuccess;
}

// ============================================================================
// Exported C ABI
// ============================================================================
extern "C" IOService *native_mtk_vcodec_allocate(void) {
    return OSTypeAlloc(NativeMtkVcodecService);
}

extern "C" bool mtk_vcodec_available(void) {
    if (!gVcodecLock) return false;
    IOLockLock(gVcodecLock);
    const bool avail = (gActiveVcodec != nullptr);
    IOLockUnlock(gVcodecLock);
    return avail;
}

extern "C" uint32_t mtk_vcodec_selftest_mask(void) {
    if (!gVcodecLock) return 0u;
    IOLockLock(gVcodecLock);
    const uint32_t mask = gActiveVcodec ? gActiveVcodec->selftestMask() : 0u;
    IOLockUnlock(gVcodecLock);
    return mask;
}

extern "C" void mtk_vcodec_mm21_to_nv12(const uint8_t *src_y, const uint8_t *src_uv,
                                        uint32_t src_aligned_w, uint32_t src_aligned_h,
                                        uint8_t *dst_y, uint32_t dst_y_stride,
                                        uint8_t *dst_uv, uint32_t dst_uv_stride,
                                        uint32_t copy_w, uint32_t copy_h) {
    mtk_vdec_mm21_to_nv12(src_y, src_uv, src_aligned_w, src_aligned_h,
                          dst_y, dst_y_stride, dst_uv, dst_uv_stride,
                          copy_w, copy_h);
}
