// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789) Ilitek IL79505A TDDI v3 I2C touchscreen
// + physical Consumer Control buttons (Action Key->Home, Power, Vol+, Vol-)
// IOHIDDevice driver for UniXNU (iPadOS 17.7.11 21H461, arm64, 4 KiB pages).
//
// Hardware topology (verified against nura/mtk_g99-mainline & Mu-Silicium):
//   - Bus: I2C0 @ 0x11e00000 (mt_i2c_regs_v3), APDMA @ 0x10217080 (36-bit)
//   - Clocks: topckgen @ 0x10000000, infracfg_ao @ 0x10001000, imp_iic_wrap_w @ 0x11e02000
//   - Pinmux/IOCFG: pio @ 0x10005000, iocfg_lm @ 0x11e20000 (GPIO130/131 SCL0/SDA0),
//                   iocfg_rt @ 0x11ea0000 (GPIO9 IRQ), iocfg_bl @ 0x11e60000 (GPIO43 Action)
//   - EINT: eint @ 0x1000b000 (EINT9 falling-edge hardware latch)
//   - Buttons: Action Key (GPIO43 -> Menu/Home), VolUp (keypad @ 0x10010000 KP_MEM1 b0),
//              Power/VolDown (MT6358 TOPSTATUS via pwrap @ 0x10026000 SWINF2)
//   - Slave: 0x41 (7-bit), TDDI v3 autonomous firmware in panel flash
//   - Reset: GPIO152 driven HIGH (never pulsed low); DSI panel RESX (GPIO85) untouched
//
// iPadOS 17 (21H461) HID stack integration:
//   - Transport="FIFO" + HIDDefaultBehavior=true + Consumer Control (0x0C/0x01)
//     matches in-kernel IOHIDEventDriver ("Peppy Touch Display") immediately under dk=0.
//   - Built-In=true, DisplayIntegrated=true, DigitizerCollectionDispatch=true,
//     PrimaryUsagePage=0x0D, PrimaryUsage=0x04 published on device, IOHIDInterface,
//     and matched IOHIDEventDriver for backboardd BKHIDDirectTouchEventProcessor.
//   - Wraps our matched IOHIDEventDriver's dispatchEvent (slot 198, IOHIDFamily-2031.120.4)
//     to tag edge-originating contacts with kIOHIDDigitizerEventFromEdgeTip (0x800) so
//     native "Swipe up to open" (home-button-type=2) and Home-bar gestures trigger.
//
// Boot arguments:
//   ilitek-touch=0       Disable driver completely (default: 1)
//   ilitek-poll-ms=N     Workloop poll period in ms, 4..50 (default: 8 -> 125 Hz)
//   ilitek-eint-latch=0  Disable EINT9 falling-edge gate and poll I2C unconditionally (default: 1)
//   ilitek-edge=0        Disable FromEdgeTip (0x800) slot-198 wrapper (default: 1)
//   ilitek-query-info=0  Skip non-destructive TP_INFO / PANEL_INFO queries (default: 1)
//   ilitek-buttons=0     Disable physical Consumer Control button polling (default: 1)

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "OriginalHidDeviceABI.h"
#include "IlitekProtocol.h"
#include "MtkI2cV3.h"

extern "C" void flush_dcache64(addr64_t addr, unsigned count, int phys);

// Diagnostic stage & counters (observable from boot logs or debugger).
//   0 not started          3 pins + clocks + EINT9 + I2C0 initialized
//   1 disabled by bootarg  4 panel/TP info queried (or defaults applied)
//   2 MMIO + DMA mapped    5 timer running + HID service registered
extern "C" volatile uint32_t native_ilitek_stage = 0;
extern "C" volatile uint32_t native_ilitek_packets = 0;
extern "C" volatile uint32_t native_ilitek_reports = 0;
extern "C" volatile uint32_t native_ilitek_button_reports = 0;
extern "C" volatile uint32_t native_ilitek_i2c_errors = 0;
extern "C" volatile uint32_t native_ilitek_csum_errors = 0;
extern "C" volatile uint32_t native_ilitek_contacts_down = 0;
extern "C" volatile uint32_t native_ilitek_edge_stats[4] = {0, 0, 0, 0};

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

