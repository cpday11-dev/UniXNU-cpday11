// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// MediaTek MT6789 I2C0 (mt_i2c_regs_v3 @ 0x11e00000) + 36-bit APDMA
// (0x10217080) + clock gates (topckgen @ 0x10000000, infracfg_ao @ 0x10001000,
// imp_iic_wrap_w @ 0x11e02000) + pinmux/IOCFG (pio @ 0x10005000, iocfg_lm @
// 0x11e20000, iocfg_bl @ 0x11e60000, iocfg_rt @ 0x11ea0000) + EINT9 hardware
// falling-edge latch (eint @ 0x1000b000) + CPDAY11 physical buttons (GPIO43
// Action Key, keypad @ 0x10010000 VolUp, MT6358 PMIC via pwrap @ 0x10026000
// SWINF2 for Power & VolDown).
//
// All register offsets and bit positions verified directly against
// nura/mtk_g99-mainline (i2c-mt65xx.c, pinctrl-mt6789.c, pinctrl-mtk-mt6789.h,
// mtk-eint.c, clk-mt6789-*.c, mt6789-coolpad-cpday11.dts) and Mu-Silicium
// (KeypadDeviceLib.c, PmicWrapperImplLib.c).
//
// SAFETY: Never pulses GPIO152 (touch reset) low and never touches GPIO85
// (DSI panel RESX) so the live LK/UEFI DSI panel and IL79505A TDDI v3 firmware
// stay completely undisturbed.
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
static constexpr uint64_t kEintPhysBase       = 0x1000B000ULL;
static constexpr uint64_t kEintPhysSize       = 0x1000ULL;
static constexpr uint64_t kApmixedPhysBase    = 0x1000C000ULL;
static constexpr uint64_t kApmixedPhysSize    = 0x1000ULL;
static constexpr uint64_t kKeypadPhysBase     = 0x10010000ULL;
static constexpr uint64_t kKeypadPhysSize     = 0x1000ULL;
static constexpr uint64_t kPwrapPhysBase      = 0x10026000ULL;
static constexpr uint64_t kPwrapPhysSize      = 0x1000ULL;
static constexpr uint64_t kIocfgLmPhysBase    = 0x11E20000ULL;
static constexpr uint64_t kIocfgLmPhysSize    = 0x1000ULL;
static constexpr uint64_t kIocfgBlPhysBase    = 0x11E60000ULL;
static constexpr uint64_t kIocfgBlPhysSize    = 0x1000ULL;
static constexpr uint64_t kIocfgRtPhysBase    = 0x11EA0000ULL;
static constexpr uint64_t kIocfgRtPhysSize    = 0x1000ULL;

// apmixedsys@1000C000 PLL status registers (clk-mt6789-apmixed.c:59-63).
static constexpr uint32_t kApmixedUnivPllCon0 = 0x0308u;
static constexpr uint32_t kApmixedMainPllCon0 = 0x0340u;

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

// infracfg_ao@10001000 active-low clock gates for I2C pseudo & APDMA.
static constexpr uint32_t kInfra0CgClr        = 0x0084u;
static constexpr uint32_t kInfra0CgSta        = 0x0090u;
static constexpr uint32_t kInfra0BitI2cPseudo = 1u << 11;
static constexpr uint32_t kInfra0BitApDmaPsdo = 1u << 12;
static constexpr uint32_t kInfra5CgClr        = 0x00D4u;
static constexpr uint32_t kInfra5CgSta        = 0x00D8u;
static constexpr uint32_t kInfra5BitApDma     = 1u << 31;

