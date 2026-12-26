// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host ASan/UBSan test suite for Coolpad CPDAY11 NativeMtkAudio (MtkAfeAudio.h).
// Exercises:
//   1. QEMU / non-MT6789 0xFFFFFFFF MMIO guard (clean no-op, zero writes)
//   2. SPM MT6789_POWER_DOMAIN_AUDIO power-on & infracfg_ao bus-prot release
//   3. APLL2 (196.608 MHz), topckgen muxes & I2S3 MCLK (6.144 MHz), pinmux & IOCFG
//   4. I2C3 polled PIO 3-byte write, WRRD repeated-start 1B-wr/2B-rd read, NACK & timeout
//   5. AW88394 chip ID (0x2049), exact 47-reg DSP-bypass init (REG 0x04 |= BIT(2)),
//      strict ordering: unmute ONLY AFTER AFE DL1 + I2S3 clocks run (incl. CCO_MUX mode-2
//      PLL lock fallback), rollback on PLL/amp lock failure, mute strictly BEFORE stop
//   6. AFE DL1 -> I2S3 register setup (CONN0 b5, CONN1 b6, CONN_24BIT, DL1_CON0,
//      34-bit BASE/END/MSB, I2S_CON3, DAC_CON0 b0, MT6789 AFE_AGENT_ON@0x1B00 b4)
//      and AFE_DL1_CUR cursor readout + ring wrap delta math
//   7. PCM 16-bit -> 32-bit MSB-aligned Q15 volume scaling (0..100, INT16_MIN safety),
//      ring wraparound copy, dirty flush spans, and consumed CoreAudio ring zeroing
//   8. Overflow-safe GCD timebase and hardware-DMA-locked ZeroTimeStamp interpolation

#include "MtkAfeAudio.h"

#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace {

struct WriteEvent {
    unsigned region;
    uint32_t off;
    uint32_t val;
    bool is16;
};

struct AwWriteEvent {
    uint8_t reg;
    uint16_t val;
    bool afe_running_at_write;
};

struct FakeMtkAudioHw {
    // MMIO backing pages (all 4 KiB except AFE = 8 KiB)
    uint32_t regs[MTK_AUDIO_REG_COUNT][0x2000 / 4] = {};
    uint64_t time_us = 1000u;
    bool qemu_mode = false;

    // SPM behavior knobs
    bool spm_timeout = false;
    bool spm_powered_on = false;
    bool clocks_ready_before_spm = false;
    bool peri_dcm_set_after_spm = false;

    // I2C3 FIFO & AW88394 slave simulator
    uint16_t aw_regs[0x80] = {};
    uint8_t i2c_tx_fifo[16] = {};
    uint32_t i2c_tx_len = 0u;
    uint8_t i2c_rx_fifo[16] = {};
    uint32_t i2c_rx_idx = 0u;
    uint32_t i2c_rx_len = 0u;
    bool i2c_force_nack = false;
    bool i2c_force_timeout = false;
    bool aw_require_mode2_pll = false;
    bool aw_mode2_saw_divided = false;
    bool aw_fail_amp_ready = false;
    uint32_t aw_reset_low_seen = 0u;
    uint32_t aw_reset_high_after_low = 0u;

    std::vector<WriteEvent> mmio_log;
    std::vector<AwWriteEvent> aw_log;

    FakeMtkAudioHw() {
        // Default initial HW state on MT6789 before audio bringup:
        // SPM audio domain off (SRAM_PDN_ACK=1, PWR_STATUS b22=0), bus prot asserted (0x10),
        // audio SPM clocks gated (AUD_INTBUS_SEL PDN=1, IFRAO_AUDIO=1, IFRAO_AUDIO_26M=1).
        regs[MTK_AUDIO_REG_SPM][MTK_SPM_AUDIO_PWR_CON / 4] = MTK_SPM_AUDIO_SRAM_PDN | MTK_SPM_AUDIO_SRAM_ACK |
                                                             MTK_SPM_PWR_ISO_BIT | MTK_SPM_PWR_CLK_DIS_BIT;
        regs[MTK_AUDIO_REG_INFRA_AO][MTK_INFRA_AUDIO_PROT_STA / 4] = MTK_INFRA_AUDIO_PROT_MASK;
        regs[MTK_AUDIO_REG_TOPCKGEN][MTK_TOP_CLK_CFG_8 / 4] = (UINT32_C(1) << 7);
        regs[MTK_AUDIO_REG_INFRA_AO][0x0094 / 4] = MTK_INFRA_CG1_AUDIO;       // IFRAO1 CG_STA (1=gated)
        regs[MTK_AUDIO_REG_INFRA_AO][0x00AC / 4] = MTK_INFRA_CG2_AUDIO_26M;   // IFRAO2 CG_STA (1=gated)
        regs[MTK_AUDIO_REG_TOPCKGEN][MTK_TOP_CLK_CFG_10 / 4] = (2u << 8) | (1u << 15);
        regs[MTK_AUDIO_REG_PIO][MTK_PIO_DIN0 / 4] = 0x00001234u;
        // AW88394 chip ID
        aw_regs[MTK_AW88394_REG_ID] = MTK_AW88394_CHIP_ID;
        aw_regs[MTK_AW88394_REG_SYSINT] = 0x0011u;
    }

    bool afeClocksAndDl1Running() const {
        const uint32_t i2s3 = regs[MTK_AUDIO_REG_AFE][MTK_AFE_I2S_CON3 / 4];
        const uint32_t dac0 = regs[MTK_AUDIO_REG_AFE][MTK_AFE_DAC_CON0 / 4];
        const uint32_t agent = regs[MTK_AUDIO_REG_AFE][MTK_AFE_AGENT_ON / 4];
        return (i2s3 & (MTK_AFE_I2S_CON3_EN | MTK_AFE_I2S_CON3_HD_EN)) ==
                   (MTK_AFE_I2S_CON3_EN | MTK_AFE_I2S_CON3_HD_EN) &&
               (dac0 & MTK_AFE_DAC_CON0_AFE_ON) != 0u &&
               (agent & MTK_AFE_AGENT_DL1_ON_BIT) != 0u;
    }

