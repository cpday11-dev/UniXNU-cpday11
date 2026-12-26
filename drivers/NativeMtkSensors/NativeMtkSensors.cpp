// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789) SCP RV55 Sensorhub HID Driver for UniXNU
// (iPadOS 17.7.11 21H461 / J120AP, arm64, 4 KiB pages).
//
// Zero firmware blobs: stock LK preloads scp_a into SRAM + reserved DRAM and
// leaves scp_share_mem reserved at 0x8F000000 (0x6B0000 B). On verified MT6789
// silicon, an asynchronous kernel thread releases SCP Core 0 via BL31 SMC,
// completes Sensorhub 2.0 READY + 6-SHM-ring setup + LIST discovery, registers
// matching IOHIDEventDriver personalities in gIOCatalogue, and publishes:
//   - Accel       (0xFF00/0x03) -> 3-axis 10^-4 g HID reports
//   - Orientation (0x0020/0x8A) -> 0xFF0C/0x64..0x6A + AppleSPULib 'ashd' UC (Auto-Rotate!)
//   - Gyro        (0xFF00/0x09) -> 3-axis 10^-4 rad/s HID reports (opt-out mtk-sensors-gyro=0)
//   - ALS         (0xFF00/0x04) -> 32-bit lux HID reports (opt-out mtk-sensors-als=0)
//
// Safety: Triple-locked QEMU guard verifies [0x8F000000, 0x8F6B0000) is disjoint
// from XNU's owned DRAM (gPhysBase/gPhysSize) AND cfg/mbox1/mbox2/infracfg/pio
// MMIO read non-0xFFFFFFFF BEFORE any SMC or SHM write.
//
// Boot arguments:
//   mtk-sensors=0          Disable driver completely (default: 1)
//   mtk-sensors-orient=0   Disable Orientation (0x0020/0x8A) auto-rotate service (default: 1)
//   mtk-sensors-gyro=0     Disable Gyroscope (0xFF00/0x09) service (default: 1)
//   mtk-sensors-als=0      Disable Ambient Light (0xFF00/0x04) service (default: 1)
//   mtk-sensors-poll-ms=N  SHM/mbox2 poll period in ms, 10..200 (default: 20 -> 50 Hz)
//   mtk-sensors-diag=1     Verbose boot handshake + periodic sample telemetry (default: 0)

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCatalogue.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "OriginalHidDeviceABI.h"
#include "MtkScpProtocol.h"

extern "C" {
extern unsigned long gPhysBase;
extern unsigned long gPhysSize;

// Shared NativeMtkPwrap C ABI (weak fallback in MtkSensorsPwrapStubs.c;
// strongly overridden by libNativeMtkPwrap.a at kernel link).
extern bool mtk_pwrap_available(void);
extern bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val);
extern bool mtk_pwrap_write16(uint16_t reg, uint16_t val);

// Observable stage & counters:
//   0 not started          4 BL31 SMC released, waiting SCP READY0
//   1 disabled by bootarg  5 SCP READY0 + Sensorhub 2.0 READY + 6 SHM rings up
//   2 hardware absent/QEMU 6 sensor LIST discovered & HID devices published
//   3 MMIO/SHM mapped      7 streaming active
volatile uint32_t native_mtk_sensors_stage = 0u;
volatile uint32_t native_mtk_sensors_found_mask = 0u;
volatile uint32_t native_mtk_sensors_published_mask = 0u;
volatile uint32_t native_mtk_sensors_all_types_mask = 0u;
volatile uint32_t native_mtk_sensors_samples[MTK_HID_KIND_COUNT] = {0u, 0u, 0u, 0u};
volatile uint32_t native_mtk_sensors_reports = 0u;
volatile uint32_t native_mtk_sensors_errors = 0u;
volatile int32_t  native_mtk_sensors_orient = MTK_ORIENT_UNKNOWN;
volatile int32_t  native_mtk_sensors_last_accel[3] = {0, 0, 0};
volatile uint32_t native_mtk_sensors_last_lux = 0u;
}

class NativeMtkSensorDevice;

namespace {

static constexpr uint32_t kDefaultPollMs = 20u; // 50 Hz
static constexpr uint32_t kMinPollMs = 10u;
static constexpr uint32_t kMaxPollMs = 200u;

static void scpDelayUs(uint32_t us) {
    IODelay(us);
}

static void scpSleepMs(uint32_t ms) {
    IOSleep(ms);
}

static uint64_t scpNowUs() {
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

static uint64_t scpNowMs() {
    return scpNowUs() / 1000ULL;
}

static int scpPmicRead16(void *, uint16_t reg, uint16_t *outVal) {
    return mtk_pwrap_read16(reg, outVal) ? 1 : 0;
}

static int scpPmicWrite16(void *, uint16_t reg, uint16_t val) {
    return mtk_pwrap_write16(reg, val) ? 1 : 0;
}

static uint64_t mtkSmcCall(uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t r0 __asm__("x0") = fid;
    register uint64_t r1 __asm__("x1") = a1;
    register uint64_t r2 __asm__("x2") = a2;
    register uint64_t r3 __asm__("x3") = a3;
    __asm__ volatile(
        "smc #0"
        : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3)
        :
        : "x4", "x5", "x6", "x7", "memory");
    return r0;
}

static IOMemoryMap *mapMmio(uint64_t phys, uint64_t size, IOOptionBits cacheMode) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    if (!mem) return nullptr;
    IOMemoryMap *map = mem->map(cacheMode);
    mem->release();
    return map;
}

// Global active sensor device pointers + Orientation SPU client replay callback.
static NativeMtkSensorDevice *volatile gSensorDevices[MTK_HID_KIND_COUNT] = {
    nullptr, nullptr, nullptr, nullptr
};

static void replayOrientationState();

