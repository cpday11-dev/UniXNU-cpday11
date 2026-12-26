// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789) Ilitek IL79505A TDDI v3 I2C touchscreen
// IOHIDDevice driver for UniXNU (iPadOS 17.7.11 21H461, arm64, 4 KiB pages).
//
// Hardware topology (verified against nura/mtk_g99-mainline CPDAY11 DTS):
//   - Bus: I2C0 @ 0x11e00000 (mt_i2c_regs_v3), APDMA @ 0x10217080 (36-bit)
//   - Clocks: imp_iic_wrap_w @ 0x11e02000 bit 0, infracfg_ao @ 0x10001000
//   - Slave: 0x41 (7-bit), TDDI v3 autonomous firmware in panel flash
//   - IRQ: GPIO9 (pio @ 0x10005000 DIN0 bit 9, active-low)
//   - Reset: GPIO152 (NEVER pulsed on probe to keep the live DSI panel intact)
//
// Boot arguments:
//   ilitek-touch=0       Disable driver completely (default: 1)
//   ilitek-poll-ms=N     Workloop poll period in ms, 4..50 (default: 8 -> 125 Hz)
//   ilitek-int-gate=1    Optional GPIO9 low-level gate before I2C reads (default: 0;
//                        GPIO9 is falling-edge pulsed on CPDAY11 so unconditional
//                        polling avoids missing initial tap pulses)
//   ilitek-query-info=0  Skip non-destructive TP_INFO / PANEL_INFO queries (default: 1)

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "OriginalHidDeviceABI.h"
#include "IlitekProtocol.h"
#include "MtkI2cV3.h"

extern "C" void flush_dcache64(addr64_t addr, unsigned count, int phys);

// Diagnostic stage & counters (observable from boot logs or debugger).
//   0 not started          3 clocks ungated + I2C0 initialized
//   1 disabled by bootarg  4 panel/TP info queried (or defaults applied)
//   2 MMIO + DMA mapped    5 timer running + HID service registered
extern "C" volatile uint32_t native_ilitek_stage = 0;
extern "C" volatile uint32_t native_ilitek_packets = 0;
extern "C" volatile uint32_t native_ilitek_reports = 0;
extern "C" volatile uint32_t native_ilitek_i2c_errors = 0;
extern "C" volatile uint32_t native_ilitek_csum_errors = 0;
extern "C" volatile uint32_t native_ilitek_contacts_down = 0;

namespace {

static constexpr uint32_t kDefaultPollMs = 8u;       // ~125 Hz
static constexpr uint32_t kMinPollMs = 4u;
static constexpr uint32_t kMaxPollMs = 50u;
static constexpr uint32_t kI2cTimeoutUs = 10000u;    // 10 ms bounded wait
static constexpr uint32_t kErrorReleaseThreshold = 8u;
static constexpr uint32_t kDmaBounceBytes = 4096u;

static void ilitekDelayUs(uint32_t us) {
    IODelay(us);
}

static uint64_t ilitekNowUs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

static IOMemoryMap *mapMmioWindow(uint64_t phys, uint64_t length) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, length);
    if (!mem) {
        return nullptr;
    }
    IOMemoryMap *map = mem->map(kIOMapInhibitCache);
    mem->release();
    return map;
}

}  // namespace

class NativeIlitekTouch : public IOHIDDevice {
    OSDeclareDefaultStructors(NativeIlitekTouch)

private:
    IOMemoryMap *i2cMap = nullptr;
    IOMemoryMap *dmaMap = nullptr;
    IOMemoryMap *impWrapMap = nullptr;
    IOMemoryMap *topckgenMap = nullptr;
    IOMemoryMap *infraAoMap = nullptr;
    IOMemoryMap *pioMap = nullptr;

    IOBufferMemoryDescriptor *dmaBounceDesc = nullptr;
    bool dmaBouncePrepared = false;
    uint8_t *dmaBounceVirt = nullptr;
    uint64_t dmaBouncePhys = 0;

    IOBufferMemoryDescriptor *reportDesc = nullptr;
    uint8_t *reportBuf = nullptr;

    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *pollTimer = nullptr;