    uint16_t computeAwSysst() const {
        const uint16_t sysctrl = aw_regs[MTK_AW88394_REG_SYSCTRL];
        if ((sysctrl & MTK_AW88394_SYSCTRL_PWDN) != 0u) {
            return 0x0000u;
        }
        if (!afeClocksAndDl1Running()) {
            // Without live I2S3 BCLK/LRCK, AW88394 cannot lock PLL/CLKS!
            return 0x0020u;  // NOCLKS
        }
        if (aw_require_mode2_pll && !aw_mode2_saw_divided) {
            return 0x0010u;  // CLKS only, PLLS=0 until mode-2 recovery runs
        }
        uint16_t st = MTK_AW88394_SYSST_PLL_OK;
        if ((sysctrl & MTK_AW88394_SYSCTRL_AMPPD) == 0u && !aw_fail_amp_ready) {
            st = MTK_AW88394_SYSST_AMP_OK;
        }
        return st;
    }

    void handleI2cStart() {
        if (i2c_force_timeout) {
            regs[MTK_AUDIO_REG_I2C3][MTK_I2C_REG_INTR_STAT / 4] = 0u;
            return;
        }
        const uint16_t slave = static_cast<uint16_t>(regs[MTK_AUDIO_REG_I2C3][MTK_I2C_REG_SLAVE_ADDR / 4] & 0xFFFFu);
        const uint8_t addr7 = static_cast<uint8_t>(slave >> 1);
        const uint16_t ctrl = static_cast<uint16_t>(regs[MTK_AUDIO_REG_I2C3][MTK_I2C_REG_CONTROL / 4] & 0xFFFFu);
        const uint16_t txlen = static_cast<uint16_t>(regs[MTK_AUDIO_REG_I2C3][MTK_I2C_REG_TRANSFER_LEN / 4] & 0xFFFFu);
        const uint16_t rxlen = static_cast<uint16_t>(regs[MTK_AUDIO_REG_I2C3][MTK_I2C_REG_TRANSFER_LEN_AUX / 4] & 0xFFFFu);

        if (i2c_force_nack || addr7 != MTK_AW88394_I2C_ADDR) {
            regs[MTK_AUDIO_REG_I2C3][MTK_I2C_REG_INTR_STAT / 4] = MTK_I2C_INTR_ACKERR;
            return;
        }

        const bool is_wrrd = (ctrl & (MTK_I2C_CTRL_DIR_CHANGE | MTK_I2C_CTRL_RS)) ==
                             (MTK_I2C_CTRL_DIR_CHANGE | MTK_I2C_CTRL_RS);
        if (is_wrrd) {
            assert(txlen == 1u && rxlen == 2u && i2c_tx_len == 1u);
            const uint8_t reg = i2c_tx_fifo[0];
            uint16_t val = 0u;
            if (reg == MTK_AW88394_REG_SYSST) {
                val = computeAwSysst();
            } else if (reg == MTK_AW88394_REG_SYSINT) {
                val = aw_regs[reg];
                aw_regs[reg] = 0u;  // read-to-clear
            } else if (reg < 0x80u) {
                val = aw_regs[reg];
            }
            i2c_rx_fifo[0] = static_cast<uint8_t>((val >> 8) & 0xFFu);
            i2c_rx_fifo[1] = static_cast<uint8_t>(val & 0xFFu);
            i2c_rx_idx = 0u;
            i2c_rx_len = 2u;
        } else {
            assert(txlen == 3u && i2c_tx_len == 3u);
            const uint8_t reg = i2c_tx_fifo[0];
            const uint16_t val = static_cast<uint16_t>((static_cast<uint16_t>(i2c_tx_fifo[1]) << 8) |
                                                       static_cast<uint16_t>(i2c_tx_fifo[2]));
            assert(reg < 0x80u);
            aw_regs[reg] = val;
            if (reg == MTK_AW88394_REG_PLLCTRL1 && (val & MTK_AW88394_PLLCTRL1_CCO_MUX) == 0u) {
                aw_mode2_saw_divided = true;
            }
            aw_log.push_back({reg, val, afeClocksAndDl1Running()});
        }
        regs[MTK_AUDIO_REG_I2C3][MTK_I2C_REG_INTR_STAT / 4] = MTK_I2C_INTR_TRANSAC_COMP;
    }

    static uint32_t rd32(void *p, unsigned region, uint32_t off) {
        auto *f = static_cast<FakeMtkAudioHw *>(p);
        if (f->qemu_mode) {
            return UINT32_C(0xFFFFFFFF);
        }
        assert(region < MTK_AUDIO_REG_COUNT && off < 0x2000u && (off & 3u) == 0u);
        return f->regs[region][off / 4];
    }