// Edge-originating contact tagging for iPadOS 17.7.11 (IOHIDFamily-2031.120.4,
// arm64 non-PAC). Matches upstream UniXNU ShengHidInput/NativeHidInput.cpp:
// clones our matched IOHIDEventDriver's 256-slot vtable and wraps slot 198
// (IOHIDEventService::dispatchEvent) so contacts starting within ~3 mm of any
// panel edge carry kIOHIDDigitizerEventFromEdgeTip (0x800) for their lifetime.
namespace edge_hook {

static constexpr unsigned kVtableSlots = 256u;
static constexpr unsigned kSlotDispatch = 198u;
static constexpr unsigned kSlotGetType = 18u;
static constexpr unsigned kSlotGetInt = 23u;
static constexpr unsigned kSlotSetInt = 24u;
static constexpr unsigned kSlotGetFixed = 25u;
static constexpr unsigned kMaxContacts = 256u;

static constexpr uint32_t kTypeDigitizer = 11u;
static constexpr uint32_t kFieldX = 0xB0000u;
static constexpr uint32_t kFieldY = 0xB0001u;
static constexpr uint32_t kFieldIndex = 0xB0005u;
static constexpr uint32_t kFieldMask = 0xB0007u;
static constexpr uint32_t kFieldTouch = 0xB0009u;
static constexpr uint32_t kMaskTouch = 2u;
static constexpr uint32_t kFromEdgeTip = 0x800u;

// ~3 mm edge band on Coolpad CPDAY11 720x1158 portrait panel in IOFixed (16.16) space.
static constexpr int32_t kEdgeX = (24 * 65536) / 720;
static constexpr int32_t kEdgeY = (36 * 65536) / 1158;

static uintptr_t gOriginalDispatch = 0u;
static bool gFromEdge[kMaxContacts];

template <typename R, typename... A>
static R callVirtual(void *object, unsigned slot, A... args) {
    uintptr_t *vt = *reinterpret_cast<uintptr_t **>(object);
    return reinterpret_cast<R (*)(void *, A...)>(vt[slot])(object, args...);
}

static bool markChild(void *child) {
    if (callVirtual<uint32_t, IOOptionBits>(child, kSlotGetType, 0u) != kTypeDigitizer) {
        return false;
    }
    const uint32_t idx =
        static_cast<uint32_t>(callVirtual<int32_t, uint32_t, IOOptionBits>(child, kSlotGetInt, kFieldIndex, 0u));
    if (idx >= kMaxContacts) {
        native_ilitek_edge_stats[3] = native_ilitek_edge_stats[3] + 1u;
        return false;
    }
    const uint32_t mask =
        static_cast<uint32_t>(callVirtual<int32_t, uint32_t, IOOptionBits>(child, kSlotGetInt, kFieldMask, 0u));
    const bool touch =
        callVirtual<int32_t, uint32_t, IOOptionBits>(child, kSlotGetInt, kFieldTouch, 0u) != 0;
    if ((mask & kMaskTouch) && touch) {
        const int32_t x = callVirtual<int32_t, uint32_t, IOOptionBits>(child, kSlotGetFixed, kFieldX, 0u);
        const int32_t y = callVirtual<int32_t, uint32_t, IOOptionBits>(child, kSlotGetFixed, kFieldY, 0u);
        gFromEdge[idx] = (x < kEdgeX) || (x > 65536 - kEdgeX) || (y < kEdgeY) || (y > 65536 - kEdgeY);
        native_ilitek_edge_stats[1] = native_ilitek_edge_stats[1] + 1u;
        if (gFromEdge[idx]) {
            native_ilitek_edge_stats[2] = native_ilitek_edge_stats[2] + 1u;
        }
    }
    const bool edged = gFromEdge[idx];
    if (edged) {
        callVirtual<void, uint32_t, int32_t, IOOptionBits>(
            child, kSlotSetInt, kFieldMask, static_cast<int32_t>(mask | kFromEdgeTip), 0u);
    }
    if (!touch && (mask & kMaskTouch)) {
        gFromEdge[idx] = false;
    }
    return edged;
}

static void wrappedDispatch(IOService *self, OSObject *event, IOOptionBits options) {
    if (event && callVirtual<uint32_t, IOOptionBits>(event, kSlotGetType, 0u) == kTypeDigitizer) {
        OSArray *children = *reinterpret_cast<OSArray **>(reinterpret_cast<uint8_t *>(event) + 24u);
        if (children && OSDynamicCast(OSArray, children) && children->getCount()) {
            bool any = false;
            for (unsigned i = 0u; i < children->getCount(); ++i) {
                OSObject *child = children->getObject(i);
                if (child && child->metaCast("IOHIDEvent")) {
                    any |= markChild(child);
                } else {
                    native_ilitek_edge_stats[3] = native_ilitek_edge_stats[3] + 1u;
                }
            }
            if (any) {
                const uint32_t mask = static_cast<uint32_t>(
                    callVirtual<int32_t, uint32_t, IOOptionBits>(event, kSlotGetInt, kFieldMask, 0u));
                callVirtual<void, uint32_t, int32_t, IOOptionBits>(
                    event, kSlotSetInt, kFieldMask, static_cast<int32_t>(mask | kFromEdgeTip), 0u);
            }
        } else if (!children) {
            markChild(event);
        }
    }
    reinterpret_cast<void (*)(IOService *, OSObject *, IOOptionBits)>(gOriginalDispatch)(
        self, event, options);
}

static bool install(IORegistryEntry *driver) {
#if __has_feature(ptrauth_calls)
    (void)driver;
    return false;
#else
    if (!driver) {
        return false;
    }
    if (gOriginalDispatch) {
        return true;
    }
    const OSMetaClass *meta = driver->getMetaClass();
    const char *cls = meta ? meta->getClassName() : nullptr;
    if (!cls || strcmp(cls, "IOHIDEventDriver") != 0) {
        return false;
    }
    uintptr_t *table = *reinterpret_cast<uintptr_t **>(driver);
    if (!table || !table[kSlotDispatch]) {
        return false;
    }
    uintptr_t *copy = static_cast<uintptr_t *>(IOMallocData(kVtableSlots * sizeof(uintptr_t)));
    if (!copy) {
        return false;
    }
    memcpy(copy, table, kVtableSlots * sizeof(uintptr_t));
    gOriginalDispatch = copy[kSlotDispatch];
    copy[kSlotDispatch] = reinterpret_cast<uintptr_t>(&wrappedDispatch);
    __asm__ volatile("dmb ish" ::: "memory");
    *reinterpret_cast<uintptr_t **>(driver) = copy;
    native_ilitek_edge_stats[0] = 1u;
    return true;
#endif
}

}  // namespace edge_hook

