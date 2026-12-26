/*
 * NativeMtkSdCard: Coolpad CPDAY11 (MediaTek MT6789 MSDC1@11240000)
 * Removable MicroSD Card Storage Driver for UniXNU (iPadOS 17.7.11 / 21H461).
 *
 * Uses the exact runtime IOBlockStorageDevice metaclass reparenting +
 * 190-slot dispatch table pattern proven in NativeMtkUfs (zero external kext
 * link symbols; binds directly to prelinked com.apple.iokit.IOStorageFamily):
 *   - Publishes Removable=true, Ejectable=true, Secure Digital External
 *     protocol characteristics so IOBlockStorageDriver -> IOMedia ->
 *     IOGUIDPartitionScheme/IOFDiskPartitionScheme -> IOMediaBSDClient
 *     exposes FAT32/exFAT/APFS SD cards automatically in iPadOS Files.app.
 *   - 500 ms GPIO7 hot-plug card-detect poll timer on IOWorkLoop emits
 *     kIOMessageMediaStateHasChanged on insert/eject.
 *   - 64 KiB physically-contiguous 36-bit GPD+BD DMA bounce buffer with
 *     automatic PIO fallback.
 *
 * Overrides IOService::init(OSDictionary * = nullptr) at vtable slot 21
 * (safe against slot-13/21 dispatch mismatch). Zero __DATA,__mod_init_func,
 * zero FP/NEON instructions.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/OSAtomic.h>

#include "MtkMsdcHw.h"

extern "C" {
extern bool mtk_pwrap_available(void);
extern bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val);
extern bool mtk_pwrap_write16(uint16_t reg, uint16_t val);

volatile uint32_t native_mtk_sd_stage = 0U;
volatile int32_t  native_mtk_sd_meta_status = -1;
volatile uint32_t native_mtk_sd_stats[16] = { 0U };
}

namespace {

constexpr uint32_t kCdPollIntervalMs = 500U;
constexpr uint32_t kDmaBounceBytes = 64U * 1024U; /* 128 blocks per DMA chunk */
constexpr uint32_t kDmaDescBytes = 4096U;
constexpr uint32_t kMaxBlocksPerChunk = kDmaBounceBytes / MTK_SD_BLOCK_SIZE;

static inline uint32_t
mmio_read32(uintptr_t base, uint32_t off)
{
    uint32_t val = *reinterpret_cast<const volatile uint32_t *>(base + off);
    OSMemoryBarrier();
    return val;
}

static inline void
mmio_write32(uintptr_t base, uint32_t off, uint32_t val)
{
    OSMemoryBarrier();
    *reinterpret_cast<volatile uint32_t *>(base + off) = val;
    OSMemoryBarrier();
}

const OSMetaClass *gSdBlockMeta = nullptr;
uintptr_t gSdBlockDispatch[190] = { 0U };
uint8_t gSdPioBounce[kDmaBounceBytes];

} // namespace

class NativeMtkSdCard : public IOService {
    OSDeclareDefaultStructors(NativeMtkSdCard)

public:
    bool init(OSDictionary *dict = nullptr) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    void configureOptions(bool diag, bool cd_active_low, bool force_ro) {
        diag_enabled_ = diag;
        cd_active_low_ = cd_active_low;
        force_read_only_ = force_ro;
    }

    /* IOBlockStorageDevice virtual interface (dispatched via 190-slot vtable) */
    IOReturn doEjectMedia();
    IOReturn doSynchronizeCache();
    char *getVendorString();
    char *getProductString();
    char *getRevisionString();
    char *getAdditionalDeviceInfoString();
    IOReturn reportBlockSize(UInt64 *blockSize);
    IOReturn reportEjectability(bool *isEjectable);
    IOReturn reportMaxValidBlock(UInt64 *maxBlock);
    IOReturn reportMediaState(bool *mediaPresent, bool *changedState);
    IOReturn reportRemovability(bool *isRemovable);
    IOReturn reportWriteProtection(bool *isWriteProtected);
    IOReturn getWriteCacheState(bool *enabled);
    IOReturn setWriteCacheState(bool enabled);
    IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block,
                              UInt64 nblks, IOStorageAttributes *attributes,
                              IOStorageCompletion *completion);