    static void wr32(void *p, unsigned region, uint32_t off, uint32_t val) {
        auto *f = static_cast<FakeMtkAudioHw *>(p);
        assert(!f->qemu_mode && "QEMU guard must prevent any MMIO write");
        assert(region < MTK_AUDIO_REG_COUNT && off < 0x2000u && (off & 3u) == 0u);
        f->mmio_log.push_back({region, off, val, false});

        // Handle SET/CLR register pairs cleanly.
        if (region == MTK_AUDIO_REG_TOPCKGEN) {
            if (off == MTK_TOP_CLK_CFG_7_CLR)  { f->regs[region][MTK_TOP_CLK_CFG_7 / 4] &= ~val; return; }
            if (off == MTK_TOP_CLK_CFG_7_SET)  { f->regs[region][MTK_TOP_CLK_CFG_7 / 4] |= val;  return; }
            if (off == MTK_TOP_CLK_CFG_8_CLR)  { f->regs[region][MTK_TOP_CLK_CFG_8 / 4] &= ~val; return; }
            if (off == MTK_TOP_CLK_CFG_8_SET)  { f->regs[region][MTK_TOP_CLK_CFG_8 / 4] |= val;  return; }
            if (off == MTK_TOP_CLK_CFG_10_CLR) { f->regs[region][MTK_TOP_CLK_CFG_10 / 4] &= ~val; return; }
            if (off == MTK_TOP_CLK_CFG_10_SET) { f->regs[region][MTK_TOP_CLK_CFG_10 / 4] |= val;  return; }
            if (off == MTK_TOP_CLK_CFG_12_CLR) { f->regs[region][MTK_TOP_CLK_CFG_12 / 4] &= ~val; return; }
            if (off == MTK_TOP_CLK_CFG_12_SET) { f->regs[region][MTK_TOP_CLK_CFG_12 / 4] |= val;  return; }
            if (off == MTK_TOP_CLK_CFG_13_CLR) { f->regs[region][MTK_TOP_CLK_CFG_13 / 4] &= ~val; return; }
            if (off == MTK_TOP_CLK_CFG_13_SET) { f->regs[region][MTK_TOP_CLK_CFG_13 / 4] |= val;  return; }
            if (off == MTK_TOP_CLK_CFG_15_CLR) { f->regs[region][MTK_TOP_CLK_CFG_15 / 4] &= ~val; return; }
            if (off == MTK_TOP_CLK_CFG_15_SET) { f->regs[region][MTK_TOP_CLK_CFG_15 / 4] |= val;  return; }
        }
        if (region == MTK_AUDIO_REG_PIO) {
            if (off == MTK_PIO_DIR1_SET)   { f->regs[region][MTK_PIO_DIR1 / 4] |= val;   return; }
            if (off == MTK_PIO_DOUT1_SET)  {
                f->regs[region][MTK_PIO_DOUT1 / 4] |= val;
                if ((val & MTK_GPIO35_BIT) != 0u && f->aw_reset_low_seen > 0u) {
                    f->aw_reset_high_after_low++;
                }
                return;
            }
            if (off == MTK_PIO_DOUT1_CLR)  {
                f->regs[region][MTK_PIO_DOUT1 / 4] &= ~val;
                if ((val & MTK_GPIO35_BIT) != 0u) {
                    f->aw_reset_low_seen++;
                }
                return;
            }
            if (off == MTK_PIO_MODE4_CLR)  { f->regs[region][MTK_PIO_MODE4 / 4] &= ~val;  return; }
            if (off == MTK_PIO_MODE4_SET)  { f->regs[region][MTK_PIO_MODE4 / 4] |= val;   return; }
            if (off == MTK_PIO_MODE6_CLR)  { f->regs[region][MTK_PIO_MODE6 / 4] &= ~val;  return; }
            if (off == MTK_PIO_MODE6_SET)  { f->regs[region][MTK_PIO_MODE6 / 4] |= val;   return; }
            if (off == MTK_PIO_MODE17_CLR) { f->regs[region][MTK_PIO_MODE17 / 4] &= ~val; return; }
            if (off == MTK_PIO_MODE17_SET) { f->regs[region][MTK_PIO_MODE17 / 4] |= val;  return; }
        }

        if (region == MTK_AUDIO_REG_INFRA_AO) {
            if (off == MTK_INFRA_CG1_CLR) { f->regs[region][0x0094 / 4] &= ~val; return; }
            if (off == MTK_INFRA_CG2_CLR) { f->regs[region][0x00AC / 4] &= ~val; return; }
            if (off == MTK_INFRA_PERI_BUS_DCM_CTRL && (val & MTK_INFRA_PERI_DCM_AUD_BIT) != 0u) {
                assert(f->spm_powered_on && "PERI_BUS_DCM_CTRL bit 29 must be set AFTER SPM power-on");
                f->peri_dcm_set_after_spm = true;
            }
        }

        f->regs[region][off / 4] = val;

        if (region == MTK_AUDIO_REG_SPM && off == MTK_SPM_AUDIO_PWR_CON && !f->spm_timeout) {
            // Verify MT6789_POWER_DOMAIN_AUDIO clocks are ALREADY ungated before SPM power-on
            // (mt6789.dtsi:537-545, mtk-pm-domains.c:707 scpsys_power_on).
            const bool intbus_on = (f->regs[MTK_AUDIO_REG_TOPCKGEN][MTK_TOP_CLK_CFG_8 / 4] & (UINT32_C(1) << 7)) == 0u;
            const bool infra_aud_on = (f->regs[MTK_AUDIO_REG_INFRA_AO][0x0094 / 4] & MTK_INFRA_CG1_AUDIO) == 0u;
            const bool infra_26m_on = (f->regs[MTK_AUDIO_REG_INFRA_AO][0x00AC / 4] & MTK_INFRA_CG2_AUDIO_26M) == 0u;
            assert(intbus_on && infra_aud_on && infra_26m_on &&
                   "AUD_INTBUS_SEL, IFRAO_AUDIO, and IFRAO_AUDIO_26M must be enabled BEFORE SPM power-on");
            f->clocks_ready_before_spm = true;
            if ((val & (MTK_SPM_PWR_ON_BIT | MTK_SPM_PWR_ON_2ND_BIT)) ==
                (MTK_SPM_PWR_ON_BIT | MTK_SPM_PWR_ON_2ND_BIT)) {
                f->regs[region][MTK_SPM_PWR_STATUS / 4] |= MTK_SPM_AUDIO_STA_MASK;
                f->regs[region][MTK_SPM_PWR_STATUS_2ND / 4] |= MTK_SPM_AUDIO_STA_MASK;
            }
            if ((val & MTK_SPM_AUDIO_SRAM_PDN) == 0u) {
                f->regs[region][MTK_SPM_AUDIO_PWR_CON / 4] &= ~MTK_SPM_AUDIO_SRAM_ACK;
            }
        }
        if (region == MTK_AUDIO_REG_INFRA_AO && off == MTK_INFRA_AUDIO_PROT_CLR && !f->spm_timeout) {
            f->regs[region][MTK_INFRA_AUDIO_PROT_STA / 4] &= ~val;
            if ((f->regs[region][MTK_INFRA_AUDIO_PROT_STA / 4] & MTK_INFRA_AUDIO_PROT_MASK) == 0u) {
                f->spm_powered_on = true;
            }
        }
    }

