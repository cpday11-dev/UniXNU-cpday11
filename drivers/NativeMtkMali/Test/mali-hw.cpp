// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host C++20 (+ ASan/UBSan) hardware-register and LPAE MMU / Valhall JM
// WRITE_VALUE execution simulator for Coolpad CPDAY11 NativeMtkMali.
//
// Exercises:
//   1. MT6358/MT6366 coupled VSRAM_GPU + VGPU regulator ramp & <=100 mV spread
//      safety invariant,
//   2. SPM MFG0 -> MFG1 (4-stage INFRACFG_AO reverse bus-prot release on ON,
//      forward bus-prot assert on OFF) -> MFG2 -> MFG3 ordering,
//   3. APMIXEDSYS MFGPLL 390 MHz exact integer PCW/POSDIV + TOPCKGEN CLK_CFG_4
//      + MFGCFG BG3D/AXI/Q-channel/GPM bridge init,
//   4. Mali-G57 MC2 (0x9093 r0p1) soft-reset, hard-reset fallback, feature
//      probe, quirks (SC_VAR_ALGORITHM, IDVS_GROUP_SIZE, COHERENCY_NONE), and
//      L2 -> SHADER -> TILER core power-on/off,
//   5. ARMv8 64-bit LPAE (AARCH64_4K) 4-level (48b VA) and 3-level (39b VA)
//      page-table mapping, software walk, MAIR->MEMATTR translation, AS_LOCKADDR
//      encoding, and hardware MMU translation during live job execution,
//   6. Valhall v9 JM JS1 & JS2 chained WRITE_VALUE (IMMEDIATE_64 + CYCLE_COUNTER)
//      self-test execution through the simulated LPAE MMU into physical RAM,
//   7. Negative tests: QEMU 0xFFFFFFFF absent-HW guard (0 MMIO writes),
//      unmapped IOVA MMU fault handling, and full power-off + re-power-on cycle.

#include "../MtkMaliAbi.h"
#include "../MtkMaliHw.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

static constexpr uint64_t kSimRamBase = UINT64_C(0x140000000);
static constexpr size_t kSimRamPages = 64u;
static constexpr size_t kSimRamBytes = kSimRamPages * static_cast<size_t>(MALI_PAGE_SIZE);

struct FakeMt6789Mali {
    bool qemuAbsent = false;
    bool forceSoftResetTimeout = false;
    bool injectUnmappedTarget = false;
    uint32_t failSpmMfgMask = 0u;
    uint32_t injectHangJsMask = 0u;
    uint32_t hardStopCount = 0u;
    uint32_t cleanInvCacheCount = 0u;
    uint32_t vaBitsHw = 48u;
    uint32_t paBitsHw = 40u;

    uint64_t clockUs = 1000u;
    uint64_t gpuCycles = 50000u;
    bool cycleCounterRunning = false;

    // Physical DRAM backing for PT pool + DMA self-test buffer.
    alignas(4096) uint8_t ram[kSimRamBytes] = {};

    // PMIC registers (MT6358/MT6366).
    uint16_t pmicVsramCon0 = 0x0000u;
    uint16_t pmicVsramVsel = 0x000Au;  // 562.5 mV initially (forces stepped ramp!)
    uint16_t pmicVgpuCon0  = 0x0000u;
    uint16_t pmicVgpuVsel  = 0x000Au;  // 562.5 mV initially
    uint32_t pmicWriteCount = 0u;

    // Clock / SPM / INFRACFG / MFGCFG registers.
    uint32_t topClkCfg4 = MTK_TOP_MFG_REF_PDN_BIT;  // Initially gated on ref clk.
    uint32_t topUpdateCount = 0u;
    uint32_t apmixedMainPllCon0 = MTK_PLL_CON0_EN;
    uint32_t apmixedMfgPllCon0 = 0u;
    uint32_t apmixedMfgPllCon1 = 0u;
    uint32_t apmixedMfgPllPwr = MTK_PLL_ISO_EN;

    uint32_t spmPwrStatus = (1u << 21);  // DISP always on in real boot.
    uint32_t spmPwrStatus2nd = (1u << 21);
    uint32_t spmMfgCon[4] = {
        MTK_SPM_PWR_ISO | MTK_SPM_PWR_CLK_DIS | MTK_SPM_SRAM_PDN | MTK_SPM_SRAM_PDN_ACK,
        MTK_SPM_PWR_ISO | MTK_SPM_PWR_CLK_DIS | MTK_SPM_SRAM_PDN | MTK_SPM_SRAM_PDN_ACK,
        MTK_SPM_PWR_ISO | MTK_SPM_PWR_CLK_DIS | MTK_SPM_SRAM_PDN | MTK_SPM_SRAM_PDN_ACK,
        MTK_SPM_PWR_ISO | MTK_SPM_PWR_CLK_DIS | MTK_SPM_SRAM_PDN | MTK_SPM_SRAM_PDN_ACK,
    };

    // Bus-prot active masks per status register (all 4 MFG1 stages asserted at reset).
    uint32_t infraSta258 = 0x00200000u;
    uint32_t infraSta228 = 0x00600000u;
    uint32_t infraSta724 = 0x000000E0u;
    std::vector<uint32_t> bpClrOrder;
    std::vector<uint32_t> bpSetOrder;

    // MFGCFG registers (reset whenever MFG1 is powered off).
    uint32_t mfgCgCon = MTK_MFGCFG_CG_BG3D;
    uint32_t mfgAsyncCon = 0u;
    uint32_t mfgAsyncCon1 = 0u;
    uint32_t mfgGlobalCon = MTK_MFGCFG_GLOBAL_FREE_RUN_CLR;
    uint32_t mfgQchannelCon = 0u;
    uint32_t mfgI2mProt00 = 0u;

    // Mali-G57 MC2 registers.
    uint32_t gpuIntRawstat = 0u;
    uint32_t gpuIntMask = 0u;
    uint32_t gpuShaderCfg = 0u;
    uint32_t gpuJmCfg = 0u;
    uint32_t gpuCoherencyEn = 0u;
    uint32_t l2Ready = 0u;
    uint32_t shaderReady = 0u;
    uint32_t tilerReady = 0u;
    uint32_t softResetCount = 0u;
    uint32_t hardResetCount = 0u;

    uint32_t jobIntRawstat = 0u;
    uint32_t jobIntMask = 0u;
    uint64_t jsHeadNext[3] = {};
    uint64_t jsAffinityNext[3] = {};
    uint32_t jsConfigNext[3] = {};
    uint32_t jsStatus[3] = {};

    uint32_t mmuIntRawstat = 0u;
    uint32_t mmuIntMask = 0u;
    uint64_t asTranstab[8] = {};
    uint64_t asMemattr[8] = {};
    uint64_t asTranscfg[8] = {};
    uint64_t asLockAddr[8] = {};
    uint32_t asFaultStatus[8] = {};
    uint64_t asFaultAddr[8] = {};
    uint32_t mmuUpdateCount = 0u;
    uint32_t mmuFlushPtCount = 0u;

    uint32_t totalMmioWrites = 0u;

    bool mfg1Active() const {
        const bool m1 = ((spmPwrStatus & MTK_SPM_STA_MFG1) != 0u) &&
                        ((spmMfgCon[1] & MTK_SPM_SRAM_PDN_ACK) == 0u);
        const bool bpClear = ((infraSta258 & 0x00200000u) == 0u) &&
                             ((infraSta228 & 0x00600000u) == 0u) &&
                             ((infraSta724 & 0x000000E0u) == 0u);
        return m1 && bpClear;
    }

    uint8_t *ramPtr(uint64_t pa, size_t len) {
        if (pa < kSimRamBase || (pa - kSimRamBase) + len > kSimRamBytes) {
            return nullptr;
        }
        return ram + (pa - kSimRamBase);
    }

    // Hardware ARMv8 64-bit LPAE Stage-1 page-table walker on AS `as`.
    bool hwMmuTranslate(uint32_t as, uint64_t iova, bool isWrite, uint64_t *outPa) {
        const uint64_t cfg = asTranscfg[as];
        if ((cfg & 0xFu) != MALI_AS_TRANSCFG_ADRMODE_AARCH64_4K) {
            return false;
        }
        const uint32_t ina = static_cast<uint32_t>((cfg >> 6) & 0xFFu);
        const uint32_t ias = 55u - ina;
        if (ias < 32u || ias > 48u || (iova >> ias) != 0u) {
            return false;
        }
        const uint32_t startLvl = (ias > 39u) ? 0u : 1u;
        uint64_t tablePa = asTranstab[as] & MALI_PTE_ADDR_MASK;
        for (uint32_t lvl = startLvl; lvl < 3u; ++lvl) {
            uint8_t *tblBytes = ramPtr(tablePa, static_cast<size_t>(MALI_PAGE_SIZE));
            if (!tblBytes) {
                return false;
            }
            const uint32_t idx = static_cast<uint32_t>((iova >> mtk_mali_lpae_level_shift(lvl)) & 0x1FFu);
            uint64_t entry = 0u;
            memcpy(&entry, tblBytes + idx * 8u, sizeof(entry));
            if ((entry & MALI_PTE_TYPE_MASK) != MALI_PTE_TYPE_TABLE) {
                return false;
            }
            tablePa = entry & MALI_PTE_ADDR_MASK;
        }
        uint8_t *l3Bytes = ramPtr(tablePa, static_cast<size_t>(MALI_PAGE_SIZE));
        if (!l3Bytes) {
            return false;
        }
        const uint32_t l3Idx = static_cast<uint32_t>((iova >> MALI_PAGE_SHIFT) & 0x1FFu);
        uint64_t pte = 0u;
        memcpy(&pte, l3Bytes + l3Idx * 8u, sizeof(pte));
        if ((pte & MALI_PTE_TYPE_MASK) != MALI_PTE_TYPE_PAGE || (pte & MALI_PTE_AF) == 0u) {
            return false;
        }
        if (isWrite && (pte & MALI_PTE_AP_RDONLY) != 0u) {
            return false;
        }
        *outPa = (pte & MALI_PTE_ADDR_MASK) | (iova & MALI_PAGE_MASK);
        return true;
    }