private:
    static uint32_t hwRead32(void *ctx, uint32_t region, uint32_t offset);
    static void hwWrite32(void *ctx, uint32_t region, uint32_t offset, uint32_t val);
    static bool hwPmicRead16(void *ctx, uint16_t reg, uint16_t *out_val);
    static bool hwPmicWrite16(void *ctx, uint16_t reg, uint16_t val);
    static void hwDelayUs(void *ctx, uint32_t usec);

    static void cdTimerFired(OSObject *owner, IOTimerEventSource *sender);

    bool mapRegisters();
    void unmapRegisters();
    bool allocDmaBuffers();
    void freeDmaBuffers();
    bool installBlockMediaDispatch();
    void publishProtocolCharacteristics();
    void updateCardStringsLocked();
    void pollCardDetect();
    void updateTelemetryLocked();

    IOLock *hw_lock_ = nullptr;
    IOWorkLoop *work_loop_ = nullptr;
    IOTimerEventSource *cd_timer_ = nullptr;

    IOMemoryDescriptor *core_desc_ = nullptr;
    IOMemoryMap *core_map_ = nullptr;
    IOMemoryDescriptor *top_desc_ = nullptr;
    IOMemoryMap *top_map_ = nullptr;
    IOMemoryDescriptor *topck_desc_ = nullptr;
    IOMemoryMap *topck_map_ = nullptr;
    IOMemoryDescriptor *infra_desc_ = nullptr;
    IOMemoryMap *infra_map_ = nullptr;
    IOMemoryDescriptor *gpio_desc_ = nullptr;
    IOMemoryMap *gpio_map_ = nullptr;

    IOBufferMemoryDescriptor *dma_desc_buf_ = nullptr;
    IOMemoryMap *dma_desc_map_ = nullptr;
    IOBufferMemoryDescriptor *dma_data_buf_ = nullptr;
    IOMemoryMap *dma_data_map_ = nullptr;

    uintptr_t core_va_ = 0U;
    uintptr_t top_va_ = 0U;
    uintptr_t topck_va_ = 0U;
    uintptr_t infra_va_ = 0U;
    uintptr_t gpio_va_ = 0U;

    struct mtk_msdc_dev msdc_;

    bool diag_enabled_ = false;
    bool cd_active_low_ = false;
    bool force_read_only_ = false;
    bool media_online_ = false;
    bool media_changed_ = false;
    bool user_ejected_ = false;

    char vendor_str_[24] = "MediaTek";
    char product_str_[24] = "MT6789 MSDC1 SD";
    char revision_str_[16] = "1.0";
    char info_str_[32] = "CPDAY11 MicroSD";
};

OSDefineMetaClassAndStructors(NativeMtkSdCard, IOService)

namespace {

NativeMtkSdCard *sdDev(IOService *s) { return static_cast<NativeMtkSdCard *>(s); }

IOReturn sdEjectMedia(IOService *s) { return sdDev(s)->doEjectMedia(); }
IOReturn sdFormatMedia(IOService *, UInt64) { return kIOReturnUnsupported; }
UInt32   sdFormatCapacities(const IOService *, UInt64 *, UInt32) { return 0U; }
IOReturn sdSynchronizeCache(IOService *s) { return sdDev(s)->doSynchronizeCache(); }
char *   sdVendorString(IOService *s) { return sdDev(s)->getVendorString(); }
char *   sdProductString(IOService *s) { return sdDev(s)->getProductString(); }
char *   sdRevisionString(IOService *s) { return sdDev(s)->getRevisionString(); }
char *   sdAdditionalInfo(IOService *s) { return sdDev(s)->getAdditionalDeviceInfoString(); }
IOReturn sdReportBlockSize(IOService *s, UInt64 *v) { return sdDev(s)->reportBlockSize(v); }
IOReturn sdReportEjectability(IOService *s, bool *v) { return sdDev(s)->reportEjectability(v); }
IOReturn sdReportMaxValidBlock(IOService *s, UInt64 *v) { return sdDev(s)->reportMaxValidBlock(v); }
IOReturn sdReportMediaState(IOService *s, bool *p, bool *c) { return sdDev(s)->reportMediaState(p, c); }
IOReturn sdReportRemovability(IOService *s, bool *v) { return sdDev(s)->reportRemovability(v); }
IOReturn sdReportWriteProtection(IOService *s, bool *v) { return sdDev(s)->reportWriteProtection(v); }
IOReturn sdGetWriteCacheState(IOService *s, bool *v) { return sdDev(s)->getWriteCacheState(v); }
IOReturn sdSetWriteCacheState(IOService *s, bool v) { return sdDev(s)->setWriteCacheState(v); }
IOReturn sdAsyncReadWrite(IOService *s, IOMemoryDescriptor *buf, UInt64 blk, UInt64 cnt,
                          IOStorageAttributes *attr, IOStorageCompletion *comp) {
    return sdDev(s)->doAsyncReadWrite(buf, blk, cnt, attr, comp);
}
IOReturn sdRequestIdle(IOService *) { return kIOReturnUnsupported; }
IOReturn sdUnmap(IOService *, IOBlockStorageDeviceExtent *, UInt32, IOStorageUnmapOptions) {
    return kIOReturnUnsupported;
}
IOReturn sdSetPriority(IOService *, IOBlockStorageDeviceExtent *, UInt32, IOStoragePriority) {
    return kIOReturnUnsupported;
}
IOReturn sdSynchronize(IOService *s, UInt64, UInt64, IOStorageSynchronizeOptions) {
    return sdDev(s)->doSynchronizeCache();
}
IOReturn sdGetProvisionStatus(IOService *, UInt64, UInt64, UInt32 *,
                              IOBlockStorageProvisionDeviceExtent *,
                              IOStorageGetProvisionStatusOptions) {
    return kIOReturnUnsupported;
}

} // namespace