    static uint16_t rd16(void *p, unsigned region, uint32_t off) {
        auto *f = static_cast<FakeMtkAudioHw *>(p);
        if (f->qemu_mode) {
            return UINT16_C(0xFFFF);
        }
        assert(region == MTK_AUDIO_REG_I2C3 && off < 0x1000u && (off & 1u) == 0u);
        if (off == MTK_I2C_REG_DATA_PORT) {
            assert(f->i2c_rx_idx < f->i2c_rx_len);
            return f->i2c_rx_fifo[f->i2c_rx_idx++];
        }
        return static_cast<uint16_t>(f->regs[region][off / 4] & 0xFFFFu);
    }

    static void wr16(void *p, unsigned region, uint32_t off, uint16_t val) {
        auto *f = static_cast<FakeMtkAudioHw *>(p);
        assert(!f->qemu_mode && "QEMU guard must prevent any MMIO write");
        assert(region == MTK_AUDIO_REG_I2C3 && off < 0x1000u && (off & 1u) == 0u);
        f->mmio_log.push_back({region, off, val, true});
        if (off == MTK_I2C_REG_FIFO_ADDR_CLR && (val & 1u) != 0u) {
            f->i2c_tx_len = 0u;
            f->i2c_rx_idx = 0u;
            f->i2c_rx_len = 0u;
            return;
        }
        if (off == MTK_I2C_REG_DATA_PORT) {
            assert(f->i2c_tx_len < sizeof(f->i2c_tx_fifo));
            f->i2c_tx_fifo[f->i2c_tx_len++] = static_cast<uint8_t>(val & 0xFFu);
            return;
        }
        if (off == MTK_I2C_REG_INTR_STAT) {
            f->regs[region][off / 4] &= ~static_cast<uint32_t>(val);
            return;
        }
        f->regs[region][off / 4] = val;
        if (off == MTK_I2C_REG_START && (val & MTK_I2C_START_TRANSAC) != 0u) {
            f->handleI2cStart();
        }
    }

    static void delayUs(void *p, uint32_t us) {
        static_cast<FakeMtkAudioHw *>(p)->time_us += us;
    }

    static uint64_t nowUs(void *p) {
        auto *f = static_cast<FakeMtkAudioHw *>(p);
        f->time_us += 1u;
        return f->time_us;
    }

    MtkAudioHw makeHw() {
        MtkAudioHw hw = {};
        hw.ops.ctx = this;
        hw.ops.read32 = &rd32;
        hw.ops.write32 = &wr32;
        hw.ops.read16 = &rd16;
        hw.ops.write16 = &wr16;
        hw.ops.delay_us = &delayUs;
        hw.ops.now_us = &nowUs;
        return hw;
    }
};

void testQemuGuard() {
    FakeMtkAudioHw fake;
    fake.qemu_mode = true;
    MtkAudioHw hw = fake.makeHw();
    assert(!mtk_audio_hw_present(&hw));
    assert(mtk_audio_hw_init(&hw) == MTK_AUDIO_ERR_NO_HW);
    assert(fake.mmio_log.empty());
    assert(!hw.spm_powered && !hw.clocks_ready && !hw.aw_initialized);
}

