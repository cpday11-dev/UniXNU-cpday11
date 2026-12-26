// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MT6789) Stage 7 GopFramebuffer / IOMobileFramebufferLegacy
// board glue (pure CPU GOP scanout, zero Qualcomm/sheng hardware probes).
//
// Kept in a separate translation unit with zero static constructors
// (no __DATA,__mod_init_func) so NativeLegacyDisplay's stripped/globalized
// __GLOBAL__sub_I_NativeLegacyDisplay.cpp constructor is registered strictly
// after com.apple.iokit.IOMobileGraphicsFamily loads, using
// OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...) to preserve XNU's
// sKextLock -> OSMetaClass lock ordering.

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSString.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>
#include <sys/proc.h>

extern "C" {
extern void native_legacy_display_static_init(void)
    __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern IOService *native_legacy_display_allocate(void);
extern kern_return_t OSKextLoadKextWithIdentifier(const char *identifier);
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern void vc_progress_set(boolean_t enable, uint32_t vc_delay);
extern void native_keystore_probe(void) __attribute__((weak_import));
extern void native_mtk_backlight_late_probe(void) __attribute__((weak_import));
extern void native_mtk_battery_late_probe(void) __attribute__((weak_import));
extern void native_mtk_sensors_late_probe(void) __attribute__((weak_import));
extern void native_mtk_audio_late_probe(void) __attribute__((weak_import));
extern int boot_progress_prepare_scanout(void) __attribute__((weak_import));
extern void boot_progress_cancel_scanout(void) __attribute__((weak_import));
extern void boot_progress_stage(const char *) __attribute__((weak_import));
extern int boot_progress_pulse_anchor(uintptr_t, uint64_t, unsigned, unsigned, unsigned)
    __attribute__((weak_import));
extern volatile uint32_t native_legacy_formats[10] __attribute__((weak_import));
}

