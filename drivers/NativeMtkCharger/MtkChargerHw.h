// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure-C11 / C++20 hardware driver logic for Coolpad CPDAY11 (MediaTek MT6789):
//   Unisemipower UPM6922 (TI BQ25601 register-compatible switching battery charger)
//   on I2C5 @ 0x6B (400 kHz, PIO FIFO mode), IRQ = GPIO4 (falling edge, pull-up),
//   CE = GPIO3 (active-low output-low).
//
// Zero XNU headers, zero floating-point arithmetic, zero 128-bit division.
// Every MMIO address, clock gate, pinmux/IOCFG bit, and UPM6922/BQ25601 register
// bitfield is verified against:
//   - nura/repos/linux (cpday11-7.4, commit 36bb5b2ce) bq256xx_charger.c
//   - nura/mtk_g99-mainline/arch/arm64/boot/dts/mediatek/mt6789-coolpad-cpday11.dts
//   - nura/mtk_g99-mainline/include/dt-bindings/pinctrl/mediatek,mt6789-pinfunc.h
//   - nura/mtk_g99-mainline/drivers/pinctrl/mediatek/pinctrl-mt6789.c
//   - nura/mtk_g99-mainline/drivers/clk/mediatek/clk-mt6789-imp_iic_wrap.c
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// 1. MT6789 Physical MMIO Regions for I2C5 + UPM6922 Charger
// ============================================================================
enum {
    MTK_CHG_REG_TOPCKGEN  = 0,
    MTK_CHG_REG_INFRA_AO  = 1,
    MTK_CHG_REG_PIO       = 2,
    MTK_CHG_REG_APDMA     = 3,
    MTK_CHG_REG_I2C5      = 4,
    MTK_CHG_REG_IMP_IIC_C = 5,
    MTK_CHG_REG_IOCFG_LM  = 6,
    MTK_CHG_REG_IOCFG_RT  = 7,
    MTK_CHG_REG_COUNT     = 8
};

#define MTK_CHG_TOPCKGEN_PHYS    UINT64_C(0x10000000)
#define MTK_CHG_TOPCKGEN_SIZE    UINT64_C(0x00001000)
#define MTK_CHG_INFRA_AO_PHYS    UINT64_C(0x10001000)
#define MTK_CHG_INFRA_AO_SIZE    UINT64_C(0x00001000)
#define MTK_CHG_PIO_PHYS         UINT64_C(0x10005000)
#define MTK_CHG_PIO_SIZE         UINT64_C(0x00001000)
#define MTK_CHG_APDMA_PHYS       UINT64_C(0x10217000)
#define MTK_CHG_APDMA_SIZE       UINT64_C(0x00001000)
#define MTK_CHG_APDMA_I2C5_OFF   UINT32_C(0x00000400)  // live_lk_fdt.dts: 0x10217400
#define MTK_CHG_I2C5_PHYS        UINT64_C(0x11017000)
#define MTK_CHG_I2C5_SIZE        UINT64_C(0x00001000)
#define MTK_CHG_IMP_IIC_C_PHYS   UINT64_C(0x1101B000)
#define MTK_CHG_IMP_IIC_C_SIZE   UINT64_C(0x00001000)
#define MTK_CHG_IOCFG_LM_PHYS    UINT64_C(0x11E20000)
#define MTK_CHG_IOCFG_LM_SIZE    UINT64_C(0x00001000)
#define MTK_CHG_IOCFG_RT_PHYS    UINT64_C(0x11EA0000)
#define MTK_CHG_IOCFG_RT_SIZE    UINT64_C(0x00001000)

#define MTK_CHG_I2C5_GIC_SPI     UINT32_C(149)         // 0x95 in live_lk_fdt.dts
#define MTK_CHG_UPM6922_ADDR7    UINT8_C(0x6B)         // charger@6b on i2c5

// ============================================================================
// 2. Clocks: topckgen@10000000, infracfg_ao@10001000, imp_iic_wrap_c@1101B000
// ============================================================================
#define MTK_CHG_TOP_CLK_CFG_UPD1     UINT32_C(0x0008)
#define MTK_CHG_TOP_UPD1_I2C_BIT     (UINT32_C(1) << 10)
#define MTK_CHG_TOP_CLK_CFG_10       UINT32_C(0x00B0)  // I2C_SEL [9:8], PDN b15
#define MTK_CHG_TOP_CLK_CFG_10_SET   UINT32_C(0x00B4)
#define MTK_CHG_TOP_CLK_CFG_10_CLR   UINT32_C(0x00B8)
#define MTK_CHG_TOP_I2C_SEL_SHIFT    8u
#define MTK_CHG_TOP_I2C_SEL_MASK     UINT32_C(0x3)
#define MTK_CHG_TOP_I2C_PDN_BIT      (UINT32_C(1) << 15)

#define MTK_CHG_INFRA_CG0_CLR        UINT32_C(0x0084)
#define MTK_CHG_INFRA_CG0_I2C_PSDO   (UINT32_C(1) << 11)
#define MTK_CHG_INFRA_CG0_APDMA_PSDO (UINT32_C(1) << 12)
#define MTK_CHG_INFRA_CG5_CLR        UINT32_C(0x00D4)
#define MTK_CHG_INFRA_CG5_AP_DMA     (UINT32_C(1) << 31)

// imp_iic_wrap_c@1101B000: bit 0 = I2C3 (audio), bit 1 = I2C5 (charger + TCPC)
#define MTK_CHG_IMP_IIC_CG_STA       UINT32_C(0x0E00)
#define MTK_CHG_IMP_IIC_CG_CLR       UINT32_C(0x0E04)
#define MTK_CHG_IMP_IIC_CG_SET       UINT32_C(0x0E08)
#define MTK_CHG_IMP_IIC_C_I2C5_BIT   (UINT32_C(1) << 1)

// ============================================================================
// 3. Pinmux & IOCFG: GPIO140/141 (SCL5/SDA5), GPIO3 (CE), GPIO4 (IRQ)
// ============================================================================
#define MTK_CHG_PIO_DIR0             UINT32_C(0x0000)
#define MTK_CHG_PIO_DIR0_SET         UINT32_C(0x0004)
#define MTK_CHG_PIO_DIR0_CLR         UINT32_C(0x0008)
#define MTK_CHG_PIO_DOUT0            UINT32_C(0x0100)
#define MTK_CHG_PIO_DOUT0_SET        UINT32_C(0x0104)
#define MTK_CHG_PIO_DOUT0_CLR        UINT32_C(0x0108)
#define MTK_CHG_PIO_DIN0             UINT32_C(0x0200)

// GPIO3 (CE active-low) = MODE0[15:12] func 0, GPIO4 (IRQ) = MODE0[19:16] func 0
#define MTK_CHG_PIO_MODE0            UINT32_C(0x0300)
#define MTK_CHG_PIO_MODE0_SET        UINT32_C(0x0304)
#define MTK_CHG_PIO_MODE0_CLR        UINT32_C(0x0308)
#define MTK_CHG_GPIO3_BIT            (UINT32_C(1) << 3)
#define MTK_CHG_GPIO4_BIT            (UINT32_C(1) << 4)
#define MTK_CHG_GPIO3_MODE_MASK      UINT32_C(0x0000F000)
#define MTK_CHG_GPIO4_MODE_MASK      UINT32_C(0x000F0000)

// GPIO140 (SCL5) = MODE17[19:16] func 1, GPIO141 (SDA5) = MODE17[23:20] func 1
#define MTK_CHG_PIO_MODE17           UINT32_C(0x0410)
#define MTK_CHG_PIO_MODE17_SET       UINT32_C(0x0414)
#define MTK_CHG_PIO_MODE17_CLR       UINT32_C(0x0418)
#define MTK_CHG_GPIO140_141_MASK     UINT32_C(0x00FF0000)
#define MTK_CHG_GPIO140_141_I2C5     UINT32_C(0x00110000)

// iocfg_lm@11E20000 (verified in pinctrl-mt6789.c)
#define MTK_CHG_IOCFG_LM_IES140      UINT32_C(0x00D0)  // bit 31
#define MTK_CHG_IOCFG_LM_IES141      UINT32_C(0x00E0)  // bit 5
#define MTK_CHG_IOCFG_LM_PD          UINT32_C(0x0100)  // GPIO140 b19, GPIO141 b25
#define MTK_CHG_IOCFG_LM_PU          UINT32_C(0x0140)  // GPIO140 b19, GPIO141 b25
#define MTK_CHG_IOCFG_LM_SMT140      UINT32_C(0x01E0)  // bit 29
#define MTK_CHG_IOCFG_LM_SMT141      UINT32_C(0x01F0)  // bit 2
#define MTK_CHG_LM_IES140_BIT        (UINT32_C(1) << 31)
#define MTK_CHG_LM_IES141_BIT        (UINT32_C(1) << 5)
#define MTK_CHG_LM_SMT140_BIT        (UINT32_C(1) << 29)
#define MTK_CHG_LM_SMT141_BIT        (UINT32_C(1) << 2)
#define MTK_CHG_LM_PUPD140_141_MASK  ((UINT32_C(1) << 19) | (UINT32_C(1) << 25))

// iocfg_rt@11EA0000 (GPIO4 IRQ: input-enable + pull-up per chg_pins_default)
#define MTK_CHG_IOCFG_RT_IES4        UINT32_C(0x0070)  // bit 27
#define MTK_CHG_IOCFG_RT_PD4         UINT32_C(0x0090)  // bit 27
#define MTK_CHG_IOCFG_RT_PU4         UINT32_C(0x00C0)  // bit 27
#define MTK_CHG_IOCFG_RT_SMT4        UINT32_C(0x0140)  // bit 25
#define MTK_CHG_RT_GPIO4_IES_BIT     (UINT32_C(1) << 27)
#define MTK_CHG_RT_GPIO4_PUPD_BIT    (UINT32_C(1) << 27)
#define MTK_CHG_RT_GPIO4_SMT_BIT     (UINT32_C(1) << 25)