uint32_t
NativeMtkSdCard::hwRead32(void *ctx, uint32_t region, uint32_t offset)
{
    auto *self = static_cast<NativeMtkSdCard *>(ctx);
    uintptr_t base = 0U;
    switch (region) {
    case MTK_MSDC_REG_CORE:     base = self->core_va_; break;
    case MTK_MSDC_REG_TOP:      base = self->top_va_; break;
    case MTK_MSDC_REG_TOPCKGEN: base = self->topck_va_; break;
    case MTK_MSDC_REG_INFRACFG: base = self->infra_va_; break;
    case MTK_MSDC_REG_GPIO:     base = self->gpio_va_; break;
    default:                    return 0xFFFFFFFFU;
    }
    return (base != 0U) ? mmio_read32(base, offset) : 0xFFFFFFFFU;
}

void
NativeMtkSdCard::hwWrite32(void *ctx, uint32_t region, uint32_t offset, uint32_t val)
{
    auto *self = static_cast<NativeMtkSdCard *>(ctx);
    uintptr_t base = 0U;
    switch (region) {
    case MTK_MSDC_REG_CORE:     base = self->core_va_; break;
    case MTK_MSDC_REG_TOP:      base = self->top_va_; break;
    case MTK_MSDC_REG_TOPCKGEN: base = self->topck_va_; break;
    case MTK_MSDC_REG_INFRACFG: base = self->infra_va_; break;
    case MTK_MSDC_REG_GPIO:     base = self->gpio_va_; break;
    default:                    return;
    }
    if (base != 0U) {
        mmio_write32(base, offset, val);
    }
}

bool
NativeMtkSdCard::hwPmicRead16(void *ctx, uint16_t reg, uint16_t *out_val)
{
    (void)ctx;
    return mtk_pwrap_available() && mtk_pwrap_read16(reg, out_val);
}

bool
NativeMtkSdCard::hwPmicWrite16(void *ctx, uint16_t reg, uint16_t val)
{
    (void)ctx;
    return mtk_pwrap_available() && mtk_pwrap_write16(reg, val);
}

void
NativeMtkSdCard::hwDelayUs(void *ctx, uint32_t usec)
{
    (void)ctx;
    if (usec >= 2000U) {
        IOSleep(usec / 1000U);
    } else if (usec > 0U) {
        IODelay(usec);
    }
}

bool
NativeMtkSdCard::init(OSDictionary *dict)
{
    if (!IOService::init(dict)) {
        return false;
    }
    memset(&msdc_, 0, sizeof(msdc_));
    return true;
}

bool
NativeMtkSdCard::mapRegisters()
{
    core_desc_ = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_MSDC1_BASE), MTK_MSDC_MMIO_SIZE, kIODirectionInOut);
    top_desc_ = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_MSDC1_TOP_BASE), MTK_MSDC_MMIO_SIZE, kIODirectionInOut);
    topck_desc_ = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_MSDC_TOPCKGEN_BASE), MTK_MSDC_MMIO_SIZE, kIODirectionInOut);
    infra_desc_ = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_MSDC_INFRACFG_BASE), MTK_MSDC_MMIO_SIZE, kIODirectionInOut);
    gpio_desc_ = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_MSDC_GPIO_BASE), MTK_MSDC_MMIO_SIZE, kIODirectionInOut);

    if (!core_desc_ || !top_desc_ || !topck_desc_ || !infra_desc_ || !gpio_desc_) {
        unmapRegisters();
        return false;
    }

    core_map_ = core_desc_->map(kIOMapInhibitCache);
    top_map_ = top_desc_->map(kIOMapInhibitCache);
    topck_map_ = topck_desc_->map(kIOMapInhibitCache);
    infra_map_ = infra_desc_->map(kIOMapInhibitCache);
    gpio_map_ = gpio_desc_->map(kIOMapInhibitCache);
    if (!core_map_ || !top_map_ || !topck_map_ || !infra_map_ || !gpio_map_) {
        unmapRegisters();
        return false;
    }

    core_va_ = static_cast<uintptr_t>(core_map_->getVirtualAddress());
    top_va_ = static_cast<uintptr_t>(top_map_->getVirtualAddress());
    topck_va_ = static_cast<uintptr_t>(topck_map_->getVirtualAddress());
    infra_va_ = static_cast<uintptr_t>(infra_map_->getVirtualAddress());
    gpio_va_ = static_cast<uintptr_t>(gpio_map_->getVirtualAddress());
    return true;
}