namespace {

IOService *gPendingLegacyDisplay = nullptr;
IOMemoryMap *gDiagnosticAnchorMapping = nullptr;
IORegistryEntry *gUnitScaleChosen = nullptr;
bool gUnitScaleAdded = false;
bool gUnitRotationAdded = false;
volatile uint32_t gDisplayProbeOnce = 0u;
volatile uint32_t gLateProbeOnce = 0u;
volatile uint32_t gConsoleHandedOff = 0u;
uint64_t gFrameEpoch = 0u;

void handOffVideoConsoleOnce(void) {
    // On iPadOS (!NATIVE_LEGACY_MACOS), NativeLegacyDisplay does not call
    // handOffConsole(). Silence video_console right before the first GOP frame
    // copy so -v / vc-text=1 boot logs remain visible up to SpringBoard's first
    // frame and never scribble over UI afterwards (panics still re-enable it).
    if (ml_at_interrupt_context() || !ml_get_interrupts_enabled()) {
        return;
    }
    if (__atomic_exchange_n(&gConsoleHandedOff, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }
    vc_progress_set(FALSE, 0u);
    PE_initialize_console(nullptr, kPEDisableScreen);
}

struct SwapEvent {
    uint64_t submitted;
    uint64_t offered;
    uint64_t done;
    uint32_t number;
};

SwapEvent gSwapEvents[64];
uint32_t gSwapEventCount = 0u;
volatile uint64_t gVsyncEvents[6];
volatile unsigned gVsyncHz = 0u;

uint64_t probeNowUs(void) {
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000u;
}

void finishUnitScalePolicy(bool keep) {
    if (gUnitScaleChosen && !keep) {
        if (gUnitScaleAdded) {
            gUnitScaleChosen->removeProperty("display-scale");
        }
        if (gUnitRotationAdded) {
            gUnitScaleChosen->removeProperty("display-rotation");
        }
    }
    OSSafeReleaseNULL(gUnitScaleChosen);
    gUnitScaleAdded = false;
    gUnitRotationAdded = false;
}

bool publishOrMatchWord(IORegistryEntry *entry, const char *key, uint32_t value, bool &added) {
    OSObject *previous = entry->getProperty(key);
    if (previous) {
        OSData *data = OSDynamicCast(OSData, previous);
        uint32_t word = 0u;
        if (!data || data->getLength() != sizeof(word)) {
            return false;
        }
        memcpy(&word, data->getBytesNoCopy(), sizeof(word));
        return word == value;
    }
    OSData *data = OSData::withBytes(&value, sizeof(value));
    bool result = data && entry->setProperty(key, data);
    OSSafeReleaseNULL(data);
    added = result;
    return result;
}

bool validateConsoleVideo(PE_Video *video) {
    if (!video || PE_current_console(video)) {
        return false;
    }
    if (!video->v_baseAddr || !video->v_width || !video->v_height || video->v_depth != 32u ||
        video->v_rotate || video->v_width > 16384u || video->v_height > 16384u ||
        video->v_rowBytes < video->v_width * 4u ||
        video->v_rowBytes > UINT64_MAX / video->v_height) {
        return false;
    }
    return true;
}

}  // namespace

extern "C" {

volatile uint32_t native_legacy_stage = 0u;
volatile int native_legacy_meta_status = -1;
volatile uint32_t native_legacy_init_result = 0u;
volatile uint32_t native_legacy_start_result = 0u;
volatile uint32_t native_legacy_probe_match = 0u;
volatile uint32_t native_legacy_parent_match = 0u;
volatile uint32_t native_legacy_object_size = 0u;
volatile uint32_t native_legacy_released = 0u;
volatile uint64_t native_legacy_object = 0u;
volatile uint64_t native_legacy_nub = 0u;
volatile uint64_t native_legacy_workloop = 0u;
IOService *native_legacy_active_display = nullptr;
IOService *native_legacy_active_nub = nullptr;
volatile uint32_t native_legacy_guard_slot = 0u;
volatile uint64_t native_legacy_guard_object = 0u;
volatile uint64_t native_legacy_guard_caller = 0u;
volatile int native_legacy_surface_status = -1;
volatile uint32_t native_legacy_surface_found = 0u;
volatile uint64_t native_legacy_video_base = 0u;
volatile uint64_t native_legacy_video_bytes = 0u;
volatile uint64_t native_legacy_gop_map = 0u;
volatile uint64_t native_legacy_gop_virtual = 0u;
volatile uint64_t native_legacy_gop_physical = 0u;
volatile uint64_t native_legacy_gop_bytes = 0u;
volatile uint32_t native_legacy_gop_width = 0u;
volatile uint32_t native_legacy_gop_height = 0u;
volatile uint32_t native_legacy_registration_calls = 0u;
volatile uint32_t native_legacy_properties_length = 0u;
volatile uint32_t native_legacy_dt_attached = 0u;
volatile int native_legacy_unit_scale_status = -1;
volatile uint32_t native_legacy_unit_scale_calls = 0u;
volatile uint32_t native_legacy_chosen_scale = 0u;
volatile uint32_t native_legacy_chosen_rotation = 0u;
volatile uint32_t native_legacy_pm_stage = 0u;
volatile uint32_t native_legacy_pm_calls = 0u;
volatile uint32_t native_legacy_pm_callbacks = 0u;
volatile uint32_t native_legacy_pm_ordinal = 0u;
volatile int native_legacy_pm_status = -1;
volatile uint32_t native_legacy_swap_validation_calls = 0u;
volatile uint32_t native_legacy_swap_validation_result = 0u;
volatile uint32_t native_legacy_swap_validation_reason = 0u;
volatile uint64_t native_legacy_swap_request = 0u;
volatile uint64_t native_legacy_swap_surface = 0u;
volatile uint32_t native_legacy_transfer_calls = 0u;
volatile int native_legacy_transfer_status = -1;
volatile uint64_t native_legacy_transfer_bytes = 0u;
volatile uint64_t native_legacy_transfer_request = 0u;
volatile uint32_t native_legacy_retirement_calls = 0u;
volatile uint32_t native_legacy_retired_generation = 0u;
volatile uint32_t native_legacy_presented_generation = 0u;
volatile uint32_t native_legacy_retired_frames = 0u;
volatile uint64_t native_legacy_retired_current = 0u;
volatile uint64_t native_legacy_retired_pending = 0u;
char native_legacy_properties[4096];
volatile uint32_t native_legacy_client_calls = 0u;
volatile uint32_t native_legacy_client_type = 0u;
volatile int native_legacy_client_pid = 0;
volatile int native_legacy_client_status = -1;
volatile uint64_t native_legacy_client_task = 0u;
volatile uint64_t native_legacy_client_object = 0u;
char native_legacy_client_class[64];
volatile uint32_t native_legacy_gpu_fallbacks = 0u;
volatile uint32_t native_legacy_gpu_last_status = 0u;
volatile uint32_t native_legacy_prepare_calls = 0u;
volatile uint32_t native_legacy_prepare_reason = 0u;
volatile uint32_t native_legacy_prepare_attempts = 0u;
volatile uint32_t native_legacy_prepare_failures = 0u;
volatile uint32_t native_legacy_prepare_retried = 0u;
volatile uint32_t native_legacy_prepare_max_attempts = 0u;
volatile uint64_t native_legacy_prepare_wait_us = 0u;

volatile uint32_t native_legacy_swap_accepted_count = 0u;
volatile uint32_t native_legacy_swap_rejected_count = 0u;
volatile uint32_t native_legacy_rej_reason = 0u;
volatile uint64_t native_legacy_rej_surfaces[4];
volatile uint32_t native_legacy_rej_state[3];
volatile uint32_t native_legacy_rej_options[3];
volatile uint32_t native_legacy_rej_size[2];
volatile uint32_t native_legacy_rej_rects[2][4];
char native_legacy_rej_class[32];
volatile uint64_t native_legacy_rej_surface[7];

#define NATIVE_LEGACY_FRAMES 32u
volatile uint32_t native_legacy_frame_count = 0u;
volatile uint32_t native_legacy_frame_kind[NATIVE_LEGACY_FRAMES];
volatile uint32_t native_legacy_frame_time[NATIVE_LEGACY_FRAMES];
volatile uint64_t native_legacy_frame_stats[NATIVE_LEGACY_FRAMES][5];
volatile uint32_t native_legacy_frame_colors[8][4];
volatile uint64_t native_legacy_frame_color_counts[8][4];
volatile uint64_t native_legacy_frame_color_other[8];

volatile uint64_t native_legacy_copy_n = 0u;
volatile uint64_t native_legacy_copy_last = 0u;
volatile uint64_t native_legacy_copy_max = 0u;
volatile uint64_t native_legacy_copy_sum = 0u;
volatile uint64_t native_legacy_copy_bytes_last = 0u;
volatile uint64_t native_legacy_copy_bytes_sum = 0u;

uint64_t *native_legacy_vsync_ring = nullptr;
volatile uint32_t native_legacy_vsync_count = 0u;

__attribute__((noinline)) void native_legacy_display_checkpoint(void) {
    __asm__ volatile("" ::: "memory");
    if (native_legacy_stage == 10u) {
        return;
    }
    IOLog("NativeLegacyDisplay(cpday11): stage=%u meta=%d init=%u surface=%d/%u "
          "probe=%u start=%u dt=%u scale=%d\n",
          native_legacy_stage, native_legacy_meta_status, native_legacy_init_result,
          native_legacy_surface_status, native_legacy_surface_found, native_legacy_probe_match,
          native_legacy_start_result, native_legacy_dt_attached, native_legacy_unit_scale_status);
}

__attribute__((noinline)) void native_legacy_gop_mapping_checkpoint(void) {
    __asm__ volatile("" ::: "memory");
}

__attribute__((noinline)) void native_legacy_client_checkpoint(void) {
    __asm__ volatile("" ::: "memory");
}

__attribute__((noinline)) void native_legacy_swap_validation_checkpoint(
    bool accepted, unsigned reason, const void *request, const void *surface) {
    (void)accepted;
    (void)reason;
    (void)request;
    (void)surface;
    __asm__ volatile("" ::: "memory");
}

bool native_legacy_prepare_scanout(void) {
    native_legacy_prepare_calls = native_legacy_prepare_calls + 1u;
    native_legacy_prepare_reason = 0u;
    native_legacy_prepare_attempts = 0u;
    if (!&boot_progress_prepare_scanout) {
        handOffVideoConsoleOnce();
        return true;
    }
    if (ml_at_interrupt_context()) {
        native_legacy_prepare_reason = 1u;
        return false;
    }
    if (!ml_get_interrupts_enabled()) {
        native_legacy_prepare_reason = 2u;
        return false;
    }
    const uint64_t began = probeNowUs();
    for (unsigned attempt = 0u; attempt < 100u; ++attempt) {
        native_legacy_prepare_attempts = attempt + 1u;
        if (boot_progress_prepare_scanout()) {
            if (attempt != 0u) {
                native_legacy_prepare_retried = native_legacy_prepare_retried + 1u;
                native_legacy_prepare_wait_us = native_legacy_prepare_wait_us + (probeNowUs() - began);
                if (attempt + 1u > native_legacy_prepare_max_attempts) {
                    native_legacy_prepare_max_attempts = attempt + 1u;
                }
            }
            handOffVideoConsoleOnce();
            return true;
        }
        IOSleep(1);
    }
    native_legacy_prepare_failures = native_legacy_prepare_failures + 1u;
    native_legacy_prepare_wait_us = native_legacy_prepare_wait_us + (probeNowUs() - began);
    native_legacy_prepare_reason = 3u;
    if (&boot_progress_cancel_scanout) {
        boot_progress_cancel_scanout();
    }
    return false;
}

void native_legacy_pm_observed(unsigned stage, IOReturn status, unsigned long ordinal) {
    native_legacy_pm_stage = stage;
    native_legacy_pm_status = status;
    native_legacy_pm_ordinal = static_cast<uint32_t>(ordinal);
    native_legacy_pm_calls = native_legacy_pm_calls + 1u;
    if (stage == 3u) {
        native_legacy_pm_callbacks = native_legacy_pm_callbacks + 1u;
    }
}

void native_legacy_surface_rejected(uint64_t width, uint64_t height, uint32_t format,
                                    uint32_t planes, uint64_t stride, uint64_t allocation,
                                    uint64_t bytes) {
    native_legacy_rej_surface[0] = width;
    native_legacy_rej_surface[1] = height;
    native_legacy_rej_surface[2] = format;
    native_legacy_rej_surface[3] = planes;
    native_legacy_rej_surface[4] = stride;
    native_legacy_rej_surface[5] = allocation;
    native_legacy_rej_surface[6] = bytes;
}

static void recordRejectedSwap(unsigned reason, const void *request, const void *surface) {
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(request);
    if (!bytes) {
        return;
    }
    // iPadOS 17.7.11 (21H461) OriginalLegacySwapRequest layout:
    // rect0, rect1, masks, options, dims, surfaces.
    static constexpr unsigned kIos17Layout[6] = {17u, 81u, 792u, 804u, 816u, 2624u};
    native_legacy_rej_reason = reason;
    uint64_t surfaces[4] = {};
    memcpy(surfaces, bytes + kIos17Layout[5], sizeof(surfaces));
    for (unsigned i = 0u; i < 4u; ++i) {
        native_legacy_rej_surfaces[i] = surfaces[i];
    }
    for (unsigned i = 0u; i < 3u; ++i) {
        uint32_t a = 0u, b = 0u;
        memcpy(&a, bytes + kIos17Layout[2] + 4u * i, 4u);
        memcpy(&b, bytes + kIos17Layout[3] + 4u * i, 4u);
        native_legacy_rej_state[i] = a;
        native_legacy_rej_options[i] = b;
    }
    uint32_t w = 0u, h = 0u;
    memcpy(&w, bytes + kIos17Layout[4], 4u);
    memcpy(&h, bytes + kIos17Layout[4] + 4u, 4u);
    native_legacy_rej_size[0] = w;
    native_legacy_rej_size[1] = h;
    const unsigned rectOffsets[2] = {kIos17Layout[0], kIos17Layout[1]};
    for (unsigned r = 0u; r < 2u; ++r) {
        uint32_t rect[4] = {};
        memcpy(rect, bytes + rectOffsets[r], sizeof(rect));
        for (unsigned i = 0u; i < 4u; ++i) {
            native_legacy_rej_rects[r][i] = rect[i];
        }
    }
    char name[32] = {};
    if (surface) {
        const OSObject *object = reinterpret_cast<const OSObject *>(surface);
        const OSMetaClass *meta = object->getMetaClass();
        const char *cls = meta ? meta->getClassName() : nullptr;
        if (cls) {
            strlcpy(name, cls, sizeof(name));
        }
    }
    memcpy(native_legacy_rej_class, name, sizeof(name));
}

void native_legacy_frame_observed(unsigned kind, uint64_t count, uint64_t minx, uint64_t miny,
                                  uint64_t maxx, uint64_t maxy) {
    uint32_t n = native_legacy_frame_count;
    uint64_t now = 0u, frequency = 0u;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (!gFrameEpoch) {
        gFrameEpoch = now;
    }
    if (n < NATIVE_LEGACY_FRAMES) {
        native_legacy_frame_kind[n] = kind;
        native_legacy_frame_time[n] = frequency ? static_cast<uint32_t>((now - gFrameEpoch) / frequency) : 0u;
        native_legacy_frame_stats[n][0] = count;
        native_legacy_frame_stats[n][1] = minx;
        native_legacy_frame_stats[n][2] = miny;
        native_legacy_frame_stats[n][3] = maxx;
        native_legacy_frame_stats[n][4] = maxy;
    }
    native_legacy_frame_count = n + 1u;
    if (n < 8u) {
        IOLog("cpday11-fb: frame %u kind %u: %llu lit pixels in (%llu,%llu)-(%llu,%llu)\n",
              n, kind, count, minx, miny, maxx, maxy);
    }
}

void native_legacy_frame_colors_observed(const uint32_t *colors, const uint64_t *counts,
                                         uint64_t other) {
    uint32_t n = native_legacy_frame_count;
    if (!n || n > 8u) {
        return;
    }
    n -= 1u;
    for (unsigned i = 0u; i < 4u; ++i) {
        native_legacy_frame_colors[n][i] = colors[i];
        native_legacy_frame_color_counts[n][i] = counts[i];
    }
    native_legacy_frame_color_other[n] = other;
}

void native_legacy_swap_stage(unsigned stage) {
    const uint64_t now = probeNowUs();
    uint32_t total = gSwapEventCount;
    if (stage == 0u) {
        SwapEvent &e = gSwapEvents[total % 64u];
        e = {now, 0u, 0u, total + 1u};
        gSwapEventCount = total + 1u;
        return;
    }
    uint32_t first = total > 64u ? total - 64u : 0u;
    for (uint32_t i = first; i < total; ++i) {
        SwapEvent &e = gSwapEvents[i % 64u];
        if (stage == 1u && !e.offered && !e.done) {
            e.offered = now;
            return;
        }
        if (stage == 2u && !e.done) {
            e.done = now;
            if (!e.offered) {
                e.offered = now;
            }
            return;
        }
    }
}

void native_legacy_vsync_observed(unsigned event, unsigned hz) {
    if (event < 6u) {
        gVsyncEvents[event] = gVsyncEvents[event] + 1u;
    }
    gVsyncHz = hz;
    if (uint64_t *ring = native_legacy_vsync_ring) {
        const uint32_t n = __atomic_fetch_add(&native_legacy_vsync_count, 1u, __ATOMIC_RELAXED);
        ring[n & 65535u] = (mach_absolute_time() << 3) | (event & 7u);
    }
}

void native_legacy_swap_validation_observed(bool accepted, unsigned reason, const void *request,
                                            const void *surface) {
    if (accepted) {
        native_legacy_swap_stage(0u);
        native_legacy_swap_accepted_count = native_legacy_swap_accepted_count + 1u;
    } else {
        native_legacy_swap_rejected_count = native_legacy_swap_rejected_count + 1u;
        recordRejectedSwap(reason, request, surface);
    }
    native_legacy_swap_validation_calls = native_legacy_swap_validation_calls + 1u;
    native_legacy_swap_validation_result = accepted ? 1u : 0u;
    native_legacy_swap_validation_reason = reason;
    native_legacy_swap_request = reinterpret_cast<uintptr_t>(request);
    native_legacy_swap_surface = reinterpret_cast<uintptr_t>(surface);
    native_legacy_swap_validation_checkpoint(accepted, reason, request, surface);
}

void native_legacy_copy_timing_observed(uint64_t ticks, uint64_t bytes) {
    native_legacy_copy_bytes_last = bytes;
    native_legacy_copy_bytes_sum = native_legacy_copy_bytes_sum + bytes;
    native_legacy_copy_n = native_legacy_copy_n + 1u;
    native_legacy_copy_last = ticks;
    native_legacy_copy_sum = native_legacy_copy_sum + ticks;
    if (ticks > native_legacy_copy_max) {
        native_legacy_copy_max = ticks;
    }
    if (native_legacy_copy_n <= 8u) {
        uint64_t frequency = 0u;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
        IOLog("cpday11-fb: copy %u: %llu bytes in %llu us\n",
              static_cast<unsigned>(native_legacy_copy_n), bytes,
              frequency ? (ticks * 1000000u) / frequency : 0u);
    }
}

__attribute__((noinline)) void native_legacy_transfer_observed(IOReturn status, const void *request,
                                                               uint64_t bytes) {
    native_legacy_transfer_calls = native_legacy_transfer_calls + 1u;
    if (status == kIOReturnSuccess) {
        native_legacy_swap_stage(2u);
    }
    native_legacy_transfer_status = status;
    native_legacy_transfer_request = reinterpret_cast<uintptr_t>(request);
    native_legacy_transfer_bytes = bytes;
    if (status != kIOReturnSuccess && &boot_progress_stage) {
        char message[120];
        snprintf(message, sizeof(message), "DISPLAY COPY FAILED status=%08x prepare=%u tries=%u",
                 static_cast<unsigned>(status), native_legacy_prepare_reason,
                 native_legacy_prepare_attempts);
        boot_progress_stage(message);
    }
}

// Pure CPU GOP scanout on MT6789: refuse GPU copy handoff so NativeLegacyDisplay
// always runs the CPU scanout copy (which enforces Alpha=0xFF for DISP_OVL0).
bool native_legacy_gpu_offer(void *display, IOMemoryDescriptor *memory, uint64_t stride,
                             uint32_t width, uint32_t height, uint32_t format) {
    (void)display;
    (void)memory;
    (void)stride;
    (void)width;
    (void)height;
    (void)format;
    return false;
}

void native_legacy_gpu_fallback_observed(int status) {
    native_legacy_gpu_last_status = static_cast<uint32_t>(status);
    native_legacy_gpu_fallbacks = native_legacy_gpu_fallbacks + 1u;
}

__attribute__((noinline)) void native_legacy_retirement_observed(IOService *display) {
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(display);
    uint64_t current = 0u, pending = 0u;
    uint32_t completed = 0u, presented = 0u, frames = 0u;
    memcpy(&current, bytes + 5472u, 8u);
    memcpy(&pending, bytes + 5480u, 8u);
    memcpy(&completed, bytes + 5820u, 4u);
    memcpy(&presented, bytes + 5824u, 4u);
    memcpy(&frames, bytes + 252u, 4u);
    native_legacy_retired_current = current;
    native_legacy_retired_pending = pending;
    native_legacy_retired_generation = completed;
    native_legacy_presented_generation = presented;
    native_legacy_retired_frames = frames;
    native_legacy_retirement_calls = native_legacy_retirement_calls + 1u;
}

void native_legacy_registration_observed(IOService *display) {
    native_legacy_registration_calls = native_legacy_registration_calls + 1u;
    OSSerialize *xml = OSSerialize::withCapacity(2048u);
    if (xml && display->serializeProperties(xml)) {
        unsigned size = xml->getLength();
        if (size >= sizeof(native_legacy_properties)) {
            size = sizeof(native_legacy_properties) - 1u;
        }
        memcpy(native_legacy_properties, xml->text(), size);
        native_legacy_properties[size] = 0;
        native_legacy_properties_length = size;
    }
    OSSafeReleaseNULL(xml);
}

void native_legacy_client_enter(task_t task, uint32_t type) {
    native_legacy_client_calls = native_legacy_client_calls + 1u;
    native_legacy_client_task = reinterpret_cast<uintptr_t>(task);
    native_legacy_client_type = type;
    native_legacy_client_pid = task ? proc_pid(static_cast<proc_t>(get_bsdtask_info(task))) : 0;
}

void native_legacy_client_observed(IOReturn status, IOUserClient *client) {
    native_legacy_client_status = status;
    native_legacy_client_object = reinterpret_cast<uintptr_t>(client);
    if (client) {
        strlcpy(native_legacy_client_class, client->getMetaClass()->getClassName(),
                sizeof(native_legacy_client_class));
    }
    native_legacy_client_checkpoint();
}

__attribute__((noinline)) bool native_legacy_gop_mapping_observed(
    IOService *object, IOMemoryMap *mapping, uint32_t width, uint32_t height) {
    if (reinterpret_cast<uintptr_t>(object) != native_legacy_object) {
        panic("NativeLegacyDisplay: wrong mapping owner");
    }
    native_legacy_gop_map = reinterpret_cast<uintptr_t>(mapping);
    native_legacy_gop_virtual = mapping->getVirtualAddress();
    native_legacy_gop_physical = mapping->getPhysicalAddress();
    native_legacy_gop_bytes = mapping->getLength();
    native_legacy_gop_width = width;
    native_legacy_gop_height = height;
    if (&boot_progress_pulse_anchor && !gDiagnosticAnchorMapping) {
        PE_Video anchorVideo = {};
        if (!PE_current_console(&anchorVideo) && anchorVideo.v_depth == 32u &&
            anchorVideo.v_rowBytes <= 65536u && anchorVideo.v_width == width &&
            anchorVideo.v_height == height &&
            anchorVideo.v_baseAddr == mapping->getPhysicalAddress() && !anchorVideo.v_rotate) {
            mapping->retain();
            if (boot_progress_pulse_anchor(mapping->getVirtualAddress(), mapping->getLength(),
                                           width, height,
                                           static_cast<unsigned>(anchorVideo.v_rowBytes))) {
                gDiagnosticAnchorMapping = mapping;
            } else {
                mapping->release();
            }
        }
    }
    native_legacy_gop_mapping_checkpoint();
    unsigned enabled = 0u;
    PE_parse_boot_argn("offline-legacy-unit-scale", &enabled, sizeof(enabled));
    if (!enabled) {
        return true;
    }
    native_legacy_unit_scale_calls = native_legacy_unit_scale_calls + 1u;
    native_legacy_unit_scale_status = 1;
    unsigned phase = 0u;
    PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
    PE_Video video = {};
    if (enabled < 1u || enabled > 3u || phase != 4u || gUnitScaleChosen ||
        PE_current_console(&video) || video.v_width != width || video.v_height != height ||
        video.v_rotate || mapping->getPhysicalAddress() != video.v_baseAddr) {
        return false;
    }
    gUnitScaleChosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!gUnitScaleChosen ||
        !publishOrMatchWord(gUnitScaleChosen, "display-scale", enabled, gUnitScaleAdded) ||
        !publishOrMatchWord(gUnitScaleChosen, "display-rotation",
                            static_cast<uint32_t>(video.v_rotate), gUnitRotationAdded)) {
        finishUnitScalePolicy(false);
        return false;
    }
    OSData *scale = OSDynamicCast(OSData, gUnitScaleChosen->getProperty("display-scale"));
    OSData *rotation = OSDynamicCast(OSData, gUnitScaleChosen->getProperty("display-rotation"));
    uint32_t actualScale = 0u, actualRotation = 0u;
    if (!scale || !rotation || scale->getLength() != 4u || rotation->getLength() != 4u) {
        finishUnitScalePolicy(false);
        return false;
    }
    memcpy(&actualScale, scale->getBytesNoCopy(), 4u);
    memcpy(&actualRotation, rotation->getBytesNoCopy(), 4u);
    native_legacy_chosen_scale = actualScale;
    native_legacy_chosen_rotation = actualRotation;
    native_legacy_unit_scale_status =
        (actualScale == enabled && actualRotation == video.v_rotate) ? 0 : 2;
    if (native_legacy_unit_scale_status != 0) {
        finishUnitScalePolicy(false);
        return false;
    }
    return true;
}

__attribute__((noreturn, noinline)) void native_legacy_backend_guard(
    unsigned slot, void *object, void *caller) {
    native_legacy_guard_slot = slot;
    native_legacy_guard_object = reinterpret_cast<uintptr_t>(object);
    native_legacy_guard_caller = reinterpret_cast<uintptr_t>(caller);
    panic("NativeLegacyDisplay(cpday11): leaf=%u caller=%llx stage=%u PM=%u swap=%u/%u "
          "copy=%08x bytes=%llu retire=%u handoff=%u/%u",
          slot, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(caller)),
          native_legacy_stage, native_legacy_pm_stage, native_legacy_swap_validation_result,
          native_legacy_swap_validation_reason, static_cast<unsigned>(native_legacy_transfer_status),
          native_legacy_transfer_bytes, native_legacy_retirement_calls,
          native_legacy_prepare_reason, native_legacy_prepare_attempts);
}