// ============================================================================
// 4. MT6789 I2C5 Controller (mt_i2c_regs_v3 @ 0x11017000) & APDMA Handshake
// ============================================================================
#define MTK_CHG_I2C_DATA_PORT        UINT32_C(0x0000)
#define MTK_CHG_I2C_INTR_MASK        UINT32_C(0x0008)
#define MTK_CHG_I2C_INTR_STAT        UINT32_C(0x000C)
#define MTK_CHG_I2C_CONTROL          UINT32_C(0x0010)
#define MTK_CHG_I2C_TRANSFER_LEN     UINT32_C(0x0014)
#define MTK_CHG_I2C_TRANSAC_LEN      UINT32_C(0x0018)
#define MTK_CHG_I2C_DELAY_LEN        UINT32_C(0x001C)
#define MTK_CHG_I2C_TIMING           UINT32_C(0x0020)
#define MTK_CHG_I2C_START            UINT32_C(0x0024)
#define MTK_CHG_I2C_EXT_CONF         UINT32_C(0x0028)
#define MTK_CHG_I2C_LTIMING          UINT32_C(0x002C)
#define MTK_CHG_I2C_HS               UINT32_C(0x0030)
#define MTK_CHG_I2C_IO_CONFIG        UINT32_C(0x0034)
#define MTK_CHG_I2C_FIFO_ADDR_CLR    UINT32_C(0x0038)
#define MTK_CHG_I2C_SDA_TIMING       UINT32_C(0x003C)
#define MTK_CHG_I2C_TRANSFER_LEN_AUX UINT32_C(0x0044)
#define MTK_CHG_I2C_CLOCK_DIV        UINT32_C(0x0048)
#define MTK_CHG_I2C_SOFT_RESET       UINT32_C(0x0050)
#define MTK_CHG_I2C_SCL_MIS_COMP     UINT32_C(0x0090)
#define MTK_CHG_I2C_SLAVE_ADDR       UINT32_C(0x0094)
#define MTK_CHG_I2C_DEBUG_STAT       UINT32_C(0x00E4)
#define MTK_CHG_I2C_FIFO_STAT        UINT32_C(0x00F4)

#define MTK_CHG_I2C_INTR_COMP        (UINT16_C(1) << 0)
#define MTK_CHG_I2C_INTR_ACKERR      (UINT16_C(1) << 1)
#define MTK_CHG_I2C_INTR_HS_NACKERR  (UINT16_C(1) << 2)
#define MTK_CHG_I2C_INTR_ARB_LOST    (UINT16_C(1) << 3)
#define MTK_CHG_I2C_INTR_RS_XFER     (UINT16_C(1) << 4)
#define MTK_CHG_I2C_INTR_ALL         UINT16_C(0x001F)

#define MTK_CHG_I2C_CTRL_RS          (UINT16_C(1) << 1)
#define MTK_CHG_I2C_CTRL_CLK_EXT_EN  (UINT16_C(1) << 3)
#define MTK_CHG_I2C_CTRL_DIR_CHANGE  (UINT16_C(1) << 4)
#define MTK_CHG_I2C_CTRL_ACKERR_EN   (UINT16_C(1) << 5)

#define MTK_CHG_I2C_START_TRANSAC    UINT16_C(0x0001)
#define MTK_CHG_I2C_START_RS_MUL     (UINT16_C(1) << 14)
#define MTK_CHG_I2C_IO_OPEN_DRAIN    UINT16_C(0x0003)
#define MTK_CHG_I2C_SOFT_RST         UINT16_C(0x0001)
#define MTK_CHG_I2C_HANDSHAKE_RST    UINT16_C(0x0020)

#define MTK_CHG_APDMA_REG_RST        UINT32_C(0x000C)
#define MTK_CHG_APDMA_WARM_RST       UINT32_C(0x0001)
#define MTK_CHG_APDMA_HARD_RST       UINT32_C(0x0002)
#define MTK_CHG_APDMA_HANDSHAKE_RST  UINT32_C(0x0004)

// ============================================================================
// 5. UPM6922 / TI BQ25601 Register Map (REG00..REG0B)
// ============================================================================
#define UPM6922_REG_IINDPM           UINT8_C(0x00)  // EN_HIZ[7], IINDPM[4:0]
#define UPM6922_REG_CTRL0            UINT8_C(0x01)  // WD_RST[6], OTG_CONFIG[5], CHG_CONFIG[4], SYS_MIN[3:1]
#define UPM6922_REG_ICHG             UINT8_C(0x02)  // BOOST_LIM[7], Q1_FULLON[6], ICHG[5:0]
#define UPM6922_REG_PRECHG_TERM      UINT8_C(0x03)  // IPRECHG[7:4], ITERM[3:0]
#define UPM6922_REG_VREG             UINT8_C(0x04)  // VREG[7:3], TOPOFF_TIMER[2:1], VRECHG[0]
#define UPM6922_REG_CTRL1            UINT8_C(0x05)  // EN_TERM[7], WATCHDOG[5:4], EN_TIMER[3], CHG_TIMER[2], TREG[1]
#define UPM6922_REG_CTRL2            UINT8_C(0x06)  // OVP[7:6], BOOSTV[5:4], VINDPM[3:0]
#define UPM6922_REG_CTRL3            UINT8_C(0x07)  // IINDET_EN[7], TMR2X_EN[6], BATFET_DIS[5], ...
#define UPM6922_REG_STAT0            UINT8_C(0x08)  // VBUS_STAT[7:5], CHRG_STAT[4:3], PG_STAT[2], THERM_STAT[1], VSYS_STAT[0]
#define UPM6922_REG_STAT1            UINT8_C(0x09)  // WDT_FAULT[7], BOOST_FAULT[6], CHRG_FAULT[5:4], BAT_FAULT[3], NTC_FAULT[2:0]
#define UPM6922_REG_STAT2            UINT8_C(0x0A)  // VBUS_GD[7], VINDPM_STAT[6], IINDPM_STAT[5], TOPOFF[3], ACOV[2]
#define UPM6922_REG_PART_INFO        UINT8_C(0x0B)  // REG_RST[7], PN[6:3], DEV_REV[1:0]

// REG00: Input Current Limit (100..3200 mA, 100 mA/step, offset 100 mA)
#define UPM6922_R00_EN_HIZ           UINT8_C(0x80)
#define UPM6922_R00_IINDPM_MASK      UINT8_C(0x1F)
#define UPM6922_IINDPM_MIN_MA        UINT32_C(100)
#define UPM6922_IINDPM_MAX_MA        UINT32_C(3200)
#define UPM6922_IINDPM_STEP_MA       UINT32_C(100)

// REG01: Power-On / Watchdog Kick / OTG / Charge Enable
#define UPM6922_R01_PFM_DIS          UINT8_C(0x80)
#define UPM6922_R01_WD_RST           UINT8_C(0x40)
#define UPM6922_R01_OTG_CONFIG       UINT8_C(0x20)
#define UPM6922_R01_CHG_CONFIG       UINT8_C(0x10)
#define UPM6922_R01_SYS_MIN_MASK     UINT8_C(0x0E)
#define UPM6922_R01_SYS_MIN_SHIFT    1u
#define UPM6922_R01_MIN_VBAT_SEL     UINT8_C(0x01)

// REG02: Fast-Charge Current (0..3000 mA, 60 mA/step) & Boost Current Limit
#define UPM6922_R02_BOOST_LIM_1200   UINT8_C(0x80)  // 0 = 500 mA, 1 = 1200 mA
#define UPM6922_R02_ICHG_MASK        UINT8_C(0x3F)
#define UPM6922_ICHG_MIN_MA          UINT32_C(0)
#define UPM6922_ICHG_MAX_MA          UINT32_C(3000)
#define UPM6922_ICHG_STEP_MA         UINT32_C(60)
#define UPM6922_ICHG_MAX_CODE        UINT8_C(50)    // 50 * 60 = 3000 mA

// REG03: Precharge & Termination Current (60..780 mA, 60 mA/step, offset 60 mA)
#define UPM6922_R03_IPRECHG_MASK     UINT8_C(0xF0)
#define UPM6922_R03_IPRECHG_SHIFT    4u
#define UPM6922_R03_ITERM_MASK       UINT8_C(0x0F)
#define UPM6922_IPRE_TERM_MIN_MA     UINT32_C(60)
#define UPM6922_IPRE_TERM_MAX_MA     UINT32_C(780)
#define UPM6922_IPRE_TERM_STEP_MA    UINT32_C(60)

// REG04: Battery Regulation Voltage (3856..4624 mV, 32 mV/step, offset 3856 mV)
#define UPM6922_R04_VREG_MASK        UINT8_C(0xF8)
#define UPM6922_R04_VREG_SHIFT       3u
#define UPM6922_R04_TOPOFF_MASK      UINT8_C(0x06)
#define UPM6922_R04_VRECHG_200MV     UINT8_C(0x01)
#define UPM6922_VREG_MIN_MV          UINT32_C(3856)
#define UPM6922_VREG_MAX_MV          UINT32_C(4624)
#define UPM6922_VREG_STEP_MV         UINT32_C(32)
#define UPM6922_VREG_MAX_CODE        UINT8_C(24)    // 3856 + 24*32 = 4624 mV