void testSpmClocksPinmuxAndAw88394Init() {
    FakeMtkAudioHw fake;
    MtkAudioHw hw = fake.makeHw();
    assert(mtk_audio_hw_present(&hw));
    assert(mtk_audio_hw_init(&hw) == MTK_AUDIO_OK);

    // 1. Clocks enabled BEFORE SPM power-on; SPM enabled, SRAM enabled, bus prot released,
    //    and PERI_BUS_DCM_CTRL bit 29 set AFTER SPM power-on.
    assert(fake.clocks_ready_before_spm);
    assert(fake.spm_powered_on);
    assert(fake.peri_dcm_set_after_spm);
    assert(hw.spm_powered);
    const uint32_t pwrCon = fake.regs[MTK_AUDIO_REG_SPM][MTK_SPM_AUDIO_PWR_CON / 4];
    assert((pwrCon & (MTK_SPM_PWR_ON_BIT | MTK_SPM_PWR_ON_2ND_BIT | MTK_SPM_PWR_RST_B_BIT)) ==
           (MTK_SPM_PWR_ON_BIT | MTK_SPM_PWR_ON_2ND_BIT | MTK_SPM_PWR_RST_B_BIT));
    assert((pwrCon & (MTK_SPM_PWR_ISO_BIT | MTK_SPM_PWR_CLK_DIS_BIT | MTK_SPM_AUDIO_SRAM_PDN)) == 0u);
    assert((fake.regs[MTK_AUDIO_REG_INFRA_AO][MTK_INFRA_AUDIO_PROT_STA / 4] & MTK_INFRA_AUDIO_PROT_MASK) == 0u);

    // 2. APLL2 @ 196.608 MHz, I2S3 MCLK = 6.144 MHz (/32 -> DIV3=31), I2C_SEL = 0 (26M).
    assert(fake.regs[MTK_AUDIO_REG_APMIXED][MTK_APMIXED_APLL2_CON2 / 4] == MTK_APMIXED_APLL2_PCW_196M);
    assert(fake.regs[MTK_AUDIO_REG_APMIXED][MTK_APMIXED_APLL2_TUNER_CON0 / 4] == MTK_APMIXED_APLL2_TUNER_196M);
    assert((fake.regs[MTK_AUDIO_REG_APMIXED][MTK_APMIXED_APLL2_CON1 / 4] & MTK_APMIXED_APLL2_PD_MASK) ==
           MTK_APMIXED_APLL2_PD_DIV8);
    assert((fake.regs[MTK_AUDIO_REG_APMIXED][MTK_APMIXED_APLL2_CON0 / 4] & MTK_APMIXED_APLL2_EN_BIT) != 0u);
    assert((fake.regs[MTK_AUDIO_REG_TOPCKGEN][MTK_TOP_CLK_AUDDIV_2 / 4] & MTK_TOP_AUDDIV2_DIV3_MASK) ==
           MTK_TOP_AUDDIV2_DIV3_VAL_6M);
    assert((fake.regs[MTK_AUDIO_REG_TOPCKGEN][MTK_TOP_CLK_AUDDIV_0 / 4] & MTK_TOP_AUDDIV0_I2S3_MCK_SEL) != 0u);
    assert((fake.regs[MTK_AUDIO_REG_TOPCKGEN][MTK_TOP_CLK_AUDDIV_0 / 4] & MTK_TOP_AUDDIV0_DIV3_PDN) == 0u);
    assert((fake.regs[MTK_AUDIO_REG_TOPCKGEN][MTK_TOP_CLK_CFG_10 / 4] & ((3u << 8) | (1u << 15))) == 0u);
    assert(hw.i2c_timing.timing == 0x001Bu && hw.i2c_timing.ltiming == 0x0025u);

    // 3. Pinmux: GPIO50/51/52 = func 2, GPIO136/137 = func 1, GPIO35 reset pulsed LOW->HIGH.
    assert((fake.regs[MTK_AUDIO_REG_PIO][MTK_PIO_MODE6 / 4] & MTK_GPIO50_52_MODE_MASK) == MTK_GPIO50_52_MODE_I2S3);
    assert((fake.regs[MTK_AUDIO_REG_PIO][MTK_PIO_MODE17 / 4] & MTK_GPIO136_137_MODE_MASK) == MTK_GPIO136_137_MODE_I2C3);
    assert((fake.regs[MTK_AUDIO_REG_PIO][MTK_PIO_MODE4 / 4] & MTK_GPIO35_MODE_MASK) == 0u);
    assert(fake.aw_reset_low_seen == 1u && fake.aw_reset_high_after_low == 1u);

    // 4. AW88394 probed (0x2049), 47 registers written in exact order, DSPBY=1, stays muted/PWDN=1!
    assert(hw.aw_chip_id == MTK_AW88394_CHIP_ID);
    assert(hw.aw_initialized && !hw.aw_unmuted);
    assert(fake.aw_log.size() == MTK_AW88394_MUSIC_REG_COUNT);
    assert(fake.aw_log[0].reg == 0x2Eu && fake.aw_log[0].val == 0x0000u);
    assert(fake.aw_log[2].reg == 0x05u && fake.aw_log[2].val == 0x0808u);
    assert(fake.aw_log[3].reg == 0x06u && fake.aw_log[3].val == 0x0CE8u);
    assert(fake.aw_log[4].reg == 0x07u && fake.aw_log[4].val == 0x0102u);  // I2STXEN cleared
    assert(fake.aw_log[46].reg == 0x04u && fake.aw_log[46].val == 0x4747u);  // DSPBY|HMUTE|AMPPD|PWDN
    assert(fake.aw_regs[MTK_AW88394_REG_SYSCTRL] == 0x4747u);
}

