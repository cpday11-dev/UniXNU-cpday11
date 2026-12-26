// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MediaTek MT6789) NativeMtkAudio driver for UniXNU
// (iPadOS 17.7.11 / 21H461 arm64 com.apple.iokit.IOAudio2Family).
//
// Subclasses stock prelinked IOAudio2Device via deferred metaclass registration
// (zero __DATA,__mod_init_func in the linked .late.o) and drives the physical
// Bottom Speaker path:
//   CoreAudio 48 kHz S16_LE 4096-frame shared ring
//     -> 5 ms IOWorkLoop/IOTimerEventSource pump (Q15 linear-in-dB -36..0 dB, S16->S32 MSB)
//     -> MT6789 AFE DL1 (AFE_AGENT_ON@0x11211B00 b4) 32 KiB 34-bit contiguous DMA ring
//     -> I2S3 (48 kHz 32-bit, BCLK=3.072 MHz, MCLK=6.144 MHz off APLL2 196.608 MHz)
//     -> Awinic AW88394 @ I2C3 0x34 (47-reg DSP-bypass mode, chip ID 0x2049).

#include "MtkAfeAudio.h"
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
// Direct super-method thunks in audio2-original-bindings.o (21H461 arm64).
void native_mtk_audio_super_free(IOAudio2Device *self);
bool native_mtk_audio_super_start(IOAudio2Device *self, IOService *provider);
void native_mtk_audio_super_stop(IOAudio2Device *self, IOService *provider);
IOReturn native_mtk_audio_super_startIOEngine(IOAudio2Device *self);
IOReturn native_mtk_audio_super_stopIOEngine(IOAudio2Device *self);
IOAudio2EngineStatus *native_mtk_audio_super_getIOEngineStatus(const IOAudio2Device *self);

// Cache maintenance for AFE DMA ring (defined in XNU osfmk/arm64).
void flush_dcache64(addr64_t addr, unsigned length, int phys);

// Telemetry exported for mtk-audio-diag=1 and live QMP inspection:
//   [0]=stage, [1]=hw_init_rc, [2]=aw_chip_id, [3]=starts, [4]=stops,
//   [5]=volume_0_100, [6]=control_sets, [7]=ticks, [8]=frames_copied_lo,
//   [9]=last_hw_slot, [10]=last_aw_sysst, [11]=last_i2c_stat,
//   [12]=start_err_rc, [13]=zts_wraps, [14]=dma_phys_lo, [15]=dma_phys_hi
volatile uint32_t native_mtk_audio_stage = 0u;
volatile int32_t native_mtk_audio_stats[16] = {};
}