// REG05: Watchdog & Termination/Safety Timer Control
#define UPM6922_R05_EN_TERM          UINT8_C(0x80)
#define UPM6922_R05_WATCHDOG_MASK    UINT8_C(0x30)
#define UPM6922_R05_WATCHDOG_SHIFT   4u
#define UPM6922_R05_WATCHDOG_DIS     UINT8_C(0x00)
#define UPM6922_R05_WATCHDOG_40S     UINT8_C(0x10)
#define UPM6922_R05_WATCHDOG_80S     UINT8_C(0x20)
#define UPM6922_R05_WATCHDOG_160S    UINT8_C(0x30)
#define UPM6922_R05_EN_TIMER         UINT8_C(0x08)
#define UPM6922_R05_CHG_TIMER_10H    UINT8_C(0x04)

// REG06: OVP, Boost Voltage (4850/5000/5150/5300 mV), VINDPM (3900..5400 mV)
#define UPM6922_R06_OVP_MASK         UINT8_C(0xC0)
#define UPM6922_R06_BOOSTV_MASK      UINT8_C(0x30)
#define UPM6922_R06_BOOSTV_SHIFT     4u
#define UPM6922_R06_BOOSTV_4850MV    UINT8_C(0x00)
#define UPM6922_R06_BOOSTV_5000MV    UINT8_C(0x10)
#define UPM6922_R06_BOOSTV_5150MV    UINT8_C(0x20)
#define UPM6922_R06_BOOSTV_5300MV    UINT8_C(0x30)
#define UPM6922_R06_VINDPM_MASK      UINT8_C(0x0F)
#define UPM6922_VINDPM_MIN_MV        UINT32_C(3900)
#define UPM6922_VINDPM_MAX_MV        UINT32_C(5400)
#define UPM6922_VINDPM_STEP_MV       UINT32_C(100)

// REG07: Misc Control (NEVER set BATFET_DIS during normal operation!)
#define UPM6922_R07_IINDET_EN        UINT8_C(0x80)
#define UPM6922_R07_TMR2X_EN         UINT8_C(0x40)
#define UPM6922_R07_BATFET_DIS       UINT8_C(0x20)

// REG08: System Status (volatile)
#define UPM6922_R08_VBUS_STAT_MASK   UINT8_C(0xE0)
#define UPM6922_R08_VBUS_STAT_SHIFT  5u
#define UPM6922_VBUS_NONE            UINT8_C(0)
#define UPM6922_VBUS_USB_SDP         UINT8_C(1)
#define UPM6922_VBUS_USB_CDP         UINT8_C(2)
#define UPM6922_VBUS_USB_DCP         UINT8_C(3)
#define UPM6922_VBUS_UNKNOWN         UINT8_C(5)
#define UPM6922_VBUS_NON_STD         UINT8_C(6)
#define UPM6922_VBUS_USB_OTG         UINT8_C(7)

#define UPM6922_R08_CHRG_STAT_MASK   UINT8_C(0x18)
#define UPM6922_R08_CHRG_STAT_SHIFT  3u
#define UPM6922_CHRG_NOT_CHARGING    UINT8_C(0)
#define UPM6922_CHRG_PRECHARGE       UINT8_C(1)
#define UPM6922_CHRG_FAST_CHARGE     UINT8_C(2)
#define UPM6922_CHRG_TERM_DONE       UINT8_C(3)

#define UPM6922_R08_PG_STAT          UINT8_C(0x04)
#define UPM6922_R08_THERM_STAT       UINT8_C(0x02)
#define UPM6922_R08_VSYS_STAT        UINT8_C(0x01)

// REG09: Fault Status (volatile, clear-on-read)
#define UPM6922_R09_WDT_FAULT        UINT8_C(0x80)
#define UPM6922_R09_BOOST_FAULT      UINT8_C(0x40)
#define UPM6922_R09_CHRG_FAULT_MASK  UINT8_C(0x30)
#define UPM6922_R09_CHRG_FAULT_SHIFT 4u
#define UPM6922_CHRG_FAULT_NORMAL    UINT8_C(0)
#define UPM6922_CHRG_FAULT_INPUT     UINT8_C(1)
#define UPM6922_CHRG_FAULT_THERMAL   UINT8_C(2)
#define UPM6922_CHRG_FAULT_TIMER     UINT8_C(3)
#define UPM6922_R09_BAT_FAULT        UINT8_C(0x08)
#define UPM6922_R09_NTC_FAULT_MASK   UINT8_C(0x07)
#define UPM6922_NTC_NORMAL           UINT8_C(0)
#define UPM6922_NTC_WARM             UINT8_C(2)
#define UPM6922_NTC_COOL             UINT8_C(3)
#define UPM6922_NTC_COLD             UINT8_C(5)
#define UPM6922_NTC_HOT              UINT8_C(6)

// REG0A: VBUS & DPM Status (volatile)
#define UPM6922_R0A_VBUS_GD          UINT8_C(0x80)
#define UPM6922_R0A_VINDPM_STAT      UINT8_C(0x40)
#define UPM6922_R0A_IINDPM_STAT      UINT8_C(0x20)
#define UPM6922_R0A_TOPOFF_ACTIVE    UINT8_C(0x08)
#define UPM6922_R0A_ACOV_STAT        UINT8_C(0x04)

// REG0B: Part Information (volatile)
#define UPM6922_R0B_REG_RST          UINT8_C(0x80)
#define UPM6922_R0B_PN_MASK          UINT8_C(0x78)
#define UPM6922_R0B_PN_SHIFT         3u
#define UPM6922_R0B_DEV_REV_MASK     UINT8_C(0x03)

// Known BQ25601 / UPM6922 compatible PN[3:0] values in REG0B[6:3]:
//   0x02 = TI BQ25601 / BQ25601D / UPM6922 / SGM41511 / ETA6963 standard ID
//   0x03 = UPM6922P / BQ2560x rev variant
//   0x08 = SY6974 / BQ2560x-compatible second source
//   0x09 = BQ25601D / variant
#define UPM6922_PN_BQ25601           UINT8_C(0x02)
#define UPM6922_PN_UPM6922P          UINT8_C(0x03)
#define UPM6922_PN_COMPAT_ALT        UINT8_C(0x08)
#define UPM6922_PN_BQ25601D_ALT      UINT8_C(0x09)

// ============================================================================
// 6. Coolpad CPDAY11 Verified Safe Battery & Charger Limits (cpday11.dts)
// ============================================================================
// Cell spec (bat: battery):
//   constant-charge-voltage-max-microvolt = <4400000> (exact REG04 code 0x11)
//   constant-charge-current-max-microamp  = <2000000> (REG02 code 33 -> 1980 mA <= 2000 mA)
//   precharge-current-microamp            = <180000>  (exact REG03 hi code 2)
//   charge-term-current-microamp          = <180000>  (exact REG03 lo code 2)
//   input-voltage-limit-microvolt         = <4300000> (exact REG06 lo code 4)
//   input-current-limit-microamp          = <2000000> (exact REG00 code 19)
#define MTK_CHG_CPDAY11_VREG_MV      UINT32_C(4400)
#define MTK_CHG_CPDAY11_ICHG_MA      UINT32_C(2000)
#define MTK_CHG_CPDAY11_IINDPM_MA    UINT32_C(2000)
#define MTK_CHG_CPDAY11_VINDPM_MV    UINT32_C(4300)
#define MTK_CHG_CPDAY11_IPRECHG_MA   UINT32_C(180)
#define MTK_CHG_CPDAY11_ITERM_MA     UINT32_C(180)
#define MTK_CHG_CPDAY11_IINDPM_SAFE_CAP_MA UINT32_C(2000)
#define MTK_CHG_CPDAY11_ICHG_SAFE_CAP_MA   UINT32_C(2000)
#define MTK_CHG_CPDAY11_VREG_SAFE_CAP_MV   UINT32_C(4400)

enum MtkChargerError {
    MTK_CHG_OK           = 0,
    MTK_CHG_ERR_INVAL    = -1,
    MTK_CHG_ERR_NO_HW    = -2,   // 0xFFFFFFFF MMIO (QEMU virt / unmapped)
    MTK_CHG_ERR_I2C_NACK = -3,
    MTK_CHG_ERR_I2C_ARB  = -4,
    MTK_CHG_ERR_I2C_TMO  = -5,
    MTK_CHG_ERR_BAD_PART = -6    // REG0B invalid (0x00 / 0xFF / unsupported PN)
};

enum MtkChargerHealth {
    MTK_CHG_HEALTH_GOOD            = 0,
    MTK_CHG_HEALTH_WATCHDOG_EXPIRE = 1,
    MTK_CHG_HEALTH_OVERVOLTAGE     = 2,  // BAT_FAULT
    MTK_CHG_HEALTH_OVERCURRENT     = 3,  // BOOST_FAULT
    MTK_CHG_HEALTH_INPUT_FAILURE   = 4,  // CHRG_FAULT = INPUT
    MTK_CHG_HEALTH_OVERHEAT        = 5,  // CHRG_FAULT = THERMAL
    MTK_CHG_HEALTH_SAFETY_TIMER    = 6,  // CHRG_FAULT = CST_EXPIRE
    MTK_CHG_HEALTH_WARM            = 7,  // NTC = WARM
    MTK_CHG_HEALTH_COOL            = 8,  // NTC = COOL
    MTK_CHG_HEALTH_COLD            = 9,  // NTC = COLD
    MTK_CHG_HEALTH_HOT             = 10, // NTC = HOT
    MTK_CHG_HEALTH_UNKNOWN         = 11
};