void testStreamStartUnmuteOrderStopAndCursor() {
    FakeMtkAudioHw fake;
    fake.aw_require_mode2_pll = true;  // Exercise CCO_MUX mode-2 recovery too!
    MtkAudioHw hw = fake.makeHw();
    assert(mtk_audio_hw_init(&hw) == MTK_AUDIO_OK);
    fake.aw_log.clear();

    // Test 34-bit DMA physical address (>4 GiB) to verify BASE_MSB / END_MSB / CUR_MSB.
    const uint64_t dmaPhys = UINT64_C(0x140000000);
    assert(mtk_audio_start_stream(&hw, dmaPhys, MTK_AUDIO_DMA_BYTES) == MTK_AUDIO_OK);
    assert(hw.stream_running && hw.aw_unmuted);
    assert(fake.aw_mode2_saw_divided);
    assert(hw.last_aw_sysst == MTK_AW88394_SYSST_AMP_OK);

    // Verify AFE DL1 -> I2S3 register state (including MT6789 AFE_AGENT_ON @ 0x1B00 b4!).
    assert((fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_CONN0 / 4] & MTK_AFE_CONN0_DL1_CH1_BIT) != 0u);
    assert((fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_CONN1 / 4] & MTK_AFE_CONN1_DL1_CH2_BIT) != 0u);
    assert(fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_CONN_24BIT / 4] == UINT32_C(0xFFFFFFFF));
    assert(fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_DL1_BASE / 4] == 0x40000000u);
    assert(fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_DL1_BASE_MSB / 4] == 1u);
    assert(fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_DL1_END / 4] == 0x40000000u + MTK_AUDIO_DMA_BYTES - 1u);
    assert(fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_DL1_END_MSB / 4] == 1u);
    const uint32_t dl1Con0 = fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_DL1_CON0 / 4];
    assert(((dl1Con0 & MTK_AFE_DL1_MODE_MASK) >> MTK_AFE_DL1_MODE_SHIFT) == MTK_AFE_RATE_48K);
    assert((dl1Con0 & MTK_AFE_DL1_MONO_BIT) == 0u);
    assert((dl1Con0 & MTK_AFE_DL1_HALIGN_BIT) != 0u);
    assert((dl1Con0 & MTK_AFE_DL1_HD_MODE_MASK) == MTK_AFE_DL1_HD_MODE_24_IN_32);
    const uint32_t i2s3 = fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_I2S_CON3 / 4];
    assert(((i2s3 & MTK_AFE_I2S_CON3_RATE_MASK) >> MTK_AFE_I2S_CON3_RATE_SHIFT) == MTK_AFE_RATE_48K);
    assert((i2s3 & (MTK_AFE_I2S_CON3_EN | MTK_AFE_I2S_CON3_WLEN_32 |
                    MTK_AFE_I2S_CON3_FMT_I2S | MTK_AFE_I2S_CON3_HD_EN)) ==
           (MTK_AFE_I2S_CON3_EN | MTK_AFE_I2S_CON3_WLEN_32 |
            MTK_AFE_I2S_CON3_FMT_I2S | MTK_AFE_I2S_CON3_HD_EN));
    assert((fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_DAC_CON0 / 4] & MTK_AFE_DAC_CON0_AFE_ON) != 0u);
    assert((fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_AGENT_ON / 4] & MTK_AFE_AGENT_DL1_ON_BIT) != 0u);

    // Every single unmute write to AW88394 happened strictly AFTER AFE DL1 + I2S3 started!
    assert(!fake.aw_log.empty());
    for (const auto &ev : fake.aw_log) {
        assert(ev.afe_running_at_write);
    }
    assert(fake.aw_regs[MTK_AW88394_REG_SYSCTRL] == 0x4644u);  // DSPBY=1, HMUTE=0, AMPPD=0, PWDN=0

    // Test AFE_DL1_CUR readout (34-bit address + wraparound).
    fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_DL1_CUR / 4] = 0x40000000u + 1024u * 8u;
    fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_DL1_CUR_MSB / 4] = 1u;
    uint32_t curFrame = 0u;
    assert(mtk_audio_read_dl1_cursor_frame(&hw, &curFrame) && curFrame == 1024u);

    // Out-of-range cursor must be rejected cleanly.
    fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_DL1_CUR / 4] = 0x40000000u + MTK_AUDIO_DMA_BYTES;
    assert(!mtk_audio_read_dl1_cursor_frame(&hw, &curFrame));

    // Stop stream: every AW88394 mute/powerdown write must happen strictly BEFORE AFE stops!
    fake.aw_log.clear();
    mtk_audio_stop_stream(&hw);
    assert(!hw.stream_running && !hw.aw_unmuted);
    assert(fake.aw_log.size() == 3u);
    assert(fake.aw_log[0].reg == 0x04u && fake.aw_log[0].val == 0x4744u && fake.aw_log[0].afe_running_at_write);
    assert(fake.aw_log[1].reg == 0x04u && fake.aw_log[1].val == 0x4746u && fake.aw_log[1].afe_running_at_write);
    assert(fake.aw_log[2].reg == 0x04u && fake.aw_log[2].val == 0x4747u && fake.aw_log[2].afe_running_at_write);
    assert((fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_AGENT_ON / 4] & MTK_AFE_AGENT_DL1_ON_BIT) == 0u);
    assert((fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_I2S_CON3 / 4] &
            (MTK_AFE_I2S_CON3_EN | MTK_AFE_I2S_CON3_HD_EN)) == 0u);
}

void testErrorAndRollbackPaths() {
    // 1. SPM timeout
    {
        FakeMtkAudioHw fake;
        fake.spm_timeout = true;
        MtkAudioHw hw = fake.makeHw();
        assert(mtk_audio_hw_init(&hw) == MTK_AUDIO_ERR_SPM);
    }
    // 2. I2C NACK & timeout
    {
        FakeMtkAudioHw fake;
        fake.i2c_force_nack = true;
        MtkAudioHw hw = fake.makeHw();
        assert(mtk_audio_hw_init(&hw) == MTK_AUDIO_ERR_I2C_NACK);
    }
    {
        FakeMtkAudioHw fake;
        fake.i2c_force_timeout = true;
        MtkAudioHw hw = fake.makeHw();
        assert(mtk_audio_hw_init(&hw) == MTK_AUDIO_ERR_I2C_TMO);
    }
    // 3. Wrong AW88394 chip ID
    {
        FakeMtkAudioHw fake;
        fake.aw_regs[MTK_AW88394_REG_ID] = 0x1234u;
        MtkAudioHw hw = fake.makeHw();
        assert(mtk_audio_hw_init(&hw) == MTK_AUDIO_ERR_CHIP_ID);
    }
    // 4. Amp boost failure rolls back AFE DL1 + I2S3 + AW88394 PWDN cleanly!
    {
        FakeMtkAudioHw fake;
        fake.aw_fail_amp_ready = true;
        MtkAudioHw hw = fake.makeHw();
        assert(mtk_audio_hw_init(&hw) == MTK_AUDIO_OK);
        assert(mtk_audio_start_stream(&hw, UINT64_C(0x80000000), MTK_AUDIO_DMA_BYTES) ==
               MTK_AUDIO_ERR_AMP_READY);
        assert(!hw.stream_running && !hw.aw_unmuted);
        assert(fake.aw_regs[MTK_AW88394_REG_SYSCTRL] == 0x4747u);
        assert((fake.regs[MTK_AUDIO_REG_AFE][MTK_AFE_AGENT_ON / 4] & MTK_AFE_AGENT_DL1_ON_BIT) == 0u);
    }
    // 5. DMA address > 34-bit limit rejected cleanly
    {
        FakeMtkAudioHw fake;
        MtkAudioHw hw = fake.makeHw();
        assert(mtk_audio_hw_init(&hw) == MTK_AUDIO_OK);
        assert(mtk_audio_start_stream(&hw, UINT64_C(0x400000000), MTK_AUDIO_DMA_BYTES) ==
               MTK_AUDIO_ERR_INVAL);
    }
}