    mtk_i2c_v3::Controller bus;
    native_ilitek::IlitekPanelConfig panelCfg;
    native_ilitek::IlitekContactTracker tracker;

    uint32_t pollPeriodMs = kDefaultPollMs;
    bool intGateEnabled = false;
    volatile uint32_t running = 0u;

    void releaseResources();
    bool mapHardware();
    int i2cWrite(const uint8_t *tx, uint16_t len);
    int i2cRead(uint8_t *rx, uint16_t len);
    void queryPanelInfo();
    void emitHidReport(const native_ilitek::IlitekHidReport &rep);
    void pollOnce();
    static IOReturn stopOnWorkLoop(OSObject *owner, void *arg0, void *arg1,
                                   void *arg2, void *arg3);
    static void pollTimerFired(OSObject *owner, IOTimerEventSource *sender);

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    OSString *newTransportString() const override;
    OSString *newProductString() const override;
    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override;
};

OSDefineMetaClassAndStructors(NativeIlitekTouch, IOHIDDevice)

// Deferred instantiation factory for callers invoked after prelinked IOHIDFamily
// has constructed IOHIDDevice::gMetaClass and run __GLOBAL__sub_I_NativeIlitekTouch.cpp.
extern "C" IOService *native_ilitek_touch_allocate(void) {
    NativeIlitekTouch *device = new NativeIlitekTouch;
    if (!device) {
        return nullptr;
    }
    if (!device->init()) {
        device->release();
        return nullptr;
    }
    return device;
}

OSString *NativeIlitekTouch::newTransportString() const {
    return OSString::withCString("I2C");
}

OSString *NativeIlitekTouch::newProductString() const {
    return OSString::withCString("Coolpad CPDAY11 IL79505A Touch");
}

IOReturn NativeIlitekTouch::newReportDescriptor(IOMemoryDescriptor **descriptor) const {
    if (!descriptor) {
        return kIOReturnBadArgument;
    }
    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::withBytes(
        native_ilitek::kIlitekHidReportDescriptor,
        sizeof(native_ilitek::kIlitekHidReportDescriptor),
        kIODirectionNone);
    if (!buf) {
        return kIOReturnNoMemory;
    }
    *descriptor = buf;
    return kIOReturnSuccess;
}

bool NativeIlitekTouch::mapHardware() {
    i2cMap = mapMmioWindow(mtk_i2c_v3::kI2c0PhysBase, mtk_i2c_v3::kI2c0PhysSize);
    dmaMap = mapMmioWindow(mtk_i2c_v3::kApdmaPagePhysBase, mtk_i2c_v3::kApdmaPagePhysSize);
    impWrapMap = mapMmioWindow(mtk_i2c_v3::kImpIicWrapWPhys, mtk_i2c_v3::kImpIicWrapWSize);
    topckgenMap = mapMmioWindow(mtk_i2c_v3::kTopckgenPhys, mtk_i2c_v3::kTopckgenSize);
    infraAoMap = mapMmioWindow(mtk_i2c_v3::kInfraAoPhys, mtk_i2c_v3::kInfraAoSize);
    pioMap = mapMmioWindow(mtk_i2c_v3::kPioPhysBase, mtk_i2c_v3::kPioPhysSize);

    if (!i2cMap || !dmaMap || !impWrapMap || !infraAoMap) {
        return false;
    }

    dmaBounceDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
        kDmaBounceBytes,
        mtk_i2c_v3::kMaxDmaPhysAddr);
    if (!dmaBounceDesc) {
        return false;
    }
    if (dmaBounceDesc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        return false;
    }
    dmaBouncePrepared = true;
    dmaBounceVirt = static_cast<uint8_t *>(dmaBounceDesc->getBytesNoCopy());
    dmaBouncePhys = static_cast<uint64_t>(dmaBounceDesc->getPhysicalAddress());
    if (!dmaBounceVirt || dmaBouncePhys == 0u ||
        dmaBouncePhys + kDmaBounceBytes - 1ULL > mtk_i2c_v3::kMaxDmaPhysAddr) {
        return false;
    }
    memset(dmaBounceVirt, 0, kDmaBounceBytes);

    reportDesc = IOBufferMemoryDescriptor::withCapacity(
        sizeof(native_ilitek::IlitekHidReport), kIODirectionOut, true);
    if (!reportDesc) {
        return false;
    }
    reportDesc->setLength(sizeof(native_ilitek::IlitekHidReport));
    reportBuf = static_cast<uint8_t *>(reportDesc->getBytesNoCopy());
    if (!reportBuf) {
        return false;
    }
    memset(reportBuf, 0, sizeof(native_ilitek::IlitekHidReport));

    bus.i2c = reinterpret_cast<volatile uint8_t *>(i2cMap->getVirtualAddress());
    bus.dma = reinterpret_cast<volatile uint8_t *>(dmaMap->getVirtualAddress()) +
              mtk_i2c_v3::kApdmaI2c0Offset;
    bus.impWrap = reinterpret_cast<volatile uint8_t *>(impWrapMap->getVirtualAddress());
    bus.topckgen = topckgenMap
        ? reinterpret_cast<volatile uint8_t *>(topckgenMap->getVirtualAddress())
        : nullptr;
    bus.infraAo = reinterpret_cast<volatile uint8_t *>(infraAoMap->getVirtualAddress());
    bus.pio = pioMap ? reinterpret_cast<volatile uint8_t *>(pioMap->getVirtualAddress()) : nullptr;
    bus.delayUs = ilitekDelayUs;
    bus.nowUs = ilitekNowUs;
    return true;
}

