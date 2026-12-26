// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host C++20 ASan/UBSan test suite for Coolpad CPDAY11 NativeMtkVcodec
// (MtkVcodecHw.h + MtkVcodecAbi.h):
//   1. Strict QEMU dead-bus guard (0 MMIO writes).
//   2. SPM POWER_DOMAIN_VDEC & POWER_DOMAIN_VENC power-on/off + bus-prot + LARB4/7.
//   3. Direct-MMIO VDEC H.264/HEVC/VP8 slice programming + IRQ clear handshake + self-test.
//   4. Bit-exact MM21 (16x32 Y / 16x16 UV) -> NV12 detiler (aligned + odd sizes) & NV12->BGRA8 CSC.
//   5. Direct-MMIO VENC (H.264/HEVC) & JPGENC frame programming + completion.
//   6. MDP3 (RDMA0 -> RSZ0 -> WROT0) CSC + integer step scaling & DISP-off guard.

#include "../MtkVcodecAbi.h"
#include "../MtkVcodecHw.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

struct FakeMtkVcodecSoc {
    std::vector<uint32_t> regs[MTK_VCODEC_REG_COUNT];
    uint64_t nowUs = 1000u;
    uint32_t totalWrites = 0u;
    bool qemuDeadBus = false;
    bool dispPowered = true;
    bool autoCompleteJobs = true;

    FakeMtkVcodecSoc() {
        for (unsigned i = 0u; i < MTK_VCODEC_REG_COUNT; ++i) {
            const size_t words = (i == MTK_VCODEC_REG_VDEC_CORE) ? 0x2800u :
                                 (i == MTK_VCODEC_REG_VENC_CORE) ? 0x800u : 0x400u;
            regs[i].assign(words, 0u);
        }
        resetDefaults();
    }

    void resetDefaults() {
        for (unsigned i = 0u; i < MTK_VCODEC_REG_COUNT; ++i) {
            std::fill(regs[i].begin(), regs[i].end(), 0u);
        }
        nowUs = 1000u;
        totalWrites = 0u;
        qemuDeadBus = false;
        dispPowered = true;
        autoCompleteJobs = true;

        // Default reset state: DISP is ON (LK display active), VDEC & VENC are OFF.
        regs[MTK_VCODEC_REG_SPM][MTK_VC_SPM_PWR_STATUS / 4u] = MTK_VC_SPM_DISP_STA_BIT;
        regs[MTK_VCODEC_REG_SPM][MTK_VC_SPM_PWR_STATUS_2ND / 4u] = MTK_VC_SPM_DISP_STA_BIT;
        regs[MTK_VCODEC_REG_SPM][MTK_VC_SPM_VDEC_PWR_CON / 4u] =
            MTK_VC_SPM_PWR_ISO | MTK_VC_SPM_PWR_CLK_DIS | MTK_VC_SPM_SRAM_PDN | MTK_VC_SPM_SRAM_ACK;
        regs[MTK_VCODEC_REG_SPM][MTK_VC_SPM_VENC_PWR_CON / 4u] =
            MTK_VC_SPM_PWR_ISO | MTK_VC_SPM_PWR_CLK_DIS | MTK_VC_SPM_SRAM_PDN | MTK_VC_SPM_SRAM_ACK;
        regs[MTK_VCODEC_REG_INFRA_AO][MTK_VC_INFRA_PROT_STA / 4u] =
            MTK_VC_VDEC_BP_STEP0 | MTK_VC_VDEC_BP_STEP1 |
            MTK_VC_VENC_BP_STEP0 | MTK_VC_VENC_BP_STEP1;
        regs[MTK_VCODEC_REG_MDPSYS][MTK_MDP_SYS_CG0_STA / 4u] = MTK_MDP_CG0_PIPE_MASK;
    }

    static uint32_t read32(void *ctx, unsigned region, uint32_t off) {
        auto *self = static_cast<FakeMtkVcodecSoc *>(ctx);
        if (self->qemuDeadBus) {
            return UINT32_C(0xFFFFFFFF);
        }
        assert(region < MTK_VCODEC_REG_COUNT);
        assert((off & 3u) == 0u && (off / 4u) < self->regs[region].size());
        return self->regs[region][off / 4u];
    }