// pio@10005000 registers (SET = +0x4, CLR = +0x8).
static constexpr uint32_t kPioDir0            = 0x0000u;  // GPIO 0..31
static constexpr uint32_t kPioDir0Clr         = 0x0008u;
static constexpr uint32_t kPioDir1            = 0x0010u;  // GPIO 32..63 (GPIO43 = b11)
static constexpr uint32_t kPioDir1Clr         = 0x0018u;
static constexpr uint32_t kPioDir4            = 0x0040u;  // GPIO 128..159 (GPIO152 = b24)
static constexpr uint32_t kPioDir4Set         = 0x0044u;
static constexpr uint32_t kPioDout4           = 0x0140u;
static constexpr uint32_t kPioDout4Set        = 0x0144u;
static constexpr uint32_t kPioDout4Clr        = 0x0148u;
static constexpr uint32_t kPioDin0            = 0x0200u;  // GPIO9 = b9
static constexpr uint32_t kPioDin1            = 0x0210u;  // GPIO43 = b11
static constexpr uint32_t kPioDin4            = 0x0240u;  // GPIO130 = b2, GPIO131 = b3, GPIO152 = b24
static constexpr uint32_t kPioMode1           = 0x0310u;  // GPIO9 = [7:4]
static constexpr uint32_t kPioMode1Clr        = 0x0318u;
static constexpr uint32_t kPioMode5           = 0x0350u;  // GPIO43 = [15:12]
static constexpr uint32_t kPioMode5Clr        = 0x0358u;
static constexpr uint32_t kPioMode16          = 0x0400u;  // GPIO130 = [11:8], GPIO131 = [15:12]
static constexpr uint32_t kPioMode16Set       = 0x0404u;
static constexpr uint32_t kPioMode16Clr       = 0x0408u;
static constexpr uint32_t kPioMode19          = 0x0430u;  // GPIO152 = [3:0]
static constexpr uint32_t kPioMode19Clr       = 0x0438u;

static constexpr uint32_t kGpioTouchIntBit    = 1u << 9;   // GPIO9
static constexpr uint32_t kGpioActionKeyBit   = 1u << 11;  // GPIO43 (in bank 1)
static constexpr uint32_t kGpioScl0Bit        = 1u << 2;   // GPIO130 (in bank 4)
static constexpr uint32_t kGpioSda0Bit        = 1u << 3;   // GPIO131 (in bank 4)
static constexpr uint32_t kGpioTouchRstBit    = 1u << 24;  // GPIO152 (in bank 4)

// iocfg_lm@11e20000 (GPIO130 SCL0, GPIO131 SDA0).
static constexpr uint32_t kIocfgLmDrv         = 0x0040u;  // [11:9] (130), [26:24] (131)
static constexpr uint32_t kIocfgLmIes130      = 0x00D0u;  // b29
static constexpr uint32_t kIocfgLmIes131      = 0x00E0u;  // b3
static constexpr uint32_t kIocfgLmPd          = 0x0100u;  // b17 (130), b23 (131)
static constexpr uint32_t kIocfgLmPu          = 0x0140u;  // b17 (130), b23 (131)
static constexpr uint32_t kIocfgLmRsel        = 0x01D0u;  // [2:0] (130), [17:15] (131)
static constexpr uint32_t kIocfgLmSmt130      = 0x01E0u;  // b27
static constexpr uint32_t kIocfgLmSmt131      = 0x01F0u;  // b0

// iocfg_rt@11ea0000 (GPIO9 Touch IRQ).
static constexpr uint32_t kIocfgRtIes9        = 0x0080u;  // b0
static constexpr uint32_t kIocfgRtPd9         = 0x00A0u;  // b0
static constexpr uint32_t kIocfgRtPu9         = 0x00D0u;  // b0
static constexpr uint32_t kIocfgRtSmt9        = 0x0140u;  // b15

// iocfg_bl@11e60000 (GPIO43 Action Key).
static constexpr uint32_t kIocfgBlIes43       = 0x0050u;  // b27
static constexpr uint32_t kIocfgBlPd43        = 0x0060u;  // b23
static constexpr uint32_t kIocfgBlPu43        = 0x0080u;  // b23
static constexpr uint32_t kIocfgBlSmt43       = 0x00D0u;  // b10

// eint@1000b000 (Port 0: EINT 0..31; EINT9 = BIT(9) = 0x200).
static constexpr uint32_t kEintSta            = 0x0000u;
static constexpr uint32_t kEintAck            = 0x0040u;
static constexpr uint32_t kEintMask           = 0x0080u;
static constexpr uint32_t kEintMaskSet        = 0x00C0u;
static constexpr uint32_t kEintMaskClr        = 0x0100u;
static constexpr uint32_t kEintSens           = 0x0140u;
static constexpr uint32_t kEintSensClr        = 0x01C0u;  // 0 = edge triggered
static constexpr uint32_t kEintPol            = 0x0300u;
static constexpr uint32_t kEintPolClr         = 0x0380u;  // 0 = falling edge
static constexpr uint32_t kEintDomEn          = 0x0400u;
static constexpr uint32_t kEintDbncCtrl9      = 0x0508u;  // EINT9 = (9/4)*4 = +8, byte (9%4)=1
static constexpr uint32_t kEintDbncClr9       = 0x0708u;
static constexpr uint32_t kEint9Bit           = 1u << 9;
static constexpr uint32_t kEint9DbncMask      = 0xFFu << 8;

