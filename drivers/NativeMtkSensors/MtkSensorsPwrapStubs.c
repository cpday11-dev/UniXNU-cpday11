/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Weak default fallback hooks for NativeMtkPwrap (PMIC wrapper).
 *
 * Allows libNativeMtkSensors.a to pass standalone symbol audits against XNU
 * mach.a with 0 unexpected unresolved symbols, while libNativeMtkPwrap.a's
 * strong external definitions automatically override these stubs at kernel link.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

__attribute__((weak))
bool
mtk_pwrap_available(void)
{
    return false;
}

__attribute__((weak))
bool
mtk_pwrap_read16(uint16_t reg, uint16_t *out_val)
{
    (void)reg;
    if (out_val != NULL) {
        *out_val = 0U;
    }
    return false;
}

__attribute__((weak))
bool
mtk_pwrap_write16(uint16_t reg, uint16_t val)
{
    (void)reg;
    (void)val;
    return false;
}