// Build and register IOHIDEventDriver personalities for our 4 sensor products
// directly in gIOCatalogue (matching 21H461 com.apple.iokit.IOHIDEventDriver).
static bool registerSensorPersonalities(uint32_t kindMask) {
    if (!gIOCatalogue || kindMask == 0u) return false;
    OSArray *drivers = OSArray::withCapacity(MTK_HID_KIND_COUNT);
    if (!drivers) return false;

    for (uint32_t kind = 0u; kind < MTK_HID_KIND_COUNT; ++kind) {
        if ((kindMask & (1u << kind)) == 0u) continue;
        const MtkHidSensorSpec *spec = mtk_hid_sensor_spec(kind);
        if (!spec) continue;

        OSDictionary *dict = OSDictionary::withCapacity(15u);
        OSDictionary *propMatch = OSDictionary::withCapacity(1u);
        OSArray *pairs = OSArray::withCapacity(1u);
        OSDictionary *pair = OSDictionary::withCapacity(2u);
        OSString *ioClass = OSString::withCString("IOHIDEventDriver");
        OSString *ioProv = OSString::withCString("IOHIDInterface");
        // Note: in 21H461 __PRELINK_INFO, IOHIDEventDriver.kext is a codeless personality
        // bundle whose personalities all specify CFBundleIdentifier = com.apple.iokit.IOHIDFamily
        // (the kext that defines class IOHIDEventDriver).
        OSString *bundle = OSString::withCString("com.apple.iokit.IOHIDFamily");
        OSString *prod = OSString::withCString(spec->product);
        OSString *hidDef = OSString::withCString("");
        OSNumber *score = OSNumber::withNumber(6000ULL, 32u);
        OSNumber *pageNum = OSNumber::withNumber(spec->page, 32u);
        OSNumber *usageNum = OSNumber::withNumber(spec->usage, 32u);

        bool ok = dict && propMatch && pairs && pair && ioClass && ioProv &&
                  bundle && prod && hidDef && score && pageNum && usageNum;
        if (ok) {
            propMatch->setObject("Product", prod);
            pair->setObject("DeviceUsagePage", pageNum);
            pair->setObject("DeviceUsage", usageNum);
            pairs->setObject(pair);

            dict->setObject("IOClass", ioClass);
            dict->setObject("IOProviderClass", ioProv);
            dict->setObject("CFBundleIdentifier", bundle);
            dict->setObject("IOProbeScore", score);
            dict->setObject("IOPropertyMatch", propMatch);
            dict->setObject("DeviceUsagePairs", pairs);
            dict->setObject("PrimaryUsagePage", pageNum);
            dict->setObject("PrimaryUsage", usageNum);
            dict->setObject("Built-In", kOSBooleanTrue);
            dict->setObject("HIDDefaultBehavior", hidDef);
            if (kind == MTK_HID_KIND_ALS) {
                if (OSNumber *n = OSNumber::withNumber(1ULL, 32u)) {
                    dict->setObject("Placement", n);
                    dict->setObject("Orientation", n);
                    n->release();
                }
            }
            drivers->setObject(dict);
        }

        OSSafeReleaseNULL(usageNum);
        OSSafeReleaseNULL(pageNum);
        OSSafeReleaseNULL(score);
        OSSafeReleaseNULL(hidDef);
        OSSafeReleaseNULL(prod);
        OSSafeReleaseNULL(bundle);
        OSSafeReleaseNULL(ioProv);
        OSSafeReleaseNULL(ioClass);
        OSSafeReleaseNULL(pair);
        OSSafeReleaseNULL(pairs);
        OSSafeReleaseNULL(propMatch);
        OSSafeReleaseNULL(dict);
    }

    const bool added = (drivers->getCount() > 0u) && gIOCatalogue->addDrivers(drivers, true);
    drivers->release();
    return added;
}

static void stampSensorProperties(IORegistryEntry *entry, uint32_t kind) {
    const MtkHidSensorSpec *spec = mtk_hid_sensor_spec(kind);
    if (!entry || !spec) return;
    entry->setProperty("Built-In", kOSBooleanTrue);
    entry->setProperty("NativeSandboxGrantProcess", "locationd,backboardd,SpringBoard,CoreMotion");
    entry->setProperty("PrimaryUsagePage", static_cast<unsigned long long>(spec->page), 32u);
    entry->setProperty("PrimaryUsage", static_cast<unsigned long long>(spec->usage), 32u);
    if (kind == MTK_HID_KIND_ALS) {
        entry->setProperty("Placement", 1ULL, 32u);
        entry->setProperty("Orientation", 1ULL, 32u);
        entry->setProperty("SensorLocation", 0x0101ULL, 32u);
        entry->setProperty("ALSSensorType", 8ULL, 32u);
        entry->setProperty("ALSFastIntegrationTime", 100000ULL, 32u);
        entry->setProperty("ALSSuperFastIntegrationTime", 99000ULL, 32u);
        entry->setProperty("ALSSlowIntegrationTime", 250000ULL, 32u);
        entry->setProperty("SensorPropertySupported", 1ULL, 32u);
    }
}

static void stampChildInterfaces(IORegistryEntry *root, uint32_t kind) {
    if (!root) return;
    OSIterator *it = root->getChildIterator(gIOServicePlane);
    if (!it) return;
    while (OSObject *obj = it->getNextObject()) {
        IORegistryEntry *child = OSDynamicCast(IORegistryEntry, obj);
        if (!child) continue;
        if (child->metaCast("IOHIDInterface") || child->metaCast("IOHIDEventDriver")) {
            stampSensorProperties(child, kind);
        }
    }
    it->release();
}

} // namespace

// ---------------------------------------------------------------------------
// AppleSPULib ('ashd') user client for CoreMotion CLOrientationNotifier on
// J120AP (0x0020/0x8A Orientation service, matching QcomQshSensors FuxiSpuClient).
// ---------------------------------------------------------------------------
class NativeMtkSpuClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeMtkSpuClient)
public:
    IOReturn clientClose() override {
        terminate();
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *, OSObject *, void *) override {
        if (!args) return kIOReturnBadArgument;
        uint8_t cmdByte = 0u;
        if (args->structureInput && args->structureInputSize >= 1u) {
            memcpy(&cmdByte, args->structureInput, 1u);
        }
        const uint32_t room = args->structureOutput ? args->structureOutputSize : 0u;
        if (args->structureOutput && room > 0u) {
            bzero(args->structureOutput, room);
        }
        args->scalarOutputCount = 0u;
        args->structureOutputSize = 0u;

        if (selector < MTK_SPU_SEL_OPEN || selector > MTK_SPU_SEL_COMMAND) {
            return kIOReturnUnsupported;
        }
        if (selector == MTK_SPU_SEL_COMMAND) {
            const int32_t st = __atomic_load_n(&native_mtk_sensors_orient, __ATOMIC_ACQUIRE);
            if (args->structureInputSize == 1u && room >= 10u &&
                st >= MTK_ORIENT_PORTRAIT && st < MTK_ORIENT_STATES) {
                uint8_t reply[10];
                const uint32_t n = mtk_hid_pack_spu_orient_reply(reply, cmdByte, st, mach_absolute_time());
                if (n == 10u) {
                    memcpy(args->structureOutput, reply, 10u);
                    args->structureOutputSize = 10u;
                }
            }
            replayOrientationState();
        }
        return kIOReturnSuccess;
    }
};

OSDefineMetaClassAndStructors(NativeMtkSpuClient, IOUserClient)

// ---------------------------------------------------------------------------
// IOHIDDevice publisher for Accel / Orientation / Gyro / ALS (reuses verified
// 21H461 OriginalHidDeviceABI.h + hid-original-bindings.o).
// ---------------------------------------------------------------------------
class NativeMtkSensorDevice : public IOHIDDevice {
    OSDeclareDefaultStructors(NativeMtkSensorDevice)