    // Execute Valhall v9 Job Chain on JS0, JS1, or JS2 through hardware LPAE MMU!
    void hwExecuteJs(uint32_t js) {
        assert(js <= 2u);
        assert((l2Ready == 0x1u) && (shaderReady == 0x3u) && (tilerReady == 0x1u));
        if ((injectHangJsMask & (UINT32_C(1) << js)) != 0u) {
            jsStatus[js] = MALI_JS_STATUS_ACTIVE;
            gpuCycles += 500u;
            return;
        }
        const uint32_t as = jsConfigNext[js] & 0xFu;
        uint64_t curIova = jsHeadNext[js];
        uint16_t completedIdx = 0u;

        while (curIova != 0u) {
            // Valhall v9 requires 128-byte job alignment.
            assert((curIova & (MALI_V9_JOB_ALIGN - 1u)) == 0u);
            uint64_t jobPa = 0u;
            if (!hwMmuTranslate(as, curIova, true, &jobPa)) {
                asFaultStatus[as] = 0x000002C3u;  // TRANSLATION_FAULT_3 READ
                asFaultAddr[as] = curIova;
                mmuIntRawstat |= (1u << as);
                jsStatus[js] = 0x42u;  // JOB_READ_FAULT
                jobIntRawstat |= MALI_JOB_INT_ERR(js);
                return;
            }
            uint8_t *jobPtr = ramPtr(jobPa, sizeof(MtkMaliV9WriteValueJob));
            assert(jobPtr != nullptr);
            MtkMaliV9WriteValueJob desc;
            memcpy(&desc, jobPtr, sizeof(desc));

            // Validate Valhall v9 Job Header encoding.
            assert((desc.flags_and_index & 1u) == 0u);  // v9 has no is_64b bit at 4:0
            const uint32_t jobType = (desc.flags_and_index >> 1) & 0x7Fu;
            const uint16_t jobIdx = static_cast<uint16_t>(desc.flags_and_index >> 16);
            const uint16_t dep1 = static_cast<uint16_t>(desc.dependencies & 0xFFFFu);
            assert(jobType == MALI_V9_JOB_TYPE_WRITE_VALUE);
            assert(jobIdx != 0u);
            if (dep1 != 0u) {
                assert(dep1 == completedIdx);
            }

            uint64_t targetIova = desc.address;
            if (injectUnmappedTarget) {
                targetIova = UINT64_C(0x0000000020000000);  // Deliberately unmapped!
            }
            uint64_t dstPa = 0u;
            if (!hwMmuTranslate(as, targetIova, true, &dstPa)) {
                asFaultStatus[as] = 0x000003C3u;  // TRANSLATION_FAULT_3 WRITE
                asFaultAddr[as] = targetIova;
                mmuIntRawstat |= (1u << as);
                jsStatus[js] = 0x43u;  // JOB_WRITE_FAULT
                jobIntRawstat |= MALI_JOB_INT_ERR(js);
                return;
            }
            uint8_t *dstPtr = ramPtr(dstPa, sizeof(uint64_t));
            assert(dstPtr != nullptr);

            uint64_t outVal = 0u;
            if (desc.write_type == MALI_V9_WRITE_VALUE_IMM_64) {
                outVal = desc.immediate_value;
            } else if (desc.write_type == MALI_V9_WRITE_VALUE_CYCLES) {
                gpuCycles += 1337u;
                outVal = cycleCounterRunning ? gpuCycles : 0u;
            } else if (desc.write_type == MALI_V9_WRITE_VALUE_ZERO) {
                outVal = 0u;
            } else {
                assert(false && "unexpected write_type in self-test");
            }
            memcpy(dstPtr, &outVal, sizeof(outVal));

            desc.exception_status = MALI_EXCEPTION_DONE;
            memcpy(jobPtr, &desc, sizeof(desc));
            completedIdx = jobIdx;
            curIova = desc.next;
        }

        jsStatus[js] = MALI_EXCEPTION_DONE;
        jobIntRawstat |= MALI_JOB_INT_DONE(js);
    }
};

static uint32_t simRead32(void *raw, uint32_t region, uint32_t off) {
    FakeMt6789Mali *s = static_cast<FakeMt6789Mali *>(raw);
    if (s->qemuAbsent) {
        return UINT32_C(0xFFFFFFFF);
    }
    switch (region) {
        case MTK_MALI_REG_TOPCKGEN:
            if (off == MTK_TOP_CLK_CFG_4) return s->topClkCfg4;
            return 0u;
        case MTK_MALI_REG_INFRACFG_AO:
            if (off == 0x258u) return s->infraSta258;
            if (off == 0x228u) return s->infraSta228;
            if (off == 0x724u) return s->infraSta724;
            return 0u;
        case MTK_MALI_REG_SPM:
            if (off == MTK_SPM_PWR_STATUS) return s->spmPwrStatus;
            if (off == MTK_SPM_PWR_STATUS_2ND) return s->spmPwrStatus2nd;
            if (off == MTK_SPM_MFG0_PWR_CON) return s->spmMfgCon[0];
            if (off == MTK_SPM_MFG1_PWR_CON) return s->spmMfgCon[1];
            if (off == MTK_SPM_MFG2_PWR_CON) return s->spmMfgCon[2];
            if (off == MTK_SPM_MFG3_PWR_CON) return s->spmMfgCon[3];
            return 0u;
        case MTK_MALI_REG_APMIXEDSYS:
            if (off == MTK_APMIXED_MAINPLL_CON0) return s->apmixedMainPllCon0;
            if (off == MTK_APMIXED_MFGPLL_CON0) return s->apmixedMfgPllCon0;
            if (off == MTK_APMIXED_MFGPLL_CON1) return s->apmixedMfgPllCon1;
            if (off == MTK_APMIXED_MFGPLL_PWR_CON0) return s->apmixedMfgPllPwr;
            return 0u;
        case MTK_MALI_REG_MFGCFG:
            assert(s->mfg1Active() && "MFGCFG read while MFG1 is off or bus-protected!");
            if (off == MTK_MFGCFG_CG_CON) return s->mfgCgCon;
            if (off == MTK_MFGCFG_ASYNC_CON) return s->mfgAsyncCon;
            if (off == MTK_MFGCFG_ASYNC_CON_1) return s->mfgAsyncCon1;
            if (off == MTK_MFGCFG_GLOBAL_CON) return s->mfgGlobalCon;
            if (off == MTK_MFGCFG_QCHANNEL_CON) return s->mfgQchannelCon;
            if (off == MTK_MFGCFG_I2M_PROT_CFG_00) return s->mfgI2mProt00;
            return 0u;
        case MTK_MALI_REG_GPU:
            assert(s->mfg1Active() && (s->mfgCgCon & MTK_MFGCFG_CG_BG3D) == 0u &&
                   "GPU read before MFG1/BG3D clock ungate!");
            switch (off) {
                case MALI_GPU_ID: return 0x90930010u;  // Mali-G57 MC2 r0p1
                case MALI_GPU_L2_FEATURES: return 0x07120206u;
                case MALI_GPU_CORE_FEATURES: return 0x00000000u;
                case MALI_GPU_TILER_FEATURES: return 0x00000809u;
                case MALI_GPU_MEM_FEATURES: return 0x00000001u;
                case MALI_GPU_MMU_FEATURES: return (s->paBitsHw << 8) | s->vaBitsHw;
                case MALI_GPU_AS_PRESENT: return 0x000000FFu;
                case MALI_GPU_JS_PRESENT: return 0x00000007u;
                case MALI_GPU_INT_RAWSTAT: return s->gpuIntRawstat;
                case MALI_GPU_INT_MASK: return s->gpuIntMask;
                case MALI_GPU_INT_STAT: return s->gpuIntRawstat & s->gpuIntMask;
                case MALI_GPU_CYCLE_COUNT_LO: return static_cast<uint32_t>(s->gpuCycles);
                case MALI_GPU_CYCLE_COUNT_HI: return static_cast<uint32_t>(s->gpuCycles >> 32);
                case MALI_GPU_THREAD_MAX_THREADS: return 0x00000180u;
                case MALI_GPU_THREAD_MAX_WG_SIZE: return 0x00000180u;
                case MALI_GPU_SHADER_PRESENT_LO: return 0x00000003u;  // MC2: 2 shader cores
                case MALI_GPU_SHADER_PRESENT_HI: return 0u;
                case MALI_GPU_TILER_PRESENT_LO: return 0x00000001u;
                case MALI_GPU_TILER_PRESENT_HI: return 0u;
                case MALI_GPU_L2_PRESENT_LO: return 0x00000001u;
                case MALI_GPU_L2_PRESENT_HI: return 0u;
                case MALI_GPU_STACK_PRESENT_LO: return 0x00000001u;
                case MALI_GPU_STACK_PRESENT_HI: return 0u;
                case MALI_SHADER_READY_LO: return s->shaderReady;
                case MALI_TILER_READY_LO: return s->tilerReady;
                case MALI_L2_READY_LO: return s->l2Ready;
                case MALI_SHADER_PWRTRANS_LO:
                case MALI_TILER_PWRTRANS_LO:
                case MALI_L2_PWRTRANS_LO: return 0u;
                case MALI_GPU_COHERENCY_FEATURES: return 0x00000001u;
                case MALI_GPU_COHERENCY_ENABLE: return s->gpuCoherencyEn;
                case MALI_GPU_JM_CONFIG: return s->gpuJmCfg;
                case MALI_GPU_SHADER_CONFIG: return s->gpuShaderCfg;
                case MALI_JOB_INT_RAWSTAT: return s->jobIntRawstat;
                case MALI_JOB_INT_MASK: return s->jobIntMask;
                case MALI_MMU_INT_RAWSTAT: return s->mmuIntRawstat;
                case MALI_MMU_INT_MASK: return s->mmuIntMask;
                default:
                    if (off >= MALI_JS_BASE && off < MALI_JS_BASE + 3u * MALI_JS_STRIDE) {
                        const uint32_t js = (off - MALI_JS_BASE) / MALI_JS_STRIDE;
                        const uint32_t rel = (off - MALI_JS_BASE) % MALI_JS_STRIDE;
                        if (rel == 0x24u) return s->jsStatus[js];
                    }
                    if (off >= MALI_MMU_BASE && off < MALI_MMU_BASE + 8u * 0x40u) {
                        const uint32_t as = (off - MALI_MMU_BASE) >> 6;
                        const uint32_t rel = (off - MALI_MMU_BASE) & 0x3Fu;
                        if (rel == 0x1Cu) return s->asFaultStatus[as];
                        if (rel == 0x20u) return static_cast<uint32_t>(s->asFaultAddr[as]);
                        if (rel == 0x24u) return static_cast<uint32_t>(s->asFaultAddr[as] >> 32);
                        if (rel == 0x28u) return 0u;  // AS_STATUS: never busy
                    }
                    return 0u;
            }
        default:
            return UINT32_C(0xFFFFFFFF);
    }
}

