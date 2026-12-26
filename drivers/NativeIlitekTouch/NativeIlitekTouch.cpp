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
//   ilitek-poll-ms=N     Workloop poll period in ms, 4..50 (default: 12 -> ~83 Hz)
//   ilitek-eint-latch=1  Gate I2C reads on EINT9 falling-edge latch (default: 0 = unconditional poll)
//   ilitek-edge=0        Disable FromEdgeTip (0x800) slot-198 wrapper (default: 1)
//   ilitek-query-info=0  Skip non-destructive TP_INFO / PANEL_INFO queries (default: 1)
//   ilitek-buttons=0     Disable physical Consumer Control button polling (default: 1)
//   ilitek-pwr-long-ms=N Single-key long-press Power -> Power+VolDown Slide-to-Power-Off
//                        chord threshold in ms, 500..3000, or 0 to disable (default: 850)
//   ilitek-rst-pulse=1   Opt-in 10 ms active-low GPIO152 touch reset pulse + 200 ms boot wait (default: 0)
//   ilitek-diag=1        Verbose boot register dump + 1 Hz live console telemetry (default: 0)
//   ilitek-synth=1       Opt-in single synthetic bottom-up swipe ~25 s after start (default: 0)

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
extern "C" bool mtk_pwrap_available(void) __attribute__((weak_import));
extern "C" bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val) __attribute__((weak_import));

// Diagnostic stage & counters (observable from boot logs or debugger).
//   0 not started          3 pins + clocks + EINT9 + I2C0 initialized
//   1 disabled by bootarg  4 panel/TP info queried (or defaults applied)
//   2 MMIO + DMA mapped    5 timer running + HID service registered
extern "C" volatile uint32_t native_ilitek_stage = 0;
extern "C" volatile uint32_t native_ilitek_packets = 0;
extern "C" volatile uint32_t native_ilitek_reports = 0;
extern "C" volatile uint32_t native_ilitek_button_reports = 0;
extern "C" volatile uint32_t native_ilitek_power_long_chords = 0;
extern "C" volatile uint32_t native_ilitek_i2c_errors = 0;
extern "C" volatile uint32_t native_ilitek_csum_errors = 0;
extern "C" volatile uint32_t native_ilitek_contacts_down = 0;
extern "C" volatile uint32_t native_ilitek_edge_stats[4] = {0, 0, 0, 0};

namespace {

static constexpr uint32_t kDefaultPollMs = 12u;      // ~83 Hz (smooth on 60 Hz panel, lower I2C CPU load)
static constexpr uint32_t kMinPollMs = 4u;
static constexpr uint32_t kMaxPollMs = 50u;
static constexpr uint32_t kI2cTimeoutUs = 10000u;    // 10 ms bounded wait
static constexpr uint32_t kErrorReleaseThreshold = 8u;
static constexpr uint32_t kDmaBounceBytes = 4096u;

static bool ilitekSharedPwrapRead16(uint16_t reg, uint16_t *outVal) {
    if (!&mtk_pwrap_read16) {
        return false;
    }
    if (&mtk_pwrap_available && !mtk_pwrap_available()) {
        return false;
    }
    return mtk_pwrap_read16(reg, outVal);
}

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

static bool hasDigitizerClassification(IORegistryEntry *entry) {
    if (!entry) {
        return false;
    }
    OSObject *pageVal = entry->copyProperty("PrimaryUsagePage");
    OSObject *usageVal = entry->copyProperty("PrimaryUsage");
    OSObject *builtInVal = entry->copyProperty("Built-In");
    OSObject *dispIntVal = entry->copyProperty("DisplayIntegrated");
    OSObject *collVal = entry->copyProperty("DigitizerCollectionDispatch");
    OSNumber *page = OSDynamicCast(OSNumber, pageVal);
    OSNumber *usage = OSDynamicCast(OSNumber, usageVal);
    const bool ok = page && usage &&
                    page->unsigned32BitValue() == 0x0Du &&
                    usage->unsigned32BitValue() == 0x04u &&
                    builtInVal == kOSBooleanTrue &&
                    dispIntVal == kOSBooleanTrue &&
                    collVal == kOSBooleanTrue;
    OSSafeReleaseNULL(collVal);
    OSSafeReleaseNULL(dispIntVal);
    OSSafeReleaseNULL(builtInVal);
    OSSafeReleaseNULL(usageVal);
    OSSafeReleaseNULL(pageVal);
    return ok;
}

static void stampDigitizerProps(IORegistryEntry *entry) {
    if (!entry) {
        return;
    }
    entry->setProperty("Built-In", kOSBooleanTrue);
    entry->setProperty("DisplayIntegrated", kOSBooleanTrue);
    entry->setProperty("DigitizerCollectionDispatch", kOSBooleanTrue);
    entry->setProperty("PrimaryUsagePage", 0x0Du, 32u);
    entry->setProperty("PrimaryUsage", 0x04u, 32u);
}

static void publishDigitizerClassification(IORegistryEntry *driver) {
    stampDigitizerProps(driver);
    if (IORegistryEntry *iface = driver->getParentEntry(gIOServicePlane)) {
        stampDigitizerProps(iface);
    }
}

static void stampChildInterfaces(IORegistryEntry *device) {
    if (!device) {
        return;
    }
    OSIterator *it = device->getChildIterator(gIOServicePlane);
    if (!it) {
        return;
    }
    while (OSObject *child = it->getNextObject()) {
        if (IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, child)) {
            stampDigitizerProps(entry);
        }
    }
    it->release();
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
    IOMemoryMap *apmixedMap = nullptr;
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
    native_ilitek::IlitekPowerLongChord powerLongChord;