// keypad@10010000 (Volume Up = KP_MEM1 bit 0, active-low).
static constexpr uint32_t kKpMem1             = 0x0004u;
static constexpr uint32_t kKpVolUpBit         = 1u << 0;

// pwrap@10026000 (MT6789 SWINF2 ARB interface -> MT6358/MT6366 PMIC).
static constexpr uint32_t kPwrapInitDone2     = 0x0000u;
static constexpr uint32_t kPwrapWacs2Cmd      = 0x0880u;
static constexpr uint32_t kPwrapSwinf2Rdata   = 0x0894u;
static constexpr uint32_t kPwrapWacs2VldClr   = 0x08A4u;
static constexpr uint32_t kPwrapWacs2Sta      = 0x08A8u;
static constexpr uint32_t kPwrapFsmShift      = 1u;
static constexpr uint32_t kPwrapFsmMask       = 0x7u;
static constexpr uint32_t kPwrapFsmIdle       = 0u;
static constexpr uint32_t kPwrapFsmWfVldClr   = 6u;
static constexpr uint16_t kMt6358TopStatus    = 0x0028u;
static constexpr uint16_t kMt6358PowerBit     = 1u << 1;  // active-low
static constexpr uint16_t kMt6358VolDownBit   = 1u << 3;  // active-low (HOMEKEY)

// Consumer Control Report ID 2 button bit positions (matching UniXNU ShengHidInput).
static constexpr uint8_t kBtnHomeBit          = 1u << 0;  // 0x0C:0x40 Menu/Home (Action Key GPIO43)
static constexpr uint8_t kBtnPowerBit         = 1u << 1;  // 0x0C:0x30 Power (MT6358 b1)
static constexpr uint8_t kBtnVolUpBit         = 1u << 2;  // 0x0C:0xE9 Vol+ (KP_MEM1 b0)
static constexpr uint8_t kBtnVolDownBit       = 1u << 3;  // 0x0C:0xEA Vol- (MT6358 b3)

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
// (clock-div=1, timing_adjust=1, ltiming_adjust=1) indexed by CLK_CFG_10[9:8]:
//   sel=0 (26.0 MHz):  htiming=0x001B, ltiming=0x0025, ext=0x1301, sda=0x100A (393.9 kHz)
//   sel=1 (68.25 MHz): htiming=0x040C, ltiming=0x0114, ext=0x3201, sda=0x1005 (396.8 kHz)
//   sel=2 (124.8 MHz): htiming=0x0419, ltiming=0x0123, ext=0x5801, sda=0x100A (400.0 kHz)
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
static constexpr uint64_t kMaxDma32AlignedMask = 0x00000000FFFFF000ULL;
static constexpr uint64_t kMaxDma36AlignedMask = 0x0000000FFFFFF000ULL;
static constexpr uint32_t kMaxTransferBytes   = 256u;
static constexpr uint32_t kMaxPioBytes        = 16u;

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

static inline void rmw32(volatile uint8_t *base, uint32_t off, uint32_t clearMask, uint32_t setMask) {
    uint32_t v = read32(base, off);
    v = (v & ~clearMask) | setMask;
    write32(base, off, v);
}

struct Controller {
    volatile uint8_t *i2c = nullptr;
    volatile uint8_t *dma = nullptr;
    volatile uint8_t *impWrap = nullptr;
    volatile uint8_t *topckgen = nullptr;
    volatile uint8_t *infraAo = nullptr;
    volatile uint8_t *pio = nullptr;
    volatile uint8_t *iocfgLm = nullptr;
    volatile uint8_t *iocfgBl = nullptr;
    volatile uint8_t *iocfgRt = nullptr;
    volatile uint8_t *eint = nullptr;
    volatile uint8_t *apmixed = nullptr;
    volatile uint8_t *keypad = nullptr;
    volatile uint8_t *pwrap = nullptr;

