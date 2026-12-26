// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789 + MT6358/MT6366) NativeMtkAudioInput driver
// for UniXNU (iPadOS 17.7.11 / 21H461 arm64 com.apple.iokit.IOAudio2Family).
//
// Standalone companion to NativeMtkAudio (DL1 -> I2S3 -> AW88394 Speaker):
//   - Endpoint 0 (Microphone / "HPMic"):
//       MT6358/MT6366 ADC (AIN0 Main Mic / AIN2 Sub Mic, ACC, MICBIAS0 1.9V,
//       PGA +24 dB) -> MTKAIF Protocol 1 -> AFE ADDA UL (48 kHz + 35 Hz HPF)
//       -> AFE_CONN21/22 -> VUL12 (UL1, AFE_AGENT_ON bit 31) -> CoreAudio input ring.
//   - Endpoint 1 (optional Earpiece "Receiver" or "Headphone"):
//       CoreAudio output ring -> DL2 (AFE_AGENT_ON bit 5) -> AFE_CONN3/4
//       -> AFE ADDA DL (48 kHz, 2nd-order SDM) -> MTKAIF Protocol 1
//       -> MT6358/MT6366 DAC -> Receiver or Headphone L/R.
//
// Overrides IOAudio2Device::init(OSDictionary * = nullptr) at vtable slot 21.
// Zero __DATA,__mod_init_func, zero FP/NEON, zero duplicate symbols when
// jointly linked alongside libNativeMtkAudio.a + libNativeMtkPwrap.a.

#include "MtkAudioInputHw.h"
#include "OriginalIOAudio2ABI.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
// Weak-friendly super-method thunks in audio2-in-bindings.o (21H461 arm64).
void native_mtk_audio_in_super_free(IOAudio2Device *self);
bool native_mtk_audio_in_super_init(IOAudio2Device *self, OSDictionary *dict);
bool native_mtk_audio_in_super_start(IOAudio2Device *self, IOService *provider);
void native_mtk_audio_in_super_stop(IOAudio2Device *self, IOService *provider);
IOReturn native_mtk_audio_in_super_startIOEngine(IOAudio2Device *self);
IOReturn native_mtk_audio_in_super_stopIOEngine(IOAudio2Device *self);
IOAudio2EngineStatus *native_mtk_audio_in_super_getIOEngineStatus(const IOAudio2Device *self);

// Shared PMIC wrapper ABI (weak fallbacks in MtkAudioInputPwrapStubs.c).
extern bool mtk_pwrap_available(void);
extern bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val);
extern bool mtk_pwrap_write16(uint16_t reg, uint16_t val);

// ARM64 DMA cache maintenance (XNU osfmk/arm64).
void flush_dcache64(addr64_t addr, unsigned length, int phys);

// Diagnostics / live QMP telemetry:
//   [0]=stage, [1]=hw_init_rc, [2]=ul_starts, [3]=ul_stops,
//   [4]=dl_starts, [5]=dl_stops, [6]=mic_source, [7]=dl_route,
//   [8]=dl_vol, [9]=ul_ticks, [10]=ul_frames_lo, [11]=dl_ticks,
//   [12]=dl_frames_lo, [13]=pmic_io_errs, [14]=ul_wraps, [15]=dl_wraps
volatile uint32_t native_mtk_audio_in_stage = 0u;
volatile int32_t  native_mtk_audio_in_stats[16] = {};
}

namespace {

constexpr uint32_t kStreamID = 1u;
constexpr uint32_t kVolumeControlID = 1u;
constexpr uint32_t kDataSourceControlID = 2u;
constexpr uint32_t kClockDomain = 1u;
constexpr uint32_t kPumpPeriodMs = 5u;

constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
           static_cast<uint32_t>(static_cast<uint8_t>(d));
}

constexpr uint32_t kTransportBuiltIn = fourcc('b', 'l', 't', 'n');
constexpr uint32_t kFormatLPCM = fourcc('l', 'p', 'c', 'm');
constexpr uint32_t kFormatFlagsSignedIntPacked = 0x0cu;
constexpr uint32_t kTerminalMicrophone = fourcc('m', 'i', 'c', 'r');
constexpr uint32_t kTerminalReceiver = fourcc('r', 'c', 'v', 'r');
constexpr uint32_t kTerminalHeadphones = fourcc('h', 'd', 'p', 'h');
constexpr uint32_t kPortMicBottom = fourcc('p', 'm', 'b', 'i');
constexpr uint32_t kPortReceiver = fourcc('p', 'r', 'e', 'c');
constexpr uint32_t kPortHeadphones = fourcc('p', 'h', 'd', 'p');
constexpr uint32_t kClassLevel = fourcc('l', 'e', 'v', 'l');
constexpr uint32_t kClassVolume = fourcc('v', 'l', 'm', 'e');
constexpr uint32_t kClassSelector = fourcc('s', 'l', 'c', 't');
constexpr uint32_t kClassDataSource = fourcc('d', 's', 'r', 'c');
constexpr uint32_t kScopeOutput = fourcc('o', 'u', 't', 'p');
constexpr uint32_t kScopeInput = fourcc('i', 'n', 'p', 't');
constexpr uint32_t kScopeGlobal = fourcc('g', 'l', 'o', 'b');
constexpr uint32_t kSelectorIMic = fourcc('i', 'm', 'i', 'c');
constexpr uint32_t kSelectorSMic = fourcc('s', 'm', 'i', 'c');
constexpr uint32_t kPropPortType = fourcc('p', 't', 'y', 'p');
constexpr uint32_t kCustomDataRaw = fourcc('r', 'a', 'w', 'w');