// ============================================================================
// 7. Data Structures & Hardware Abstraction
// ============================================================================
typedef struct MtkChargerOps {
    void *ctx;
    uint32_t (*read32)(void *ctx, unsigned region, uint32_t off);
    void (*write32)(void *ctx, unsigned region, uint32_t off, uint32_t val);
    uint16_t (*read16)(void *ctx, unsigned region, uint32_t off);
    void (*write16)(void *ctx, unsigned region, uint32_t off, uint16_t val);
    void (*delay_us)(void *ctx, uint32_t us);
    uint64_t (*now_us)(void *ctx);
} MtkChargerOps;

typedef struct MtkChargerI2cTiming {
    uint16_t timing;
    uint16_t ltiming;
    uint16_t ext_conf;
    uint16_t sda_timing;
    uint16_t clock_div;
    uint16_t hs;
} MtkChargerI2cTiming;

typedef struct MtkChargerConfig {
    uint32_t iindpm_ma;       // Input current limit (clamped to [100, safe cap])
    uint32_t ichg_ma;         // Fast-charge current (clamped to [0, safe cap])
    uint32_t vreg_mv;         // Battery regulation voltage (clamped to [3856, safe cap])
    uint32_t vindpm_mv;       // Input voltage DPM threshold (clamped to [3900, 5400])
    uint32_t iprechg_ma;      // Precharge current (clamped to [60, 780])
    uint32_t iterm_ma;        // Termination current (clamped to [60, 780])
    uint32_t watchdog_sec;    // 0 (disabled), 40, 80, or 160
    bool enable_charging;     // REG01.CHG_CONFIG & GPIO3 active-low CE
    bool enable_termination;  // REG05.EN_TERM
    bool enable_safety_timer; // REG05.EN_TIMER
} MtkChargerConfig;

typedef struct MtkChargerStatus {
    uint8_t reg08;
    uint8_t reg09;
    uint8_t reg0a;
    uint8_t reg0b;
    uint8_t part_number;
    uint8_t dev_rev;
    uint8_t vbus_stat;
    uint8_t chrg_stat;
    uint8_t chrg_fault;
    uint8_t ntc_fault;
    uint8_t health;
    uint8_t online;
    uint8_t power_good;
    uint8_t vbus_good;
    uint8_t charging_enabled;
    uint8_t otg_enabled;
    uint8_t hiz_enabled;
    uint8_t therm_stat;
    uint8_t vsys_stat;
    uint8_t vindpm_stat;
    uint8_t iindpm_stat;
    uint8_t acov_stat;
    uint8_t wdt_fault;
    uint8_t boost_fault;
    uint8_t bat_fault;
    uint8_t irq_asserted;
    uint16_t iindpm_ma;
    uint16_t ichg_ma;
    uint16_t vreg_mv;
    uint16_t vindpm_mv;
    uint16_t iprechg_ma;
    uint16_t iterm_ma;
} MtkChargerStatus;

typedef struct MtkChargerHw {
    MtkChargerOps ops;
    MtkChargerI2cTiming i2c_timing;
    uint16_t last_i2c_stat;
    uint8_t part_number;
    uint8_t dev_rev;
    bool clocks_ready;
    bool chip_probed;
    bool desired_chg_enable;  // Preserved across OTG boost pause/restore
    bool otg_enabled;
    uint32_t iindpm_cap_ma;
    uint32_t ichg_cap_ma;
    uint32_t vreg_cap_mv;
} MtkChargerHw;

// ============================================================================
// 8. Pure Encode / Decode Helpers (UPM6922 / BQ25601)
// ============================================================================
static inline uint8_t mtk_chg_encode_iindpm(uint32_t ma) {
    if (ma < UPM6922_IINDPM_MIN_MA) {
        ma = UPM6922_IINDPM_MIN_MA;
    } else if (ma > UPM6922_IINDPM_MAX_MA) {
        ma = UPM6922_IINDPM_MAX_MA;
    }
    return (uint8_t)(((ma - UPM6922_IINDPM_MIN_MA) / UPM6922_IINDPM_STEP_MA) &
                     UPM6922_R00_IINDPM_MASK);
}

static inline uint16_t mtk_chg_decode_iindpm(uint8_t reg00) {
    return (uint16_t)(UPM6922_IINDPM_MIN_MA +
                      (uint32_t)(reg00 & UPM6922_R00_IINDPM_MASK) * UPM6922_IINDPM_STEP_MA);
}

static inline uint8_t mtk_chg_encode_ichg(uint32_t ma) {
    if (ma > UPM6922_ICHG_MAX_MA) {
        ma = UPM6922_ICHG_MAX_MA;
    }
    uint32_t code = ma / UPM6922_ICHG_STEP_MA;
    if (code > UPM6922_ICHG_MAX_CODE) {
        code = UPM6922_ICHG_MAX_CODE;
    }
    return (uint8_t)(code & UPM6922_R02_ICHG_MASK);
}

static inline uint16_t mtk_chg_decode_ichg(uint8_t reg02) {
    uint32_t code = (uint32_t)(reg02 & UPM6922_R02_ICHG_MASK);
    if (code > UPM6922_ICHG_MAX_CODE) {
        code = UPM6922_ICHG_MAX_CODE;
    }
    return (uint16_t)(code * UPM6922_ICHG_STEP_MA);
}

static inline uint8_t mtk_chg_encode_ipre_term(uint32_t ma) {
    if (ma < UPM6922_IPRE_TERM_MIN_MA) {
        ma = UPM6922_IPRE_TERM_MIN_MA;
    } else if (ma > UPM6922_IPRE_TERM_MAX_MA) {
        ma = UPM6922_IPRE_TERM_MAX_MA;
    }
    return (uint8_t)(((ma - UPM6922_IPRE_TERM_MIN_MA) / UPM6922_IPRE_TERM_STEP_MA) & 0x0Fu);
}

static inline uint16_t mtk_chg_decode_iprechg(uint8_t reg03) {
    uint32_t code = (uint32_t)((reg03 & UPM6922_R03_IPRECHG_MASK) >> UPM6922_R03_IPRECHG_SHIFT);
    if (code > 12u) {
        code = 12u;
    }
    return (uint16_t)(UPM6922_IPRE_TERM_MIN_MA + code * UPM6922_IPRE_TERM_STEP_MA);
}

static inline uint16_t mtk_chg_decode_iterm(uint8_t reg03) {
    uint32_t code = (uint32_t)(reg03 & UPM6922_R03_ITERM_MASK);
    if (code > 12u) {
        code = 12u;
    }
    return (uint16_t)(UPM6922_IPRE_TERM_MIN_MA + code * UPM6922_IPRE_TERM_STEP_MA);
}

static inline uint8_t mtk_chg_encode_vreg(uint32_t mv) {
    if (mv < UPM6922_VREG_MIN_MV) {
        mv = UPM6922_VREG_MIN_MV;
    } else if (mv > UPM6922_VREG_MAX_MV) {
        mv = UPM6922_VREG_MAX_MV;
    }
    uint32_t code = (mv - UPM6922_VREG_MIN_MV) / UPM6922_VREG_STEP_MV;
    if (code > UPM6922_VREG_MAX_CODE) {
        code = UPM6922_VREG_MAX_CODE;
    }
    return (uint8_t)((code << UPM6922_R04_VREG_SHIFT) & UPM6922_R04_VREG_MASK);
}

static inline uint16_t mtk_chg_decode_vreg(uint8_t reg04) {
    uint32_t code = (uint32_t)((reg04 & UPM6922_R04_VREG_MASK) >> UPM6922_R04_VREG_SHIFT);
    if (code > UPM6922_VREG_MAX_CODE) {
        code = UPM6922_VREG_MAX_CODE;
    }
    return (uint16_t)(UPM6922_VREG_MIN_MV + code * UPM6922_VREG_STEP_MV);
}

static inline uint8_t mtk_chg_encode_vindpm(uint32_t mv) {
    if (mv < UPM6922_VINDPM_MIN_MV) {
        mv = UPM6922_VINDPM_MIN_MV;
    } else if (mv > UPM6922_VINDPM_MAX_MV) {
        mv = UPM6922_VINDPM_MAX_MV;
    }
    return (uint8_t)(((mv - UPM6922_VINDPM_MIN_MV) / UPM6922_VINDPM_STEP_MV) &
                     UPM6922_R06_VINDPM_MASK);
}

static inline uint16_t mtk_chg_decode_vindpm(uint8_t reg06) {
    return (uint16_t)(UPM6922_VINDPM_MIN_MV +
                      (uint32_t)(reg06 & UPM6922_R06_VINDPM_MASK) * UPM6922_VINDPM_STEP_MV);
}

static inline uint8_t mtk_chg_encode_watchdog(uint32_t sec) {
    if (sec == 0u) {
        return UPM6922_R05_WATCHDOG_DIS;
    }
    if (sec <= 40u) {
        return UPM6922_R05_WATCHDOG_40S;
    }
    if (sec <= 80u) {
        return UPM6922_R05_WATCHDOG_80S;
    }
    return UPM6922_R05_WATCHDOG_160S;
}

static inline bool mtk_chg_part_info_valid(uint8_t reg0b, uint8_t *out_pn, uint8_t *out_rev) {
    if (reg0b == UINT8_C(0x00) || reg0b == UINT8_C(0xFF)) {
        return false;
    }
    const uint8_t pn = (uint8_t)((reg0b & UPM6922_R0B_PN_MASK) >> UPM6922_R0B_PN_SHIFT);
    const uint8_t rev = (uint8_t)(reg0b & UPM6922_R0B_DEV_REV_MASK);
    if (out_pn) {
        *out_pn = pn;
    }
    if (out_rev) {
        *out_rev = rev;
    }
    return (pn == UPM6922_PN_BQ25601 ||
            pn == UPM6922_PN_UPM6922P ||
            pn == UPM6922_PN_COMPAT_ALT ||
            pn == UPM6922_PN_BQ25601D_ALT);
}

