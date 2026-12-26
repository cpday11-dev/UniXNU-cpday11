// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Deferred startup entry point for Coolpad CPDAY11 NativeMtkAudioInput
// (Microphone UL1/VUL12 + Earpiece/Headphone DL2->ADDA via MT6358/MT6366).
//
// Zero static constructors / zero __DATA,__mod_init_func:
//   - Boot-args:
//       mtk-audio-in=0|1      (default 1; 0 skips probe cleanly)
//       mtk-audio-in-diag=0|1 (default 0)
//       mtk-audio-in-mic=0|1  (default 0 = Main Mic AIN0; 1 = Sub Mic AIN2)
//       mtk-audio-in-out=0|1|2 (default 1 = Earpiece/Receiver; 0 = Mic only; 2 = Headphone)
//   - QEMU / non-MT6789 guard checks SPM PWR_STATUS, PIO DIN0, and mtk_pwrap_available()
//     BEFORE loading IOAudio2Family or registering any metaclass.
//   - Explicitly calls dev->init(nullptr) via IOService/IOAudio2Device slot 21 (+0xA8).

#include "MtkAudioInputHw.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern volatile uint32_t native_mtk_audio_in_stage;
extern volatile int32_t  native_mtk_audio_in_stats[16];
extern void native_mtk_audio_in_set_super_metaclass(const OSMetaClass *mc);
extern IOService *native_mtk_audio_in_allocate(uint32_t roleVal, bool diag,
                                               uint32_t micSrc, uint32_t outRoute);
extern bool mtk_pwrap_available(void);
extern void _GLOBAL__sub_I_NativeMtkAudioInput_cpp(void)
    __asm__("__GLOBAL__sub_I_NativeMtkAudioInput.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));

volatile int native_mtk_audio_in_meta_status = -1;
}

namespace {

volatile uint32_t gAudioInLateProbeOnce = 0u;
constexpr uint32_t kExpectedIOAudio2DeviceSize = 0xe8u;

bool probeMtkAudioInputHardwarePresent() {
    if (!mtk_pwrap_available()) {
        return false;
    }

    IOMemoryDescriptor *spmDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_AUDIN_SPM_PHYS),
        static_cast<IOByteCount>(MTK_AUDIN_SPM_SIZE),
        kIODirectionInOut);
    if (!spmDesc) {
        return false;
    }
    IOMemoryMap *spmMap = spmDesc->map(kIOMapInhibitCache);
    if (!spmMap) {
        spmDesc->release();
        return false;
    }
    volatile uint8_t *base = reinterpret_cast<volatile uint8_t *>(spmMap->getVirtualAddress());
    uint32_t spmSta = UINT32_C(0xFFFFFFFF);
    if (base) {
        spmSta = *reinterpret_cast<volatile uint32_t *>(base + MTK_AUDIN_SPM_PWR_STATUS);
        __asm__ volatile("dsb ld" ::: "memory");
    }
    spmMap->release();
    spmDesc->release();
    if (spmSta == UINT32_C(0xFFFFFFFF)) {
        return false;
    }

    IOMemoryDescriptor *pioDesc = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(MTK_AUDIN_PIO_PHYS),
        static_cast<IOByteCount>(MTK_AUDIN_PIO_SIZE),
        kIODirectionInOut);
    if (!pioDesc) {
        return false;
    }
    IOMemoryMap *pioMap = pioDesc->map(kIOMapInhibitCache);
    if (!pioMap) {
        pioDesc->release();
        return false;
    }
    volatile uint8_t *pioBase = reinterpret_cast<volatile uint8_t *>(pioMap->getVirtualAddress());
    uint32_t pioDin = UINT32_C(0xFFFFFFFF);
    if (pioBase) {
        pioDin = *reinterpret_cast<volatile uint32_t *>(pioBase + MTK_AUDIN_PIO_DIN0);
        __asm__ volatile("dsb ld" ::: "memory");
    }
    pioMap->release();
    pioDesc->release();
    return pioDin != UINT32_C(0xFFFFFFFF);
}

