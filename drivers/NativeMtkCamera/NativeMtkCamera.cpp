// SPDX-License-Identifier: BSD-2-Clause-Patent
// Coolpad CPDAY11 (MediaTek MT6789) Native Camera Subsystem Driver.
//
// Manages MT6789 SPM POWER_DOMAIN_CAM, TOPCKGEN 24 MHz CAMTG MCLKs, CAMSYS_MAIN,
// ET5907 7-channel camera PMIC (I2C5 @ 0x35), Rear/Front/Aux I2C sensors
// (HI-1337/SC5000CS on I2C8, OV8856/S5K5E2YA on I2C4, BF20A6 on I2C2),
// SENINF MIPI CSI-2 D-PHY, and CAMSV 4-buffer contiguous DMA capture ring.
//
// Exposes NativeMtkCameraService (IOService, slot-21 init(OSDictionary*)) +
// NativeMtkCameraUserClient (IOUserClient, open type 'CAM1', selectors 0..4 +
// shared read-only capture ring mapping via clientMemoryForType).

#include "MtkCamAbi.h"
#include "MtkCamHw.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <sys/errno.h>

extern "C" {
extern void flush_dcache64(addr64_t addr, unsigned length, int phys);
extern bool mtk_charger_available(void);
extern int  mtk_i2c5_read_reg8(uint8_t addr7, uint8_t reg, uint8_t *out);
extern int  mtk_i2c5_write_reg8(uint8_t addr7, uint8_t reg, uint8_t val);
IOService *native_mtk_camera_allocate(void);
}

// Observable diagnostic counters:
//   [0] stage: 0=uninit, 1=disabled, 2=absent/QEMU, 3=mapped, 4=probed, 5=streaming
//   [1] rear_model      [2] front_model     [3] aux_model
//   [4] power_on_cnt    [5] power_off_cnt   [6] frames_captured
//   [7] last_error
extern "C" volatile int32_t native_mtk_camera_stats[8] = { 0 };

static constexpr uint32_t kMtkCamMaxFrameBytes = 16U * 1024U * 1024U; // 16 MiB cap per slot

namespace {

bool gCamDiag = false;

void cam_delay_us(uint32_t us) {
    if (us >= 2000U) IOSleep(us / 1000U);
    else if (us > 0U) IODelay(us);
}

void cam_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void cam_log(const char *fmt, ...) {
    char buf[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    IOLog("NativeMtkCamera: %s\n", buf);
}

const char *sensor_model_name(uint32_t model) {
    switch (model) {
        case MTK_CAM_SENSOR_HI1337:   return "hi1337_mipi_raw";
        case MTK_CAM_SENSOR_SC5000CS: return "sc5000cs_mipi_raw";
        case MTK_CAM_SENSOR_OV8856:   return "ov8856_mipi_raw";
        case MTK_CAM_SENSOR_S5K5E2YA: return "s5k5e2ya_mipi_raw";
        case MTK_CAM_SENSOR_BF20A6:   return "bf20a6_yuv";
        default:                      return "none";
    }
}

uint64_t cam_now_ns() {
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns;
}

struct MmioWin {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap        *map  = nullptr;
    volatile uint8_t   *virt = nullptr;

    bool open(uint64_t phys, uint64_t size) {
        desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(phys), static_cast<IOByteCount>(size),
            kIODirectionInOut);
        if (!desc) return false;
        map = desc->map(kIOMapInhibitCache);
        if (!map) {
            OSSafeReleaseNULL(desc);
            return false;
        }
        virt = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        return virt != nullptr;
    }

    void close() {
        virt = nullptr;
        OSSafeReleaseNULL(map);
        OSSafeReleaseNULL(desc);
    }
};

}  // namespace

class NativeMtkCameraService;

class NativeMtkCameraUserClient : public IOUserClient {
    OSDeclareDefaultStructors(NativeMtkCameraUserClient)

    NativeMtkCameraService *owner = nullptr;
    bool administrator = false;

public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE {
        if (!IOUserClient::initWithTask(owningTask, securityID, type)) return false;
        administrator =
            (clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) == kIOReturnSuccess);
        return true;
    }

    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    IOReturn clientClose() APPLE_KEXT_OVERRIDE;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
                                 IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *, OSObject *,
                            void *) APPLE_KEXT_OVERRIDE;
};