    uint32_t                  sensorKind = MTK_HID_KIND_ACCEL;
    IOBufferMemoryDescriptor *reportDesc = nullptr;
    uint8_t                  *reportBuf  = nullptr;
    IOLock                   *reportLock = nullptr;

public:
    void setSensorKind(uint32_t kind) { sensorKind = kind; }

    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    bool handleOpen(IOService *client, IOOptionBits options, void *argument) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) override;

    OSString *newTransportString() const override {
        return OSString::withCString("SCP");
    }

    OSString *newProductString() const override {
        const MtkHidSensorSpec *spec = mtk_hid_sensor_spec(sensorKind);
        return OSString::withCString(spec ? spec->product : "CPDAY11 SCP Sensor");
    }

    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        if (!descriptor) return kIOReturnBadArgument;
        uint32_t len = 0u;
        const uint8_t *desc = mtk_hid_sensor_descriptor(sensorKind, &len);
        if (!desc || len == 0u) return kIOReturnUnsupported;
        IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::withBytes(desc, len, kIODirectionNone);
        if (!buf) return kIOReturnNoMemory;
        *descriptor = buf;
        return kIOReturnSuccess;
    }

    void dispatchReport(const uint8_t *data, uint32_t len) {
        if (!data || len == 0u || len > 32u || !reportDesc || !reportBuf || !reportLock) {
            return;
        }
        IOLockLock(reportLock);
        memcpy(reportBuf, data, len);
        reportDesc->setLength(len);
        const IOReturn rc = handleReport(reportDesc, 0u /* kIOHIDReportTypeInput */, 0u);
        IOLockUnlock(reportLock);
        if (rc == kIOReturnSuccess) {
            __atomic_fetch_add(&native_mtk_sensors_reports, 1u, __ATOMIC_RELAXED);
        }
    }
};

OSDefineMetaClassAndStructors(NativeMtkSensorDevice, IOHIDDevice)

bool NativeMtkSensorDevice::start(IOService *provider) {
    const MtkHidSensorSpec *spec = mtk_hid_sensor_spec(sensorKind);
    if (!spec) return false;

    reportLock = IOLockAlloc();
    reportDesc = IOBufferMemoryDescriptor::withCapacity(32u, kIODirectionOut, true);
    if (!reportLock || !reportDesc) {
        return false;
    }
    reportBuf = static_cast<uint8_t *>(reportDesc->getBytesNoCopy());
    if (!reportBuf) return false;
    memset(reportBuf, 0, 32u);

    setProperty("HIDDefaultBehavior", kOSBooleanTrue);
    setProperty("VendorID", 0x0E8Du, 32u);  // MediaTek VID
    setProperty("ProductID", static_cast<unsigned long long>(0x6789u + sensorKind), 32u);
    setProperty("LocationID", static_cast<unsigned long long>(0x53435000u + sensorKind), 32u);
    stampSensorProperties(this, sensorKind);

    if (sensorKind == MTK_HID_KIND_ORIENT) {
        OSDictionary *plugins = OSDictionary::withCapacity(1u);
        OSString *path = OSString::withCString(MTK_SPU_PLUGIN_PATH);
        if (plugins && path) {
            plugins->setObject(MTK_SPU_PLUGIN_UUID, path);
            setProperty("IOCFPlugInTypes", plugins);
        }
        OSSafeReleaseNULL(path);
        OSSafeReleaseNULL(plugins);
    }

    if (!IOHIDDevice::start(provider)) {
        return false;
    }
    stampChildInterfaces(this, sensorKind);
    __atomic_store_n(&gSensorDevices[sensorKind], this, __ATOMIC_RELEASE);
    return true;
}

void NativeMtkSensorDevice::stop(IOService *provider) {
    NativeMtkSensorDevice *expected = this;
    (void)__atomic_compare_exchange_n(&gSensorDevices[sensorKind], &expected, nullptr,
                                      false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    IOHIDDevice::stop(provider);
}

void NativeMtkSensorDevice::free() {
    OSSafeReleaseNULL(reportDesc);
    reportBuf = nullptr;
    if (reportLock) {
        IOLockFree(reportLock);
        reportLock = nullptr;
    }
    IOHIDDevice::free();
}

bool NativeMtkSensorDevice::handleOpen(IOService *client, IOOptionBits options, void *argument) {
    const bool ok = IOHIDDevice::handleOpen(client, options, argument);
    if (ok) {
        stampChildInterfaces(this, sensorKind);
        if (client && (client->metaCast("IOHIDEventDriver") || client->metaCast("IOHIDInterface"))) {
            stampSensorProperties(client, sensorKind);
        }
    }
    return ok;
}

IOReturn NativeMtkSensorDevice::newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                              OSDictionary *properties, IOUserClient **handler) {
    if (sensorKind == MTK_HID_KIND_ORIENT && type == MTK_SPU_CLIENT_TYPE) {
        if (!handler) return kIOReturnBadArgument;
        NativeMtkSpuClient *uc = new NativeMtkSpuClient;
        if (!uc) return kIOReturnNoMemory;
        if (!uc->initWithTask(owningTask, securityID, type, properties) || !uc->attach(this)) {
            uc->release();
            return kIOReturnError;
        }
        if (!uc->start(this)) {
            uc->detach(this);
            uc->release();
            return kIOReturnError;
        }
        *handler = uc;
        return kIOReturnSuccess;
    }
    return IOHIDDevice::newUserClient(owningTask, securityID, type, properties, handler);
}

namespace {

static void replayOrientationState() {
    const int32_t st = __atomic_load_n(&native_mtk_sensors_orient, __ATOMIC_ACQUIRE);
    NativeMtkSensorDevice *dev = __atomic_load_n(&gSensorDevices[MTK_HID_KIND_ORIENT], __ATOMIC_ACQUIRE);
    if (!dev || st < MTK_ORIENT_PORTRAIT || st >= MTK_ORIENT_STATES) return;
    uint8_t r[10];
    const uint64_t ts = mach_absolute_time();
    mtk_hid_pack_orient_report(r, 0u, ts);
    dev->dispatchReport(r, sizeof(r));
    mtk_hid_pack_orient_report(r, static_cast<uint8_t>(1u << st), ts);
    dev->dispatchReport(r, sizeof(r));
}

// ---------------------------------------------------------------------------
// MT6789 SCP RV55 Sensorhub background bring-up & polling manager.
// ---------------------------------------------------------------------------
struct MtkScpHubState {
    IOMemoryMap *cfgMap      = nullptr;
    IOMemoryMap *mbox1Map    = nullptr;
    IOMemoryMap *mbox2Map    = nullptr;
    IOMemoryMap *mbox3Map    = nullptr;
    IOMemoryMap *infracfgMap = nullptr;
    IOMemoryMap *topckgenMap = nullptr;
    IOMemoryMap *pioMap      = nullptr;
    IOMemoryMap *iocfgBlMap  = nullptr;
    IOMemoryMap *iocfgRtMap  = nullptr;
    IOMemoryMap *shmMap      = nullptr;
    IOMemoryMap *sramLogMap  = nullptr;

    MtkScpTransport    xport{};
    MtkOrientState     orient{};
    MtkScpPmicSnapshot pmicSnap{};