void testPcmVolumeAndRingWrap() {
    // Check Q15 curve monotonicity & endpoints.
    assert(mtk_audio_volume_q15(0u) == 0u);
    assert(mtk_audio_volume_q15(50u) == 4125u);   // -18.0 dB
    assert(mtk_audio_volume_q15(100u) == 32768u);
    assert(mtk_audio_volume_q15(999u) == 32768u);
    for (uint32_t v = 1u; v <= 100u; ++v) {
        assert(mtk_audio_volume_q15(v) > mtk_audio_volume_q15(v - 1u));
    }

    // Check extreme S16 values including INT16_MIN (-32768) under UBSan.
    assert(mtk_audio_scale_s16_to_s32(INT16_MAX, 32768u) == static_cast<int32_t>(0x7FFF0000u));
    assert(mtk_audio_scale_s16_to_s32(INT16_MIN, 32768u) == static_cast<int32_t>(0x80000000u));
    assert(mtk_audio_scale_s16_to_s32(INT16_MIN, 0u) == 0);
    assert(mtk_audio_scale_s16_to_s32(-16384, 16384u) == static_cast<int32_t>(0xE0000000u));

    // Check ring wraparound copy, dirty flush spans, and zeroing consumed CoreAudio ring.
    int16_t ca[MTK_AUDIO_RING_FRAMES * 2] = {};
    int32_t dma[MTK_AUDIO_RING_FRAMES * 2] = {};
    for (uint32_t i = 0u; i < 64u; ++i) {
        const uint32_t slot = (MTK_AUDIO_RING_FRAMES - 20u + i) & (MTK_AUDIO_RING_FRAMES - 1u);
        ca[slot * 2u] = static_cast<int16_t>(1000 + static_cast<int32_t>(i));
        ca[slot * 2u + 1u] = static_cast<int16_t>(-1000 - static_cast<int32_t>(i));
    }
    MtkAudioDirtyRanges dirty = {};
    const uint32_t copied = mtk_audio_copy_s16_to_s32_ring(
        ca, dma, MTK_AUDIO_RING_FRAMES, MTK_AUDIO_RING_FRAMES - 20u, 64u, 100u, true, &dirty);
    assert(copied == 64u);
    assert(dirty.count == 2u);
    assert(dirty.off[0] == (MTK_AUDIO_RING_FRAMES - 20u) * 8u && dirty.len[0] == 20u * 8u);
    assert(dirty.off[1] == 0u && dirty.len[1] == 44u * 8u);
    for (uint32_t i = 0u; i < 64u; ++i) {
        const uint32_t slot = (MTK_AUDIO_RING_FRAMES - 20u + i) & (MTK_AUDIO_RING_FRAMES - 1u);
        assert(ca[slot * 2u] == 0 && ca[slot * 2u + 1u] == 0);
        const int16_t expL = static_cast<int16_t>(1000 + static_cast<int32_t>(i));
        const int16_t expR = static_cast<int16_t>(-1000 - static_cast<int32_t>(i));
        assert(dma[slot * 2u] == mtk_audio_scale_s16_to_s32(expL, 32768u));
        assert(dma[slot * 2u + 1u] == mtk_audio_scale_s16_to_s32(expR, 32768u));
    }

    // Check monotonic cursor wrap & feed-ahead step.
    MtkAudioRingFeedState feed = {};
    mtk_audio_feed_reset(&feed);
    assert(mtk_audio_feed_advance_cursor(&feed, 3900u, MTK_AUDIO_RING_FRAMES) == 3900u);
    assert(feed.total_hw_frames == 3900u);
    assert(mtk_audio_feed_advance_cursor(&feed, 300u, MTK_AUDIO_RING_FRAMES) == 496u);
    assert(feed.total_hw_frames == 4396u);
    const uint32_t fed = mtk_audio_feed_step(
        &feed, ca, dma, MTK_AUDIO_RING_FRAMES, MTK_AUDIO_FEED_AHEAD_FRAMES, 100u, &dirty);
    assert(fed == MTK_AUDIO_FEED_AHEAD_FRAMES);
    assert(feed.dma_write_frame == 4396u + MTK_AUDIO_FEED_AHEAD_FRAMES);
}

