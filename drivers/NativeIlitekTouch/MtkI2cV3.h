// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// MediaTek MT6789 I2C0 (mt_i2c_regs_v3 @ 0x11e00000) + 36-bit APDMA
// (0x10217080) + clock gates (imp_iic_wrap_w @ 0x11e02000, infracfg_ao @
// 0x10001000) + read-only GPIO9 INT input check (pio @ 0x10005000).
//
// Register map verified directly against nura/mtk_g99-mainline:
//   - drivers/i2c/busses/i2c-mt65xx.c (mt6789_compat, mt_i2c_regs_v3)
//   - drivers/clk/mediatek/clk-mt6789-imp_iic_wrap.c (CG_CLR = 0xE04, bit 0)
//   - drivers/clk/mediatek/clk-mt6789-infra_ao.c (IFRAO0=0x84 b11, IFRAO5=0xD4 b31)
//   - drivers/pinctrl/mediatek/pinctrl-mt6789.c (DIN0 = 0x0200, GPIO9 = bit 9)
//   - arch/arm64/boot/dts/mediatek/mt6789-coolpad-cpday11.dts
//
// SAFETY: Never writes GPIO152 (touch/panel reset) or modifies pinmux so the
// active LK/UEFI DSI panel and IL79505A TDDI v3 firmware stay undisturbed.
#pragma once

#include <stdint.h>

