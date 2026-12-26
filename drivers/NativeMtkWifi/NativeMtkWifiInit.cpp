// SPDX-License-Identifier: BSD-2-Clause-Patent
// Zero-ctor deferred entry point for Coolpad CPDAY11 NativeMtkWifi.
// Must contain ZERO __DATA,__mod_init_func entries: invoked after IOKitBSDInit()
// so BSD networking (ifnet_allocate_extended / bpf_attach / kev_post_msg) and
// prelinked IONetworkingFamily are already initialized.
#include "MtkConnsys.h"
#include "MtkWifiHw.h"

#include <IOKit/IOLib.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

extern "C" {
extern uint64_t gPhysBase;
extern uint64_t gPhysSize;
extern volatile int32_t native_mtk_wifi_stats[10];
extern void native_mtk_wifi_static_init(void)
    __asm__("__GLOBAL__sub_I_NativeMtkWifi.cpp");
extern OSReturn OSKextRegisterBoardClasses(const char *kmodName, void (*initFn)(void));
extern void native_mtk_wifi_probe_entry(void);
void native_mtk_wifi_late_probe(void);

volatile int native_mtk_wifi_meta_status = -1;
}

static volatile uint32_t gWifiLateProbeOnce = 0U;

extern "C" void native_mtk_wifi_late_probe(void) {
    uint32_t enabled = 1U;
    PE_parse_boot_argn("mtk-wifi", &enabled, sizeof(enabled));
    if (enabled == 0U) {
        native_mtk_wifi_stats[0] = 1;
        IOLog("NativeMtkWifi: disabled by boot-arg mtk-wifi=0\n");
        return;
    }

    if (!mtk_connsys_range_disjoint_from_ram(MTK_WIFI_EMI_POOL_PHYS, MTK_WIFI_EMI_POOL_SIZE,
                                             gPhysBase, gPhysSize) ||
        !mtk_connsys_available()) {
        native_mtk_wifi_stats[0] = 2;
        IOLog("NativeMtkWifi: MT6789 CONNSYS/Wi-Fi EMI unavailable (QEMU/non-MT6789); skipping\n");
        return;
    }

    if (__atomic_exchange_n(&gWifiLateProbeOnce, 1U, __ATOMIC_ACQ_REL) == 0U) {
        const OSReturn rc = OSKextRegisterBoardClasses(
            kOSKextKernelIdentifier, &native_mtk_wifi_static_init);
        native_mtk_wifi_meta_status = static_cast<int>(rc);
        if (rc != kOSReturnSuccess) {
            IOLog("NativeMtkWifi: OSKextRegisterBoardClasses failed (0x%08x)\n",
                  static_cast<unsigned>(rc));
            return;
        }
    }
    native_mtk_wifi_probe_entry();
}