static IORegistryEntry *findEventDriver(IORegistryEntry *parent, unsigned depth) {
    if (!parent || depth == 0u) {
        return nullptr;
    }
    OSIterator *it = parent->getChildIterator(gIOServicePlane);
    if (!it) {
        return nullptr;
    }
    IORegistryEntry *found = nullptr;
    while (OSObject *child = it->getNextObject()) {
        IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, child);
        if (!entry) {
            continue;
        }
        if (entry->metaCast("IOHIDEventDriver")) {
            found = entry;
            break;
        }
        found = findEventDriver(entry, depth - 1u);
        if (found) {
            break;
        }
    }
    it->release();
    return found;
}

static bool hasDigitizerPair(IORegistryEntry *entry) {
    OSObject *pageVal = entry->copyProperty("PrimaryUsagePage");
    OSObject *usageVal = entry->copyProperty("PrimaryUsage");
    OSNumber *page = OSDynamicCast(OSNumber, pageVal);
    OSNumber *usage = OSDynamicCast(OSNumber, usageVal);
    const bool ok = page && usage &&
                    page->unsigned32BitValue() == 0x0Du &&
                    usage->unsigned32BitValue() == 0x04u;
    OSSafeReleaseNULL(usageVal);
    OSSafeReleaseNULL(pageVal);
    return ok;
}