enum class AudioEndpointRole : uint32_t {
    Microphone = 0u,
    Receiver   = 1u,
    Headphone  = 2u,
};

struct RegionSpec {
    uint64_t phys;
    uint64_t size;
};

static const RegionSpec kRegions[MTK_AUDIN_REG_COUNT] = {
    { MTK_AUDIN_TOPCKGEN_PHYS, MTK_AUDIN_TOPCKGEN_SIZE },
    { MTK_AUDIN_INFRA_AO_PHYS, MTK_AUDIN_INFRA_AO_SIZE },
    { MTK_AUDIN_PIO_PHYS,      MTK_AUDIN_PIO_SIZE      },
    { MTK_AUDIN_SPM_PHYS,      MTK_AUDIN_SPM_SIZE      },
    { MTK_AUDIN_AFE_PHYS,      MTK_AUDIN_AFE_SIZE      },
};

// Shared controller singleton so UL1 capture & DL2 earpiece/headphone playback
// share MMIO mappings, SPM/AFE state, and MT6358 PMIC refcounts cleanly.
struct SharedAudioInputHw {
    IOLock *lock;
    IOMemoryDescriptor *descs[MTK_AUDIN_REG_COUNT];
    IOMemoryMap *maps[MTK_AUDIN_REG_COUNT];
    volatile uint8_t *bases[MTK_AUDIN_REG_COUNT];
    uint32_t tb_numer;
    uint32_t tb_denom;
    MtkAudInHw hw;
    uint32_t refcount;
    bool ready;
};

SharedAudioInputHw gShared = {};

