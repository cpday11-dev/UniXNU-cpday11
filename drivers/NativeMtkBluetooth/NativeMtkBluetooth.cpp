/*
 * NativeMtkBluetooth (Phase 2): Coolpad CPDAY11 (MediaTek MT6789 / CONNSYS
 * SOC2_2 + MT6631) Bluetooth Driver for UniXNU (iPadOS 17.7.11 / 21H461, arm64).
 *
 * Phase-2 Architecture:
 *   1. Dedicated BTIF APDMA VFF / PIO kernel RX pump thread started BEFORE
 *      attaching to NativeMtkConnsys so synchronous WMT handshakes
 *      (WMT_OP_HIF, WMT_OP_TEST, WMT_OP_FUNC_CTRL) receive live BTIF RX within
 *      1 ms with zero deadlock.
 *   2. Strict lock hierarchy (zero AB-BA cycles):
 *        power_lock_ -> MtkConnsys::{powerLock,wmtLock,stpLock}
 *                    -> hw_lock_ -> rx_stage_lock_ (leaf)
 *      Skywalk transport lock (g_bt_sk.lock) is never held across TX/RX
 *      callbacks or kern_channel_notify().
 *   3. On-demand & async controller bring-up (never blocks early IOKit boot
 *      while APFS Data volume is mounting):
 *        - mtk_connsys_power_on() + mtk_connsys_subsys_on(MTK_CONNSYS_SUBSYS_BT)
 *        - Factory BT_Addr load via mtk_connsys_read_firmware_file("BT_Addr")
 *        - Bounded-timeout HCI controller init sequence:
 *            HCI_Reset (0x0C03) -> MTK_SET_BDADDR (0xFC1A) ->
 *            Read_Local_Version (0x1001) -> Read_BD_ADDR (0x1009) ->
 *            Read_Local_Supported_Features (0x1003) -> LE_Read_Buffer_Size (0x2002)
 *   4. 21H461 BlueTool / bluetoothd H4 HCI Quirk & 2.4 GHz Coex Engine:
 *        - Intercepts broken MT6631 0x0C77 (Read_Sync_Train_Params)
 *        - Masks LMP_SYNC_TRAIN/SYNC_SCAN in Extended Features Page 2 (0x1004)
 *        - Translates BCM 0xFC01 <-> MTK 0xFC1A BD_ADDR and emulates benign
 *          UART-only 0xFC18/0xFC27 commands when mtk-bt-quirks=1
 *        - Clamps 2.4 GHz LE scan duty cycle (0x200B/0x2041) when Wi-Fi active
 *
 * Zero external Apple kexts, zero __DATA,__mod_init_func, zero FP/NEON insns.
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
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/OSAtomic.h>

#include "MtkBtifHci.h"
#include "MtkBtTransport.h"

namespace {

constexpr uint32_t kPumpActiveMs = 1U;
constexpr uint32_t kPumpIdleMs = 25U;
constexpr uint32_t kPumpHotWindowMs = 250U;
constexpr uint32_t kWakeIdleGapMs = 25U;
constexpr uint32_t kStpRetryCheckMs = 180U;
constexpr uint32_t kHciCmdTimeoutMs = 1500U;
constexpr uint32_t kRxScratchBytes = 512U;
constexpr uint32_t kRxStageCap = 8192U;

/* Positive Darwin errno constants (matching <sys/errno.h>) */
constexpr int kErrnoEio = 5;
constexpr int kErrnoEnodev = 19;
constexpr int kErrnoEnetdown = 50;
constexpr int kErrnoEtimedout = 60;

/* Locally-administered MSB-first CPDAY11 fallback MAC until nvdata BT_Addr */
constexpr uint8_t kDefaultMacMsb[6] = { 0x02U, 0x67U, 0x89U, 0x11U, 0x00U, 0x01U };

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

static inline uint64_t
now_ms()
{
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ULL;
}

/*
 * Singleton BSS protocol buffers so sizeof(NativeMtkBluetooth) stays well
 * under XNU's KALLOC_SAFE_ALLOC_SIZE (16 KiB) and kernel stacks stay tiny.
 */
struct MtkBtScratchState {
    struct mtk_stp_ctx local_stp;
    struct mtk_hci_h4_framer user_tx_h4;
    struct mtk_hci_h4_framer ctrl_rx_h4;
    struct mtk_hci_quirk_state quirks;
    struct mtk_hci_controller_info ctrl_info;

    uint8_t stp_tx_scratch[MTK_STP_MAX_FRAME_LEN];
    uint8_t tx_rewrite_buf[MTK_HCI_H4_MAX_PKT_LEN];
    uint8_t rx_filter_buf[MTK_HCI_H4_MAX_PKT_LEN];

    /* Leaf-locked CONNSYS/local STP ch0 -> pump thread staging ring */
    uint8_t rx_stage[kRxStageCap];
    uint32_t rx_stage_len;
    uint8_t rx_drain[kRxStageCap];

    /* Synchronous internal HCI init command mailbox */
    uint8_t hci_wait_evt[264];
    uint32_t hci_wait_evt_len;
};

static MtkBtScratchState g_bt_scratch;

} // namespace

/* Live diagnostic telemetry readable via QMP/dmesg */
extern "C" {
volatile uint32_t native_mtk_bt_stage = 0U;
volatile int32_t  native_mtk_bt_meta_status = -1;
volatile uint32_t native_mtk_bt_stats[16] = { 0U };
}

class NativeMtkBluetooth : public IOService {
    OSDeclareDefaultStructors(NativeMtkBluetooth)

public:
    bool init(OSDictionary *dict = nullptr) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    void configureOptions(bool diag, bool quirks, bool coex) {
        diag_enabled_ = diag;
        quirks_enabled_ = quirks;
        coex_enabled_ = coex;
    }

private:
    static uint32_t hwRead32(void *ctx, uint32_t region, uint32_t offset);
    static void hwWrite32(void *ctx, uint32_t region, uint32_t offset, uint32_t value);
    static void hwDelayUs(void *ctx, uint32_t usec);