class NativeMtkCameraService : public IOService {
    OSDeclareDefaultStructors(NativeMtkCameraService)

    enum { kMmioCount = 14 };
    MmioWin wins[kMmioCount];
    MtkCamHw hw{};
    lck_grp_t *lckGrp = nullptr;
    lck_mtx_t *mtx = nullptr;
    IOBufferMemoryDescriptor *ringMem = nullptr;
    uint32_t activeSlot = MTK_CAM_SLOT_REAR;
    uint32_t ringBufBytes = 0U;
    bool hwMapped = false;

public:
    // Explicitly override IOService::init(OSDictionary *) at vtable slot 21!
    bool init(OSDictionary *dict = nullptr) APPLE_KEXT_OVERRIDE {
        if (!IOService::init(dict)) return false;
        memset(&hw, 0, sizeof(hw));
        hw.delay_us = cam_delay_us;
        return true;
    }

    bool start(IOService *provider) APPLE_KEXT_OVERRIDE {
        if (!IOService::start(provider)) return false;

        uint32_t diag = 0U;
        PE_parse_boot_argn("mtk-cam-diag", &diag, sizeof(diag));
        gCamDiag = (diag != 0U);

        lckGrp = lck_grp_alloc_init("mtk-cam", LCK_GRP_ATTR_NULL);
        if (lckGrp) mtx = lck_mtx_alloc_init(lckGrp, LCK_ATTR_NULL);
        if (!mtx) return false;

        static const uint64_t kPhys[kMmioCount] = {
            MTK_CAM_TOPCKGEN_PHYS,   MTK_CAM_INFRACFG_PHYS,  MTK_CAM_PIO_PHYS,
            MTK_CAM_SPM_PHYS,        MTK_CAM_APDMA_PHYS,     MTK_CAM_IMP_IIC_C_PHYS,
            MTK_CAM_IMP_IIC_EN_PHYS, MTK_CAM_I2C5_PHYS,      MTK_CAM_I2C8_PHYS,
            MTK_CAM_I2C4_PHYS,       MTK_CAM_I2C2_PHYS,      MTK_CAM_CAMSYS_PHYS,
            MTK_CAM_SENINF_TOP_PHYS, MTK_CAM_CAMSV2_PHYS,
        };
        for (unsigned i = 0U; i < kMmioCount; ++i) {
            if (!wins[i].open(kPhys[i], MTK_CAM_PAGE_SIZE)) {
                native_mtk_camera_stats[7] = -ENOMEM;
                return false;
            }
        }
        hw.topckgen   = wins[0].virt;
        hw.infracfg   = wins[1].virt;
        hw.pio        = wins[2].virt;
        hw.spm        = wins[3].virt;
        hw.apdma      = wins[4].virt;
        hw.imp_iic_c  = wins[5].virt;
        hw.imp_iic_en = wins[6].virt;
        hw.i2c_pmic   = wins[7].virt;
        hw.i2c_rear   = wins[8].virt;
        hw.i2c_front  = wins[9].virt;
        hw.i2c_aux    = wins[10].virt;
        hw.camsys     = wins[11].virt;
        hw.seninf     = wins[12].virt;
        hw.camsv      = wins[13].virt;
        hwMapped = true;

        if (!mtk_cam_hw_bus_alive(&hw)) {
            native_mtk_camera_stats[0] = 2;
            cam_log("MT6789 SPM/TOPCKGEN unavailable (QEMU/non-MT6789); skipping");
            return false;
        }
        native_mtk_camera_stats[0] = 3;

        uint32_t do_probe = 1U;
        PE_parse_boot_argn("mtk-cam-probe-sensors", &do_probe, sizeof(do_probe));
        if (do_probe != 0U) {
            probeAllSensorsAndPowerDown();
        }
        native_mtk_camera_stats[0] = 4;

        setProperty("IOClassNameOverride", "NativeMtkCameraService");
        setProperty("Built-In", true);
        setProperty("rear-sensor-model", sensor_model_name(hw.sensors[MTK_CAM_SLOT_REAR].model));
        setProperty("front-sensor-model", sensor_model_name(hw.sensors[MTK_CAM_SLOT_FRONT].model));
        setProperty("aux-sensor-model", sensor_model_name(hw.sensors[MTK_CAM_SLOT_AUX].model));
        setProperty("NativeSandboxGrantProcess",
                    "mediaserverd,cameracaptured,appleh13camerad,AVConference");
        registerService();
        cam_log("ready (rear=%s front=%s aux=%s)",
                sensor_model_name(hw.sensors[MTK_CAM_SLOT_REAR].model),
                sensor_model_name(hw.sensors[MTK_CAM_SLOT_FRONT].model),
                sensor_model_name(hw.sensors[MTK_CAM_SLOT_AUX].model));
        return true;
    }