    uint32_t gainByType[MTK_SCP_SENSOR_MAX_TYPE]{};
    uint32_t loggedTypesMask = 0u;
    uint32_t pollMs          = kDefaultPollMs;
    bool     wantOrient      = true;
    bool     wantGyro        = true;
    bool     wantAls         = true;
    bool     diag            = false;
    uint32_t lastAlsSent     = 0xFFFFFFFFu;
    uint64_t lastAlsMs       = 0u;
    uint64_t lastDiagMs      = 0u;
};

static MtkScpHubState *gHub = nullptr;

static void releaseHubMaps(MtkScpHubState *h) {
    if (!h) return;
    OSSafeReleaseNULL(h->sramLogMap);
    OSSafeReleaseNULL(h->shmMap);
    OSSafeReleaseNULL(h->iocfgRtMap);
    OSSafeReleaseNULL(h->iocfgBlMap);
    OSSafeReleaseNULL(h->pioMap);
    OSSafeReleaseNULL(h->topckgenMap);
    OSSafeReleaseNULL(h->infracfgMap);
    OSSafeReleaseNULL(h->mbox3Map);
    OSSafeReleaseNULL(h->mbox2Map);
    OSSafeReleaseNULL(h->mbox1Map);
    OSSafeReleaseNULL(h->cfgMap);
}

static bool probeHardwarePresent(MtkScpHubState *h) {
    // Gate 1: Verify scp_share_mem [0x8F000000, 0x8F6B0000) does NOT overlap XNU RAM.
    if (!mtk_scp_shm_disjoint_from_ram(MTK_SCP_SHARE_PHYS, MTK_SCP_SHARE_SIZE,
                                       static_cast<uint64_t>(gPhysBase),
                                       static_cast<uint64_t>(gPhysSize))) {
        IOLog("NativeMtkSensors: scp_share 0x%llx overlaps XNU RAM [0x%lx..0x%lx] (QEMU/non-MT6789); skipping\n",
              MTK_SCP_SHARE_PHYS, gPhysBase, gPhysBase + gPhysSize);
        return false;
    }

    h->cfgMap      = mapMmio(MTK_SCP_CFG_PHYS, MTK_SCP_CFG_SIZE, kIOMapInhibitCache);
    h->mbox1Map    = mapMmio(MTK_SCP_MBOX1_PHYS, MTK_SCP_MBOX_SIZE, kIOMapInhibitCache);
    h->mbox2Map    = mapMmio(MTK_SCP_MBOX2_PHYS, MTK_SCP_MBOX_SIZE, kIOMapInhibitCache);
    h->mbox3Map    = mapMmio(MTK_SCP_MBOX3_PHYS, MTK_SCP_MBOX_SIZE, kIOMapInhibitCache);
    h->infracfgMap = mapMmio(MTK_SCP_INFRACFG_PHYS, MTK_SCP_INFRACFG_SIZE, kIOMapInhibitCache);
    h->topckgenMap = mapMmio(MTK_SCP_TOPCKGEN_PHYS, MTK_SCP_TOPCKGEN_SIZE, kIOMapInhibitCache);
    h->pioMap      = mapMmio(MTK_SCP_PIO_PHYS, MTK_SCP_PIO_SIZE, kIOMapInhibitCache);
    h->iocfgBlMap  = mapMmio(MTK_SCP_IOCFG_BL_PHYS, MTK_SCP_IOCFG_SIZE, kIOMapInhibitCache);
    h->iocfgRtMap  = mapMmio(MTK_SCP_IOCFG_RT_PHYS, MTK_SCP_IOCFG_SIZE, kIOMapInhibitCache);

    if (!h->cfgMap || !h->mbox1Map || !h->mbox2Map || !h->mbox3Map ||
        !h->infracfgMap || !h->pioMap) {
        releaseHubMaps(h);
        return false;
    }

    auto *cfg  = reinterpret_cast<volatile uint8_t *>(h->cfgMap->getVirtualAddress());
    auto *mb1  = reinterpret_cast<volatile uint8_t *>(h->mbox1Map->getVirtualAddress());
    auto *mb2  = reinterpret_cast<volatile uint8_t *>(h->mbox2Map->getVirtualAddress());
    auto *inf  = reinterpret_cast<volatile uint8_t *>(h->infracfgMap->getVirtualAddress());
    auto *pio  = reinterpret_cast<volatile uint8_t *>(h->pioMap->getVirtualAddress());

    // Gate 2: Verify real MT6789 silicon MMIO (QEMU unmapped addresses return 0xFFFFFFFF).
    const uint32_t vCfg = mtk_scp_read32(cfg, MTK_SCP_TO_SPM_REG);
    const uint32_t vMb1 = mtk_scp_read32(mb1, MTK_MBOX_CLR_IRQ_OFF);
    const uint32_t vMb2 = mtk_scp_read32(mb2, MTK_MBOX_CLR_IRQ_OFF);
    const uint32_t vInf = mtk_scp_read32(inf, MTK_INFRACFG_SCP_IRQ_SET);
    const uint32_t vPio = mtk_scp_read32(pio, 0x0040u); // GPIO_DIR4
    if (vCfg == 0xFFFFFFFFu || vMb1 == 0xFFFFFFFFu || vMb2 == 0xFFFFFFFFu ||
        vInf == 0xFFFFFFFFu || vPio == 0xFFFFFFFFu) {
        IOLog("NativeMtkSensors: MT6789 SCP MMIO absent (cfg=0x%x mb1=0x%x mb2=0x%x inf=0x%x pio=0x%x); skipping\n",
              vCfg, vMb1, vMb2, vInf, vPio);
        releaseHubMaps(h);
        return false;
    }

    h->shmMap = mapMmio(MTK_SCP_SHARE_PHYS, MTK_SCP_SHARE_SIZE, kIOMapWriteCombineCache);
    if (!h->shmMap) {
        IOLog("NativeMtkSensors: failed to map scp_share_mem 0x%llx\n", MTK_SCP_SHARE_PHYS);
        releaseHubMaps(h);
        return false;
    }
    // Optional SCP RV55 core0 SRAM circular boot-log page (mapped strictly after Gate 1+2).
    h->sramLogMap = mapMmio(MTK_SCP_SRAM_LOG_PHYS, MTK_SCP_SRAM_LOG_SIZE, kIOMapInhibitCache);

    h->xport.cfg      = cfg;
    h->xport.mbox1    = mb1;
    h->xport.mbox2    = mb2;
    h->xport.mbox3    = reinterpret_cast<volatile uint8_t *>(h->mbox3Map->getVirtualAddress());
    h->xport.infracfg = inf;
    h->xport.topckgen = h->topckgenMap
        ? reinterpret_cast<volatile uint8_t *>(h->topckgenMap->getVirtualAddress()) : nullptr;
    h->xport.pio      = pio;
    h->xport.iocfg_bl = h->iocfgBlMap
        ? reinterpret_cast<volatile uint8_t *>(h->iocfgBlMap->getVirtualAddress()) : nullptr;
    h->xport.iocfg_rt = h->iocfgRtMap
        ? reinterpret_cast<volatile uint8_t *>(h->iocfgRtMap->getVirtualAddress()) : nullptr;
    h->xport.shm_virt = reinterpret_cast<volatile uint8_t *>(h->shmMap->getVirtualAddress());
    h->xport.shm_phys = MTK_SCP_SHARE_PHYS;
    h->xport.shm_size = static_cast<uint32_t>(MTK_SCP_SHARE_SIZE);
    h->xport.delay_us = scpDelayUs;
    h->xport.sleep_ms = scpSleepMs;
    h->xport.now_us   = scpNowUs;

    // Configure SCP I2C0/I2C2 + GPIO2 (EINT2) pins synchronously on CPU0 BEFORE
    // spawning scpWorkerThread and BEFORE _native_ilitek_touch_late_probe() so
    // non-atomic iocfg_bl/iocfg_rt RMWs cannot race under smp=1.
    mtk_scp_configure_pins_and_clock(&h->xport);
    return true;
}

static void dumpScpSramLog(MtkScpHubState *h, const char *reason) {
    if (!h || !h->sramLogMap) return;
    if (mtk_scp_awake_ipc(&h->xport, MTK_SCP_AWAKE_LOCK_BIT) != 0) {
        IOLog("NativeMtkSensors: SCP SRAM log skipped (%s: awake_lock failed)\n", reason);
        return;
    }
    uint8_t *raw = static_cast<uint8_t *>(IOMalloc(MTK_SCP_SRAM_LOG_BUF_LEN));
    if (!raw) {
        (void)mtk_scp_awake_ipc(&h->xport, MTK_SCP_AWAKE_UNLOCK_BIT);
        return;
    }
    auto *sram = reinterpret_cast<volatile uint8_t *>(h->sramLogMap->getVirtualAddress());
    mtk_scp_read_words(raw, sram + MTK_SCP_SRAM_LOG_BUF_OFF, MTK_SCP_SRAM_LOG_BUF_LEN);
    (void)mtk_scp_awake_ipc(&h->xport, MTK_SCP_AWAKE_UNLOCK_BIT);

    static constexpr uint32_t kMaxLines = 6u;
    char lines[kMaxLines][MTK_SCP_LOG_LINE_MAX];
    uint32_t n = mtk_scp_extract_sram_log_lines(raw, MTK_SCP_SRAM_LOG_BUF_LEN, lines, kMaxLines, 1);
    if (n == 0u) {
        n = mtk_scp_extract_sram_log_lines(raw, MTK_SCP_SRAM_LOG_BUF_LEN, lines, 2u, 0);
    }
    for (uint32_t i = 0u; i < n; ++i) {
        IOLog("NativeMtkSensors[SCP-LOG:%s#%u]: %s\n", reason, i, lines[i]);
    }
    IOFree(raw, MTK_SCP_SRAM_LOG_BUF_LEN);
}

static bool bootScpCore0(MtkScpHubState *h) {
    MtkScpTransport *t = &h->xport;
    // Let synchronous _native_ilitek_touch_late_probe() + NativeIlitekTouch::start()
    // finish on CPU0 so non-atomic iocfg_bl RMWs never race under smp=1.
    IOSleep(300);

    // Ensure PMIC sensor power rails (VIO18, VIO28, VLDO28 @ 2.8 V) are ON
    // before re-asserting I2C0/I2C2 pull-ups and releasing SCP Core 0 reset.
    if (mtk_pwrap_available()) {
        const uint8_t newlyOn = mtk_scp_enable_sensor_rails(
            scpPmicRead16, scpPmicWrite16, nullptr, &h->pmicSnap);
        IOLog("NativeMtkSensors: pmic swcid=0x%04x vio18=0x%x->0x%x vio28=0x%x->0x%x vldo28=0x%x->0x%x (ana=0x%x on=%u)\n",
              h->pmicSnap.swcid,
              h->pmicSnap.vio18_pre, h->pmicSnap.vio18_post,
              h->pmicSnap.vio28_pre, h->pmicSnap.vio28_post,
              h->pmicSnap.vldo28_pre, h->pmicSnap.vldo28_post,
              h->pmicSnap.vldo28_ana_pre, newlyOn);
        if (newlyOn > 0u) {
            IOSleep(5); // LDO ramp + sensor POR (stk833x POR <= 2 ms)
        }
    }

    mtk_scp_configure_pins_and_clock(t);

    // Clear any stale mbox1/2/3 IRQ status before releasing SCP reset.
    const uint32_t st1 = mtk_scp_read32(t->mbox1, MTK_MBOX_CLR_IRQ_OFF);
    if (st1 && st1 != 0xFFFFFFFFu) mtk_scp_write32(t->mbox1, MTK_MBOX_CLR_IRQ_OFF, st1);
    const uint32_t st2 = mtk_scp_read32(t->mbox2, MTK_MBOX_CLR_IRQ_OFF);
    if (st2 && st2 != 0xFFFFFFFFu) mtk_scp_write32(t->mbox2, MTK_MBOX_CLR_IRQ_OFF, st2);
    const uint32_t st3 = mtk_scp_read32(t->mbox3, MTK_MBOX_CLR_IRQ_OFF);
    if (st3 && st3 != 0xFFFFFFFFu) mtk_scp_write32(t->mbox3, MTK_MBOX_CLR_IRQ_OFF, st3);

    native_mtk_sensors_stage = 4u;
    (void)mtkSmcCall(MTK_SIP_SCP_DVFS_CONTROL, MTK_SCP_DVFS_RESOURCE_REQ, MTK_SCP_REQ_26M, 0u);
    (void)mtkSmcCall(MTK_SIP_TINYSYS_SCP_CONTROL, MTK_SCP_KERNEL_OP_RESET_RELEASE, 0u, 0u);

    // Poll mbox1 BIT(15) or mbox3 BIT(15) up to 5 seconds for SCP RV55 boot ready.
    bool booted = false;
    const uint64_t deadline = scpNowUs() + 5000000ULL;
    while (scpNowUs() < deadline) {
        const uint32_t s1 = mtk_scp_read32(t->mbox1, MTK_MBOX_CLR_IRQ_OFF);
        if ((s1 != 0xFFFFFFFFu) && (s1 & MTK_MBOX1_RECV_READY0_BIT)) {
            mtk_scp_write32(t->cfg, MTK_SCP_TO_SPM_REG, 1u);
            mtk_scp_write32(t->mbox1, MTK_MBOX_CLR_IRQ_OFF, s1);
            booted = true;
            break;
        }
        const uint32_t s3 = mtk_scp_read32(t->mbox3, MTK_MBOX_CLR_IRQ_OFF);
        if ((s3 != 0xFFFFFFFFu) && (s3 & MTK_MBOX3_RECV_READY1_BIT)) {
            mtk_scp_write32(t->cfg, MTK_SCP_TO_SPM_REG, 1u);
            mtk_scp_write32(t->mbox3, MTK_MBOX_CLR_IRQ_OFF, s3);
            booted = true;
            break;
        }
        IOSleep(10);
    }

    if (!booted) {
        (void)mtkSmcCall(MTK_SIP_SCP_DVFS_CONTROL, MTK_SCP_DVFS_RESOURCE_REQ, MTK_SCP_REQ_RELEASE, 0u);
        IOLog("NativeMtkSensors: SCP RV55 boot ready timeout (5s)\n");
        return false;
    }

    mtk_scp_write32(t->cfg, MTK_SCP_TO_SPM_REG, 0xFFu);
    (void)mtkSmcCall(MTK_SIP_SCP_DVFS_CONTROL, MTK_SCP_DVFS_RESOURCE_REQ, MTK_SCP_REQ_RELEASE, 0u);

    // Sensorhub 2.0 READY handshake (up to 10 seconds, matching mtk_scp_sensorhub.c:1138).
    t->sens_ready = 0u;
    const int readyTx = mtk_scp_send_notify(t, MTK_SCP_SENSOR_INVALID, MTK_SENS_NOTIFY_READY_CMD);
    if (readyTx != 0) {
        IOLog("NativeMtkSensors: READY notify TX failed (%d)\n", readyTx);
        return false;
    }
    const uint64_t readyDeadline = scpNowUs() + 10000000ULL;
    while (!t->sens_ready && scpNowUs() < readyDeadline) {
        (void)mtk_scp_poll_mbox2(t);
        if (!t->sens_ready) IOSleep(10);
    }
    if (!t->sens_ready) {
        IOLog("NativeMtkSensors: Sensorhub 2.0 READY handshake timeout\n");
        return false;
    }

    const int shmRc = mtk_scp_configure_share_mem(t);
    if (shmRc != 0) {
        IOLog("NativeMtkSensors: SHM ring config failed (%d)\n", shmRc);
        return false;
    }

    native_mtk_sensors_stage = 5u;
    return true;
}

static bool discoverSensors(MtkScpHubState *h) {
    MtkScpTransport *t = &h->xport;
    if (!t->list_shm) return false;

    // SCP RV32 broadcast_task_init_wait() waits at most 200 ms before emitting
    // EVENT_READY, while task 0 probes msa321 (I2C0 0x62, 4 retries) -> stk833x
    // (I2C0 0x0F, 3 retries). If ACCEL is absent on round 0, retry LIST across
    // progressive delays up to ~3.5 s (0 ms extra delay when ACCEL is ready).
    static constexpr uint32_t kRetryDelaysMs[6] = {0u, 250u, 500u, 750u, 1000u, 1000u};

    uint32_t foundMask = 0u;
    uint32_t allTypesMask = 0u;
    bool anyListOk = false;

    for (unsigned round = 0u; round < 6u; ++round) {
        if (kRetryDelaysMs[round] > 0u) {
            IOSleep(kRetryDelaysMs[round]);
        }

        bool gotList = false;
        for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
            mtk_scp_write32(t->list_shm, 0u, 0u); // rp = 0 (matches mtk_scp_sensorhub.c:1066)
            t->have_list_wp = 0u;
            if (mtk_scp_send_notify(t, MTK_SCP_SENSOR_INVALID, MTK_SENS_NOTIFY_LIST_CMD) != 0) {
                continue;
            }
            const uint64_t deadline = scpNowUs() + 1000000ULL;
            while (!t->have_list_wp && scpNowUs() < deadline) {
                (void)mtk_scp_poll_mbox2(t);
                if (!t->have_list_wp) IOSleep(10);
            }
            if (t->have_list_wp) {
                gotList = true;
                break;
            }
        }
        if (!gotList) {
            continue;
        }

        MtkScpShmInfo chunk[16];
        for (unsigned drain = 0u; drain < 16u; ++drain) {
            const int32_t bytes = mtk_scp_shm_ring_read(t->list_shm, t->list_wp, chunk,
                                                        sizeof(chunk), sizeof(chunk[0]));
            if (bytes <= 0) break;
            anyListOk = true;
            const uint32_t count = static_cast<uint32_t>(bytes) / sizeof(chunk[0]);
            for (uint32_t i = 0u; i < count; ++i) {
                const uint8_t st = chunk[i].sensor_type;
                if (st < 32u) {
                    allTypesMask |= (1u << st);
                }
                if (st < MTK_SCP_SENSOR_MAX_TYPE && chunk[i].gain > 0u) {
                    h->gainByType[st] = chunk[i].gain;
                    if (st == MTK_SCP_SENSOR_ACCEL) foundMask |= (1u << MTK_HID_KIND_ACCEL);
                    else if (st == MTK_SCP_SENSOR_GYRO) foundMask |= (1u << MTK_HID_KIND_GYRO);
                    else if (st == MTK_SCP_SENSOR_LIGHT) foundMask |= (1u << MTK_HID_KIND_ALS);
                    const uint32_t logBit = (st < 32u) ? (1u << st) : 0u;
                    if (logBit == 0u || (h->loggedTypesMask & logBit) == 0u) {
                        h->loggedTypesMask |= logBit;
                        char hwName[17];
                        memcpy(hwName, chunk[i].name, 16u);
                        hwName[16] = '\0';
                        IOLog("NativeMtkSensors: found type=%u hw='%s' gain=%u (round=%u)\n",
                              st, hwName, chunk[i].gain, round);
                    }
                }
            }
        }

        if ((foundMask & (1u << MTK_HID_KIND_ACCEL)) != 0u) {
            break;
        }
    }