uint32_t kernRead32(void *vctx, unsigned region, uint32_t off) {
    auto *ctx = static_cast<SharedAudioInputHw *>(vctx);
    if (!ctx || region >= MTK_AUDIN_REG_COUNT || !ctx->bases[region] ||
        off + 4u > kRegions[region].size) {
        return UINT32_C(0xFFFFFFFF);
    }
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(ctx->bases[region] + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

void kernWrite32(void *vctx, unsigned region, uint32_t off, uint32_t val) {
    auto *ctx = static_cast<SharedAudioInputHw *>(vctx);
    if (!ctx || region >= MTK_AUDIN_REG_COUNT || !ctx->bases[region] ||
        off + 4u > kRegions[region].size) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(ctx->bases[region] + off) = val;
}

bool kernPmicAvail(void *) { return mtk_pwrap_available(); }
bool kernPmicRead16(void *, uint16_t reg, uint16_t *out) { return mtk_pwrap_read16(reg, out); }
bool kernPmicWrite16(void *, uint16_t reg, uint16_t val) { return mtk_pwrap_write16(reg, val); }

void kernDelayUs(void *, uint32_t us) {
    if (us >= 2000u) {
        IOSleep((us + 999u) / 1000u);
    } else if (us > 0u) {
        IODelay(us);
    }
}

uint64_t kernNowUs(void *vctx) {
    auto *ctx = static_cast<SharedAudioInputHw *>(vctx);
    const uint64_t ticks = mach_absolute_time();
    const uint64_t numer = (ctx && ctx->tb_numer) ? ctx->tb_numer : UINT64_C(125);
    const uint64_t denom = (ctx && ctx->tb_denom) ? ctx->tb_denom : UINT64_C(3);
    return mtk_audin_muldiv64_floor(ticks, numer, denom * UINT64_C(1000));
}

void unmapSharedMmioLocked() {
    for (unsigned i = 0u; i < MTK_AUDIN_REG_COUNT; ++i) {
        gShared.bases[i] = nullptr;
        OSSafeReleaseNULL(gShared.maps[i]);
        OSSafeReleaseNULL(gShared.descs[i]);
    }
}

bool acquireSharedHw(uint32_t defaultMic, uint32_t defaultOut) {
    if (!gShared.lock) {
        gShared.lock = IOLockAlloc();
        if (!gShared.lock) {
            return false;
        }
    }
    IOLockLock(gShared.lock);
    if (gShared.ready) {
        gShared.refcount++;
        IOLockUnlock(gShared.lock);
        return true;
    }

    mach_timebase_info_data_t tb = {};
    clock_timebase_info(&tb);
    gShared.tb_numer = tb.numer ? tb.numer : 125u;
    gShared.tb_denom = tb.denom ? tb.denom : 3u;

    for (unsigned i = 0u; i < MTK_AUDIN_REG_COUNT; ++i) {
        gShared.descs[i] = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(kRegions[i].phys),
            static_cast<IOByteCount>(kRegions[i].size),
            kIODirectionInOut);
        if (!gShared.descs[i]) {
            unmapSharedMmioLocked();
            IOLockUnlock(gShared.lock);
            return false;
        }
        gShared.maps[i] = gShared.descs[i]->map(kIOMapInhibitCache);
        if (!gShared.maps[i]) {
            unmapSharedMmioLocked();
            IOLockUnlock(gShared.lock);
            return false;
        }
        gShared.bases[i] = reinterpret_cast<volatile uint8_t *>(
            gShared.maps[i]->getVirtualAddress());
        if (!gShared.bases[i]) {
            unmapSharedMmioLocked();
            IOLockUnlock(gShared.lock);
            return false;
        }
    }

    memset(&gShared.hw, 0, sizeof(gShared.hw));
    gShared.hw.ops.ctx = &gShared;
    gShared.hw.ops.read32 = &kernRead32;
    gShared.hw.ops.write32 = &kernWrite32;
    gShared.hw.ops.pmic_avail = &kernPmicAvail;
    gShared.hw.ops.pmic_read16 = &kernPmicRead16;
    gShared.hw.ops.pmic_write16 = &kernPmicWrite16;
    gShared.hw.ops.delay_us = &kernDelayUs;
    gShared.hw.ops.now_us = &kernNowUs;

    const int rc = mtk_audin_hw_init(&gShared.hw, defaultMic, defaultOut);
    native_mtk_audio_in_stats[1] = rc;
    native_mtk_audio_in_stats[6] = static_cast<int32_t>(gShared.hw.mic_source);
    native_mtk_audio_in_stats[7] = static_cast<int32_t>(gShared.hw.dl_route);
    native_mtk_audio_in_stats[8] = static_cast<int32_t>(gShared.hw.dl_volume_0_100);
    native_mtk_audio_in_stats[13] = static_cast<int32_t>(gShared.hw.pmic_io_errors);
    if (rc != MTK_AUDIN_OK) {
        unmapSharedMmioLocked();
        IOLockUnlock(gShared.lock);
        return false;
    }

    gShared.ready = true;
    gShared.refcount = 1u;
    IOLockUnlock(gShared.lock);
    return true;
}

void releaseSharedHw() {
    if (!gShared.lock) {
        return;
    }
    IOLockLock(gShared.lock);
    if (gShared.refcount > 0u) {
        gShared.refcount--;
    }
    if (gShared.refcount == 0u && gShared.ready) {
        mtk_audin_stop_capture(&gShared.hw);
        mtk_audin_stop_playback(&gShared.hw);
        unmapSharedMmioLocked();
        gShared.ready = false;
    }
    IOLockUnlock(gShared.lock);
}

bool setU32(OSDictionary *dict, const char *key, uint32_t val) {
    OSNumber *n = OSNumber::withNumber(val, 32);
    if (!n) return false;
    const bool ok = dict->setObject(key, n);
    n->release();
    return ok;
}

bool setU64(OSDictionary *dict, const char *key, uint64_t val) {
    OSNumber *n = OSNumber::withNumber(val, 64);
    if (!n) return false;
    const bool ok = dict->setObject(key, n);
    n->release();
    return ok;
}

bool setStr(OSDictionary *dict, const char *key, const char *val) {
    OSString *s = OSString::withCString(val);
    if (!s) return false;
    const bool ok = dict->setObject(key, s);
    s->release();
    return ok;
}

OSDictionary *makeFormatDict(bool ranged) {
    OSDictionary *fmt = OSDictionary::withCapacity(10);
    if (!fmt) return nullptr;
    const uint64_t rateQ32 = static_cast<uint64_t>(MTK_AUDIN_SAMPLE_RATE) << 32;
    const uint32_t bpf = MTK_AUDIN_CHANNELS * sizeof(int16_t);
    bool ok = true;
    if (ranged) {
        ok &= setU64(fmt, "min sample rate", rateQ32);
        ok &= setU64(fmt, "max sample rate", rateQ32);
    } else {
        ok &= setU64(fmt, "sample rate", rateQ32);
    }
    ok &= setU32(fmt, "format ID", kFormatLPCM);
    ok &= setU32(fmt, "format flags", kFormatFlagsSignedIntPacked);
    ok &= setU32(fmt, "bytes per packet", bpf);
    ok &= setU32(fmt, "frames per packet", 1u);
    ok &= setU32(fmt, "bytes per frame", bpf);
    ok &= setU32(fmt, "channels per frame", MTK_AUDIN_CHANNELS);
    ok &= setU32(fmt, "bits per channel", 16u);
    if (!ok) {
        fmt->release();
        return nullptr;
    }
    return fmt;
}

OSArray *makeStreamsArray(uint32_t terminalType) {
    OSDictionary *stream = OSDictionary::withCapacity(6);
    OSDictionary *curFmt = makeFormatDict(false);
    OSDictionary *availFmt = makeFormatDict(true);
    OSArray *availList = OSArray::withCapacity(1);
    OSArray *streams = OSArray::withCapacity(1);
    if (!stream || !curFmt || !availFmt || !availList || !streams) {
        OSSafeReleaseNULL(stream);
        OSSafeReleaseNULL(curFmt);
        OSSafeReleaseNULL(availFmt);
        OSSafeReleaseNULL(availList);
        OSSafeReleaseNULL(streams);
        return nullptr;
    }
    bool ok = availList->setObject(availFmt);
    ok &= setU32(stream, "stream ID", kStreamID);
    ok &= setU32(stream, "starting channel", 1u);
    ok &= setU32(stream, "terminal type", terminalType);
    ok &= setU32(stream, "buffer mapping options", 1u); // kIOMapAnywhere
    ok &= stream->setObject("current format", curFmt);
    ok &= stream->setObject("available formats", availList);
    ok &= streams->setObject(stream);
    curFmt->release();
    availFmt->release();
    availList->release();
    stream->release();
    if (!ok) {
        streams->release();
        return nullptr;
    }
    return streams;
}

OSArray *makeMicControlsArray(uint32_t currentSelector) {
    OSDictionary *ctrl = OSDictionary::withCapacity(9);
    OSDictionary *s1 = OSDictionary::withCapacity(2);
    OSDictionary *s2 = OSDictionary::withCapacity(2);
    OSArray *selectors = OSArray::withCapacity(2);
    OSArray *controls = OSArray::withCapacity(1);
    if (!ctrl || !s1 || !s2 || !selectors || !controls) {
        OSSafeReleaseNULL(ctrl);
        OSSafeReleaseNULL(s1);
        OSSafeReleaseNULL(s2);
        OSSafeReleaseNULL(selectors);
        OSSafeReleaseNULL(controls);
        return nullptr;
    }
    bool ok = setU32(s1, "value", kSelectorIMic) && setStr(s1, "name", "Bottom");
    ok &= setU32(s2, "value", kSelectorSMic) && setStr(s2, "name", "Front");
    ok &= selectors->setObject(s1) && selectors->setObject(s2);

    ok &= setU32(ctrl, "control ID", kDataSourceControlID);
    ok &= setU32(ctrl, "base class", kClassSelector);
    ok &= setU32(ctrl, "class", kClassDataSource);
    ok &= setU32(ctrl, "scope", kScopeInput);
    ok &= setU32(ctrl, "element", 0u);
    ok &= ctrl->setObject("read only", kOSBooleanFalse);
    ok &= setU32(ctrl, "value", currentSelector);
    ok &= ctrl->setObject("selectors", selectors);
    ok &= controls->setObject(ctrl);

    s1->release();
    s2->release();
    selectors->release();
    ctrl->release();
    if (!ok) {
        controls->release();
        return nullptr;
    }
    return controls;
}

OSArray *makeVolumeControlsArray(uint32_t currentValue) {
    OSDictionary *ctrl = OSDictionary::withCapacity(10);
    OSDictionary *seg = OSDictionary::withCapacity(4);
    OSArray *rangeMap = OSArray::withCapacity(1);
    OSArray *controls = OSArray::withCapacity(1);
    if (!ctrl || !seg || !rangeMap || !controls) {
        OSSafeReleaseNULL(ctrl);
        OSSafeReleaseNULL(seg);
        OSSafeReleaseNULL(rangeMap);
        OSSafeReleaseNULL(controls);
        return nullptr;
    }
    const uint64_t startDbQ32 = static_cast<uint64_t>(INT64_C(-36)) << 32;
    const uint64_t dbPerStepQ32 = (static_cast<uint64_t>(36) << 32) / UINT64_C(100);
    bool ok = setU32(seg, "start int value", 0u);
    ok &= setU64(seg, "start db value", startDbQ32);
    ok &= setU32(seg, "integer steps", 100u);
    ok &= setU64(seg, "db per step", dbPerStepQ32);
    ok &= rangeMap->setObject(seg);

    ok &= setU32(ctrl, "control ID", kVolumeControlID);
    ok &= setU32(ctrl, "base class", kClassLevel);
    ok &= setU32(ctrl, "class", kClassVolume);
    ok &= setU32(ctrl, "scope", kScopeOutput);
    ok &= setU32(ctrl, "element", 0u);
    ok &= ctrl->setObject("read only", kOSBooleanFalse);
    ok &= setU32(ctrl, "value", currentValue);
    ok &= ctrl->setObject("range map", rangeMap);
    ok &= setU32(ctrl, "transfer function", 0u);
    ok &= controls->setObject(ctrl);

    seg->release();
    rangeMap->release();
    ctrl->release();
    if (!ok) {
        controls->release();
        return nullptr;
    }
    return controls;
}

}  // namespace