static void publishDigitizerClassification(IORegistryEntry *driver) {
    driver->setProperty("Built-In", kOSBooleanTrue);
    driver->setProperty("DisplayIntegrated", kOSBooleanTrue);
    driver->setProperty("DigitizerCollectionDispatch", kOSBooleanTrue);
    driver->setProperty("PrimaryUsagePage", 0x0Du, 32u);
    driver->setProperty("PrimaryUsage", 0x04u, 32u);
    if (IORegistryEntry *iface = driver->getParentEntry(gIOServicePlane)) {
        iface->setProperty("Built-In", kOSBooleanTrue);
        iface->setProperty("DisplayIntegrated", kOSBooleanTrue);
        iface->setProperty("DigitizerCollectionDispatch", kOSBooleanTrue);
        iface->setProperty("PrimaryUsagePage", 0x0Du, 32u);
        iface->setProperty("PrimaryUsage", 0x04u, 32u);
    }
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
    IOMemoryMap *iocfgLmMap = nullptr;
    IOMemoryMap *iocfgBlMap = nullptr;
    IOMemoryMap *iocfgRtMap = nullptr;
    IOMemoryMap *eintMap = nullptr;
    IOMemoryMap *keypadMap = nullptr;
    IOMemoryMap *pwrapMap = nullptr;

    IOBufferMemoryDescriptor *dmaBounceDesc = nullptr;
    bool dmaBouncePrepared = false;
    uint8_t *dmaBounceVirt = nullptr;
    uint64_t dmaBouncePhys = 0;

    IOBufferMemoryDescriptor *reportDesc = nullptr;
    uint8_t *reportBuf = nullptr;
    IOBufferMemoryDescriptor *btnReportDesc = nullptr;
    uint8_t *btnReportBuf = nullptr;

    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *pollTimer = nullptr;

    mtk_i2c_v3::Controller bus;
    native_ilitek::IlitekPanelConfig panelCfg;
    native_ilitek::IlitekContactTracker tracker;
    native_ilitek::IlitekButtonDebouncer buttonDebouncer;

    uint32_t pollPeriodMs = kDefaultPollMs;
    bool eintLatchEnabled = true;
    bool edgeHookEnabled = true;
    bool buttonsEnabled = true;
    bool eventDriverHooked = false;
    bool loggedFirstError = false;
    bool loggedFirstPacket = false;
    bool loggedFirstButton = false;
    uint32_t pollTickCount = 0u;
    uint32_t driverVerifyTicks = 0u;
    IORegistryEntry *classifiedDriver = nullptr;
    volatile uint32_t running = 0u;

    void releaseResources();
    bool mapHardware();
    int i2cWrite(const uint8_t *tx, uint16_t len);
    int i2cRead(uint8_t *rx, uint16_t len);
    void queryPanelInfo();
    void ensureEventDriverHooked();
    void emitHidReport(const native_ilitek::IlitekHidReport &rep);
    void emitButtonReport(const native_ilitek::IlitekHidButtonReport &rep);
    void pollTouch();
    void pollButtons();
    void pollOnce();
    static IOReturn stopOnWorkLoop(OSObject *owner, void *arg0, void *arg1,
                                   void *arg2, void *arg3);
    static void pollTimerFired(OSObject *owner, IOTimerEventSource *sender);

public:
    IOWorkLoop *getWorkLoop() const override { return workLoop; }
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    OSString *newTransportString() const override;
    OSString *newProductString() const override;
    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override;
};

OSDefineMetaClassAndStructors(NativeIlitekTouch, IOHIDDevice)

// Deferred instantiation factory invoked after prelinked IOHIDFamily constructs
// IOHIDDevice::gMetaClass and runs __GLOBAL__sub_I_NativeIlitekTouch.cpp.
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