    if (!anyListOk) {
        IOLog("NativeMtkSensors: sensor LIST query timeout/empty\n");
        dumpScpSramLog(h, "list-fail");
        return false;
    }

    if ((foundMask & (1u << MTK_HID_KIND_ACCEL)) && h->wantOrient) {
        foundMask |= (1u << MTK_HID_KIND_ORIENT);
    }
    native_mtk_sensors_found_mask = foundMask;
    native_mtk_sensors_all_types_mask = allTypesMask;

    if ((foundMask & (1u << MTK_HID_KIND_ACCEL)) == 0u) {
        IOLog("NativeMtkSensors: ACCEL absent after LIST retries (found=0x%x all_types=0x%x)\n",
              foundMask, allTypesMask);
        dumpScpSramLog(h, "no-accel");
    } else if (h->diag) {
        dumpScpSramLog(h, "boot");
    }
    return foundMask != 0u;
}

static bool publishHidDevices(MtkScpHubState *h) {
    uint32_t wantMask = 0u;
    const uint32_t found = native_mtk_sensors_found_mask;
    if (found & (1u << MTK_HID_KIND_ACCEL))  wantMask |= (1u << MTK_HID_KIND_ACCEL);
    if ((found & (1u << MTK_HID_KIND_ORIENT)) && h->wantOrient) wantMask |= (1u << MTK_HID_KIND_ORIENT);
    if ((found & (1u << MTK_HID_KIND_GYRO)) && h->wantGyro)     wantMask |= (1u << MTK_HID_KIND_GYRO);
    if ((found & (1u << MTK_HID_KIND_ALS)) && h->wantAls)       wantMask |= (1u << MTK_HID_KIND_ALS);
    if (wantMask == 0u) return false;

    (void)registerSensorPersonalities(wantMask);

    IOService *provider = nullptr;
    bool providerRetained = false;
    if (OSDictionary *matching = IOService::serviceMatching("IOHIDResource")) {
        provider = IOService::waitForMatchingService(matching, 5000000000ULL);
        matching->release();
        providerRetained = (provider != nullptr);
    }
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkSensors: IOHIDResource and IOResources unavailable\n");
        return false;
    }

    uint32_t pubMask = 0u;
    for (uint32_t kind = 0u; kind < MTK_HID_KIND_COUNT; ++kind) {
        if ((wantMask & (1u << kind)) == 0u) continue;
        NativeMtkSensorDevice *dev = new NativeMtkSensorDevice;
        if (!dev) continue;
        dev->setSensorKind(kind);
        if (!dev->init() || !dev->attach(provider)) {
            dev->release();
            continue;
        }
        if (!dev->start(provider)) {
            dev->detach(provider);
            dev->release();
            continue;
        }
        pubMask |= (1u << kind);
        dev->release();
    }

    if (providerRetained) {
        provider->release();
    }
    native_mtk_sensors_published_mask = pubMask;
    native_mtk_sensors_stage = 6u;
    IOLog("NativeMtkSensors: published HID sensor mask=0x%x\n", pubMask);
    return pubMask != 0u;
}