class NativeMtkAudioInputDevice : public IOAudio2Device {
    OSDeclareDefaultStructors(NativeMtkAudioInputDevice)

    AudioEndpointRole role = AudioEndpointRole::Microphone;
    bool hwAcquired = false;
    bool diagEnabled = false;
    uint32_t defaultMic = MTK_AUDIN_MIC_MAIN_AIN0;
    uint32_t defaultOut = MTK_AUDIN_OUT_EARPIECE;

    IOBufferMemoryDescriptor *caRingMem = nullptr;
    IOBufferMemoryDescriptor *dmaRingMem = nullptr;
    int16_t *caRingBuf = nullptr;
    int32_t *dmaRingBuf = nullptr;
    uint64_t dmaRingPhys = 0u;

    IOSimpleLock *statusLock = nullptr;
    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *pumpTimer = nullptr;
    bool pumpTimerAdded = false;

    MtkAudInTimebase timebase = {};
    MtkAudInRingState ringState = {};
    uint64_t seed = 0u;
    volatile uint32_t running = 0u;
    volatile uint32_t selectorValue = kSelectorIMic;
    volatile uint32_t volumeValue = 80u;

    bool isInputEndpoint() const {
        return role == AudioEndpointRole::Microphone;
    }

    bool allocateRings() {
        const IOOptionBits caOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                    static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
        caRingMem = IOBufferMemoryDescriptor::inTaskWithOptions(
            kernel_task, caOpts, MTK_AUDIN_COREAUDIO_BYTES, PAGE_SIZE);
        if (!caRingMem) {
            return false;
        }
        caRingBuf = static_cast<int16_t *>(caRingMem->getBytesNoCopy());
        if (!caRingBuf) {
            return false;
        }
        memset(caRingBuf, 0, MTK_AUDIN_COREAUDIO_BYTES);

        const IOOptionBits dmaOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                     static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
        dmaRingMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, dmaOpts, MTK_AUDIN_DMA_BYTES,
            static_cast<mach_vm_address_t>(MTK_AUDIN_DMA_PHYS_MASK & ~UINT64_C(0xFFF)));
        if (!dmaRingMem) {
            return false;
        }
        dmaRingBuf = static_cast<int32_t *>(dmaRingMem->getBytesNoCopy());
        IOByteCount segLen = 0u;
        const IOPhysicalAddress segPhys = dmaRingMem->getPhysicalSegment(0u, &segLen);
        if (!dmaRingBuf || segPhys == 0u || segLen < MTK_AUDIN_DMA_BYTES ||
            (static_cast<uint64_t>(segPhys) + MTK_AUDIN_DMA_BYTES - 1u) > MTK_AUDIN_DMA_PHYS_MASK) {
            return false;
        }
        dmaRingPhys = static_cast<uint64_t>(segPhys);
        memset(dmaRingBuf, 0, MTK_AUDIN_DMA_BYTES);
        flush_dcache64(static_cast<addr64_t>(dmaRingPhys), MTK_AUDIN_DMA_BYTES, 1);
        return true;
    }

    void writeEngineStatusLocked(uint64_t sampleTime, uint64_t hostTime,
                                 uint64_t newSeed, bool clearClientPos) {
        IOAudio2EngineStatus *st = native_mtk_audio_in_super_getIOEngineStatus(this);
        if (!st) return;
        st->mSampleTime = sampleTime;
        st->mHostTime = hostTime;
        st->mSeed = newSeed;
        if (clearClientPos) {
            st->mClientInputPos = 0u;
            st->mClientOutputPos = 0u;
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
    }

    void writeEngineStatus(uint64_t sampleTime, uint64_t hostTime,
                           uint64_t newSeed, bool clearClientPos) {
        if (statusLock) {
            const IOInterruptState istate = IOSimpleLockLockDisableInterrupt(statusLock);
            writeEngineStatusLocked(sampleTime, hostTime, newSeed, clearClientPos);
            IOSimpleLockUnlockEnableInterrupt(statusLock, istate);
            return;
        }
        const boolean_t prev = ml_set_interrupts_enabled(FALSE);
        writeEngineStatusLocked(sampleTime, hostTime, newSeed, clearClientPos);
        ml_set_interrupts_enabled(prev);
    }

    void publishProperties() {
        const bool isIn = isInputEndpoint();
        const char *uid = isIn ? "HPMic"
            : (role == AudioEndpointRole::Headphone ? "Headphone" : "Receiver");
        const char *name = isIn ? "Microphone"
            : (role == AudioEndpointRole::Headphone ? "Headphone" : "Receiver");
        const uint32_t terminal = isIn ? kTerminalMicrophone
            : (role == AudioEndpointRole::Headphone ? kTerminalHeadphones : kTerminalReceiver);
        const uint32_t portType = isIn ? kPortMicBottom
            : (role == AudioEndpointRole::Headphone ? kPortHeadphones : kPortReceiver);

        setProperty("device UID", uid);
        setProperty("device name", name);
        setProperty("device manufacturer", "Coolpad");
        setProperty("model UID", uid);
        setProperty("transport type", kTransportBuiltIn, 32);
        setProperty("clock domain", kClockDomain, 32);
        setProperty("sample rate", static_cast<uint64_t>(MTK_AUDIN_SAMPLE_RATE) << 32, 64);
        setProperty("io buffer frame size", MTK_AUDIN_RING_FRAMES, 32);
        setProperty("allows auto route", kOSBooleanTrue);
        if (isIn) {
            setProperty("input latency", MTK_AUDIN_IN_LATENCY_FRAMES, 32);
            setProperty("input safety offset", MTK_AUDIN_IN_SAFETY_FRAMES, 32);
        } else {
            setProperty("output latency", MTK_AUDIN_OUT_LATENCY_FRAMES, 32);
            setProperty("output safety offset", MTK_AUDIN_OUT_SAFETY_FRAMES, 32);
        }

        if (OSData *ptypData = OSData::withBytes(&portType, sizeof(portType))) {
            setProperty("ptyp", ptypData);
            ptypData->release();
        }
        if (OSArray *customList = OSArray::withCapacity(1)) {
            if (OSDictionary *entry = OSDictionary::withCapacity(7)) {
                bool ok = setU32(entry, "property selector", kPropPortType);
                ok &= setStr(entry, "registry key", "ptyp");
                ok &= setU32(entry, "property scope", kScopeGlobal);
                ok &= entry->setObject("property is invariant", kOSBooleanTrue);
                ok &= entry->setObject("property is settable", kOSBooleanFalse);
                ok &= setU32(entry, "property data type", kCustomDataRaw);
                ok &= setU32(entry, "property qualifier data type", 0u);
                if (ok) customList->setObject(entry);
                entry->release();
            }
            setProperty("custom property info", customList);
            customList->release();
        }

        if (OSArray *streams = makeStreamsArray(terminal)) {
            setProperty(isIn ? "input streams" : "output streams", streams);
            streams->release();
        }
        if (OSArray *controls = isIn
                ? makeMicControlsArray(__atomic_load_n(&selectorValue, __ATOMIC_RELAXED))
                : makeVolumeControlsArray(__atomic_load_n(&volumeValue, __ATOMIC_RELAXED))) {
            setProperty("controls", controls);
            controls->release();
        }
    }

    static void onPumpTimerStatic(OSObject *owner, IOTimerEventSource *sender) {
        auto *self = OSDynamicCast(NativeMtkAudioInputDevice, owner);
        if (self) {
            self->onPumpTimer(sender);
        }
    }

    static IOReturn startEngineAction(OSObject *owner, void *, void *, void *, void *) {
        auto *self = OSDynamicCast(NativeMtkAudioInputDevice, owner);
        return self ? self->startEngineGated() : kIOReturnBadArgument;
    }

    static IOReturn stopEngineAction(OSObject *owner, void *, void *, void *, void *) {
        auto *self = OSDynamicCast(NativeMtkAudioInputDevice, owner);
        if (self) {
            self->stopEngineGated();
        }
        return kIOReturnSuccess;
    }

    IOReturn startEngineGated() {
        if (__atomic_load_n(&running, __ATOMIC_ACQUIRE) != 0u) {
            return kIOReturnSuccess;
        }
        if (caRingBuf) {
            memset(caRingBuf, 0, MTK_AUDIN_COREAUDIO_BYTES);
        }
        if (dmaRingBuf) {
            memset(dmaRingBuf, 0, MTK_AUDIN_DMA_BYTES);
            flush_dcache64(static_cast<addr64_t>(dmaRingPhys), MTK_AUDIN_DMA_BYTES, 1);
        }

        const bool isIn = isInputEndpoint();
        int rc = MTK_AUDIN_ERR_INVAL;
        bool haveCursor = false;
        uint32_t initSlot = 0u;

        IOLockLock(gShared.lock);
        if (isIn) {
            const uint32_t micSel = (__atomic_load_n(&selectorValue, __ATOMIC_ACQUIRE) == kSelectorSMic)
                ? static_cast<uint32_t>(MTK_AUDIN_MIC_SUB_AIN2)
                : static_cast<uint32_t>(MTK_AUDIN_MIC_MAIN_AIN0);
            gShared.hw.mic_source = micSel;
            rc = mtk_audin_start_capture(&gShared.hw, dmaRingPhys, MTK_AUDIN_DMA_BYTES);
            if (rc == MTK_AUDIN_OK) {
                haveCursor = mtk_audin_read_cursor_frame(&gShared.hw, true, &initSlot);
            }
        } else {
            const uint32_t route = (role == AudioEndpointRole::Headphone)
                ? static_cast<uint32_t>(MTK_AUDIN_OUT_HEADPHONE)
                : static_cast<uint32_t>(MTK_AUDIN_OUT_EARPIECE);
            gShared.hw.dl_volume_0_100 = __atomic_load_n(&volumeValue, __ATOMIC_ACQUIRE);
            gShared.hw.dl_pga_reg = mtk_audin_volume_to_dl_pga(gShared.hw.dl_volume_0_100);
            rc = mtk_audin_start_playback(&gShared.hw, route, dmaRingPhys, MTK_AUDIN_DMA_BYTES);
            if (rc == MTK_AUDIN_OK) {
                haveCursor = mtk_audin_read_cursor_frame(&gShared.hw, false, &initSlot);
            }
        }
        native_mtk_audio_in_stats[13] = static_cast<int32_t>(gShared.hw.pmic_io_errors);
        IOLockUnlock(gShared.lock);

        if (rc != MTK_AUDIN_OK) {
            IOLog("NativeMtkAudioInput: startIOEngine (%s) failed rc=%d\n",
                  isIn ? "UL1" : "DL2", rc);
            return kIOReturnError;
        }

        const uint64_t now = mach_absolute_time();
        mtk_audin_ring_reset(&ringState, now, haveCursor, initSlot);
        if (statusLock) {
            const IOInterruptState istate = IOSimpleLockLockDisableInterrupt(statusLock);
            ++seed;
            writeEngineStatusLocked(0u, now, seed, true);
            __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
            IOSimpleLockUnlockEnableInterrupt(statusLock, istate);
        } else {
            ++seed;
            writeEngineStatus(0u, now, seed, true);
            __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
        }

        if (pumpTimer) {
            pumpTimer->setTimeoutMS(kPumpPeriodMs);
        }
        if (isIn) {
            __atomic_add_fetch(&native_mtk_audio_in_stats[2], 1, __ATOMIC_RELAXED);
        } else {
            __atomic_add_fetch(&native_mtk_audio_in_stats[4], 1, __ATOMIC_RELAXED);
        }
        return kIOReturnSuccess;
    }

    void stopEngineGated() {
        const uint32_t wasRunning = __atomic_exchange_n(&running, 0u, __ATOMIC_ACQ_REL);
        if (pumpTimer) {
            pumpTimer->cancelTimeout();
        }
        if (wasRunning != 0u && gShared.lock) {
            const bool isIn = isInputEndpoint();
            IOLockLock(gShared.lock);
            if (isIn) {
                mtk_audin_stop_capture(&gShared.hw);
            } else {
                mtk_audin_stop_playback(&gShared.hw);
            }
            IOLockUnlock(gShared.lock);
            __atomic_add_fetch(&native_mtk_audio_in_stats[isIn ? 3 : 5], 1, __ATOMIC_RELAXED);
        }
    }

    void onPumpTimer(IOTimerEventSource *sender) {
        if (__atomic_load_n(&running, __ATOMIC_ACQUIRE) == 0u || !gShared.lock) {
            return;
        }
        const bool isIn = isInputEndpoint();
        const uint64_t now = mach_absolute_time();

        uint32_t hwSlot = 0u;
        bool haveCursor = false;
        IOLockLock(gShared.lock);
        haveCursor = mtk_audin_read_cursor_frame(&gShared.hw, isIn, &hwSlot);
        IOLockUnlock(gShared.lock);

        if (haveCursor) {
            (void)mtk_audin_advance_cursor(&ringState, hwSlot, MTK_AUDIN_RING_FRAMES);
        }

        uint32_t moved = 0u;
        if (isIn) {
            // Invalidate cache lines BEFORE CPU reads captured DMA audio frames.
            MtkAudInDirtyRanges inv = {};
            if (mtk_audin_capture_prepare(&ringState, MTK_AUDIN_RING_FRAMES, &inv) > 0u) {
                for (uint32_t i = 0u; i < inv.count; ++i) {
                    flush_dcache64(static_cast<addr64_t>(dmaRingPhys + inv.off[i]), inv.len[i], 1);
                }
                moved = mtk_audin_capture_step(&ringState, dmaRingBuf, caRingBuf,
                                               MTK_AUDIN_RING_FRAMES, nullptr);
            }
            __atomic_add_fetch(&native_mtk_audio_in_stats[9], 1, __ATOMIC_RELAXED);
            if (moved > 0u) {
                __atomic_add_fetch(&native_mtk_audio_in_stats[10],
                                   static_cast<int32_t>(moved), __ATOMIC_RELAXED);
            }
        } else {
            MtkAudInDirtyRanges dirty = {};
            const uint32_t vol = __atomic_load_n(&volumeValue, __ATOMIC_ACQUIRE);
            moved = mtk_audin_playback_step(&ringState, caRingBuf, dmaRingBuf,
                                            MTK_AUDIN_RING_FRAMES, MTK_AUDIN_FEED_AHEAD_FRAMES,
                                            vol, &dirty);
            for (uint32_t i = 0u; i < dirty.count; ++i) {
                flush_dcache64(static_cast<addr64_t>(dmaRingPhys + dirty.off[i]), dirty.len[i], 1);
            }
            __atomic_add_fetch(&native_mtk_audio_in_stats[11], 1, __ATOMIC_RELAXED);
            if (moved > 0u) {
                __atomic_add_fetch(&native_mtk_audio_in_stats[12],
                                   static_cast<int32_t>(moved), __ATOMIC_RELAXED);
            }
        }

        if (statusLock) {
            const IOInterruptState istate = IOSimpleLockLockDisableInterrupt(statusLock);
            if (__atomic_load_n(&running, __ATOMIC_ACQUIRE) != 0u) {
                uint64_t sampleTime = 0u;
                uint64_t hostTime = 0u;
                if (mtk_audin_zts_update(&ringState, &timebase, now, MTK_AUDIN_RING_FRAMES,
                                         &sampleTime, &hostTime)) {
                    writeEngineStatusLocked(sampleTime, hostTime, seed, false);
                    native_mtk_audio_in_stats[isIn ? 14 : 15] =
                        static_cast<int32_t>(ringState.wrap_count);
                }
            }
            IOSimpleLockUnlockEnableInterrupt(statusLock, istate);
        }

        if (sender && __atomic_load_n(&running, __ATOMIC_ACQUIRE) != 0u) {
            sender->setTimeoutMS(kPumpPeriodMs);
        }
    }

public:
    void configureEndpoint(uint32_t roleVal, bool diag, uint32_t micSrc, uint32_t outRoute) {
        role = (roleVal == 2u) ? AudioEndpointRole::Headphone
             : (roleVal == 1u) ? AudioEndpointRole::Receiver
             : AudioEndpointRole::Microphone;
        diagEnabled = diag;
        defaultMic = (micSrc == MTK_AUDIN_MIC_SUB_AIN2)
            ? static_cast<uint32_t>(MTK_AUDIN_MIC_SUB_AIN2)
            : static_cast<uint32_t>(MTK_AUDIN_MIC_MAIN_AIN0);
        defaultOut = outRoute;
        selectorValue = (defaultMic == MTK_AUDIN_MIC_SUB_AIN2) ? kSelectorSMic : kSelectorIMic;
    }

    // Explicit vtable slot-21 override (calls IOAudio2Device::init(OSDictionary*)).
    bool init(OSDictionary *dict = nullptr) override {
        return native_mtk_audio_in_super_init(this, dict);
    }

    bool start(IOService *provider) override {
        mach_timebase_info_data_t tb = {};
        clock_timebase_info(&tb);
        if (!mtk_audin_timebase_init(MTK_AUDIN_SAMPLE_RATE,
                                     tb.numer ? tb.numer : 125u,
                                     tb.denom ? tb.denom : 3u, &timebase)) {
            return false;
        }
        statusLock = IOSimpleLockAlloc();
        if (!statusLock) {
            return false;
        }
        if (!acquireSharedHw(defaultMic, defaultOut)) {
            IOLog("NativeMtkAudioInput: shared AFE/MT6358 init failed\n");
            return false;
        }
        hwAcquired = true;

        if (!allocateRings()) {
            IOLog("NativeMtkAudioInput: ring allocation failed\n");
            return false;
        }

        workLoop = IOWorkLoop::workLoop();
        if (!workLoop) {
            return false;
        }
        pumpTimer = IOTimerEventSource::timerEventSource(
            this, &NativeMtkAudioInputDevice::onPumpTimerStatic);
        if (!pumpTimer || workLoop->addEventSource(pumpTimer) != kIOReturnSuccess) {
            return false;
        }
        pumpTimerAdded = true;

        publishProperties();
        if (!native_mtk_audio_in_super_start(this, provider)) {
            IOLog("NativeMtkAudioInput: IOAudio2Device::start failed\n");
            return false;
        }
        writeEngineStatus(0u, mach_absolute_time(), 1u, true);
        native_mtk_audio_in_stage = 4u;
        native_mtk_audio_in_stats[0] = 4;
        IOLog("NativeMtkAudioInput: %s ready (48 kHz S32_LE dma=0x%llx)\n",
              isInputEndpoint() ? "Microphone (UL1/VUL12)"
                                : (role == AudioEndpointRole::Headphone ? "Headphone (DL2/ADDA)"
                                                                        : "Receiver (DL2/ADDA)"),
              static_cast<unsigned long long>(dmaRingPhys));
        return true;
    }

    void stop(IOService *provider) override {
        if (workLoop) {
            (void)workLoop->runAction(&NativeMtkAudioInputDevice::stopEngineAction, this);
        } else {
            stopEngineGated();
        }
        native_mtk_audio_in_super_stop(this, provider);
    }

    void free() override {
        if (workLoop) {
            (void)workLoop->runAction(&NativeMtkAudioInputDevice::stopEngineAction, this);
        } else {
            stopEngineGated();
        }
        if (pumpTimer) {
            pumpTimer->cancelTimeout();
            if (workLoop && pumpTimerAdded) {
                workLoop->removeEventSource(pumpTimer);
                pumpTimerAdded = false;
            }
            OSSafeReleaseNULL(pumpTimer);
        }
        OSSafeReleaseNULL(workLoop);
        caRingBuf = nullptr;
        dmaRingBuf = nullptr;
        OSSafeReleaseNULL(dmaRingMem);
        OSSafeReleaseNULL(caRingMem);
        if (hwAcquired) {
            releaseSharedHw();
            hwAcquired = false;
        }
        if (statusLock) {
            IOSimpleLockFree(statusLock);
            statusLock = nullptr;
        }
        native_mtk_audio_in_super_free(this);
    }

    IOReturn startIOEngine() override {
        if (!workLoop) {
            return kIOReturnNotReady;
        }
        const IOReturn rc = workLoop->runAction(&NativeMtkAudioInputDevice::startEngineAction, this);
        if (rc != kIOReturnSuccess) {
            return rc;
        }
        return native_mtk_audio_in_super_startIOEngine(this);
    }

    IOReturn stopIOEngine() override {
        if (workLoop) {
            (void)workLoop->runAction(&NativeMtkAudioInputDevice::stopEngineAction, this);
        } else {
            stopEngineGated();
        }
        return native_mtk_audio_in_super_stopIOEngine(this);
    }

    IOReturn getIOBufferForStream(uint32_t streamID, IOOptionBits *options,
                                  IOMemoryDescriptor **memory) override {
        if (streamID != kStreamID || !caRingMem || !memory) {
            return kIOReturnBadArgument;
        }
        if (options) {
            *options = 0u;
        }
        caRingMem->retain();
        *memory = caRingMem;
        return kIOReturnSuccess;
    }

    IOReturn setControlValue(uint32_t controlID, uint32_t newValue,
                             uint32_t *outValue) override {
        if (isInputEndpoint()) {
            if (controlID != kDataSourceControlID) {
                return kIOReturnBadArgument;
            }
            const uint32_t sel = (newValue == kSelectorSMic) ? kSelectorSMic : kSelectorIMic;
            __atomic_store_n(&selectorValue, sel, __ATOMIC_RELEASE);
            const uint32_t micSrc = (sel == kSelectorSMic)
                ? static_cast<uint32_t>(MTK_AUDIN_MIC_SUB_AIN2)
                : static_cast<uint32_t>(MTK_AUDIN_MIC_MAIN_AIN0);
            native_mtk_audio_in_stats[6] = static_cast<int32_t>(micSrc);
            if (gShared.lock) {
                IOLockLock(gShared.lock);
                (void)mtk_audin_pmic_set_mic_input(&gShared.hw, micSrc, MT6358_PGA_GAIN_DEFAULT);
                IOLockUnlock(gShared.lock);
            }
            if (outValue) *outValue = sel;
            if (OSArray *controls = makeMicControlsArray(sel)) {
                setProperty("controls", controls);
                controls->release();
            }
            return kIOReturnSuccess;
        }

        if (controlID != kVolumeControlID) {
            return kIOReturnBadArgument;
        }
        const uint32_t clamped = newValue > 100u ? 100u : newValue;
        __atomic_store_n(&volumeValue, clamped, __ATOMIC_RELEASE);
        native_mtk_audio_in_stats[8] = static_cast<int32_t>(clamped);
        if (gShared.lock) {
            IOLockLock(gShared.lock);
            (void)mtk_audin_pmic_apply_dl_volume(&gShared.hw, clamped);
            IOLockUnlock(gShared.lock);
        }
        if (outValue) *outValue = clamped;
        if (OSArray *controls = makeVolumeControlsArray(clamped)) {
            setProperty("controls", controls);
            controls->release();
        }
        return kIOReturnSuccess;
    }

    IOReturn setStreamActive(uint32_t streamID, uint32_t active) override {
        (void)active;
        return streamID == kStreamID ? kIOReturnSuccess : kIOReturnBadArgument;
    }

    IOReturn setClientDescription(uint64_t desc1, int64_t desc2) override {
        (void)desc1;
        (void)desc2;
        return kIOReturnSuccess;
    }

    IOReturn performConfigChange(IOAudio2Notification *notification) override {
        (void)notification;
        return kIOReturnSuccess;
    }
};