void
NativeMtkSdCard::unmapRegisters()
{
    core_va_ = top_va_ = topck_va_ = infra_va_ = gpio_va_ = 0U;
    if (gpio_map_) { gpio_map_->release(); gpio_map_ = nullptr; }
    if (gpio_desc_) { gpio_desc_->release(); gpio_desc_ = nullptr; }
    if (infra_map_) { infra_map_->release(); infra_map_ = nullptr; }
    if (infra_desc_) { infra_desc_->release(); infra_desc_ = nullptr; }
    if (topck_map_) { topck_map_->release(); topck_map_ = nullptr; }
    if (topck_desc_) { topck_desc_->release(); topck_desc_ = nullptr; }
    if (top_map_) { top_map_->release(); top_map_ = nullptr; }
    if (top_desc_) { top_desc_->release(); top_desc_ = nullptr; }
    if (core_map_) { core_map_->release(); core_map_ = nullptr; }
    if (core_desc_) { core_desc_->release(); core_desc_ = nullptr; }
}

bool
NativeMtkSdCard::allocDmaBuffers()
{
    const IOOptionBits opts =
        static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);

    dma_desc_buf_ = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, opts, kDmaDescBytes, MSDC_DMA_ADDR_MASK);
    dma_data_buf_ = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, opts, kDmaBounceBytes, MSDC_DMA_ADDR_MASK);
    if (!dma_desc_buf_ || !dma_data_buf_) {
        freeDmaBuffers();
        return false;
    }

    if (dma_desc_buf_->prepare() != kIOReturnSuccess ||
        dma_data_buf_->prepare() != kIOReturnSuccess) {
        freeDmaBuffers();
        return false;
    }

    /*
     * Use kIOMapWriteCombineCache (MAIR_WRITECOMB=0x44, Normal Non-Cacheable)
     * instead of kIOMapInhibitCache (Device-nGnRnE) so ARMv8 DC ZVA (_bzero /
     * memset) and unaligned memcpy never raise an Alignment Fault panic.
     */
    dma_desc_map_ = dma_desc_buf_->map(kIOMapWriteCombineCache);
    dma_data_map_ = dma_data_buf_->map(kIOMapWriteCombineCache);
    if (!dma_desc_map_ || !dma_data_map_) {
        freeDmaBuffers();
        return false;
    }

    auto *desc_va = reinterpret_cast<uint8_t *>(dma_desc_map_->getVirtualAddress());
    auto *data_va = reinterpret_cast<uint8_t *>(dma_data_map_->getVirtualAddress());
    memset(desc_va, 0, kDmaDescBytes);
    memset(data_va, 0, kDmaBounceBytes);
    mtk_msdc_dma_barrier();

    IOByteCount desc_seg = 0U;
    IOByteCount data_seg = 0U;
    uint64_t desc_pa = static_cast<uint64_t>(dma_desc_buf_->getPhysicalSegment(0U, &desc_seg));
    uint64_t data_pa = static_cast<uint64_t>(dma_data_buf_->getPhysicalSegment(0U, &data_seg));
    if (desc_pa == 0ULL || data_pa == 0ULL ||
        desc_seg < kDmaDescBytes || data_seg < kDmaBounceBytes) {
        freeDmaBuffers();
        return false;
    }

    /* Place 2 GPDs at +0x00 and 1 BD at +0x100 (16-byte aligned) */
    auto *gpd = reinterpret_cast<struct mtk_msdc_gpd *>(desc_va);
    auto *bd = reinterpret_cast<struct mtk_msdc_bd *>(desc_va + 0x100U);
    mtk_msdc_set_dma_resources(&msdc_, gpd, desc_pa, bd, desc_pa + 0x100ULL,
                               data_va, data_pa, kDmaBounceBytes);
    return msdc_.dma_buf != nullptr;
}

void
NativeMtkSdCard::freeDmaBuffers()
{
    mtk_msdc_set_dma_resources(&msdc_, nullptr, 0ULL, nullptr, 0ULL, nullptr, 0ULL, 0U);
    if (dma_data_map_) { dma_data_map_->release(); dma_data_map_ = nullptr; }
    if (dma_desc_map_) { dma_desc_map_->release(); dma_desc_map_ = nullptr; }
    if (dma_data_buf_) {
        dma_data_buf_->complete();
        dma_data_buf_->release();
        dma_data_buf_ = nullptr;
    }
    if (dma_desc_buf_) {
        dma_desc_buf_->complete();
        dma_desc_buf_->release();
        dma_desc_buf_ = nullptr;
    }
}