int NativeIlitekTouch::i2cWrite(const uint8_t *tx, uint16_t len) {
    if (!tx || len == 0u || len > mtk_i2c_v3::kMaxTransferBytes) {
        return -22;
    }
    memcpy(dmaBounceVirt, tx, len);
    flush_dcache64(reinterpret_cast<addr64_t>(dmaBounceVirt), len, 0);
    return bus.transferDma(native_ilitek::kIlitekI2cAddr, false, dmaBouncePhys, len, kI2cTimeoutUs);
}

int NativeIlitekTouch::i2cRead(uint8_t *rx, uint16_t len) {
    if (!rx || len == 0u || len > mtk_i2c_v3::kMaxTransferBytes) {
        return -22;
    }
    memset(dmaBounceVirt, 0, len);
    flush_dcache64(reinterpret_cast<addr64_t>(dmaBounceVirt), len, 0);
    const int rc = bus.transferDma(native_ilitek::kIlitekI2cAddr, true, dmaBouncePhys, len, kI2cTimeoutUs);
    flush_dcache64(reinterpret_cast<addr64_t>(dmaBounceVirt), len, 0);
    if (rc == 0) {
        memcpy(rx, dmaBounceVirt, len);
    }
    return rc;
}

void NativeIlitekTouch::queryPanelInfo() {
    uint8_t preTp[2] = {native_ilitek::kIlitekCmdPre, native_ilitek::kIlitekCmdGetTpRes};
    uint8_t cmdTp = native_ilitek::kIlitekCmdGetTpRes;
    uint8_t tpOut[16];
    memset(tpOut, 0, sizeof(tpOut));
    if (i2cWrite(preTp, sizeof(preTp)) == 0) {
        IOSleep(10);
        if (i2cWrite(&cmdTp, 1u) == 0) {
            IOSleep(10);
            if (i2cRead(tpOut, sizeof(tpOut)) == 0) {
                native_ilitek::ilitek_parse_tp_info(tpOut, &panelCfg);
            }
        }
    }

    uint8_t cmdPanel = native_ilitek::kIlitekCmdGetPanelInfo;
    uint8_t panelOut[8];
    for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
        memset(panelOut, 0, sizeof(panelOut));
        if (i2cWrite(&cmdPanel, 1u) == 0) {
            IOSleep(10);
            if (i2cRead(panelOut, sizeof(panelOut)) == 0 &&
                native_ilitek::ilitek_parse_panel_info(panelOut, &panelCfg)) {
                break;
            }
        }
        IOSleep(10);
    }

    IOLog("NativeIlitekTouch: panel=%ux%u raw=[%u..%u]x[%u..%u] max_tp=%u trans_xy=%u\n",
          panelCfg.displayWidth, panelCfg.displayHeight,
          panelCfg.rawMinX, panelCfg.rawMaxX,
          panelCfg.rawMinY, panelCfg.rawMaxY,
          panelCfg.maxPoints, panelCfg.transXy);
}