    void releaseRingMemLocked() {
        if (ringMem) {
            ringMem->complete();
            OSSafeReleaseNULL(ringMem);
        }
        ringBufBytes = 0U;
    }

    void syncSharedI2c5Locked() {
        if (mtk_charger_available()) {
            hw.i2c5_read_reg8 = mtk_i2c5_read_reg8;
            hw.i2c5_write_reg8 = mtk_i2c5_write_reg8;
        } else {
            hw.i2c5_read_reg8 = nullptr;
            hw.i2c5_write_reg8 = nullptr;
        }
    }

    void stop(IOService *provider) APPLE_KEXT_OVERRIDE {
        if (mtx) {
            lck_mtx_lock(mtx);
            syncSharedI2c5Locked();
            stopStreamLocked();
            if (activeSlot < MTK_CAM_SLOT_MAX) {
                (void)mtk_cam_power_slot(&hw, activeSlot, false);
            }
            if (hw.i2c5_write_reg8 || hw.i2c_pmic) {
                (void)mtk_et5907_power_down(&hw);
            }
            if (hw.camsys_powered) {
                (void)mtk_cam_spm_power_off(&hw);
                native_mtk_camera_stats[5] = native_mtk_camera_stats[5] + 1;
            }
            releaseRingMemLocked();
            lck_mtx_unlock(mtx);
        }
        IOService::stop(provider);
    }