    static void transportTxBytes(void *ctx, const uint8_t *data, size_t len);
    static void transportClientState(void *ctx, bool connected);
    static int  transportPowerOn(void *ctx);
    static int  transportQueryBoot(void *ctx);

    static int  connsysBtifTx(void *ctx, const uint8_t *buf, uint32_t len);
    static void connsysStpBtRx(void *ctx, const uint8_t *buf, uint32_t len);

    static void localStpPktRx(void *ctx, uint8_t ch, const uint8_t *payload, size_t len);
    static void localStpRawTx(void *ctx, const uint8_t *bytes, size_t len);
    static void h4UserTxPacket(void *ctx, const uint8_t *h4_pkt, size_t len);
    static void h4CtrlRxPacket(void *ctx, const uint8_t *h4_pkt, size_t len);

    static void pumpThreadEntry(void *arg, wait_result_t waitResult);

    bool mapRegisters();
    void unmapRegisters();
    bool allocDmaRings();
    void freeDmaRings();
    void publishRegistryProperties();
    void stageBtRxBytes(const uint8_t *buf, size_t len);
    void drainStagedBtRx();
    void pumpThreadLoop();

    int  powerUpController();
    int  sendInitHciCommand(const uint8_t *h4_cmd, size_t cmd_len,
                            uint16_t expected_opcode, uint8_t *out_status);
    bool runControllerInitSequence();
    void loadFactoryMacAddress();
    void refreshFirmwareLabel();

    void handleUserTxBytes(const uint8_t *data, size_t len);
    void handleUserH4Packet(const uint8_t *h4_pkt, size_t len);
    void handleCtrlH4Packet(const uint8_t *h4_pkt, size_t len);
    void updateTelemetryLocked();

    IOLock *power_lock_ = nullptr;
    IOLock *hw_lock_ = nullptr;
    IOLock *tx_h4_lock_ = nullptr;
    IOLock *rx_stage_lock_ = nullptr;
    thread_t pump_thread_ = nullptr;

    IOMemoryDescriptor *infra_desc_ = nullptr;
    IOMemoryMap *infra_map_ = nullptr;
    IOMemoryDescriptor *btif_desc_ = nullptr;
    IOMemoryMap *btif_map_ = nullptr;
    IOMemoryDescriptor *apdma_desc_ = nullptr;
    IOMemoryMap *apdma_map_ = nullptr;

    IOBufferMemoryDescriptor *dma_tx_desc_ = nullptr;
    IOMemoryMap *dma_tx_map_ = nullptr;
    IOBufferMemoryDescriptor *dma_rx_desc_ = nullptr;
    IOMemoryMap *dma_rx_map_ = nullptr;

    uintptr_t infra_va_ = 0U;
    uintptr_t btif_va_ = 0U;
    uintptr_t apdma_tx_va_ = 0U;
    uintptr_t apdma_rx_va_ = 0U;

    struct mtk_btif_dev btif_;
    MtkBtScratchState *scratch_ = nullptr;

    bool diag_enabled_ = false;
    bool quirks_enabled_ = true;
    bool coex_enabled_ = true;
    bool transport_registered_ = false;
    bool using_connsys_ = false;

    volatile uint32_t pump_stop_ = 0U;
    volatile uint32_t pump_exited_ = 0U;
    volatile uint32_t pump_fast_req_ = 0U;
    volatile uint32_t client_connected_ = 0U;
    volatile uint32_t bt_powered_ = 0U;
    volatile int32_t  last_boot_errno_ = kErrnoEnetdown;

    /* Synchronous HCI init command wait mailbox */
    volatile uint32_t hci_waiting_ = 0U;
    volatile uint16_t hci_wait_opcode_ = 0U;
    volatile uint32_t hci_wait_done_ = 0U;

    uint64_t last_tx_ms_ = 0ULL;
    uint64_t last_activity_ms_ = 0ULL;
    uint64_t last_retry_ms_ = 0ULL;
    uint8_t mac_msb_[6] = { 0U };
};

OSDefineMetaClassAndStructors(NativeMtkBluetooth, IOService)

uint32_t
NativeMtkBluetooth::hwRead32(void *ctx, uint32_t region, uint32_t offset)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    uintptr_t base = 0U;

    switch (region) {
    case MTK_BTIF_REG_BTIF:     base = self->btif_va_; break;
    case MTK_BTIF_REG_APDMA_TX: base = self->apdma_tx_va_; break;
    case MTK_BTIF_REG_APDMA_RX: base = self->apdma_rx_va_; break;
    case MTK_BTIF_REG_INFRACFG: base = self->infra_va_; break;
    default:                    return 0xFFFFFFFFU;
    }
    if (base == 0U) {
        return 0xFFFFFFFFU;
    }
    return mmio_read32(base, offset);
}

void
NativeMtkBluetooth::hwWrite32(void *ctx, uint32_t region, uint32_t offset, uint32_t value)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    uintptr_t base = 0U;

    switch (region) {
    case MTK_BTIF_REG_BTIF:     base = self->btif_va_; break;
    case MTK_BTIF_REG_APDMA_TX: base = self->apdma_tx_va_; break;
    case MTK_BTIF_REG_APDMA_RX: base = self->apdma_rx_va_; break;
    case MTK_BTIF_REG_INFRACFG: base = self->infra_va_; break;
    default:                    return;
    }
    if (base == 0U) {
        return;
    }
    mmio_write32(base, offset, value);
}

void
NativeMtkBluetooth::hwDelayUs(void *ctx, uint32_t usec)
{
    (void)ctx;
    if (usec > 0U) {
        IODelay(usec);
    }
}

bool
NativeMtkBluetooth::init(OSDictionary *dict)
{
    if (!IOService::init(dict)) {
        return false;
    }
    memset(&btif_, 0, sizeof(btif_));
    scratch_ = &g_bt_scratch;
    memset(scratch_, 0, sizeof(*scratch_));
    mtk_hci_h4_init(&scratch_->user_tx_h4);
    mtk_hci_h4_init(&scratch_->ctrl_rx_h4);
    mtk_hci_quirk_init(&scratch_->quirks, true);
    memcpy(mac_msb_, kDefaultMacMsb, sizeof(mac_msb_));
    return true;
}