// Health evaluation matching verified cpday11-7.4 commit 36bb5b2ce:
//   WDT_FAULT -> BAT_FAULT -> BOOST_FAULT -> CHRG_FAULT -> NTC_FAULT -> GOOD.
//   Never conflates chrg_stat with chrg_fault, and never lets NTC=0 mask faults.
static inline uint8_t mtk_chg_decode_health(uint8_t reg09) {
    if ((reg09 & UPM6922_R09_WDT_FAULT) != 0u) {
        return (uint8_t)MTK_CHG_HEALTH_WATCHDOG_EXPIRE;
    }
    if ((reg09 & UPM6922_R09_BAT_FAULT) != 0u) {
        return (uint8_t)MTK_CHG_HEALTH_OVERVOLTAGE;
    }
    if ((reg09 & UPM6922_R09_BOOST_FAULT) != 0u) {
        return (uint8_t)MTK_CHG_HEALTH_OVERCURRENT;
    }
    const uint8_t chrg_fault =
        (uint8_t)((reg09 & UPM6922_R09_CHRG_FAULT_MASK) >> UPM6922_R09_CHRG_FAULT_SHIFT);
    if (chrg_fault != UPM6922_CHRG_FAULT_NORMAL) {
        switch (chrg_fault) {
            case UPM6922_CHRG_FAULT_INPUT:   return (uint8_t)MTK_CHG_HEALTH_INPUT_FAILURE;
            case UPM6922_CHRG_FAULT_THERMAL: return (uint8_t)MTK_CHG_HEALTH_OVERHEAT;
            case UPM6922_CHRG_FAULT_TIMER:   return (uint8_t)MTK_CHG_HEALTH_SAFETY_TIMER;
            default:                         return (uint8_t)MTK_CHG_HEALTH_UNKNOWN;
        }
    }
    const uint8_t ntc = (uint8_t)(reg09 & UPM6922_R09_NTC_FAULT_MASK);
    switch (ntc) {
        case UPM6922_NTC_NORMAL: return (uint8_t)MTK_CHG_HEALTH_GOOD;
        case UPM6922_NTC_WARM:   return (uint8_t)MTK_CHG_HEALTH_WARM;
        case UPM6922_NTC_COOL:   return (uint8_t)MTK_CHG_HEALTH_COOL;
        case UPM6922_NTC_COLD:   return (uint8_t)MTK_CHG_HEALTH_COLD;
        case UPM6922_NTC_HOT:    return (uint8_t)MTK_CHG_HEALTH_HOT;
        default:                 return (uint8_t)MTK_CHG_HEALTH_UNKNOWN;
    }
}

static inline MtkChargerConfig mtk_chg_cpday11_default_config(void) {
    MtkChargerConfig cfg;
    cfg.iindpm_ma = MTK_CHG_CPDAY11_IINDPM_MA;
    cfg.ichg_ma = MTK_CHG_CPDAY11_ICHG_MA;
    cfg.vreg_mv = MTK_CHG_CPDAY11_VREG_MV;
    cfg.vindpm_mv = MTK_CHG_CPDAY11_VINDPM_MV;
    cfg.iprechg_ma = MTK_CHG_CPDAY11_IPRECHG_MA;
    cfg.iterm_ma = MTK_CHG_CPDAY11_ITERM_MA;
    cfg.watchdog_sec = 40u;
    cfg.enable_charging = true;
    cfg.enable_termination = true;
    cfg.enable_safety_timer = true;
    return cfg;
}

// ============================================================================
// 9. Low-Level MMIO Helpers & QEMU Dead-Bus Guard
// ============================================================================
static inline uint32_t mtk_chg_r32(const MtkChargerHw *hw, unsigned region, uint32_t off) {
    return hw->ops.read32(hw->ops.ctx, region, off);
}

static inline void mtk_chg_w32(const MtkChargerHw *hw, unsigned region, uint32_t off, uint32_t v) {
    hw->ops.write32(hw->ops.ctx, region, off, v);
}

static inline void mtk_chg_rmw32(const MtkChargerHw *hw, unsigned region, uint32_t off,
                                 uint32_t clr_mask, uint32_t set_mask) {
    const uint32_t cur = mtk_chg_r32(hw, region, off);
    mtk_chg_w32(hw, region, off, (cur & ~clr_mask) | set_mask);
}

static inline uint16_t mtk_chg_r16(const MtkChargerHw *hw, unsigned region, uint32_t off) {
    return hw->ops.read16(hw->ops.ctx, region, off);
}

static inline void mtk_chg_w16(const MtkChargerHw *hw, unsigned region, uint32_t off, uint16_t v) {
    hw->ops.write16(hw->ops.ctx, region, off, v);
}

static inline void mtk_chg_delay(const MtkChargerHw *hw, uint32_t us) {
    if (hw->ops.delay_us && us > 0u) {
        hw->ops.delay_us(hw->ops.ctx, us);
    }
}

static inline uint64_t mtk_chg_now_us(const MtkChargerHw *hw) {
    return hw->ops.now_us ? hw->ops.now_us(hw->ops.ctx) : UINT64_C(0);
}

static inline bool mtk_chg_ops_valid(const MtkChargerHw *hw) {
    return hw != NULL &&
           hw->ops.read32 != NULL && hw->ops.write32 != NULL &&
           hw->ops.read16 != NULL && hw->ops.write16 != NULL &&
           hw->ops.now_us != NULL;
}

static inline void mtk_chg_hw_init_struct(MtkChargerHw *hw, MtkChargerOps ops) {
    if (!hw) {
        return;
    }
    hw->ops = ops;
    hw->i2c_timing.timing = 0x001Bu;
    hw->i2c_timing.ltiming = 0x0025u;
    hw->i2c_timing.ext_conf = 0x1301u;
    hw->i2c_timing.sda_timing = 0x100Au;
    hw->i2c_timing.clock_div = 0u;
    hw->i2c_timing.hs = 0u;
    hw->last_i2c_stat = 0u;
    hw->part_number = 0u;
    hw->dev_rev = 0u;
    hw->clocks_ready = false;
    hw->chip_probed = false;
    hw->desired_chg_enable = true;
    hw->otg_enabled = false;
    hw->iindpm_cap_ma = MTK_CHG_CPDAY11_IINDPM_SAFE_CAP_MA;
    hw->ichg_cap_ma = MTK_CHG_CPDAY11_ICHG_SAFE_CAP_MA;
    hw->vreg_cap_mv = MTK_CHG_CPDAY11_VREG_SAFE_CAP_MV;
}

// Strict read-only QEMU / non-MT6789 guard: checks PIO DIN0, topckgen CLK_CFG_10,
// and imp_iic_wrap_c CG_STA before performing ANY MMIO write. Rejects BOTH
// 0xFFFFFFFF and all-zero QEMU virt VIRT_PCIE_MMIO reads.
static inline bool mtk_chg_hw_present(const MtkChargerHw *hw) {
    if (!mtk_chg_ops_valid(hw)) {
        return false;
    }
    const uint32_t din0 = mtk_chg_r32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_DIN0);
    const uint32_t cfg10 = mtk_chg_r32(hw, MTK_CHG_REG_TOPCKGEN, MTK_CHG_TOP_CLK_CFG_10);
    const uint32_t cg_sta = mtk_chg_r32(hw, MTK_CHG_REG_IMP_IIC_C, MTK_CHG_IMP_IIC_CG_STA);
    if (din0 == UINT32_C(0xFFFFFFFF) || cfg10 == UINT32_C(0xFFFFFFFF) ||
        cg_sta == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    if (din0 == 0u && cfg10 == 0u && cg_sta == 0u) {
        return false;
    }
    return true;
}

// Exact MT6789 400 kHz Fast-Mode timing tuples (clock-div=1, timing_adjust=1, ltiming_adjust=1).
static inline MtkChargerI2cTiming mtk_chg_i2c_timing_for_sel(uint32_t sel) {
    MtkChargerI2cTiming t;
    switch (sel & 0x3u) {
        case 0u:  // 26.0 MHz XO -> 393.9 kHz
            t.timing = 0x001Bu; t.ltiming = 0x0025u; t.ext_conf = 0x1301u;
            t.sda_timing = 0x100Au; t.clock_div = 0u; t.hs = 0u;
            break;
        case 1u:  // 68.25 MHz -> 396.8 kHz
            t.timing = 0x040Cu; t.ltiming = 0x0114u; t.ext_conf = 0x3201u;
            t.sda_timing = 0x1005u; t.clock_div = 0u; t.hs = 0u;
            break;
        default:  // 124.8 MHz -> 400.0 kHz
            t.timing = 0x0419u; t.ltiming = 0x0123u; t.ext_conf = 0x5801u;
            t.sda_timing = 0x100Au; t.clock_div = 0u; t.hs = 0u;
            break;
    }
    return t;
}