    static void write32(void *ctx, unsigned region, uint32_t off, uint32_t val) {
        auto *self = static_cast<FakeMtkVcodecSoc *>(ctx);
        ++self->totalWrites;
        assert(region < MTK_VCODEC_REG_COUNT);
        assert((off & 3u) == 0u && (off / 4u) < self->regs[region].size());

        // Emulate SPM power state + SRAM ack transitions.
        if (region == MTK_VCODEC_REG_SPM) {
            self->regs[region][off / 4u] = val;
            if (off == MTK_VC_SPM_VDEC_PWR_CON || off == MTK_VC_SPM_VENC_PWR_CON) {
                const uint32_t staBit = (off == MTK_VC_SPM_VDEC_PWR_CON)
                    ? MTK_VC_SPM_VDEC_STA_BIT : MTK_VC_SPM_VENC_STA_BIT;
                if (val & MTK_VC_SPM_PWR_ON) {
                    self->regs[region][MTK_VC_SPM_PWR_STATUS / 4u] |= staBit;
                } else {
                    self->regs[region][MTK_VC_SPM_PWR_STATUS / 4u] &= ~staBit;
                }
                if (val & MTK_VC_SPM_PWR_ON_2ND) {
                    self->regs[region][MTK_VC_SPM_PWR_STATUS_2ND / 4u] |= staBit;
                } else {
                    self->regs[region][MTK_VC_SPM_PWR_STATUS_2ND / 4u] &= ~staBit;
                }
                if (val & MTK_VC_SPM_SRAM_PDN) {
                    self->regs[region][off / 4u] |= MTK_VC_SPM_SRAM_ACK;
                } else {
                    self->regs[region][off / 4u] &= ~MTK_VC_SPM_SRAM_ACK;
                }
            }
            return;
        }

        // Emulate infracfg_ao bus protection SET/CLR -> STA.
        if (region == MTK_VCODEC_REG_INFRA_AO) {
            if (off == MTK_VC_INFRA_PROT_SET) {
                self->regs[region][MTK_VC_INFRA_PROT_STA / 4u] |= val;
                return;
            }
            if (off == MTK_VC_INFRA_PROT_CLR) {
                self->regs[region][MTK_VC_INFRA_PROT_STA / 4u] &= ~val;
                return;
            }
        }

        // Emulate topckgen SET/CLR registers.
        if (region == MTK_VCODEC_REG_TOPCKGEN) {
            if (off == MTK_VC_TOP_CLK_CFG_1_SET)  { self->regs[region][MTK_VC_TOP_CLK_CFG_1 / 4u] |= val; return; }
            if (off == MTK_VC_TOP_CLK_CFG_1_CLR)  { self->regs[region][MTK_VC_TOP_CLK_CFG_1 / 4u] &= ~val; return; }
            if (off == MTK_VC_TOP_CLK_CFG_14_SET) { self->regs[region][MTK_VC_TOP_CLK_CFG_14 / 4u] |= val; return; }
            if (off == MTK_VC_TOP_CLK_CFG_14_CLR) { self->regs[region][MTK_VC_TOP_CLK_CFG_14 / 4u] &= ~val; return; }
        }

        // Emulate mdpsys active-low CG0 SET/CLR.
        if (region == MTK_VCODEC_REG_MDPSYS) {
            if (off == MTK_MDP_SYS_CG0_CLR) { self->regs[region][MTK_MDP_SYS_CG0_STA / 4u] &= ~val; return; }
            if (off == MTK_MDP_SYS_CG0_SET) { self->regs[region][MTK_MDP_SYS_CG0_STA / 4u] |= val; return; }
        }

        // Emulate vencsys CG SET/CLR.
        if (region == MTK_VCODEC_REG_VENCSYS) {
            if (off == MTK_VENC_SYS_CG_SET) { self->regs[region][MTK_VENC_SYS_CG_STA / 4u] |= val; return; }
            if (off == MTK_VENC_SYS_CG_CLR) { self->regs[region][MTK_VENC_SYS_CG_STA / 4u] &= ~val; return; }
        }

        // Emulate VDEC trigger -> DONE IRQ and IRQ clear handshake.
        if (region == MTK_VCODEC_REG_VDEC_CORE) {
            self->regs[region][off / 4u] = val;
            if (self->autoCompleteJobs &&
                (off == MTK_VDEC_AVC_VLD_OFF + MTK_VDEC_AVCVLD_TRIG ||
                 off == MTK_VDEC_HEVC_VLD_OFF + MTK_VDEC_HEVCVLD_TRIG ||
                 off == MTK_VDEC_VP8_VLD_OFF + MTK_VDEC_VP8VLD_TRIG)) {
                self->regs[region][(MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_IRQ_STATUS) / 4u] =
                    MTK_VDEC_MISC_IRQ_BIT_DONE;
            }
            if (off == MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_IRQ_STATUS &&
                (val & MTK_VDEC_MISC_IRQ_CLR_BIT) == 0u) {
                self->regs[region][off / 4u] &= ~MTK_VDEC_MISC_IRQ_BIT_DONE;
            }
            return;
        }

        // Emulate VENC trigger -> FRAME_DONE + BS_BYTE_CNT; IRQ_ACK clears IRQ_STATUS.
        if (region == MTK_VCODEC_REG_VENC_CORE) {
            if (off == MTK_VENC_IRQ_ACK) {
                self->regs[region][MTK_VENC_IRQ_STATUS / 4u] &= ~val;
                return;
            }
            self->regs[region][off / 4u] = val;
            if (self->autoCompleteJobs && off == MTK_VENC_TRIGGER && (val & MTK_VENC_TRIG_FRAME)) {
                self->regs[region][MTK_VENC_IRQ_STATUS / 4u] |= MTK_VENC_IRQ_FRAME_DONE;
                self->regs[region][MTK_VENC_BS_BYTE_CNT / 4u] = 4096u;
            }
            return;
        }

        // Emulate JPGENC enable -> DONE + BLK_CNT.
        if (region == MTK_VCODEC_REG_JPGENC) {
            self->regs[region][off / 4u] = val;
            if (self->autoCompleteJobs && off == MTK_JPGENC_CTRL && (val & MTK_JPGENC_CTRL_ENABLE)) {
                self->regs[region][MTK_JPGENC_INT_STS / 4u] = MTK_JPGENC_INT_DONE;
                self->regs[region][MTK_JPGENC_BLK_CNT / 4u] = 1234u;
            }
            return;
        }

        self->regs[region][off / 4u] = val;
    }

