// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Coolpad CPDAY11 (MT6789) Stage 7 AppleKeyStoreState board glue.
//
// Implements the 6 required board C symbols imported by
// UniXNU/drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp plus optional
// telemetry/keybag hooks and the deferred late startup entry point
// native_keystore_probe(), which registers AppleKeyStore / AppleKeyStoreUserClient
// under kOSKextKernelIdentifier ("__kernel__") via OSKextRegisterBoardClasses()
// (preserving XNU's sKextLock -> OSMetaClass lock ordering) and starts
// native_keyevents_allocate() under IOResources.
//
// Zero static constructors (__DATA,__mod_init_func), zero Qualcomm/sheng deps.

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSKext.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST) && __has_include("NativeKeyStoreIdentityFile.h")
#include "NativeKeyStoreIdentityFile.h"
#define CPDAY11_HAVE_AKS_IDENTITY_FILE 1
#endif

#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST) && __has_include("NativeKeyStoreKeybagFile.h")
#include "NativeKeyStoreKeybagFile.h"
#define CPDAY11_HAVE_AKS_KEYBAG_FILE 1
#endif

extern "C" {
extern int proc_selfpid(void);
extern int cpday11_xnu_copyin(uint64_t uaddr, void *kaddr, size_t len) __asm__("_copyin");
extern void native_keyevents_static_init(void)
    __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
extern IOService *native_keyevents_allocate(void);
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern int32_t native_aks_keybag_load_slots(const uint8_t *slot0, const uint8_t *slot1);

#if defined(CPDAY11_HAVE_AKS_IDENTITY_FILE) || defined(CPDAY11_HAVE_AKS_KEYBAG_FILE)
extern volatile dev_t native_owner_data_device __attribute__((weak_import));
extern volatile int native_owner_data_stage __attribute__((weak_import));
extern volatile int native_owner_data_status __attribute__((weak_import));
#endif
}

namespace {

constexpr unsigned kAksDiagSelectors = 192u;
constexpr unsigned kAksDiagRing = 32u;

struct AksRingEntry {
    volatile uint32_t seq;
    volatile int32_t pid;
    volatile uint32_t selector;
    volatile uint32_t in_count;
    volatile int32_t in0_i32;
    volatile int32_t rc;
};

volatile uint32_t gKeystoreProbeOnce = 0u;

#ifdef CPDAY11_HAVE_AKS_KEYBAG_FILE
IOLock *volatile gKeybagLock = nullptr;

IOLock *keybagLockGet(void) {
    IOLock *lk = __atomic_load_n(&gKeybagLock, __ATOMIC_ACQUIRE);
    if (!lk) {
        IOLock *created = IOLockAlloc();
        if (!created) {
            return nullptr;
        }
        IOLock *expected = nullptr;
        if (__atomic_compare_exchange_n(&gKeybagLock, &expected, created, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            lk = created;
        } else {
            IOLockFree(created);
            lk = expected;
        }
    }
    return lk;
}

bool keybagDataReady(void) {
    return &native_owner_data_device && &native_owner_data_stage && &native_owner_data_status &&
           native_owner_data_stage >= 4 && native_owner_data_status == 0 &&
           native_owner_data_device != NODEV;
}
#endif

}  // namespace

extern "C" {

volatile uint32_t native_keyevents_stage = 0u;
volatile uint32_t native_keyevents_refused_opens = 0u;
volatile int native_keyevents_status = -1;
volatile uint64_t native_keyevents_service = 0u;

volatile uint32_t native_aks_opens = 0u;
volatile uint32_t native_aks_calls = 0u;
volatile uint32_t native_aks_overflow_calls = 0u;
volatile uint32_t native_aks_last_overflow_sel = 0u;
volatile uint32_t native_aks_sel_count[kAksDiagSelectors];
volatile int32_t native_aks_sel_rc[kAksDiagSelectors];
volatile uint32_t native_aks_ring_seq = 0u;
AksRingEntry native_aks_ring[kAksDiagRing];

// --- Required 6 strong board C symbols for NativeKeyStoreEvents.cpp ---

void native_keyevents_open_refused(void) {
    __atomic_add_fetch(&native_keyevents_refused_opens, 1u, __ATOMIC_RELAXED);
}

bool native_aks_state_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 0u;
        cached = (PE_parse_boot_argn("aks", &value, sizeof(value)) && value == 1u) ? 1 : 0;
    }
    return cached == 1;
}

