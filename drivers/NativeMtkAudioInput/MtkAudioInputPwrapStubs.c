/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Weak fallback stubs for the shared MediaTek PMIC Wrapper C ABI.
 * When libNativeMtkPwrap.a is linked into the kernel, its strong definitions
 * silently override all three symbols with zero duplicate-symbol errors.
 */
#include <stdbool.h>
#include <stdint.h>

__attribute__((weak)) bool
mtk_pwrap_available(void)
{
    return false;
}

__attribute__((weak)) bool
mtk_pwrap_read16(uint16_t reg, uint16_t *out_val)
{
    (void)reg;
    if (out_val != (uint16_t *)0) {
        *out_val = 0U;
    }
    return false;
}

__attribute__((weak)) bool
mtk_pwrap_write16(uint16_t reg, uint16_t val)
{
    (void)reg;
    (void)val;
    return false;
}