// ============================================================================
// 10. MT6789 I2C5 Clock, Pinmux, Reset, and Polled PIO Transfers
// ============================================================================
static inline int mtk_chg_configure_clocks_and_pins(MtkChargerHw *hw) {
    if (!mtk_chg_hw_present(hw)) {
        return MTK_CHG_ERR_NO_HW;
    }

    // 1. Force topckgen CLK_TOP_I2C_SEL = 0 (always-on 26 MHz XO, agreeing with
    //    NativeIlitekTouch on I2C0 and NativeMtkAudio on I2C3) and clear PDN.
    mtk_chg_w32(hw, MTK_CHG_REG_TOPCKGEN, MTK_CHG_TOP_CLK_CFG_10_CLR,
                (MTK_CHG_TOP_I2C_SEL_MASK << MTK_CHG_TOP_I2C_SEL_SHIFT) | MTK_CHG_TOP_I2C_PDN_BIT);
    mtk_chg_w32(hw, MTK_CHG_REG_TOPCKGEN, MTK_CHG_TOP_CLK_CFG_UPD1, MTK_CHG_TOP_UPD1_I2C_BIT);

    // 2. Ungate infracfg_ao I2C/APDMA pseudo gates and imp_iic_wrap_c bit 1 (I2C5 ONLY).
    mtk_chg_w32(hw, MTK_CHG_REG_INFRA_AO, MTK_CHG_INFRA_CG0_CLR,
                MTK_CHG_INFRA_CG0_I2C_PSDO | MTK_CHG_INFRA_CG0_APDMA_PSDO);
    mtk_chg_w32(hw, MTK_CHG_REG_INFRA_AO, MTK_CHG_INFRA_CG5_CLR, MTK_CHG_INFRA_CG5_AP_DMA);
    mtk_chg_w32(hw, MTK_CHG_REG_IMP_IIC_C, MTK_CHG_IMP_IIC_CG_CLR, MTK_CHG_IMP_IIC_C_I2C5_BIT);

    // 3. Pinmux GPIO140/141 -> func 1 (SCL5/SDA5), IES=1, SMT=1, PU=1, PD=0.
    mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_MODE17_CLR, MTK_CHG_GPIO140_141_MASK);
    mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_MODE17_SET, MTK_CHG_GPIO140_141_I2C5);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_LM, MTK_CHG_IOCFG_LM_IES140, 0u, MTK_CHG_LM_IES140_BIT);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_LM, MTK_CHG_IOCFG_LM_IES141, 0u, MTK_CHG_LM_IES141_BIT);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_LM, MTK_CHG_IOCFG_LM_SMT140, 0u, MTK_CHG_LM_SMT140_BIT);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_LM, MTK_CHG_IOCFG_LM_SMT141, 0u, MTK_CHG_LM_SMT141_BIT);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_LM, MTK_CHG_IOCFG_LM_PD, MTK_CHG_LM_PUPD140_141_MASK, 0u);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_LM, MTK_CHG_IOCFG_LM_PU, 0u, MTK_CHG_LM_PUPD140_141_MASK);

    // 4. Pinmux GPIO4 (CHG IRQ, active-low falling edge): func 0, input, IES=1, SMT=1, PU=1, PD=0.
    mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_MODE0_CLR, MTK_CHG_GPIO4_MODE_MASK);
    mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_DIR0_CLR, MTK_CHG_GPIO4_BIT);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_RT, MTK_CHG_IOCFG_RT_IES4, 0u, MTK_CHG_RT_GPIO4_IES_BIT);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_RT, MTK_CHG_IOCFG_RT_SMT4, 0u, MTK_CHG_RT_GPIO4_SMT_BIT);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_RT, MTK_CHG_IOCFG_RT_PD4, MTK_CHG_RT_GPIO4_PUPD_BIT, 0u);
    mtk_chg_rmw32(hw, MTK_CHG_REG_IOCFG_RT, MTK_CHG_IOCFG_RT_PU4, 0u, MTK_CHG_RT_GPIO4_PUPD_BIT);

    // 5. Pinmux GPIO3 (CHG CE, active-low): func 0, drive DOUT=0 BEFORE DIR=1 (enable charging).
    mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_MODE0_CLR, MTK_CHG_GPIO3_MODE_MASK);
    mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_DOUT0_CLR, MTK_CHG_GPIO3_BIT);
    mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_DIR0_SET, MTK_CHG_GPIO3_BIT);

    const uint32_t cfg10 = mtk_chg_r32(hw, MTK_CHG_REG_TOPCKGEN, MTK_CHG_TOP_CLK_CFG_10);
    const uint32_t sel = (cfg10 != UINT32_C(0xFFFFFFFF))
        ? ((cfg10 >> MTK_CHG_TOP_I2C_SEL_SHIFT) & MTK_CHG_TOP_I2C_SEL_MASK)
        : 0u;
    hw->i2c_timing = mtk_chg_i2c_timing_for_sel(sel);
    hw->clocks_ready = true;
    mtk_chg_delay(hw, 50u);
    return MTK_CHG_OK;
}

static inline void mtk_chg_set_ce_gpio(const MtkChargerHw *hw, bool enable_charging) {
    if (!mtk_chg_ops_valid(hw)) {
        return;
    }
    // GPIO3 is active-low /CE: 0 = charging enabled, 1 = charging disabled.
    if (enable_charging) {
        mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_DOUT0_CLR, MTK_CHG_GPIO3_BIT);
    } else {
        mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_DOUT0_SET, MTK_CHG_GPIO3_BIT);
    }
    mtk_chg_w32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_DIR0_SET, MTK_CHG_GPIO3_BIT);
}

static inline bool mtk_chg_is_irq_asserted(const MtkChargerHw *hw) {
    if (!mtk_chg_ops_valid(hw)) {
        return false;
    }
    const uint32_t din = mtk_chg_r32(hw, MTK_CHG_REG_PIO, MTK_CHG_PIO_DIN0);
    if (din == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    return (din & MTK_CHG_GPIO4_BIT) == 0u;
}

// MT6789 I2C5 + APDMA sync handshake reset (matches i2c-mt65xx.c mtk_i2c_init_hw).
static inline void mtk_chg_i2c5_reset(const MtkChargerHw *hw) {
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_START, 0u);
    const uint16_t pending = mtk_chg_r16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_STAT);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_STAT, pending);

    mtk_chg_w32(hw, MTK_CHG_REG_APDMA, MTK_CHG_APDMA_I2C5_OFF + MTK_CHG_APDMA_REG_RST,
                MTK_CHG_APDMA_WARM_RST);
    mtk_chg_delay(hw, 10u);
    mtk_chg_w32(hw, MTK_CHG_REG_APDMA, MTK_CHG_APDMA_I2C5_OFF + MTK_CHG_APDMA_REG_RST, 0u);
    mtk_chg_delay(hw, 10u);
    mtk_chg_w32(hw, MTK_CHG_REG_APDMA, MTK_CHG_APDMA_I2C5_OFF + MTK_CHG_APDMA_REG_RST,
                MTK_CHG_APDMA_HANDSHAKE_RST | MTK_CHG_APDMA_HARD_RST);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_SOFT_RESET,
                (uint16_t)(MTK_CHG_I2C_HANDSHAKE_RST | MTK_CHG_I2C_SOFT_RST));
    mtk_chg_delay(hw, 10u);
    mtk_chg_w32(hw, MTK_CHG_REG_APDMA, MTK_CHG_APDMA_I2C5_OFF + MTK_CHG_APDMA_REG_RST, 0u);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_SOFT_RESET, 0u);

    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_IO_CONFIG, MTK_CHG_I2C_IO_OPEN_DRAIN);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_CLOCK_DIV, hw->i2c_timing.clock_div);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_SCL_MIS_COMP, 0u);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_SDA_TIMING, hw->i2c_timing.sda_timing);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_TIMING, hw->i2c_timing.timing);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_HS, hw->i2c_timing.hs);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_LTIMING, hw->i2c_timing.ltiming);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_EXT_CONF,
                hw->i2c_timing.ext_conf ? hw->i2c_timing.ext_conf : UINT16_C(0x1800));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_CONTROL,
                (uint16_t)(MTK_CHG_I2C_CTRL_ACKERR_EN | MTK_CHG_I2C_CTRL_CLK_EXT_EN));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_DELAY_LEN, UINT16_C(0x0002));
}

static inline int mtk_chg_i2c5_poll(MtkChargerHw *hw, uint32_t timeout_us) {
    const uint64_t deadline = mtk_chg_now_us(hw) + (uint64_t)timeout_us;
    const uint16_t done_mask = (uint16_t)(MTK_CHG_I2C_INTR_COMP |
                                          MTK_CHG_I2C_INTR_ACKERR |
                                          MTK_CHG_I2C_INTR_HS_NACKERR |
                                          MTK_CHG_I2C_INTR_ARB_LOST);
    uint16_t stat = 0u;
    for (;;) {
        stat = mtk_chg_r16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_STAT);
        if (stat == UINT16_C(0xFFFF)) {
            hw->last_i2c_stat = stat;
            return MTK_CHG_ERR_NO_HW;
        }
        if ((stat & done_mask) != 0u) {
            break;
        }
        if (mtk_chg_now_us(hw) >= deadline) {
            hw->last_i2c_stat = stat;
            mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_MASK, 0u);
            mtk_chg_i2c5_reset(hw);
            return MTK_CHG_ERR_I2C_TMO;
        }
        mtk_chg_delay(hw, 20u);
    }
    hw->last_i2c_stat = stat;
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_MASK, 0u);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_STAT, stat);
    if ((stat & (MTK_CHG_I2C_INTR_ACKERR | MTK_CHG_I2C_INTR_HS_NACKERR)) != 0u) {
        mtk_chg_i2c5_reset(hw);
        return MTK_CHG_ERR_I2C_NACK;
    }
    if ((stat & MTK_CHG_I2C_INTR_ARB_LOST) != 0u) {
        mtk_chg_i2c5_reset(hw);
        return MTK_CHG_ERR_I2C_ARB;
    }
    return MTK_CHG_OK;
}

