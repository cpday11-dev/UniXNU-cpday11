// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789 / Helio G99) Phase-1 ARM Mali-G57 MC2
// (Valhall Gen 1 JM, id 0x9093 r0p1 @ 0x13000000) Kernel Foundation Driver
// for UniXNU (iPadOS 17.7.11 21H461, arm64).
//
// Brings up real MT6789 GPU silicon cleanly with zero XNU prelinked-kext ABI
// risk:
//   1. Coupled MT6358/MT6366 VSRAM_GPU (775 mV) + VGPU (675 mV) via shared
//      NativeMtkPwrap (mtk_pwrap_{available,read16,write16}),
//   2. SPM MFG0 -> MFG1 (4-stage INFRACFG_AO bus-prot release) -> MFG2 -> MFG3,
//   3. APMIXEDSYS MFGPLL (390 MHz) + TOPCKGEN CLK_CFG_4 + MFGCFG BG3D/AXI init,
//   4. Mali-G57 MC2 soft-reset, GPU_ID/feature probe, G57 quirks, L2/Shader/
//      Tiler power-up,
//   5. ARMv8 64-bit LPAE GPU MMU (AS0, AARCH64_4K 4 KiB pages),
//   6. Valhall v9 JM JS1/JS2 chained WRITE_VALUE (IMMEDIATE_64 + CYCLE_COUNTER)
//      end-to-end DMA/MMU/execution hardware self-test.
//
// Boot arguments:
//   mtk-mali=0|1           Enable/disable driver (default: 1)
//   mtk-mali-diag=1        Verbose step-by-step IOLog telemetry (default: 0)
//   mtk-mali-selftest=0|1  Run Valhall JM WRITE_VALUE self-test (default: 1)
//   mtk-mali-js=1|2        Select job slot JS1 or JS2 for self-test (default: 1)
//
// Strictly zero floating-point arithmetic; safe QEMU 0xFFFFFFFF guard.

#include "MtkMaliHw.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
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

// Diagnostic stage & telemetry counters:
//   0 not started          3 class registered / attached
//   1 disabled by bootarg  4 power/clocks/GPU_ID probed
//   2 absent HW (QEMU)     5 MMU + WRITE_VALUE self-test verified
//                          6 published (registerService complete)
volatile uint32_t native_mtk_mali_stage = 0u;

// [0] stage                [1] gpu_id               [2] shader_present_lo
// [3] l2_present_lo        [4] tiler_present_lo     [5] mmu_features
// [6] as_present           [7] js_present           [8] selftest_rc (signed as u32)
// [9] job_rawstat          [10] mmu_rawstat         [11] js_status
// [12] job1_status         [13] job2_status         [14] selftest_cycles_lo
// [15] (vsram_mv << 16) | vgpu_mv
volatile uint32_t native_mtk_mali_stats[16] = {};
}