bool
NativeMtkSdCard::installBlockMediaDispatch()
{
    const OSSymbol *name = OSSymbol::withCStringNoCopy("IOBlockStorageDevice");
    gSdBlockMeta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    if (name) {
        name->release();
    }
    if (!gSdBlockMeta) {
        IOLog("NativeMtkSdCard: IOBlockStorageDevice metaclass unavailable\n");
        return false;
    }

    /* Reparent NativeMtkSdCard metaclass to IOBlockStorageDevice (same as NativeMtkUfs) */
    constexpr unsigned kMetaSuperLinkOffset = 16U;
    auto *meta = reinterpret_cast<OSMetaClass *>(&gMetaClass);
    *reinterpret_cast<const OSMetaClass **>(
        reinterpret_cast<uint8_t *>(meta) + kMetaSuperLinkOffset) = gSdBlockMeta;

    uintptr_t *nativeVtable = *reinterpret_cast<uintptr_t **>(this);
    for (unsigned slot = 0U; slot < 168U; ++slot) {
        gSdBlockDispatch[slot] = nativeVtable[slot];
    }
    gSdBlockDispatch[168] = reinterpret_cast<uintptr_t>(&sdEjectMedia);
    gSdBlockDispatch[169] = reinterpret_cast<uintptr_t>(&sdFormatMedia);
    gSdBlockDispatch[170] = reinterpret_cast<uintptr_t>(&sdFormatCapacities);
    gSdBlockDispatch[171] = reinterpret_cast<uintptr_t>(&sdSynchronizeCache);
    gSdBlockDispatch[172] = reinterpret_cast<uintptr_t>(&sdVendorString);
    gSdBlockDispatch[173] = reinterpret_cast<uintptr_t>(&sdProductString);
    gSdBlockDispatch[174] = reinterpret_cast<uintptr_t>(&sdRevisionString);
    gSdBlockDispatch[175] = reinterpret_cast<uintptr_t>(&sdAdditionalInfo);
    gSdBlockDispatch[176] = reinterpret_cast<uintptr_t>(&sdReportBlockSize);
    gSdBlockDispatch[177] = reinterpret_cast<uintptr_t>(&sdReportEjectability);
    gSdBlockDispatch[178] = reinterpret_cast<uintptr_t>(&sdReportMaxValidBlock);
    gSdBlockDispatch[179] = reinterpret_cast<uintptr_t>(&sdReportMediaState);
    gSdBlockDispatch[180] = reinterpret_cast<uintptr_t>(&sdReportRemovability);
    gSdBlockDispatch[181] = reinterpret_cast<uintptr_t>(&sdReportWriteProtection);
    gSdBlockDispatch[182] = reinterpret_cast<uintptr_t>(&sdGetWriteCacheState);
    gSdBlockDispatch[183] = reinterpret_cast<uintptr_t>(&sdSetWriteCacheState);
    gSdBlockDispatch[184] = reinterpret_cast<uintptr_t>(&sdAsyncReadWrite);
    gSdBlockDispatch[185] = reinterpret_cast<uintptr_t>(&sdRequestIdle);
    gSdBlockDispatch[186] = reinterpret_cast<uintptr_t>(&sdUnmap);
    gSdBlockDispatch[187] = reinterpret_cast<uintptr_t>(&sdSetPriority);
    gSdBlockDispatch[188] = reinterpret_cast<uintptr_t>(&sdSynchronize);
    gSdBlockDispatch[189] = reinterpret_cast<uintptr_t>(&sdGetProvisionStatus);

    *reinterpret_cast<uintptr_t **>(this) = gSdBlockDispatch;
    return setProperty(kIOBlockStorageDeviceTypeKey, kIOBlockStorageDeviceTypeGeneric);
}

void
NativeMtkSdCard::publishProtocolCharacteristics()
{
    setName("msdc1-sdcard");

    OSDictionary *proto = OSDictionary::withCapacity(2U);
    if (proto != nullptr) {
        OSString *ic = OSString::withCString(kIOPropertyPhysicalInterconnectTypeSecureDigital);
        OSString *loc = OSString::withCString(kIOPropertyExternalKey);
        if (ic) { proto->setObject(kIOPropertyPhysicalInterconnectTypeKey, ic); ic->release(); }
        if (loc) { proto->setObject(kIOPropertyPhysicalInterconnectLocationKey, loc); loc->release(); }
        setProperty(kIOPropertyProtocolCharacteristicsKey, proto);
        proto->release();
    }

    setProperty("Removable", kOSBooleanTrue);
    setProperty("Ejectable", kOSBooleanTrue);
}

void
NativeMtkSdCard::updateCardStringsLocked()
{
    if (!msdc_.card.initialized) {
        strlcpy(vendor_str_, "MediaTek", sizeof(vendor_str_));
        strlcpy(product_str_, "MT6789 MSDC1 SD", sizeof(product_str_));
        strlcpy(revision_str_, "1.0", sizeof(revision_str_));
        return;
    }

    snprintf(vendor_str_, sizeof(vendor_str_), "SD-M%02X", static_cast<unsigned>(msdc_.card.mid));
    bool printable = true;
    for (unsigned i = 0U; i < 5U; ++i) {
        unsigned char c = static_cast<unsigned char>(msdc_.card.pnm[i]);
        if (c < 0x20U || c > 0x7EU) {
            printable = false;
            break;
        }
    }
    if (printable) {
        snprintf(product_str_, sizeof(product_str_), "%.5s", msdc_.card.pnm);
    } else {
        strlcpy(product_str_, msdc_.card.is_sdhc ? "SDHC/SDXC" : "SDSC", sizeof(product_str_));
    }
    snprintf(revision_str_, sizeof(revision_str_), "%u.%u",
             static_cast<unsigned>(msdc_.card.prv_major),
             static_cast<unsigned>(msdc_.card.prv_minor));
}