// Transport="FIFO" + Consumer Control (0x0C/0x01) matches 21H461's in-kernel
// IOHIDEventDriver ("Peppy Touch Display") immediately with zero IOMatchDefer.
OSString *NativeIlitekTouch::newTransportString() const {
    return OSString::withCString("FIFO");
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
    iocfgLmMap = mapMmioWindow(mtk_i2c_v3::kIocfgLmPhysBase, mtk_i2c_v3::kIocfgLmPhysSize);
    iocfgBlMap = mapMmioWindow(mtk_i2c_v3::kIocfgBlPhysBase, mtk_i2c_v3::kIocfgBlPhysSize);
    iocfgRtMap = mapMmioWindow(mtk_i2c_v3::kIocfgRtPhysBase, mtk_i2c_v3::kIocfgRtPhysSize);
    eintMap = mapMmioWindow(mtk_i2c_v3::kEintPhysBase, mtk_i2c_v3::kEintPhysSize);
    keypadMap = mapMmioWindow(mtk_i2c_v3::kKeypadPhysBase, mtk_i2c_v3::kKeypadPhysSize);
    pwrapMap = mapMmioWindow(mtk_i2c_v3::kPwrapPhysBase, mtk_i2c_v3::kPwrapPhysSize);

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

    btnReportDesc = IOBufferMemoryDescriptor::withCapacity(
        sizeof(native_ilitek::IlitekHidButtonReport), kIODirectionOut, true);
    if (!btnReportDesc) {
        return false;
    }
    btnReportDesc->setLength(sizeof(native_ilitek::IlitekHidButtonReport));
    btnReportBuf = static_cast<uint8_t *>(btnReportDesc->getBytesNoCopy());
    if (!btnReportBuf) {
        return false;
    }
    memset(btnReportBuf, 0, sizeof(native_ilitek::IlitekHidButtonReport));

    bus.i2c = reinterpret_cast<volatile uint8_t *>(i2cMap->getVirtualAddress());
    bus.dma = reinterpret_cast<volatile uint8_t *>(dmaMap->getVirtualAddress()) +
              mtk_i2c_v3::kApdmaI2c0Offset;
    bus.impWrap = reinterpret_cast<volatile uint8_t *>(impWrapMap->getVirtualAddress());
    bus.topckgen = topckgenMap
        ? reinterpret_cast<volatile uint8_t *>(topckgenMap->getVirtualAddress())
        : nullptr;
    bus.infraAo = reinterpret_cast<volatile uint8_t *>(infraAoMap->getVirtualAddress());
    bus.pio = pioMap ? reinterpret_cast<volatile uint8_t *>(pioMap->getVirtualAddress()) : nullptr;
    bus.iocfgLm = iocfgLmMap ? reinterpret_cast<volatile uint8_t *>(iocfgLmMap->getVirtualAddress()) : nullptr;
    bus.iocfgBl = iocfgBlMap ? reinterpret_cast<volatile uint8_t *>(iocfgBlMap->getVirtualAddress()) : nullptr;
    bus.iocfgRt = iocfgRtMap ? reinterpret_cast<volatile uint8_t *>(iocfgRtMap->getVirtualAddress()) : nullptr;
    bus.eint = eintMap ? reinterpret_cast<volatile uint8_t *>(eintMap->getVirtualAddress()) : nullptr;
    bus.keypad = keypadMap ? reinterpret_cast<volatile uint8_t *>(keypadMap->getVirtualAddress()) : nullptr;
    bus.pwrap = pwrapMap ? reinterpret_cast<volatile uint8_t *>(pwrapMap->getVirtualAddress()) : nullptr;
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
    int tpRc = i2cWrite(preTp, sizeof(preTp));
    if (tpRc == 0) {
        IOSleep(10);
        tpRc = i2cWrite(&cmdTp, 1u);
        if (tpRc == 0) {
            IOSleep(10);
            tpRc = i2cRead(tpOut, sizeof(tpOut));
            if (tpRc == 0) {
                native_ilitek::ilitek_parse_tp_info(tpOut, &panelCfg);
            }
        }
    }

    uint8_t cmdPanel = native_ilitek::kIlitekCmdGetPanelInfo;
    uint8_t panelOut[8];
    int panelRc = -1;
    for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
        memset(panelOut, 0, sizeof(panelOut));
        panelRc = i2cWrite(&cmdPanel, 1u);
        if (panelRc == 0) {
            IOSleep(10);
            panelRc = i2cRead(panelOut, sizeof(panelOut));
            if (panelRc == 0 && native_ilitek::ilitek_parse_panel_info(panelOut, &panelCfg)) {
                break;
            }
        }
        IOSleep(10);
    }

    const uint32_t clk10 = bus.topckgen ? mtk_i2c_v3::read32(bus.topckgen, mtk_i2c_v3::kTopClkCfg10) : 0u;
    const uint32_t m16 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioMode16) : 0u;
    const uint32_t d4 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioDout4) : 0u;
    const uint32_t pwrapDone = bus.pwrap ? mtk_i2c_v3::read32(bus.pwrap, mtk_i2c_v3::kPwrapInitDone2) : 0u;
    IOLog("NativeIlitekTouch: panel=%ux%u raw=[%u..%u]x[%u..%u] max_tp=%u trans_xy=%u "
          "tp_rc=%d panel_rc=%d intr=0x%x clk10=0x%x mode16=0x%x rst152=%u dma_pa=0x%llx pwrap=%u\n",
          panelCfg.displayWidth, panelCfg.displayHeight,
          panelCfg.rawMinX, panelCfg.rawMaxX,
          panelCfg.rawMinY, panelCfg.rawMaxY,
          panelCfg.maxPoints, panelCfg.transXy,
          tpRc, panelRc, bus.lastIntrStat, clk10, m16,
          (d4 & mtk_i2c_v3::kGpioTouchRstBit) ? 1u : 0u,
          static_cast<unsigned long long>(dmaBouncePhys), pwrapDone);
}