    uint16_t savedTiming = 0u;
    uint16_t savedLtiming = 0u;
    uint16_t savedExtConf = 0u;
    uint16_t savedClockDiv = 0u;
    uint16_t savedSdaTiming = 0u;
    uint16_t savedHs = 0u;

    uint32_t preDir4 = 0u;
    uint32_t preDout4 = 0u;
    uint32_t preDin4 = 0u;
    uint32_t preClkCfg10 = 0u;

    uint16_t lastIntrStat = 0u;
    uint16_t lastDebugStat = 0u;
    uint16_t lastFifoStat = 0u;
    uint32_t lastDmaEn = 0u;

    void (*delayUs)(uint32_t us) = nullptr;
    uint64_t (*nowUs)() = nullptr;
    // Optional thread-safe PMIC wrapper reader (e.g. NativeMtkPwrap mtk_pwrap_read16).
    // When installed, sampleButtons() uses this hook exclusively and never touches raw pwrap MMIO.
    bool (*readPmic16)(uint16_t reg, uint16_t *outVal) = nullptr;

    // Configure GPIO130/131 (SCL0/SDA0), GPIO9 (Touch IRQ), GPIO152 (Touch RST
    // held HIGH without low pulse), and GPIO43 (Action Key) since LK leaves I2C0
    // and touch/action pins uninitialized.
    void configurePins() {
        if (pio) {
            preDir4 = read32(pio, kPioDir4);
            preDout4 = read32(pio, kPioDout4);
            preDin4 = read32(pio, kPioDin4);

            // GPIO130 (bits [11:8]) = func 1 (SCL0), GPIO131 (bits [15:12]) = func 1 (SDA0).
            write32(pio, kPioMode16Clr, 0x0000FF00u);
            write32(pio, kPioMode16Set, 0x00001100u);

            // GPIO9 (Touch IRQ): MODE=0 (GPIO9), DIR=0 (input).
            write32(pio, kPioMode1Clr, 0x000000F0u);
            write32(pio, kPioDir0Clr, kGpioTouchIntBit);

            // GPIO152 (Touch RST, active-low, separate from DSI panel GPIO85):
            // drive DOUT=1 BEFORE DIR=1 so RST never glitches low.
            write32(pio, kPioMode19Clr, 0x0000000Fu);
            write32(pio, kPioDout4Set, kGpioTouchRstBit);
            write32(pio, kPioDir4Set, kGpioTouchRstBit);

            // GPIO43 (Action Key, active-low): MODE=0 (GPIO43), DIR=0 (input).
            write32(pio, kPioMode5Clr, 0x0000F000u);
            write32(pio, kPioDir1Clr, kGpioActionKeyBit);
        }
        if (iocfgLm) {
            // GPIO130/131 IES=1, SMT=1, PU=1, PD=0.
            rmw32(iocfgLm, kIocfgLmIes130, 0u, 1u << 29);
            rmw32(iocfgLm, kIocfgLmIes131, 0u, 1u << 3);
            rmw32(iocfgLm, kIocfgLmSmt130, 0u, 1u << 27);
            rmw32(iocfgLm, kIocfgLmSmt131, 0u, 1u << 0);
            rmw32(iocfgLm, kIocfgLmPd, (1u << 17) | (1u << 23), 0u);
            rmw32(iocfgLm, kIocfgLmPu, 0u, (1u << 17) | (1u << 23));
        }
        if (iocfgRt) {
            // GPIO9 IES=1, SMT=1 (required by mtk_xt_set_gpio_as_eint), PU=1, PD=0.
            rmw32(iocfgRt, kIocfgRtIes9, 0u, 1u << 0);
            rmw32(iocfgRt, kIocfgRtSmt9, 0u, 1u << 15);
            rmw32(iocfgRt, kIocfgRtPd9, 1u << 0, 0u);
            rmw32(iocfgRt, kIocfgRtPu9, 0u, 1u << 0);
        }
        if (iocfgBl) {
            // GPIO43 IES=1, SMT=1, PU=1, PD=0 (prevents floating low per KeypadDeviceLib.c).
            rmw32(iocfgBl, kIocfgBlIes43, 0u, 1u << 27);
            rmw32(iocfgBl, kIocfgBlSmt43, 0u, 1u << 10);
            rmw32(iocfgBl, kIocfgBlPd43, 1u << 23, 0u);
            rmw32(iocfgBl, kIocfgBlPu43, 0u, 1u << 23);
        }
        if (delayUs) delayUs(50u);
    }