static const OSMetaClass *gOriginalIOAudio2DeviceClass = nullptr;

extern "C" void native_mtk_audio_in_set_super_metaclass(const OSMetaClass *mc) {
    gOriginalIOAudio2DeviceClass = mc;
}

extern "C" IOService *native_mtk_audio_in_allocate(uint32_t roleVal, bool diag,
                                                   uint32_t micSrc, uint32_t outRoute) {
    OSObject *obj = OSMetaClass::allocClassWithName("NativeMtkAudioInputDevice");
    auto *dev = OSDynamicCast(NativeMtkAudioInputDevice, obj);
    if (!dev) {
        OSSafeReleaseNULL(obj);
        return nullptr;
    }
    dev->configureEndpoint(roleVal, diag, micSrc, outRoute);
    return dev;
}

NativeMtkAudioInputDevice::MetaClass NativeMtkAudioInputDevice::gMetaClass;
const OSMetaClass *const NativeMtkAudioInputDevice::metaClass = &NativeMtkAudioInputDevice::gMetaClass;
NativeMtkAudioInputDevice::NativeMtkAudioInputDevice(const OSMetaClass *meta) : IOAudio2Device(meta) {}
NativeMtkAudioInputDevice::~NativeMtkAudioInputDevice() {}
const OSMetaClass *NativeMtkAudioInputDevice::getMetaClass() const { return &gMetaClass; }
NativeMtkAudioInputDevice::MetaClass::MetaClass()
    : OSMetaClass("NativeMtkAudioInputDevice", gOriginalIOAudio2DeviceClass,
                  sizeof(NativeMtkAudioInputDevice)) {}
OSDefineDefaultStructors(NativeMtkAudioInputDevice, IOAudio2Device)