bool
NativeMtkBluetooth::mapRegisters()
{
    infra_desc_ = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_INFRACFG_AO_BASE),
        MTK_INFRACFG_AO_SIZE, kIODirectionInOut);
    btif_desc_ = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_BTIF_BASE),
        MTK_BTIF_SIZE, kIODirectionInOut);
    apdma_desc_ = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_APDMA_BASE),
        MTK_APDMA_SIZE, kIODirectionInOut);

    if (!infra_desc_ || !btif_desc_ || !apdma_desc_) {
        unmapRegisters();
        return false;
    }

    infra_map_ = infra_desc_->map(kIOMapInhibitCache);
    btif_map_ = btif_desc_->map(kIOMapInhibitCache);
    apdma_map_ = apdma_desc_->map(kIOMapInhibitCache);
    if (!infra_map_ || !btif_map_ || !apdma_map_) {
        unmapRegisters();
        return false;
    }

    infra_va_ = static_cast<uintptr_t>(infra_map_->getVirtualAddress());
    btif_va_ = static_cast<uintptr_t>(btif_map_->getVirtualAddress());
    uintptr_t apdma_va = static_cast<uintptr_t>(apdma_map_->getVirtualAddress());
    apdma_tx_va_ = apdma_va + MTK_APDMA_BTIF_TX_OFF;
    apdma_rx_va_ = apdma_va + MTK_APDMA_BTIF_RX_OFF;
    return true;
}

void
NativeMtkBluetooth::unmapRegisters()
{
    infra_va_ = 0U;
    btif_va_ = 0U;
    apdma_tx_va_ = 0U;
    apdma_rx_va_ = 0U;

    if (apdma_map_) { apdma_map_->release(); apdma_map_ = nullptr; }
    if (apdma_desc_) { apdma_desc_->release(); apdma_desc_ = nullptr; }
    if (btif_map_) { btif_map_->release(); btif_map_ = nullptr; }
    if (btif_desc_) { btif_desc_->release(); btif_desc_ = nullptr; }
    if (infra_map_) { infra_map_->release(); infra_map_ = nullptr; }
    if (infra_desc_) { infra_desc_->release(); infra_desc_ = nullptr; }
}

bool
NativeMtkBluetooth::allocDmaRings()
{
    const IOOptionBits dma_opts =
        static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    dma_tx_desc_ = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dma_opts, MTK_BTIF_VFF_SIZE, MTK_BTIF_DMA_ADDR_MASK);
    dma_rx_desc_ = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dma_opts, MTK_BTIF_VFF_SIZE, MTK_BTIF_DMA_ADDR_MASK);
    if (!dma_tx_desc_ || !dma_rx_desc_) {
        freeDmaRings();
        return false;
    }

    if (dma_tx_desc_->prepare() != kIOReturnSuccess ||
        dma_rx_desc_->prepare() != kIOReturnSuccess) {
        freeDmaRings();
        return false;
    }

    /*
     * Map coherent APDMA VFF rings as Normal Non-Cacheable (MAIR_WRITECOMB=0x44),
     * NEVER kIOMapInhibitCache (Device-nGnRnE), so XNU bzero (dc zva) and unaligned
     * memcpy never trigger ARMv8 Alignment Fault panics on real MT6789 silicon.
     */
    dma_tx_map_ = dma_tx_desc_->map(kIOMapWriteCombineCache);
    dma_rx_map_ = dma_rx_desc_->map(kIOMapWriteCombineCache);
    if (!dma_tx_map_ || !dma_rx_map_) {
        freeDmaRings();
        return false;
    }

    auto *tx_va = reinterpret_cast<uint8_t *>(dma_tx_map_->getVirtualAddress());
    auto *rx_va = reinterpret_cast<uint8_t *>(dma_rx_map_->getVirtualAddress());
    memset(tx_va, 0, MTK_BTIF_VFF_SIZE);
    memset(rx_va, 0, MTK_BTIF_VFF_SIZE);
    mtk_btif_dma_barrier();

    IOByteCount tx_seg = 0U;
    IOByteCount rx_seg = 0U;
    uint64_t tx_phys = static_cast<uint64_t>(dma_tx_desc_->getPhysicalSegment(0U, &tx_seg));
    uint64_t rx_phys = static_cast<uint64_t>(dma_rx_desc_->getPhysicalSegment(0U, &rx_seg));
    if (tx_phys == 0ULL || rx_phys == 0ULL ||
        tx_seg < MTK_BTIF_VFF_SIZE || rx_seg < MTK_BTIF_VFF_SIZE) {
        freeDmaRings();
        return false;
    }

    if (!mtk_btif_init_dma(&btif_, tx_va, tx_phys, rx_va, rx_phys, MTK_BTIF_VFF_SIZE)) {
        freeDmaRings();
        return false;
    }
    return true;
}

void
NativeMtkBluetooth::freeDmaRings()
{
    if (dma_rx_map_) { dma_rx_map_->release(); dma_rx_map_ = nullptr; }
    if (dma_tx_map_) { dma_tx_map_->release(); dma_tx_map_ = nullptr; }
    if (dma_rx_desc_) {
        dma_rx_desc_->complete();
        dma_rx_desc_->release();
        dma_rx_desc_ = nullptr;
    }
    if (dma_tx_desc_) {
        dma_tx_desc_->complete();
        dma_tx_desc_->release();
        dma_tx_desc_ = nullptr;
    }
}