    // Opt-in hard reset pulse on GPIO152 (active-low TP_RST_N, NEVER touches
    // DSI panel GPIO85). Only called when bootarg ilitek-rst-pulse=1 is set.
    void pulseTouchReset() {
        if (!pio) return;
        write32(pio, kPioMode19Clr, 0x0000000Fu);
        write32(pio, kPioDir4Set, kGpioTouchRstBit);
        write32(pio, kPioDout4Clr, kGpioTouchRstBit);
        if (delayUs) delayUs(10000u);  // 10 ms low pulse
        write32(pio, kPioDout4Set, kGpioTouchRstBit);
    }

    // Configure EINT9 (GPIO9) as a falling-edge hardware latch in eint@1000B000.
    // GIC SPI 244 stays masked; EINT_STA bit 9 latches brief falling edges for polling.
    void configureEint9Latch() {
        if (!eint) return;
        write32(eint, kEintMaskSet, kEint9Bit);
        write32(eint, kEintDbncClr9, kEint9DbncMask);  // clear any POR/LK debounce on EINT9
        rmw32(eint, kEintDomEn, 0u, kEint9Bit);
        write32(eint, kEintSensClr, kEint9Bit);        // edge triggered
        write32(eint, kEintPolClr, kEint9Bit);         // falling edge
        write32(eint, kEintAck, kEint9Bit);
        write32(eint, kEintMaskClr, kEint9Bit);
    }

    // Consume and clear a latched EINT9 falling edge BEFORE issuing an I2C read
    // so any edge arriving during the I2C transfer stays latched for the next poll.
    bool consumeEint9Latch() const {
        if (!eint) return false;
        const uint32_t sta = read32(eint, kEintSta);
        // Guard against unmapped/all-ones MMIO (e.g. QEMU virt without MTK EINT).
        if (sta == 0xFFFFFFFFu || (sta & kEint9Bit) == 0u) {
            return false;
        }
        write32(eint, kEintAck, kEint9Bit);
        return true;
    }