void
NativeMtkSdCard::updateTelemetryLocked()
{
    native_mtk_sd_stats[4] = (msdc_.dma_buf != nullptr) ? 1U : 0U;
    native_mtk_sd_stats[5] = media_online_ ? 1U : 0U;
    native_mtk_sd_stats[6] = msdc_.card.is_sdhc ? 1U : 0U;
    native_mtk_sd_stats[7] = msdc_.bus_clk_hz;
    native_mtk_sd_stats[8] = static_cast<uint32_t>(msdc_.card.total_blocks & 0xFFFFFFFFULL);
    native_mtk_sd_stats[9] = static_cast<uint32_t>(msdc_.card.total_blocks >> 32);
    native_mtk_sd_stats[10] = msdc_.cmd_count;
    native_mtk_sd_stats[11] = msdc_.cmd_errors;
    native_mtk_sd_stats[12] = msdc_.data_errors;
    native_mtk_sd_stats[13] = msdc_.dma_transfers;
    native_mtk_sd_stats[14] = msdc_.pio_transfers;
    native_mtk_sd_stats[15] = static_cast<uint32_t>(msdc_.blocks_read + msdc_.blocks_written);
}

void
NativeMtkSdCard::pollCardDetect()
{
    bool notify = false;
    bool now_online = false;

    IOLockLock(hw_lock_);
    bool inserted = mtk_msdc_card_present(&msdc_);
    if (!inserted) {
        user_ejected_ = false;
    }
    if (inserted && !media_online_ && !user_ejected_) {
        if (mtk_sd_enumerate_card(&msdc_)) {
            media_online_ = true;
            media_changed_ = true;
            updateCardStringsLocked();
            notify = true;
            now_online = true;
            native_mtk_sd_stage = 5U;
            IOLog("NativeMtkSdCard: card inserted (%s %s blocks=%llu width=%u clk=%uHz)\n",
                  vendor_str_, product_str_,
                  static_cast<unsigned long long>(msdc_.card.total_blocks),
                  static_cast<unsigned>(msdc_.card.bus_width),
                  static_cast<unsigned>(msdc_.bus_clk_hz));
        } else if (diag_enabled_) {
            IOLog("NativeMtkSdCard: CD high but card enumeration failed (cmd_err=%u)\n",
                  msdc_.cmd_errors);
        }
    } else if (!inserted && media_online_) {
        mtk_sd_power_down_card(&msdc_);
        media_online_ = false;
        media_changed_ = true;
        updateCardStringsLocked();
        notify = true;
        now_online = false;
        native_mtk_sd_stage = 4U;
        IOLog("NativeMtkSdCard: card removed\n");
    }
    updateTelemetryLocked();
    IOLockUnlock(hw_lock_);

    if (notify) {
        uintptr_t state = now_online ? kIOMediaStateOnline : kIOMediaStateOffline;
        (void)messageClients(kIOMessageMediaStateHasChanged,
                             reinterpret_cast<void *>(state));
    }

    if (cd_timer_ != nullptr) {
        cd_timer_->setTimeoutMS(kCdPollIntervalMs);
    }
}

void
NativeMtkSdCard::cdTimerFired(OSObject *owner, IOTimerEventSource *sender)
{
    (void)sender;
    auto *self = static_cast<NativeMtkSdCard *>(owner);
    if (self != nullptr) {
        self->pollCardDetect();
    }
}

/* =========================================================================
 * IOBlockStorageDevice Methods
 * ========================================================================= */

IOReturn
NativeMtkSdCard::doEjectMedia()
{
    bool was_online = false;
    IOLockLock(hw_lock_);
    if (media_online_) {
        mtk_sd_power_down_card(&msdc_);
        media_online_ = false;
        media_changed_ = true;
        user_ejected_ = true;
        was_online = true;
        updateCardStringsLocked();
        updateTelemetryLocked();
    }
    IOLockUnlock(hw_lock_);

    if (was_online) {
        (void)messageClients(kIOMessageMediaStateHasChanged,
                             reinterpret_cast<void *>(kIOMediaStateOffline));
    }
    return kIOReturnSuccess;
}

IOReturn
NativeMtkSdCard::doSynchronizeCache()
{
    return kIOReturnSuccess;
}

char *NativeMtkSdCard::getVendorString() { return vendor_str_; }
char *NativeMtkSdCard::getProductString() { return product_str_; }
char *NativeMtkSdCard::getRevisionString() { return revision_str_; }
char *NativeMtkSdCard::getAdditionalDeviceInfoString() { return info_str_; }

IOReturn
NativeMtkSdCard::reportBlockSize(UInt64 *blockSize)
{
    if (!blockSize) {
        return kIOReturnBadArgument;
    }
    *blockSize = MTK_SD_BLOCK_SIZE;
    return kIOReturnSuccess;
}

IOReturn
NativeMtkSdCard::reportEjectability(bool *isEjectable)
{
    if (!isEjectable) {
        return kIOReturnBadArgument;
    }
    *isEjectable = true;
    return kIOReturnSuccess;
}