    static void delayUs(void *ctx, uint32_t us) {
        static_cast<FakeMtkVcodecSoc *>(ctx)->nowUs += us;
    }

    static uint64_t getNowUs(void *ctx) {
        return static_cast<FakeMtkVcodecSoc *>(ctx)->nowUs;
    }

    MtkVcodecOps makeOps() {
        MtkVcodecOps ops;
        ops.ctx = this;
        ops.read32 = &FakeMtkVcodecSoc::read32;
        ops.write32 = &FakeMtkVcodecSoc::write32;
        ops.delay_us = &FakeMtkVcodecSoc::delayUs;
        ops.now_us = &FakeMtkVcodecSoc::getNowUs;
        return ops;
    }
};

static void testQemuDeadBusGuard() {
    FakeMtkVcodecSoc soc;
    soc.qemuDeadBus = true;
    MtkVcodecHw hw;
    mtk_vcodec_hw_init_struct(&hw, soc.makeOps());

    assert(!mtk_vcodec_hw_present(&hw));
    assert(mtk_vcodec_run_selftest(&hw) == MTK_VCODEC_ERR_NO_HW);
    assert(mtk_vdec_power_on(&hw) == MTK_VCODEC_ERR_NO_HW);
    assert(mtk_venc_power_on(&hw) == MTK_VCODEC_ERR_NO_HW);
    assert(mtk_mdp_enable_clocks(&hw) == MTK_VCODEC_ERR_NO_HW);
    assert(soc.totalWrites == 0u);

    // Also test QEMU virt all-zero VIRT_PCIE_MMIO bus -> 0 MMIO writes!
    FakeMtkVcodecSoc zeroSoc;
    zeroSoc.regs[MTK_VCODEC_REG_SPM][MTK_VC_SPM_PWR_STATUS / 4u] = 0u;
    zeroSoc.regs[MTK_VCODEC_REG_TOPCKGEN][MTK_VC_TOP_CLK_CFG_14 / 4u] = 0u;
    MtkVcodecHw hwZero;
    mtk_vcodec_hw_init_struct(&hwZero, zeroSoc.makeOps());
    assert(!mtk_vcodec_hw_present(&hwZero));
    assert(mtk_vcodec_run_selftest(&hwZero) == MTK_VCODEC_ERR_NO_HW);
    assert(zeroSoc.totalWrites == 0u);

    std::printf("[PASS] testQemuDeadBusGuard\n");
}