void NativeIlitekTouch::ensureEventDriverHooked() {
    if (eventDriverHooked && driverVerifyTicks >= 8u) {
        return;
    }
    IORegistryEntry *driver = findEventDriver(this, 4u);
    if (!driver) {
        return;
    }
    if (classifiedDriver != driver || !hasDigitizerPair(driver)) {
        classifiedDriver = driver;
        publishDigitizerClassification(driver);
    }
    if (!eventDriverHooked) {
        const bool hooked = edgeHookEnabled ? edge_hook::install(driver) : false;
        eventDriverHooked = true;
        driverVerifyTicks = 0u;
        IOLog("NativeIlitekTouch: IOHIDEventDriver attached (edge_hook=%u)\n", hooked ? 1u : 0u);
    } else {
        driverVerifyTicks++;
    }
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
    if (!loggedFirstPacket) {
        loggedFirstPacket = true;
        IOLog("NativeIlitekTouch: first HID touch report count=%u slot0=(f=0x%x id=%u x=%u y=%u) rc=0x%x\n",
              rep.contactCount, rep.slots[0].flags, rep.slots[0].contactId,
              rep.slots[0].x, rep.slots[0].y, static_cast<unsigned>(ret));
    }
}

void NativeIlitekTouch::emitButtonReport(const native_ilitek::IlitekHidButtonReport &rep) {
    if (!btnReportDesc || !btnReportBuf) {
        return;
    }
    memcpy(btnReportBuf, &rep, sizeof(rep));
    btnReportDesc->setLength(sizeof(rep));
    const IOReturn ret = handleReport(btnReportDesc, 0u /* kIOHIDReportTypeInput */, 0u);
    if (ret == kIOReturnSuccess) {
        __atomic_fetch_add(&native_ilitek_button_reports, 1u, __ATOMIC_RELAXED);
    }
    if (!loggedFirstButton) {
        loggedFirstButton = true;
        IOLog("NativeIlitekTouch: first HID button report mask=0x%x rc=0x%x\n",
              rep.buttons, static_cast<unsigned>(ret));
    }
}