static void simWrite32(void *raw, uint32_t region, uint32_t off, uint32_t val) {
    FakeMt6789Mali *s = static_cast<FakeMt6789Mali *>(raw);
    ++s->totalMmioWrites;
    assert(!s->qemuAbsent && "QEMU guard failed: wrote MMIO on absent hardware!");

    switch (region) {
        case MTK_MALI_REG_TOPCKGEN:
            if (off == MTK_TOP_CLK_CFG_4_SET) s->topClkCfg4 |= val;
            else if (off == MTK_TOP_CLK_CFG_4_CLR) s->topClkCfg4 &= ~val;
            else if (off == MTK_TOP_CLK_CFG_UPDATE) ++s->topUpdateCount;
            break;
        case MTK_MALI_REG_INFRACFG_AO:
            if (off == 0x2ACu) { s->infraSta258 &= ~val; s->bpClrOrder.push_back(val); }
            else if (off == 0x2A4u) { s->infraSta228 &= ~val; s->bpClrOrder.push_back(val); }
            else if (off == 0x718u) { s->infraSta724 &= ~val; s->bpClrOrder.push_back(val); }
            else if (off == 0x2A8u) { s->infraSta258 |= val; s->bpSetOrder.push_back(val); }
            else if (off == 0x2A0u) { s->infraSta228 |= val; s->bpSetOrder.push_back(val); }
            else if (off == 0x714u) { s->infraSta724 |= val; s->bpSetOrder.push_back(val); }
            break;
        case MTK_MALI_REG_SPM: {
            int idx = -1;
            uint32_t staBit = 0u;
            if (off == MTK_SPM_MFG0_PWR_CON) { idx = 0; staBit = MTK_SPM_STA_MFG0; }
            else if (off == MTK_SPM_MFG1_PWR_CON) { idx = 1; staBit = MTK_SPM_STA_MFG1; }
            else if (off == MTK_SPM_MFG2_PWR_CON) { idx = 2; staBit = MTK_SPM_STA_MFG2; }
            else if (off == MTK_SPM_MFG3_PWR_CON) { idx = 3; staBit = MTK_SPM_STA_MFG3; }
            if (idx >= 0) {
                // Enforce PMIC + parent-domain power ordering on power-on!
                if ((val & MTK_SPM_PWR_ON) != 0u) {
                    if (idx == 0) {
                        assert((s->pmicVsramCon0 & MT6358_REG_EN_BIT) != 0u);
                    } else if (idx == 1) {
                        assert((s->pmicVgpuCon0 & MT6358_REG_EN_BIT) != 0u);
                        assert((s->spmPwrStatus & MTK_SPM_STA_MFG0) != 0u);
                    } else {
                        assert((s->spmPwrStatus & MTK_SPM_STA_MFG1) != 0u);
                    }
                }
                const bool sramOff = (val & MTK_SPM_SRAM_PDN) != 0u;
                s->spmMfgCon[idx] = (val & ~MTK_SPM_SRAM_PDN_ACK) |
                                    (sramOff ? MTK_SPM_SRAM_PDN_ACK : 0u);
                if ((val & (MTK_SPM_PWR_ON | MTK_SPM_PWR_ON_2ND)) ==
                    (MTK_SPM_PWR_ON | MTK_SPM_PWR_ON_2ND)) {
                    if ((s->failSpmMfgMask & (UINT32_C(1) << idx)) == 0u) {
                        s->spmPwrStatus |= staBit;
                        s->spmPwrStatus2nd |= staBit;
                    }
                } else if ((val & (MTK_SPM_PWR_ON | MTK_SPM_PWR_ON_2ND)) == 0u) {
                    s->spmPwrStatus &= ~staBit;
                    s->spmPwrStatus2nd &= ~staBit;
                    if (idx == 1) {
                        // MFG1 power-off resets MFG_TOP_CONFIG registers!
                        s->mfgCgCon = MTK_MFGCFG_CG_BG3D;
                        s->mfgAsyncCon = 0u;
                        s->mfgAsyncCon1 = 0u;
                        s->mfgGlobalCon = MTK_MFGCFG_GLOBAL_FREE_RUN_CLR;
                        s->mfgQchannelCon = 0u;
                        s->mfgI2mProt00 = 0u;
                    }
                }
            }
            break;
        }
        case MTK_MALI_REG_APMIXEDSYS:
            if (off == MTK_APMIXED_MFGPLL_CON0) s->apmixedMfgPllCon0 = val;
            else if (off == MTK_APMIXED_MFGPLL_CON1) s->apmixedMfgPllCon1 = val;
            else if (off == MTK_APMIXED_MFGPLL_PWR_CON0) s->apmixedMfgPllPwr = val;
            break;
        case MTK_MALI_REG_MFGCFG:
            assert(s->mfg1Active() && "MFGCFG write while MFG1 is off or bus-protected!");
            if (off == MTK_MFGCFG_CG_SET) s->mfgCgCon |= val;
            else if (off == MTK_MFGCFG_CG_CLR) s->mfgCgCon &= ~val;
            else if (off == MTK_MFGCFG_ASYNC_CON) s->mfgAsyncCon = val;
            else if (off == MTK_MFGCFG_ASYNC_CON_1) s->mfgAsyncCon1 = val;
            else if (off == MTK_MFGCFG_GLOBAL_CON) s->mfgGlobalCon = val;
            else if (off == MTK_MFGCFG_QCHANNEL_CON) s->mfgQchannelCon = val;
            else if (off == MTK_MFGCFG_I2M_PROT_CFG_00) s->mfgI2mProt00 = val;
            break;
        case MTK_MALI_REG_GPU:
            assert(s->mfg1Active() && (s->mfgCgCon & MTK_MFGCFG_CG_BG3D) == 0u);
            switch (off) {
                case MALI_GPU_INT_CLEAR: s->gpuIntRawstat &= ~val; break;
                case MALI_GPU_INT_MASK: s->gpuIntMask = val; break;
                case MALI_GPU_CMD:
                    if (val == MALI_GPU_CMD_SOFT_RESET) {
                        ++s->softResetCount;
                        if (!s->forceSoftResetTimeout) {
                            s->gpuIntRawstat |= MALI_GPU_IRQ_RESET_COMPLETED;
                            s->l2Ready = 0u;
                            s->shaderReady = 0u;
                            s->tilerReady = 0u;
                            s->gpuShaderCfg = 0u;
                            s->gpuJmCfg = 0u;
                            s->gpuCoherencyEn = 0u;
                            for (uint32_t j = 0u; j < 3u; ++j) s->jsStatus[j] = 0u;
                            for (uint32_t a = 0u; a < 8u; ++a) {
                                s->asTranstab[a] = 0u;
                                s->asTranscfg[a] = MALI_AS_TRANSCFG_ADRMODE_UNMAPPED;
                            }
                        }
                    } else if (val == MALI_GPU_CMD_HARD_RESET) {
                        ++s->hardResetCount;
                        s->gpuIntRawstat |= MALI_GPU_IRQ_RESET_COMPLETED;
                        s->l2Ready = 0u;
                        s->shaderReady = 0u;
                        s->tilerReady = 0u;
                        s->gpuShaderCfg = 0u;
                        s->gpuJmCfg = 0u;
                        s->gpuCoherencyEn = 0u;
                        for (uint32_t j = 0u; j < 3u; ++j) s->jsStatus[j] = 0u;
                        for (uint32_t a = 0u; a < 8u; ++a) {
                            s->asTranstab[a] = 0u;
                            s->asTranscfg[a] = MALI_AS_TRANSCFG_ADRMODE_UNMAPPED;
                        }
                    } else if (val == MALI_GPU_CMD_CYCLE_COUNT_START) {
                        s->cycleCounterRunning = true;
                    } else if (val == MALI_GPU_CMD_CYCLE_COUNT_STOP) {
                        s->cycleCounterRunning = false;
                    } else if (val == MALI_GPU_CMD_CLEAN_INV_CACHES) {
                        ++s->cleanInvCacheCount;
                        s->gpuIntRawstat |= MALI_GPU_IRQ_CLEAN_CACHES_DONE;
                    }
                    break;
                case MALI_L2_PWRON_LO: s->l2Ready |= val; break;
                case MALI_SHADER_PWRON_LO: s->shaderReady |= val; break;
                case MALI_TILER_PWRON_LO: s->tilerReady |= val; break;
                case MALI_L2_PWROFF_LO: s->l2Ready &= ~val; break;
                case MALI_SHADER_PWROFF_LO: s->shaderReady &= ~val; break;
                case MALI_TILER_PWROFF_LO: s->tilerReady &= ~val; break;
                case MALI_GPU_COHERENCY_ENABLE: s->gpuCoherencyEn = val; break;
                case MALI_GPU_JM_CONFIG: s->gpuJmCfg = val; break;
                case MALI_GPU_SHADER_CONFIG: s->gpuShaderCfg = val; break;
                case MALI_JOB_INT_CLEAR: s->jobIntRawstat &= ~val; break;
                case MALI_JOB_INT_MASK: s->jobIntMask = val; break;
                case MALI_MMU_INT_CLEAR: s->mmuIntRawstat &= ~val; break;
                case MALI_MMU_INT_MASK: s->mmuIntMask = val; break;
                default:
                    if (off >= MALI_JS_BASE && off < MALI_JS_BASE + 3u * MALI_JS_STRIDE) {
                        const uint32_t js = (off - MALI_JS_BASE) / MALI_JS_STRIDE;
                        const uint32_t rel = (off - MALI_JS_BASE) % MALI_JS_STRIDE;
                        if (rel == 0x40u) {
                            s->jsHeadNext[js] = (s->jsHeadNext[js] & UINT64_C(0xFFFFFFFF00000000)) | val;
                        } else if (rel == 0x44u) {
                            s->jsHeadNext[js] = (s->jsHeadNext[js] & UINT64_C(0xFFFFFFFF)) |
                                                (static_cast<uint64_t>(val) << 32);
                        } else if (rel == 0x50u) {
                            s->jsAffinityNext[js] =
                                (s->jsAffinityNext[js] & UINT64_C(0xFFFFFFFF00000000)) | val;
                        } else if (rel == 0x54u) {
                            s->jsAffinityNext[js] =
                                (s->jsAffinityNext[js] & UINT64_C(0xFFFFFFFF)) |
                                (static_cast<uint64_t>(val) << 32);
                        } else if (rel == 0x20u && val == MALI_JS_COMMAND_HARD_STOP) {
                            ++s->hardStopCount;
                            s->jsStatus[js] = 0x04u;  // STOPPED
                        } else if (rel == 0x58u) {
                            s->jsConfigNext[js] = val;
                        } else if (rel == 0x60u && val == MALI_JS_COMMAND_START) {
                            s->hwExecuteJs(js);
                        }
                    } else if (off >= MALI_MMU_BASE && off < MALI_MMU_BASE + 8u * 0x40u) {
                        const uint32_t as = (off - MALI_MMU_BASE) >> 6;
                        const uint32_t rel = (off - MALI_MMU_BASE) & 0x3Fu;
                        if (rel == 0x00u) {
                            s->asTranstab[as] = (s->asTranstab[as] & UINT64_C(0xFFFFFFFF00000000)) | val;
                        } else if (rel == 0x04u) {
                            s->asTranstab[as] = (s->asTranstab[as] & UINT64_C(0xFFFFFFFF)) |
                                                (static_cast<uint64_t>(val) << 32);
                        } else if (rel == 0x08u) {
                            s->asMemattr[as] = (s->asMemattr[as] & UINT64_C(0xFFFFFFFF00000000)) | val;
                        } else if (rel == 0x0Cu) {
                            s->asMemattr[as] = (s->asMemattr[as] & UINT64_C(0xFFFFFFFF)) |
                                                (static_cast<uint64_t>(val) << 32);
                        } else if (rel == 0x10u) {
                            s->asLockAddr[as] = (s->asLockAddr[as] & UINT64_C(0xFFFFFFFF00000000)) | val;
                        } else if (rel == 0x14u) {
                            s->asLockAddr[as] = (s->asLockAddr[as] & UINT64_C(0xFFFFFFFF)) |
                                                (static_cast<uint64_t>(val) << 32);
                        } else if (rel == 0x30u) {
                            s->asTranscfg[as] = (s->asTranscfg[as] & UINT64_C(0xFFFFFFFF00000000)) | val;
                        } else if (rel == 0x34u) {
                            s->asTranscfg[as] = (s->asTranscfg[as] & UINT64_C(0xFFFFFFFF)) |
                                                (static_cast<uint64_t>(val) << 32);
                        } else if (rel == 0x18u) {
                            if (val == MALI_AS_COMMAND_UPDATE) ++s->mmuUpdateCount;
                            else if (val == MALI_AS_COMMAND_FLUSH_PT) ++s->mmuFlushPtCount;
                        }
                    }
                    break;
            }
            break;
        default:
            break;
    }
}