    // Ungate topckgen I2C mux (forcing sel=0 -> 26 MHz XO, which is always-on
    // unlike UNIVPLL @ 0x1000C308 that is not PLL_AO), infra_ao I2C/APDMA gates,
    // and imp_iic_wrap_w I2C0 gate.
    void ungateClocks() {
        if (topckgen) {
            preClkCfg10 = read32(topckgen, kTopClkCfg10);
            write32(topckgen, kTopClkCfg10Clr,
                    (kTopClkCfg10SelMask << kTopClkCfg10SelShft) | kTopClkCfg10I2cPd);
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

    // Read-only active-low GPIO9 touch interrupt level check.
    bool isTouchIntLow() const {
        if (!pio) {
            return false;
        }
        const uint32_t din = read32(pio, kPioDin0);
        if (din == 0xFFFFFFFFu) {
            return false;
        }
        return (din & kGpioTouchIntBit) == 0u;
    }

    // Always compute the exact MT6789 400 kHz timing tuple from CLK_CFG_10[9:8]
    // (clock-div=1 in mt6789.dtsi) instead of trusting non-zero POR defaults.
    void captureTiming() {
        const uint32_t cfg10 = topckgen ? read32(topckgen, kTopClkCfg10) : 0xFFFFFFFFu;
        const uint32_t sel = (cfg10 != 0xFFFFFFFFu)
            ? ((cfg10 >> kTopClkCfg10SelShft) & kTopClkCfg10SelMask)
            : 2u;
        const TimingTuple fb = fallbackTimingForI2cSel(sel);
        savedTiming = fb.timing;
        savedLtiming = fb.ltiming;
        savedExtConf = fb.extConf;
        savedClockDiv = fb.clockDiv;
        savedSdaTiming = fb.sdaTiming;
        savedHs = fb.hs;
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
        // Note: mainline i2c-mt65xx.c mtk_i2c_init_hw() does NOT touch
        // OFFSET_DEBUGCTRL (0xE8) for single-message (num==1) transfers.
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
        write16(i2c, kRegIntrStat, kIntrAll);
        write16(i2c, kRegFifoAddrClr, kFifoAddrClr);
        // Enable status bits in INTR_MASK for polling (matches u-boot mtk_i2c.c;
        // GIC SPI 144 remains masked so no CPU interrupt fires).
        write16(i2c, kRegIntrMask, kIntrAll);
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
                lastIntrStat = stat;
                lastDebugStat = read16(i2c, kRegDebugStat);
                lastFifoStat = read16(i2c, kRegFifoStat);
                lastDmaEn = read32(dma, kDmaEn);
                write16(i2c, kRegIntrMask, 0u);
                resetHw();
                return -110;  // ETIMEDOUT
            }
            if (delayUs) delayUs(20u);
        }
        lastIntrStat = stat;
        lastDebugStat = read16(i2c, kRegDebugStat);
        lastFifoStat = read16(i2c, kRegFifoStat);
        write16(i2c, kRegIntrMask, 0u);
        write16(i2c, kRegIntrStat, stat);

        if (stat & (kIntrAckErr | kIntrHsNackErr)) {
            write32(dma, kDmaIntFlag, 0u);
            resetHw();
            return -6;  // ENXIO (NACK)
        }
        if (stat & kIntrArbLost) {
            write32(dma, kDmaIntFlag, 0u);
            resetHw();
            return -5;  // EIO (arbitration lost)
        }

        // Wait briefly for APDMA EN bit 0 to clear so RX writes have drained to DRAM
        // before the caller invalidates cache lines.
        const uint64_t dmaDeadline = nowUs() + 2000ULL;
        uint32_t dmaEn = read32(dma, kDmaEn);
        while ((dmaEn & kDmaStartEn) != 0u && dmaEn != 0xFFFFFFFFu && nowUs() < dmaDeadline) {
            if (delayUs) delayUs(5u);
            dmaEn = read32(dma, kDmaEn);
        }
        lastDmaEn = dmaEn;
        write32(dma, kDmaIntFlag, 0u);
        return 0;
    }

    // Diagnostic non-DMA PIO FIFO single-message transfer (<=16 B) used by
    // ilitek-diag=1 if DMA probe fails, to distinguish I2C bus/slave vs APDMA.
    int transferPio(uint8_t addr7, bool isRead, uint8_t *buf,
                    uint16_t len, uint32_t timeoutUs) {
        if (!i2c || !buf || !nowUs || len == 0u || len > kMaxPioBytes) {
            return -22;
        }
        const uint16_t savedCtrl = read16(i2c, kRegControl);
        write16(i2c, kRegControl, static_cast<uint16_t>(kCtrlAckErrDetEn | kCtrlClkExtEn));

        const uint16_t addr8 = (uint16_t)(((uint16_t)addr7 << 1) | (isRead ? 1u : 0u));
        write16(i2c, kRegSlaveAddr, addr8);
        write16(i2c, kRegIntrStat, kIntrAll);
        write16(i2c, kRegFifoAddrClr, kFifoAddrClr);
        write16(i2c, kRegIntrMask, kIntrAll);
        write16(i2c, kRegTransferLen, len);
        write16(i2c, kRegTransacLen, 1u);

        if (!isRead) {
            for (uint16_t i = 0u; i < len; ++i) {
                write16(i2c, kRegDataPort, buf[i]);
            }
        }
        write16(i2c, kRegStart, static_cast<uint16_t>(kStartTransac | kRsMulTrig));

        const uint64_t deadline = nowUs() + timeoutUs;
        uint16_t stat = 0u;
        while (true) {
            stat = read16(i2c, kRegIntrStat);
            if (stat & (kIntrTransacComp | kIntrAckErr | kIntrHsNackErr | kIntrArbLost)) {
                break;
            }
            if (nowUs() >= deadline) {
                lastIntrStat = stat;
                lastDebugStat = read16(i2c, kRegDebugStat);
                lastFifoStat = read16(i2c, kRegFifoStat);
                write16(i2c, kRegIntrMask, 0u);
                resetHw();
                return -110;
            }
            if (delayUs) delayUs(20u);
        }
        lastIntrStat = stat;
        lastDebugStat = read16(i2c, kRegDebugStat);
        lastFifoStat = read16(i2c, kRegFifoStat);
        write16(i2c, kRegIntrMask, 0u);
        write16(i2c, kRegIntrStat, stat);

        if (stat & (kIntrAckErr | kIntrHsNackErr)) {
            resetHw();
            return -6;
        }
        if (stat & kIntrArbLost) {
            resetHw();
            return -5;
        }
        if (isRead) {
            for (uint16_t i = 0u; i < len; ++i) {
                buf[i] = static_cast<uint8_t>(read16(i2c, kRegDataPort) & 0xFFu);
            }
        }
        write16(i2c, kRegControl, savedCtrl);
        return 0;
    }