IOReturn
NativeMtkSdCard::reportRemovability(bool *isRemovable)
{
    if (!isRemovable) {
        return kIOReturnBadArgument;
    }
    *isRemovable = true;
    return kIOReturnSuccess;
}

IOReturn
NativeMtkSdCard::reportMaxValidBlock(UInt64 *maxBlock)
{
    if (!maxBlock) {
        return kIOReturnBadArgument;
    }
    IOLockLock(hw_lock_);
    if (!media_online_ || msdc_.card.total_blocks == 0ULL) {
        IOLockUnlock(hw_lock_);
        *maxBlock = 0ULL;
        return kIOReturnNoMedia;
    }
    *maxBlock = msdc_.card.total_blocks - 1ULL;
    IOLockUnlock(hw_lock_);
    return kIOReturnSuccess;
}

IOReturn
NativeMtkSdCard::reportMediaState(bool *mediaPresent, bool *changedState)
{
    IOLockLock(hw_lock_);
    if (mediaPresent) {
        *mediaPresent = media_online_;
    }
    if (changedState) {
        *changedState = media_changed_;
        media_changed_ = false;
    }
    IOLockUnlock(hw_lock_);
    return kIOReturnSuccess;
}

IOReturn
NativeMtkSdCard::reportWriteProtection(bool *isWriteProtected)
{
    if (!isWriteProtected) {
        return kIOReturnBadArgument;
    }
    IOLockLock(hw_lock_);
    *isWriteProtected = force_read_only_ || msdc_.card.write_protected;
    IOLockUnlock(hw_lock_);
    return kIOReturnSuccess;
}

IOReturn
NativeMtkSdCard::getWriteCacheState(bool *enabled)
{
    if (enabled) {
        *enabled = false;
    }
    return kIOReturnSuccess;
}

IOReturn
NativeMtkSdCard::setWriteCacheState(bool enabled)
{
    (void)enabled;
    return kIOReturnUnsupported;
}

IOReturn
NativeMtkSdCard::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block,
                                  UInt64 nblks, IOStorageAttributes *attributes,
                                  IOStorageCompletion *completion)
{
    (void)attributes;
    if (!buffer || !completion || !completion->action || nblks == 0ULL) {
        return kIOReturnBadArgument;
    }
    if (nblks > (0xFFFFFFFFULL / MTK_SD_BLOCK_SIZE)) {
        return kIOReturnBadArgument;
    }

    const bool is_write = (buffer->getDirection() == kIODirectionOut);
    const UInt64 total_bytes = nblks * MTK_SD_BLOCK_SIZE;
    if (buffer->getLength() < total_bytes) {
        return kIOReturnBadArgument;
    }

    IOLockLock(hw_lock_);
    if (!media_online_ || !msdc_.card.initialized) {
        IOLockUnlock(hw_lock_);
        return kIOReturnNoMedia;
    }
    if (is_write && (force_read_only_ || msdc_.card.write_protected)) {
        IOLockUnlock(hw_lock_);
        return kIOReturnNotWritable;
    }
    if (block >= msdc_.card.total_blocks || nblks > (msdc_.card.total_blocks - block)) {
        IOLockUnlock(hw_lock_);
        return kIOReturnBadArgument;
    }

    IOReturn status = kIOReturnSuccess;
    UInt64 done_bytes = 0ULL;
    UInt64 cur_lba = block;
    UInt64 rem = nblks;
    while (rem > 0ULL) {
        uint32_t chunk_blks = (rem > kMaxBlocksPerChunk)
            ? kMaxBlocksPerChunk : static_cast<uint32_t>(rem);
        uint32_t chunk_bytes = chunk_blks * MTK_SD_BLOCK_SIZE;

        if (is_write) {
            if (buffer->readBytes(done_bytes, gSdPioBounce, chunk_bytes) != chunk_bytes) {
                status = kIOReturnVMError;
                break;
            }
            if (!mtk_sd_write_blocks(&msdc_, cur_lba, chunk_blks, gSdPioBounce)) {
                status = kIOReturnIOError;
                break;
            }
        } else {
            if (!mtk_sd_read_blocks(&msdc_, cur_lba, chunk_blks, gSdPioBounce)) {
                status = kIOReturnIOError;
                break;
            }
            if (buffer->writeBytes(done_bytes, gSdPioBounce, chunk_bytes) != chunk_bytes) {
                status = kIOReturnVMError;
                break;
            }
        }
        cur_lba += chunk_blks;
        rem -= chunk_blks;
        done_bytes += chunk_bytes;
    }
    updateTelemetryLocked();
    IOLockUnlock(hw_lock_);

    completion->action(completion->target, completion->parameter, status, done_bytes);
    return kIOReturnSuccess;
}