static void enableActiveSensors(MtkScpHubState *h) {
    const uint32_t pub = native_mtk_sensors_published_mask;
    MtkScpSensBatch batch;
    batch.latency_ns = 0;

    if (pub & (1u << MTK_HID_KIND_ACCEL)) {
        batch.delay_ns = 50000000LL; // 50 ms (20 Hz), exact Linux mtk_scp_sensorhub.c cadence
        if (mtk_scp_send_ctrl(&h->xport, MTK_SCP_SENSOR_ACCEL,
                              MTK_SENS_CTRL_ENABLE_CMD, &batch, sizeof(batch)) != 0) {
            __atomic_fetch_add(&native_mtk_sensors_errors, 1u, __ATOMIC_RELAXED);
        }
    }
    if (pub & (1u << MTK_HID_KIND_GYRO)) {
        batch.delay_ns = 50000000LL; // 50 ms (20 Hz)
        if (mtk_scp_send_ctrl(&h->xport, MTK_SCP_SENSOR_GYRO,
                              MTK_SENS_CTRL_ENABLE_CMD, &batch, sizeof(batch)) != 0) {
            __atomic_fetch_add(&native_mtk_sensors_errors, 1u, __ATOMIC_RELAXED);
        }
    }
    if (pub & (1u << MTK_HID_KIND_ALS)) {
        batch.delay_ns = 200000000LL; // 200 ms (5 Hz) ALS cadence
        if (mtk_scp_send_ctrl(&h->xport, MTK_SCP_SENSOR_LIGHT,
                              MTK_SENS_CTRL_ENABLE_CMD, &batch, sizeof(batch)) != 0) {
            __atomic_fetch_add(&native_mtk_sensors_errors, 1u, __ATOMIC_RELAXED);
        }
    }
}