void
NativeMtkBluetooth::publishRegistryProperties()
{
    setName("bluetooth");
    setProperty("IOClass", "NativeMtkBluetooth");
    setProperty("bt-chip", "MT6789-MT6631");
    setProperty("bt-transport", MTK_BT_KCTL_NAME);
    setProperty("transport-encoding", 1ULL, 32U);
    setProperty("transport-speed", 3000000ULL, 32U);
    setProperty("mtk-connsys-linked", using_connsys_ ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("mtk-btif-dma", btif_.dma_enabled ? kOSBooleanTrue : kOSBooleanFalse);

    OSData *mac_data = OSData::withBytes(mac_msb_, sizeof(mac_msb_));
    if (mac_data != nullptr) {
        setProperty("local-mac-address", mac_data);
        mac_data->release();
    }

    uint32_t emi_sz = 0U;
    uint64_t emi_phys = mtk_connsys_emi_phys(&emi_sz);
    setProperty("connsys-emi-phys", emi_phys, 64U);
    setProperty("connsys-emi-size", static_cast<uint64_t>(emi_sz), 32U);
    setProperty("connsys-adie-id", static_cast<uint64_t>(mtk_connsys_adie_id()), 32U);

    if (scratch_->ctrl_info.version_valid) {
        setProperty("hci-version", scratch_->ctrl_info.version.hci_version, 32U);
        setProperty("lmp-version", scratch_->ctrl_info.version.lmp_version, 32U);
        setProperty("manufacturer", scratch_->ctrl_info.version.manufacturer, 32U);
    }
    if (scratch_->ctrl_info.le_buf_valid) {
        setProperty("le-acl-mtu", scratch_->ctrl_info.le_acl_pkt_len, 32U);
        setProperty("le-acl-packets", scratch_->ctrl_info.le_acl_total_pkts, 32U);
    }
}

void
NativeMtkBluetooth::refreshFirmwareLabel()
{
    char label[64];
    uint32_t adie = mtk_connsys_adie_id();
    char flavor = mtk_connsys_fw_flavor();
    if (adie == 0U) {
        adie = 0x6631U;
    }
    if (flavor == '\0') {
        flavor = 'd';
    }
    if (scratch_->ctrl_info.version_valid) {
        snprintf(label, sizeof(label), "MT6789-MT%04x-soc2_2-1%c-hci%u-mfg%04x",
                 static_cast<unsigned>(adie), flavor,
                 static_cast<unsigned>(scratch_->ctrl_info.version.hci_version),
                 static_cast<unsigned>(scratch_->ctrl_info.version.manufacturer));
    } else {
        snprintf(label, sizeof(label), "MT6789-MT%04x-soc2_2-1%c",
                 static_cast<unsigned>(adie), flavor);
    }
    mtk_bt_transport_set_firmware_label(label);
}

void
NativeMtkBluetooth::updateTelemetryLocked()
{
    native_mtk_bt_stats[4] = btif_.dma_enabled ? 1U : 0U;
    native_mtk_bt_stats[5] = using_connsys_ ? 1U : 0U;
    native_mtk_bt_stats[6] = __atomic_load_n(&bt_powered_, __ATOMIC_RELAXED);
    native_mtk_bt_stats[7] = btif_.tx_bytes;
    native_mtk_bt_stats[8] = btif_.rx_bytes;
    native_mtk_bt_stats[9] = scratch_->local_stp.tx_frames;
    native_mtk_bt_stats[10] = scratch_->local_stp.rx_frames;
    native_mtk_bt_stats[11] = scratch_->local_stp.crc_errors + scratch_->local_stp.hdr_errors;
    native_mtk_bt_stats[12] = scratch_->user_tx_h4.pkts_ok;
    native_mtk_bt_stats[13] = scratch_->ctrl_rx_h4.pkts_ok;
    native_mtk_bt_stats[14] = scratch_->quirks.sync_train_intercepts +
                              scratch_->quirks.ext_feat_p2_masked +
                              scratch_->quirks.bcm_bdaddr_remaps +
                              scratch_->quirks.bcm_uart_emulated;
    native_mtk_bt_stats[15] = scratch_->quirks.le_scan_clamped;
}

/* Leaf-locked staging so connsysStpBtRx never invokes Skywalk under stpLock */
void
NativeMtkBluetooth::stageBtRxBytes(const uint8_t *buf, size_t len)
{
    if (!buf || len == 0U || !rx_stage_lock_) {
        return;
    }
    IOLockLock(rx_stage_lock_);
    uint32_t space = kRxStageCap - scratch_->rx_stage_len;
    if (len <= static_cast<size_t>(space)) {
        memcpy(scratch_->rx_stage + scratch_->rx_stage_len, buf, len);
        scratch_->rx_stage_len += static_cast<uint32_t>(len);
    }
    IOLockUnlock(rx_stage_lock_);
}

void
NativeMtkBluetooth::drainStagedBtRx()
{
    uint32_t n = 0U;

    IOLockLock(rx_stage_lock_);
    if (scratch_->rx_stage_len > 0U) {
        n = scratch_->rx_stage_len;
        memcpy(scratch_->rx_drain, scratch_->rx_stage, n);
        scratch_->rx_stage_len = 0U;
    }
    IOLockUnlock(rx_stage_lock_);

    if (n > 0U) {
        mtk_hci_h4_feed(&scratch_->ctrl_rx_h4, scratch_->rx_drain, n,
                        &NativeMtkBluetooth::h4CtrlRxPacket, this);
    }
}

int
NativeMtkBluetooth::connsysBtifTx(void *ctx, const uint8_t *buf, uint32_t len)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    if (!self || !buf || len == 0U) {
        return -22; /* -EINVAL */
    }
    uint64_t now = now_ms();
    IOLockLock(self->hw_lock_);
    if (self->btif_.initialized &&
        (self->last_tx_ms_ == 0ULL || (now - self->last_tx_ms_) >= kWakeIdleGapMs)) {
        (void)mtk_btif_wakeup_consys(&self->btif_);
    }
    size_t sent = mtk_btif_write(&self->btif_, buf, len);
    self->last_tx_ms_ = now;
    self->last_activity_ms_ = now;
    self->updateTelemetryLocked();
    IOLockUnlock(self->hw_lock_);
    return (sent == len) ? 0 : -5; /* -EIO */
}

void
NativeMtkBluetooth::connsysStpBtRx(void *ctx, const uint8_t *buf, uint32_t len)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    if (self != nullptr && buf != nullptr && len > 0U) {
        self->stageBtRxBytes(buf, len);
    }
}