namespace mtk_i2c_v3 {

// Physical MMIO windows on Coolpad CPDAY11 (MT6789).
static constexpr uint64_t kI2c0PhysBase       = 0x11E00000ULL;
static constexpr uint64_t kI2c0PhysSize       = 0x1000ULL;
static constexpr uint64_t kApdmaPagePhysBase  = 0x10217000ULL;
static constexpr uint64_t kApdmaPagePhysSize  = 0x1000ULL;
static constexpr uint32_t kApdmaI2c0Offset    = 0x0080u;       // 0x10217080
static constexpr uint64_t kImpIicWrapWPhys    = 0x11E02000ULL;
static constexpr uint64_t kImpIicWrapWSize    = 0x1000ULL;
static constexpr uint64_t kTopckgenPhys       = 0x10000000ULL;
static constexpr uint64_t kTopckgenSize       = 0x1000ULL;
static constexpr uint64_t kInfraAoPhys        = 0x10001000ULL;
static constexpr uint64_t kInfraAoSize        = 0x1000ULL;
static constexpr uint64_t kPioPhysBase        = 0x10005000ULL;
static constexpr uint64_t kPioPhysSize        = 0x1000ULL;

// topckgen@10000000 CLK_TOP_I2C_SEL (CLK_CFG_10 @ 0xB0, CLR @ 0xB8 b15, UPDATE1 @ 0x08 b10).
// Parents (clk-mt6789-topckgen.c): 0=26.0 MHz, 1=68.25 MHz, 2=124.8 MHz.
static constexpr uint32_t kTopClkCfgUpdate1   = 0x0008u;
static constexpr uint32_t kTopClkCfg10        = 0x00B0u;
static constexpr uint32_t kTopClkCfg10Clr     = 0x00B8u;
static constexpr uint32_t kTopClkCfg10I2cPd   = 1u << 15;
static constexpr uint32_t kTopClkCfg10SelShft = 8u;
static constexpr uint32_t kTopClkCfg10SelMask = 0x3u;
static constexpr uint32_t kTopClkUpd1I2cBit   = 1u << 10;

// imp_iic_wrap_w@11e02000 active-low clock gates (write 1 to CLR ungates clock).
static constexpr uint32_t kImpIicCgSta        = 0x0E00u;
static constexpr uint32_t kImpIicCgClr        = 0x0E04u;
static constexpr uint32_t kImpIicCgSet        = 0x0E08u;
static constexpr uint32_t kImpIicWBitI2c0     = 1u << 0;

// infracfg_ao@10001000 active-low clock gates for I2C pseudo & APDMA (incl. parent pseudo clock).
static constexpr uint32_t kInfra0CgClr        = 0x0084u;
static constexpr uint32_t kInfra0BitI2cPseudo = 1u << 11;
static constexpr uint32_t kInfra0BitApDmaPsdo = 1u << 12;
static constexpr uint32_t kInfra5CgClr        = 0x00D4u;
static constexpr uint32_t kInfra5BitApDma     = 1u << 31;

// pio@10005000 read-only input data register for GPIO 0..31 (GPIO9 = bit 9).
static constexpr uint32_t kPioDin0            = 0x0200u;
static constexpr uint32_t kGpioTouchIntBit    = 1u << 9;

// MT6789 mt_i2c_regs_v3 offsets (16-bit registers inside 0x11E00000).
static constexpr uint32_t kRegDataPort        = 0x0000u;
static constexpr uint32_t kRegIntrMask        = 0x0008u;
static constexpr uint32_t kRegIntrStat        = 0x000Cu;
static constexpr uint32_t kRegControl         = 0x0010u;
static constexpr uint32_t kRegTransferLen     = 0x0014u;
static constexpr uint32_t kRegTransacLen      = 0x0018u;
static constexpr uint32_t kRegDelayLen        = 0x001Cu;
static constexpr uint32_t kRegTiming          = 0x0020u;
static constexpr uint32_t kRegStart           = 0x0024u;
static constexpr uint32_t kRegExtConf         = 0x0028u;
static constexpr uint32_t kRegLtiming         = 0x002Cu;
static constexpr uint32_t kRegHs              = 0x0030u;
static constexpr uint32_t kRegIoConfig        = 0x0034u;
static constexpr uint32_t kRegFifoAddrClr     = 0x0038u;
static constexpr uint32_t kRegSdaTiming       = 0x003Cu;
static constexpr uint32_t kRegTransferLenAux  = 0x0044u;
static constexpr uint32_t kRegClockDiv        = 0x0048u;
static constexpr uint32_t kRegSoftReset       = 0x0050u;
static constexpr uint32_t kRegMultiDma        = 0x008Cu;
static constexpr uint32_t kRegSclMisCompPoint = 0x0090u;
static constexpr uint32_t kRegSlaveAddr       = 0x0094u;
static constexpr uint32_t kRegDebugStat       = 0x00E4u;
static constexpr uint32_t kRegDebugCtrl       = 0x00E8u;
static constexpr uint32_t kRegFifoStat        = 0x00F4u;

// I2C bit definitions (i2c-mt65xx.c).
static constexpr uint16_t kIntrTransacComp    = 1u << 0;
static constexpr uint16_t kIntrAckErr         = 1u << 1;
static constexpr uint16_t kIntrHsNackErr      = 1u << 2;
static constexpr uint16_t kIntrArbLost        = 1u << 3;
static constexpr uint16_t kIntrRsTransfer     = 1u << 4;
static constexpr uint16_t kIntrAll            = kIntrTransacComp | kIntrAckErr |
                                                kIntrHsNackErr | kIntrArbLost |
                                                kIntrRsTransfer;

static constexpr uint16_t kCtrlRs             = 1u << 1;
static constexpr uint16_t kCtrlDmaEn          = 1u << 2;
static constexpr uint16_t kCtrlClkExtEn       = 1u << 3;
static constexpr uint16_t kCtrlDirChange      = 1u << 4;
static constexpr uint16_t kCtrlAckErrDetEn    = 1u << 5;
static constexpr uint16_t kCtrlDmaAckEn       = 1u << 8;
static constexpr uint16_t kCtrlAsyncMode      = 1u << 9;

static constexpr uint16_t kSoftRst            = 0x0001u;
static constexpr uint16_t kHandshakeRst       = 0x0020u;
static constexpr uint16_t kIoConfigOpenDrain  = 0x0003u;
static constexpr uint16_t kFifoAddrClr        = 0x0001u;
static constexpr uint16_t kDelayLenDefault    = 0x0002u;
static constexpr uint16_t kFsStartCon         = 0x1800u;
static constexpr uint16_t kStartTransac       = 0x0001u;
static constexpr uint16_t kRsMulTrig          = 1u << 14;  // mt6789_compat.auto_restart = 1
static constexpr uint16_t kDebugReliability   = 0x0010u;
static constexpr uint16_t kDebugDmaAckEn      = 0x0008u;

// Exact Linux mtk_i2c_set_speed() 400 kHz Fast-Mode timing tuples for MT6789
// (clock_div=0, timing_adjust=1, ltiming_adjust=1) indexed by CLK_CFG_10[9:8]:
//   sel=0 (26.0 MHz):  htiming=0x001B, ltiming=0x0025, ext=0x1301, sda=0x100A (393.9 kHz)
//   sel=1 (68.25 MHz): htiming=0x040C, ltiming=0x0114, ext=0x3201, sda=0x1005 (396.8 kHz)
//   sel=2 (124.8 MHz): htiming=0x0419, ltiming=0x0123, ext=0x5801, sda=0x100A (400.0 kHz)
// Defaults to the 124.8 MHz (largest divisor, safest) tuple if sel is reserved/unmapped.
struct TimingTuple {
    uint16_t timing;
    uint16_t ltiming;
    uint16_t extConf;
    uint16_t sdaTiming;
    uint16_t clockDiv;
    uint16_t hs;
};

static inline TimingTuple fallbackTimingForI2cSel(uint32_t sel) {
    switch (sel & kTopClkCfg10SelMask) {
        case 0u:
            return {0x001Bu, 0x0025u, 0x1301u, 0x100Au, 0u, 0u};
        case 1u:
            return {0x040Cu, 0x0114u, 0x3201u, 0x1005u, 0u, 0u};
        case 2u:
        default:
            return {0x0419u, 0x0123u, 0x5801u, 0x100Au, 0u, 0u};
    }
}

// APDMA channel offsets (relative to 0x10217080, 32-bit registers).
static constexpr uint32_t kDmaIntFlag         = 0x0000u;
static constexpr uint32_t kDmaIntEn           = 0x0004u;
static constexpr uint32_t kDmaEn              = 0x0008u;
static constexpr uint32_t kDmaRst             = 0x000Cu;
static constexpr uint32_t kDmaCon             = 0x0018u;
static constexpr uint32_t kDmaTxMemAddr       = 0x001Cu;
static constexpr uint32_t kDmaRxMemAddr       = 0x0020u;
static constexpr uint32_t kDmaTxLen           = 0x0024u;
static constexpr uint32_t kDmaRxLen           = 0x0028u;
static constexpr uint32_t kDmaTx4gMode        = 0x0054u;
static constexpr uint32_t kDmaRx4gMode        = 0x0058u;

static constexpr uint32_t kDmaConTx           = 0x0000u;
static constexpr uint32_t kDmaConRx           = 0x0001u;
static constexpr uint32_t kDmaAsyncMode       = 0x0004u;
static constexpr uint32_t kDmaSkipConfig      = 0x0010u;
static constexpr uint32_t kDmaDirChange       = 0x0200u;
static constexpr uint32_t kDmaStartEn         = 0x0001u;
static constexpr uint32_t kDmaWarmRst         = 0x0001u;
static constexpr uint32_t kDmaHardRst         = 0x0002u;
static constexpr uint32_t kDmaHandshakeRst    = 0x0004u;

static constexpr uint64_t kMaxDmaPhysAddr     = (1ULL << 36) - 1ULL;
static constexpr uint32_t kMaxTransferBytes   = 256u;

static inline uint16_t read16(volatile uint8_t *base, uint32_t off) {
    uint16_t v = *reinterpret_cast<volatile uint16_t *>(base + off);
#if defined(__aarch64__)
    __asm__ volatile("dsb ld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static inline void write16(volatile uint8_t *base, uint32_t off, uint16_t v) {
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    *reinterpret_cast<volatile uint16_t *>(base + off) = v;
}

static inline uint32_t read32(volatile uint8_t *base, uint32_t off) {
    uint32_t v = *reinterpret_cast<volatile uint32_t *>(base + off);
#if defined(__aarch64__)
    __asm__ volatile("dsb ld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static inline void write32(volatile uint8_t *base, uint32_t off, uint32_t v) {
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    *reinterpret_cast<volatile uint32_t *>(base + off) = v;
}

struct Controller {
    volatile uint8_t *i2c = nullptr;
    volatile uint8_t *dma = nullptr;
    volatile uint8_t *impWrap = nullptr;
    volatile uint8_t *topckgen = nullptr;
    volatile uint8_t *infraAo = nullptr;
    volatile uint8_t *pio = nullptr;

    uint16_t savedTiming = 0u;
    uint16_t savedLtiming = 0u;
    uint16_t savedExtConf = 0u;
    uint16_t savedClockDiv = 0u;
    uint16_t savedSdaTiming = 0u;
    uint16_t savedHs = 0u;

    void (*delayUs)(uint32_t us) = nullptr;
    uint64_t (*nowUs)() = nullptr;

    void ungateClocks() {
        if (topckgen) {
            write32(topckgen, kTopClkCfg10Clr, kTopClkCfg10I2cPd);
            write32(topckgen, kTopClkCfgUpdate1, kTopClkUpd1I2cBit);
        }
        if (infraAo) {
            write32(infraAo, kInfra0CgClr, kInfra0BitI2cPseudo | kInfra0BitApDmaPsdo);
            write32(infraAo, kInfra5CgClr, kInfra5BitApDma);
        }
        if (impWrap) {
            write32(impWrap, kImpIicCgClr, kImpIicWBitI2c0);
        }
        if (delayUs) delayUs(50u);
    }

    // Read-only active-low GPIO9 touch interrupt check (true when INT is asserted low).
    bool isTouchIntLow() const {
        if (!pio) {
            return true;
        }
        return (read32(pio, kPioDin0) & kGpioTouchIntBit) == 0u;
    }

    // Snapshot any existing timing set by LK/UEFI before resetting the controller.
    // When LK left TIMING==0, derive the exact 400 kHz tuple from CLK_CFG_10[9:8].
    void captureTiming() {
        if (!i2c) return;
        savedTiming = read16(i2c, kRegTiming);
        savedLtiming = read16(i2c, kRegLtiming);
        savedExtConf = read16(i2c, kRegExtConf);
        savedClockDiv = read16(i2c, kRegClockDiv);
        savedSdaTiming = read16(i2c, kRegSdaTiming);
        savedHs = read16(i2c, kRegHs);
        if (savedTiming == 0u) {
            const uint32_t sel = topckgen
                ? ((read32(topckgen, kTopClkCfg10) >> kTopClkCfg10SelShft) & kTopClkCfg10SelMask)
                : 2u;
            const TimingTuple fb = fallbackTimingForI2cSel(sel);
            savedTiming = fb.timing;
            savedLtiming = fb.ltiming;
            savedExtConf = fb.extConf;
            savedClockDiv = fb.clockDiv;
            savedSdaTiming = fb.sdaTiming;
            savedHs = fb.hs;
        }
    }

    void resetHw() {
        if (!i2c || !dma) return;
        write16(i2c, kRegStart, 0u);
        const uint16_t pending = read16(i2c, kRegIntrStat);
        write16(i2c, kRegIntrStat, pending);

        // MT6789 apdma_sync handshake reset (matches mtk_i2c_init_hw).
        write32(dma, kDmaRst, kDmaWarmRst);
        if (delayUs) delayUs(10u);
        write32(dma, kDmaRst, 0u);
        if (delayUs) delayUs(10u);
        write32(dma, kDmaRst, kDmaHandshakeRst | kDmaHardRst);
        write16(i2c, kRegSoftReset, kHandshakeRst | kSoftRst);
        if (delayUs) delayUs(10u);
        write32(dma, kDmaRst, 0u);
        write16(i2c, kRegSoftReset, 0u);

        write16(i2c, kRegIoConfig, kIoConfigOpenDrain);
        write16(i2c, kRegClockDiv, savedClockDiv);
        write16(i2c, kRegSclMisCompPoint, 0u);
        write16(i2c, kRegSdaTiming, savedSdaTiming);
        write16(i2c, kRegTiming, savedTiming);
        write16(i2c, kRegHs, savedHs);
        write16(i2c, kRegLtiming, savedLtiming);
        write16(i2c, kRegExtConf, savedExtConf ? savedExtConf : kFsStartCon);
        write16(i2c, kRegControl,
                kCtrlAckErrDetEn | kCtrlClkExtEn | kCtrlDmaEn |
                kCtrlDmaAckEn | kCtrlAsyncMode);
        write16(i2c, kRegDelayLen, kDelayLenDefault);
        write16(i2c, kRegDebugCtrl, kDebugReliability | kDebugDmaAckEn);
    }

    // Polled single-message DMA read or write.
    // Caller must flush/invalidate cache on dmaPhys before/after this call.
    // Returns 0 on success, negative error code on NACK / arbitration / timeout.
    int transferDma(uint8_t addr7, bool isRead, uint64_t dmaPhys,
                    uint16_t len, uint32_t timeoutUs) {
        if (!i2c || !dma || !nowUs || len == 0u || len > kMaxTransferBytes) {
            return -22;
        }
        if (dmaPhys == 0u || dmaPhys + len - 1ULL > kMaxDmaPhysAddr) {
            return -22;
        }

        uint16_t ctrl = read16(i2c, kRegControl) & ~(kCtrlDirChange | kCtrlRs);
        write16(i2c, kRegControl, ctrl);

        const uint16_t addr8 = (uint16_t)(((uint16_t)addr7 << 1) | (isRead ? 1u : 0u));
        write16(i2c, kRegSlaveAddr, addr8);
        write16(i2c, kRegIntrMask, 0u);
        write16(i2c, kRegIntrStat, kIntrAll);
        write16(i2c, kRegFifoAddrClr, kFifoAddrClr);
        write16(i2c, kRegTransferLen, len);
        write16(i2c, kRegTransacLen, 1u);

        const uint32_t dmaSync = kDmaSkipConfig | kDmaAsyncMode;
        write32(dma, kDmaIntEn, 0u);
        write32(dma, kDmaIntFlag, 0u);
        if (isRead) {
            write32(dma, kDmaCon, kDmaConRx | dmaSync);
            write32(dma, kDmaRx4gMode, (uint32_t)(dmaPhys >> 32));
            write32(dma, kDmaRxMemAddr, (uint32_t)(dmaPhys & 0xFFFFFFFFULL));
            write32(dma, kDmaRxLen, len);
        } else {
            write32(dma, kDmaCon, kDmaConTx | dmaSync);
            write32(dma, kDmaTx4gMode, (uint32_t)(dmaPhys >> 32));
            write32(dma, kDmaTxMemAddr, (uint32_t)(dmaPhys & 0xFFFFFFFFULL));
            write32(dma, kDmaTxLen, len);
        }

        write32(dma, kDmaEn, kDmaStartEn);
        write16(i2c, kRegStart, static_cast<uint16_t>(kStartTransac | kRsMulTrig));

        const uint64_t deadline = nowUs() + timeoutUs;
        uint16_t stat = 0u;
        while (true) {
            stat = read16(i2c, kRegIntrStat);
            if (stat & (kIntrTransacComp | kIntrAckErr | kIntrHsNackErr | kIntrArbLost)) {
                break;
            }
            if (nowUs() >= deadline) {
                resetHw();
                return -110;  // ETIMEDOUT
            }
            if (delayUs) delayUs(20u);
        }
        write16(i2c, kRegIntrStat, stat);
        write32(dma, kDmaIntFlag, 0u);

        if (stat & (kIntrAckErr | kIntrHsNackErr)) {
            resetHw();
            return -6;  // ENXIO (NACK)
        }
        if (stat & kIntrArbLost) {
            resetHw();
            return -5;  // EIO (arbitration lost)
        }
        return 0;
    }
};

}  // namespace mtk_i2c_v3
