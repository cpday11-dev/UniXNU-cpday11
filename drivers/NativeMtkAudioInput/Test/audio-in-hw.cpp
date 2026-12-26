// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host ASan/UBSan verification suite for Coolpad CPDAY11 NativeMtkAudioInput
// (MtkAudioInputHw.h):
//   Suite 1: QEMU / dead-bus guard & missing PMIC guard (zero MMIO writes)
//   Suite 2: Non-interference with NativeMtkAudio (DL1 bit 4 / AFE_CONN0,1 / I2S3 untouched)
//   Suite 3: Microphone Capture (UL1/VUL12 + MT6358 AIN0/AIN2 + S32->S16 + cache ranges + ZTS)
//   Suite 4: Earpiece (Receiver) & Headphone (DL2->ADDA + MT6358 RCV/HP + volume scaling + ZTS)
//   Suite 5: Full-duplex simultaneous Capture + Playback + independent stop refcount + exact 128-bit muldiv

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

#include "MtkAudioInputHw.h"

namespace {

struct SimAudioInputHw {
    bool qemu_ff = false;
    bool pmic_ok = true;
    uint32_t write_count = 0u;
    uint64_t time_us = 1000u;

    // Virtual MMIO banks
    std::map<uint32_t, uint32_t> topck;
    std::map<uint32_t, uint32_t> infra;
    std::map<uint32_t, uint32_t> pio;
    std::map<uint32_t, uint32_t> spm;
    std::map<uint32_t, uint32_t> afe;
    std::map<uint16_t, uint16_t> pmic;

    SimAudioInputHw() {
        spm[MTK_AUDIN_SPM_PWR_STATUS] = 0x00000001u;     // valid, AUDIO bit 22 initially 0
        spm[MTK_AUDIN_SPM_PWR_STATUS_2ND] = 0x00000001u;
        spm[MTK_AUDIN_SPM_AUDIO_PWR_CON] = MTK_AUDIN_SPM_SRAM_PDN | MTK_AUDIN_SPM_SRAM_ACK;
        infra[MTK_AUDIN_INFRA_PROT_STA] = MTK_AUDIN_INFRA_PROT_MASK;
        pio[MTK_AUDIN_PIO_DIN0] = 0x12345678u;
        pio[MTK_AUDIN_PIO_MODE21] = 0x00000000u;
        pio[MTK_AUDIN_PIO_MODE22] = 0x00000000u;
        // Pre-seed NativeMtkAudio's active DL1 + I2S3 state to prove 100% non-interference!
        afe[MTK_AFE_IN_AUDIO_TOP_CON0] = MTK_AFE_IN_TOP0_PDN_ADC | MTK_AFE_IN_TOP0_PDN_DAC |
                                         MTK_AFE_IN_TOP0_PDN_PREDIS;
        afe[MTK_AFE_IN_DAC_CON0] = MTK_AFE_IN_DAC_CON0_AFE_ON;
        afe[0x0020u] = (1u << 5);  // AFE_CONN0: DL1_CH1 -> I2S3_CH1
        afe[0x0024u] = (1u << 6);  // AFE_CONN1: DL1_CH2 -> I2S3_CH2
        afe[MTK_AFE_IN_AGENT_ON] = (1u << 4);  // DL1 active!
    }

    static uint32_t read32(void *vctx, unsigned region, uint32_t off) {
        auto *s = static_cast<SimAudioInputHw *>(vctx);
        if (s->qemu_ff) return UINT32_C(0xFFFFFFFF);
        switch (region) {
        case MTK_AUDIN_REG_TOPCKGEN: return s->topck[off];
        case MTK_AUDIN_REG_INFRA_AO: return s->infra[off];
        case MTK_AUDIN_REG_PIO:      return s->pio[off];
        case MTK_AUDIN_REG_SPM:      return s->spm[off];
        case MTK_AUDIN_REG_AFE:      return s->afe[off];
        default:                     return UINT32_C(0xFFFFFFFF);
        }
    }