    uint32_t pollPeriodMs = kDefaultPollMs;
    uint32_t powerLongTriggerMs = native_ilitek::kIlitekPowerLongDefaultTriggerMs;
    bool eintLatchEnabled = false;
    bool edgeHookEnabled = true;
    bool buttonsEnabled = true;
    bool diagEnabled = false;
    bool synthEnabled = false;
    bool eventDriverHooked = false;
    bool loggedFirstError = false;
    bool loggedFirstPacket = false;
    bool loggedFirstButton = false;
    uint32_t pollTickCount = 0u;
    uint32_t driverVerifyTicks = 0u;
    uint32_t eint9HitCount = 0u;
    uint32_t i2cOkCount = 0u;
    uint32_t i2cIdleCount = 0u;
    int lastI2cRc = 0;
    IOReturn lastHidRc = kIOReturnSuccess;
    uint8_t lastBtnMask = 0u;
    uint8_t lastBtnValid = 0u;
    uint8_t lastRawHead[8] = {};
    uint16_t lastTouchX = 0u;
    uint16_t lastTouchY = 0u;
    uint8_t lastTouchCount = 0u;
    uint32_t synthStep = 0u;
    IORegistryEntry *classifiedDriver = nullptr;
    volatile uint32_t running = 0u;

    void releaseResources();
    bool mapHardware();
    int i2cWrite(const uint8_t *tx, uint16_t len);
    int i2cRead(uint8_t *rx, uint16_t len);
    void queryPanelInfo();
    void logDiagBootRegs(int tpRc, int panelRc, const uint8_t tpOut[16],
                         const uint8_t panelOut[8], int pioRc, const uint8_t pioOut[8]);
    void logDiagPeriodic();
    void runSynthSwipeIfDue();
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
    bool handleOpen(IOService *client, IOOptionBits options, void *argument) override;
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
    apmixedMap = mapMmioWindow(mtk_i2c_v3::kApmixedPhysBase, mtk_i2c_v3::kApmixedPhysSize);
    keypadMap = mapMmioWindow(mtk_i2c_v3::kKeypadPhysBase, mtk_i2c_v3::kKeypadPhysSize);
    // PMIC TOPSTATUS button reads route exclusively through shared NativeMtkPwrap
    // (mtk_pwrap_read16) so we never race NativeMtkRtc/NativeMtkBattery on SWINF2.
    pwrapMap = nullptr;