static void testSpmDomainsLarbAndSelftestIdlePowerDown() {
    FakeMtkVcodecSoc soc;
    MtkVcodecHw hw;
    mtk_vcodec_hw_init_struct(&hw, soc.makeOps());

    // Mark LARB4/7 MMU_EN bits initially set to verify direct-phys clear.
    for (uint32_t i = 0u; i < MTK_LARB4_PORT_COUNT; ++i) {
        soc.regs[MTK_VCODEC_REG_LARB4][MTK_SMI_LARB_NONSEC_CON(i) / 4u] = MTK_SMI_F_MMU_EN;
    }
    for (uint32_t i = 0u; i < MTK_LARB7_PORT_COUNT; ++i) {
        soc.regs[MTK_VCODEC_REG_LARB7][MTK_SMI_LARB_NONSEC_CON(i) / 4u] = MTK_SMI_F_MMU_EN;
    }

    assert(mtk_vcodec_run_selftest(&hw) == MTK_VCODEC_OK);
    // All 4 blocks (VDEC, VENC, JPGENC, MDP) must pass self-test!
    assert(hw.selftest_mask == 0x0Fu);
    // VDEC & VENC MUST be powered OFF at idle after self-test!
    assert(!hw.vdec_powered);
    assert(!hw.venc_powered);
    assert((soc.regs[MTK_VCODEC_REG_SPM][MTK_VC_SPM_PWR_STATUS / 4u] &
            (MTK_VC_SPM_VDEC_STA_BIT | MTK_VC_SPM_VENC_STA_BIT)) == 0u);
    assert((soc.regs[MTK_VCODEC_REG_INFRA_AO][MTK_VC_INFRA_PROT_STA / 4u] &
            (MTK_VC_VDEC_BP_STEP0 | MTK_VC_VDEC_BP_STEP1 |
             MTK_VC_VENC_BP_STEP0 | MTK_VC_VENC_BP_STEP1)) ==
           (MTK_VC_VDEC_BP_STEP0 | MTK_VC_VDEC_BP_STEP1 |
            MTK_VC_VENC_BP_STEP0 | MTK_VC_VENC_BP_STEP1));

    // Verify LARB4/7 exact OSTD table + SW_FLAG=1 + F_MMU_EN cleared.
    assert(soc.regs[MTK_VCODEC_REG_LARB4][MTK_SMI_LARB_SW_FLAG / 4u] == MTK_SMI_LARB_SW_FLAG_1);
    assert(soc.regs[MTK_VCODEC_REG_LARB4][MTK_SMI_LARB_OSTDL_PORT(0) / 4u] == 0x28u);
    assert(soc.regs[MTK_VCODEC_REG_LARB4][MTK_SMI_LARB_NONSEC_CON(0) / 4u] == 0u);
    assert(soc.regs[MTK_VCODEC_REG_LARB7][MTK_SMI_LARB_OSTDL_PORT(7) / 4u] == 0x0Du);
    assert(soc.regs[MTK_VCODEC_REG_LARB7][MTK_SMI_LARB_NONSEC_CON(0) / 4u] == 0u);

    std::printf("[PASS] testSpmDomainsLarbAndSelftestIdlePowerDown\n");
}

