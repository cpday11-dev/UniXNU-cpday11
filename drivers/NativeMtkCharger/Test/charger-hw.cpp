// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host C++20 ASan/UBSan test suite for Coolpad CPDAY11 NativeMtkCharger
// (MtkChargerHw.h: MT6789 I2C5 PIO controller + UPM6922/BQ25601 charger IC).

#include "../MtkChargerHw.h"

#include <cassert>
#include <cstdio>
#include <cstring>

namespace {

struct FakeMtkChargerBus {
    uint32_t regs32[MTK_CHG_REG_COUNT][0x400];
    uint16_t regs16[MTK_CHG_REG_COUNT][0x200];
    uint8_t  upm[16];
    uint8_t  txFifo[16];
    uint8_t  rxFifo[16];
    uint32_t txCount = 0u;
    uint32_t rxCount = 0u;
    uint32_t rxCursor = 0u;
    uint64_t nowUs = 1000u;
    uint32_t totalWrites = 0u;
    uint32_t wdResetCount = 0u;
    bool qemuDeadBus = false;
    bool injectNack = false;
    bool injectArbLost = false;
    bool injectTimeout = false;

    FakeMtkChargerBus() {
        resetDefaults();
    }

    void resetDefaults() {
        std::memset(regs32, 0, sizeof(regs32));
        std::memset(regs16, 0, sizeof(regs16));
        std::memset(upm, 0, sizeof(upm));
        std::memset(txFifo, 0, sizeof(txFifo));
        std::memset(rxFifo, 0, sizeof(rxFifo));
        txCount = 0u;
        rxCount = 0u;
        rxCursor = 0u;
        nowUs = 1000u;
        totalWrites = 0u;
        wdResetCount = 0u;
        qemuDeadBus = false;
        injectNack = false;
        injectArbLost = false;
        injectTimeout = false;

        // Realistic MT6789 reset state: CLK_CFG_10 has sel=2 + PDN=1, GPIO4 IRQ idle HIGH.
        regs32[MTK_CHG_REG_TOPCKGEN][MTK_CHG_TOP_CLK_CFG_10 / 4u] = (2u << 8) | (1u << 15);
        regs32[MTK_CHG_REG_PIO][MTK_CHG_PIO_DIN0 / 4u] = MTK_CHG_GPIO4_BIT;
        regs32[MTK_CHG_REG_IMP_IIC_C][MTK_CHG_IMP_IIC_CG_STA / 4u] = MTK_CHG_IMP_IIC_C_I2C5_BIT;

        // Realistic BQ25601 / UPM6922 POR register defaults:
        upm[0x00] = 0x17u;  // IINDPM = 2400 mA
        upm[0x01] = 0x1Au;  // CHG_CONFIG=1, SYS_MIN=3.5V
        upm[0x02] = 0xA2u;  // BOOST_LIM=1.2A, ICHG=2040 mA
        upm[0x03] = 0x22u;  // IPRECHG=180 mA, ITERM=180 mA
        upm[0x04] = 0x58u;  // VREG=4208 mV
        upm[0x05] = 0x9Fu;  // EN_TERM=1, WDT=40s, EN_TIMER=1
        upm[0x06] = 0x66u;  // OVP=6.5V, BOOSTV=5.15V, VINDPM=4500 mV
        upm[0x07] = 0x4Cu;
        upm[0x08] = 0x74u;  // VBUS=USB_DCP(3), CHRG=FAST_CHARGE(2), PG=1
        upm[0x09] = 0x00u;  // No faults
        upm[0x0A] = 0x80u;  // VBUS_GD=1
        upm[0x0B] = 0x11u;  // PN=0x02 (BQ25601/UPM6922), DEV_REV=1
    }

    static uint32_t read32(void *ctx, unsigned region, uint32_t off) {
        auto *self = static_cast<FakeMtkChargerBus *>(ctx);
        if (self->qemuDeadBus) {
            return UINT32_C(0xFFFFFFFF);
        }
        assert(region < MTK_CHG_REG_COUNT);
        assert((off & 3u) == 0u && (off / 4u) < 0x400u);
        return self->regs32[region][off / 4u];
    }