bool
NativeMtkSdCard::start(IOService *provider)
{
    if (!IOService::start(provider)) {
        return false;
    }

    hw_lock_ = IOLockAlloc();
    if (!hw_lock_) {
        return false;
    }

    if (!mapRegisters()) {
        IOLog("NativeMtkSdCard: failed to map MT6789 MSDC1 MMIO\n");
        return false;
    }

    struct mtk_msdc_ops ops = {
        .read32 = &NativeMtkSdCard::hwRead32,
        .write32 = &NativeMtkSdCard::hwWrite32,
        .pmic_read16 = &NativeMtkSdCard::hwPmicRead16,
        .pmic_write16 = &NativeMtkSdCard::hwPmicWrite16,
        .delay_us = &NativeMtkSdCard::hwDelayUs,
    };

    struct mtk_msdc_probe_diag diag;
    memset(&diag, 0, sizeof(diag));
    if (!mtk_msdc_probe_hw(&ops, this, &diag)) {
        native_mtk_sd_stats[0] = diag.infra_cg1_sta;
        native_mtk_sd_stats[1] = diag.top_cfg7;
        native_mtk_sd_stats[2] = diag.msdc_cfg;
        native_mtk_sd_stats[3] = diag.msdc_ps;
        IOLog("NativeMtkSdCard: hardware guard rejected probe\n");
        unmapRegisters();
        return false;
    }

    native_mtk_sd_stats[0] = diag.infra_cg1_sta;
    native_mtk_sd_stats[1] = diag.top_cfg7;
    native_mtk_sd_stats[2] = diag.msdc_cfg;
    native_mtk_sd_stats[3] = diag.msdc_ps;

    mtk_msdc_dev_reset(&msdc_, &ops, this);
    msdc_.cd_active_low = cd_active_low_;

    if (!mtk_msdc_init_hw(&msdc_)) {
        native_mtk_sd_stats[2] = msdc_.probe_msdc_cfg;
        native_mtk_sd_stats[3] = msdc_.probe_msdc_ps;
        IOLog("NativeMtkSdCard: MSDC1 hardware init failed\n");
        unmapRegisters();
        return false;
    }
    native_mtk_sd_stats[2] = msdc_.probe_msdc_cfg;
    native_mtk_sd_stats[3] = msdc_.probe_msdc_ps;

    bool dma_ok = allocDmaBuffers();

    /* Probe immediately if a card is already seated at boot */
    if (mtk_msdc_card_present(&msdc_) && mtk_sd_enumerate_card(&msdc_)) {
        media_online_ = true;
        media_changed_ = true;
        updateCardStringsLocked();
    }

    publishProtocolCharacteristics();
    if (!installBlockMediaDispatch()) {
        freeDmaBuffers();
        mtk_sd_power_down_card(&msdc_);
        mtk_msdc_disable_clocks(&msdc_);
        unmapRegisters();
        return false;
    }

    work_loop_ = IOWorkLoop::workLoop();
    if (work_loop_ != nullptr) {
        cd_timer_ = IOTimerEventSource::timerEventSource(
            this, &NativeMtkSdCard::cdTimerFired);
        if (cd_timer_ != nullptr &&
            work_loop_->addEventSource(cd_timer_) == kIOReturnSuccess) {
            cd_timer_->setTimeoutMS(kCdPollIntervalMs);
        }
    }

    IOLockLock(hw_lock_);
    updateTelemetryLocked();
    IOLockUnlock(hw_lock_);

    native_mtk_sd_stage = media_online_ ? 5U : 4U;
    registerService();
    IOLog("NativeMtkSdCard: started (dma=%d online=%d blocks=%llu ro=%d)\n",
          dma_ok ? 1 : 0, media_online_ ? 1 : 0,
          static_cast<unsigned long long>(msdc_.card.total_blocks),
          force_read_only_ ? 1 : 0);
    return true;
}

void
NativeMtkSdCard::stop(IOService *provider)
{
    if (cd_timer_ != nullptr) {
        cd_timer_->cancelTimeout();
        if (work_loop_ != nullptr) {
            work_loop_->removeEventSource(cd_timer_);
        }
        cd_timer_->release();
        cd_timer_ = nullptr;
    }
    if (work_loop_ != nullptr) {
        work_loop_->release();
        work_loop_ = nullptr;
    }

    if (hw_lock_ != nullptr) {
        IOLockLock(hw_lock_);
        mtk_sd_power_down_card(&msdc_);
        mtk_msdc_disable_clocks(&msdc_);
        IOLockUnlock(hw_lock_);
    } else {
        mtk_sd_power_down_card(&msdc_);
        mtk_msdc_disable_clocks(&msdc_);
    }

    freeDmaBuffers();
    unmapRegisters();
    IOService::stop(provider);
}

void
NativeMtkSdCard::free()
{
    if (hw_lock_ != nullptr) {
        IOLockFree(hw_lock_);
        hw_lock_ = nullptr;
    }
    IOService::free();
}

extern "C" IOService *
native_mtk_sdcard_alloc_service(bool diag, bool cd_active_low, bool force_ro)
{
    auto *svc = OSTypeAlloc(NativeMtkSdCard);
    if (svc == nullptr) {
        return nullptr;
    }
    if (!svc->init()) {
        svc->release();
        return nullptr;
    }
    svc->configureOptions(diag, cd_active_low, force_ro);
    return svc;
}