static bool simPmicRead16(void *raw, uint16_t reg, uint16_t *outVal) {
    FakeMt6789Mali *s = static_cast<FakeMt6789Mali *>(raw);
    if (s->qemuAbsent) {
        return false;
    }
    switch (reg) {
        case MT6358_LDO_VSRAM_GPU_CON0: *outVal = s->pmicVsramCon0; return true;
        case MT6358_LDO_VSRAM_GPU_DBG1: *outVal = (s->pmicVsramCon0 & 1u); return true;
        case MT6358_LDO_VSRAM_CON3: *outVal = s->pmicVsramVsel; return true;
        case MT6358_BUCK_VGPU_CON0: *outVal = s->pmicVgpuCon0; return true;
        case MT6358_BUCK_VGPU_DBG1: *outVal = (s->pmicVgpuCon0 & 1u); return true;
        case MT6358_BUCK_VGPU_ELR0: *outVal = s->pmicVgpuVsel; return true;
        default: *outVal = 0u; return true;
    }
}

static bool simPmicWrite16(void *raw, uint16_t reg, uint16_t val) {
    FakeMt6789Mali *s = static_cast<FakeMt6789Mali *>(raw);
    assert(!s->qemuAbsent);
    ++s->pmicWriteCount;
    if (reg == MT6358_LDO_VSRAM_GPU_CON0) s->pmicVsramCon0 = val;
    else if (reg == MT6358_LDO_VSRAM_CON3) s->pmicVsramVsel = val & MT6358_REG_VSEL_MASK;
    else if (reg == MT6358_BUCK_VGPU_CON0) s->pmicVgpuCon0 = val;
    else if (reg == MT6358_BUCK_VGPU_ELR0) s->pmicVgpuVsel = val & MT6358_REG_VSEL_MASK;

    // Enforce MediaTek coupled-regulator safety invariant on EVERY PMIC write!
    const uint32_t vsramUv = mtk_mali_sel_to_uv(s->pmicVsramVsel);
    const uint32_t vgpuUv = mtk_mali_sel_to_uv(s->pmicVgpuVsel);
    assert(vsramUv >= vgpuUv);
    assert((vsramUv - vgpuUv) <= MT6358_GPU_MAX_SPREAD_UV);
    return true;
}

static void simDelayUs(void *raw, uint32_t us) {
    static_cast<FakeMt6789Mali *>(raw)->clockUs += us;
}

static uint64_t simNowUs(void *raw) {
    return static_cast<FakeMt6789Mali *>(raw)->clockUs;
}

static void simNoopCache(void *, uint64_t, uint64_t) {}

static MtkMaliOps makeOps(FakeMt6789Mali *sim) {
    MtkMaliOps ops = {};
    ops.ctx = sim;
    ops.mmio_read32 = &simRead32;
    ops.mmio_write32 = &simWrite32;
    ops.pmic_read16 = &simPmicRead16;
    ops.pmic_write16 = &simPmicWrite16;
    ops.delay_us = &simDelayUs;
    ops.now_us = &simNowUs;
    ops.cache_clean = &simNoopCache;
    ops.cache_invalidate = &simNoopCache;
    return ops;
}

