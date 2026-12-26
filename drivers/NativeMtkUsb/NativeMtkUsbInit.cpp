// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred startup entry point for Coolpad CPDAY11 NativeMtkUsb.
// Kept in a separate translation unit (0 __DATA,__mod_init_func) so:
//   1. Read-only QEMU / dead-bus guard runs BEFORE loading any USB kexts or
//      registering NativeMtkUsbController's metaclass (zero register writes
//      when MT6789 MUSB hardware at 0x11200000 is absent).
//   2. com.apple.iokit.IOUSBDeviceFamily + com.apple.driver.AppleUSBDeviceMux
//      are loaded first, and sizeof(IOUSBDeviceController) == 0x228 is verified
//      before invoking OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...).
//   3. device->init() dispatches IOService::init(OSDictionary*) (slot 21),
//      matching NativeMtkUsbController::init(OSDictionary*).

#include "MtkMusbHw.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_mtk_usb_stage;
extern volatile int32_t native_mtk_usb_stats[16];
extern void native_mtk_usb_set_super_metaclass(const OSMetaClass *mc);
extern IOService *native_mtk_usb_allocate(void);
extern void _GLOBAL__sub_I_NativeMtkUsb_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkUsb.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern kern_return_t OSKextLoadKextWithIdentifier(const char *identifier);

volatile int native_mtk_usb_meta_status = -1;
}

namespace {

constexpr uint32_t kExpectedIOUSBDeviceControllerSize = 0x228u;
volatile uint32_t gUsbLateProbeOnce = 0u;

struct ProbeCtx {
    volatile uint8_t *bases[MTK_USB_REG_COUNT];
};

uint32_t probeRead32(void *ctx, uint32_t region, uint32_t offset) {
    ProbeCtx *p = static_cast<ProbeCtx *>(ctx);
    if (!p || region >= MTK_USB_REG_COUNT || !p->bases[region]) {
        return 0xFFFFFFFFu;
    }
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(p->bases[region] + offset);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

// Read-only AO guard (TOPCKGEN + INFRACFG_AO + APMIXEDSYS) so we never touch
// MUSB@0x11200000 before mtk_usb_enable_clocks() ungates its bus clock, and we
// reject both 0xFFFFFFFF and QEMU virt's all-zero reads with zero writes.
bool probeUsbAoHardwareReadOnly() {
    static constexpr struct {
        uint32_t region;
        uint64_t phys;
        uint64_t size;
    } kAoRegions[3] = {
        { MTK_USB_REG_TOPCKGEN,    MTK_USB_TOPCKGEN_PHYS,    MTK_USB_TOPCKGEN_SIZE },
        { MTK_USB_REG_INFRACFG_AO, MTK_USB_INFRACFG_AO_PHYS, MTK_USB_INFRACFG_AO_SIZE },
        { MTK_USB_REG_APMIXEDSYS,  MTK_USB_APMIXEDSYS_PHYS,  MTK_USB_APMIXEDSYS_SIZE },
    };

    IOMemoryMap *maps[3] = {};
    ProbeCtx ctx = {};
    bool ok = true;
    for (unsigned i = 0u; i < 3u; ++i) {
        IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kAoRegions[i].phys),
            static_cast<IOByteCount>(kAoRegions[i].size),
            kIODirectionIn);
        if (!desc) {
            ok = false;
            break;
        }
        maps[i] = desc->map(kIOMapInhibitCache);
        desc->release();
        if (!maps[i]) {
            ok = false;
            break;
        }
        ctx.bases[kAoRegions[i].region] =
            reinterpret_cast<volatile uint8_t *>(maps[i]->getVirtualAddress());
    }

    bool present = false;
    if (ok) {
        MtkMusbOps ops = {};
        ops.ctx = &ctx;
        ops.read32 = &probeRead32;
        present = mtk_usb_ao_present(&ops);
    }
    for (unsigned i = 0u; i < 3u; ++i) {
        if (maps[i]) {
            maps[i]->release();
        }
    }
    return present;
}

}  // namespace

extern "C" void native_mtk_usb_late_probe(void) {
    // Opt-in via mtk-usb=1 until Stage 9 prelinks IOUSBDeviceFamily + AppleUSBDeviceMux.
    uint32_t enabled = 0u;
    PE_parse_boot_argn("mtk-usb", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_usb_stage = 1u;
        native_mtk_usb_stats[0] = 1;
        return;
    }
    if (__atomic_exchange_n(&gUsbLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    // Read-only AO QEMU / dead-bus guard (zero MMIO writes, never reads gated MUSB).
    if (!probeUsbAoHardwareReadOnly()) {
        native_mtk_usb_stage = 2u;
        native_mtk_usb_stats[0] = 2;
        IOLog("NativeMtkUsb: MT6789 AO clock regs absent (QEMU/non-MTK), skipping probe\n");
        return;
    }

    const kern_return_t famRc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOUSBDeviceFamily");
    if (famRc != kOSReturnSuccess && famRc != kOSKextReturnStartStopError) {
        native_mtk_usb_stage = 3u;
        native_mtk_usb_stats[0] = 3;
        IOLog("NativeMtkUsb: IOUSBDeviceFamily not prelinked/loadable (rc=0x%x)\n",
              static_cast<unsigned>(famRc));
        return;
    }
    // Load AppleUSBDeviceMux (usbmuxd/lockdownd) and optional AppleUSBDeviceNCM.
    (void)OSKextLoadKextWithIdentifier("com.apple.driver.AppleUSBDeviceMux");
    (void)OSKextLoadKextWithIdentifier("com.apple.driver.AppleUSBDeviceNCM");

    const OSSymbol *superSym = OSSymbol::withCStringNoCopy("IOUSBDeviceController");
    const OSMetaClass *superMeta = superSym ? OSMetaClass::getMetaClassWithName(superSym) : nullptr;
    if (superSym) {
        superSym->release();
    }
    if (!superMeta || superMeta->getClassSize() != kExpectedIOUSBDeviceControllerSize) {
        native_mtk_usb_stage = 4u;
        native_mtk_usb_stats[0] = 4;
        IOLog("NativeMtkUsb: IOUSBDeviceController ABI mismatch (meta=%p size=0x%x expected=0x%x)\n",
              static_cast<const void *>(superMeta),
              superMeta ? superMeta->getClassSize() : 0u,
              kExpectedIOUSBDeviceControllerSize);
        return;
    }

    native_mtk_usb_set_super_metaclass(superMeta);
    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkUsb_cpp);
    native_mtk_usb_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkUsb: deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }
    native_mtk_usb_stage = 5u;
    native_mtk_usb_stats[0] = 5;

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkUsb: IOPlatformExpert and IOResources unavailable\n");
        return;
    }

    IOService *device = native_mtk_usb_allocate();
    if (!device) {
        IOLog("NativeMtkUsb: allocation failed\n");
        return;
    }
    if (!device->init()) {
        IOLog("NativeMtkUsb: init failed\n");
        device->release();
        return;
    }
    if (!device->attach(provider)) {
        IOLog("NativeMtkUsb: attach failed\n");
        device->release();
        return;
    }
    if (!device->start(provider)) {
        device->detach(provider);
    }
    device->release();
}