    static void write32(void *vctx, unsigned region, uint32_t off, uint32_t val) {
        auto *s = static_cast<SimAudioInputHw *>(vctx);
        s->write_count++;
        switch (region) {
        case MTK_AUDIN_REG_TOPCKGEN:
            s->topck[off] = val;
            break;
        case MTK_AUDIN_REG_INFRA_AO:
            s->infra[off] = val;
            if (off == MTK_AUDIN_INFRA_PROT_CLR) {
                s->infra[MTK_AUDIN_INFRA_PROT_STA] &= ~val;
            }
            break;
        case MTK_AUDIN_REG_PIO:
            if (off == MTK_AUDIN_PIO_MODE21_CLR) s->pio[MTK_AUDIN_PIO_MODE21] &= ~val;
            else if (off == MTK_AUDIN_PIO_MODE21_SET) s->pio[MTK_AUDIN_PIO_MODE21] |= val;
            else if (off == MTK_AUDIN_PIO_MODE22_CLR) s->pio[MTK_AUDIN_PIO_MODE22] &= ~val;
            else if (off == MTK_AUDIN_PIO_MODE22_SET) s->pio[MTK_AUDIN_PIO_MODE22] |= val;
            else s->pio[off] = val;
            break;
        case MTK_AUDIN_REG_SPM:
            s->spm[off] = val;
            if (off == MTK_AUDIN_SPM_AUDIO_PWR_CON) {
                if ((val & (MTK_AUDIN_SPM_PWR_ON | MTK_AUDIN_SPM_PWR_ON_2ND)) ==
                    (MTK_AUDIN_SPM_PWR_ON | MTK_AUDIN_SPM_PWR_ON_2ND)) {
                    s->spm[MTK_AUDIN_SPM_PWR_STATUS] |= MTK_AUDIN_SPM_AUDIO_STA_MASK;
                    s->spm[MTK_AUDIN_SPM_PWR_STATUS_2ND] |= MTK_AUDIN_SPM_AUDIO_STA_MASK;
                }
                if ((val & MTK_AUDIN_SPM_SRAM_PDN) == 0u) {
                    s->spm[MTK_AUDIN_SPM_AUDIO_PWR_CON] &= ~MTK_AUDIN_SPM_SRAM_ACK;
                }
            }
            break;
        case MTK_AUDIN_REG_AFE:
            if (off == MTK_AFE_IN_AGENT_ON_SET) {
                s->afe[MTK_AFE_IN_AGENT_ON] |= val;
            } else if (off == MTK_AFE_IN_AGENT_ON_CLR) {
                s->afe[MTK_AFE_IN_AGENT_ON] &= ~val;
            } else {
                s->afe[off] = val;
            }
            break;
        default:
            break;
        }
    }

    static bool pmicAvail(void *vctx) {
        return static_cast<SimAudioInputHw *>(vctx)->pmic_ok;
    }

    static bool pmicRead16(void *vctx, uint16_t reg, uint16_t *out) {
        auto *s = static_cast<SimAudioInputHw *>(vctx);
        if (!s->pmic_ok) return false;
        *out = s->pmic[reg];
        return true;
    }

    static bool pmicWrite16(void *vctx, uint16_t reg, uint16_t val) {
        auto *s = static_cast<SimAudioInputHw *>(vctx);
        if (!s->pmic_ok) return false;
        s->pmic[reg] = val;
        return true;
    }

    static void delayUs(void *vctx, uint32_t us) {
        static_cast<SimAudioInputHw *>(vctx)->time_us += us;
    }

    static uint64_t nowUs(void *vctx) {
        return static_cast<SimAudioInputHw *>(vctx)->time_us;
    }