    void free() APPLE_KEXT_OVERRIDE {
        releaseRingMemLocked();
        for (unsigned i = 0U; i < kMmioCount; ++i) wins[i].close();
        if (mtx) { lck_mtx_free(mtx, lckGrp); mtx = nullptr; }
        if (lckGrp) { lck_grp_free(lckGrp); lckGrp = nullptr; }
        IOService::free();
    }

    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *, IOUserClient **handler) APPLE_KEXT_OVERRIDE {
        if (!handler) return kIOReturnBadArgument;
        if (type != 0U && type != MTK_CAM_OPEN_TYPE) return kIOReturnUnsupported;
        auto *client = OSTypeAlloc(NativeMtkCameraUserClient);
        if (!client || !client->initWithTask(owningTask, securityID, type)) {
            OSSafeReleaseNULL(client);
            return kIOReturnNoMemory;
        }
        if (!client->attach(this)) { client->release(); return kIOReturnError; }
        if (!client->start(this)) { client->detach(this); client->release(); return kIOReturnError; }
        *handler = client;
        return kIOReturnSuccess;
    }

    void probeAllSensorsAndPowerDown() {
        lck_mtx_lock(mtx);
        syncSharedI2c5Locked();
        mtk_cam_i2c_enable_clocks(&hw);
        /* Never reset shared I2C5 when NativeMtkCharger owns UPM6922/UPM7610 on I2C5! */
        if (!hw.i2c5_write_reg8) {
            mtk_cam_i2c_reset(&hw, hw.i2c_pmic, MTK_CAM_APDMA_I2C5_OFF);
        }
        mtk_cam_i2c_reset(&hw, hw.i2c_rear, MTK_CAM_APDMA_I2C8_OFF);
        mtk_cam_i2c_reset(&hw, hw.i2c_front, MTK_CAM_APDMA_I2C4_OFF);
        mtk_cam_i2c_reset(&hw, hw.i2c_aux, MTK_CAM_APDMA_I2C2_OFF);

        for (uint32_t slot = 0U; slot < MTK_CAM_SLOT_MAX; ++slot) {
            (void)mtk_cam_power_slot(&hw, slot, true);
            const int rc = mtk_cam_probe_slot(&hw, slot);
            (void)mtk_cam_power_slot(&hw, slot, false);
            if (rc == 0 && gCamDiag) {
                cam_log("slot %u probed: %s (id=0x%04x @0x%02x %u-lane)",
                        slot, sensor_model_name(hw.sensors[slot].model),
                        hw.sensors[slot].chip_id, hw.sensors[slot].i2c_addr,
                        hw.sensors[slot].csi_lanes);
            }
        }
        (void)mtk_et5907_power_down(&hw); /* Zero standby draw on ET5907 after probe */
        native_mtk_camera_stats[1] = static_cast<int32_t>(hw.sensors[0].model);
        native_mtk_camera_stats[2] = static_cast<int32_t>(hw.sensors[1].model);
        native_mtk_camera_stats[3] = static_cast<int32_t>(hw.sensors[2].model);
        lck_mtx_unlock(mtx);
    }

    void stopStreamLocked() {
        if (hw.ring.active) {
            mtk_cam_camsv_stop(&hw);
        }
        if (activeSlot < MTK_CAM_SLOT_MAX && hw.sensors[activeSlot].streaming) {
            (void)mtk_cam_sensor_set_stream(&hw, activeSlot, false, false);
        }
        if (native_mtk_camera_stats[0] == 5) native_mtk_camera_stats[0] = 4;
    }

    IOReturn getInfo(MtkCamInfoResp *resp) {
        if (!resp) return kIOReturnBadArgument;
        lck_mtx_lock(mtx);
        memset(resp, 0, sizeof(*resp));
        resp->abi_version = MTK_CAM_ABI_VERSION;
        resp->camsys_powered = hw.camsys_powered;
        resp->active_slot = activeSlot;
        resp->ring_buf_bytes = ringBufBytes;
        for (uint32_t i = 0U; i < MTK_CAM_SLOT_MAX; ++i) {
            resp->slots[i].model = hw.sensors[i].model;
            resp->slots[i].chip_id = hw.sensors[i].chip_id;
            resp->slots[i].i2c_addr = hw.sensors[i].i2c_addr;
            resp->slots[i].csi_lanes = hw.sensors[i].csi_lanes;
            resp->slots[i].csi_dt = hw.sensors[i].csi_dt;
            resp->slots[i].streaming = hw.sensors[i].streaming;
            resp->slots[i].max_width = hw.sensors[i].max_width;
            resp->slots[i].max_height = hw.sensors[i].max_height;
        }
        lck_mtx_unlock(mtx);
        return kIOReturnSuccess;
    }

    IOReturn powerSlot(const MtkCamPowerReq *req) {
        if (!req || req->slot >= MTK_CAM_SLOT_MAX) return kIOReturnBadArgument;
        lck_mtx_lock(mtx);
        syncSharedI2c5Locked();
        int rc = 0;
        if (req->power_on != 0U) {
            if (!hw.camsys_powered) {
                rc = mtk_cam_spm_power_on(&hw);
                if (rc == 0) native_mtk_camera_stats[4] = native_mtk_camera_stats[4] + 1;
            }
            if (rc == 0) {
                mtk_cam_i2c_enable_clocks(&hw);
                rc = mtk_cam_power_slot(&hw, req->slot, true);
                if (rc == 0 && hw.sensors[req->slot].model == MTK_CAM_SENSOR_NONE) {
                    (void)mtk_cam_probe_slot(&hw, req->slot);
                }
                activeSlot = req->slot;
            }
        } else {
            stopStreamLocked();
            rc = mtk_cam_power_slot(&hw, req->slot, false);
            (void)mtk_et5907_power_down(&hw);
            if (hw.camsys_powered) {
                (void)mtk_cam_spm_power_off(&hw);
                native_mtk_camera_stats[5] = native_mtk_camera_stats[5] + 1;
            }
        }
        lck_mtx_unlock(mtx);
        return (rc == 0) ? kIOReturnSuccess : kIOReturnError;
    }

    IOReturn configureStream(const MtkCamConfigReq *req, MtkCamConfigResp *resp) {
        if (!req || !resp || req->slot >= MTK_CAM_SLOT_MAX) return kIOReturnBadArgument;
        lck_mtx_lock(mtx);
        stopStreamLocked();

        const MtkCamSensorInfo &s = hw.sensors[req->slot];
        const uint32_t w = (req->width != 0U) ? req->width : (s.cur_width ? s.cur_width : 640U);
        const uint32_t h = (req->height != 0U) ? req->height : (s.cur_height ? s.cur_height : 480U);
        const uint8_t dt = s.csi_dt ? s.csi_dt : MTK_CSI2_DT_RAW10;
        const uint8_t lanes = s.csi_lanes ? s.csi_lanes : 2U;

        const uint32_t raw_bpl = (dt == MTK_CSI2_DT_YUV422_8) ? (w * 2U) : ((w * 10U + 7U) / 8U);
        const uint32_t stride = (raw_bpl + 15U) & ~15U;
        const uint64_t frame_sz = static_cast<uint64_t>(stride) * static_cast<uint64_t>(h);
        if (w == 0U || h == 0U || w > 4208U || h > 3120U || frame_sz > kMtkCamMaxFrameBytes) {
            lck_mtx_unlock(mtx);
            return kIOReturnBadArgument;
        }
        const uint32_t slot_sz = static_cast<uint32_t>((frame_sz + 4095ULL) & ~4095ULL);
        const uint32_t total_sz = slot_sz * MTK_CAM_RING_BUFS;

        releaseRingMemLocked();
        const IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                  static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
                                  static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
        ringMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, opts, total_sz, 0x0000000FFFFFFFF0ULL);
        if (!ringMem || ringMem->prepare() != kIOReturnSuccess) {
            OSSafeReleaseNULL(ringMem);
            lck_mtx_unlock(mtx);
            return kIOReturnNoMemory;
        }
        memset(ringMem->getBytesNoCopy(), 0, total_sz);
        const uint64_t base_pa = static_cast<uint64_t>(ringMem->getPhysicalAddress());
        uint64_t phys[MTK_CAM_RING_BUFS];
        for (uint32_t i = 0U; i < MTK_CAM_RING_BUFS; ++i) {
            phys[i] = base_pa + static_cast<uint64_t>(i) * static_cast<uint64_t>(slot_sz);
        }

        if (!hw.camsys_powered) {
            if (mtk_cam_spm_power_on(&hw) != 0) {
                lck_mtx_unlock(mtx);
                return kIOReturnNotReady;
            }
            native_mtk_camera_stats[4] = native_mtk_camera_stats[4] + 1;
        }

        const int rc1 = mtk_cam_seninf_configure(&hw, lanes, dt, req->slot);
        const int rc2 = mtk_cam_camsv_ring_init(&hw, w, h, dt, phys);
        if (rc1 != 0 || rc2 != 0) {
            lck_mtx_unlock(mtx);
            return kIOReturnError;
        }
        activeSlot = req->slot;
        ringBufBytes = slot_sz;

        resp->slot = req->slot;
        resp->width = w;
        resp->height = h;
        resp->stride = stride;
        resp->frame_bytes = hw.ring.frame_bytes;
        resp->ring_buf_count = MTK_CAM_RING_BUFS;
        lck_mtx_unlock(mtx);
        return kIOReturnSuccess;
    }

    IOReturn setStream(const MtkCamStreamReq *req) {
        if (!req || req->slot >= MTK_CAM_SLOT_MAX) return kIOReturnBadArgument;
        lck_mtx_lock(mtx);
        int rc = 0;
        if (req->enable != 0U) {
            if (!ringMem || !hw.camsys_powered) {
                lck_mtx_unlock(mtx);
                return kIOReturnNotReady;
            }
            mtk_cam_camsv_start(&hw);
            rc = mtk_cam_sensor_set_stream(&hw, req->slot, true, req->test_pattern != 0U);
            if (rc == 0) {
                native_mtk_camera_stats[0] = 5;
            } else {
                mtk_cam_camsv_stop(&hw);
            }
        } else {
            stopStreamLocked();
        }
        lck_mtx_unlock(mtx);
        return (rc == 0) ? kIOReturnSuccess : kIOReturnError;
    }

    IOReturn pollFrame(MtkCamFrameResp *resp) {
        if (!resp) return kIOReturnBadArgument;
        lck_mtx_lock(mtx);
        memset(resp, 0, sizeof(*resp));
        uint32_t idx = 0U;
        if (hw.camsys_powered && hw.ring.active && mtk_cam_camsv_poll_frame(&hw, &idx) != 0) {
            const uint64_t pa = hw.ring.buf_phys[idx];
            flush_dcache64(static_cast<addr64_t>(pa), hw.ring.frame_bytes, 1);
            resp->frame_ready = 1U;
            resp->buf_index = idx;
            resp->frame_seq = hw.ring.completed_frames;
            resp->frame_bytes = hw.ring.frame_bytes;
            resp->timestamp_ns = cam_now_ns();
            native_mtk_camera_stats[6] = static_cast<int32_t>(hw.ring.completed_frames);
        }
        lck_mtx_unlock(mtx);
        return kIOReturnSuccess;
    }

    IOReturn mapRingMemory(IOOptionBits *options, IOMemoryDescriptor **memory) {
        if (!options || !memory) return kIOReturnBadArgument;
        lck_mtx_lock(mtx);
        if (!ringMem) {
            lck_mtx_unlock(mtx);
            return kIOReturnNotReady;
        }
        *options = kIOMapReadOnly;
        ringMem->retain();
        *memory = ringMem;
        lck_mtx_unlock(mtx);
        return kIOReturnSuccess;
    }
};