void
NativeMtkBluetooth::localStpPktRx(void *ctx, uint8_t ch, const uint8_t *payload, size_t len)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    if (self != nullptr && ch == MTK_STP_CH_BT && payload != nullptr && len > 0U) {
        self->stageBtRxBytes(payload, len);
    }
}

void
NativeMtkBluetooth::localStpRawTx(void *ctx, const uint8_t *bytes, size_t len)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    if (!self || !bytes || len == 0U) {
        return;
    }
    (void)mtk_btif_write(&self->btif_, bytes, len);
}

void
NativeMtkBluetooth::h4CtrlRxPacket(void *ctx, const uint8_t *h4_pkt, size_t len)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    if (self != nullptr) {
        self->handleCtrlH4Packet(h4_pkt, len);
    }
}

void
NativeMtkBluetooth::handleCtrlH4Packet(const uint8_t *h4_pkt, size_t len)
{
    size_t out_len = 0U;
    if (!mtk_hci_filter_rx_evt(&scratch_->quirks, &scratch_->ctrl_info,
                               h4_pkt, len,
                               scratch_->rx_filter_buf, sizeof(scratch_->rx_filter_buf),
                               &out_len)) {
        return;
    }

    /* Check if our internal power-on HCI init sequence is awaiting this reply */
    if (__atomic_load_n(&hci_waiting_, __ATOMIC_ACQUIRE) != 0U) {
        uint16_t evt_op = 0U;
        if (mtk_hci_parse_cmd_complete(scratch_->rx_filter_buf, out_len,
                                       nullptr, &evt_op, nullptr, nullptr, nullptr) &&
            evt_op == __atomic_load_n(&hci_wait_opcode_, __ATOMIC_ACQUIRE)) {
            uint32_t copy = (out_len <= sizeof(scratch_->hci_wait_evt))
                ? static_cast<uint32_t>(out_len)
                : static_cast<uint32_t>(sizeof(scratch_->hci_wait_evt));
            memcpy(scratch_->hci_wait_evt, scratch_->rx_filter_buf, copy);
            scratch_->hci_wait_evt_len = copy;
            __atomic_store_n(&hci_waiting_, 0U, __ATOMIC_RELEASE);
            __atomic_store_n(&hci_wait_done_, 1U, __ATOMIC_RELEASE);
            return;
        }
    }

    (void)mtk_bt_transport_deliver_rx(scratch_->rx_filter_buf, out_len);
}

void
NativeMtkBluetooth::h4UserTxPacket(void *ctx, const uint8_t *h4_pkt, size_t len)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    if (self != nullptr) {
        self->handleUserH4Packet(h4_pkt, len);
    }
}

void
NativeMtkBluetooth::handleUserH4Packet(const uint8_t *h4_pkt, size_t len)
{
    /* Refresh live 2.4 GHz Wi-Fi coexistence state before filtering TX */
    scratch_->quirks.wifi_coex_active =
        coex_enabled_ &&
        ((mtk_connsys_subsys_mask() & (1U << MTK_CONNSYS_SUBSYS_WIFI)) != 0U);

    uint8_t synth_evt[32];
    size_t tx_len = 0U;
    size_t synth_len = 0U;
    enum mtk_hci_tx_action act = mtk_hci_filter_tx_cmd(
        &scratch_->quirks, h4_pkt, len,
        scratch_->tx_rewrite_buf, sizeof(scratch_->tx_rewrite_buf), &tx_len,
        synth_evt, sizeof(synth_evt), &synth_len);

    if (act == MTK_HCI_TX_SYNTH_REPLY) {
        if (synth_len > 0U) {
            (void)mtk_bt_transport_deliver_rx(synth_evt, synth_len);
        }
        return;
    }

    const uint8_t *wire_pkt = (act == MTK_HCI_TX_REWRITTEN) ? scratch_->tx_rewrite_buf : h4_pkt;
    size_t wire_len = (act == MTK_HCI_TX_REWRITTEN) ? tx_len : len;

    if (using_connsys_) {
        (void)mtk_connsys_stp_send(MTK_STP_CH_BT, wire_pkt, static_cast<uint32_t>(wire_len));
        return;
    }

    /* Standalone local STP Full Mode TX over BTIF */
    size_t stp_len = 0U;
    uint64_t now = now_ms();
    IOLockLock(hw_lock_);
    if (mtk_stp_encode_full(&scratch_->local_stp, MTK_STP_CH_BT, wire_pkt, wire_len,
                            scratch_->stp_tx_scratch, sizeof(scratch_->stp_tx_scratch),
                            &stp_len)) {
        (void)mtk_btif_write(&btif_, scratch_->stp_tx_scratch, stp_len);
        last_tx_ms_ = now;
        last_activity_ms_ = now;
    }
    updateTelemetryLocked();
    IOLockUnlock(hw_lock_);
}

void
NativeMtkBluetooth::handleUserTxBytes(const uint8_t *data, size_t len)
{
    if (data == nullptr || len == 0U) {
        return;
    }
    IOLockLock(tx_h4_lock_);
    mtk_hci_h4_feed(&scratch_->user_tx_h4, data, len, &NativeMtkBluetooth::h4UserTxPacket, this);
    IOLockUnlock(tx_h4_lock_);
}

void
NativeMtkBluetooth::transportTxBytes(void *ctx, const uint8_t *data, size_t len)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    if (self != nullptr) {
        self->handleUserTxBytes(data, len);
    }
}

void
NativeMtkBluetooth::transportClientState(void *ctx, bool connected)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    if (!self) {
        return;
    }
    __atomic_store_n(&self->client_connected_, connected ? 1U : 0U, __ATOMIC_RELEASE);

    if (!connected && self->tx_h4_lock_ != nullptr) {
        IOLockLock(self->tx_h4_lock_);
        mtk_hci_h4_init(&self->scratch_->user_tx_h4);
        IOLockUnlock(self->tx_h4_lock_);
    }

    if (connected) {
        IOLockLock(self->hw_lock_);
        if (self->btif_.initialized) {
            (void)mtk_btif_wakeup_consys(&self->btif_);
            self->last_activity_ms_ = now_ms();
        }
        IOLockUnlock(self->hw_lock_);
    }
}