static void testMathAndHelpers() {
    // MFGPLL 390 MHz exact integer math: VCO=1560 MHz, postdiv=4 (idx=2), pcw=0x0F0000.
    uint32_t pcw = 0u, pdIdx = 0u, actual = 0u;
    mtk_mali_calc_mfgpll(MTK_MALI_SAFE_FREQ_HZ, &pcw, &pdIdx, &actual);
    assert(pdIdx == 2u);
    assert(pcw == 0x0F0000u);
    assert(actual == 390000000u);

    // PMIC voltage selector round-trips.
    assert(mtk_mali_uv_to_sel(675000u) == 28u);
    assert(mtk_mali_sel_to_uv(28u) == 675000u);
    assert(mtk_mali_uv_to_sel(775000u) == 44u);
    assert(mtk_mali_sel_to_uv(44u) == 775000u);

    // Exact panfrost_mmu.c:30-70 mair_to_memattr() check:
    // idx0=0x44(NC)->0x4C, idx1=0xFF(WB-RWA)->0x8F/0x9F, idx2=0x04(DEV)->0x4C,
    // idx3=0xF4(outer WB, inner=0x4 has bit2 set -> WB no-alloc)->0x8C/0x9C, idx4..7=0x00->0x4C.
    assert(mtk_mali_mair_to_memattr(MALI_ARM64_MAIR_DEFAULT, false) == UINT64_C(0x4C4C4C4C8C4C8F4C));
    assert(mtk_mali_mair_to_memattr(MALI_ARM64_MAIR_DEFAULT, true)  == UINT64_C(0x4C4C4C4C9C4C9F4C));

    // AS_LOCKADDR encoding checks (min 32 KiB = 14, 2 MiB = 20, full = 63).
    assert(mtk_mali_encode_lockaddr(UINT64_C(0x10000000), MALI_PAGE_SIZE) ==
           (UINT64_C(0x10000000) | 14u));
    assert(mtk_mali_encode_lockaddr(UINT64_C(0x10000000), UINT64_C(0x200000)) ==
           (UINT64_C(0x10000000) | 20u));
    assert(mtk_mali_encode_lockaddr(0u, ~UINT64_C(0)) == 63u);

    // Verify 3-level (39-bit VA) and 4-level (48-bit VA) LPAE page tables.
    for (uint32_t vaBits : {39u, 48u}) {
        alignas(4096) uint64_t pool[8u * MALI_LPAE_ENTRIES_PER_PAGE] = {};
        MtkMaliLpaeTable pt = {};
        assert(mtk_mali_lpae_init(&pt, pool, UINT64_C(0x180000000), 8u, vaBits, 40u));
        assert(pt.start_level == (vaBits > 39u ? 0u : 1u));
        const uint64_t iova = (vaBits == 48u) ? UINT64_C(0x0000123456789000)
                                              : UINT64_C(0x0000001234567000);
        const uint64_t pa = UINT64_C(0x0000001ABCDE0000);
        assert(mtk_mali_lpae_map_page(&pt, iova, pa,
                                      MALI_MAP_READ | MALI_MAP_WRITE | MALI_MAP_NOEXEC));
        uint64_t walkedPa = 0u, walkedPte = 0u;
        assert(mtk_mali_lpae_walk(&pt, iova + 0x208u, &walkedPa, &walkedPte));
        assert(walkedPa == pa + 0x208u);
        assert((walkedPte & (MALI_PTE_AF | MALI_PTE_NG | MALI_PTE_AP_UNPRIV | MALI_PTE_XN)) ==
               (MALI_PTE_AF | MALI_PTE_NG | MALI_PTE_AP_UNPRIV | MALI_PTE_XN));
        assert(mtk_mali_lpae_unmap_page(&pt, iova));
        assert(!mtk_mali_lpae_walk(&pt, iova, &walkedPa, &walkedPte));
    }
    std::printf("[PASS] testMathAndHelpers\n");
}

static void testQemuAbsentGuard() {
    FakeMt6789Mali sim;
    sim.qemuAbsent = true;
    MtkMaliOps ops = makeOps(&sim);
    MtkMaliPmicState pmic = {};
    uint32_t actualHz = 0u;
    assert(!mtk_mali_check_soc_present(&ops));
    assert(mtk_mali_subsystem_power_on(&ops, MTK_MALI_SAFE_FREQ_HZ, &pmic, &actualHz) ==
           MTK_MALI_ERR_NO_HW);
    assert(sim.totalMmioWrites == 0u);
    assert(sim.pmicWriteCount == 0u);
    std::printf("[PASS] testQemuAbsentGuard (0 MMIO/PMIC writes)\n");
}