    MtkAudInHw makeHw() {
        MtkAudInHw h {};
        h.ops.ctx = this;
        h.ops.read32 = &SimAudioInputHw::read32;
        h.ops.write32 = &SimAudioInputHw::write32;
        h.ops.pmic_avail = &SimAudioInputHw::pmicAvail;
        h.ops.pmic_read16 = &SimAudioInputHw::pmicRead16;
        h.ops.pmic_write16 = &SimAudioInputHw::pmicWrite16;
        h.ops.delay_us = &SimAudioInputHw::delayUs;
        h.ops.now_us = &SimAudioInputHw::nowUs;
        return h;
    }
};

void suite1_qemu_and_pmic_guards() {
    SimAudioInputHw sim;
    sim.qemu_ff = true;
    MtkAudInHw hw = sim.makeHw();
    assert(!mtk_audin_hw_present(&hw));
    assert(mtk_audin_hw_init(&hw, MTK_AUDIN_MIC_MAIN_AIN0, MTK_AUDIN_OUT_EARPIECE) == MTK_AUDIN_ERR_NO_HW);
    assert(sim.write_count == 0u);

    sim.qemu_ff = false;
    sim.pmic_ok = false;
    assert(!mtk_audin_hw_present(&hw));
    assert(mtk_audin_hw_init(&hw, MTK_AUDIN_MIC_MAIN_AIN0, MTK_AUDIN_OUT_EARPIECE) == MTK_AUDIN_ERR_NO_PMIC);
    assert(sim.write_count == 0u);
}

void suite2_init_and_non_interference() {
    SimAudioInputHw sim;
    MtkAudInHw hw = sim.makeHw();
    assert(mtk_audin_hw_init(&hw, MTK_AUDIN_MIC_MAIN_AIN0, MTK_AUDIN_OUT_EARPIECE) == MTK_AUDIN_OK);
    assert(hw.initialized && hw.spm_powered && hw.codec_ready);

    // Verify SPM AUDIO powered + VAUD28 enabled + NativeMtkAudio DL1/I2S3 untouched!
    assert((sim.spm[MTK_AUDIN_SPM_PWR_STATUS] & MTK_AUDIN_SPM_AUDIO_STA_MASK) != 0u);
    assert((sim.pmic[MT6358_REG_LDO_VAUD28_CON0] & MT6358_VAUD28_EN_BIT) != 0u);
    assert(sim.pmic[MT6358_REG_DRV_CON3] == 0x8888u);
    assert(sim.afe[0x0020u] == (1u << 5));
    assert(sim.afe[0x0024u] == (1u << 6));
    assert((sim.afe[MTK_AFE_IN_AGENT_ON] & (1u << 4)) != 0u);
}

void suite3_capture_ul1_and_pcm_ring() {
    SimAudioInputHw sim;
    MtkAudInHw hw = sim.makeHw();
    assert(mtk_audin_hw_init(&hw, MTK_AUDIN_MIC_MAIN_AIN0, MTK_AUDIN_OUT_EARPIECE) == MTK_AUDIN_OK);

    // Reject invalid 35-bit DMA address
    assert(mtk_audin_start_capture(&hw, UINT64_C(0x400000000), MTK_AUDIN_DMA_BYTES) == MTK_AUDIN_ERR_INVAL);

    const uint64_t ul_phys = UINT64_C(0x280000000); // 34-bit high address test!
    assert(mtk_audin_start_capture(&hw, ul_phys, MTK_AUDIN_DMA_BYTES) == MTK_AUDIN_OK);
    assert(hw.ul_running);

    // Check AFE VUL12 registers, crossbar, 35Hz HPF IIR, atomic agent bit 31, and DL1 bit 4 preserved
    assert(sim.afe[MTK_AFE_VUL12_BASE] == 0x80000000u);
    assert(sim.afe[MTK_AFE_VUL12_BASE_MSB] == 2u);
    assert((sim.afe[MTK_AFE_IN_AGENT_ON] & MTK_AFE_IN_AGENT_VUL12_BIT) != 0u);
    assert((sim.afe[MTK_AFE_IN_AGENT_ON] & (1u << 4)) != 0u); // DL1 intact!
    assert((sim.afe[MTK_AFE_IN_CONN21] & MTK_AFE_IN_CONN21_ADDA_CH1) != 0u);
    assert((sim.afe[MTK_AFE_IN_CONN22] & MTK_AFE_IN_CONN22_ADDA_CH2) != 0u);
    assert(sim.afe[MTK_AFE_ADDA_IIR_COEF_04_03] == 0x00003FB8u);
    assert((sim.pio[MTK_AUDIN_PIO_MODE21] & MTK_AUDIN_GPIO_MISO_MASK21) == MTK_AUDIN_GPIO_MISO_FUNC21);
    assert((sim.pio[MTK_AUDIN_PIO_MODE22] & MTK_AUDIN_GPIO_MISO_MASK22) == MTK_AUDIN_GPIO_MISO_FUNC22);

    // Check MT6358 Main Mic AIN0 (mux=1), gain=4 (+24 dB), MICBIAS0 1.9V, UL_SRC ON
    assert(((sim.pmic[MT6358_REG_AUDENC_ANA_CON0] >> 6) & 0x3u) == MT6358_PGA_MUX_AIN0);
    assert(((sim.pmic[MT6358_REG_AUDENC_ANA_CON0] >> 8) & 0x7u) == 4u);
    assert((sim.pmic[MT6358_REG_AUDENC_ANA_CON9] & 0x00FFu) == 0x0021u);
    assert((sim.pmic[MT6358_REG_AFE_UL_SRC_CON0L] & 1u) == 1u);

    // Live mic switch to Sub Mic AIN2 (mux=3)
    assert(mtk_audin_pmic_set_mic_input(&hw, MTK_AUDIN_MIC_SUB_AIN2, 4u));
    assert(((sim.pmic[MT6358_REG_AUDENC_ANA_CON0] >> 6) & 0x3u) == MT6358_PGA_MUX_AIN2);
    assert(((sim.pmic[MT6358_REG_AUDENC_ANA_CON1] >> 6) & 0x3u) == MT6358_PGA_MUX_AIN2);

    // Test 34-bit VUL12_CUR read + wraparound capture + cache invalidate ranges + S32->S16 + ZTS
    std::vector<int32_t> dma_buf(MTK_AUDIN_RING_FRAMES * 2u, 0);
    std::vector<int16_t> ca_buf(MTK_AUDIN_RING_FRAMES * 2u, 0);
    for (uint32_t f = 0u; f < MTK_AUDIN_RING_FRAMES; ++f) {
        const int16_t l = static_cast<int16_t>((f * 17u) - 16000);
        const int16_t r = static_cast<int16_t>(16000 - (f * 13u));
        dma_buf[f * 2u + 0u] = static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint16_t>(l)) << 16);
        dma_buf[f * 2u + 1u] = static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint16_t>(r)) << 16);
    }

    MtkAudInTimebase tb {};
    assert(mtk_audin_timebase_init(48000u, 125u, 3u, &tb));
    MtkAudInRingState rst {};
    mtk_audin_ring_reset(&rst, UINT64_C(1000000), true, 4000u);

    // Hardware advances across ring boundary: 4000 -> 104 (200 frames wrapped!)
    const uint64_t cur_addr = ul_phys + 104u * 8u;
    sim.afe[MTK_AFE_VUL12_CUR] = static_cast<uint32_t>(cur_addr & UINT32_C(0xFFFFFFFF));
    sim.afe[MTK_AFE_VUL12_CUR_MSB] = static_cast<uint32_t>(cur_addr >> 32);
    uint32_t hw_slot = 0u;
    assert(mtk_audin_read_cursor_frame(&hw, true, &hw_slot) && hw_slot == 104u);
    assert(mtk_audin_advance_cursor(&rst, hw_slot, MTK_AUDIN_RING_FRAMES) == 200u);

    MtkAudInDirtyRanges inv {};
    assert(mtk_audin_capture_prepare(&rst, MTK_AUDIN_RING_FRAMES, &inv) == 200u);
    assert(inv.count == 2u);
    assert(inv.off[0] == 4000u * 8u && inv.len[0] == 96u * 8u);
    assert(inv.off[1] == 0u && inv.len[1] == 104u * 8u);
    assert(mtk_audin_capture_step(&rst, dma_buf.data(), ca_buf.data(), MTK_AUDIN_RING_FRAMES, nullptr) == 200u);
    assert(ca_buf[4000u * 2u] == static_cast<int16_t>(dma_buf[4000u * 2u] >> 16));
    assert(ca_buf[103u * 2u + 1u] == static_cast<int16_t>(dma_buf[103u * 2u + 1u] >> 16));

    // Advance past 4096 total frames -> ZTS wrap emitted
    assert(mtk_audin_advance_cursor(&rst, 0u, MTK_AUDIN_RING_FRAMES) == 3992u);
    uint64_t st_out = 0u, ht_out = 0u;
    assert(mtk_audin_zts_update(&rst, &tb, UINT64_C(3048000), MTK_AUDIN_RING_FRAMES, &st_out, &ht_out));
    assert(st_out == 4096u && rst.wrap_count == 1u);

    mtk_audin_stop_capture(&hw);
    assert(!hw.ul_running);
    assert((sim.afe[MTK_AFE_IN_AGENT_ON] & MTK_AFE_IN_AGENT_VUL12_BIT) == 0u);
    assert((sim.afe[MTK_AFE_IN_AGENT_ON] & (1u << 4)) != 0u); // DL1 STILL untouched!
    assert((sim.afe[MTK_AFE_IN_DAC_CON0] & MTK_AFE_IN_DAC_CON0_AFE_ON) != 0u); // AFE_ON preserved!
    assert(sim.pmic[MT6358_REG_AUDENC_ANA_CON9] == 0x0000u);
}