int
NativeMtkBluetooth::transportPowerOn(void *ctx)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    return (self != nullptr) ? self->powerUpController() : kErrnoEnodev;
}

int
NativeMtkBluetooth::transportQueryBoot(void *ctx)
{
    auto *self = static_cast<NativeMtkBluetooth *>(ctx);
    if (!self) {
        return kErrnoEnodev;
    }
    if (__atomic_load_n(&self->bt_powered_, __ATOMIC_ACQUIRE) != 0U) {
        return 0;
    }
    return static_cast<int>(__atomic_load_n(&self->last_boot_errno_, __ATOMIC_ACQUIRE));
}

void
NativeMtkBluetooth::loadFactoryMacAddress()
{
    uint8_t *buf = nullptr;
    uint32_t len = 0U;
    if (mtk_connsys_read_firmware_file("BT_Addr", &buf, &len) == 0 && buf != nullptr) {
        uint8_t parsed[6];
        if (mtk_hci_parse_bdaddr_file(buf, len, parsed)) {
            memcpy(mac_msb_, parsed, sizeof(mac_msb_));
        }
        mtk_connsys_free_firmware_file(buf, len);
    }
}

int
NativeMtkBluetooth::sendInitHciCommand(const uint8_t *h4_cmd, size_t cmd_len,
                                       uint16_t expected_opcode, uint8_t *out_status)
{
    if (!using_connsys_ || h4_cmd == nullptr || cmd_len < 4U) {
        return kErrnoEnodev;
    }

    __atomic_store_n(&hci_wait_done_, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&hci_wait_opcode_, expected_opcode, __ATOMIC_RELEASE);
    __atomic_store_n(&hci_waiting_, 1U, __ATOMIC_RELEASE);

    int rc = mtk_connsys_stp_send(MTK_STP_CH_BT, h4_cmd, static_cast<uint32_t>(cmd_len));
    if (rc != 0) {
        __atomic_store_n(&hci_waiting_, 0U, __ATOMIC_RELEASE);
        return (rc < 0) ? -rc : kErrnoEio;
    }

    uint64_t deadline = now_ms() + kHciCmdTimeoutMs;
    while (__atomic_load_n(&hci_wait_done_, __ATOMIC_ACQUIRE) == 0U) {
        if (now_ms() >= deadline) {
            __atomic_store_n(&hci_waiting_, 0U, __ATOMIC_RELEASE);
            return kErrnoEtimedout;
        }
        IOSleep(2U);
    }

    uint8_t st = 0xFFU;
    if (!mtk_hci_parse_cmd_complete(scratch_->hci_wait_evt, scratch_->hci_wait_evt_len,
                                    nullptr, nullptr, &st, nullptr, nullptr)) {
        return kErrnoEio;
    }
    if (out_status != nullptr) {
        *out_status = st;
    }
    return 0;
}

bool
NativeMtkBluetooth::runControllerInitSequence()
{
    uint8_t cmd[16];
    size_t len = 0U;
    uint8_t st = 0xFFU;

    /* 1. HCI_Reset (0x0C03) */
    if (!mtk_hci_build_reset(cmd, sizeof(cmd), &len) ||
        sendInitHciCommand(cmd, len, MTK_HCI_OP_RESET, &st) != 0 ||
        st != MTK_HCI_STATUS_SUCCESS) {
        return false;
    }

    /* 2. MTK_HCI_OP_SET_BDADDR (0xFC1A, 6 B LSB-first) */
    uint8_t bdaddr_lsb[6];
    mtk_hci_mac_msb_to_bdaddr_lsb(mac_msb_, bdaddr_lsb);
    if (mtk_hci_build_mtk_set_bdaddr(bdaddr_lsb, cmd, sizeof(cmd), &len)) {
        (void)sendInitHciCommand(cmd, len, MTK_HCI_OP_SET_BDADDR, &st);
    }

    /* 3. Read_Local_Version (0x1001) + Read_BD_ADDR (0x1009) */
    if (mtk_hci_build_read_local_version(cmd, sizeof(cmd), &len)) {
        (void)sendInitHciCommand(cmd, len, MTK_HCI_OP_READ_LOCAL_VERSION, &st);
    }
    if (mtk_hci_build_read_bdaddr(cmd, sizeof(cmd), &len)) {
        if (sendInitHciCommand(cmd, len, MTK_HCI_OP_READ_BD_ADDR, &st) == 0 &&
            st == MTK_HCI_STATUS_SUCCESS && scratch_->ctrl_info.bdaddr_valid) {
            mtk_hci_bdaddr_lsb_to_mac_msb(scratch_->ctrl_info.bdaddr_lsb, mac_msb_);
        }
    }

    /* 4. Read_Local_Supported_Features (0x1003) + LE_Read_Buffer_Size (0x2002) */
    if (mtk_hci_build_read_local_features(cmd, sizeof(cmd), &len)) {
        (void)sendInitHciCommand(cmd, len, MTK_HCI_OP_READ_LOCAL_FEATURES, &st);
    }
    if (mtk_hci_build_le_read_buffer_size(cmd, sizeof(cmd), &len)) {
        (void)sendInitHciCommand(cmd, len, MTK_HCI_OP_LE_READ_BUFFER_SIZE, &st);
    }

    return true;
}

