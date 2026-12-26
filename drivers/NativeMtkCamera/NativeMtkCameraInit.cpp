// SPDX-License-Identifier: BSD-2-Clause-Patent
// Zero-ctor deferred entry point for Coolpad CPDAY11 NativeMtkCamera.
// Must contain ZERO __DATA,__mod_init_func entries. Performs read-only QEMU
// dead-bus guard on SPM PWR_STATUS before registering metaclasses, and invokes
// IOService::init(OSDictionary * = nullptr) (vtable slot 21).
#include "MtkCamHw.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile int32_t native_mtk_camera_stats[8];
extern void native_mtk_camera_static_init(void)
    __asm__("__GLOBAL__sub_I_NativeMtkCamera.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern IOService *native_mtk_camera_allocate(void);
void native_mtk_camera_late_probe(void);

volatile int native_mtk_camera_meta_status = -1;
}

static volatile uint32_t gCamLateProbeOnce = 0U;

static bool cam_precheck_spm_alive() {
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_CAM_SPM_PHYS),
        static_cast<IOByteCount>(MTK_CAM_PAGE_SIZE), kIODirectionInOut);
    if (!desc) return false;
    IOMemoryMap *map = desc->map(kIOMapInhibitCache);
    bool alive = false;
    if (map) {
        volatile uint8_t *spm = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        if (spm) {
            const uint32_t pwr = mtk_cam_rd32(spm, MTK_CAM_SPM_PWR_STATUS);
            const uint32_t pwr2 = mtk_cam_rd32(spm, MTK_CAM_SPM_PWR_STATUS_2ND);
            alive = (pwr != 0xFFFFFFFFU && pwr2 != 0xFFFFFFFFU && (pwr != 0U || pwr2 != 0U));
        }
        map->release();
    }
    desc->release();
    return alive;
}

extern "C" void native_mtk_camera_late_probe(void) {
    uint32_t enabled = 1U;
    PE_parse_boot_argn("mtk-cam", &enabled, sizeof(enabled));
    if (enabled == 0U) {
        native_mtk_camera_stats[0] = 1;
        IOLog("NativeMtkCamera: disabled by boot-arg mtk-cam=0\n");
        return;
    }

    if (!cam_precheck_spm_alive()) {
        native_mtk_camera_stats[0] = 2;
        IOLog("NativeMtkCamera: MT6789 SPM unavailable (QEMU/non-MT6789); skipping\n");
        return;
    }

    if (__atomic_exchange_n(&gCamLateProbeOnce, 1U, __ATOMIC_ACQ_REL) != 0U) {
        return;
    }

    const OSReturn rc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier, &native_mtk_camera_static_init);
    native_mtk_camera_meta_status = static_cast<int>(rc);
    if (rc != kOSReturnSuccess) {
        IOLog("NativeMtkCamera: OSKextRegisterBoardClasses failed (0x%08x)\n",
              static_cast<unsigned>(rc));
        return;
    }

    IOService *platform = IOService::getPlatform();
    IOService *svc = native_mtk_camera_allocate();
    if (!platform || !svc) {
        OSSafeReleaseNULL(svc);
        return;
    }
    // Dispatches IOService::init(OSDictionary *) at vtable slot 21
    if (!svc->init(nullptr)) {
        svc->release();
        return;
    }
    svc->setName("NativeMtkCamera");
    if (!svc->attach(platform)) {
        svc->release();
        return;
    }
    if (!svc->start(platform)) {
        svc->detach(platform);
        svc->release();
        return;
    }
    svc->release();
}