void suite4_playback_dl2_earpiece_and_headphone() {
    SimAudioInputHw sim;
    MtkAudInHw hw = sim.makeHw();
    assert(mtk_audin_hw_init(&hw, MTK_AUDIN_MIC_MAIN_AIN0, MTK_AUDIN_OUT_EARPIECE) == MTK_AUDIN_OK);

    // Volume mapping verification
    assert(mtk_audin_volume_to_dl_pga(0u) == MT6358_DL_GAIN_N40DB);
    assert(mtk_audin_volume_to_dl_pga(100u) == MT6358_DL_GAIN_8DB);
    assert(mtk_audin_volume_to_dl_pga(50u) == 9u);

    // 1. Earpiece (Receiver) start -> verify DL2 + ADDA DL + RCV Mux + volume update -> stop
    const uint64_t dl_phys = UINT64_C(0x140000000);
    assert(mtk_audin_start_playback(&hw, MTK_AUDIN_OUT_EARPIECE, dl_phys, MTK_AUDIN_DMA_BYTES) == MTK_AUDIN_OK);
    assert(hw.dl_running);
    assert((sim.afe[MTK_AFE_IN_AGENT_ON] & MTK_AFE_IN_AGENT_DL2_BIT) != 0u);
    assert((sim.afe[MTK_AFE_IN_CONN3] & MTK_AFE_IN_CONN3_DL2_CH1) != 0u);
    assert((sim.afe[MTK_AFE_IN_CONN4] & MTK_AFE_IN_CONN4_DL2_CH2) != 0u);
    assert(sim.pmic[MT6358_REG_AUDDEC_ANA_CON6] == 0x009Bu); // HS MUX -> Audio DAC
    assert((sim.pio[MTK_AUDIN_PIO_MODE21] & MTK_AUDIN_GPIO_MOSI_MASK21) == MTK_AUDIN_GPIO_MOSI_FUNC21);

    assert(mtk_audin_pmic_apply_dl_volume(&hw, 100u));
    assert(sim.pmic[MT6358_REG_ZCD_CON3] == MT6358_DL_GAIN_8DB);

    // Verify S16 -> S32 MSB with Q15 volume & dirty range tracking
    std::vector<int16_t> ca_buf(MTK_AUDIN_RING_FRAMES * 2u, 16384);
    std::vector<int32_t> dma_buf(MTK_AUDIN_RING_FRAMES * 2u, 0);
    MtkAudInRingState rst {};
    mtk_audin_ring_reset(&rst, UINT64_C(500000), true, 3900u);
    MtkAudInDirtyRanges dirty {};
    const uint32_t fed = mtk_audin_playback_step(&rst, ca_buf.data(), dma_buf.data(),
                                                 MTK_AUDIN_RING_FRAMES, 384u, 100u, &dirty);
    assert(fed == 384u && dirty.count == 2u);
    assert(dma_buf[3900u * 2u] == (16384 << 16));
    assert(dma_buf[0] == (16384 << 16));

    mtk_audin_stop_playback(&hw);
    assert(!hw.dl_running);
    assert((sim.afe[MTK_AFE_IN_AGENT_ON] & MTK_AFE_IN_AGENT_DL2_BIT) == 0u);
    assert(sim.pmic[MT6358_REG_ZCD_CON3] == MT6358_DL_GAIN_N40DB);

    // 2. Headphone L/R start -> verify HPL/HPR DAC mux + stereo ZCD_CON2 -> stop
    assert(mtk_audin_start_playback(&hw, MTK_AUDIN_OUT_HEADPHONE, dl_phys, MTK_AUDIN_DMA_BYTES) == MTK_AUDIN_OK);
    assert(sim.pmic[MT6358_REG_AUDDEC_ANA_CON0] == 0x3AFFu);
    assert(mtk_audin_pmic_apply_dl_volume(&hw, 0u));
    assert((sim.pmic[MT6358_REG_ZCD_CON2] & MT6358_DL_GAIN_STEREO_MASK) == MT6358_DL_GAIN_N40DB_STEREO);
    mtk_audin_stop_playback(&hw);
    assert((sim.pmic[MT6358_REG_AUDDEC_ANA_CON0] & 0x0FFFu) == 0u);
}