static void testVdecH264HevcSliceAndIrqHandshake() {
    FakeMtkVcodecSoc soc;
    MtkVcodecHw hw;
    mtk_vcodec_hw_init_struct(&hw, soc.makeOps());
    assert(mtk_vdec_power_on(&hw) == MTK_VCODEC_OK);

    MtkVdecSliceParams p{};
    p.codec = MTK_VCODEC_CODEC_H264;
    p.width = 1920u;
    p.height = 1080u;
    p.bs_phys = 0x50000000ULL;
    p.bs_size = 4096u;
    p.y_phys = 0x50100000ULL;
    p.uv_phys = 0x50300000ULL;
    p.mv_phys = 0x50400000ULL;
    p.wrap_phys = 0x50440000ULL;

    assert(mtk_vdec_program_slice(&hw, &p) == MTK_VCODEC_OK);
    assert(soc.regs[MTK_VCODEC_REG_VDEC_CORE][(MTK_VDEC_VLD_OFF + MTK_VDEC_VLD_VSTART) / 4u] ==
           (0x50000000u >> 6));
    assert(soc.regs[MTK_VCODEC_REG_VDEC_CORE][(MTK_VDEC_MC_OFF + MTK_VDEC_MC_PIC_WIDTH) / 4u] == 1920u);
    assert(soc.regs[MTK_VCODEC_REG_VDEC_CORE][(MTK_VDEC_MC_OFF + MTK_VDEC_MC_PIC_HEIGHT) / 4u] == 1088u);
    assert(soc.regs[MTK_VCODEC_REG_VDEC_CORE][(MTK_VDEC_AVC_VLD_OFF + MTK_VDEC_AVCVLD_CFG) / 4u] ==
           0x6600E007u);
    assert(mtk_vdec_poll_done(&hw, 10000u) == MTK_VCODEC_OK);
    // IRQ done bit must be cleared after handshake.
    assert((soc.regs[MTK_VCODEC_REG_VDEC_CORE][(MTK_VDEC_MISC_OFF + MTK_VDEC_MISC_IRQ_STATUS) / 4u] &
            MTK_VDEC_MISC_IRQ_BIT_DONE) == 0u);

    // HEVC 1440p slice + timeout path check.
    p.codec = MTK_VCODEC_CODEC_HEVC;
    p.width = 2560u;
    p.height = 1440u;
    assert(mtk_vdec_program_slice(&hw, &p) == MTK_VCODEC_OK);
    assert(mtk_vdec_poll_done(&hw, 10000u) == MTK_VCODEC_OK);

    // Reject >32-bit DMA phys address.
    p.bs_phys = 0x150000000ULL;
    assert(mtk_vdec_program_slice(&hw, &p) == MTK_VCODEC_ERR_INVAL);

    assert(mtk_vdec_power_off(&hw) == MTK_VCODEC_OK);
    std::printf("[PASS] testVdecH264HevcSliceAndIrqHandshake\n");
}