    static void write32(void *ctx, unsigned region, uint32_t off, uint32_t val) {
        auto *self = static_cast<FakeMtkChargerBus *>(ctx);
        ++self->totalWrites;
        assert(region < MTK_CHG_REG_COUNT);
        assert((off & 3u) == 0u && (off / 4u) < 0x400u);

        // Emulate MT6789 SET/CLR register semantics for topckgen, pio, and imp_iic_wrap_c.
        if (region == MTK_CHG_REG_TOPCKGEN) {
            if (off == MTK_CHG_TOP_CLK_CFG_10_SET) {
                self->regs32[region][MTK_CHG_TOP_CLK_CFG_10 / 4u] |= val;
                return;
            }
            if (off == MTK_CHG_TOP_CLK_CFG_10_CLR) {
                self->regs32[region][MTK_CHG_TOP_CLK_CFG_10 / 4u] &= ~val;
                return;
            }
        } else if (region == MTK_CHG_REG_PIO) {
            if (off == MTK_CHG_PIO_DIR0_SET)  { self->regs32[region][MTK_CHG_PIO_DIR0 / 4u] |= val; return; }
            if (off == MTK_CHG_PIO_DIR0_CLR)  { self->regs32[region][MTK_CHG_PIO_DIR0 / 4u] &= ~val; return; }
            if (off == MTK_CHG_PIO_DOUT0_SET) { self->regs32[region][MTK_CHG_PIO_DOUT0 / 4u] |= val; return; }
            if (off == MTK_CHG_PIO_DOUT0_CLR) { self->regs32[region][MTK_CHG_PIO_DOUT0 / 4u] &= ~val; return; }
            if (off == MTK_CHG_PIO_MODE0_SET) { self->regs32[region][MTK_CHG_PIO_MODE0 / 4u] |= val; return; }
            if (off == MTK_CHG_PIO_MODE0_CLR) { self->regs32[region][MTK_CHG_PIO_MODE0 / 4u] &= ~val; return; }
            if (off == MTK_CHG_PIO_MODE17_SET){ self->regs32[region][MTK_CHG_PIO_MODE17 / 4u] |= val; return; }
            if (off == MTK_CHG_PIO_MODE17_CLR){ self->regs32[region][MTK_CHG_PIO_MODE17 / 4u] &= ~val; return; }
        } else if (region == MTK_CHG_REG_IMP_IIC_C) {
            if (off == MTK_CHG_IMP_IIC_CG_CLR) {
                self->regs32[region][MTK_CHG_IMP_IIC_CG_STA / 4u] &= ~val;
                return;
            }
            if (off == MTK_CHG_IMP_IIC_CG_SET) {
                self->regs32[region][MTK_CHG_IMP_IIC_CG_STA / 4u] |= val;
                return;
            }
        }
        self->regs32[region][off / 4u] = val;
    }

    static uint16_t read16(void *ctx, unsigned region, uint32_t off) {
        auto *self = static_cast<FakeMtkChargerBus *>(ctx);
        if (self->qemuDeadBus) {
            return UINT16_C(0xFFFF);
        }
        assert(region < MTK_CHG_REG_COUNT);
        assert((off & 1u) == 0u && (off / 2u) < 0x200u);
        if (region == MTK_CHG_REG_I2C5 && off == MTK_CHG_I2C_DATA_PORT) {
            assert(self->rxCursor < self->rxCount);
            return self->rxFifo[self->rxCursor++];
        }
        return self->regs16[region][off / 2u];
    }

    static void write16(void *ctx, unsigned region, uint32_t off, uint16_t val) {
        auto *self = static_cast<FakeMtkChargerBus *>(ctx);
        ++self->totalWrites;
        assert(region < MTK_CHG_REG_COUNT);
        assert((off & 1u) == 0u && (off / 2u) < 0x200u);

        if (region == MTK_CHG_REG_I2C5) {
            if (off == MTK_CHG_I2C_INTR_STAT) {
                self->regs16[region][off / 2u] &= static_cast<uint16_t>(~val);
                return;
            }
            if (off == MTK_CHG_I2C_FIFO_ADDR_CLR && (val & 1u)) {
                self->txCount = 0u;
                self->rxCount = 0u;
                self->rxCursor = 0u;
                return;
            }
            if (off == MTK_CHG_I2C_DATA_PORT) {
                assert(self->txCount < sizeof(self->txFifo));
                self->txFifo[self->txCount++] = static_cast<uint8_t>(val & 0xFFu);
                return;
            }
            if (off == MTK_CHG_I2C_START && (val & MTK_CHG_I2C_START_TRANSAC)) {
                self->executeI2c5Transfer();
                return;
            }
        }
        self->regs16[region][off / 2u] = val;
    }