void suite5_fullduplex_and_muldiv64() {
    SimAudioInputHw sim;
    MtkAudInHw hw = sim.makeHw();
    assert(mtk_audin_hw_init(&hw, MTK_AUDIN_MIC_MAIN_AIN0, MTK_AUDIN_OUT_EARPIECE) == MTK_AUDIN_OK);

    const uint64_t ul_phys = UINT64_C(0x100000000);
    const uint64_t dl_phys = UINT64_C(0x100010000);
    assert(mtk_audin_start_capture(&hw, ul_phys, MTK_AUDIN_DMA_BYTES) == MTK_AUDIN_OK);
    assert(mtk_audin_start_playback(&hw, MTK_AUDIN_OUT_EARPIECE, dl_phys, MTK_AUDIN_DMA_BYTES) == MTK_AUDIN_OK);
    assert(hw.ul_running && hw.dl_running);

    // Stopping capture must keep ADDA_AFE_ON + PMIC AFE_ON alive for active DL2 playback!
    mtk_audin_stop_capture(&hw);
    assert(!hw.ul_running && hw.dl_running);
    assert((sim.afe[MTK_AFE_ADDA_UL_DL_CON0] & MTK_ADDA_AFE_ON) != 0u);
    assert((sim.pmic[MT6358_REG_AFE_UL_DL_CON0] & 1u) != 0u);

    // Stopping playback now cleanly powers down shared ADDA_AFE_ON + PMIC clocks
    mtk_audin_stop_playback(&hw);
    assert(!hw.ul_running && !hw.dl_running);
    assert((sim.afe[MTK_AFE_ADDA_UL_DL_CON0] & MTK_ADDA_AFE_ON) == 0u);
    assert((sim.pmic[MT6358_REG_AFE_UL_DL_CON0] & 1u) == 0u);
    assert((sim.afe[MTK_AFE_IN_AGENT_ON] & (1u << 4)) != 0u); // DL1 STILL alive!

    // Verify exact 128-bit muldiv64_floor (including overflow path where r * b > UINT64_MAX)
    assert(mtk_audin_muldiv64_floor(UINT64_C(24000000), UINT64_C(125), UINT64_C(3000)) == UINT64_C(1000000));
    const uint64_t big_a = UINT64_C(0xFFFFFFFF00000001);
    const uint64_t big_b = UINT64_C(0x0000000100000000);
    const uint64_t big_d = UINT64_C(0xFFFFFFFFFFFFFFFF);
    const uint64_t res = mtk_audin_muldiv64_floor(big_a, big_b, big_d);
    assert(res == UINT64_C(0x00000000FFFFFFFF));
}

}  // namespace

int main() {
    suite1_qemu_and_pmic_guards();
    suite2_init_and_non_interference();
    suite3_capture_ul1_and_pcm_ring();
    suite4_playback_dl2_earpiece_and_headphone();
    suite5_fullduplex_and_muldiv64();
    std::printf("NativeMtkAudioInput MtkAudioInputHw host tests: ALL 5 SUITES PASSED\n");
    return 0;
}
