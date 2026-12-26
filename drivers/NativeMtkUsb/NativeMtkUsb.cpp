// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789) NativeMtkUsb Device Controller driver
// for UniXNU (iPadOS 17.7.11 / 21H461 arm64 com.apple.iokit.IOUSBDeviceFamily).
//
// Subclasses stock 21H461 IOUSBDeviceController via deferred metaclass
// registration (zero __DATA,__mod_init_func in NativeMtkUsb.late.o) and drives
// MT6789 Mentor MUSB-HDRC (usb@11200000, GIC SPI 128) + MediaTek T-PHY v2
// (u2phy@11f40000) so Apple's IOUSBDeviceFamily, IOUSBDeviceConfigurator,
// AppleUSBDeviceMux (usbmuxd / idevicesyslog / lockdownd), and
// AppleUSBDeviceNCM operate natively without modification.
//
// Boot arguments:
//   mtk-usb=0|1            Enable NativeMtkUsb bring-up (default: 0 opt-in)
//   mtk-usb-config=0|1|2   0=standardBringup (Mux), 1=iBridgeBringup (Mux+NCM),
//                          2=ncmBringup (NCM only) (default: 0)
//   mtk-usb-vbus=0|1       Initial/forced VBUS cable presence (default: 1)
//   mtk-usb-diag=0|1       Verbose USB lifecycle & EP0 telemetry (default: 0)

#include "MtkMusbHw.h"
#include "OriginalIOUSBDeviceABI.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
// Telemetry counters observable from boot logs or debugger:
//   [0]  stage (0 uninit, 1 disabled, 2 qemu/absent, 3 kext missing,
//               4 abi mismatch, 5 meta registered, 6 started, 7 on_bus)
//   [1]  epinfo | (raminfo << 8) | (configdata << 16)
//   [2]  hw_init_ok (0/1)
//   [3]  on_bus (0/1)
//   [4]  speed (-1 none, 1 FS, 2 HS)
//   [5]  cable_connected (0/1)
//   [6]  current_addr (0..127)
//   [7]  irq_count
//   [8]  reset_count
//   [9]  setup_count
//   [10] tx_done_count
//   [11] rx_done_count
//   [12] active_ep_mask (bits 0..7 OUT, bits 8..15 IN)
//   [13] last_io_err
//   [14] vbus_edges
//   [15] poll_ticks
volatile uint32_t native_mtk_usb_stage = 0u;
volatile int32_t native_mtk_usb_stats[16] = {};
}