    if (!i2cMap || !dmaMap || !impWrapMap || !infraAoMap) {
        return false;
    }

    // Prefer 4 KiB-aligned <4 GiB DMA buffer (4G_MODE=0) first, falling back to
    // 4 KiB-aligned 36-bit DMA only if no <4 GiB memory is available.
    const IOOptionBits dmaOpts =
        static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    dmaBounceDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dmaOpts, kDmaBounceBytes, mtk_i2c_v3::kMaxDma32AlignedMask);
    if (!dmaBounceDesc) {
        dmaBounceDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, dmaOpts, kDmaBounceBytes, mtk_i2c_v3::kMaxDma36AlignedMask);
    }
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
    bus.apmixed = apmixedMap ? reinterpret_cast<volatile uint8_t *>(apmixedMap->getVirtualAddress()) : nullptr;
    bus.keypad = keypadMap ? reinterpret_cast<volatile uint8_t *>(keypadMap->getVirtualAddress()) : nullptr;
    bus.pwrap = nullptr;
    bus.readPmic16 = ilitekSharedPwrapRead16;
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

void NativeIlitekTouch::logDiagBootRegs(int tpRc, int panelRc, const uint8_t tpOut[16],
                                        const uint8_t panelOut[8], int pioRc,
                                        const uint8_t pioOut[8]) {
    const uint32_t postClk10 = bus.topckgen ? mtk_i2c_v3::read32(bus.topckgen, mtk_i2c_v3::kTopClkCfg10) : 0u;
    const uint32_t mainPll = bus.apmixed ? mtk_i2c_v3::read32(bus.apmixed, mtk_i2c_v3::kApmixedMainPllCon0) : 0u;
    const uint32_t univPll = bus.apmixed ? mtk_i2c_v3::read32(bus.apmixed, mtk_i2c_v3::kApmixedUnivPllCon0) : 0u;
    const uint32_t infra0Sta = bus.infraAo ? mtk_i2c_v3::read32(bus.infraAo, mtk_i2c_v3::kInfra0CgSta) : 0u;
    const uint32_t infra5Sta = bus.infraAo ? mtk_i2c_v3::read32(bus.infraAo, mtk_i2c_v3::kInfra5CgSta) : 0u;
    const uint32_t impSta = bus.impWrap ? mtk_i2c_v3::read32(bus.impWrap, mtk_i2c_v3::kImpIicCgSta) : 0u;

    const uint32_t m1 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioMode1) : 0u;
    const uint32_t m16 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioMode16) : 0u;
    const uint32_t din0 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioDin0) : 0u;
    const uint32_t dir4 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioDir4) : 0u;
    const uint32_t dout4 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioDout4) : 0u;
    const uint32_t din4 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioDin4) : 0u;

    const uint32_t lmIes130 = bus.iocfgLm ? mtk_i2c_v3::read32(bus.iocfgLm, mtk_i2c_v3::kIocfgLmIes130) : 0u;
    const uint32_t lmIes131 = bus.iocfgLm ? mtk_i2c_v3::read32(bus.iocfgLm, mtk_i2c_v3::kIocfgLmIes131) : 0u;
    const uint32_t lmPu = bus.iocfgLm ? mtk_i2c_v3::read32(bus.iocfgLm, mtk_i2c_v3::kIocfgLmPu) : 0u;
    const uint32_t lmPd = bus.iocfgLm ? mtk_i2c_v3::read32(bus.iocfgLm, mtk_i2c_v3::kIocfgLmPd) : 0u;
    const uint32_t lmDrv = bus.iocfgLm ? mtk_i2c_v3::read32(bus.iocfgLm, mtk_i2c_v3::kIocfgLmDrv) : 0u;
    const uint32_t lmRsel = bus.iocfgLm ? mtk_i2c_v3::read32(bus.iocfgLm, mtk_i2c_v3::kIocfgLmRsel) : 0u;

    const uint32_t eSta = bus.eint ? mtk_i2c_v3::read32(bus.eint, mtk_i2c_v3::kEintSta) : 0u;
    const uint32_t eMask = bus.eint ? mtk_i2c_v3::read32(bus.eint, mtk_i2c_v3::kEintMask) : 0u;
    const uint32_t eSens = bus.eint ? mtk_i2c_v3::read32(bus.eint, mtk_i2c_v3::kEintSens) : 0u;
    const uint32_t ePol = bus.eint ? mtk_i2c_v3::read32(bus.eint, mtk_i2c_v3::kEintPol) : 0u;
    const uint32_t eDom = bus.eint ? mtk_i2c_v3::read32(bus.eint, mtk_i2c_v3::kEintDomEn) : 0u;
    const uint32_t eDbnc = bus.eint ? mtk_i2c_v3::read32(bus.eint, mtk_i2c_v3::kEintDbncCtrl9) : 0u;

    IOLog("NativeIlitekTouch[BOOT-CLK]: pre_clk10=0x%x clk10=0x%x mainpll=0x%x univpll=0x%x "
          "infra0=0x%x infra5=0x%x imp=0x%x\n",
          bus.preClkCfg10, postClk10, mainPll, univPll, infra0Sta, infra5Sta, impSta);
    IOLog("NativeIlitekTouch[BOOT-PIN]: rst152_pre=(%u,%u,%u) post=(%u,%u,%u) "
          "mode16=0x%x scl0=%u sda0=%u mode1=0x%x gpio9=%u\n",
          (bus.preDir4 & mtk_i2c_v3::kGpioTouchRstBit) ? 1u : 0u,
          (bus.preDout4 & mtk_i2c_v3::kGpioTouchRstBit) ? 1u : 0u,
          (bus.preDin4 & mtk_i2c_v3::kGpioTouchRstBit) ? 1u : 0u,
          (dir4 & mtk_i2c_v3::kGpioTouchRstBit) ? 1u : 0u,
          (dout4 & mtk_i2c_v3::kGpioTouchRstBit) ? 1u : 0u,
          (din4 & mtk_i2c_v3::kGpioTouchRstBit) ? 1u : 0u,
          m16,
          (din4 & mtk_i2c_v3::kGpioScl0Bit) ? 1u : 0u,
          (din4 & mtk_i2c_v3::kGpioSda0Bit) ? 1u : 0u,
          m1,
          (din0 & mtk_i2c_v3::kGpioTouchIntBit) ? 1u : 0u);
    IOLog("NativeIlitekTouch[BOOT-IOCFG]: ies=(0x%x,0x%x) pu=0x%x pd=0x%x drv=0x%x rsel=0x%x\n",
          lmIes130, lmIes131, lmPu, lmPd, lmDrv, lmRsel);
    IOLog("NativeIlitekTouch[BOOT-EINT9]: sta=0x%x mask=0x%x sens=0x%x pol=0x%x dom=0x%x dbnc=0x%x\n",
          eSta, eMask, eSens, ePol, eDom, eDbnc);
    IOLog("NativeIlitekTouch[BOOT-I2C]: dma_pa=0x%llx tp_rc=%d panel_rc=%d pio_rc=%d "
          "intr=0x%x dbg=0x%x fifo=0x%x dma_en=0x%x\n",
          static_cast<unsigned long long>(dmaBouncePhys), tpRc, panelRc, pioRc,
          bus.lastIntrStat, bus.lastDebugStat, bus.lastFifoStat, bus.lastDmaEn);
    IOLog("NativeIlitekTouch[BOOT-RAW]: tp=%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x "
          "panel=%02x%02x%02x%02x%02x%02x%02x%02x pio=%02x%02x%02x%02x%02x%02x%02x%02x\n",
          tpOut[0], tpOut[1], tpOut[2], tpOut[3], tpOut[4],
          tpOut[5], tpOut[6], tpOut[7], tpOut[8], tpOut[9],
          panelOut[0], panelOut[1], panelOut[2], panelOut[3],
          panelOut[4], panelOut[5], panelOut[6], panelOut[7],
          pioOut[0], pioOut[1], pioOut[2], pioOut[3],
          pioOut[4], pioOut[5], pioOut[6], pioOut[7]);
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
    memset(panelOut, 0, sizeof(panelOut));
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

    // If DMA probe failed in diag mode, run a single non-DMA PIO FIFO probe of
    // PANEL_INFO (0x29 -> 8 B) to separate I2C bus/slave faults from APDMA faults.
    int pioRc = 0;
    uint8_t pioOut[8];
    memset(pioOut, 0, sizeof(pioOut));
    if (diagEnabled && tpRc != 0 && panelRc != 0) {
        uint8_t pioCmd = native_ilitek::kIlitekCmdGetPanelInfo;
        pioRc = bus.transferPio(native_ilitek::kIlitekI2cAddr, false, &pioCmd, 1u, kI2cTimeoutUs);
        if (pioRc == 0) {
            IOSleep(10);
            pioRc = bus.transferPio(native_ilitek::kIlitekI2cAddr, true, pioOut, sizeof(pioOut), kI2cTimeoutUs);
        }
    }

    const uint32_t clk10 = bus.topckgen ? mtk_i2c_v3::read32(bus.topckgen, mtk_i2c_v3::kTopClkCfg10) : 0u;
    const uint32_t m16 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioMode16) : 0u;
    const uint32_t d4 = bus.pio ? mtk_i2c_v3::read32(bus.pio, mtk_i2c_v3::kPioDout4) : 0u;
    const uint32_t pwrapDone = (&mtk_pwrap_available != nullptr && mtk_pwrap_available()) ? 1u : 0u;
    IOLog("NativeIlitekTouch: panel=%ux%u raw=[%u..%u]x[%u..%u] max_tp=%u trans_xy=%u "
          "tp_rc=%d panel_rc=%d intr=0x%x clk10=0x%x mode16=0x%x rst152=%u dma_pa=0x%llx pwrap=%u\n",
          panelCfg.displayWidth, panelCfg.displayHeight,
          panelCfg.rawMinX, panelCfg.rawMaxX,
          panelCfg.rawMinY, panelCfg.rawMaxY,
          panelCfg.maxPoints, panelCfg.transXy,
          tpRc, panelRc, bus.lastIntrStat, clk10, m16,
          (d4 & mtk_i2c_v3::kGpioTouchRstBit) ? 1u : 0u,
          static_cast<unsigned long long>(dmaBouncePhys), pwrapDone);
    if (diagEnabled) {
        logDiagBootRegs(tpRc, panelRc, tpOut, panelOut, pioRc, pioOut);
    }
}