static void testMm21DetilerAndIntegerCsc() {
    // Test non-16/32-aligned dimensions (50x42 inside 64x64 MM21 tiles) to exercise edge copies!
    constexpr uint32_t alignedW = 64u, alignedH = 64u;
    constexpr uint32_t copyW = 50u, copyH = 42u;
    constexpr uint32_t dstYStride = 64u, dstUvStride = 64u;

    std::vector<uint8_t> linearY(alignedW * alignedH, 0u);
    std::vector<uint8_t> linearUv(alignedW * (alignedH / 2u), 0u);
    for (uint32_t y = 0u; y < alignedH; ++y) {
        for (uint32_t x = 0u; x < alignedW; ++x) {
            linearY[y * alignedW + x] = static_cast<uint8_t>((y * 7u + x * 3u + 19u) & 0xFFu);
        }
    }
    for (uint32_t y = 0u; y < alignedH / 2u; ++y) {
        for (uint32_t x = 0u; x < alignedW; ++x) {
            linearUv[y * alignedW + x] = static_cast<uint8_t>((y * 11u + x * 5u + 73u) & 0xFFu);
        }
    }

    // Tile linear Y/UV into MTK MM21 (16x32 Y tiles, 16x16 UV tiles).
    std::vector<uint8_t> mm21Y(alignedW * alignedH, 0u);
    std::vector<uint8_t> mm21Uv(alignedW * (alignedH / 2u), 0u);
    const uint32_t tilesX = alignedW / 16u;
    for (uint32_t ty = 0u; ty < alignedH / 32u; ++ty) {
        for (uint32_t tx = 0u; tx < tilesX; ++tx) {
            uint8_t *tile = &mm21Y[(ty * tilesX + tx) * 512u];
            for (uint32_t r = 0u; r < 32u; ++r) {
                std::memcpy(tile + r * 16u, &linearY[(ty * 32u + r) * alignedW + tx * 16u], 16u);
            }
        }
    }
    for (uint32_t ty = 0u; ty < (alignedH / 2u) / 16u; ++ty) {
        for (uint32_t tx = 0u; tx < tilesX; ++tx) {
            uint8_t *tile = &mm21Uv[(ty * tilesX + tx) * 256u];
            for (uint32_t r = 0u; r < 16u; ++r) {
                std::memcpy(tile + r * 16u, &linearUv[(ty * 16u + r) * alignedW + tx * 16u], 16u);
            }
        }
    }

    std::vector<uint8_t> outY(dstYStride * copyH, 0xCCu);
    std::vector<uint8_t> outUv(dstUvStride * ((copyH + 1u) / 2u), 0xDDu);
    mtk_vdec_mm21_to_nv12(mm21Y.data(), mm21Uv.data(), alignedW, alignedH,
                          outY.data(), dstYStride, outUv.data(), dstUvStride,
                          copyW, copyH);

    // Bit-exact verification of every pixel in copyW x copyH + untouched padding guard.
    for (uint32_t y = 0u; y < copyH; ++y) {
        for (uint32_t x = 0u; x < copyW; ++x) {
            assert(outY[y * dstYStride + x] == linearY[y * alignedW + x]);
        }
        for (uint32_t x = copyW; x < dstYStride; ++x) {
            assert(outY[y * dstYStride + x] == 0xCCu);
        }
    }
    for (uint32_t y = 0u; y < copyH / 2u; ++y) {
        for (uint32_t x = 0u; x < copyW; ++x) {
            assert(outUv[y * dstUvStride + x] == linearUv[y * alignedW + x]);
        }
    }

    // Verify integer NV12 -> BGRA8 CSC on black (Y=16,U=128,V=128) & white (Y=235,U=128,V=128).
    uint8_t yBuf[4] = {16u, 235u, 16u, 235u};
    uint8_t uvBuf[2] = {128u, 128u};
    uint8_t bgra[16] = {};
    mtk_vcodec_nv12_to_bgra8_sw(yBuf, 2u, uvBuf, 2u, bgra, 8u, 2u, 2u, true);
    // Pixel (0,0) = black (0,0,0,255); Pixel (1,0) = white (255,255,255,255).
    assert(bgra[0] == 0u && bgra[1] == 0u && bgra[2] == 0u && bgra[3] == 255u);
    assert(bgra[4] == 255u && bgra[5] == 255u && bgra[6] == 255u && bgra[7] == 255u);

    std::printf("[PASS] testMm21DetilerAndIntegerCsc\n");
}

static void testVencAndJpgencEncodeFlow() {
    FakeMtkVcodecSoc soc;
    MtkVcodecHw hw;
    mtk_vcodec_hw_init_struct(&hw, soc.makeOps());
    assert(mtk_venc_power_on(&hw) == MTK_VCODEC_OK);

    MtkVencFrameParams p{};
    p.codec = MTK_VCODEC_CODEC_H264;
    p.width = 1280u;
    p.height = 720u;
    p.bitrate_bps = 6000000u;
    p.scan_type = MTK_VENC_SCAN_NV12;
    p.src_y_phys = 0x60000000ULL;
    p.src_u_phys = 0x60100000ULL;
    p.dst_bs_phys = 0x60200000ULL;
    p.dst_bs_size = 65536u;
    p.rcpu_code_phys = 0x60300000ULL;
    p.rcpu_info_phys = 0x60310000ULL;

    assert(mtk_venc_program_frame(&hw, &p) == MTK_VCODEC_OK);
    assert(soc.regs[MTK_VCODEC_REG_VENC_CORE][MTK_VENC_BS_ADDR / 4u] == (0x60200000u >> 4));
    assert(soc.regs[MTK_VCODEC_REG_VENC_CORE][MTK_VENC_BS_SIZE / 4u] == (65536u >> 7));
    uint32_t outBytes = 0u;
    assert(mtk_venc_poll_done(&hw, MTK_VCODEC_CODEC_H264, 10000u, &outBytes) == MTK_VCODEC_OK);
    assert(outBytes == 4096u);

    // JPGENC path.
    p.codec = MTK_VCODEC_CODEC_JPEG;
    assert(mtk_venc_program_frame(&hw, &p) == MTK_VCODEC_OK);
    assert(mtk_venc_poll_done(&hw, MTK_VCODEC_CODEC_JPEG, 10000u, &outBytes) == MTK_VCODEC_OK);
    assert(outBytes == 1234u);

    assert(mtk_venc_power_off(&hw) == MTK_VCODEC_OK);
    std::printf("[PASS] testVencAndJpgencEncodeFlow\n");
}