int
NativeMtkBluetooth::powerUpController()
{
    if (__atomic_load_n(&bt_powered_, __ATOMIC_ACQUIRE) != 0U) {
        return 0;
    }
    if (!using_connsys_) {
        __atomic_store_n(&last_boot_errno_, kErrnoEnodev, __ATOMIC_RELEASE);
        return kErrnoEnodev;
    }

    IOLockLock(power_lock_);
    if (__atomic_load_n(&bt_powered_, __ATOMIC_ACQUIRE) != 0U) {
        IOLockUnlock(power_lock_);
        return 0;
    }

    /* Boost BTIF RX pump thread to 1 ms polling throughout WMT + HCI bring-up */
    __atomic_fetch_add(&pump_fast_req_, 1U, __ATOMIC_ACQ_REL);

    loadFactoryMacAddress();

    int rc = mtk_connsys_power_on();
    if (rc == 0) {
        rc = mtk_connsys_subsys_on(MTK_CONNSYS_SUBSYS_BT);
    }

    int darwin_err = 0;
    if (rc != 0) {
        darwin_err = (rc < 0) ? -rc : kErrnoEio;
    } else if (!runControllerInitSequence()) {
        /* WMT BT func enabled, but HCI Reset/init timed out (e.g. missing BT patch) */
        darwin_err = kErrnoEtimedout;
    }

    __atomic_fetch_sub(&pump_fast_req_, 1U, __ATOMIC_ACQ_REL);

    if (darwin_err == 0) {
        __atomic_store_n(&bt_powered_, 1U, __ATOMIC_RELEASE);
        __atomic_store_n(&last_boot_errno_, 0, __ATOMIC_RELEASE);
        refreshFirmwareLabel();
        publishRegistryProperties();
        mtk_bt_transport_set_boot_result(0);
        native_mtk_bt_stage = 5U;
        if (diag_enabled_) {
            IOLog("NativeMtkBluetooth: controller READY (hci=%u mfg=0x%04x le_mtu=%u)\n",
                  scratch_->ctrl_info.version.hci_version,
                  scratch_->ctrl_info.version.manufacturer,
                  scratch_->ctrl_info.le_acl_pkt_len);
        }
    } else {
        __atomic_store_n(&last_boot_errno_, darwin_err, __ATOMIC_RELEASE);
        mtk_bt_transport_set_boot_result(darwin_err);
    }

    IOLockUnlock(power_lock_);
    return darwin_err;
}

void
NativeMtkBluetooth::pumpThreadEntry(void *arg, wait_result_t waitResult)
{
    (void)waitResult;
    auto *self = static_cast<NativeMtkBluetooth *>(arg);
    if (self != nullptr) {
        self->pumpThreadLoop();
    }
    (void)thread_terminate(current_thread());
}

void
NativeMtkBluetooth::pumpThreadLoop()
{
    uint8_t rx_buf[kRxScratchBytes];

    while (__atomic_load_n(&pump_stop_, __ATOMIC_ACQUIRE) == 0U) {
        size_t got = 0U;
        uint64_t now = now_ms();

        IOLockLock(hw_lock_);
        if (btif_.initialized) {
            got = mtk_btif_read(&btif_, rx_buf, sizeof(rx_buf));
            if (got > 0U) {
                last_activity_ms_ = now;
            }
        }

        if (!using_connsys_) {
            if (got > 0U) {
                mtk_stp_rx_feed(&scratch_->local_stp, rx_buf, got,
                                &NativeMtkBluetooth::localStpPktRx,
                                &NativeMtkBluetooth::localStpRawTx, this);
            }
            if (scratch_->local_stp.mode == MTK_STP_MODE_FULL &&
                scratch_->local_stp.winspace < MTK_STP_WINSIZE &&
                (now - last_retry_ms_) >= kStpRetryCheckMs) {
                last_retry_ms_ = now;
                (void)mtk_stp_retransmit_pending(&scratch_->local_stp,
                                                 &NativeMtkBluetooth::localStpRawTx,
                                                 this);
            }
        }
        updateTelemetryLocked();
        IOLockUnlock(hw_lock_);

        /* Forward BTIF RX into MtkConnsys outside hw_lock_ (zero lock inversion!) */
        if (using_connsys_ && got > 0U) {
            mtk_connsys_btif_rx_bytes(rx_buf, static_cast<uint32_t>(got));
        }

        /* Drain H4 packets staged by connsysStpBtRx/localStpPktRx outside stpLock! */
        drainStagedBtRx();

        bool stay_fast =
            (got > 0U) ||
            (__atomic_load_n(&pump_fast_req_, __ATOMIC_ACQUIRE) != 0U) ||
            (__atomic_load_n(&client_connected_, __ATOMIC_ACQUIRE) != 0U) ||
            ((now - last_activity_ms_) < kPumpHotWindowMs);

        IOSleep(stay_fast ? kPumpActiveMs : kPumpIdleMs);
    }

    __atomic_store_n(&pump_exited_, 1U, __ATOMIC_RELEASE);
}