bool launchEndpoint(IOService *provider, uint32_t roleVal, bool diag,
                    uint32_t micSrc, uint32_t outRoute) {
    IOService *dev = native_mtk_audio_in_allocate(roleVal, diag, micSrc, outRoute);
    if (!dev) {
        return false;
    }
    // Explicit nullptr argument guarantees slot-21 IOService::init(OSDictionary*).
    if (!dev->init(nullptr)) {
        dev->release();
        return false;
    }
    if (!dev->attach(provider)) {
        dev->release();
        return false;
    }
    const bool ok = dev->start(provider);
    if (!ok) {
        dev->detach(provider);
    }
    dev->release();
    return ok;
}

}  // namespace

extern "C" void native_mtk_audio_input_late_probe(void) {
    uint32_t enabled = 1u;
    PE_parse_boot_argn("mtk-audio-in", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        native_mtk_audio_in_stage = 1u;
        native_mtk_audio_in_stats[0] = 1;
        return;
    }
    if (__atomic_exchange_n(&gAudioInLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    if (!probeMtkAudioInputHardwarePresent()) {
        native_mtk_audio_in_stage = 2u;
        native_mtk_audio_in_stats[0] = 2;
        IOLog("NativeMtkAudioInput: MT6789 SPM/PIO/PWRAP unavailable, skipping probe\n");
        return;
    }

    const OSReturn loadRc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOAudio2Family");
    if (loadRc != kOSReturnSuccess) {
        native_mtk_audio_in_meta_status = static_cast<int>(loadRc);
        IOLog("NativeMtkAudioInput: failed loading IOAudio2Family (0x%x)\n",
              static_cast<unsigned>(loadRc));
        return;
    }

    const OSSymbol *baseSym = OSSymbol::withCString("IOAudio2Device");
    const OSMetaClass *baseMeta = baseSym ? OSMetaClass::getMetaClassWithName(baseSym) : nullptr;
    OSSafeReleaseNULL(baseSym);
    if (!baseMeta || baseMeta->getClassSize() != kExpectedIOAudio2DeviceSize) {
        native_mtk_audio_in_meta_status = -2;
        IOLog("NativeMtkAudioInput: IOAudio2Device size mismatch (%u != %u)\n",
              baseMeta ? baseMeta->getClassSize() : 0u,
              static_cast<unsigned>(kExpectedIOAudio2DeviceSize));
        return;
    }

    native_mtk_audio_in_set_super_metaclass(baseMeta);
    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &_GLOBAL__sub_I_NativeMtkAudioInput_cpp);
    native_mtk_audio_in_meta_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("NativeMtkAudioInput: metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    IOService *provider = IOService::getPlatform();
    if (!provider) {
        provider = IOService::getResourceService();
    }
    if (!provider) {
        IOLog("NativeMtkAudioInput: provider unavailable\n");
        return;
    }

    uint32_t diag = 0u;
    uint32_t micSrc = MTK_AUDIN_MIC_MAIN_AIN0;
    uint32_t outRoute = MTK_AUDIN_OUT_EARPIECE;
    PE_parse_boot_argn("mtk-audio-in-diag", &diag, sizeof(diag));
    PE_parse_boot_argn("mtk-audio-in-mic", &micSrc, sizeof(micSrc));
    PE_parse_boot_argn("mtk-audio-in-out", &outRoute, sizeof(outRoute));

    native_mtk_audio_in_stage = 3u;
    native_mtk_audio_in_stats[0] = 3;

    // 1. Primary Microphone (UL1 / VUL12) capture endpoint
    (void)launchEndpoint(provider, 0u, diag != 0u, micSrc, outRoute);

    // 2. Optional Earpiece (1) or Headphone (2) downlink endpoint (DL2 -> ADDA)
    if (outRoute == MTK_AUDIN_OUT_EARPIECE || outRoute == MTK_AUDIN_OUT_HEADPHONE) {
        (void)launchEndpoint(provider, outRoute, diag != 0u, micSrc, outRoute);
    }
}
