/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Weak fallback stubs for optional Stage 9B peer hooks consumed by
 * NativeMtkBattery:
 *   - mtk_charger_available / mtk_charger_get_status (strong defs in libNativeMtkCharger.a)
 *   - mtk_typec_available   / mtk_typec_get_state    (strong defs in libNativeMtkTypec.a)
 *
 * Linking libNativeMtkBattery.a standalone resolves cleanly with VCDT fallback;
 * linking jointly with libNativeMtkCharger.a / libNativeMtkTypec.a overrides
 * these weak symbols with the strong hardware implementations.
 */

#include "MtkBatteryPeerAbi.h"

#include <stddef.h>

static void zero_bytes(void *dst, size_t len) {
    unsigned char *p = (unsigned char *)dst;
    for (size_t i = 0u; i < len; ++i) {
        p[i] = 0u;
    }
}

__attribute__((weak))
bool mtk_charger_available(void) {
    return false;
}

__attribute__((weak))
bool mtk_charger_get_status(MtkBattPeerChargerStatus *out) {
    if (out) {
        zero_bytes(out, sizeof(*out));
    }
    return false;
}

__attribute__((weak))
bool mtk_typec_available(void) {
    return false;
}

__attribute__((weak))
bool mtk_typec_get_state(MtkBattPeerTypecState *out) {
    if (out) {
        zero_bytes(out, sizeof(*out));
    }
    return false;
}