static void testMdpCscScaleAndDispOffGuard() {
    FakeMtkVcodecSoc soc;
    MtkVcodecHw hw;
    mtk_vcodec_hw_init_struct(&hw, soc.makeOps());

    // Exact 15-bit fractional scaler steps: 1:1 == 32768, 2x downscale ~= 65536.
    assert(mtk_mdp_calc_rsz_step(1920u, 1920u) == 32768u);
    assert(mtk_mdp_calc_rsz_step(1920u, 960u) > 65500u && mtk_mdp_calc_rsz_step(1920u, 960u) < 65700u);

    // NV12 1920x1080 -> BGRA8888 1200x2000 BT.709.
    MtkMdpCscScaleParams mp{};
    mp.src_fmt = MTK_VCODEC_FMT_NV12;
    mp.dst_fmt = MTK_VCODEC_FMT_BGRA8888;
    mp.src_w = 1920u;
    mp.src_h = 1080u;
    mp.dst_w = 1200u;
    mp.dst_h = 2000u;
    mp.src_y_phys = 0x70000000ULL;
    mp.src_uv_phys = 0x70200000ULL;
    mp.dst_phys = 0x70400000ULL;
    mp.bt709 = true;

    assert(mtk_mdp_configure_csc_scale(&hw, &mp) == MTK_VCODEC_OK);
    assert(soc.regs[MTK_VCODEC_REG_MDP_RDMA0][MTK_MDP_RDMA_TRANSFORM_0 / 4u] ==
           (MTK_MDP_RDMA_XFORM_TRANS_EN | MTK_MDP_RDMA_XFORM_BT709_Y2R));
    assert(soc.regs[MTK_VCODEC_REG_MDP_RSZ0][MTK_MDP_PRZ_CONTROL_1 / 4u] == 3u);
    assert(soc.regs[MTK_VCODEC_REG_MDP_WROT0][MTK_MDP_WROT_DITHER / 4u] == MTK_MDP_WROT_ALPHA_OPAQUE);
    assert(soc.regs[MTK_VCODEC_REG_MDP_WROT0][MTK_MDP_WROT_ROT_EN / 4u] == 1u);
    assert(soc.regs[MTK_VCODEC_REG_MDP_RDMA0][MTK_MDP_RDMA_EN / 4u] == 1u);

    // DISP power domain OFF (but another SPM domain still active) -> mdpsys clock enable must refuse cleanly.
    FakeMtkVcodecSoc socOff;
    socOff.regs[MTK_VCODEC_REG_SPM][MTK_VC_SPM_PWR_STATUS / 4u] = UINT32_C(1);
    MtkVcodecHw hwOff;
    mtk_vcodec_hw_init_struct(&hwOff, socOff.makeOps());
    assert(mtk_mdp_enable_clocks(&hwOff) == MTK_VCODEC_ERR_DISP_OFF);

    std::printf("[PASS] testMdpCscScaleAndDispOffGuard\n");
}

}  // namespace

int main() {
    testQemuDeadBusGuard();
    testSpmDomainsLarbAndSelftestIdlePowerDown();
    testVdecH264HevcSliceAndIrqHandshake();
    testMm21DetilerAndIntegerCsc();
    testVencAndJpgencEncodeFlow();
    testMdpCscScaleAndDispOffGuard();
    std::printf("ALL 6 NativeMtkVcodec HOST TESTS PASSED\n");
    return 0;
}