    void executeI2c5Transfer() {
        if (injectTimeout) {
            return;
        }
        if (injectArbLost) {
            regs16[MTK_CHG_REG_I2C5][MTK_CHG_I2C_INTR_STAT / 2u] = MTK_CHG_I2C_INTR_ARB_LOST;
            return;
        }
        const uint8_t addr7 = static_cast<uint8_t>(regs16[MTK_CHG_REG_I2C5][MTK_CHG_I2C_SLAVE_ADDR / 2u] >> 1);
        if (injectNack || addr7 != MTK_CHG_UPM6922_ADDR7) {
            regs16[MTK_CHG_REG_I2C5][MTK_CHG_I2C_INTR_STAT / 2u] = MTK_CHG_I2C_INTR_ACKERR;
            return;
        }
        const uint16_t ctrl = regs16[MTK_CHG_REG_I2C5][MTK_CHG_I2C_CONTROL / 2u];
        const bool isWrrd = (ctrl & (MTK_CHG_I2C_CTRL_DIR_CHANGE | MTK_CHG_I2C_CTRL_RS)) ==
                            (MTK_CHG_I2C_CTRL_DIR_CHANGE | MTK_CHG_I2C_CTRL_RS);
        if (isWrrd) {
            assert(txCount == 1u);
            const uint8_t reg = txFifo[0];
            assert(reg < sizeof(upm));
            rxFifo[0] = upm[reg];
            rxCount = 1u;
            rxCursor = 0u;
            // REG09 is clear-on-read in real UPM6922/BQ25601 silicon.
            if (reg == UPM6922_REG_STAT1) {
                upm[reg] = 0u;
            }
        } else {
            assert(txCount == 2u);
            const uint8_t reg = txFifo[0];
            uint8_t v = txFifo[1];
            assert(reg < sizeof(upm));
            if (reg == UPM6922_REG_CTRL0 && (v & UPM6922_R01_WD_RST)) {
                ++wdResetCount;
                v = static_cast<uint8_t>(v & ~UPM6922_R01_WD_RST);  // self-clearing
            }
            upm[reg] = v;
        }
        regs16[MTK_CHG_REG_I2C5][MTK_CHG_I2C_INTR_STAT / 2u] = MTK_CHG_I2C_INTR_COMP;
    }

    static void delayUs(void *ctx, uint32_t us) {
        auto *self = static_cast<FakeMtkChargerBus *>(ctx);
        self->nowUs += us;
    }

    static uint64_t getNowUs(void *ctx) {
        auto *self = static_cast<FakeMtkChargerBus *>(ctx);
        return self->nowUs;
    }