namespace {

struct RegionSpec {
    uint64_t phys;
    uint64_t size;
};

static constexpr RegionSpec kRegions[MTK_USB_REG_COUNT] = {
    { MTK_USB_TOPCKGEN_PHYS,    MTK_USB_TOPCKGEN_SIZE },
    { MTK_USB_INFRACFG_AO_PHYS, MTK_USB_INFRACFG_AO_SIZE },
    { MTK_USB_APMIXEDSYS_PHYS,  MTK_USB_APMIXEDSYS_SIZE },
    { MTK_USB_MUSB_PHYS,        MTK_USB_MUSB_SIZE },
    { MTK_USB_TPHY_PHYS,        MTK_USB_TPHY_SIZE },
};

static constexpr uint32_t kEp0BounceBytes = 4096u;
static constexpr uint32_t kEpDefaultBounceBytes = 65536u;
static constexpr uint32_t kEpMaxBounceBytes = 262144u;
static constexpr uint32_t kMaxCreateBufferBytes = 1024u * 1024u;
static constexpr uint32_t kActivePollMs = 1u;
static constexpr uint32_t kIdlePollMs = 50u;

struct MmioCtx {
    volatile uint8_t *bases[MTK_USB_REG_COUNT];
};

static uint8_t mmioRead8(void *ctx, uint32_t region, uint32_t offset) {
    MmioCtx *m = static_cast<MmioCtx *>(ctx);
    if (!m || region >= MTK_USB_REG_COUNT || !m->bases[region]) {
        return 0xFFu;
    }
    const uint8_t v = m->bases[region][offset];
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static uint16_t mmioRead16(void *ctx, uint32_t region, uint32_t offset) {
    MmioCtx *m = static_cast<MmioCtx *>(ctx);
    if (!m || region >= MTK_USB_REG_COUNT || !m->bases[region]) {
        return 0xFFFFu;
    }
    const uint16_t v = *reinterpret_cast<volatile uint16_t *>(m->bases[region] + offset);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static uint32_t mmioRead32(void *ctx, uint32_t region, uint32_t offset) {
    MmioCtx *m = static_cast<MmioCtx *>(ctx);
    if (!m || region >= MTK_USB_REG_COUNT || !m->bases[region]) {
        return 0xFFFFFFFFu;
    }
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(m->bases[region] + offset);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static void mmioWrite8(void *ctx, uint32_t region, uint32_t offset, uint8_t val) {
    MmioCtx *m = static_cast<MmioCtx *>(ctx);
    if (!m || region >= MTK_USB_REG_COUNT || !m->bases[region]) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    m->bases[region][offset] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void mmioWrite16(void *ctx, uint32_t region, uint32_t offset, uint16_t val) {
    MmioCtx *m = static_cast<MmioCtx *>(ctx);
    if (!m || region >= MTK_USB_REG_COUNT || !m->bases[region]) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint16_t *>(m->bases[region] + offset) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void mmioWrite32(void *ctx, uint32_t region, uint32_t offset, uint32_t val) {
    MmioCtx *m = static_cast<MmioCtx *>(ctx);
    if (!m || region >= MTK_USB_REG_COUNT || !m->bases[region]) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(m->bases[region] + offset) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void mmioDelayUs(void *, uint32_t us) {
    if (us >= 2000u) {
        IOSleep((us + 999u) / 1000u);
    } else if (us > 0u) {
        IODelay(us);
    }
}

static IOReturn mapHwStatus(int32_t st) {
    switch (st) {
    case MTK_USB_STATUS_OK:       return kIOReturnSuccess;
    case MTK_USB_STATUS_ABORTED:  return kIOReturnAborted;
    case MTK_USB_STATUS_STALLED:  return kIOReturnNotResponding;
    case MTK_USB_STATUS_OVERFLOW: return kIOReturnOverrun;
    default:                      return kIOReturnError;
    }
}

static volatile int32_t gExternalVbusHint = -1; // -1 unset, 0 detached, 1 attached

}  // namespace

class NativeMtkUsbController : public IOUSBDeviceController {
    OSDeclareDefaultStructors(NativeMtkUsbController)

public:
    // Override IOService::init(OSDictionary*) (vtable slot 21, +0xA8), NOT init(void).
    bool init(OSDictionary *dictionary = nullptr) override;
    void free() override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    // IOUSBDeviceController::start() dereferences this->getWorkLoop() (slot 111) directly.
    IOWorkLoop *getWorkLoop() const override;

    // All 18 pure-virtual IOUSBDeviceController HAL slots + bus-event overrides:
    void hardwareDisconnect() override;                                                     // slot 175
    IOReturn goOnBus(bool onBus) override;                                                  // slot 177
    bool isCableConnected() override;                                                       // slot 179
    IOReturn handleStallEndpoint(uint8_t epAddress, bool stall) override;                   // slot 180
    IOReturn handleAbortEndpoint(uint8_t epAddress) override;                               // slot 181
    IOReturn handleSetAddressPreStatusPhase(uint8_t address) override;                      // slot 182
    IOReturn handleSetAddressPostStatusPhase(uint8_t address) override;                     // slot 183
    int32_t getConnectionSpeed() override;                                                  // slot 184
    IOReturn provideEndpointIDsForConfiguration(OSArray *interfaces,
                                                uint8_t *endpointIDs) override;             // slot 185
    IOReturn prepareConfiguration(OSArray *interfaces) override;                            // slot 186
    IOReturn activateEndpoint(uint8_t epAddress, uint32_t epType,
                              uint32_t maxPacketSize, uint32_t interval) override;          // slot 187
    IOReturn deactivateEndpoint(uint8_t epAddress) override;                                // slot 188
    IOBufferMemoryDescriptor *createBuffer(IOOptionBits options,
                                           vm_size_t capacity) override;                    // slot 189
    bool isEndpointStalled(uint8_t epAddress) override;                                     // slot 192
    IOReturn resetEndpointDataToggle(uint8_t epAddress) override;                           // slot 193
    IOReturn handleTestMode(uint8_t selector) override;                                     // slot 194
    void handleUSBSuspend() override;                                                       // slot 195
    void handleUSBReset() override;                                                         // slot 196
    void handleUSBConnectionDone(int32_t speed) override;                                   // slot 197
    void handleUSBResume() override;                                                        // slot 198
    void forceReEnumeration() override;                                                     // slot 199
    IOReturn doRemoteWakeGated() override;                                                  // slot 202
    IOReturn ioGated(IOUSBDeviceIOData *ioData) override;                                   // slot 227

    void notifyVbusChange(bool connected);

private:
    static void pollTimerFired(OSObject *owner, IOTimerEventSource *sender);
    static void cbOnReset(void *ctx, int32_t speed);
    static void cbOnSuspend(void *ctx);
    static void cbOnResume(void *ctx);
    static void cbOnDisconnect(void *ctx);
    static void cbOnSetup(void *ctx, const uint8_t setup[8]);
    static void cbOnEp0OutData(void *ctx, const uint8_t *data, uint32_t len);
    static void cbOnXferComplete(void *ctx, uint8_t epAddr, void *cookie,
                                 int32_t status, uint32_t actualLen);

    bool mapAllMmio();
    void unmapAllMmio();
    bool allocEp0BounceBuffer();
    uint8_t *ensureBounceBuf(uint8_t epAddr, uint32_t minBytes, uint32_t *outCap);
    void freeEpBounceBuffer(uint8_t epAddr);
    void freeAllBounceBuffers();
    void updateActiveEpStat();
    void syncStats();
    uint8_t *bounceBufFor(uint8_t epAddr, uint32_t *outCap);
    void serviceHardware();

    IOMemoryDescriptor *regDescs[MTK_USB_REG_COUNT] = {};
    IOMemoryMap *regMaps[MTK_USB_REG_COUNT] = {};
    MmioCtx mmioCtx = {};
    MtkMusbOps hwOps = {};
    MtkMusbHw hw = {};
    MtkMusbCallbacks hwCb = {};

    uint8_t *ep0Buf = nullptr;
    uint8_t *txBuf[MTK_MUSB_MAX_EP_NUM] = {};
    uint32_t txBufCap[MTK_MUSB_MAX_EP_NUM] = {};
    uint8_t *rxBuf[MTK_MUSB_MAX_EP_NUM] = {};
    uint32_t rxBufCap[MTK_MUSB_MAX_EP_NUM] = {};

    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *pollTimer = nullptr;
    bool pollTimerAdded = false;
    bool cableConnected = false;
    bool diagEnabled = false;
    volatile uint32_t running = 0u;
};

bool NativeMtkUsbController::init(OSDictionary *dictionary) {
    if (!IOService::init(dictionary)) {
        return false;
    }
    hwOps.ctx = &mmioCtx;
    hwOps.read8 = &mmioRead8;
    hwOps.read16 = &mmioRead16;
    hwOps.read32 = &mmioRead32;
    hwOps.write8 = &mmioWrite8;
    hwOps.write16 = &mmioWrite16;
    hwOps.write32 = &mmioWrite32;
    hwOps.delay_us = &mmioDelayUs;

    hwCb.ctx = this;
    hwCb.on_reset = &NativeMtkUsbController::cbOnReset;
    hwCb.on_suspend = &NativeMtkUsbController::cbOnSuspend;
    hwCb.on_resume = &NativeMtkUsbController::cbOnResume;
    hwCb.on_disconnect = &NativeMtkUsbController::cbOnDisconnect;
    hwCb.on_setup = &NativeMtkUsbController::cbOnSetup;
    hwCb.on_ep0_out_data = &NativeMtkUsbController::cbOnEp0OutData;
    hwCb.on_xfer_complete = &NativeMtkUsbController::cbOnXferComplete;

    cableConnected = false;
    diagEnabled = false;
    running = 0u;
    return true;
}

void NativeMtkUsbController::free() {
    freeAllBounceBuffers();
    unmapAllMmio();
    OSSafeReleaseNULL(workLoop);
    native_mtk_usb_super_free(this);
}

IOWorkLoop *NativeMtkUsbController::getWorkLoop() const {
    return workLoop;
}

bool NativeMtkUsbController::mapAllMmio() {
    for (unsigned i = 0u; i < MTK_USB_REG_COUNT; ++i) {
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
        if (!mmioCtx.bases[i]) {
            unmapAllMmio();
            return false;
        }
    }
    return true;
}

void NativeMtkUsbController::unmapAllMmio() {
    for (unsigned i = 0u; i < MTK_USB_REG_COUNT; ++i) {
        mmioCtx.bases[i] = nullptr;
        OSSafeReleaseNULL(regMaps[i]);
        OSSafeReleaseNULL(regDescs[i]);
    }
}

bool NativeMtkUsbController::allocEp0BounceBuffer() {
    if (ep0Buf) {
        return true;
    }
    ep0Buf = static_cast<uint8_t *>(IOMallocData(kEp0BounceBytes));
    return ep0Buf != nullptr;
}

uint8_t *NativeMtkUsbController::ensureBounceBuf(uint8_t epAddr, uint32_t minBytes,
                                                 uint32_t *outCap) {
    const uint8_t epNum = static_cast<uint8_t>(epAddr & 0x0Fu);
    const bool isIn = (epAddr & 0x80u) != 0u;
    if (epNum == 0u) {
        if (minBytes > kEp0BounceBytes || !allocEp0BounceBuffer()) {
            if (outCap) *outCap = 0u;
            return nullptr;
        }
        if (outCap) *outCap = kEp0BounceBytes;
        return ep0Buf;
    }
    if (epNum >= MTK_MUSB_MAX_EP_NUM || minBytes > kEpMaxBounceBytes) {
        if (outCap) *outCap = 0u;
        return nullptr;
    }
    uint8_t *&slot = isIn ? txBuf[epNum] : rxBuf[epNum];
    uint32_t &cap = isIn ? txBufCap[epNum] : rxBufCap[epNum];
    uint32_t target = (minBytes > kEpDefaultBounceBytes) ? minBytes : kEpDefaultBounceBytes;
    if (target > kEpMaxBounceBytes) {
        target = kEpMaxBounceBytes;
    }
    if (!slot || cap < minBytes) {
        uint8_t *fresh = static_cast<uint8_t *>(IOMallocData(target));
        if (!fresh) {
            if (outCap) *outCap = 0u;
            return nullptr;
        }
        if (slot) {
            IOFreeData(slot, cap);
        }
        slot = fresh;
        cap = target;
    }
    if (outCap) *outCap = cap;
    return slot;
}

void NativeMtkUsbController::freeEpBounceBuffer(uint8_t epAddr) {
    const uint8_t epNum = static_cast<uint8_t>(epAddr & 0x0Fu);
    if (epNum == 0u || epNum >= MTK_MUSB_MAX_EP_NUM) {
        return;
    }
    const bool isIn = (epAddr & 0x80u) != 0u;
    uint8_t *&slot = isIn ? txBuf[epNum] : rxBuf[epNum];
    uint32_t &cap = isIn ? txBufCap[epNum] : rxBufCap[epNum];
    if (slot) {
        IOFreeData(slot, cap);
        slot = nullptr;
        cap = 0u;
    }
}

void NativeMtkUsbController::freeAllBounceBuffers() {
    if (ep0Buf) {
        IOFreeData(ep0Buf, kEp0BounceBytes);
        ep0Buf = nullptr;
    }
    for (unsigned ep = 1u; ep < MTK_MUSB_MAX_EP_NUM; ++ep) {
        if (txBuf[ep]) {
            IOFreeData(txBuf[ep], txBufCap[ep]);
            txBuf[ep] = nullptr;
            txBufCap[ep] = 0u;
        }
        if (rxBuf[ep]) {
            IOFreeData(rxBuf[ep], rxBufCap[ep]);
            rxBuf[ep] = nullptr;
            rxBufCap[ep] = 0u;
        }
    }
}

uint8_t *NativeMtkUsbController::bounceBufFor(uint8_t epAddr, uint32_t *outCap) {
    const uint8_t epNum = static_cast<uint8_t>(epAddr & 0x0Fu);
    const bool isIn = (epAddr & 0x80u) != 0u;
    if (epNum == 0u) {
        if (outCap) *outCap = ep0Buf ? kEp0BounceBytes : 0u;
        return ep0Buf;
    }
    if (epNum >= MTK_MUSB_MAX_EP_NUM) {
        if (outCap) *outCap = 0u;
        return nullptr;
    }
    if (outCap) *outCap = isIn ? txBufCap[epNum] : rxBufCap[epNum];
    return isIn ? txBuf[epNum] : rxBuf[epNum];
}

void NativeMtkUsbController::updateActiveEpStat() {
    int32_t mask = 0;
    for (unsigned ep = 0u; ep < MTK_MUSB_MAX_EP_NUM; ++ep) {
        if (hw.rx_ep[ep].active) mask |= (1 << ep);
        if (hw.tx_ep[ep].active) mask |= (1 << (ep + 8u));
    }
    native_mtk_usb_stats[12] = mask;
}

void NativeMtkUsbController::syncStats() {
    native_mtk_usb_stats[3] = hw.on_bus ? 1 : 0;
    native_mtk_usb_stats[4] = mtk_musb_get_speed(&hwOps, &hw);
    native_mtk_usb_stats[5] = cableConnected ? 1 : 0;
    native_mtk_usb_stats[6] = static_cast<int32_t>(hw.current_addr);
    native_mtk_usb_stats[7] = static_cast<int32_t>(hw.irq_count);
    native_mtk_usb_stats[8] = static_cast<int32_t>(hw.reset_count);
    native_mtk_usb_stats[9] = static_cast<int32_t>(hw.setup_count);
    native_mtk_usb_stats[10] = static_cast<int32_t>(hw.tx_done_count);
    native_mtk_usb_stats[11] = static_cast<int32_t>(hw.rx_done_count);
    updateActiveEpStat();
}

bool NativeMtkUsbController::start(IOService *provider) {
    uint32_t diagArg = 0u;
    if (PE_parse_boot_argn("mtk-usb-diag", &diagArg, sizeof(diagArg))) {
        diagEnabled = (diagArg != 0u);
    }
    uint32_t vbusArg = 1u;
    (void)PE_parse_boot_argn("mtk-usb-vbus", &vbusArg, sizeof(vbusArg));
    const int32_t extHint = __atomic_load_n(&gExternalVbusHint, __ATOMIC_ACQUIRE);
    cableConnected = (extHint >= 0) ? (extHint != 0) : (vbusArg != 0u);

    if (!mapAllMmio() || !allocEp0BounceBuffer()) {
        IOLog("NativeMtkUsb: MMIO map or EP0 bounce allocation failed\n");
        freeAllBounceBuffers();
        unmapAllMmio();
        return false;
    }

    if (!mtk_musb_hw_init(&hwOps, &hw)) {
        native_mtk_usb_stage = 2u;
        native_mtk_usb_stats[0] = 2;
        native_mtk_usb_stats[2] = 0;
        IOLog("NativeMtkUsb: MT6789 MUSB hardware absent or clock ungate failed\n");
        freeAllBounceBuffers();
        unmapAllMmio();
        return false;
    }
    native_mtk_usb_stats[1] = static_cast<int32_t>(
        static_cast<uint32_t>(hw.epinfo) |
        (static_cast<uint32_t>(hw.raminfo) << 8) |
        (static_cast<uint32_t>(hw.configdata) << 16));
    native_mtk_usb_stats[2] = 1;

    // Allocate IOWorkLoop BEFORE super::start() because 21H461 IOUSBDeviceController::start()
    // calls this->getWorkLoop() (slot 111) unconditionally to attach its IOCommandGate & pool.
    workLoop = IOWorkLoop::workLoop();
    if (!workLoop) {
        IOLog("NativeMtkUsb: IOWorkLoop::workLoop() failed\n");
        mtk_tphy_u2_power_off(&hwOps, &hw);
        freeAllBounceBuffers();
        unmapAllMmio();
        return false;
    }

    if (!native_mtk_usb_super_start(this, provider)) {
        IOLog("NativeMtkUsb: IOUSBDeviceController::start() failed\n");
        OSSafeReleaseNULL(workLoop);
        mtk_tphy_u2_power_off(&hwOps, &hw);
        freeAllBounceBuffers();
        unmapAllMmio();
        return false;
    }

    // Set ConfigurationType AFTER super::start() because IOUSBDeviceController::prepareDefaults()
    // overwrites ConfigurationType with "unknownHardware" inside super::start().
    uint32_t cfgMode = 0u;
    (void)PE_parse_boot_argn("mtk-usb-config", &cfgMode, sizeof(cfgMode));
    const char *cfgType = "standardBringup";
    if (cfgMode == 1u) {
        cfgType = "iBridgeBringup";
    } else if (cfgMode == 2u) {
        cfgType = "ncmBringup";
    }
    setProperty("ConfigurationType", cfgType);
    setProperty("ControllerType", "MT6789-MUSB");
    setProperty("Built-In", kOSBooleanTrue);

    pollTimer = IOTimerEventSource::timerEventSource(this, &NativeMtkUsbController::pollTimerFired);
    if (!pollTimer || workLoop->addEventSource(pollTimer) != kIOReturnSuccess) {
        OSSafeReleaseNULL(pollTimer);
        native_mtk_usb_super_stop(this, provider);
        OSSafeReleaseNULL(workLoop);
        mtk_tphy_u2_power_off(&hwOps, &hw);
        freeAllBounceBuffers();
        unmapAllMmio();
        return false;
    }
    pollTimerAdded = true;

    __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
    native_mtk_usb_stage = 6u;
    native_mtk_usb_stats[0] = 6;
    syncStats();

    registerService();

    if (cableConnected) {
        handleUSBCableConnect();
    }
    pollTimer->setTimeoutMS(hw.on_bus ? kActivePollMs : kIdlePollMs);

    IOLog("NativeMtkUsb: started (epinfo=0x%02x raminfo=0x%02x cfg=0x%02x type=%s cable=%u)\n",
          hw.epinfo, hw.raminfo, hw.configdata, cfgType, cableConnected ? 1u : 0u);
    return true;
}

void NativeMtkUsbController::stop(IOService *provider) {
    __atomic_store_n(&running, 0u, __ATOMIC_RELEASE);
    if (pollTimer) {
        pollTimer->cancelTimeout();
        pollTimer->disable();
        if (pollTimerAdded && workLoop) {
            workLoop->removeEventSource(pollTimer);
            pollTimerAdded = false;
        }
        OSSafeReleaseNULL(pollTimer);
    }
    hardwareDisconnect();
    mtk_tphy_u2_power_off(&hwOps, &hw);
    native_mtk_usb_super_stop(this, provider);
    OSSafeReleaseNULL(workLoop);
    freeAllBounceBuffers();
    unmapAllMmio();
}

void NativeMtkUsbController::hardwareDisconnect() {
    if (controllerOnBus() || hw.on_bus) {
        mtk_musb_go_on_bus(&hwOps, &hw, false);
        setControllerOnBus(false);
        syncStats();
    }
}

IOReturn NativeMtkUsbController::goOnBus(bool onBus) {
    if (!hw.initialized) {
        return kIOReturnNotReady;
    }
    mtk_musb_go_on_bus(&hwOps, &hw, onBus);
    setControllerOnBus(onBus);
    if (onBus) {
        native_mtk_usb_stage = 7u;
        native_mtk_usb_stats[0] = 7;
        if (pollTimer && __atomic_load_n(&running, __ATOMIC_ACQUIRE)) {
            pollTimer->setTimeoutMS(kActivePollMs);
        }
    }
    syncStats();
    if (diagEnabled) {
        IOLog("NativeMtkUsb: goOnBus(%u) speed=%d\n", onBus ? 1u : 0u, native_mtk_usb_stats[4]);
    }
    return kIOReturnSuccess;
}

bool NativeMtkUsbController::isCableConnected() {
    return cableConnected;
}

IOReturn NativeMtkUsbController::handleStallEndpoint(uint8_t epAddress, bool stall) {
    return mtk_musb_stall_ep(&hwOps, &hw, epAddress, stall)
               ? kIOReturnSuccess
               : kIOReturnBadArgument;
}

IOReturn NativeMtkUsbController::handleAbortEndpoint(uint8_t epAddress) {
    mtk_musb_abort_ep(&hwOps, &hw, epAddress, &hwCb);
    syncStats();
    return kIOReturnSuccess;
}

IOReturn NativeMtkUsbController::handleSetAddressPreStatusPhase(uint8_t address) {
    mtk_musb_set_address_pre_status(&hw, address);
    return kIOReturnSuccess;
}

IOReturn NativeMtkUsbController::handleSetAddressPostStatusPhase(uint8_t address) {
    mtk_musb_set_address_post_status(&hwOps, &hw, address);
    syncStats();
    if (diagEnabled) {
        IOLog("NativeMtkUsb: FADDR=%u\n", hw.current_addr);
    }
    return kIOReturnSuccess;
}

int32_t NativeMtkUsbController::getConnectionSpeed() {
    if (!cableConnected) {
        return MTK_USB_SPEED_NONE;
    }
    return mtk_musb_get_speed(&hwOps, &hw);
}

IOReturn NativeMtkUsbController::provideEndpointIDsForConfiguration(OSArray *interfaces,
                                                                    uint8_t *endpointIDs) {
    if (!interfaces || !endpointIDs) {
        return kIOReturnBadArgument;
    }
    // MT6789 MUSB provides 7 IN endpoints (0x81..0x87) and 7 OUT endpoints (0x01..0x07).
    uint8_t baseIn = 1u;
    uint8_t baseOut = 1u;
    uint32_t outIdx = 0u;
    const unsigned ifaceCount = interfaces->getCount();

    for (unsigned i = 0u; i < ifaceCount; ++i) {
        IOUSBDeviceInterface *iface =
            reinterpret_cast<IOUSBDeviceInterface *>(interfaces->getObject(i));
        if (!iface) {
            continue;
        }
        const int32_t altCount = native_mtk_usb_iface_alt_count(iface);
        uint8_t maxInUsed = 0u;
        uint8_t maxOutUsed = 0u;
        for (int32_t alt = 0; alt < altCount; ++alt) {
            uint8_t altIn = 0u;
            uint8_t altOut = 0u;
            const int32_t epCount =
                native_mtk_usb_iface_ep_count(iface, static_cast<uint8_t>(alt));
            for (int32_t e = 0; e < epCount; ++e) {
                IOUSBDevicePipe *pipe =
                    native_mtk_usb_iface_get_pipe(iface, e, static_cast<uint8_t>(alt));
                if (!pipe) {
                    return kIOReturnError;
                }
                const uint32_t dir = native_mtk_usb_pipe_get_direction(pipe);
                if (dir == 1u) {
                    const uint8_t hwEp = static_cast<uint8_t>(baseIn + altIn);
                    if (hwEp >= MTK_MUSB_MAX_EP_NUM) {
                        return kIOReturnNoResources;
                    }
                    endpointIDs[outIdx++] = static_cast<uint8_t>(0x80u | hwEp);
                    altIn = static_cast<uint8_t>(altIn + 1u);
                } else {
                    const uint8_t hwEp = static_cast<uint8_t>(baseOut + altOut);
                    if (hwEp >= MTK_MUSB_MAX_EP_NUM) {
                        return kIOReturnNoResources;
                    }
                    endpointIDs[outIdx++] = hwEp;
                    altOut = static_cast<uint8_t>(altOut + 1u);
                }
            }
            if (altIn > maxInUsed) maxInUsed = altIn;
            if (altOut > maxOutUsed) maxOutUsed = altOut;
        }
        baseIn = static_cast<uint8_t>(baseIn + maxInUsed);
        baseOut = static_cast<uint8_t>(baseOut + maxOutUsed);
    }
    return kIOReturnSuccess;
}

IOReturn NativeMtkUsbController::prepareConfiguration(OSArray *interfaces) {
    (void)interfaces;
    // Dynamic FIFO layout (kMtkMusbFifoPlan) is pre-allocated at peripheral start.
    return kIOReturnSuccess;
}

IOReturn NativeMtkUsbController::activateEndpoint(uint8_t epAddress, uint32_t epType,
                                                  uint32_t maxPacketSize, uint32_t interval) {
    const bool ok = mtk_musb_activate_ep(
        &hwOps, &hw, epAddress, static_cast<uint8_t>(epType),
        static_cast<uint16_t>(maxPacketSize), static_cast<uint8_t>(interval));
    if (ok && (epAddress & 0x0Fu) != 0u) {
        (void)ensureBounceBuf(epAddress, kEpDefaultBounceBytes, nullptr);
    }
    syncStats();
    if (diagEnabled) {
        IOLog("NativeMtkUsb: activateEndpoint(0x%02x, type=%u, mps=%u, iv=%u) -> %u\n",
              epAddress, epType, maxPacketSize, interval, ok ? 1u : 0u);
    }
    return ok ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn NativeMtkUsbController::deactivateEndpoint(uint8_t epAddress) {
    mtk_musb_deactivate_ep(&hwOps, &hw, epAddress, &hwCb);
    freeEpBounceBuffer(epAddress);
    syncStats();
    return kIOReturnSuccess;
}

IOBufferMemoryDescriptor *NativeMtkUsbController::createBuffer(IOOptionBits options,
                                                               vm_size_t capacity) {
    if (capacity == 0u || capacity > kMaxCreateBufferBytes) {
        return nullptr;
    }
    return IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, options | kIOMemoryPhysicallyContiguous, capacity, PAGE_SIZE);
}

bool NativeMtkUsbController::isEndpointStalled(uint8_t epAddress) {
    return mtk_musb_is_ep_stalled(&hw, epAddress);
}

IOReturn NativeMtkUsbController::resetEndpointDataToggle(uint8_t epAddress) {
    return mtk_musb_reset_data_toggle(&hwOps, &hw, epAddress)
               ? kIOReturnSuccess
               : kIOReturnBadArgument;
}

IOReturn NativeMtkUsbController::handleTestMode(uint8_t selector) {
    return mtk_musb_set_test_mode(&hwOps, &hw, selector)
               ? kIOReturnSuccess
               : kIOReturnBadArgument;
}

void NativeMtkUsbController::handleUSBSuspend() {
    native_mtk_usb_super_handleUSBSuspend(this);
}

void NativeMtkUsbController::handleUSBReset() {
    native_mtk_usb_super_handleUSBReset(this);
}

void NativeMtkUsbController::handleUSBConnectionDone(int32_t speed) {
    native_mtk_usb_super_handleUSBConnectionDone(this, speed);
}

void NativeMtkUsbController::handleUSBResume() {
    native_mtk_usb_super_handleUSBResume(this);
}

void NativeMtkUsbController::forceReEnumeration() {
    if (!hw.initialized) {
        return;
    }
    mtk_musb_go_on_bus(&hwOps, &hw, false);
    setControllerOnBus(false);
    IOSleep(20);
    if (cableConnected) {
        mtk_musb_go_on_bus(&hwOps, &hw, true);
        setControllerOnBus(true);
    }
    syncStats();
}

IOReturn NativeMtkUsbController::doRemoteWakeGated() {
    if (!hw.initialized || !hw.on_bus) {
        return kIOReturnNotReady;
    }
    uint8_t power = mmioRead8(&mmioCtx, MTK_USB_REG_MUSB, MTK_MUSB_POWER);
    mmioWrite8(&mmioCtx, MTK_USB_REG_MUSB, MTK_MUSB_POWER,
               static_cast<uint8_t>(power | MTK_MUSB_POWER_RESUME));
    IOSleep(10);
    power = mmioRead8(&mmioCtx, MTK_USB_REG_MUSB, MTK_MUSB_POWER);
    mmioWrite8(&mmioCtx, MTK_USB_REG_MUSB, MTK_MUSB_POWER,
               static_cast<uint8_t>(power & ~MTK_MUSB_POWER_RESUME));
    return kIOReturnSuccess;
}

IOReturn NativeMtkUsbController::ioGated(IOUSBDeviceIOData *ioData) {
    if (!ioData) {
        return kIOReturnBadArgument;
    }
    if (!hw.initialized || !hw.on_bus) {
        native_mtk_usb_stats[13] = static_cast<int32_t>(kIOReturnNotReady);
        return kIOReturnNotReady;
    }

    const uint8_t epAddr = static_cast<uint8_t>(ioData->endpointAddress & 0xFFu);
    const bool isIn = (epAddr & 0x80u) != 0u;
    if (ioData->requestedLength > static_cast<uint64_t>(kEpMaxBounceBytes)) {
        native_mtk_usb_stats[13] = static_cast<int32_t>(kIOReturnMessageTooLarge);
        return kIOReturnMessageTooLarge;
    }
    const uint32_t len = static_cast<uint32_t>(ioData->requestedLength);
    uint32_t cap = 0u;
    uint8_t *buf = ensureBounceBuf(epAddr, len, &cap);
    if (!buf || len > cap) {
        native_mtk_usb_stats[13] = static_cast<int32_t>(kIOReturnNoMemory);
        return kIOReturnNoMemory;
    }
    if (isIn && len > 0u) {
        if (!ioData->memory) {
            native_mtk_usb_stats[13] = static_cast<int32_t>(kIOReturnBadArgument);
            return kIOReturnBadArgument;
        }
        const IOByteCount copied = ioData->memory->readBytes(0u, buf, len);
        if (copied != len) {
            native_mtk_usb_stats[13] = static_cast<int32_t>(kIOReturnVMError);
            return kIOReturnVMError;
        }
    }

    if (!mtk_musb_submit_io(&hwOps, &hw, epAddr, buf, len, false, ioData, &hwCb)) {
        native_mtk_usb_stats[13] = static_cast<int32_t>(kIOReturnBusy);
        return kIOReturnBusy;
    }
    return kIOReturnSuccess;
}

void NativeMtkUsbController::notifyVbusChange(bool connected) {
    if (cableConnected == connected) {
        return;
    }
    cableConnected = connected;
    native_mtk_usb_stats[14] = native_mtk_usb_stats[14] + 1;
    syncStats();
    if (connected) {
        handleUSBCableConnect();
    } else {
        handleUSBCableDisconnect();
    }
}

void NativeMtkUsbController::serviceHardware() {
    if (!hw.initialized) {
        return;
    }
    const int32_t extHint = __atomic_load_n(&gExternalVbusHint, __ATOMIC_ACQUIRE);
    if (extHint >= 0) {
        const bool wanted = (extHint != 0);
        if (wanted != cableConnected) {
            notifyVbusChange(wanted);
        }
    }
    if (hw.on_bus) {
        for (unsigned iter = 0u; iter < 8u; ++iter) {
            if (!mtk_musb_handle_irq(&hwOps, &hw, &hwCb)) {
                break;
            }
        }
        syncStats();
    }
}

void NativeMtkUsbController::pollTimerFired(OSObject *owner, IOTimerEventSource *sender) {
    NativeMtkUsbController *self = OSDynamicCast(NativeMtkUsbController, owner);
    if (!self || __atomic_load_n(&self->running, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    native_mtk_usb_stats[15] = native_mtk_usb_stats[15] + 1;
    self->serviceHardware();
    if (sender && __atomic_load_n(&self->running, __ATOMIC_ACQUIRE) != 0u) {
        sender->setTimeoutMS(self->hw.on_bus ? kActivePollMs : kIdlePollMs);
    }
}

void NativeMtkUsbController::cbOnReset(void *ctx, int32_t speed) {
    NativeMtkUsbController *self = static_cast<NativeMtkUsbController *>(ctx);
    if (IOUSBDeviceControlRequest *cr = self->controllerControlRequest()) {
        (void)native_mtk_usb_ctrl_abort(cr);
    }
    self->handleUSBReset();
    self->handleUSBConnectionDone(speed);
}

void NativeMtkUsbController::cbOnSuspend(void *ctx) {
    static_cast<NativeMtkUsbController *>(ctx)->handleUSBSuspend();
}

void NativeMtkUsbController::cbOnResume(void *ctx) {
    static_cast<NativeMtkUsbController *>(ctx)->handleUSBResume();
}

void NativeMtkUsbController::cbOnDisconnect(void *ctx) {
    static_cast<NativeMtkUsbController *>(ctx)->handleUSBCableDisconnect();
}

void NativeMtkUsbController::cbOnSetup(void *ctx, const uint8_t setup[8]) {
    NativeMtkUsbController *self = static_cast<NativeMtkUsbController *>(ctx);
    if (self->diagEnabled) {
        IOLog("NativeMtkUsb: SETUP %02x %02x %02x%02x %02x%02x %02x%02x\n",
              setup[0], setup[1], setup[3], setup[2], setup[5], setup[4], setup[7], setup[6]);
    }
    if (IOUSBDeviceControlRequest *cr = self->controllerControlRequest()) {
        (void)native_mtk_usb_ctrl_input_setup(cr, setup);
    }
}

void NativeMtkUsbController::cbOnEp0OutData(void *ctx, const uint8_t *data, uint32_t len) {
    NativeMtkUsbController *self = static_cast<NativeMtkUsbController *>(ctx);
    if (IOUSBDeviceControlRequest *cr = self->controllerControlRequest()) {
        (void)native_mtk_usb_ctrl_input_data(cr, data, len);
    }
}

void NativeMtkUsbController::cbOnXferComplete(void *ctx, uint8_t epAddr, void *cookie,
                                              int32_t status, uint32_t actualLen) {
    NativeMtkUsbController *self = static_cast<NativeMtkUsbController *>(ctx);
    IOUSBDeviceIOData *ioData = static_cast<IOUSBDeviceIOData *>(cookie);
    if (!ioData) {
        return;
    }
    IOReturn ioStatus = mapHwStatus(status);
    const bool isIn = (epAddr & 0x80u) != 0u;
    if (!isIn && actualLen > 0u && ioData->memory) {
        uint32_t cap = 0u;
        uint8_t *buf = self->bounceBufFor(epAddr, &cap);
        const uint32_t toWrite = (actualLen <= cap) ? actualLen : cap;
        if (buf && toWrite > 0u) {
            const IOByteCount written = ioData->memory->writeBytes(0u, buf, toWrite);
            if (written != toWrite) {
                ioStatus = kIOReturnVMError;
            }
        }
    }
    ioData->status = ioStatus;
    ioData->actualLength = actualLen;
    native_mtk_usb_complete_io(self, ioData);
}

// Late MetaClass registration against prelinked com.apple.iokit.IOUSBDeviceFamily.
// __DATA,__mod_init_func is stripped and __GLOBAL__sub_I_NativeMtkUsb.cpp is
// globalized by scripts/build-native-mtk-usb.py.
static const OSMetaClass *gOriginalIOUSBDeviceControllerClass = nullptr;

extern "C" void native_mtk_usb_set_super_metaclass(const OSMetaClass *mc) {
    gOriginalIOUSBDeviceControllerClass = mc;
}

extern "C" IOService *native_mtk_usb_allocate(void) {
    return OSDynamicCast(IOService, OSMetaClass::allocClassWithName("NativeMtkUsbController"));
}

extern "C" void native_mtk_usb_vbus(int connected) {
    __atomic_store_n(&gExternalVbusHint, connected ? 1 : 0, __ATOMIC_RELEASE);
}

NativeMtkUsbController::MetaClass NativeMtkUsbController::gMetaClass;
const OSMetaClass *const NativeMtkUsbController::metaClass = &NativeMtkUsbController::gMetaClass;
NativeMtkUsbController::NativeMtkUsbController(const OSMetaClass *meta)
    : IOUSBDeviceController(meta) {}
NativeMtkUsbController::~NativeMtkUsbController() {}
const OSMetaClass *NativeMtkUsbController::getMetaClass() const { return &gMetaClass; }
NativeMtkUsbController::MetaClass::MetaClass()
    : OSMetaClass("NativeMtkUsbController", gOriginalIOUSBDeviceControllerClass,
                  sizeof(NativeMtkUsbController)) {}
OSDefineDefaultStructors(NativeMtkUsbController, IOUSBDeviceController)