namespace {

constexpr uint32_t kStreamID = 1u;
constexpr uint32_t kVolumeControlID = 1u;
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
constexpr uint32_t kTerminalSpeaker = fourcc('s', 'p', 'k', 'r');
constexpr uint32_t kPortSpeaker = fourcc('p', 's', 'p', 'k');
constexpr uint32_t kClassLevel = fourcc('l', 'e', 'v', 'l');
constexpr uint32_t kClassVolume = fourcc('v', 'l', 'm', 'e');
constexpr uint32_t kScopeOutput = fourcc('o', 'u', 't', 'p');
constexpr uint32_t kScopeGlobal = fourcc('g', 'l', 'o', 'b');
constexpr uint32_t kPropPortType = fourcc('p', 't', 'y', 'p');
constexpr uint32_t kCustomDataRaw = fourcc('r', 'a', 'w', 'w');

struct RegionSpec {
    uint64_t phys;
    uint64_t size;
};

static const RegionSpec kRegions[MTK_AUDIO_REG_COUNT] = {
    { MTK_AUDIO_TOPCKGEN_PHYS,  MTK_AUDIO_TOPCKGEN_SIZE  },
    { MTK_AUDIO_INFRA_AO_PHYS,  MTK_AUDIO_INFRA_AO_SIZE  },
    { MTK_AUDIO_PIO_PHYS,       MTK_AUDIO_PIO_SIZE       },
    { MTK_AUDIO_SPM_PHYS,       MTK_AUDIO_SPM_SIZE       },
    { MTK_AUDIO_APMIXED_PHYS,   MTK_AUDIO_APMIXED_SIZE   },
    { MTK_AUDIO_APDMA_PHYS,     MTK_AUDIO_APDMA_SIZE     },
    { MTK_AUDIO_I2C3_PHYS,      MTK_AUDIO_I2C3_SIZE      },
    { MTK_AUDIO_IMP_IIC_C_PHYS, MTK_AUDIO_IMP_IIC_C_SIZE },
    { MTK_AUDIO_AFE_PHYS,       MTK_AUDIO_AFE_SIZE       },
    { MTK_AUDIO_IOCFG_BM_PHYS,  MTK_AUDIO_IOCFG_BM_SIZE  },
    { MTK_AUDIO_IOCFG_LM_PHYS,  MTK_AUDIO_IOCFG_LM_SIZE  },
};

struct KernelMmioContext {
    volatile uint8_t *bases[MTK_AUDIO_REG_COUNT];
    uint32_t tb_numer;
    uint32_t tb_denom;
};

uint32_t kernRead32(void *vctx, unsigned region, uint32_t off) {
    auto *ctx = static_cast<KernelMmioContext *>(vctx);
    if (!ctx || region >= MTK_AUDIO_REG_COUNT || !ctx->bases[region] ||
        off + 4u > kRegions[region].size) {
        return UINT32_C(0xFFFFFFFF);
    }
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(ctx->bases[region] + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

void kernWrite32(void *vctx, unsigned region, uint32_t off, uint32_t val) {
    auto *ctx = static_cast<KernelMmioContext *>(vctx);
    if (!ctx || region >= MTK_AUDIO_REG_COUNT || !ctx->bases[region] ||
        off + 4u > kRegions[region].size) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(ctx->bases[region] + off) = val;
}

uint16_t kernRead16(void *vctx, unsigned region, uint32_t off) {
    auto *ctx = static_cast<KernelMmioContext *>(vctx);
    if (!ctx || region >= MTK_AUDIO_REG_COUNT || !ctx->bases[region] ||
        off + 2u > kRegions[region].size) {
        return UINT16_C(0xFFFF);
    }
    const uint16_t v = *reinterpret_cast<volatile uint16_t *>(ctx->bases[region] + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

void kernWrite16(void *vctx, unsigned region, uint32_t off, uint16_t val) {
    auto *ctx = static_cast<KernelMmioContext *>(vctx);
    if (!ctx || region >= MTK_AUDIO_REG_COUNT || !ctx->bases[region] ||
        off + 2u > kRegions[region].size) {
        return;
    }
    __asm__ volatile("dsb st" ::: "memory");
    *reinterpret_cast<volatile uint16_t *>(ctx->bases[region] + off) = val;
}

void kernDelayUs(void *, uint32_t us) {
    if (us >= 2000u) {
        IOSleep((us + 999u) / 1000u);
    } else if (us > 0u) {
        IODelay(us);
    }
}

uint64_t kernNowUs(void *vctx) {
    auto *ctx = static_cast<KernelMmioContext *>(vctx);
    const uint64_t ticks = mach_absolute_time();
    const uint64_t numer = (ctx && ctx->tb_numer) ? ctx->tb_numer : UINT64_C(125);
    const uint64_t denom = (ctx && ctx->tb_denom) ? ctx->tb_denom : UINT64_C(3);
    // ticks * numer / (denom * 1000) without 128-bit division.
    return mtk_audio_muldiv64_floor(ticks, numer, denom * UINT64_C(1000));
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
    const uint64_t rateQ32 = static_cast<uint64_t>(MTK_AUDIO_SAMPLE_RATE) << 32;
    const uint32_t bpf = MTK_AUDIO_CHANNELS * sizeof(int16_t);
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
    ok &= setU32(fmt, "channels per frame", MTK_AUDIO_CHANNELS);
    ok &= setU32(fmt, "bits per channel", 16u);
    if (!ok) {
        fmt->release();
        return nullptr;
    }
    return fmt;
}

OSArray *makeStreamsArray() {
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
    ok &= setU32(stream, "terminal type", kTerminalSpeaker);
    ok &= setU32(stream, "buffer mapping options", 1u);  // kIOMapAnywhere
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
    // Linear dB mapping: 0..100 -> -36.0 dB .. 0.0 dB (0.36 dB/step) in Q32.32.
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

class NativeMtkAudioDevice : public IOAudio2Device {
    OSDeclareDefaultStructors(NativeMtkAudioDevice)

    IOMemoryDescriptor *regDescs[MTK_AUDIO_REG_COUNT] = {};
    IOMemoryMap *regMaps[MTK_AUDIO_REG_COUNT] = {};
    KernelMmioContext mmioCtx = {};
    MtkAudioHw hw = {};

    IOBufferMemoryDescriptor *caRingMem = nullptr;
    IOBufferMemoryDescriptor *dmaRingMem = nullptr;
    int16_t *caRingBuf = nullptr;
    int32_t *dmaRingBuf = nullptr;
    uint64_t dmaRingPhys = 0u;

    IOSimpleLock *statusLock = nullptr;
    IOWorkLoop *workLoop = nullptr;
    IOTimerEventSource *pumpTimer = nullptr;
    bool pumpTimerAdded = false;

    MtkAudioTimebase timebase = {};
    MtkAudioClockState clockState = {};
    MtkAudioRingFeedState feedState = {};

    uint64_t seed = 0u;
    volatile uint32_t running = 0u;
    volatile uint32_t volumeValue = 80u;
    bool diagEnabled = false;

    void unmapAllMmio() {
        for (unsigned i = 0u; i < MTK_AUDIO_REG_COUNT; ++i) {
            mmioCtx.bases[i] = nullptr;
            OSSafeReleaseNULL(regMaps[i]);
            OSSafeReleaseNULL(regDescs[i]);
        }
    }

    bool mapAllMmio() {
        for (unsigned i = 0u; i < MTK_AUDIO_REG_COUNT; ++i) {
            regDescs[i] = IOMemoryDescriptor::withPhysicalAddress(
                static_cast<IOPhysicalAddress>(kRegions[i].phys),
                static_cast<IOByteCount>(kRegions[i].size),
                kIODirectionInOut);
            if (!regDescs[i]) {
                unmapAllMmio();
                return false;
            }
            regMaps[i] = regDescs[i]->map(kIOMapInhibitCache);
            if (!regMaps[i]) {
                unmapAllMmio();
                return false;
            }
            mmioCtx.bases[i] = reinterpret_cast<volatile uint8_t *>(regMaps[i]->getVirtualAddress());
            if (!mmioCtx.bases[i]) {
                unmapAllMmio();
                return false;
            }
        }
        return true;
    }

    bool allocateRings() {
        const IOOptionBits caOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                    static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
        caRingMem = IOBufferMemoryDescriptor::inTaskWithOptions(
            kernel_task, caOpts, MTK_AUDIO_COREAUDIO_BYTES, PAGE_SIZE);
        if (!caRingMem) {
            return false;
        }
        caRingBuf = static_cast<int16_t *>(caRingMem->getBytesNoCopy());
        if (!caRingBuf) {
            return false;
        }
        memset(caRingBuf, 0, MTK_AUDIO_COREAUDIO_BYTES);

        const IOOptionBits dmaOpts = static_cast<IOOptionBits>(kIODirectionOutIn) |
                                     static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
        // 34-bit MT6789 AFE DMA address limit, page-aligned.
        dmaRingMem = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, dmaOpts, MTK_AUDIO_DMA_BYTES,
            static_cast<mach_vm_address_t>(MTK_AUDIO_DMA_PHYS_MASK & ~UINT64_C(0xFFF)));
        if (!dmaRingMem) {
            return false;
        }
        dmaRingBuf = static_cast<int32_t *>(dmaRingMem->getBytesNoCopy());
        IOByteCount segLen = 0u;
        const IOPhysicalAddress segPhys = dmaRingMem->getPhysicalSegment(0u, &segLen);
        if (!dmaRingBuf || segPhys == 0u || segLen < MTK_AUDIO_DMA_BYTES ||
            (static_cast<uint64_t>(segPhys) + MTK_AUDIO_DMA_BYTES - 1u) > MTK_AUDIO_DMA_PHYS_MASK) {
            return false;
        }
        dmaRingPhys = static_cast<uint64_t>(segPhys);
        memset(dmaRingBuf, 0, MTK_AUDIO_DMA_BYTES);
        flush_dcache64(static_cast<addr64_t>(dmaRingPhys), MTK_AUDIO_DMA_BYTES, 1);

        native_mtk_audio_stats[14] = static_cast<int32_t>(dmaRingPhys & UINT32_C(0xFFFFFFFF));
        native_mtk_audio_stats[15] = static_cast<int32_t>(dmaRingPhys >> 32);
        return true;
    }

    void writeEngineStatusLocked(uint64_t sampleTime, uint64_t hostTime,
                                 uint64_t newSeed, bool clearClientPos) {
        IOAudio2EngineStatus *st = native_mtk_audio_super_getIOEngineStatus(this);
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
        setProperty("device UID", "Speaker");
        setProperty("device name", "Speaker");
        setProperty("device manufacturer", "Coolpad");
        setProperty("model UID", "Speaker");
        setProperty("transport type", kTransportBuiltIn, 32);
        setProperty("clock domain", kClockDomain, 32);
        setProperty("sample rate", static_cast<uint64_t>(MTK_AUDIO_SAMPLE_RATE) << 32, 64);
        setProperty("io buffer frame size", MTK_AUDIO_RING_FRAMES, 32);
        setProperty("allows auto route", kOSBooleanTrue);
        setProperty("output latency", MTK_AUDIO_OUT_LATENCY_FRAMES, 32);
        setProperty("output safety offset", MTK_AUDIO_OUT_SAFETY_FRAMES, 32);

        const uint32_t portType = kPortSpeaker;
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

        if (OSArray *streams = makeStreamsArray()) {
            setProperty("output streams", streams);
            streams->release();
        }
        if (OSArray *controls = makeVolumeControlsArray(
                __atomic_load_n(&volumeValue, __ATOMIC_RELAXED))) {
            setProperty("controls", controls);
            controls->release();
        }
    }

    static void onPumpTimerStatic(OSObject *owner, IOTimerEventSource *sender) {
        auto *self = OSDynamicCast(NativeMtkAudioDevice, owner);
        if (self) {
            self->onPumpTimer(sender);
        }
    }

    static IOReturn startEngineAction(OSObject *owner, void *, void *, void *, void *) {
        auto *self = OSDynamicCast(NativeMtkAudioDevice, owner);
        return self ? self->startEngineGated() : kIOReturnBadArgument;
    }

    static IOReturn stopEngineAction(OSObject *owner, void *, void *, void *, void *) {
        auto *self = OSDynamicCast(NativeMtkAudioDevice, owner);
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
            memset(caRingBuf, 0, MTK_AUDIO_COREAUDIO_BYTES);
        }
        if (dmaRingBuf) {
            memset(dmaRingBuf, 0, MTK_AUDIO_DMA_BYTES);
            flush_dcache64(static_cast<addr64_t>(dmaRingPhys), MTK_AUDIO_DMA_BYTES, 1);
        }

        mtk_audio_feed_reset(&feedState);
        const int rc = mtk_audio_start_stream(&hw, dmaRingPhys, MTK_AUDIO_DMA_BYTES);
        native_mtk_audio_stats[10] = static_cast<int32_t>(hw.last_aw_sysst);
        native_mtk_audio_stats[11] = static_cast<int32_t>(hw.last_i2c_stat);
        native_mtk_audio_stats[12] = rc;
        if (rc != MTK_AUDIO_OK) {
            IOLog("NativeMtkAudio: startIOEngine HW start failed rc=%d sysst=0x%04x i2c=0x%04x\n",
                  rc, static_cast<unsigned>(hw.last_aw_sysst),
                  static_cast<unsigned>(hw.last_i2c_stat));
            return kIOReturnError;
        }

        const uint64_t now = mach_absolute_time();
        uint32_t initSlot = 0u;
        const bool haveCursor = mtk_audio_read_dl1_cursor_frame(&hw, &initSlot);
        if (haveCursor) {
            native_mtk_audio_stats[9] = static_cast<int32_t>(initSlot);
        }
        if (statusLock) {
            const IOInterruptState istate = IOSimpleLockLockDisableInterrupt(statusLock);
            const uint64_t zeroHost = mtk_audio_anchor_on_start(
                &feedState, &clockState, &timebase, now, haveCursor, initSlot,
                MTK_AUDIO_RING_FRAMES);
            ++seed;
            writeEngineStatusLocked(0u, zeroHost, seed, true);
            __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
            IOSimpleLockUnlockEnableInterrupt(statusLock, istate);
        } else {
            const uint64_t zeroHost = mtk_audio_anchor_on_start(
                &feedState, &clockState, &timebase, now, haveCursor, initSlot,
                MTK_AUDIO_RING_FRAMES);
            ++seed;
            writeEngineStatus(0u, zeroHost, seed, true);
            __atomic_store_n(&running, 1u, __ATOMIC_RELEASE);
        }

        if (pumpTimer) {
            pumpTimer->setTimeoutMS(kPumpPeriodMs);
        }
        const int32_t starts = __atomic_add_fetch(&native_mtk_audio_stats[3], 1, __ATOMIC_RELAXED);
        if (diagEnabled || starts <= 3) {
            IOLog("NativeMtkAudio: startIOEngine #%d (AW88394 sysst=0x%04x)\n",
                  static_cast<int>(starts), static_cast<unsigned>(hw.last_aw_sysst));
        }
        return kIOReturnSuccess;
    }

    void stopEngineGated() {
        const uint32_t wasRunning = __atomic_exchange_n(&running, 0u, __ATOMIC_ACQ_REL);
        if (pumpTimer) {
            pumpTimer->cancelTimeout();
        }
        if (wasRunning != 0u || hw.stream_running || hw.aw_unmuted) {
            mtk_audio_stop_stream(&hw);
            __atomic_add_fetch(&native_mtk_audio_stats[4], 1, __ATOMIC_RELAXED);
        }
    }

    // Runs exclusively on workLoop's serialized gate (same gate as start/stopEngineGated).
    void onPumpTimer(IOTimerEventSource *sender) {
        if (__atomic_load_n(&running, __ATOMIC_ACQUIRE) == 0u || !hw.stream_running) {
            return;
        }

        const uint64_t now = mach_absolute_time();
        uint32_t hwSlot = 0u;
        const bool haveCursor = mtk_audio_read_dl1_cursor_frame(&hw, &hwSlot);
        if (haveCursor) {
            (void)mtk_audio_feed_advance_cursor(&feedState, hwSlot, MTK_AUDIO_RING_FRAMES);
            native_mtk_audio_stats[9] = static_cast<int32_t>(hwSlot);
        }

        const uint32_t vol = __atomic_load_n(&volumeValue, __ATOMIC_ACQUIRE);
        MtkAudioDirtyRanges dirty = {};
        const uint32_t copied = mtk_audio_feed_step(
            &feedState, caRingBuf, dmaRingBuf, MTK_AUDIO_RING_FRAMES,
            MTK_AUDIO_FEED_AHEAD_FRAMES, vol, &dirty);
        for (uint32_t i = 0u; i < dirty.count; ++i) {
            flush_dcache64(static_cast<addr64_t>(dmaRingPhys + dirty.off[i]), dirty.len[i], 1);
        }
        const uint64_t totalFrames = feedState.total_hw_frames;

        __atomic_add_fetch(&native_mtk_audio_stats[7], 1, __ATOMIC_RELAXED);
        if (copied > 0u) {
            __atomic_add_fetch(&native_mtk_audio_stats[8], static_cast<int32_t>(copied),
                               __ATOMIC_RELAXED);
        }

        // Update ZeroTimeStamp locked to real AFE_DL1_CUR progress (with idle fallback).
        if (statusLock) {
            const IOInterruptState istate = IOSimpleLockLockDisableInterrupt(statusLock);
            if (__atomic_load_n(&running, __ATOMIC_ACQUIRE) != 0u) {
                uint64_t sampleTime = 0u;
                uint64_t hostTime = 0u;
                bool emit = false;
                if (haveCursor) {
                    emit = mtk_audio_clock_on_dma(&clockState, totalFrames, now,
                                                  &sampleTime, &hostTime);
                } else {
                    emit = mtk_audio_clock_tick(&clockState, &timebase, now,
                                                &sampleTime, &hostTime);
                }
                if (emit) {
                    writeEngineStatusLocked(sampleTime, hostTime, seed, false);
                    native_mtk_audio_stats[13] = static_cast<int32_t>(clockState.wrap_count);
                }
            }
            IOSimpleLockUnlockEnableInterrupt(statusLock, istate);
        }

        if (sender && __atomic_load_n(&running, __ATOMIC_ACQUIRE) != 0u) {
            sender->setTimeoutMS(kPumpPeriodMs);
        }
    }

public:
    bool start(IOService *provider) override {
        uint32_t diag = 0u;
        PE_parse_boot_argn("mtk-audio-diag", &diag, sizeof(diag));
        diagEnabled = (diag != 0u);

        mach_timebase_info_data_t tb = {};
        clock_timebase_info(&tb);
        mmioCtx.tb_numer = tb.numer ? tb.numer : 125u;
        mmioCtx.tb_denom = tb.denom ? tb.denom : 3u;
        if (!mtk_audio_timebase_init(MTK_AUDIO_SAMPLE_RATE, mmioCtx.tb_numer,
                                     mmioCtx.tb_denom, &timebase)) {
            return false;
        }

        statusLock = IOSimpleLockAlloc();
        if (!statusLock) {
            return false;
        }

        if (!mapAllMmio()) {
            IOLog("NativeMtkAudio: failed mapping MT6789 audio MMIO windows\n");
            return false;
        }
        if (!allocateRings()) {
            IOLog("NativeMtkAudio: failed allocating CoreAudio/AFE DMA rings\n");
            return false;
        }

        memset(&hw, 0, sizeof(hw));
        hw.ops.ctx = &mmioCtx;
        hw.ops.read32 = &kernRead32;
        hw.ops.write32 = &kernWrite32;
        hw.ops.read16 = &kernRead16;
        hw.ops.write16 = &kernWrite16;
        hw.ops.delay_us = &kernDelayUs;
        hw.ops.now_us = &kernNowUs;

        const int hwRc = mtk_audio_hw_init(&hw);
        native_mtk_audio_stats[1] = hwRc;
        native_mtk_audio_stats[2] = static_cast<int32_t>(hw.aw_chip_id);
        native_mtk_audio_stats[11] = static_cast<int32_t>(hw.last_i2c_stat);
        if (hwRc != MTK_AUDIO_OK) {
            IOLog("NativeMtkAudio: hardware init failed rc=%d aw_id=0x%04x i2c_stat=0x%04x\n",
                  hwRc, static_cast<unsigned>(hw.aw_chip_id),
                  static_cast<unsigned>(hw.last_i2c_stat));
            return false;
        }

        workLoop = IOWorkLoop::workLoop();
        if (!workLoop) {
            return false;
        }
        pumpTimer = IOTimerEventSource::timerEventSource(this, &NativeMtkAudioDevice::onPumpTimerStatic);
        if (!pumpTimer || workLoop->addEventSource(pumpTimer) != kIOReturnSuccess) {
            return false;
        }
        pumpTimerAdded = true;

        // Publish all IOAudio2Device properties BEFORE super::start() registers service.
        native_mtk_audio_stats[5] = static_cast<int32_t>(
            __atomic_load_n(&volumeValue, __ATOMIC_RELAXED));
        publishProperties();
        if (!native_mtk_audio_super_start(this, provider)) {
            IOLog("NativeMtkAudio: IOAudio2Device::start failed\n");
            return false;
        }
        writeEngineStatus(0u, mach_absolute_time(), 1u, true);
        native_mtk_audio_stage = 4u;
        native_mtk_audio_stats[0] = 4;
        IOLog("NativeMtkAudio: Speaker ready (48 kHz S32_LE DL1->I2S3->AW88394 id=0x%04x dma=0x%llx)\n",
              static_cast<unsigned>(hw.aw_chip_id),
              static_cast<unsigned long long>(dmaRingPhys));
        return true;
    }

    void stop(IOService *provider) override {
        if (workLoop) {
            (void)workLoop->runAction(&NativeMtkAudioDevice::stopEngineAction, this);
        } else {
            stopEngineGated();
        }
        native_mtk_audio_super_stop(this, provider);
    }

    void free() override {
        if (workLoop) {
            (void)workLoop->runAction(&NativeMtkAudioDevice::stopEngineAction, this);
        } else if (hw.stream_running || hw.aw_unmuted) {
            mtk_audio_stop_stream(&hw);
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
        unmapAllMmio();
        caRingBuf = nullptr;
        dmaRingBuf = nullptr;
        OSSafeReleaseNULL(dmaRingMem);
        OSSafeReleaseNULL(caRingMem);
        if (statusLock) {
            IOSimpleLockFree(statusLock);
            statusLock = nullptr;
        }
        native_mtk_audio_super_free(this);
    }

    // Note: in 21H461, IOAudio2Device::startIOEngineWithFlags() and
    // stopIOEngineWithFlags() virtually dispatch to startIOEngine()/stopIOEngine(),
    // so overriding only these two methods avoids double-invoking hardware start/stop.
    IOReturn startIOEngine() override {
        if (!workLoop) {
            return kIOReturnNotReady;
        }
        const IOReturn rc = workLoop->runAction(&NativeMtkAudioDevice::startEngineAction, this);
        if (rc != kIOReturnSuccess) {
            return rc;
        }
        return native_mtk_audio_super_startIOEngine(this);
    }

    IOReturn stopIOEngine() override {
        if (workLoop) {
            (void)workLoop->runAction(&NativeMtkAudioDevice::stopEngineAction, this);
        } else {
            stopEngineGated();
        }
        if (diagEnabled) {
            IOLog("NativeMtkAudio: stopIOEngine\n");
        }
        return native_mtk_audio_super_stopIOEngine(this);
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
        __atomic_add_fetch(&native_mtk_audio_stats[6], 1, __ATOMIC_RELAXED);
        if (controlID != kVolumeControlID) {
            return kIOReturnBadArgument;
        }
        const uint32_t clamped = newValue > 100u ? 100u : newValue;
        __atomic_store_n(&volumeValue, clamped, __ATOMIC_RELEASE);
        native_mtk_audio_stats[5] = static_cast<int32_t>(clamped);
        if (outValue) {
            *outValue = clamped;
        }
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

// Late MetaClass registration against stock prelinked com.apple.iokit.IOAudio2Family.
// __DATA,__mod_init_func is stripped and __GLOBAL__sub_I_NativeMtkAudio.cpp is
// globalized by scripts/build-native-mtk-audio.py; NativeMtkAudioInit.cpp invokes
// it under OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...) strictly AFTER
// loading IOAudio2Family and verifying sizeof(IOAudio2Device) == 0xe8.
static const OSMetaClass *gOriginalIOAudio2DeviceClass = nullptr;

extern "C" void native_mtk_audio_set_super_metaclass(const OSMetaClass *mc) {
    gOriginalIOAudio2DeviceClass = mc;
}

extern "C" IOService *native_mtk_audio_allocate(void) {
    return OSDynamicCast(IOService, OSMetaClass::allocClassWithName("NativeMtkAudioDevice"));
}

NativeMtkAudioDevice::MetaClass NativeMtkAudioDevice::gMetaClass;
const OSMetaClass *const NativeMtkAudioDevice::metaClass = &NativeMtkAudioDevice::gMetaClass;
NativeMtkAudioDevice::NativeMtkAudioDevice(const OSMetaClass *meta) : IOAudio2Device(meta) {}
NativeMtkAudioDevice::~NativeMtkAudioDevice() {}
const OSMetaClass *NativeMtkAudioDevice::getMetaClass() const { return &gMetaClass; }
NativeMtkAudioDevice::MetaClass::MetaClass()
    : OSMetaClass("NativeMtkAudioDevice", gOriginalIOAudio2DeviceClass,
                  sizeof(NativeMtkAudioDevice)) {}
OSDefineDefaultStructors(NativeMtkAudioDevice, IOAudio2Device)