void native_legacy_display_probe(void) {
    if (__atomic_exchange_n(&gDisplayProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }
    native_legacy_stage = 1u;
    // Register NativeLegacyDisplay under kOSKextKernelIdentifier ("__kernel__")
    // while holding sKextLock (OSKextRegisterBoardClasses in 05-ilitek-touch-late-init.patch).
    const OSReturn regStatus = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &native_legacy_display_static_init);
    native_legacy_meta_status = static_cast<int>(regStatus);
    if (regStatus != kOSReturnSuccess) {
        native_legacy_display_checkpoint();
        return;
    }
    PE_Video video = {};
    native_legacy_stage = 2u;
    if (!validateConsoleVideo(&video)) {
        native_legacy_display_checkpoint();
        return;
    }
    IOService *display = native_legacy_display_allocate();
    native_legacy_object = reinterpret_cast<uintptr_t>(display);
    if (!display) {
        native_legacy_display_checkpoint();
        return;
    }
    native_legacy_object_size = display->getMetaClass()->getClassSize();
    native_legacy_parent_match =
        (display->metaCast("IOMobileFramebufferLegacy") &&
         display->metaCast("IOMobileFramebuffer") &&
         display->metaCast("IOService")) ? 1u : 0u;
    native_legacy_stage = 3u;
    native_legacy_init_result = display->init() ? 1u : 0u;
    unsigned phase = 1u;
    PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
    if (native_legacy_init_result && (phase == 2u || phase == 4u)) {
        // Hold until bsd_autoconf() publishes IOBSD so IOSurface can match.
        gPendingLegacyDisplay = display;
        return;
    }
    native_legacy_stage = 7u;
    display->release();
    native_legacy_released = 1u;
    native_legacy_stage = 8u;
    native_legacy_display_checkpoint();
}