// MobileKeyBag lock state (default 3 = "no passcode" on iPadOS; 0 = unlocked;
// override via aks-sls=<0..7>).
uint32_t native_aks_lock_state(void) {
    static int cached = -1;
    if (cached < 0) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        unsigned value = 0u;
#else
        unsigned value = 3u;
#endif
        unsigned parsed = 0u;
        if (PE_parse_boot_argn("aks-sls", &parsed, sizeof(parsed)) && parsed <= 7u) {
            value = parsed;
        }
        cached = static_cast<int>(value);
    }
    return static_cast<uint32_t>(cached);
}

// Software wrapping identity: optional persistent /private/var/.unixnu-aks-identity-v1
// when aks-data-identity=1|2 and Data is mounted; otherwise /chosen/unique-chip-id
// (required in board.toml).
size_t native_aks_device_id(uint8_t *out, size_t capacity) {
    if (!out || capacity < 8u) {
        return 0u;
    }
#ifdef CPDAY11_HAVE_AKS_IDENTITY_FILE
    static uint8_t cachedFileId[unixnu::aks_identity::kIdentityBytes];
    static bool cachedFileValid = false;
    unsigned fileMode = 0u;
    if (capacity >= unixnu::aks_identity::kIdentityBytes &&
        PE_parse_boot_argn("aks-data-identity", &fileMode, sizeof(fileMode)) && fileMode >= 1u) {
        if (!cachedFileValid && &native_owner_data_device && &native_owner_data_stage &&
            &native_owner_data_status && native_owner_data_stage >= 4 &&
            native_owner_data_status == 0 && native_owner_data_device != NODEV) {
            uint8_t loaded[unixnu::aks_identity::kIdentityBytes] = {};
            if (unixnu::aks_identity::loadOrCreateDataIdentity(
                    native_owner_data_device, loaded, fileMode >= 2u) == 0) {
                memcpy(cachedFileId, loaded, sizeof(cachedFileId));
                cachedFileValid = true;
            }
        }
        if (cachedFileValid) {
            memcpy(out, cachedFileId, sizeof(cachedFileId));
            return sizeof(cachedFileId);
        }
    }
#endif
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    size_t n = 0u;
    if (id && id->getLength() >= 8u && id->getLength() <= capacity) {
        const uint8_t *bytes = static_cast<const uint8_t *>(id->getBytesNoCopy());
        bool nonzero = false;
        for (unsigned i = 0u; i < id->getLength(); ++i) {
            out[i] = bytes[i];
            nonzero |= (bytes[i] != 0u);
        }
        if (nonzero) {
            n = id->getLength();
        }
    }
    if (chosen) {
        chosen->release();
    }
    return n;
}

// --- Optional NativeKeyStoreEvents.cpp board policy & keybag callbacks ---