// Polled PIO 8-bit register write on I2C5 (2 bytes: [reg, val]).
static inline int mtk_chg_i2c5_write_reg8(MtkChargerHw *hw, uint8_t addr7,
                                          uint8_t reg, uint8_t val) {
    if (!mtk_chg_ops_valid(hw) || addr7 > 0x7Fu) {
        return MTK_CHG_ERR_INVAL;
    }
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_CONTROL,
                (uint16_t)(MTK_CHG_I2C_CTRL_ACKERR_EN | MTK_CHG_I2C_CTRL_CLK_EXT_EN));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_SLAVE_ADDR, (uint16_t)((uint16_t)addr7 << 1));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_STAT, MTK_CHG_I2C_INTR_ALL);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_FIFO_ADDR_CLR, UINT16_C(0x0001));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_MASK, MTK_CHG_I2C_INTR_ALL);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_TRANSFER_LEN, UINT16_C(2));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_TRANSAC_LEN, UINT16_C(1));

    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_DATA_PORT, (uint16_t)reg);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_DATA_PORT, (uint16_t)val);

    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_START,
                (uint16_t)(MTK_CHG_I2C_START_TRANSAC | MTK_CHG_I2C_START_RS_MUL));
    return mtk_chg_i2c5_poll(hw, 5000u);
}

// Polled PIO WRRD repeated-start 8-bit register read on I2C5 (1B write + 1B read).
static inline int mtk_chg_i2c5_read_reg8(MtkChargerHw *hw, uint8_t addr7,
                                         uint8_t reg, uint8_t *out_val) {
    if (!mtk_chg_ops_valid(hw) || !out_val || addr7 > 0x7Fu) {
        return MTK_CHG_ERR_INVAL;
    }
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_CONTROL,
                (uint16_t)(MTK_CHG_I2C_CTRL_ACKERR_EN | MTK_CHG_I2C_CTRL_CLK_EXT_EN |
                           MTK_CHG_I2C_CTRL_DIR_CHANGE | MTK_CHG_I2C_CTRL_RS));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_SLAVE_ADDR, (uint16_t)((uint16_t)addr7 << 1));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_STAT, MTK_CHG_I2C_INTR_ALL);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_FIFO_ADDR_CLR, UINT16_C(0x0001));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_INTR_MASK, MTK_CHG_I2C_INTR_ALL);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_TRANSFER_LEN, UINT16_C(1));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_TRANSFER_LEN_AUX, UINT16_C(1));
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_TRANSAC_LEN, UINT16_C(2));

    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_DATA_PORT, (uint16_t)reg);
    mtk_chg_w16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_START,
                (uint16_t)(MTK_CHG_I2C_START_TRANSAC | MTK_CHG_I2C_START_RS_MUL));
    const int rc = mtk_chg_i2c5_poll(hw, 5000u);
    if (rc != MTK_CHG_OK) {
        return rc;
    }
    *out_val = (uint8_t)(mtk_chg_r16(hw, MTK_CHG_REG_I2C5, MTK_CHG_I2C_DATA_PORT) & 0xFFu);
    return MTK_CHG_OK;
}

static inline int mtk_chg_reg_update_bits(MtkChargerHw *hw, uint8_t reg,
                                          uint8_t mask, uint8_t val) {
    uint8_t cur = 0u;
    const int rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, reg, &cur);
    if (rc != MTK_CHG_OK) {
        return rc;
    }
    // Safety guard: never accidentally set REG0B.REG_RST or REG07.BATFET_DIS during RMW.
    if (reg == UPM6922_REG_PART_INFO) {
        cur = (uint8_t)(cur & (uint8_t)(~UPM6922_R0B_REG_RST));
    } else if (reg == UPM6922_REG_CTRL3 && (mask & UPM6922_R07_BATFET_DIS) == 0u) {
        cur = (uint8_t)(cur & (uint8_t)(~UPM6922_R07_BATFET_DIS));
    }
    const uint8_t next = (uint8_t)((cur & (uint8_t)(~mask)) | (val & mask));
    return mtk_chg_i2c5_write_reg8(hw, MTK_CHG_UPM6922_ADDR7, reg, next);
}

// ============================================================================
// 11. High-Level UPM6922 / BQ25601 Operations
// ============================================================================
static inline int mtk_chg_probe(MtkChargerHw *hw) {
    if (!hw) {
        return MTK_CHG_ERR_INVAL;
    }
    const int clk_rc = mtk_chg_configure_clocks_and_pins(hw);
    if (clk_rc != MTK_CHG_OK) {
        return clk_rc;
    }
    mtk_chg_i2c5_reset(hw);

    uint8_t reg0b = 0u;
    const int rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7,
                                          UPM6922_REG_PART_INFO, &reg0b);
    if (rc != MTK_CHG_OK) {
        return rc;
    }
    uint8_t pn = 0u;
    uint8_t rev = 0u;
    if (!mtk_chg_part_info_valid(reg0b, &pn, &rev)) {
        return MTK_CHG_ERR_BAD_PART;
    }
    hw->part_number = pn;
    hw->dev_rev = rev;

    uint8_t reg01 = 0u;
    if (mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_CTRL0, &reg01) == MTK_CHG_OK) {
        hw->desired_chg_enable = (reg01 & UPM6922_R01_CHG_CONFIG) != 0u;
        hw->otg_enabled = (reg01 & UPM6922_R01_OTG_CONFIG) != 0u;
    }
    hw->chip_probed = true;
    return MTK_CHG_OK;
}

static inline int mtk_chg_kick_watchdog(MtkChargerHw *hw) {
    if (!hw || !hw->chip_probed) {
        return MTK_CHG_ERR_NO_HW;
    }
    return mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL0, UPM6922_R01_WD_RST, UPM6922_R01_WD_RST);
}

static inline int mtk_chg_set_watchdog(MtkChargerHw *hw, uint32_t sec) {
    if (!hw || !hw->chip_probed) {
        return MTK_CHG_ERR_NO_HW;
    }
    const uint8_t bits = mtk_chg_encode_watchdog(sec);
    const int rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL1,
                                           UPM6922_R05_WATCHDOG_MASK, bits);
    if (rc == MTK_CHG_OK && sec > 0u) {
        (void)mtk_chg_kick_watchdog(hw);
    }
    return rc;
}

static inline int mtk_chg_set_input_limit_ma(MtkChargerHw *hw, uint32_t ma) {
    if (!hw || !hw->chip_probed) {
        return MTK_CHG_ERR_NO_HW;
    }
    if (hw->iindpm_cap_ma > 0u && ma > hw->iindpm_cap_ma) {
        ma = hw->iindpm_cap_ma;
    }
    const uint8_t code = mtk_chg_encode_iindpm(ma);
    return mtk_chg_reg_update_bits(hw, UPM6922_REG_IINDPM, UPM6922_R00_IINDPM_MASK, code);
}

static inline int mtk_chg_set_charge_current_ma(MtkChargerHw *hw, uint32_t ma) {
    if (!hw || !hw->chip_probed) {
        return MTK_CHG_ERR_NO_HW;
    }
    if (hw->ichg_cap_ma > 0u && ma > hw->ichg_cap_ma) {
        ma = hw->ichg_cap_ma;
    }
    const uint8_t code = mtk_chg_encode_ichg(ma);
    return mtk_chg_reg_update_bits(hw, UPM6922_REG_ICHG, UPM6922_R02_ICHG_MASK, code);
}

static inline int mtk_chg_set_vreg_mv(MtkChargerHw *hw, uint32_t mv) {
    if (!hw || !hw->chip_probed) {
        return MTK_CHG_ERR_NO_HW;
    }
    if (hw->vreg_cap_mv > 0u && mv > hw->vreg_cap_mv) {
        mv = hw->vreg_cap_mv;
    }
    const uint8_t bits = mtk_chg_encode_vreg(mv);
    return mtk_chg_reg_update_bits(hw, UPM6922_REG_VREG, UPM6922_R04_VREG_MASK, bits);
}

static inline int mtk_chg_set_vindpm_mv(MtkChargerHw *hw, uint32_t mv) {
    if (!hw || !hw->chip_probed) {
        return MTK_CHG_ERR_NO_HW;
    }
    const uint8_t code = mtk_chg_encode_vindpm(mv);
    return mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL2, UPM6922_R06_VINDPM_MASK, code);
}

static inline int mtk_chg_set_charge_enable(MtkChargerHw *hw, bool enable) {
    if (!hw || !hw->chip_probed) {
        return MTK_CHG_ERR_NO_HW;
    }
    hw->desired_chg_enable = enable;
    mtk_chg_set_ce_gpio(hw, enable);
    // While OTG 5V boost is active, keep CHG_CONFIG paused and defer until OTG turns off.
    if (hw->otg_enabled) {
        return MTK_CHG_OK;
    }
    return mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL0, UPM6922_R01_CHG_CONFIG,
                                   enable ? UPM6922_R01_CHG_CONFIG : 0u);
}