void native_legacy_display_late_probe(void) {
    if (__atomic_exchange_n(&gLateProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }
    // Start board AppleKeyStoreState (aks=1) independently of display phase so
    // keybagd/securityd work in both headless Stage 6 and GUI Stage 7 boots.
    if (&native_keystore_probe) {
        native_keystore_probe();
    }
    // Start Tier-1 board drivers (disp_pwm0 Backlight + AppleARMBacklight for
    // CoreBrightness/libEDR, and MT6358 AUXADC/FGADC Battery) before display->start()
    // so backlight hooks are live immediately and both run in GUI & debug boots.
    if (&native_mtk_backlight_late_probe) {
        native_mtk_backlight_late_probe();
    }
    if (&native_mtk_battery_late_probe) {
        native_mtk_battery_late_probe();
    }
    // Start Tier-2 board drivers (MT6789 SCP RV55 Sensorhub + AFE/MT6358 Audio)
    // asynchronously after IOKitBSDInit() in both GUI & debug boots.
    if (&native_mtk_sensors_late_probe) {
        native_mtk_sensors_late_probe();
    }
    if (&native_mtk_audio_late_probe) {
        native_mtk_audio_late_probe();
    }
    IOService *display = gPendingLegacyDisplay;
    if (!display) {
        native_legacy_display_checkpoint();
        return;
    }
    gPendingLegacyDisplay = nullptr;

    native_legacy_surface_status =
        static_cast<int>(OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface"));
    OSDictionary *matching = OSDictionary::withCapacity(1u);
    {
        const OSObject *names[] = {
            OSString::withCString("IOCoreSurfaceRoot"),
            OSString::withCString("IOSurfaceRoot"),
        };
        OSArray *list = (names[0] && names[1]) ? OSArray::withObjects(names, 2u) : nullptr;
        if (!matching || !list || !matching->setObject(gIONameMatchKey, list)) {
            OSSafeReleaseNULL(matching);
        }
        OSSafeReleaseNULL(list);
        for (const OSObject *name : names) {
            if (name) {
                name->release();
            }
        }
    }
    IOService *surface = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    native_legacy_surface_found = surface ? 1u : 0u;
    OSSafeReleaseNULL(surface);
    OSSafeReleaseNULL(matching);

    PE_Video video = {};
    if (native_legacy_surface_status == 0 && native_legacy_surface_found &&
        validateConsoleVideo(&video)) {
        native_legacy_video_base = video.v_baseAddr;
        native_legacy_video_bytes = video.v_rowBytes * video.v_height;
        native_legacy_stage = 4u;

        IOService *nub = new IOService;
        native_legacy_nub = reinterpret_cast<uintptr_t>(nub);
        bool nubAttached = false;
        bool nubStarted = false;
        bool attached = false;
        bool started = false;
        IORegistryEntry *displayTreeParent = nullptr;
        bool dtAttached = false;
        IOService *parent = IOService::getResourceService();
        IODeviceMemory *memory =
            IODeviceMemory::withRange(video.v_baseAddr, video.v_rowBytes * video.v_height);
        OSArray *ranges = OSArray::withCapacity(1u);

        if (nub && memory && ranges && parent && nub->init()) {
            ranges->setObject(memory);
            nub->setDeviceMemory(ranges);
            nub->setName("NativeGOPFramebuffer");

            unsigned dotPitch = 0u;
            if (PE_parse_boot_argn("offline-legacy-dot-pitch", &dotPitch, sizeof(dotPitch)) &&
                dotPitch > 0u) {
                uint32_t dpi = static_cast<uint32_t>(dotPitch);
                if (OSData *pitch = OSData::withBytes(&dpi, sizeof(dpi))) {
                    nub->setProperty("dot-pitch", pitch);
                    pitch->release();
                }
            }

            nubAttached = nub->attach(parent);
            if (nubAttached) {
                nubStarted = nub->start(parent);
            }
            if (nubStarted) {
                unsigned phase = 0u;
                PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
                if (phase == 4u) {
                    displayTreeParent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
                    const char type[] = "display-subsystem";
                    OSData *data = OSData::withBytes(type, sizeof(type));
                    if (displayTreeParent && data && nub->setProperty("device_type", data)) {
                        nub->setName("gop-display", gIODTPlane);
                        dtAttached = nub->attachToParent(displayTreeParent, gIODTPlane);
                    }
                    OSSafeReleaseNULL(data);
                    native_legacy_dt_attached = dtAttached ? 1u : 0u;
                }
                SInt32 score = 0;
                native_legacy_probe_match =
                    ((phase != 4u || dtAttached) && display->probe(nub, &score) == display) ? 1u : 0u;
                if (native_legacy_probe_match) {
                    attached = display->attach(nub);
                }
                if (attached) {
                    native_legacy_stage = 5u;
                    started = display->start(nub);
                    native_legacy_start_result = started ? 1u : 0u;
                }
                if (started && phase == 4u) {
                    native_legacy_active_display = display;
                    native_legacy_active_nub = nub;
                    native_legacy_stage = 10u;
                    finishUnitScalePolicy(true);
                    OSSafeReleaseNULL(ranges);
                    OSSafeReleaseNULL(memory);
                    OSSafeReleaseNULL(displayTreeParent);
                    native_legacy_display_checkpoint();
                    return;
                }
            }
        }
        native_legacy_stage = 6u;
        finishUnitScalePolicy(false);
        if (started) {
            display->stop(nub);
        }
        if (attached) {
            display->detach(nub);
        }
        if (dtAttached) {
            nub->detachFromParent(displayTreeParent, gIODTPlane);
        }
        if (nubStarted) {
            nub->stop(parent);
        }
        if (nubAttached) {
            nub->detach(parent);
        }
        OSSafeReleaseNULL(ranges);
        OSSafeReleaseNULL(memory);
        OSSafeReleaseNULL(nub);
        OSSafeReleaseNULL(displayTreeParent);
    }

    native_legacy_stage = 7u;
    display->release();
    native_legacy_released = 1u;
    native_legacy_stage = 8u;
    native_legacy_display_checkpoint();
}

void cpday11_wait_display_ready(uint32_t timeout_ms) {
    unsigned enabled = 0u;
    if (!PE_parse_boot_argn("offline-legacy-register", &enabled, sizeof(enabled)) || enabled != 1u) {
        return;
    }
    if (!timeout_ms) {
        timeout_ms = 3000u;
    }
    for (uint32_t elapsed = 0u; elapsed < timeout_ms; elapsed += 10u) {
        const uint32_t st = __atomic_load_n(&native_legacy_stage, __ATOMIC_ACQUIRE);
        if (st >= 8u) {
            return;
        }
        IOSleep(10);
    }
}

}  // extern "C"