void testTimebaseAndZts() {
    // 13 MHz MT6789 arch timer (numer=1000, denom=13) AND 24 MHz Apple timer (125/3).
    MtkAudioTimebase tb13 = {};
    assert(mtk_audio_timebase_init(48000u, 1000u, 13u, &tb13));
    assert(mtk_audio_frames_to_ticks(48000u, &tb13) == 13000000u);
    assert(mtk_audio_ticks_to_frames(13000000u, &tb13) == 48000u);

    MtkAudioTimebase tb24 = {};
    assert(mtk_audio_timebase_init(48000u, 125u, 3u, &tb24));
    assert(tb24.ticks_num == 500u && tb24.ticks_den == 1u);
    assert(mtk_audio_frames_to_ticks(4096u, &tb24) == 2048000u);
    // Large 64-bit tick safety (100 days @ 24 MHz -> 2.07e14 ticks, zero overflow).
    const uint64_t ticks100d = UINT64_C(24000000) * UINT64_C(86400) * UINT64_C(100);
    assert(mtk_audio_ticks_to_frames(ticks100d, &tb24) == UINT64_C(48000) * UINT64_C(86400) * UINT64_C(100));

    // Hardware-DMA-locked ZTS wrap interpolation.
    MtkAudioClockState clk = {};
    mtk_audio_clock_reset(&clk, UINT64_C(1000000));
    uint64_t st = 0u, ht = 0u;
    assert(!mtk_audio_clock_on_dma(&clk, 0u, UINT64_C(1000000), &st, &ht));
    assert(!mtk_audio_clock_on_dma(&clk, 4000u, UINT64_C(3000000), &st, &ht));
    // Cross 4096 halfway between 4000 (@ 3,000,000) and 4192 (@ 3,096,000) -> host = 3,048,000!
    assert(mtk_audio_clock_on_dma(&clk, 4192u, UINT64_C(3096000), &st, &ht));
    assert(st == 4096u && ht == UINT64_C(3048000));
    // Software tick suppressed while DMA active (<250 ms idle).
    assert(!mtk_audio_clock_tick(&clk, &tb24, UINT64_C(3500000), &st, &ht));
    // After >250 ms DMA idle (>6,000,000 ticks @ 24 MHz), software tick catches up safely.
    assert(mtk_audio_clock_tick(&clk, &tb24, UINT64_C(10000000), &st, &ht));
    assert(st > 4096u && ht > UINT64_C(3048000));
}

void testNonzeroInitSlotAnchor() {
    // 24 MHz timebase: 500 ticks per frame @ 48 kHz; 4096 frames = 2,048,000 ticks.
    MtkAudioTimebase tb24 = {};
    assert(mtk_audio_timebase_init(48000u, 125u, 3u, &tb24));
    assert(MTK_AUDIO_OUT_SAFETY_FRAMES >= MTK_AUDIO_FEED_AHEAD_FRAMES + 256u);

    // Case A: normal unmute (~4 ms = 200 frames already elapsed in AFE_DL1_CUR).
    {
        MtkAudioRingFeedState feed = {};
        MtkAudioClockState clk = {};
        const uint64_t startNow = UINT64_C(5000000);
        const uint32_t initSlot = 200u;
        const uint64_t zeroHost = mtk_audio_anchor_on_start(
            &feed, &clk, &tb24, startNow, true, initSlot, MTK_AUDIO_RING_FRAMES);
        assert(zeroHost == startNow - UINT64_C(200) * UINT64_C(500));  // 4,900,000
        assert(feed.hw_cursor_seen && feed.last_hw_slot == 200u);
        assert(feed.total_hw_frames == 200u && feed.dma_write_frame == 200u);
        assert(clk.dma_active && clk.prev_dma_frames == 200u && clk.prev_dma_host == startNow);

        // Next DMA advance across 4096 at exact 500 ticks/frame cadence:
        // 3996 more frames (from 200 -> 4196) = 1,998,000 ticks later -> now = 6,998,000.
        // Wrap #1 (4096) must interpolate to exact zeroHost + 4096 * 500 = 6,948,000!
        uint64_t st = 0u, ht = 0u;
        assert(mtk_audio_clock_on_dma(&clk, 4196u, startNow + UINT64_C(3996) * UINT64_C(500), &st, &ht));
        assert(st == 4096u);
        assert(ht == zeroHost + UINT64_C(4096) * UINT64_C(500));
    }

    // Case B: CCO_MUX mode-2 retry (~25 ms = 1200 frames already elapsed in AFE_DL1_CUR).
    {
        MtkAudioRingFeedState feed = {};
        MtkAudioClockState clk = {};
        const uint64_t startNow = UINT64_C(10000000);
        const uint32_t initSlot = 1200u;
        const uint64_t zeroHost = mtk_audio_anchor_on_start(
            &feed, &clk, &tb24, startNow, true, initSlot, MTK_AUDIO_RING_FRAMES);
        assert(zeroHost == startNow - UINT64_C(1200) * UINT64_C(500));  // 9,400,000
        assert(feed.total_hw_frames == 1200u && feed.dma_write_frame == 1200u);
        uint64_t st = 0u, ht = 0u;
        assert(mtk_audio_clock_on_dma(&clk, 4200u, startNow + UINT64_C(3000) * UINT64_C(500), &st, &ht));
        assert(st == 4096u);
        assert(ht == zeroHost + UINT64_C(4096) * UINT64_C(500));
    }

    // Case C: small now_host <= back_ticks must clamp safely to 1 (no unsigned underflow!).
    {
        MtkAudioRingFeedState feed = {};
        MtkAudioClockState clk = {};
        const uint64_t zeroHost = mtk_audio_anchor_on_start(
            &feed, &clk, &tb24, UINT64_C(500), true, 200u, MTK_AUDIO_RING_FRAMES);
        assert(zeroHost == UINT64_C(1));
        assert(feed.total_hw_frames == 200u && feed.dma_write_frame == 200u);
    }
}

}  // namespace

int main() {
    testQemuGuard();
    testSpmClocksPinmuxAndAw88394Init();
    testStreamStartUnmuteOrderStopAndCursor();
    testErrorAndRollbackPaths();
    testPcmVolumeAndRingWrap();
    testTimebaseAndZts();
    testNonzeroInitSlotAnchor();
    printf("NativeMtkAudio afe-audio host tests: ALL PASSED\n");
    return 0;
}