void NativeIlitekTouch::emitHidReport(const native_ilitek::IlitekHidReport &rep) {
    if (!reportDesc || !reportBuf) {
        return;
    }
    memcpy(reportBuf, &rep, sizeof(rep));
    reportDesc->setLength(sizeof(rep));
    const IOReturn ret = handleReport(reportDesc, 0u /* kIOHIDReportTypeInput */, 0u);
    if (ret == kIOReturnSuccess) {
        __atomic_fetch_add(&native_ilitek_reports, 1u, __ATOMIC_RELAXED);
    }
}

void NativeIlitekTouch::pollOnce() {
    if (__atomic_load_n(&running, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    // When GPIO9 INT gating is enabled, only read I2C if INT is asserted low
    // OR contacts are currently held down (so a finger lift is never missed).
    if (intGateEnabled && tracker.prevActiveMask == 0u && !bus.isTouchIntLow()) {
        return;
    }

    uint8_t pkt[native_ilitek::kIlitekDemoLen5B];
    const int rc = i2cRead(pkt, static_cast<uint16_t>(sizeof(pkt)));
    if (rc != 0) {
        __atomic_fetch_add(&native_ilitek_i2c_errors, 1u, __ATOMIC_RELAXED);
        tracker.consecutiveErrors++;
        if (tracker.consecutiveErrors >= kErrorReleaseThreshold) {
            native_ilitek::IlitekHidReport liftRep;
            if (native_ilitek::ilitek_tracker_release_all(&tracker, &liftRep)) {
                native_ilitek_contacts_down = 0u;
                emitHidReport(liftRep);
            }
        }
        return;
    }

    native_ilitek::IlitekTouchFrame frame;
    const native_ilitek::IlitekPacketStatus st =
        native_ilitek::ilitek_decode_packet(pkt, sizeof(pkt), &panelCfg, &frame);
    if (st == native_ilitek::kIlitekPktBadCsum) {
        __atomic_fetch_add(&native_ilitek_csum_errors, 1u, __ATOMIC_RELAXED);
        return;
    }
    if (st != native_ilitek::kIlitekPktOk) {
        return;
    }

    __atomic_fetch_add(&native_ilitek_packets, 1u, __ATOMIC_RELAXED);
    native_ilitek_contacts_down = frame.activeCount;

    native_ilitek::IlitekHidReport rep;
    if (native_ilitek::ilitek_tracker_update(&tracker, &frame, &rep)) {
        emitHidReport(rep);
    }
}

IOReturn NativeIlitekTouch::stopOnWorkLoop(OSObject *owner, void *, void *, void *, void *) {
    NativeIlitekTouch *self = OSDynamicCast(NativeIlitekTouch, owner);
    if (!self) {
        return kIOReturnBadArgument;
    }
    __atomic_store_n(&self->running, 0u, __ATOMIC_RELEASE);
    if (self->pollTimer) {
        self->pollTimer->cancelTimeout();
        self->pollTimer->disable();
    }
    native_ilitek::IlitekHidReport liftRep;
    if (native_ilitek::ilitek_tracker_release_all(&self->tracker, &liftRep)) {
        native_ilitek_contacts_down = 0u;
        self->emitHidReport(liftRep);
    }
    return kIOReturnSuccess;
}

void NativeIlitekTouch::pollTimerFired(OSObject *owner, IOTimerEventSource *sender) {
    NativeIlitekTouch *self = OSDynamicCast(NativeIlitekTouch, owner);
    if (!self || __atomic_load_n(&self->running, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    self->pollOnce();
    if (sender && __atomic_load_n(&self->running, __ATOMIC_ACQUIRE) != 0u) {
        sender->setTimeoutMS(self->pollPeriodMs);
    }
}

bool NativeIlitekTouch::start(IOService *provider) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("ilitek-touch", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_ilitek_stage = 1u;
        return false;
    }

    uint32_t pollMs = kDefaultPollMs;
    if (PE_parse_boot_argn("ilitek-poll-ms", &pollMs, sizeof(pollMs))) {
        if (pollMs < kMinPollMs) pollMs = kMinPollMs;
        if (pollMs > kMaxPollMs) pollMs = kMaxPollMs;
    }
    pollPeriodMs = pollMs;

    uint32_t intGate = 0u;
    PE_parse_boot_argn("ilitek-int-gate", &intGate, sizeof(intGate));
    intGateEnabled = (intGate != 0u);

    uint32_t doQuery = 1u;
    PE_parse_boot_argn("ilitek-query-info", &doQuery, sizeof(doQuery));

    native_ilitek::ilitek_panel_config_default(&panelCfg);
    native_ilitek::ilitek_tracker_reset(&tracker);

    if (!mapHardware()) {
        IOLog("NativeIlitekTouch: failed to map MT6789 I2C0/APDMA/DMA bounce memory\n");
        releaseResources();
        return false;
    }
    native_ilitek_stage = 2u;

    bus.ungateClocks();
    bus.captureTiming();
    bus.resetHw();
    native_ilitek_stage = 3u;

    if (doQuery != 0u) {
        queryPanelInfo();
    }
    native_ilitek_stage = 4u;

    setProperty("PrimaryUsagePage", 0x0Du, 32u);
    setProperty("PrimaryUsage", 0x04u, 32u);
    setProperty("VendorID", 0x222Au, 32u);   // ILITEK USB/I2C VID
    setProperty("ProductID", 0x7950u, 32u);  // IL79505A
    setProperty("Built-In", true);

    if (!IOHIDDevice::start(provider)) {
        IOLog("NativeIlitekTouch: IOHIDDevice::start failed\n");
        releaseResources();
        return false;
    }

    workLoop = IOWorkLoop::workLoop();
    if (!workLoop) {
        IOHIDDevice::stop(provider);
        releaseResources();
        return false;
    }
    pollTimer = IOTimerEventSource::timerEventSource(this, &NativeIlitekTouch::pollTimerFired);
    if (!pollTimer || workLoop->addEventSource(pollTimer) != kIOReturnSuccess) {
        IOHIDDevice::stop(provider);
        releaseResources();
        return false;
    }

    __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
    pollTimer->setTimeoutMS(pollPeriodMs);
    native_ilitek_stage = 5u;
    IOLog("NativeIlitekTouch: started (poll=%ums int_gate=%u)\n",
          pollPeriodMs, intGateEnabled ? 1u : 0u);
    return true;
}

void NativeIlitekTouch::stop(IOService *provider) {
    if (workLoop) {
        workLoop->runAction(&NativeIlitekTouch::stopOnWorkLoop, this);
    } else {
        __atomic_store_n(&running, 0u, __ATOMIC_RELEASE);
    }
    IOHIDDevice::stop(provider);
    releaseResources();
}

void NativeIlitekTouch::free() {
    releaseResources();
    IOHIDDevice::free();
}

void NativeIlitekTouch::releaseResources() {
    __atomic_store_n(&running, 0u, __ATOMIC_RELEASE);
    if (pollTimer) {
        if (workLoop) {
            workLoop->runAction(&NativeIlitekTouch::stopOnWorkLoop, this);
            workLoop->removeEventSource(pollTimer);
        } else {
            pollTimer->cancelTimeout();
            pollTimer->disable();
        }
        OSSafeReleaseNULL(pollTimer);
    }
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(reportDesc);
    reportBuf = nullptr;
    if (dmaBounceDesc) {
        if (dmaBouncePrepared) {
            dmaBounceDesc->complete(kIODirectionInOut);
            dmaBouncePrepared = false;
        }
        OSSafeReleaseNULL(dmaBounceDesc);
    }
    dmaBounceVirt = nullptr;
    dmaBouncePhys = 0u;
    OSSafeReleaseNULL(pioMap);
    OSSafeReleaseNULL(infraAoMap);
    OSSafeReleaseNULL(topckgenMap);
    OSSafeReleaseNULL(impWrapMap);
    OSSafeReleaseNULL(dmaMap);
    OSSafeReleaseNULL(i2cMap);
    bus = mtk_i2c_v3::Controller{};
}