bool NativeIlitekTouch::handleOpen(IOService *client, IOOptionBits options, void *argument) {
    const bool ok = IOHIDDevice::handleOpen(client, options, argument);
    if (ok) {
        // Stamp Built-In / DisplayIntegrated / DigitizerCollectionDispatch /
        // PrimaryUsagePage / PrimaryUsage synchronously on IOHIDInterface AND
        // IOHIDEventDriver BEFORE IOHIDEventService::start() copies Built-In
        // from IOHIDInterface and calls registerService() for backboardd.
        stampChildInterfaces(this);
        if (client && client->metaCast("IOHIDEventDriver")) {
            publishDigitizerClassification(client);
            classifiedDriver = client;
            if (edgeHookEnabled) {
                edge_hook::install(client);
            }
        }
    }
    return ok;
}

void NativeIlitekTouch::ensureEventDriverHooked() {
    if (eventDriverHooked && driverVerifyTicks >= 8u) {
        return;
    }
    stampChildInterfaces(this);
    IORegistryEntry *driver = findEventDriver(this, 4u);
    if (!driver) {
        return;
    }
    if (classifiedDriver != driver || !hasDigitizerClassification(driver)) {
        classifiedDriver = driver;
        publishDigitizerClassification(driver);
    }
    if (!eventDriverHooked) {
        const bool hooked = edgeHookEnabled ? edge_hook::install(driver) : false;
        const bool classified = hasDigitizerClassification(driver);
        eventDriverHooked = true;
        driverVerifyTicks = 0u;
        IOLog("NativeIlitekTouch: IOHIDEventDriver attached (edge_hook=%u builtin=%u)\n",
              hooked ? 1u : 0u, classified ? 1u : 0u);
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
    lastHidRc = ret;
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
    // Always observe EINT9 falling-edge latch for telemetry even when
    // unconditional polling (ilitek-eint-latch=0) is active.
    const bool latched = bus.consumeEint9Latch();
    if (latched) {
        eint9HitCount++;
    }

    // Bounded error backoff so repeated 10 ms I2C timeouts can never hog the
    // workloop or starve backboardd:
    //   - Before any I2C transfer has ever succeeded (e.g. QEMU virt): ~1/64 rate.
    //   - After touch has previously worked (transient real-silicon bus/slave fault):
    //     ~1/8 rate unless an EINT9 falling edge just latched (instant wake on touch).
    if (tracker.consecutiveErrors >= 16u) {
        if (i2cOkCount == 0u) {
            if ((pollTickCount & 63u) != 0u) {
                return;
            }
        } else if (!latched && (pollTickCount & 7u) != 0u) {
            return;
        }
    }

    // When opt-in EINT9 latch gating is enabled (ilitek-eint-latch=1), read I2C
    // only when EINT9 latched a falling edge, GPIO9 is currently low, OR
    // contacts are held down (so finger lifts are never missed).
    if (eintLatchEnabled) {
        const bool low = bus.isTouchIntLow();
        if (!latched && !low && tracker.prevActiveMask == 0u) {
            return;
        }
    }

    uint8_t pkt[native_ilitek::kIlitekDemoLen5B];
    const int rc = i2cRead(pkt, static_cast<uint16_t>(sizeof(pkt)));
    lastI2cRc = rc;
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

    // Clear consecutive error counter immediately on any successful I2C transfer
    // (including idle 0x00 packets) so backoff can never stay latched at 2 Hz.
    tracker.consecutiveErrors = 0u;
    i2cOkCount++;
    if (pkt[0] != 0x00u) {
        memcpy(lastRawHead, pkt, sizeof(lastRawHead));
    }

    native_ilitek::IlitekTouchFrame frame;
    const native_ilitek::IlitekPacketStatus st =
        native_ilitek::ilitek_decode_packet(pkt, sizeof(pkt), &panelCfg, &frame);
    if (st == native_ilitek::kIlitekPktIdle) {
        i2cIdleCount++;
        return;
    }
    if (st == native_ilitek::kIlitekPktBadCsum) {
        __atomic_fetch_add(&native_ilitek_csum_errors, 1u, __ATOMIC_RELAXED);
        return;
    }
    if (st != native_ilitek::kIlitekPktOk) {
        return;
    }

    __atomic_fetch_add(&native_ilitek_packets, 1u, __ATOMIC_RELAXED);
    native_ilitek_contacts_down = frame.activeCount;
    lastTouchCount = frame.activeCount;
    if (frame.activeCount > 0u) {
        for (unsigned i = 0u; i < native_ilitek::kIlitekMaxPoints; ++i) {
            if (frame.slots[i].active) {
                lastTouchX = frame.slots[i].x;
                lastTouchY = frame.slots[i].y;
                break;
            }
        }
    }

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
    lastBtnMask = rawPressed;
    lastBtnValid = validMask;
    native_ilitek::IlitekHidButtonReport debouncedRep;
    (void)native_ilitek::ilitek_button_debouncer_update(
        &buttonDebouncer, rawPressed, validMask, &debouncedRep);
    native_ilitek::IlitekHidButtonReport rep;
    if (native_ilitek::ilitek_power_long_update(
            &powerLongChord, buttonDebouncer.reportedMask, ilitekNowUs(), &rep)) {
        native_ilitek_power_long_chords = powerLongChord.triggerCount;
        emitButtonReport(rep);
        if (diagEnabled) {
            IOLog("NativeIlitekTouch[BTN]: hid=0x%x phys=0x%x valid=0x%x raw=0x%x plc=%u(n=%u)\n",
                  rep.buttons, buttonDebouncer.reportedMask, validMask, rawPressed,
                  powerLongChord.state, powerLongChord.triggerCount);
        }
    }
}

void NativeIlitekTouch::logDiagPeriodic() {
    if (!diagEnabled) {
        return;
    }
    const uint32_t ticksPerSec = (1000u + pollPeriodMs - 1u) / pollPeriodMs;
    if (ticksPerSec == 0u || (pollTickCount % ticksPerSec) != 0u) {
        return;
    }
    const char g9 = bus.isTouchIntLow() ? 'L' : 'H';
    IOLog("NativeIlitekTouch[DIAG]: g9=%c e9=%u i2c=(ok=%u idle=%u err=%u rc=%d intr=0x%x dbg=0x%x) "
          "csum=%u pkts=%u hid=%u(0x%x) btn=%u(0x%x/v=0x%x/plc=%u:%u) edg=(%u,%u,%u,%u) "
          "raw=%02x%02x%02x%02x%02x%02x%02x%02x xy=(%u,%u,c=%u)\n",
          g9, eint9HitCount, i2cOkCount, i2cIdleCount,
          native_ilitek_i2c_errors, lastI2cRc, bus.lastIntrStat, bus.lastDebugStat,
          native_ilitek_csum_errors, native_ilitek_packets,
          native_ilitek_reports, static_cast<unsigned>(lastHidRc),
          native_ilitek_button_reports, lastBtnMask, lastBtnValid,
          powerLongChord.state, powerLongChord.triggerCount,
          native_ilitek_edge_stats[0], native_ilitek_edge_stats[1],
          native_ilitek_edge_stats[2], native_ilitek_edge_stats[3],
          lastRawHead[0], lastRawHead[1], lastRawHead[2], lastRawHead[3],
          lastRawHead[4], lastRawHead[5], lastRawHead[6], lastRawHead[7],
          lastTouchX, lastTouchY, lastTouchCount);
}

void NativeIlitekTouch::runSynthSwipeIfDue() {
    if (!synthEnabled || !eventDriverHooked || synthStep > 12u) {
        return;
    }
    const uint32_t startTick = (25000u + pollPeriodMs - 1u) / pollPeriodMs;
    if (pollTickCount < startTick) {
        return;
    }
    // Emit one synthetic bottom-up edge swipe (11 down frames + 1 lift frame)
    // spaced every 2 ticks (~16 ms) to verify HID -> edge_hook -> backboardd.
    if (((pollTickCount - startTick) & 1u) != 0u) {
        return;
    }
    native_ilitek::IlitekTouchFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.reportId = native_ilitek::kIlitekDemoId5B;
    if (synthStep < 11u) {
        frame.activeCount = 1u;
        frame.activeMask = 1u;
        frame.slots[0].active = 1u;
        frame.slots[0].id = 1u;
        frame.slots[0].pressure = 64u;
        frame.slots[0].x = 360u;
        frame.slots[0].y = static_cast<uint16_t>(1148u - synthStep * 70u);
    }
    native_ilitek::IlitekHidReport rep;
    if (native_ilitek::ilitek_tracker_update(&tracker, &frame, &rep)) {
        emitHidReport(rep);
    }
    if (synthStep == 0u || synthStep == 11u) {
        IOLog("NativeIlitekTouch[SYNTH]: step=%u y=%u edge=(%u,%u,%u,%u) rc=0x%x\n",
              synthStep, frame.slots[0].y,
              native_ilitek_edge_stats[0], native_ilitek_edge_stats[1],
              native_ilitek_edge_stats[2], native_ilitek_edge_stats[3],
              static_cast<unsigned>(lastHidRc));
    }
    synthStep++;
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
    runSynthSwipeIfDue();
    logDiagPeriodic();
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
    if (self->powerLongChord.outputMask != 0u || self->buttonDebouncer.reportedMask != 0u) {
        native_ilitek::IlitekHidButtonReport relBtn = {
            native_ilitek::kIlitekHidButtonReportId, 0u};
        self->buttonDebouncer.reportedMask = 0u;
        self->powerLongChord.outputMask = 0u;
        self->powerLongChord.state = native_ilitek::kIlitekPwrLongIdle;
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

    uint32_t eintLatch = 0u;
    PE_parse_boot_argn("ilitek-eint-latch", &eintLatch, sizeof(eintLatch));
    eintLatchEnabled = (eintLatch != 0u);

    uint32_t edgeEn = 1u;
    PE_parse_boot_argn("ilitek-edge", &edgeEn, sizeof(edgeEn));
    edgeHookEnabled = (edgeEn != 0u);

    uint32_t btnEn = 1u;
    PE_parse_boot_argn("ilitek-buttons", &btnEn, sizeof(btnEn));
    buttonsEnabled = (btnEn != 0u);

    uint32_t pwrLongMs = native_ilitek::kIlitekPowerLongDefaultTriggerMs;
    if (PE_parse_boot_argn("ilitek-pwr-long-ms", &pwrLongMs, sizeof(pwrLongMs))) {
        if (pwrLongMs != 0u) {
            if (pwrLongMs < native_ilitek::kIlitekPowerLongMinTriggerMs) {
                pwrLongMs = native_ilitek::kIlitekPowerLongMinTriggerMs;
            }
            if (pwrLongMs > native_ilitek::kIlitekPowerLongMaxTriggerMs) {
                pwrLongMs = native_ilitek::kIlitekPowerLongMaxTriggerMs;
            }
        }
    }
    powerLongTriggerMs = pwrLongMs;

    uint32_t doQuery = 1u;
    PE_parse_boot_argn("ilitek-query-info", &doQuery, sizeof(doQuery));

    uint32_t rstPulse = 0u;
    PE_parse_boot_argn("ilitek-rst-pulse", &rstPulse, sizeof(rstPulse));

    uint32_t diagEn = 0u;
    PE_parse_boot_argn("ilitek-diag", &diagEn, sizeof(diagEn));
    diagEnabled = (diagEn != 0u);

    uint32_t synthEn = 0u;
    PE_parse_boot_argn("ilitek-synth", &synthEn, sizeof(synthEn));
    synthEnabled = (synthEn != 0u);

    native_ilitek::ilitek_panel_config_default(&panelCfg);
    native_ilitek::ilitek_tracker_reset(&tracker);
    native_ilitek::ilitek_button_debouncer_reset(&buttonDebouncer);
    native_ilitek::ilitek_power_long_init(&powerLongChord, powerLongTriggerMs);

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
    if (rstPulse != 0u) {
        bus.pulseTouchReset();
    }
    // Wait 200 ms (ilitek_ts_i2c.c:615 reset_time=200) for IL79505A TDDI v3
    // MCU flash boot on real silicon whenever GPIO152 was just brought out of
    // reset/input or an explicit reset pulse was requested. (On QEMU virt
    // preDir4 reads 0xFFFFFFFF so boot stays fast.)
    const bool realPio = (bus.pio != nullptr) && (bus.preDir4 != 0xFFFFFFFFu);
    const bool wasResetLowOrInput =
        realPio &&
        (((bus.preDir4 & mtk_i2c_v3::kGpioTouchRstBit) == 0u) ||
         ((bus.preDout4 & mtk_i2c_v3::kGpioTouchRstBit) == 0u));
    if (rstPulse != 0u || wasResetLowOrInput) {
        IOSleep(200);
    }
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
    IOLog("NativeIlitekTouch: started (poll=%ums eint_latch=%u edge=%u buttons=%u pwr_long_ms=%u diag=%u)\n",
          pollPeriodMs, eintLatchEnabled ? 1u : 0u, edgeHookEnabled ? 1u : 0u,
          buttonsEnabled ? 1u : 0u, powerLongTriggerMs, diagEnabled ? 1u : 0u);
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
    OSSafeReleaseNULL(apmixedMap);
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