bool
NativeMtkBluetooth::start(IOService *provider)
{
    if (!IOService::start(provider)) {
        return false;
    }

    power_lock_ = IOLockAlloc();
    hw_lock_ = IOLockAlloc();
    tx_h4_lock_ = IOLockAlloc();
    rx_stage_lock_ = IOLockAlloc();
    if (!power_lock_ || !hw_lock_ || !tx_h4_lock_ || !rx_stage_lock_) {
        return false;
    }

    if (!mapRegisters()) {
        IOLog("NativeMtkBluetooth: failed to map MT6789 BTIF/APDMA/INFRACFG MMIO\n");
        return false;
    }

    struct mtk_btif_ops ops = {
        .read32 = &NativeMtkBluetooth::hwRead32,
        .write32 = &NativeMtkBluetooth::hwWrite32,
        .delay_us = &NativeMtkBluetooth::hwDelayUs,
    };

    struct mtk_btif_probe_diag diag;
    memset(&diag, 0, sizeof(diag));
    if (!mtk_btif_probe_hw(&ops, this, &diag)) {
        native_mtk_bt_stats[0] = diag.infra_cg0_sta;
        native_mtk_bt_stats[1] = diag.infra_cg5_sta;
        native_mtk_bt_stats[2] = 0U;
        native_mtk_bt_stats[3] = 0U;
        IOLog("NativeMtkBluetooth: hardware guard rejected probe (cg0=0x%08x cg5=0x%08x)\n",
              diag.infra_cg0_sta, diag.infra_cg5_sta);
        unmapRegisters();
        return false;
    }

    native_mtk_bt_stats[0] = diag.infra_cg0_sta;
    native_mtk_bt_stats[1] = diag.infra_cg5_sta;

    mtk_btif_dev_reset(&btif_, &ops, this);
    if (!mtk_btif_init_pio(&btif_)) {
        native_mtk_bt_stats[2] = btif_.post_ungate_lsr;
        native_mtk_bt_stats[3] = btif_.post_ungate_fakelcr;
        IOLog("NativeMtkBluetooth: BTIF PIO init failed (lsr=0x%08x fakelcr=0x%08x)\n",
              btif_.post_ungate_lsr, btif_.post_ungate_fakelcr);
        unmapRegisters();
        return false;
    }
    native_mtk_bt_stats[2] = btif_.post_ungate_lsr;
    native_mtk_bt_stats[3] = btif_.post_ungate_fakelcr;

    bool dma_ok = allocDmaRings();
    mtk_stp_init(&scratch_->local_stp, MTK_STP_MODE_FULL);
    mtk_hci_quirk_init(&scratch_->quirks, quirks_enabled_);

    /* 1. Start BTIF RX pump thread BEFORE attaching to MtkConnsys (zero WMT deadlock!) */
    __atomic_store_n(&pump_stop_, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&pump_exited_, 0U, __ATOMIC_RELEASE);
    if (kernel_thread_start(&NativeMtkBluetooth::pumpThreadEntry, this, &pump_thread_) != KERN_SUCCESS) {
        IOLog("NativeMtkBluetooth: failed to start BTIF pump thread\n");
        freeDmaRings();
        mtk_btif_shutdown(&btif_);
        unmapRegisters();
        return false;
    }

    /* 2. Attach BTIF transport + STP ch0 RX callback to NativeMtkConnsys if linked */
    if (mtk_connsys_available()) {
        using_connsys_ = true;
        mtk_connsys_attach_btif_transport(&NativeMtkBluetooth::connsysBtifTx, this);
        (void)mtk_connsys_stp_register_rx(MTK_STP_CH_BT,
                                          &NativeMtkBluetooth::connsysStpBtRx, this);
    }

    /* 3. Register 21H461 com.apple.uart.sk.bluetooth + BlueTool sysctls */
    struct mtk_bt_transport_ops tops = {
        .on_tx_bytes = &NativeMtkBluetooth::transportTxBytes,
        .on_client_state = &NativeMtkBluetooth::transportClientState,
        .on_power_on = &NativeMtkBluetooth::transportPowerOn,
        .on_query_boot = &NativeMtkBluetooth::transportQueryBoot,
    };
    int trc = mtk_bt_transport_register(&tops, this);
    if (trc != 0) {
        IOLog("NativeMtkBluetooth: Skywalk transport registration failed (%d)\n", trc);
        stop(provider);
        return false;
    }
    transport_registered_ = true;
    refreshFirmwareLabel();
    mtk_bt_transport_set_boot_result(kErrnoEnetdown);

    publishRegistryProperties();
    registerService();

    IOLockLock(hw_lock_);
    updateTelemetryLocked();
    IOLockUnlock(hw_lock_);

    /* Stage 4 = ready for BlueTool/bluetoothd on-demand power-on (zero boot stall!) */
    native_mtk_bt_stage = 4U;
    IOLog("NativeMtkBluetooth: started (dma=%d connsys=%d quirks=%d coex=%d transport=%s)\n",
          dma_ok ? 1 : 0, using_connsys_ ? 1 : 0, quirks_enabled_ ? 1 : 0,
          coex_enabled_ ? 1 : 0, MTK_BT_KCTL_NAME);
    return true;
}

void
NativeMtkBluetooth::stop(IOService *provider)
{
    if (transport_registered_) {
        mtk_bt_transport_unregister();
        transport_registered_ = false;
    }

    if (using_connsys_) {
        if (__atomic_load_n(&bt_powered_, __ATOMIC_ACQUIRE) != 0U) {
            (void)mtk_connsys_subsys_off(MTK_CONNSYS_SUBSYS_BT);
            __atomic_store_n(&bt_powered_, 0U, __ATOMIC_RELEASE);
        }
        mtk_connsys_stp_unregister_rx(MTK_STP_CH_BT);
        mtk_connsys_attach_btif_transport(nullptr, nullptr);
        using_connsys_ = false;
    }

    if (pump_thread_ != nullptr) {
        __atomic_store_n(&pump_stop_, 1U, __ATOMIC_RELEASE);
        for (uint32_t i = 0U; i < 200U; i++) {
            if (__atomic_load_n(&pump_exited_, __ATOMIC_ACQUIRE) != 0U) {
                break;
            }
            IOSleep(2U);
        }
        thread_deallocate(pump_thread_);
        pump_thread_ = nullptr;
    }

    if (hw_lock_ != nullptr) {
        IOLockLock(hw_lock_);
        mtk_btif_shutdown(&btif_);
        IOLockUnlock(hw_lock_);
    } else {
        mtk_btif_shutdown(&btif_);
    }

    freeDmaRings();
    unmapRegisters();
    IOService::stop(provider);
}

void
NativeMtkBluetooth::free()
{
    if (rx_stage_lock_ != nullptr) {
        IOLockFree(rx_stage_lock_);
        rx_stage_lock_ = nullptr;
    }
    if (tx_h4_lock_ != nullptr) {
        IOLockFree(tx_h4_lock_);
        tx_h4_lock_ = nullptr;
    }
    if (hw_lock_ != nullptr) {
        IOLockFree(hw_lock_);
        hw_lock_ = nullptr;
    }
    if (power_lock_ != nullptr) {
        IOLockFree(power_lock_);
        power_lock_ = nullptr;
    }
    IOService::free();
}

extern "C" IOService *
native_mtk_bluetooth_alloc_service(bool diag_enabled, bool quirks_enabled, bool coex_enabled)
{
    auto *svc = OSTypeAlloc(NativeMtkBluetooth);
    if (svc == nullptr) {
        return nullptr;
    }
    if (!svc->init()) {
        svc->release();
        return nullptr;
    }
    svc->configureOptions(diag_enabled, quirks_enabled, coex_enabled);
    return svc;
}