static void processDataSample(MtkScpHubState *h, const MtkScpShmData *d) {
    if (d->action != MTK_SCP_ACTION_DATA || d->sensor_type >= MTK_SCP_SENSOR_MAX_TYPE) {
        return;
    }
    const uint32_t gain = h->gainByType[d->sensor_type];
    if (gain == 0u) return;

    if (d->sensor_type == MTK_SCP_SENSOR_ACCEL) {
        int32_t dev[3];
        mtk_scp_apply_cpday11_mount(d->value, dev);
        const int32_t ax = mtk_scp_accel_to_ios_q16(dev[0], gain);
        const int32_t ay = mtk_scp_accel_to_ios_q16(dev[1], gain);
        const int32_t az = mtk_scp_accel_to_ios_q16(dev[2], gain);

        native_mtk_sensors_last_accel[0] = ax;
        native_mtk_sensors_last_accel[1] = ay;
        native_mtk_sensors_last_accel[2] = az;
        __atomic_fetch_add(&native_mtk_sensors_samples[MTK_HID_KIND_ACCEL], 1u, __ATOMIC_RELAXED);

        if (NativeMtkSensorDevice *aDev = __atomic_load_n(&gSensorDevices[MTK_HID_KIND_ACCEL], __ATOMIC_ACQUIRE)) {
            uint8_t r[13];
            mtk_hid_pack_3axis_report(r, ax, ay, az);
            aDev->dispatchReport(r, sizeof(r));
        }

        const int newOrient = mtk_orient_update(&h->orient, ax, ay, az, scpNowMs());
        if (newOrient >= MTK_ORIENT_PORTRAIT && newOrient < MTK_ORIENT_STATES) {
            __atomic_store_n(&native_mtk_sensors_orient, newOrient, __ATOMIC_RELEASE);
            __atomic_fetch_add(&native_mtk_sensors_samples[MTK_HID_KIND_ORIENT], 1u, __ATOMIC_RELAXED);
            if (h->diag) {
                IOLog("NativeMtkSensors: orientation -> %d (accel_q16=%d,%d,%d)\n",
                      newOrient, ax, ay, az);
            }
            if (NativeMtkSensorDevice *oDev = __atomic_load_n(&gSensorDevices[MTK_HID_KIND_ORIENT], __ATOMIC_ACQUIRE)) {
                uint8_t r[10];
                mtk_hid_pack_orient_report(r, static_cast<uint8_t>(1u << newOrient), mach_absolute_time());
                oDev->dispatchReport(r, sizeof(r));
            }
        }
    } else if (d->sensor_type == MTK_SCP_SENSOR_GYRO) {
        int32_t dev[3];
        mtk_scp_apply_cpday11_mount(d->value, dev);
        const int32_t gx = mtk_scp_gyro_to_ios_q16(dev[0], gain);
        const int32_t gy = mtk_scp_gyro_to_ios_q16(dev[1], gain);
        const int32_t gz = mtk_scp_gyro_to_ios_q16(dev[2], gain);
        __atomic_fetch_add(&native_mtk_sensors_samples[MTK_HID_KIND_GYRO], 1u, __ATOMIC_RELAXED);

        if (NativeMtkSensorDevice *gDev = __atomic_load_n(&gSensorDevices[MTK_HID_KIND_GYRO], __ATOMIC_ACQUIRE)) {
            uint8_t r[13];
            mtk_hid_pack_3axis_report(r, gx, gy, gz);
            gDev->dispatchReport(r, sizeof(r));
        }
    } else if (d->sensor_type == MTK_SCP_SENSOR_LIGHT) {
        const uint32_t lux = mtk_scp_light_to_lux(d->value[0], gain);
        const uint64_t now = scpNowMs();
        __atomic_store_n(&native_mtk_sensors_last_lux, lux, __ATOMIC_RELEASE);
        __atomic_fetch_add(&native_mtk_sensors_samples[MTK_HID_KIND_ALS], 1u, __ATOMIC_RELAXED);

        if (lux != h->lastAlsSent || (now - h->lastAlsMs) >= 500u) {
            h->lastAlsSent = lux;
            h->lastAlsMs = now;
            if (NativeMtkSensorDevice *lDev = __atomic_load_n(&gSensorDevices[MTK_HID_KIND_ALS], __ATOMIC_ACQUIRE)) {
                uint8_t r[5];
                mtk_hid_pack_als_report(r, lux);
                lDev->dispatchReport(r, sizeof(r));
            }
        }
    }
}