OSDefineMetaClassAndStructors(NativeMtkCameraUserClient, IOUserClient)
OSDefineMetaClassAndStructors(NativeMtkCameraService, IOService)

bool NativeMtkCameraUserClient::start(IOService *provider) {
    if (!IOUserClient::start(provider)) return false;
    owner = OSDynamicCast(NativeMtkCameraService, provider);
    return owner != nullptr;
}

IOReturn NativeMtkCameraUserClient::clientClose() {
    owner = nullptr;
    terminate();
    return kIOReturnSuccess;
}

IOReturn NativeMtkCameraUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
                                                        IOMemoryDescriptor **memory) {
    if (!administrator) return kIOReturnNotPrivileged;
    if (!owner || type != 0U) return kIOReturnUnsupported;
    return owner->mapRingMemory(options, memory);
}

IOReturn NativeMtkCameraUserClient::externalMethod(uint32_t selector,
                                                   IOExternalMethodArguments *args,
                                                   IOExternalMethodDispatch *,
                                                   OSObject *, void *) {
    if (!owner || !args) return kIOReturnBadArgument;
    switch (selector) {
        case MTK_CAM_SEL_GET_INFO:
            if (!args->structureOutput || args->structureOutputSize < sizeof(MtkCamInfoResp)) {
                return kIOReturnBadArgument;
            }
            args->structureOutputSize = sizeof(MtkCamInfoResp);
            return owner->getInfo(static_cast<MtkCamInfoResp *>(args->structureOutput));

        case MTK_CAM_SEL_POWER_SLOT:
            if (!administrator) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize != sizeof(MtkCamPowerReq)) {
                return kIOReturnBadArgument;
            }
            return owner->powerSlot(static_cast<const MtkCamPowerReq *>(args->structureInput));

        case MTK_CAM_SEL_CONFIGURE_STREAM:
            if (!administrator) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize != sizeof(MtkCamConfigReq) ||
                !args->structureOutput || args->structureOutputSize < sizeof(MtkCamConfigResp)) {
                return kIOReturnBadArgument;
            }
            args->structureOutputSize = sizeof(MtkCamConfigResp);
            return owner->configureStream(
                static_cast<const MtkCamConfigReq *>(args->structureInput),
                static_cast<MtkCamConfigResp *>(args->structureOutput));

        case MTK_CAM_SEL_SET_STREAM:
            if (!administrator) return kIOReturnNotPrivileged;
            if (!args->structureInput || args->structureInputSize != sizeof(MtkCamStreamReq)) {
                return kIOReturnBadArgument;
            }
            return owner->setStream(static_cast<const MtkCamStreamReq *>(args->structureInput));

        case MTK_CAM_SEL_POLL_FRAME:
            if (!administrator) return kIOReturnNotPrivileged;
            if (!args->structureOutput || args->structureOutputSize < sizeof(MtkCamFrameResp)) {
                return kIOReturnBadArgument;
            }
            args->structureOutputSize = sizeof(MtkCamFrameResp);
            return owner->pollFrame(static_cast<MtkCamFrameResp *>(args->structureOutput));

        default:
            return kIOReturnUnsupported;
    }
}

extern "C" IOService *native_mtk_camera_allocate(void) {
    return OSTypeAlloc(NativeMtkCameraService);
}
