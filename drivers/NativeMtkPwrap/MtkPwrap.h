// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Shared MT6789 PMIC Wrapper (pwrap@10026000, SWINF2 ARB) C ABI for
// Coolpad CPDAY11 kernel drivers (NativeMtkRtc, NativeMtkBattery,
// NativeIlitekTouch buttons).
//
// Thread-safe and early-boot/IRQ-safe via IOSimpleLock. Safe on QEMU
// (returns false from mtk_pwrap_available() without hanging when
// INIT_DONE2 != 1 or MMIO reads 0xFFFFFFFF).

#ifndef CP_DAY11_MTK_PWRAP_H
#define CP_DAY11_MTK_PWRAP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Returns true if MT6789 pwrap@10026000 is mapped and INIT_DONE2 == 1.
// Lazily maps the MMIO window once on first call; never blocks on absent HW.
bool mtk_pwrap_available(void);

// Reads a 16-bit MT6358/MT6366 PMIC register through SWINF2.
// Returns true on success and stores the 16-bit value in *out_val.
bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val);

// Writes a 16-bit MT6358/MT6366 PMIC register through SWINF2.
// Returns true on success.
bool mtk_pwrap_write16(uint16_t reg, uint16_t val);

// Diagnostic telemetry:
// [0] INIT_DONE2 read at probe        [1] initial WACS2_STA read at probe
// [2] state (0=uninit, 2=ready, 3=no) [3] read16 ok count
// [4] read16 error count              [5] write16 ok count
// [6] write16 error count             [7] last failure ((wr<<31)|(fsm<<16)|reg)
extern volatile uint32_t native_mtk_pwrap_stats[8];

#ifdef __cplusplus
}
#endif

#endif  // CP_DAY11_MTK_PWRAP_H