int native_aks_per_user_not_found(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0u;
        if (PE_parse_boot_argn("aks-user-notfound", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

int native_aks_soft_screen_lock(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0u;
        if (PE_parse_boot_argn("aks-screen-lock", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

int native_aks_ref_key_enabled(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 1;
        unsigned value = 0u;
        if (PE_parse_boot_argn("aks-refkey", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

int native_aks_keybag_enabled(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0u;
        if (PE_parse_boot_argn("aks-keybag", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

int native_aks_passcode_reset(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0u;
        if (PE_parse_boot_argn("passcode-reset", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

#ifdef CPDAY11_HAVE_AKS_KEYBAG_FILE
void native_aks_keybag_lock(void) {
    if (IOLock *lk = keybagLockGet()) {
        IOLockLock(lk);
    }
}

void native_aks_keybag_unlock(void) {
    if (IOLock *lk = __atomic_load_n(&gKeybagLock, __ATOMIC_ACQUIRE)) {
        IOLockUnlock(lk);
    }
}

int native_aks_keybag_copyin(uint64_t uaddr, void *dst, size_t len) {
    if (!dst || len == 0u) {
        return 0;
    }
    return cpday11_xnu_copyin(uaddr, dst, len);
}

uint64_t native_aks_keybag_now_seconds(void) {
    clock_sec_t sec = 0;
    clock_nsec_t nsec = 0;
    clock_get_system_nanotime(&sec, &nsec);
    return static_cast<uint64_t>(sec);
}

void *native_aks_keybag_alloc_scratch(size_t bytes) {
    if (!bytes || bytes > (32u * 1024u * 1024u)) {
        return nullptr;
    }
    return IOMallocData(bytes);
}

void native_aks_keybag_free_scratch(void *ptr, size_t bytes) {
    if (!ptr) {
        return;
    }
    if (bytes) {
        volatile uint8_t *p = static_cast<volatile uint8_t *>(ptr);
        for (size_t i = 0u; i < bytes; ++i) {
            p[i] = 0u;
        }
    }
    IOFreeData(ptr, bytes);
}

bool native_aks_keybag_write_slot(uint32_t slotIndex, const uint8_t slotData[4096]) {
    if (!keybagDataReady() || !slotData || slotIndex > 1u) {
        return false;
    }
    return unixnu::aks_keybag_file::writeSlot(native_owner_data_device, slotIndex, slotData) == 0;
}

static void cpday11KeybagTryLoad(void) {
    static volatile uint32_t gKeybagLoaded = 0u;
    if (__atomic_load_n(&gKeybagLoaded, __ATOMIC_ACQUIRE) != 0u) {
        return;
    }
    if (native_aks_keybag_enabled() <= 0 || !keybagDataReady()) {
        return;
    }
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&gKeybagLoaded, &expected, 1u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return;
    }
    constexpr size_t kDual = unixnu::aks_keybag::kDualSlotBytes;
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(kDual));
    if (!buf) {
        __atomic_store_n(&gKeybagLoaded, 0u, __ATOMIC_RELEASE);
        return;
    }
    memset(buf, 0, kDual);
    int err = unixnu::aks_keybag_file::loadDualSlots(native_owner_data_device, buf);
    if (err == 0 || err == ENOENT) {
        (void)native_aks_keybag_load_slots(buf, buf + unixnu::aks_keybag::kSlotSize);
    } else {
        __atomic_store_n(&gKeybagLoaded, 2u, __ATOMIC_RELEASE);
    }
    native_aks_keybag_free_scratch(buf, kDual);
}
#endif

void native_aks_opened(void) {
    __atomic_add_fetch(&native_aks_opens, 1u, __ATOMIC_RELAXED);
#ifdef CPDAY11_HAVE_AKS_KEYBAG_FILE
    cpday11KeybagTryLoad();
#endif
}

void native_aks_call(uint32_t selector, int32_t result) {
    __atomic_add_fetch(&native_aks_calls, 1u, __ATOMIC_RELAXED);
    if (selector < kAksDiagSelectors) {
        __atomic_add_fetch(&native_aks_sel_count[selector], 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&native_aks_sel_rc[selector], result, __ATOMIC_RELAXED);
    } else {
        __atomic_add_fetch(&native_aks_overflow_calls, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&native_aks_last_overflow_sel, selector, __ATOMIC_RELAXED);
    }
}

void native_aks_call_detail(uint32_t selector, uint32_t scalar_in_count, uint64_t scalar_in0,
                            int32_t result) {
    int32_t bag = 0;
    if (scalar_in_count >= 1u) {
        uint32_t low = static_cast<uint32_t>(scalar_in0);
        memcpy(&bag, &low, sizeof(bag));
    }
    if (selector != 10u && selector != 11u) {
        const uint32_t seq = __atomic_add_fetch(&native_aks_ring_seq, 1u, __ATOMIC_RELAXED);
        AksRingEntry *slot = &native_aks_ring[(seq - 1u) & (kAksDiagRing - 1u)];
        __atomic_store_n(&slot->seq, 0u, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQ_REL);
        __atomic_store_n(&slot->pid, proc_selfpid(), __ATOMIC_RELAXED);
        __atomic_store_n(&slot->selector, selector, __ATOMIC_RELAXED);
        __atomic_store_n(&slot->in_count, scalar_in_count, __ATOMIC_RELAXED);
        __atomic_store_n(&slot->in0_i32, scalar_in_count ? bag : 0, __ATOMIC_RELAXED);
        __atomic_store_n(&slot->rc, result, __ATOMIC_RELAXED);
        __atomic_store_n(&slot->seq, seq, __ATOMIC_RELEASE);
    }
}

// --- Late initializer: registers AppleKeyStore + AppleKeyStoreUserClient and starts service ---

void native_keystore_probe(void) {
    unsigned keyEventsArg = 0u;
    unsigned originalKeystoreArg = 0u;
    const bool aksEnabled = native_aks_state_enabled();
    const bool eventsEnabled =
        PE_parse_boot_argn("offline-key-events", &keyEventsArg, sizeof(keyEventsArg)) &&
        keyEventsArg == 1u;
    PE_parse_boot_argn("offline-keystore", &originalKeystoreArg, sizeof(originalKeystoreArg));
    if ((!aksEnabled && !eventsEnabled) || originalKeystoreArg != 0u) {
        return;
    }
    if (__atomic_exchange_n(&gKeystoreProbeOnce, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }

    native_keyevents_stage = 1u;
    native_keyevents_status = kIOReturnNotPermitted;

    const OSSymbol *name = OSSymbol::withCString("AppleKeyStore");
    const bool absent = name && !OSMetaClass::getMetaClassWithName(name);
    OSSafeReleaseNULL(name);
    if (!absent) {
        IOLog("AksGlue(cpday11): AppleKeyStore class already registered\n");
        return;
    }

    IOService *provider = IOService::getResourceService();
    if (!provider) {
        native_keyevents_status = kIOReturnNoDevice;
        return;
    }

    // Register AppleKeyStore & AppleKeyStoreUserClient under kOSKextKernelIdentifier
    // ("__kernel__") while holding sKextLock (OSKextRegisterBoardClasses).
    const OSReturn regRc = OSKextRegisterBoardClasses(
        kOSKextKernelIdentifier,
        &native_keyevents_static_init);
    native_keyevents_status = static_cast<int>(regRc);
    if (regRc != kOSReturnSuccess) {
        IOLog("AksGlue(cpday11): deferred metaclass registration failed (0x%x)\n",
              static_cast<unsigned>(regRc));
        return;
    }

    native_keyevents_stage = 2u;
    IOService *service = native_keyevents_allocate();
    const bool initialized = service && service->init();
    const bool attached = initialized && service->attach(provider);
    const bool started = attached && service->start(provider);
    if (!started) {
        if (attached) {
            service->detach(provider);
        }
        OSSafeReleaseNULL(service);
        native_keyevents_status = kIOReturnError;
        IOLog("AksGlue(cpday11): failed to start AppleKeyStore service\n");
        return;
    }

    native_keyevents_service = reinterpret_cast<uintptr_t>(service);
    native_keyevents_status = kIOReturnSuccess;
    native_keyevents_stage = 3u;
    IOLog("AksGlue(cpday11): AppleKeyStore started (aks=%u sls=%u)\n",
          aksEnabled ? 1u : 0u, native_aks_lock_state());
}

}  // extern "C"