namespace {

struct RegionSpec {
    uint64_t phys;
    uint64_t size;
};

static constexpr RegionSpec kRegions[MTK_MALI_REG_COUNT] = {
    { MTK_MALI_TOPCKGEN_PHYS,    MTK_MALI_TOPCKGEN_SIZE    },
    { MTK_MALI_INFRACFG_AO_PHYS, MTK_MALI_INFRACFG_AO_SIZE },
    { MTK_MALI_SPM_PHYS,         MTK_MALI_SPM_SIZE         },
    { MTK_MALI_APMIXEDSYS_PHYS,  MTK_MALI_APMIXEDSYS_SIZE  },
    { MTK_MALI_MFGCFG_PHYS,      MTK_MALI_MFGCFG_SIZE      },
    { MTK_MALI_GPU_PHYS,         MTK_MALI_GPU_SIZE         },
};

// 40-bit MT6789 physical DMA address mask, 4 KiB page aligned.
static constexpr uint64_t kMaliPhysMask40 = UINT64_C(0x000000FFFFFFF000);
static constexpr uint32_t kPtPoolPages = 8u;
static constexpr uint64_t kSelfTestIova = UINT64_C(0x0000000010000000);

struct MaliMmioCtx {
    volatile uint8_t *bases[MTK_MALI_REG_COUNT];
    uint64_t sizes[MTK_MALI_REG_COUNT];
    bool usePwrap;
};

static uint32_t maliMmioRead32(void *rawCtx, uint32_t region, uint32_t offset) {
    MaliMmioCtx *c = static_cast<MaliMmioCtx *>(rawCtx);
    if (!c || region >= MTK_MALI_REG_COUNT || !c->bases[region] ||
        (offset & 3u) != 0u || (uint64_t)offset + 4u > c->sizes[region]) {
        return UINT32_C(0xFFFFFFFF);
    }
    const uint32_t val = *reinterpret_cast<volatile uint32_t *>(c->bases[region] + offset);
    __asm__ volatile("dsb ld" ::: "memory");
    return val;
}

static void maliMmioWrite32(void *rawCtx, uint32_t region, uint32_t offset, uint32_t val) {
    MaliMmioCtx *c = static_cast<MaliMmioCtx *>(rawCtx);
    if (!c || region >= MTK_MALI_REG_COUNT || !c->bases[region] ||
        (offset & 3u) != 0u || (uint64_t)offset + 4u > c->sizes[region]) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(c->bases[region] + offset) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static bool maliPmicRead16(void *rawCtx, uint16_t reg, uint16_t *outVal) {
    MaliMmioCtx *c = static_cast<MaliMmioCtx *>(rawCtx);
    if (!c || !c->usePwrap) {
        return false;
    }
    return mtk_pwrap_read16(reg, outVal);
}

static bool maliPmicWrite16(void *rawCtx, uint16_t reg, uint16_t val) {
    MaliMmioCtx *c = static_cast<MaliMmioCtx *>(rawCtx);
    if (!c || !c->usePwrap) {
        return false;
    }
    return mtk_pwrap_write16(reg, val);
}

static void maliDelayUs(void *, uint32_t us) {
    if (us >= 1000u) {
        IOSleep((us + 999u) / 1000u);
    } else if (us > 0u) {
        IODelay(us);
    }
}

static uint64_t maliNowUs(void *) {
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

static void maliCacheClean(void *, uint64_t phys, uint64_t bytes) {
    if (phys != 0u && bytes != 0u && bytes <= UINT32_C(0x10000000)) {
        clean_dcache64(static_cast<addr64_t>(phys), static_cast<unsigned>(bytes), 1);
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

static void maliCacheInvalidate(void *, uint64_t phys, uint64_t bytes) {
    if (phys != 0u && bytes != 0u && bytes <= UINT32_C(0x10000000)) {
        flush_dcache64(static_cast<addr64_t>(phys), static_cast<unsigned>(bytes), 1);
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

}  // namespace

class NativeMtkMaliService : public IOService {
    OSDeclareDefaultStructors(NativeMtkMaliService)

public:
    virtual bool init(OSDictionary *dictionary = nullptr) APPLE_KEXT_OVERRIDE;
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void free(void) APPLE_KEXT_OVERRIDE;

private:
    bool mapAllMmio();
    void unmapAllMmio();
    bool allocDmaBuffers();
    void freeDmaBuffers();
    void powerDownHardware();
    void publishProperties();

    IOMemoryDescriptor *regDescs[MTK_MALI_REG_COUNT] = {};
    IOMemoryMap *regMaps[MTK_MALI_REG_COUNT] = {};
    MaliMmioCtx mmioCtx = {};
    MtkMaliOps hwOps = {};

    IOBufferMemoryDescriptor *ptPoolMem = nullptr;
    uint64_t *ptPoolVa = nullptr;
    uint64_t ptPoolPa = 0u;

    IOBufferMemoryDescriptor *selfTestMem = nullptr;
    uint8_t *selfTestVa = nullptr;
    uint64_t selfTestPa = 0u;

    MtkMaliPmicState pmicState = {};
    MtkMaliGpuInfo gpuInfo = {};
    MtkMaliLpaeTable lpaeTable = {};
    MtkMaliSelfTestResult selfTestRes = {};

    uint32_t actualFreqHz = 0u;
    uint32_t selfTestJs = 1u;
    bool diagEnabled = false;
    bool selfTestEnabled = true;
    bool subsysPowered = false;
    bool coresPowered = false;
    bool mmuActive = false;
    bool selfTestPassed = false;
};

#define super IOService
OSDefineMetaClassAndStructors(NativeMtkMaliService, IOService)

bool NativeMtkMaliService::init(OSDictionary *dictionary) {
    if (!super::init(dictionary)) {
        return false;
    }
    memset(&mmioCtx, 0, sizeof(mmioCtx));
    memset(&hwOps, 0, sizeof(hwOps));
    memset(&pmicState, 0, sizeof(pmicState));
    memset(&gpuInfo, 0, sizeof(gpuInfo));
    memset(&lpaeTable, 0, sizeof(lpaeTable));
    memset(&selfTestRes, 0, sizeof(selfTestRes));
    return true;
}

bool NativeMtkMaliService::mapAllMmio() {
    for (uint32_t i = 0u; i < MTK_MALI_REG_COUNT; ++i) {
        regDescs[i] = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kRegions[i].phys),
            static_cast<IOByteCount>(kRegions[i].size),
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
        mmioCtx.sizes[i] = kRegions[i].size;
        if (!mmioCtx.bases[i]) {
            unmapAllMmio();
            return false;
        }
    }
    return true;
}

void NativeMtkMaliService::unmapAllMmio() {
    for (uint32_t i = 0u; i < MTK_MALI_REG_COUNT; ++i) {
        mmioCtx.bases[i] = nullptr;
        mmioCtx.sizes[i] = 0u;
        OSSafeReleaseNULL(regMaps[i]);
        OSSafeReleaseNULL(regDescs[i]);
    }
}

bool NativeMtkMaliService::allocDmaBuffers() {
    const IOOptionBits dmaOpts = static_cast<IOOptionBits>(kIODirectionOutIn) |
                                 static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    const uint64_t ptBytes = static_cast<uint64_t>(kPtPoolPages) * MALI_PAGE_SIZE;

    ptPoolMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dmaOpts, static_cast<mach_vm_size_t>(ptBytes),
        static_cast<mach_vm_address_t>(kMaliPhysMask40));
    if (!ptPoolMem) {
        return false;
    }
    ptPoolVa = static_cast<uint64_t *>(ptPoolMem->getBytesNoCopy());
    IOByteCount segLen = 0u;
    const IOPhysicalAddress ptPhys = ptPoolMem->getPhysicalSegment(0u, &segLen);
    if (!ptPoolVa || ptPhys == 0u || segLen < ptBytes ||
        (static_cast<uint64_t>(ptPhys) & MALI_PAGE_MASK) != 0u) {
        freeDmaBuffers();
        return false;
    }
    ptPoolPa = static_cast<uint64_t>(ptPhys);

    selfTestMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dmaOpts, static_cast<mach_vm_size_t>(MALI_PAGE_SIZE),
        static_cast<mach_vm_address_t>(kMaliPhysMask40));
    if (!selfTestMem) {
        freeDmaBuffers();
        return false;
    }
    selfTestVa = static_cast<uint8_t *>(selfTestMem->getBytesNoCopy());
    segLen = 0u;
    const IOPhysicalAddress stPhys = selfTestMem->getPhysicalSegment(0u, &segLen);
    if (!selfTestVa || stPhys == 0u || segLen < MALI_PAGE_SIZE ||
        (static_cast<uint64_t>(stPhys) & MALI_PAGE_MASK) != 0u) {
        freeDmaBuffers();
        return false;
    }
    selfTestPa = static_cast<uint64_t>(stPhys);
    return true;
}

void NativeMtkMaliService::freeDmaBuffers() {
    ptPoolVa = nullptr;
    ptPoolPa = 0u;
    selfTestVa = nullptr;
    selfTestPa = 0u;
    OSSafeReleaseNULL(selfTestMem);
    OSSafeReleaseNULL(ptPoolMem);
}

void NativeMtkMaliService::powerDownHardware() {
    if (mmuActive) {
        (void)mtk_mali_mmu_disable_as(&hwOps, 0u);
        mmuActive = false;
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

void NativeMtkMaliService::publishProperties() {
    setName("NativeMtkMali");
    setProperty("compatible", "mediatek,mt6789-mali");
    setProperty("model", "ARM Mali-G57 MC2 (Valhall Gen 1 JM)");

    // Honest ARM Ltd vendor ID (0x13B5) and live GPU_ID (4-byte LE OSData).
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
    setProperty("vgpu-mv", pmicState.vgpu_uv / 1000u, 32u);
    setProperty("vsram-gpu-mv", pmicState.vsram_uv / 1000u, 32u);
    setProperty("selftest-js", selfTestJs, 32u);
    setProperty("selftest-passed", selfTestPassed);
    setProperty("selftest-cycles", selfTestRes.observed_cycles, 64u);
}

bool NativeMtkMaliService::start(IOService *provider) {
    if (!super::start(provider)) {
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
        IOLog("NativeMtkMali: failed to map MT6789 MMIO windows\n");
        return false;
    }

    mmioCtx.usePwrap = mtk_pwrap_available();
    hwOps.ctx = &mmioCtx;
    hwOps.mmio_read32 = &maliMmioRead32;
    hwOps.mmio_write32 = &maliMmioWrite32;
    hwOps.pmic_read16 = mmioCtx.usePwrap ? &maliPmicRead16 : nullptr;
    hwOps.pmic_write16 = mmioCtx.usePwrap ? &maliPmicWrite16 : nullptr;
    hwOps.delay_us = &maliDelayUs;
    hwOps.now_us = &maliNowUs;
    hwOps.cache_clean = &maliCacheClean;
    hwOps.cache_invalidate = &maliCacheInvalidate;

    int rc = mtk_mali_subsystem_power_on(&hwOps, MTK_MALI_SAFE_FREQ_HZ,
                                         &pmicState, &actualFreqHz);
    if (rc != MTK_MALI_OK) {
        if (rc == MTK_MALI_ERR_NO_HW) {
            native_mtk_mali_stage = 2u;
            native_mtk_mali_stats[0] = 2u;
        }
        IOLog("NativeMtkMali: subsystem power-on failed (rc=%d)\n", rc);
        unmapAllMmio();
        return false;
    }
    subsysPowered = true;

    native_mtk_mali_stats[15] =
        ((pmicState.vsram_uv / 1000u) << 16) | ((pmicState.vgpu_uv / 1000u) & 0xFFFFu);

    rc = mtk_mali_gpu_soft_reset(&hwOps);
    if (rc != MTK_MALI_OK) {
        IOLog("NativeMtkMali: Mali-G57 soft reset failed (rc=%d)\n", rc);
        powerDownHardware();
        unmapAllMmio();
        return false;
    }

    rc = mtk_mali_gpu_probe_info(&hwOps, &gpuInfo);
    if (rc != MTK_MALI_OK) {
        IOLog("NativeMtkMali: Mali-G57 probe failed (rc=%d gpu_id=0x%08x)\n",
              rc, gpuInfo.gpu_id);
        powerDownHardware();
        unmapAllMmio();
        return false;
    }

    native_mtk_mali_stage = 4u;
    native_mtk_mali_stats[0] = 4u;
    native_mtk_mali_stats[1] = gpuInfo.gpu_id;
    native_mtk_mali_stats[2] = static_cast<uint32_t>(gpuInfo.shader_present);
    native_mtk_mali_stats[3] = static_cast<uint32_t>(gpuInfo.l2_present);
    native_mtk_mali_stats[4] = static_cast<uint32_t>(gpuInfo.tiler_present);
    native_mtk_mali_stats[5] = gpuInfo.mmu_features;
    native_mtk_mali_stats[6] = gpuInfo.as_present;
    native_mtk_mali_stats[7] = gpuInfo.js_present;

    IOLog("NativeMtkMali: Mali-G57 id=0x%04x r%up%u.%u shader=0x%llx l2=0x%llx "
          "tiler=0x%llx va=%u pa=%u as=0x%x js=0x%x mfgpll=%u kHz vgpu=%u mV vsram=%u mV\n",
          gpuInfo.product_id, gpuInfo.major, gpuInfo.minor, gpuInfo.status,
          static_cast<unsigned long long>(gpuInfo.shader_present),
          static_cast<unsigned long long>(gpuInfo.l2_present),
          static_cast<unsigned long long>(gpuInfo.tiler_present),
          gpuInfo.va_bits, gpuInfo.pa_bits, gpuInfo.as_present, gpuInfo.js_present,
          actualFreqHz / 1000u, pmicState.vgpu_uv / 1000u, pmicState.vsram_uv / 1000u);

    rc = mtk_mali_gpu_power_on_cores(&hwOps, &gpuInfo);
    if (rc != MTK_MALI_OK) {
        IOLog("NativeMtkMali: GPU core power-on failed (rc=%d)\n", rc);
        powerDownHardware();
        unmapAllMmio();
        return false;
    }
    coresPowered = true;

    if (selfTestEnabled) {
        if (!allocDmaBuffers()) {
            IOLog("NativeMtkMali: DMA buffer allocation failed\n");
            powerDownHardware();
            unmapAllMmio();
            return false;
        }
        if (!mtk_mali_lpae_init(&lpaeTable, ptPoolVa, ptPoolPa, kPtPoolPages,
                                gpuInfo.va_bits, gpuInfo.pa_bits)) {
            IOLog("NativeMtkMali: LPAE page-table init failed\n");
            powerDownHardware();
            freeDmaBuffers();
            unmapAllMmio();
            return false;
        }
        maliCacheClean(nullptr, ptPoolPa, static_cast<uint64_t>(kPtPoolPages) * MALI_PAGE_SIZE);

        rc = mtk_mali_mmu_enable_as(&hwOps, 0u, &lpaeTable, false);
        if (rc != MTK_MALI_OK) {
            IOLog("NativeMtkMali: AS0 LPAE MMU enable failed (rc=%d)\n", rc);
            powerDownHardware();
            freeDmaBuffers();
            unmapAllMmio();
            return false;
        }
        mmuActive = true;

        rc = mtk_mali_run_write_value_selftest(&hwOps, 0u, selfTestJs, &lpaeTable,
                                               selfTestVa, selfTestPa, kSelfTestIova,
                                               gpuInfo.shader_present, &selfTestRes);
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
            IOLog("NativeMtkMali: JS%u WRITE_VALUE self-test PASS "
                  "(magic=0x%016llx cycles=%llu elapsed=%llu us)\n",
                  selfTestJs,
                  static_cast<unsigned long long>(selfTestRes.observed_magic),
                  static_cast<unsigned long long>(selfTestRes.observed_cycles),
                  static_cast<unsigned long long>(selfTestRes.elapsed_us));
        } else {
            IOLog("NativeMtkMali: JS%u WRITE_VALUE self-test FAIL rc=%d "
                  "job_raw=0x%x mmu_raw=0x%x js_sta=0x%x as_flt=0x%x@0x%llx "
                  "j1=0x%x j2=0x%x magic=0x%016llx cycles=%llu\n",
                  selfTestJs, rc,
                  selfTestRes.job_rawstat, selfTestRes.mmu_rawstat,
                  selfTestRes.js_status, selfTestRes.as_fault_status,
                  static_cast<unsigned long long>(selfTestRes.as_fault_address),
                  selfTestRes.job1_status, selfTestRes.job2_status,
                  static_cast<unsigned long long>(selfTestRes.observed_magic),
                  static_cast<unsigned long long>(selfTestRes.observed_cycles));
        }
    } else if (diagEnabled) {
        IOLog("NativeMtkMali: selftest skipped via mtk-mali-selftest=0\n");
    }

    // Phase-1 leaves GPU powered down cleanly after probe+selftest so idle
    // power/thermals stay minimal while retaining all verified IORegistry telemetry.
    powerDownHardware();
    freeDmaBuffers();

    publishProperties();
    registerService();
    native_mtk_mali_stage = 6u;
    native_mtk_mali_stats[0] = 6u;
    return true;
}

void NativeMtkMaliService::stop(IOService *provider) {
    powerDownHardware();
    freeDmaBuffers();
    unmapAllMmio();
    super::stop(provider);
}

void NativeMtkMaliService::free(void) {
    powerDownHardware();
    freeDmaBuffers();
    unmapAllMmio();
    super::free();
}

extern "C" IOService *native_mtk_mali_allocate(void) {
    return new NativeMtkMaliService;
}