// Atomic OTG 5V/1.2A boost control matching cpday11-7.4 commit 36bb5b2ce:
//   Enable:  clear EN_HIZ, set BOOSTV=5.00V & BOOST_LIM=1.2A, atomically set
//            OTG_CONFIG=1 & CHG_CONFIG=0.
//   Disable: atomically clear OTG_CONFIG=0 and restore desired_chg_enable.
static inline int mtk_chg_set_otg_vbus(MtkChargerHw *hw, bool enable) {
    if (!hw || !hw->chip_probed) {
        return MTK_CHG_ERR_NO_HW;
    }
    if (enable) {
        int rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_IINDPM, UPM6922_R00_EN_HIZ, 0u);
        if (rc != MTK_CHG_OK) {
            return rc;
        }
        rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL2,
                                     UPM6922_R06_BOOSTV_MASK, UPM6922_R06_BOOSTV_5000MV);
        if (rc != MTK_CHG_OK) {
            return rc;
        }
        rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_ICHG,
                                     UPM6922_R02_BOOST_LIM_1200, UPM6922_R02_BOOST_LIM_1200);
        if (rc != MTK_CHG_OK) {
            return rc;
        }
        rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL0,
                                     (uint8_t)(UPM6922_R01_OTG_CONFIG | UPM6922_R01_CHG_CONFIG),
                                     UPM6922_R01_OTG_CONFIG);
        if (rc == MTK_CHG_OK) {
            hw->otg_enabled = true;
        }
        return rc;
    }

    uint8_t mask = UPM6922_R01_OTG_CONFIG;
    uint8_t val = 0u;
    if (hw->otg_enabled) {
        mask = (uint8_t)(mask | UPM6922_R01_CHG_CONFIG);
        if (hw->desired_chg_enable) {
            val = (uint8_t)(val | UPM6922_R01_CHG_CONFIG);
        }
    }
    const int rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL0, mask, val);
    if (rc == MTK_CHG_OK) {
        hw->otg_enabled = false;
    }
    return rc;
}

static inline int mtk_chg_apply_config(MtkChargerHw *hw, const MtkChargerConfig *cfg) {
    if (!hw || !hw->chip_probed || !cfg) {
        return MTK_CHG_ERR_INVAL;
    }
    int rc;

    // Clear EN_HIZ and apply safe IINDPM limit.
    uint32_t iindpm_ma = cfg->iindpm_ma;
    if (hw->iindpm_cap_ma > 0u && iindpm_ma > hw->iindpm_cap_ma) {
        iindpm_ma = hw->iindpm_cap_ma;
    }
    rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_IINDPM,
                                 (uint8_t)(UPM6922_R00_EN_HIZ | UPM6922_R00_IINDPM_MASK),
                                 mtk_chg_encode_iindpm(iindpm_ma));
    if (rc != MTK_CHG_OK) return rc;

    // Fast-charge current + 1.2A boost limit default.
    rc = mtk_chg_set_charge_current_ma(hw, cfg->ichg_ma);
    if (rc != MTK_CHG_OK) return rc;

    // Precharge + termination currents in REG03.
    const uint8_t pre_code = mtk_chg_encode_ipre_term(cfg->iprechg_ma);
    const uint8_t term_code = mtk_chg_encode_ipre_term(cfg->iterm_ma);
    rc = mtk_chg_i2c5_write_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_PRECHG_TERM,
                                 (uint8_t)((pre_code << UPM6922_R03_IPRECHG_SHIFT) | term_code));
    if (rc != MTK_CHG_OK) return rc;

    // Battery regulation voltage (4400 mV on CPDAY11).
    rc = mtk_chg_set_vreg_mv(hw, cfg->vreg_mv);
    if (rc != MTK_CHG_OK) return rc;

    // Input voltage DPM + 5.00 V OTG boost target (boost stays OFF unless requested).
    rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL2,
                                 (uint8_t)(UPM6922_R06_BOOSTV_MASK | UPM6922_R06_VINDPM_MASK),
                                 (uint8_t)(UPM6922_R06_BOOSTV_5000MV |
                                           mtk_chg_encode_vindpm(cfg->vindpm_mv)));
    if (rc != MTK_CHG_OK) return rc;

    // Termination, safety timer, and watchdog interval in REG05.
    const uint8_t r05_mask = (uint8_t)(UPM6922_R05_EN_TERM | UPM6922_R05_WATCHDOG_MASK |
                                       UPM6922_R05_EN_TIMER);
    const uint8_t r05_val = (uint8_t)((cfg->enable_termination ? UPM6922_R05_EN_TERM : 0u) |
                                      mtk_chg_encode_watchdog(cfg->watchdog_sec) |
                                      (cfg->enable_safety_timer ? UPM6922_R05_EN_TIMER : 0u));
    rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL1, r05_mask, r05_val);
    if (rc != MTK_CHG_OK) return rc;

    // Ensure OTG boost is OFF on startup unless explicitly requested later, and apply CE/CHG_CONFIG.
    hw->desired_chg_enable = cfg->enable_charging;
    mtk_chg_set_ce_gpio(hw, cfg->enable_charging);
    rc = mtk_chg_reg_update_bits(hw, UPM6922_REG_CTRL0,
                                 (uint8_t)(UPM6922_R01_WD_RST | UPM6922_R01_OTG_CONFIG |
                                           UPM6922_R01_CHG_CONFIG),
                                 (uint8_t)((cfg->watchdog_sec > 0u ? UPM6922_R01_WD_RST : 0u) |
                                           (cfg->enable_charging ? UPM6922_R01_CHG_CONFIG : 0u)));
    if (rc == MTK_CHG_OK) {
        hw->otg_enabled = false;
    }
    return rc;
}

static inline int mtk_chg_read_status(MtkChargerHw *hw, MtkChargerStatus *out) {
    if (!hw || !hw->chip_probed || !out) {
        return MTK_CHG_ERR_INVAL;
    }
    uint8_t r00 = 0u, r01 = 0u, r02 = 0u, r03 = 0u, r04 = 0u, r06 = 0u;
    uint8_t r08 = 0u, r09 = 0u, r0a = 0u, r0b = 0u;
    int rc;

    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_IINDPM, &r00)) != 0) return rc;
    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_CTRL0, &r01)) != 0) return rc;
    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_ICHG, &r02)) != 0) return rc;
    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_PRECHG_TERM, &r03)) != 0) return rc;
    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_VREG, &r04)) != 0) return rc;
    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_CTRL2, &r06)) != 0) return rc;
    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_STAT0, &r08)) != 0) return rc;
    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_STAT1, &r09)) != 0) return rc;
    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_STAT2, &r0a)) != 0) return rc;
    if ((rc = mtk_chg_i2c5_read_reg8(hw, MTK_CHG_UPM6922_ADDR7, UPM6922_REG_PART_INFO, &r0b)) != 0) return rc;

    out->reg08 = r08;
    out->reg09 = r09;
    out->reg0a = r0a;
    out->reg0b = r0b;
    out->part_number = (uint8_t)((r0b & UPM6922_R0B_PN_MASK) >> UPM6922_R0B_PN_SHIFT);
    out->dev_rev = (uint8_t)(r0b & UPM6922_R0B_DEV_REV_MASK);
    out->vbus_stat = (uint8_t)((r08 & UPM6922_R08_VBUS_STAT_MASK) >> UPM6922_R08_VBUS_STAT_SHIFT);
    out->chrg_stat = (uint8_t)((r08 & UPM6922_R08_CHRG_STAT_MASK) >> UPM6922_R08_CHRG_STAT_SHIFT);
    out->chrg_fault = (uint8_t)((r09 & UPM6922_R09_CHRG_FAULT_MASK) >> UPM6922_R09_CHRG_FAULT_SHIFT);
    out->ntc_fault = (uint8_t)(r09 & UPM6922_R09_NTC_FAULT_MASK);
    out->health = mtk_chg_decode_health(r09);

    out->power_good = ((r08 & UPM6922_R08_PG_STAT) != 0u) ? 1u : 0u;
    // Match cpday11-7.4 commit 36bb5b2ce: sourcing 5V OTG boost is NOT external input online.
    out->online = (out->power_good != 0u && out->vbus_stat != UPM6922_VBUS_USB_OTG) ? 1u : 0u;
    out->vbus_good = ((r0a & UPM6922_R0A_VBUS_GD) != 0u) ? 1u : 0u;
    out->charging_enabled = ((r01 & UPM6922_R01_CHG_CONFIG) != 0u) ? 1u : 0u;
    out->otg_enabled = ((r01 & UPM6922_R01_OTG_CONFIG) != 0u) ? 1u : 0u;
    out->hiz_enabled = ((r00 & UPM6922_R00_EN_HIZ) != 0u) ? 1u : 0u;
    out->therm_stat = ((r08 & UPM6922_R08_THERM_STAT) != 0u) ? 1u : 0u;
    out->vsys_stat = ((r08 & UPM6922_R08_VSYS_STAT) != 0u) ? 1u : 0u;
    out->vindpm_stat = ((r0a & UPM6922_R0A_VINDPM_STAT) != 0u) ? 1u : 0u;
    out->iindpm_stat = ((r0a & UPM6922_R0A_IINDPM_STAT) != 0u) ? 1u : 0u;
    out->acov_stat = ((r0a & UPM6922_R0A_ACOV_STAT) != 0u) ? 1u : 0u;
    out->wdt_fault = ((r09 & UPM6922_R09_WDT_FAULT) != 0u) ? 1u : 0u;
    out->boost_fault = ((r09 & UPM6922_R09_BOOST_FAULT) != 0u) ? 1u : 0u;
    out->bat_fault = ((r09 & UPM6922_R09_BAT_FAULT) != 0u) ? 1u : 0u;
    out->irq_asserted = mtk_chg_is_irq_asserted(hw) ? 1u : 0u;

    out->iindpm_ma = mtk_chg_decode_iindpm(r00);
    out->ichg_ma = mtk_chg_decode_ichg(r02);
    out->iprechg_ma = mtk_chg_decode_iprechg(r03);
    out->iterm_ma = mtk_chg_decode_iterm(r03);
    out->vreg_mv = mtk_chg_decode_vreg(r04);
    out->vindpm_mv = mtk_chg_decode_vindpm(r06);

    hw->otg_enabled = (out->otg_enabled != 0u);
    return MTK_CHG_OK;
}

#ifdef __cplusplus
}
#endif