static void testFullBringupAndWriteValueSelfTest() {
    FakeMt6789Mali sim;
    MtkMaliOps ops = makeOps(&sim);
    MtkMaliPmicState pmic = {};
    uint32_t actualHz = 0u;

    assert(mtk_mali_subsystem_power_on(&ops, MTK_MALI_SAFE_FREQ_HZ, &pmic, &actualHz) ==
           MTK_MALI_OK);
    assert(actualHz == 390000000u);
    assert(pmic.available && pmic.enabled_vsram && pmic.enabled_vgpu);
    assert(pmic.vgpu_uv == 675000u && pmic.vsram_uv == 775000u);

    // Verify exact REVERSE bus-prot release order on MFG1 power-on!
    assert(sim.bpClrOrder.size() == 4u);
    assert(sim.bpClrOrder[0] == 0x00000080u);
    assert(sim.bpClrOrder[1] == 0x00600000u);
    assert(sim.bpClrOrder[2] == 0x00000060u);
    assert(sim.bpClrOrder[3] == 0x00200000u);

    // Verify all 5 mandatory MFGCFG external AXI/Q-channel/GPM bridge regs!
    assert((sim.mfgCgCon & MTK_MFGCFG_CG_BG3D) == 0u);
    assert((sim.mfgAsyncCon & MTK_MFGCFG_ASYNC_CON_CG_MASK) == MTK_MFGCFG_ASYNC_CON_CG_MASK);
    assert((sim.mfgAsyncCon1 & MTK_MFGCFG_ASYNC_CON_1_FAXI_EN) != 0u);
    assert((sim.mfgGlobalCon & MTK_MFGCFG_GLOBAL_FREE_RUN_CLR) == 0u);
    assert((sim.mfgGlobalCon & MTK_MFGCFG_GLOBAL_PWR_CG_FREE) != 0u);
    assert((sim.mfgQchannelCon & MTK_MFGCFG_QCHANNEL_ENABLE) != 0u);
    assert((sim.mfgI2mProt00 & MTK_MFGCFG_I2M_GPM_ENABLE) != 0u);

    // Soft reset + probe + quirks + L2/Shader/Tiler power-up.
    assert(mtk_mali_gpu_soft_reset(&ops) == MTK_MALI_OK);
    assert(sim.softResetCount == 1u && sim.hardResetCount == 0u);

    MtkMaliGpuInfo info = {};
    assert(mtk_mali_gpu_probe_info(&ops, &info) == MTK_MALI_OK);
    assert(info.gpu_id == 0x90930010u);
    assert(info.product_id == 0x9093u && info.major == 0u && info.minor == 1u && info.status == 0u);
    assert(info.shader_present == 0x3u && info.l2_present == 0x1u && info.tiler_present == 0x1u);
    assert(info.va_bits == 48u && info.pa_bits == 40u);

    assert(mtk_mali_gpu_power_on_cores(&ops, &info) == MTK_MALI_OK);
    assert(sim.gpuShaderCfg == MALI_SC_VAR_ALGORITHM);
    assert(sim.gpuJmCfg == MALI_JM_IDVS_GROUP_SIZE_DEFAULT);
    assert(sim.gpuCoherencyEn == MALI_COHERENCY_NONE);
    assert(sim.l2Ready == 0x1u && sim.shaderReady == 0x3u && sim.tilerReady == 0x1u);

    // Setup AS0 ARMv8 LPAE page tables inside simulated physical RAM.
    MtkMaliLpaeTable pt = {};
    uint64_t *ptPoolVa = reinterpret_cast<uint64_t *>(sim.ram);
    const uint64_t ptPoolPa = kSimRamBase;
    uint8_t *dmaVa = sim.ram + (8u * static_cast<size_t>(MALI_PAGE_SIZE));
    const uint64_t dmaPa = kSimRamBase + (8u * MALI_PAGE_SIZE);

    assert(mtk_mali_lpae_init(&pt, ptPoolVa, ptPoolPa, 8u, info.va_bits, info.pa_bits));
    assert(mtk_mali_mmu_enable_as(&ops, 0u, &pt, false) == MTK_MALI_OK);
    assert(sim.asTranstab[0] == ptPoolPa);
    assert(sim.asMemattr[0] == UINT64_C(0x4C4C4C4C8C4C8F4C));
    assert((sim.asTranscfg[0] & 0xFu) == MALI_AS_TRANSCFG_ADRMODE_AARCH64_4K);
    assert(((sim.asTranscfg[0] >> 6) & 0xFFu) == (55u - 48u));

    // Run Valhall v9 chained WRITE_VALUE self-test on BOTH JS1 and JS2!
    for (uint32_t js : {1u, 2u}) {
        MtkMaliSelfTestResult res = {};
        const uint64_t testIova = UINT64_C(0x0000000010000000) + (uint64_t)js * MALI_PAGE_SIZE;
        assert(mtk_mali_run_write_value_selftest(&ops, 0u, js, &pt, dmaVa, dmaPa,
                                                 testIova, info.shader_present, &res) ==
               MTK_MALI_OK);
        assert(res.job1_status == MALI_EXCEPTION_DONE);
        assert(res.job2_status == MALI_EXCEPTION_DONE);
        assert(res.observed_magic == MALI_SELFTEST_MAGIC);
        assert(res.observed_cycles > 50000u);
        assert(!sim.cycleCounterRunning);
    }

    // Negative fault test: unmapped destination IOVA triggers MMU + JOB fault.
    sim.injectUnmappedTarget = true;
    MtkMaliSelfTestResult faultRes = {};
    assert(mtk_mali_run_write_value_selftest(&ops, 0u, 1u, &pt, dmaVa, dmaPa,
                                             UINT64_C(0x0000000010010000),
                                             info.shader_present, &faultRes) ==
           MTK_MALI_ERR_JOB_FAULT);
    assert((faultRes.job_rawstat & MALI_JOB_INT_ERR(1u)) != 0u);
    assert(faultRes.mmu_rawstat == 1u);
    assert(faultRes.as_fault_status == 0x000003C3u);
    assert(faultRes.as_fault_address == UINT64_C(0x0000000020000000));
    sim.injectUnmappedTarget = false;

    // Hard-reset fallback path test (re-power cores afterward so subsequent power-off sees ready=0 cleanly).
    sim.forceSoftResetTimeout = true;
    assert(mtk_mali_gpu_soft_reset(&ops) == MTK_MALI_OK);
    assert(sim.hardResetCount == 1u);
    sim.forceSoftResetTimeout = false;
    assert(mtk_mali_gpu_power_on_cores(&ops, &info) == MTK_MALI_OK);
    assert(mtk_mali_mmu_enable_as(&ops, 0u, &pt, false) == MTK_MALI_OK);

    // Full clean power-down + verify FORWARD bus-prot assertion order & MFG1 reset!
    assert(mtk_mali_mmu_disable_as(&ops, 0u) == MTK_MALI_OK);
    assert(sim.asTranscfg[0] == MALI_AS_TRANSCFG_ADRMODE_UNMAPPED);
    assert(mtk_mali_gpu_power_off_cores(&ops, &info) == MTK_MALI_OK);
    assert(sim.l2Ready == 0u && sim.shaderReady == 0u && sim.tilerReady == 0u);
    assert(mtk_mali_subsystem_power_off(&ops, &pmic) == MTK_MALI_OK);
    assert(sim.bpSetOrder.size() == 4u);
    assert(sim.bpSetOrder[0] == 0x00200000u);
    assert(sim.bpSetOrder[1] == 0x00000060u);
    assert(sim.bpSetOrder[2] == 0x00600000u);
    assert(sim.bpSetOrder[3] == 0x00000080u);
    assert((sim.spmPwrStatus & (MTK_SPM_STA_MFG0 | MTK_SPM_STA_MFG1 |
                                MTK_SPM_STA_MFG2 | MTK_SPM_STA_MFG3)) == 0u);
    assert((sim.pmicVgpuCon0 & MT6358_REG_EN_BIT) == 0u);
    assert((sim.pmicVsramCon0 & MT6358_REG_EN_BIT) == 0u);

    // Re-power-on cycle proves MFGCFG external CG bridge re-initializes cleanly after MFG1 reset.
    assert(mtk_mali_subsystem_power_on(&ops, MTK_MALI_SAFE_FREQ_HZ, &pmic, &actualHz) ==
           MTK_MALI_OK);
    assert((sim.mfgAsyncCon & MTK_MFGCFG_ASYNC_CON_CG_MASK) == MTK_MFGCFG_ASYNC_CON_CG_MASK);
    assert((sim.mfgI2mProt00 & MTK_MFGCFG_I2M_GPM_ENABLE) != 0u);
    assert(mtk_mali_subsystem_power_off(&ops, &pmic) == MTK_MALI_OK);

    std::printf("[PASS] testFullBringupAndWriteValueSelfTest (JS1+JS2+MMU-fault+hard-reset+power-cycle)\n");
}

void testVaAllocatorAndAbiContracts() {
    // Wire ABI invariants.
    assert(MTK_MALI_ABI_VERSION == 1u);
    assert(MTK_MALI_OPEN_TYPE == 0x4D47u);
    assert(MTK_MALI_MAX_OPP_MHZ == 1100u);
    assert(MTK_MALI_SEL_COUNT == 5u);
    assert(sizeof(MtkMaliGetInfoReply) == 96u);
    assert(sizeof(MtkMaliBoOpRequest) == 32u);
    assert(sizeof(MtkMaliBoOpReply) == 32u);
    assert(sizeof(MtkMaliImportIOSurfaceRequest) == 32u);
    assert(sizeof(MtkMaliImportIOSurfaceReply) == 32u);
    assert(sizeof(MtkMaliSubmitJobRequest) == 40u);
    assert(sizeof(MtkMaliSubmitJobReply) == 40u);
    assert(sizeof(MtkMaliSyncRequest) == 40u);
    assert(sizeof(MtkMaliSyncReply) == 24u);

    // MtkMaliVaAllocator: alignment, sorted insertion, gap reuse, containment, OOM, bad args.
    MtkMaliVaAllocator va = {};
    assert(!mtk_mali_va_init(&va, 0x1001u, 0x10000u));
    assert(!mtk_mali_va_init(&va, 0x10000000u, 0u));
    assert(mtk_mali_va_init(&va, UINT64_C(0x10000000), UINT64_C(0x00400000)));  // 4 MiB aperture

    uint64_t a0 = 0u, a1 = 0u, a2 = 0u, a3 = 0u;
    assert(!mtk_mali_va_alloc(&va, 0u, 4096u, &a0));
    assert(!mtk_mali_va_alloc(&va, 123u, 4096u, &a0));
    assert(!mtk_mali_va_alloc(&va, 4096u, 3000u, &a0));  // Non power-of-two align rejected
    assert(!mtk_mali_va_alloc(&va, 4096u, UINT64_C(4) * 1024u * 1024u, &a0));  // > 2 MiB rejected

    assert(mtk_mali_va_alloc(&va, 0x4000u, 0u, &a0));
    assert(a0 == UINT64_C(0x10000000));
    assert(mtk_mali_va_alloc(&va, 0x10000u, 0x10000u, &a1));  // 64 KiB aligned
    assert(a1 == UINT64_C(0x10010000));
    assert(mtk_mali_va_alloc(&va, 0x200000u, 0x200000u, &a2));  // 2 MiB aligned
    assert(a2 == UINT64_C(0x10200000));
    assert(va.count == 3u && va.used_bytes == (0x4000u + 0x10000u + 0x200000u));

    assert(mtk_mali_va_contains(&va, a1, 0x10000u));
    assert(mtk_mali_va_contains(&va, a1 + 0x80u, 64u));
    assert(!mtk_mali_va_contains(&va, a0 + 0x4000u, 0x1000u));  // Gap between a0 and a1
    assert(!mtk_mali_va_contains(&va, a2, 0x201000u));          // Past end

    // Free a1 and prove the exact gap is reused by a smaller allocation + aligned fit.
    assert(mtk_mali_va_free(&va, a1, 0x10000u));
    assert(!mtk_mali_va_free(&va, a1, 0x10000u));  // Double free rejected
    assert(mtk_mali_va_alloc(&va, 0x4000u, 4096u, &a3));
    assert(a3 == UINT64_C(0x10004000));  // Fits right after a0!

    // Request larger than remaining free window fails cleanly without mutating state.
    const uint32_t savedCount = va.count;
    uint64_t dummy = 0u;
    assert(!mtk_mali_va_alloc(&va, 0x300000u, 4096u, &dummy));
    assert(va.count == savedCount);

    assert(mtk_mali_va_free(&va, a0, 0x4000u));
    assert(mtk_mali_va_free(&va, a3, 0x4000u));
    assert(mtk_mali_va_free(&va, a2, 0x200000u));
    assert(va.count == 0u && va.used_bytes == 0u);

    std::printf("[PASS] testVaAllocatorAndAbiContracts\n");
}