static void scpWorkerThread(void *arg, wait_result_t) {
    MtkScpHubState *h = static_cast<MtkScpHubState *>(arg);
    if (!h) {
        thread_terminate(current_thread());
        return;
    }

    mtk_orient_init(&h->orient);
    if (!bootScpCore0(h) || !discoverSensors(h) || !publishHidDevices(h)) {
        releaseHubMaps(h);
        gHub = nullptr;
        IOFree(h, sizeof(MtkScpHubState));
        thread_terminate(current_thread());
        return;
    }

    enableActiveSensors(h);
    native_mtk_sensors_stage = 7u;
    IOLog("NativeMtkSensors: streaming active (poll=%ums found=0x%x pub=0x%x)\n",
          h->pollMs, native_mtk_sensors_found_mask, native_mtk_sensors_published_mask);

    const uint64_t streamStartMs = scpNowMs();
    bool triedAccelRawFallback = false;

    MtkScpShmData batch[16];
    for (;;) {
        (void)mtk_scp_poll_mbox2(&h->xport);
        if (h->xport.have_data_wp && h->xport.data_shm) {
            const uint32_t wp = h->xport.data_wp;
            h->xport.have_data_wp = 0u;
            for (unsigned round = 0u; round < 8u; ++round) {
                const int32_t bytes = mtk_scp_shm_ring_read(
                    h->xport.data_shm, wp, batch, sizeof(batch), sizeof(batch[0]));
                if (bytes < 0) {
                    __atomic_fetch_add(&native_mtk_sensors_errors, 1u, __ATOMIC_RELAXED);
                    break;
                }
                if (bytes == 0) break;
                const uint32_t n = static_cast<uint32_t>(bytes) / sizeof(batch[0]);
                for (uint32_t i = 0u; i < n; ++i) {
                    processDataSample(h, &batch[i]);
                }
            }
        }
        const uint64_t now = scpNowMs();
        if (!triedAccelRawFallback &&
            (native_mtk_sensors_published_mask & (1u << MTK_HID_KIND_ACCEL)) != 0u &&
            native_mtk_sensors_samples[MTK_HID_KIND_ACCEL] == 0u &&
            now >= streamStartMs + 1000u) {
            triedAccelRawFallback = true;
            const int rawRc = mtk_scp_send_ctrl(&h->xport, MTK_SCP_SENSOR_ACCEL,
                                                MTK_SENS_CTRL_ENABLE_RAW_CMD, nullptr, 0u);
            if (rawRc != 0) {
                __atomic_fetch_add(&native_mtk_sensors_errors, 1u, __ATOMIC_RELAXED);
            }
            if (h->diag) {
                IOLog("NativeMtkSensors: accel ENABLE_RAW fallback rc=%d\n", rawRc);
            }
        }
        if (h->diag) {
            if (now >= h->lastDiagMs + 5000u) {
                h->lastDiagMs = now;
                const uint32_t m16 = h->xport.pio
                    ? mtk_scp_read32(h->xport.pio, MTK_PIO_MODE16) : 0u;
                const uint32_t din4 = h->xport.pio
                    ? mtk_scp_read32(h->xport.pio, MTK_PIO_DIN4) : 0u;
                const uint32_t i2c0Lines = (din4 >> 4) & 0x3u;
                const uint32_t bl50 = h->xport.iocfg_bl
                    ? mtk_scp_read32(h->xport.iocfg_bl, MTK_IOCFG_BL_IES_OFF) : 0u;
                const uint32_t bl60 = h->xport.iocfg_bl
                    ? mtk_scp_read32(h->xport.iocfg_bl, MTK_IOCFG_BL_PD_OFF) : 0u;
                const uint32_t bl80 = h->xport.iocfg_bl
                    ? mtk_scp_read32(h->xport.iocfg_bl, MTK_IOCFG_BL_PU_OFF) : 0u;
                const uint32_t blc0 = h->xport.iocfg_bl
                    ? mtk_scp_read32(h->xport.iocfg_bl, MTK_IOCFG_BL_RSEL_OFF) : 0u;
                const uint32_t bld0 = h->xport.iocfg_bl
                    ? mtk_scp_read32(h->xport.iocfg_bl, MTK_IOCFG_BL_SMT_OFF) : 0u;
                const uint32_t g2 = h->xport.pio
                    ? ((mtk_scp_read32(h->xport.pio, MTK_PIO_DIN0) >> 2) & 1u) : 0u;
                IOLog("NativeMtkSensors[DIAG]: a=%u o=%u(%d) g=%u l=%u(%u lux) rep=%u err=%u found=0x%x pub=0x%x all=0x%x m16=0x%x i2c0=%u bl=%x/%x/%x/%x/%x g2=%u pmic=%x/%x/%x/%x\n",
                      native_mtk_sensors_samples[MTK_HID_KIND_ACCEL],
                      native_mtk_sensors_samples[MTK_HID_KIND_ORIENT],
                      native_mtk_sensors_orient,
                      native_mtk_sensors_samples[MTK_HID_KIND_GYRO],
                      native_mtk_sensors_samples[MTK_HID_KIND_ALS],
                      native_mtk_sensors_last_lux,
                      native_mtk_sensors_reports,
                      native_mtk_sensors_errors,
                      native_mtk_sensors_found_mask,
                      native_mtk_sensors_published_mask,
                      native_mtk_sensors_all_types_mask,
                      m16, i2c0Lines, bl50, bl60, bl80, blc0, bld0, g2,
                      h->pmicSnap.swcid, h->pmicSnap.vio18_post,
                      h->pmicSnap.vio28_post, h->pmicSnap.vldo28_post);
            }
        }
        IOSleep(h->pollMs);
    }
}

} // namespace

// Entry point called by NativeMtkSensorsInit.cpp strictly AFTER IOHIDFamily &
// IOHIDEventDriver load and OSKextRegisterBoardClasses() constructs our metaclasses.
extern "C" void native_mtk_sensors_start_hub(void) {
    if (gHub) return;

    MtkScpHubState *h = static_cast<MtkScpHubState *>(IOMallocZero(sizeof(MtkScpHubState)));
    if (!h) return;

    uint32_t pollMs = kDefaultPollMs;
    if (PE_parse_boot_argn("mtk-sensors-poll-ms", &pollMs, sizeof(pollMs))) {
        if (pollMs < kMinPollMs) pollMs = kMinPollMs;
        if (pollMs > kMaxPollMs) pollMs = kMaxPollMs;
    }
    h->pollMs = pollMs;

    uint32_t v = 1u;
    PE_parse_boot_argn("mtk-sensors-orient", &v, sizeof(v));
    h->wantOrient = (v != 0u);
    v = 1u;
    PE_parse_boot_argn("mtk-sensors-gyro", &v, sizeof(v));
    h->wantGyro = (v != 0u);
    v = 1u;
    PE_parse_boot_argn("mtk-sensors-als", &v, sizeof(v));
    h->wantAls = (v != 0u);
    v = 0u;
    PE_parse_boot_argn("mtk-sensors-diag", &v, sizeof(v));
    h->diag = (v != 0u);

    if (!probeHardwarePresent(h)) {
        native_mtk_sensors_stage = 2u;
        IOFree(h, sizeof(MtkScpHubState));
        return;
    }

    native_mtk_sensors_stage = 3u;
    gHub = h;

    thread_t th = nullptr;
    if (kernel_thread_start(scpWorkerThread, h, &th) == KERN_SUCCESS) {
        thread_deallocate(th);
    } else {
        releaseHubMaps(h);
        gHub = nullptr;
        IOFree(h, sizeof(MtkScpHubState));
    }
}