void NativeIlitekTouch::pollTouch() {
    // If I2C has never succeeded and has failed 16+ times in a row (e.g. QEMU
    // virt without MT6789 I2C0 where unmapped MMIO may read 0), back off to
    // ~2 Hz so the workloop is never hogged by repeated 10 ms timeouts.
    if (tracker.consecutiveErrors >= 16u && native_ilitek_packets == 0u &&
        (pollTickCount & 63u) != 0u) {
        return;
    }

    // When EINT9 latch gating is enabled (default), read I2C only when EINT9
    // latched a falling edge, GPIO9 is currently low, OR contacts are held down
    // (so finger lifts are never missed even if an edge was missed).
    if (eintLatchEnabled) {
        const bool latched = bus.consumeEint9Latch();
        const bool low = bus.isTouchIntLow();
        if (!latched && !low && tracker.prevActiveMask == 0u) {
            return;
        }
    }

    uint8_t pkt[native_ilitek::kIlitekDemoLen5B];
    const int rc = i2cRead(pkt, static_cast<uint16_t>(sizeof(pkt)));
    if (rc != 0) {
        __atomic_fetch_add(&native_ilitek_i2c_errors, 1u, __ATOMIC_RELAXED);
        if (!loggedFirstError) {
            loggedFirstError = true;
            IOLog("NativeIlitekTouch: first I2C read error rc=%d intr=0x%x dbg=0x%x dma_en=0x%x\n",
                  rc, bus.lastIntrStat, bus.lastDebugStat, bus.lastDmaEn);
        }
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

void NativeIlitekTouch::pollButtons() {
    if (!buttonsEnabled) {
        return;
    }
    uint8_t validMask = 0u;
    const uint8_t rawPressed = bus.sampleButtons(&validMask);
    native_ilitek::IlitekHidButtonReport rep;
    if (native_ilitek::ilitek_button_debouncer_update(&buttonDebouncer, rawPressed, validMask, &rep)) {
        emitButtonReport(rep);
    }
}

void NativeIlitekTouch::pollOnce() {
    if (__atomic_load_n(&running, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    pollTickCount++;
    if (!eventDriverHooked || driverVerifyTicks < 8u) {
        if ((pollTickCount & 7u) == 1u) {
            ensureEventDriverHooked();
        }
    }
    pollButtons();
    pollTouch();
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
    if (self->buttonDebouncer.reportedMask != 0u) {
        native_ilitek::IlitekHidButtonReport relBtn = {
            native_ilitek::kIlitekHidButtonReportId, 0u};
        self->buttonDebouncer.reportedMask = 0u;
        self->emitButtonReport(relBtn);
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

    uint32_t eintLatch = 1u;
    PE_parse_boot_argn("ilitek-eint-latch", &eintLatch, sizeof(eintLatch));
    eintLatchEnabled = (eintLatch != 0u);

    uint32_t edgeEn = 1u;
    PE_parse_boot_argn("ilitek-edge", &edgeEn, sizeof(edgeEn));
    edgeHookEnabled = (edgeEn != 0u);

    uint32_t btnEn = 1u;
    PE_parse_boot_argn("ilitek-buttons", &btnEn, sizeof(btnEn));
    buttonsEnabled = (btnEn != 0u);

    uint32_t doQuery = 1u;
    PE_parse_boot_argn("ilitek-query-info", &doQuery, sizeof(doQuery));

    native_ilitek::ilitek_panel_config_default(&panelCfg);
    native_ilitek::ilitek_tracker_reset(&tracker);
    native_ilitek::ilitek_button_debouncer_reset(&buttonDebouncer);

    if (!mapHardware()) {
        IOLog("NativeIlitekTouch: failed to map MT6789 I2C0/APDMA/DMA bounce memory\n");
        releaseResources();
        return false;
    }
    native_ilitek_stage = 2u;

    bus.configurePins();
    bus.ungateClocks();
    bus.captureTiming();
    bus.resetHw();
    bus.configureEint9Latch();
    native_ilitek_stage = 3u;

    if (doQuery != 0u) {
        queryPanelInfo();
    }
    native_ilitek_stage = 4u;

    workLoop = IOWorkLoop::workLoop();
    if (!workLoop) {
        releaseResources();
        return false;
    }

    // Required matching & backboardd digitizer properties BEFORE IOHIDDevice::start().
    setProperty("HIDDefaultBehavior", true);
    setProperty("Built-In", true);
    setProperty("DisplayIntegrated", true);
    setProperty("DigitizerCollectionDispatch", true);
    setProperty("PrimaryUsagePage", 0x0Du, 32u);
    setProperty("PrimaryUsage", 0x04u, 32u);
    setProperty("VendorID", 0x222Au, 32u);   // ILITEK VID
    setProperty("ProductID", 0x7950u, 32u);  // IL79505A

    if (!IOHIDDevice::start(provider)) {
        IOLog("NativeIlitekTouch: IOHIDDevice::start failed\n");
        releaseResources();
        return false;
    }

    // Attempt immediate classification & FromEdgeTip slot-198 hook right after start
    // (Peppy Touch Display has no IOMatchDefer so IOHIDEventDriver can already exist).
    ensureEventDriverHooked();

    pollTimer = IOTimerEventSource::timerEventSource(this, &NativeIlitekTouch::pollTimerFired);
    if (!pollTimer || workLoop->addEventSource(pollTimer) != kIOReturnSuccess) {
        IOHIDDevice::stop(provider);
        releaseResources();
        return false;
    }

    __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
    pollTimer->setTimeoutMS(pollPeriodMs);
    native_ilitek_stage = 5u;
    IOLog("NativeIlitekTouch: started (poll=%ums eint_latch=%u edge=%u buttons=%u)\n",
          pollPeriodMs, eintLatchEnabled ? 1u : 0u, edgeHookEnabled ? 1u : 0u,
          buttonsEnabled ? 1u : 0u);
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
    OSSafeReleaseNULL(btnReportDesc);
    btnReportBuf = nullptr;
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
    OSSafeReleaseNULL(pwrapMap);
    OSSafeReleaseNULL(keypadMap);
    OSSafeReleaseNULL(eintMap);
    OSSafeReleaseNULL(iocfgRtMap);
    OSSafeReleaseNULL(iocfgBlMap);
    OSSafeReleaseNULL(iocfgLmMap);
    OSSafeReleaseNULL(pioMap);
    OSSafeReleaseNULL(infraAoMap);
    OSSafeReleaseNULL(topckgenMap);
    OSSafeReleaseNULL(impWrapMap);
    OSSafeReleaseNULL(dmaMap);
    OSSafeReleaseNULL(i2cMap);
    bus = mtk_i2c_v3::Controller{};
}