    MtkChargerOps makeOps() {
        MtkChargerOps ops;
        ops.ctx = this;
        ops.read32 = &FakeMtkChargerBus::read32;
        ops.write32 = &FakeMtkChargerBus::write32;
        ops.read16 = &FakeMtkChargerBus::read16;
        ops.write16 = &FakeMtkChargerBus::write16;
        ops.delay_us = &FakeMtkChargerBus::delayUs;
        ops.now_us = &FakeMtkChargerBus::getNowUs;
        return ops;
    }
};

static void testEncodeDecodeAndSafetyClamping() {
    // IINDPM: 100..3200 mA, 100 mA/step.
    assert(mtk_chg_encode_iindpm(0u) == 0x00u);
    assert(mtk_chg_encode_iindpm(100u) == 0x00u);
    assert(mtk_chg_encode_iindpm(500u) == 0x04u);
    assert(mtk_chg_encode_iindpm(2000u) == 0x13u);
    assert(mtk_chg_encode_iindpm(3200u) == 0x1Fu);
    assert(mtk_chg_encode_iindpm(9999u) == 0x1Fu);
    assert(mtk_chg_decode_iindpm(0x13u) == 2000u);
    assert(mtk_chg_decode_iindpm(0x9Fu) == 3200u);  // EN_HIZ bit masked out

    // ICHG: 0..3000 mA, 60 mA/step.
    assert(mtk_chg_encode_ichg(0u) == 0u);
    assert(mtk_chg_encode_ichg(2000u) == 33u);       // 33 * 60 = 1980 mA <= 2000 mA
    assert(mtk_chg_decode_ichg(33u) == 1980u);
    assert(mtk_chg_encode_ichg(3000u) == 50u);
    assert(mtk_chg_encode_ichg(5000u) == 50u);
    assert(mtk_chg_decode_ichg(0x3Fu) == 3000u);     // >50 saturates to 3000 mA

    // VREG: 3856..4624 mV, 32 mV/step; CPDAY11 4400 mV is EXACT code 17 (0x11 << 3 = 0x88).
    assert(mtk_chg_encode_vreg(3500u) == 0x00u);
    assert(mtk_chg_encode_vreg(3856u) == 0x00u);
    assert(mtk_chg_encode_vreg(4400u) == (17u << 3));
    assert(mtk_chg_decode_vreg(17u << 3) == 4400u);
    assert(mtk_chg_encode_vreg(5000u) == (24u << 3));
    assert(mtk_chg_decode_vreg(0xF8u) == 4624u);

    // VINDPM: 3900..5400 mV, 100 mV/step; CPDAY11 4300 mV is exact code 4.
    assert(mtk_chg_encode_vindpm(3000u) == 0u);
    assert(mtk_chg_encode_vindpm(4300u) == 4u);
    assert(mtk_chg_decode_vindpm(0x54u) == 4300u);
    assert(mtk_chg_encode_vindpm(6000u) == 15u);

    // IPRECHG & ITERM: 60..780 mA, 60 mA/step; CPDAY11 180 mA is exact code 2.
    assert(mtk_chg_encode_ipre_term(180u) == 2u);
    assert(mtk_chg_decode_iprechg(0x22u) == 180u);
    assert(mtk_chg_decode_iterm(0x22u) == 180u);

    // Watchdog encoding.
    assert(mtk_chg_encode_watchdog(0u) == UPM6922_R05_WATCHDOG_DIS);
    assert(mtk_chg_encode_watchdog(40u) == UPM6922_R05_WATCHDOG_40S);
    assert(mtk_chg_encode_watchdog(80u) == UPM6922_R05_WATCHDOG_80S);
    assert(mtk_chg_encode_watchdog(160u) == UPM6922_R05_WATCHDOG_160S);

    // Part number validation.
    uint8_t pn = 0u, rev = 0u;
    assert(!mtk_chg_part_info_valid(0x00u, &pn, &rev));
    assert(!mtk_chg_part_info_valid(0xFFu, &pn, &rev));
    assert(!mtk_chg_part_info_valid(0x78u, &pn, &rev));  // PN=0x0F invalid
    assert(mtk_chg_part_info_valid(0x11u, &pn, &rev) && pn == 0x02u && rev == 1u);
    assert(mtk_chg_part_info_valid(0x19u, &pn, &rev) && pn == 0x03u && rev == 1u);

    std::printf("[PASS] testEncodeDecodeAndSafetyClamping\n");
}

static void testQemuDeadBusGuard() {
    FakeMtkChargerBus bus;
    bus.qemuDeadBus = true;
    MtkChargerHw hw;
    mtk_chg_hw_init_struct(&hw, bus.makeOps());

    assert(!mtk_chg_hw_present(&hw));
    assert(mtk_chg_probe(&hw) == MTK_CHG_ERR_NO_HW);
    assert(bus.totalWrites == 0u);  // Strict zero MMIO writes on QEMU 0xFFFFFFFF!
    assert(!hw.chip_probed);
    assert(!mtk_chg_is_irq_asserted(&hw));

    // Also test QEMU virt all-zero VIRT_PCIE_MMIO bus -> 0 MMIO writes!
    FakeMtkChargerBus zeroBus;
    zeroBus.regs32[MTK_CHG_REG_PIO][MTK_CHG_PIO_DIN0 / 4u] = 0u;
    zeroBus.regs32[MTK_CHG_REG_TOPCKGEN][MTK_CHG_TOP_CLK_CFG_10 / 4u] = 0u;
    zeroBus.regs32[MTK_CHG_REG_IMP_IIC_C][MTK_CHG_IMP_IIC_CG_STA / 4u] = 0u;
    MtkChargerHw hwZero;
    mtk_chg_hw_init_struct(&hwZero, zeroBus.makeOps());
    assert(!mtk_chg_hw_present(&hwZero));
    assert(mtk_chg_probe(&hwZero) == MTK_CHG_ERR_NO_HW);
    assert(zeroBus.totalWrites == 0u);

    std::printf("[PASS] testQemuDeadBusGuard\n");
}

static void testProbeConfigPinmuxAndTelemetry() {
    FakeMtkChargerBus bus;
    MtkChargerHw hw;
    mtk_chg_hw_init_struct(&hw, bus.makeOps());

    assert(mtk_chg_hw_present(&hw));
    assert(mtk_chg_probe(&hw) == MTK_CHG_OK);
    assert(hw.chip_probed);
    assert(hw.part_number == UPM6922_PN_BQ25601);
    assert(hw.dev_rev == 1u);

    // Verify topckgen I2C mux forced to sel=0 (26M XO) & ungated, imp_iic_wrap_c bit 1 cleared.
    const uint32_t cfg10 = bus.regs32[MTK_CHG_REG_TOPCKGEN][MTK_CHG_TOP_CLK_CFG_10 / 4u];
    assert((cfg10 & ((3u << 8) | (1u << 15))) == 0u);
    assert((bus.regs32[MTK_CHG_REG_IMP_IIC_C][MTK_CHG_IMP_IIC_CG_STA / 4u] &
            MTK_CHG_IMP_IIC_C_I2C5_BIT) == 0u);
    assert(hw.i2c_timing.timing == 0x001Bu);

    // Verify GPIO140/141 MODE17 = 0x00110000 (SCL5/SDA5), GPIO3 CE=output-low, GPIO4 IRQ=input+PU.
    assert((bus.regs32[MTK_CHG_REG_PIO][MTK_CHG_PIO_MODE17 / 4u] & MTK_CHG_GPIO140_141_MASK) ==
           MTK_CHG_GPIO140_141_I2C5);
    assert((bus.regs32[MTK_CHG_REG_PIO][MTK_CHG_PIO_DIR0 / 4u] & MTK_CHG_GPIO3_BIT) != 0u);
    assert((bus.regs32[MTK_CHG_REG_PIO][MTK_CHG_PIO_DOUT0 / 4u] & MTK_CHG_GPIO3_BIT) == 0u);
    assert((bus.regs32[MTK_CHG_REG_PIO][MTK_CHG_PIO_DIR0 / 4u] & MTK_CHG_GPIO4_BIT) == 0u);
    assert((bus.regs32[MTK_CHG_REG_IOCFG_RT][MTK_CHG_IOCFG_RT_PU4 / 4u] & MTK_CHG_RT_GPIO4_PUPD_BIT) != 0u);

    // Apply CPDAY11 cell-safe configuration (4400 mV, 2000 mA cap, 4300 mV VINDPM, 40s WDT).
    MtkChargerConfig cfg = mtk_chg_cpday11_default_config();
    cfg.iindpm_ma = 3200u;  // Attempt above 2000 mA board cap -> must clamp to 2000 mA!
    cfg.vreg_mv = 4500u;    // Attempt above 4400 mV cell cap -> must clamp to 4400 mV!
    assert(mtk_chg_apply_config(&hw, &cfg) == MTK_CHG_OK);
    assert(bus.wdResetCount == 1u);

    MtkChargerStatus st;
    std::memset(&st, 0, sizeof(st));
    assert(mtk_chg_read_status(&hw, &st) == MTK_CHG_OK);
    assert(st.online == 1u);
    assert(st.power_good == 1u);
    assert(st.vbus_good == 1u);
    assert(st.vbus_stat == UPM6922_VBUS_USB_DCP);
    assert(st.chrg_stat == UPM6922_CHRG_FAST_CHARGE);
    assert(st.health == MTK_CHG_HEALTH_GOOD);
    assert(st.iindpm_ma == 2000u);
    assert(st.ichg_ma == 1980u);
    assert(st.vreg_mv == 4400u);
    assert(st.vindpm_mv == 4300u);
    assert(st.iprechg_ma == 180u);
    assert(st.iterm_ma == 180u);
    assert(st.charging_enabled == 1u);
    assert(st.otg_enabled == 0u);
    assert(st.irq_asserted == 0u);

    // Runtime input limit change + watchdog kick.
    assert(mtk_chg_set_input_limit_ma(&hw, 500u) == MTK_CHG_OK);
    assert(mtk_chg_kick_watchdog(&hw) == MTK_CHG_OK);
    assert(bus.wdResetCount == 2u);
    assert(mtk_chg_read_status(&hw, &st) == MTK_CHG_OK);
    assert(st.iindpm_ma == 500u);

    std::printf("[PASS] testProbeConfigPinmuxAndTelemetry\n");
}

static void testOtgBoostGuardAndFaultHealthPriority() {
    FakeMtkChargerBus bus;
    MtkChargerHw hw;
    mtk_chg_hw_init_struct(&hw, bus.makeOps());
    assert(mtk_chg_probe(&hw) == MTK_CHG_OK);

    MtkChargerConfig cfg = mtk_chg_cpday11_default_config();
    assert(mtk_chg_apply_config(&hw, &cfg) == MTK_CHG_OK);

    // Enable OTG 5V boost: must clear EN_HIZ, pause CHG_CONFIG, set OTG_CONFIG + BOOSTV=5.00V.
    bus.upm[UPM6922_REG_IINDPM] |= UPM6922_R00_EN_HIZ;
    assert(mtk_chg_set_otg_vbus(&hw, true) == MTK_CHG_OK);
    assert((bus.upm[UPM6922_REG_IINDPM] & UPM6922_R00_EN_HIZ) == 0u);
    assert((bus.upm[UPM6922_REG_CTRL0] & UPM6922_R01_OTG_CONFIG) != 0u);
    assert((bus.upm[UPM6922_REG_CTRL0] & UPM6922_R01_CHG_CONFIG) == 0u);
    assert((bus.upm[UPM6922_REG_CTRL2] & UPM6922_R06_BOOSTV_MASK) == UPM6922_R06_BOOSTV_5000MV);

    // Simulate UPM6922 sourcing OTG VBUS: VBUS_STAT=USB_OTG(7), PG_STAT=1 -> online MUST be 0!
    bus.upm[UPM6922_REG_STAT0] = static_cast<uint8_t>((UPM6922_VBUS_USB_OTG << 5) | UPM6922_R08_PG_STAT);
    MtkChargerStatus st;
    std::memset(&st, 0, sizeof(st));
    assert(mtk_chg_read_status(&hw, &st) == MTK_CHG_OK);
    assert(st.otg_enabled == 1u);
    assert(st.power_good == 1u);
    assert(st.online == 0u);

    // Disable OTG 5V boost: must clear OTG_CONFIG and atomically restore CHG_CONFIG=1.
    assert(mtk_chg_set_otg_vbus(&hw, false) == MTK_CHG_OK);
    assert((bus.upm[UPM6922_REG_CTRL0] & UPM6922_R01_OTG_CONFIG) == 0u);
    assert((bus.upm[UPM6922_REG_CTRL0] & UPM6922_R01_CHG_CONFIG) != 0u);

    // Verify fault priority matches cpday11-7.4 commit 36bb5b2ce:
    assert(mtk_chg_decode_health(0x00u) == MTK_CHG_HEALTH_GOOD);
    assert(mtk_chg_decode_health(UPM6922_R09_WDT_FAULT | UPM6922_R09_BAT_FAULT) ==
           MTK_CHG_HEALTH_WATCHDOG_EXPIRE);
    assert(mtk_chg_decode_health(UPM6922_R09_BAT_FAULT | UPM6922_R09_BOOST_FAULT) ==
           MTK_CHG_HEALTH_OVERVOLTAGE);
    assert(mtk_chg_decode_health(UPM6922_R09_BOOST_FAULT | (UPM6922_CHRG_FAULT_INPUT << 4)) ==
           MTK_CHG_HEALTH_OVERCURRENT);
    assert(mtk_chg_decode_health(UPM6922_CHRG_FAULT_INPUT << 4) == MTK_CHG_HEALTH_INPUT_FAILURE);
    assert(mtk_chg_decode_health(UPM6922_CHRG_FAULT_THERMAL << 4) == MTK_CHG_HEALTH_OVERHEAT);
    assert(mtk_chg_decode_health(UPM6922_CHRG_FAULT_TIMER << 4) == MTK_CHG_HEALTH_SAFETY_TIMER);
    assert(mtk_chg_decode_health(UPM6922_NTC_HOT) == MTK_CHG_HEALTH_HOT);
    assert(mtk_chg_decode_health(UPM6922_NTC_COLD) == MTK_CHG_HEALTH_COLD);

    // Simulate active BOOST_FAULT + GPIO4 IRQ low -> read_status reports OVERCURRENT and IRQ=1.
    bus.upm[UPM6922_REG_STAT1] = UPM6922_R09_BOOST_FAULT;
    bus.regs32[MTK_CHG_REG_PIO][MTK_CHG_PIO_DIN0 / 4u] = 0u;
    assert(mtk_chg_read_status(&hw, &st) == MTK_CHG_OK);
    assert(st.boost_fault == 1u);
    assert(st.health == MTK_CHG_HEALTH_OVERCURRENT);
    assert(st.irq_asserted == 1u);

    // Next read sees REG09 cleared (clear-on-read) -> GOOD.
    assert(mtk_chg_read_status(&hw, &st) == MTK_CHG_OK);
    assert(st.health == MTK_CHG_HEALTH_GOOD);

    std::printf("[PASS] testOtgBoostGuardAndFaultHealthPriority\n");
}

static void testI2c5ErrorHandlingAndBadPart() {
    FakeMtkChargerBus bus;
    MtkChargerHw hw;
    mtk_chg_hw_init_struct(&hw, bus.makeOps());

    // NACK
    bus.injectNack = true;
    assert(mtk_chg_probe(&hw) == MTK_CHG_ERR_I2C_NACK);
    bus.injectNack = false;

    // Arbitration lost
    bus.injectArbLost = true;
    assert(mtk_chg_probe(&hw) == MTK_CHG_ERR_I2C_ARB);
    bus.injectArbLost = false;

    // Timeout
    bus.injectTimeout = true;
    assert(mtk_chg_probe(&hw) == MTK_CHG_ERR_I2C_TMO);
    bus.injectTimeout = false;

    // Bad part number (0xFF or 0x00)
    bus.upm[UPM6922_REG_PART_INFO] = 0xFFu;
    assert(mtk_chg_probe(&hw) == MTK_CHG_ERR_BAD_PART);
    bus.upm[UPM6922_REG_PART_INFO] = 0x00u;
    assert(mtk_chg_probe(&hw) == MTK_CHG_ERR_BAD_PART);

    // Never accidentally set BATFET_DIS during REG07 RMW.
    bus.upm[UPM6922_REG_PART_INFO] = 0x11u;
    assert(mtk_chg_probe(&hw) == MTK_CHG_OK);
    bus.upm[UPM6922_REG_CTRL3] = UPM6922_R07_BATFET_DIS | UPM6922_R07_TMR2X_EN;
    assert(mtk_chg_reg_update_bits(&hw, UPM6922_REG_CTRL3, UPM6922_R07_TMR2X_EN, 0u) == MTK_CHG_OK);
    assert((bus.upm[UPM6922_REG_CTRL3] & UPM6922_R07_BATFET_DIS) == 0u);

    std::printf("[PASS] testI2c5ErrorHandlingAndBadPart\n");
}

}  // namespace

int main() {
    testEncodeDecodeAndSafetyClamping();
    testQemuDeadBusGuard();
    testProbeConfigPinmuxAndTelemetry();
    testOtgBoostGuardAndFaultHealthPriority();
    testI2c5ErrorHandlingAndBadPart();
    std::printf("ALL 5 NativeMtkCharger HOST TESTS PASSED\n");
    return 0;
}