void testMultiAsAndScatterLpae() {
    // 1. Multi-AS pool (AS0..AS7).
    MtkMaliAsPool pool = {};
    mtk_mali_as_pool_init(&pool, 0xFFu);
    assert(mtk_mali_as_pool_count_free(&pool) == 8u);

    uint32_t allocated[8] = {};
    for (uint32_t i = 0u; i < 8u; ++i) {
        assert(mtk_mali_as_pool_alloc(&pool, &allocated[i]));
        assert(allocated[i] == i);
        assert(mtk_mali_as_pool_in_use(&pool, i));
    }
    uint32_t overflowAs = 99u;
    assert(!mtk_mali_as_pool_alloc(&pool, &overflowAs));
    assert(mtk_mali_as_pool_count_free(&pool) == 0u);

    assert(mtk_mali_as_pool_free(&pool, 3u));
    assert(!mtk_mali_as_pool_free(&pool, 3u));
    assert(mtk_mali_as_pool_alloc(&pool, &overflowAs) && overflowAs == 3u);
    for (uint32_t i = 0u; i < 8u; ++i) {
        assert(mtk_mali_as_pool_free(&pool, i));
    }
    assert(mtk_mali_as_pool_count_free(&pool) == 8u);

    // 2. Scatter-gather multi-page LPAE mapping + atomic rollback on PT exhaustion + cross-AS isolation.
    alignas(4096) static uint64_t poolA[8u * 512u];
    alignas(4096) static uint64_t poolB[8u * 512u];
    MtkMaliLpaeTable ptA = {};
    MtkMaliLpaeTable ptB = {};
    assert(mtk_mali_lpae_init(&ptA, poolA, UINT64_C(0x180000000), 8u, 48u, 40u));
    assert(mtk_mali_lpae_init(&ptB, poolB, UINT64_C(0x190000000), 8u, 48u, 40u));

    const uint64_t scatterPhys[4] = {
        UINT64_C(0x140010000),
        UINT64_C(0x140095000),
        UINT64_C(0x140022000),
        UINT64_C(0x1400F7000),
    };
    const uint64_t sharedIova = UINT64_C(0x0000000020000000);
    assert(mtk_mali_lpae_map_pages(&ptA, sharedIova, scatterPhys, 4u,
                                   MALI_MAP_READ | MALI_MAP_WRITE | MALI_MAP_NOEXEC));
    assert(mtk_mali_lpae_map_contiguous(&ptB, sharedIova, UINT64_C(0x150000000),
                                        4u * MALI_PAGE_SIZE, MALI_MAP_READ));

    // Verify independent translations for identical IOVA across AS A and AS B!
    for (uint32_t i = 0u; i < 4u; ++i) {
        uint64_t paA = 0u, pteA = 0u, paB = 0u, pteB = 0u;
        const uint64_t va = sharedIova + (static_cast<uint64_t>(i) * MALI_PAGE_SIZE) + 0x321u;
        assert(mtk_mali_lpae_walk(&ptA, va, &paA, &pteA));
        assert(mtk_mali_lpae_walk(&ptB, va, &paB, &pteB));
        assert(paA == scatterPhys[i] + 0x321u);
        assert(paB == UINT64_C(0x150000000) + (static_cast<uint64_t>(i) * MALI_PAGE_SIZE) + 0x321u);
        assert((pteA & MALI_PTE_AP_RDONLY) == 0u && (pteA & MALI_PTE_XN) != 0u);
        assert((pteB & MALI_PTE_AP_RDONLY) != 0u && (pteB & MALI_PTE_XN) == 0u);
    }

    assert(mtk_mali_lpae_unmap_pages(&ptA, sharedIova, 4u) == 4u);
    assert(mtk_mali_lpae_unmap_range(&ptB, sharedIova, 4u * MALI_PAGE_SIZE) == 4u);
    uint64_t paCheck = 0u;
    assert(!mtk_mali_lpae_walk(&ptA, sharedIova, &paCheck, nullptr));
    assert(!mtk_mali_lpae_walk(&ptB, sharedIova, &paCheck, nullptr));

    // Atomic rollback test: a 4-page pool covers 1 L0+L1+L2+L3 chain (2 MiB window).
    // Mapping 4 pages starting at 0x001FE000 succeeds for pages 0..1, then runs out of PT
    // pages when crossing the 2 MiB boundary at 0x00200000 -> must atomically unmap 0..1!
    alignas(4096) static uint64_t tinyPool[4u * 512u];
    MtkMaliLpaeTable ptTiny = {};
    assert(!mtk_mali_lpae_init(&ptTiny, tinyPool, UINT64_C(0x1A0000000), 3u, 48u, 40u));
    assert(mtk_mali_lpae_init(&ptTiny, tinyPool, UINT64_C(0x1A0000000), 4u, 48u, 40u));
    const uint64_t boundaryIova = UINT64_C(0x00000000201FE000);
    assert(!mtk_mali_lpae_map_pages(&ptTiny, boundaryIova, scatterPhys, 4u, MALI_MAP_READ));
    assert(!mtk_mali_lpae_walk(&ptTiny, boundaryIova, &paCheck, nullptr));
    assert(!mtk_mali_lpae_walk(&ptTiny, boundaryIova + MALI_PAGE_SIZE, &paCheck, nullptr));

    std::printf("[PASS] testMultiAsAndScatterLpae\n");
}