    // Read a 16-bit MT6358/MT6366 PMIC register via MT6789 pwrap@10026000 SWINF2.
    bool readPmicReg16(uint16_t reg, uint16_t *outVal) const {
        if (!pwrap || !outVal || !nowUs) {
            return false;
        }
        if (read32(pwrap, kPwrapInitDone2) != 1u) {
            return false;
        }
        const uint64_t idleDeadline = nowUs() + 500ULL;
        while (((read32(pwrap, kPwrapWacs2Sta) >> kPwrapFsmShift) & kPwrapFsmMask) != kPwrapFsmIdle) {
            if (nowUs() >= idleDeadline) {
                return false;
            }
            if (delayUs) delayUs(5u);
        }
        write32(pwrap, kPwrapWacs2Cmd, static_cast<uint32_t>(reg));
        const uint64_t rdyDeadline = nowUs() + 500ULL;
        while (((read32(pwrap, kPwrapWacs2Sta) >> kPwrapFsmShift) & kPwrapFsmMask) != kPwrapFsmWfVldClr) {
            if (nowUs() >= rdyDeadline) {
                return false;
            }
            if (delayUs) delayUs(5u);
        }
        *outVal = static_cast<uint16_t>(read32(pwrap, kPwrapSwinf2Rdata) & 0xFFFFu);
        write32(pwrap, kPwrapWacs2VldClr, 1u);
        return true;
    }

    // Sample all 4 CPDAY11 physical buttons into Consumer Control Report ID 2 mask:
    //   bit 0: Menu/Home (Action Key GPIO43, active-low)
    //   bit 1: Power     (MT6358 TOPSTATUS bit 1, active-low)
    //   bit 2: Vol+      (keypad@10010000 KP_MEM1 bit 0, active-low)
    //   bit 3: Vol-      (MT6358 TOPSTATUS bit 3, active-low)
    // Returns validMask bits indicating which hardware sources responded cleanly.
    uint8_t sampleButtons(uint8_t *validMaskOut) const {
        uint8_t pressed = 0u;
        uint8_t valid = 0u;
        if (pio) {
            const uint32_t din1 = read32(pio, kPioDin1);
            if (din1 != 0xFFFFFFFFu) {
                valid |= kBtnHomeBit;
                if ((din1 & kGpioActionKeyBit) == 0u) {
                    pressed |= kBtnHomeBit;
                }
            }
        }
        if (keypad) {
            const uint32_t kp = read32(keypad, kKpMem1);
            if (kp != 0xFFFFFFFFu) {
                valid |= kBtnVolUpBit;
                if ((kp & kKpVolUpBit) == 0u) {
                    pressed |= kBtnVolUpBit;
                }
            }
        }
        uint16_t top = 0xFFFFu;
        const bool pmicOk = readPmic16
            ? readPmic16(kMt6358TopStatus, &top)
            : readPmicReg16(kMt6358TopStatus, &top);
        if (pmicOk) {
            valid |= (kBtnPowerBit | kBtnVolDownBit);
            if ((top & kMt6358PowerBit) == 0u) {
                pressed |= kBtnPowerBit;
            }
            if ((top & kMt6358VolDownBit) == 0u) {
                pressed |= kBtnVolDownBit;
            }
        }
        if (validMaskOut) {
            *validMaskOut = valid;
        }
        return pressed;
    }
};

}  // namespace mtk_i2c_v3