void testThreeSlotJmSubmitAndHangRecovery() {
    FakeMt6789Mali sim;
    MtkMaliOps ops = makeOps(&sim);
    MtkMaliPmicState pmic = {};
    uint32_t actualHz = 0u;
    MtkMaliGpuInfo info = {};

    assert(mtk_mali_subsystem_power_on(&ops, MTK_MALI_SAFE_FREQ_HZ, &pmic, &actualHz) == MTK_MALI_OK);
    assert(mtk_mali_gpu_soft_reset(&ops) == MTK_MALI_OK);
    assert(mtk_mali_gpu_probe_info(&ops, &info) == MTK_MALI_OK);
    assert(mtk_mali_gpu_power_on_cores(&ops, &info) == MTK_MALI_OK);

    // Setup TWO independent client address spaces (AS1 & AS2) in simulated RAM!
    // Pages [0..7]: AS1 PT pool, [8..15]: AS2 PT pool,
    // [16..19]: AS1 scatter BO (non-contiguous pages 16, 19, 17, 18),
    // [24..25]: AS2 BO.
    MtkMaliLpaeTable pt1 = {};
    MtkMaliLpaeTable pt2 = {};
    assert(mtk_mali_lpae_init(&pt1, reinterpret_cast<uint64_t *>(sim.ram),
                              kSimRamBase, 8u, info.va_bits, info.pa_bits));
    assert(mtk_mali_lpae_init(&pt2, reinterpret_cast<uint64_t *>(sim.ram + 8u * MALI_PAGE_SIZE),
                              kSimRamBase + 8u * MALI_PAGE_SIZE, 8u, info.va_bits, info.pa_bits));

    const uint64_t bo1Pages[4] = {
        kSimRamBase + 16u * MALI_PAGE_SIZE,
        kSimRamBase + 19u * MALI_PAGE_SIZE,
        kSimRamBase + 17u * MALI_PAGE_SIZE,
        kSimRamBase + 18u * MALI_PAGE_SIZE,
    };
    const uint64_t bo1Iova = UINT64_C(0x0000000010000000);
    const uint64_t bo2Pa = kSimRamBase + 24u * MALI_PAGE_SIZE;
    const uint64_t bo2Iova = UINT64_C(0x0000000010000000);  // Same IOVA, isolated AS!

    assert(mtk_mali_lpae_map_pages(&pt1, bo1Iova, bo1Pages, 4u,
                                   MALI_MAP_READ | MALI_MAP_WRITE | MALI_MAP_NOEXEC));
    assert(mtk_mali_lpae_map_contiguous(&pt2, bo2Iova, bo2Pa, 2u * MALI_PAGE_SIZE,
                                        MALI_MAP_READ | MALI_MAP_WRITE | MALI_MAP_NOEXEC));
    assert(mtk_mali_mmu_enable_as(&ops, 1u, &pt1, false) == MTK_MALI_OK);
    assert(mtk_mali_mmu_enable_as(&ops, 2u, &pt2, false) == MTK_MALI_OK);

    // Reject unaligned Valhall v9 job head (must be 128B aligned) & invalid JS slot.
    MtkMaliJmResult badRes = {};
    assert(mtk_mali_jm_submit_chain(&ops, 1u, 0u, bo1Iova + 64u, info.shader_present,
                                    50000u, false, &badRes) == MTK_MALI_ERR_BAD_ARG);
    assert(mtk_mali_jm_submit_chain(&ops, 1u, 3u, bo1Iova, info.shader_present,
                                    50000u, false, &badRes) == MTK_MALI_ERR_BAD_ARG);

    // Build jobs across ALL 3 job slots: JS0 (fragment), JS1 (vertex/tiler), JS2 (compute)!
    // Place job descriptor in bo1 page 0 (phys page 16), destination in bo1 page 1 (phys page 19)!
    uint8_t *bo1Page0 = sim.ram + 16u * MALI_PAGE_SIZE;
    uint8_t *bo1Page1 = sim.ram + 19u * MALI_PAGE_SIZE;
    uint64_t prevCycles = 0u;
    for (uint32_t js = 0u; js < 3u; ++js) {
        MtkMaliV9WriteValueJob job1 = {};
        MtkMaliV9WriteValueJob job2 = {};
        const uint64_t magic = UINT64_C(0x56414C48414C4C00) | (uint64_t)js;
        mtk_mali_build_write_value_job(&job1, 1u, 0u, bo1Iova + 0x80u,
                                       bo1Iova + MALI_PAGE_SIZE + js * 16u,
                                       MALI_V9_WRITE_VALUE_IMM_64, magic);
        mtk_mali_build_write_value_job(&job2, 2u, 1u, 0u,
                                       bo1Iova + MALI_PAGE_SIZE + js * 16u + 8u,
                                       MALI_V9_WRITE_VALUE_CYCLES, 0u);
        memcpy(bo1Page0 + 0x00u, &job1, sizeof(job1));
        memcpy(bo1Page0 + 0x80u, &job2, sizeof(job2));

        MtkMaliJmResult jmRes = {};
        assert(mtk_mali_jm_submit_chain(&ops, 1u, js, bo1Iova, info.shader_present,
                                        100000u, js == 0u, &jmRes) == MTK_MALI_OK);
        assert(jmRes.gpu_cycles > prevCycles);
        prevCycles = jmRes.gpu_cycles;

        uint64_t gotMagic = 0u, gotCyc = 0u;
        memcpy(&gotMagic, bo1Page1 + js * 16u, sizeof(gotMagic));
        memcpy(&gotCyc, bo1Page1 + js * 16u + 8u, sizeof(gotCyc));
        assert(gotMagic == magic && gotCyc > 0u);
    }
    assert(sim.cleanInvCacheCount == 1u);

    // Execute on AS2 (same IOVA 0x10000000, isolated physical page 24!) and prove AS1 untouched.
    uint8_t *bo2Page0 = sim.ram + 24u * MALI_PAGE_SIZE;
    MtkMaliV9WriteValueJob as2Job = {};
    mtk_mali_build_write_value_job(&as2Job, 1u, 0u, 0u, bo2Iova + 0x200u,
                                   MALI_V9_WRITE_VALUE_IMM_64, UINT64_C(0xA52A52A52A52A52A));
    memcpy(bo2Page0, &as2Job, sizeof(as2Job));
    MtkMaliJmResult as2Res = {};
    assert(mtk_mali_jm_submit_chain(&ops, 2u, 2u, bo2Iova, info.shader_present,
                                    100000u, false, &as2Res) == MTK_MALI_OK);
    uint64_t as2Val = 0u, as1Check = 0u;
    memcpy(&as2Val, bo2Page0 + 0x200u, sizeof(as2Val));
    memcpy(&as1Check, bo1Page0 + 0x200u, sizeof(as1Check));
    assert(as2Val == UINT64_C(0xA52A52A52A52A52A) && as1Check == 0u);

    // Inject GPU HANG on JS0 -> verify timeout -> HARD_STOP + soft-reset recovery -> AS rebind -> healthy!
    sim.injectHangJsMask = (UINT32_C(1) << 0);
    MtkMaliJmResult hangRes = {};
    assert(mtk_mali_jm_submit_chain(&ops, 1u, 0u, bo1Iova, info.shader_present,
                                    500u, false, &hangRes) == MTK_MALI_ERR_JOB_TIMEOUT);
    assert(hangRes.js_status == MALI_JS_STATUS_ACTIVE);

    const uint32_t resetsBefore = sim.softResetCount;
    assert(mtk_mali_gpu_recover_from_hang(&ops, &info, 0u) == MTK_MALI_OK);
    assert(sim.hardStopCount == 1u);
    assert(sim.softResetCount == resetsBefore + 1u);
    assert(sim.gpuShaderCfg == MALI_SC_VAR_ALGORITHM);
    assert(sim.gpuJmCfg == MALI_JM_IDVS_GROUP_SIZE_DEFAULT);
    assert(sim.l2Ready == 0x1u && sim.shaderReady == 0x3u && sim.tilerReady == 0x1u);
    // Reset wiped AS tables -> re-enable both client AS slots just as NativeMtkMaliAccelerator does!
    assert(sim.asTranscfg[1] == MALI_AS_TRANSCFG_ADRMODE_UNMAPPED);
    assert(mtk_mali_mmu_enable_as(&ops, 1u, &pt1, false) == MTK_MALI_OK);
    assert(mtk_mali_mmu_enable_as(&ops, 2u, &pt2, false) == MTK_MALI_OK);

    // Clear hang injection and verify JS0 and JS2 execute cleanly post-recovery!
    sim.injectHangJsMask = 0u;
    MtkMaliV9WriteValueJob postJob = {};
    mtk_mali_build_write_value_job(&postJob, 1u, 0u, 0u, bo1Iova + MALI_PAGE_SIZE + 0x100u,
                                   MALI_V9_WRITE_VALUE_IMM_64, UINT64_C(0x5245434F56455221));
    memcpy(bo1Page0, &postJob, sizeof(postJob));
    MtkMaliJmResult postRes = {};
    assert(mtk_mali_jm_submit_chain(&ops, 1u, 0u, bo1Iova, info.shader_present,
                                    100000u, false, &postRes) == MTK_MALI_OK);
    uint64_t postVal = 0u;
    memcpy(&postVal, bo1Page1 + 0x100u, sizeof(postVal));
    assert(postVal == UINT64_C(0x5245434F56455221));

    assert(mtk_mali_mmu_disable_as(&ops, 1u) == MTK_MALI_OK);
    assert(mtk_mali_mmu_disable_as(&ops, 2u) == MTK_MALI_OK);
    assert(mtk_mali_gpu_power_off_cores(&ops, &info) == MTK_MALI_OK);
    assert(mtk_mali_subsystem_power_off(&ops, &pmic) == MTK_MALI_OK);

    std::printf("[PASS] testThreeSlotJmSubmitAndHangRecovery (JS0+JS1+JS2+AS1/AS2+hang-recovery)\n");
}

void testSpmMfgRollbackOnTimeout() {
    // 1. MFG2 timeout must cleanly roll back bus-prot (forward order), MFG1, clocks, MFG0, PMIC.
    {
        FakeMt6789Mali sim;
        sim.failSpmMfgMask = (UINT32_C(1) << 2);
        MtkMaliOps ops = makeOps(&sim);
        MtkMaliPmicState pmic = {};
        uint32_t actualHz = 0u;

        assert(mtk_mali_subsystem_power_on(&ops, MTK_MALI_SAFE_FREQ_HZ, &pmic, &actualHz) ==
               MTK_MALI_ERR_SPM_TIMEOUT);
        assert((sim.spmPwrStatus & (MTK_SPM_STA_MFG0 | MTK_SPM_STA_MFG1 |
                                    MTK_SPM_STA_MFG2 | MTK_SPM_STA_MFG3)) == 0u);
        assert((sim.pmicVgpuCon0 & MT6358_REG_EN_BIT) == 0u);
        assert((sim.pmicVsramCon0 & MT6358_REG_EN_BIT) == 0u);
        assert((sim.apmixedMfgPllCon0 & MTK_PLL_CON0_EN) == 0u);
        assert((sim.topClkCfg4 & MTK_TOP_MFG_REF_PDN_BIT) != 0u);
        assert(sim.bpSetOrder.size() == 4u);
        assert(sim.bpSetOrder[0] == 0x00200000u);
        assert(sim.bpSetOrder[1] == 0x00000060u);
        assert(sim.bpSetOrder[2] == 0x00600000u);
        assert(sim.bpSetOrder[3] == 0x00000080u);
        assert(!sim.mfg1Active());
    }

    // 2. MFG3 timeout must cleanly roll back MFG2, bus-prot, MFG1, clocks, MFG0, PMIC.
    {
        FakeMt6789Mali sim;
        sim.failSpmMfgMask = (UINT32_C(1) << 3);
        MtkMaliOps ops = makeOps(&sim);
        MtkMaliPmicState pmic = {};
        uint32_t actualHz = 0u;

        assert(mtk_mali_subsystem_power_on(&ops, MTK_MALI_SAFE_FREQ_HZ, &pmic, &actualHz) ==
               MTK_MALI_ERR_SPM_TIMEOUT);
        assert((sim.spmPwrStatus & (MTK_SPM_STA_MFG0 | MTK_SPM_STA_MFG1 |
                                    MTK_SPM_STA_MFG2 | MTK_SPM_STA_MFG3)) == 0u);
        assert((sim.pmicVgpuCon0 & MT6358_REG_EN_BIT) == 0u);
        assert((sim.pmicVsramCon0 & MT6358_REG_EN_BIT) == 0u);
        assert((sim.apmixedMfgPllCon0 & MTK_PLL_CON0_EN) == 0u);
        assert((sim.topClkCfg4 & MTK_TOP_MFG_REF_PDN_BIT) != 0u);
        assert(sim.bpSetOrder.size() == 4u);
        assert(sim.bpSetOrder[0] == 0x00200000u);
        assert(sim.bpSetOrder[1] == 0x00000060u);
        assert(sim.bpSetOrder[2] == 0x00600000u);
        assert(sim.bpSetOrder[3] == 0x00000080u);
        assert(!sim.mfg1Active());
    }

    std::printf("[PASS] testSpmMfgRollbackOnTimeout (MFG2+MFG3 rollback)\n");
}

}  // namespace

int main() {
    testMathAndHelpers();
    testQemuAbsentGuard();
    testFullBringupAndWriteValueSelfTest();
    testVaAllocatorAndAbiContracts();
    testMultiAsAndScatterLpae();
    testThreeSlotJmSubmitAndHangRecovery();
    testSpmMfgRollbackOnTimeout();
    std::printf("ALL NativeMtkMali host tests PASSED\n");
    return 0;
}
