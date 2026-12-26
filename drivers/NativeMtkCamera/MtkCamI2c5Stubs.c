/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Weak fallback stubs for NativeMtkCharger's serialized I2C5 bus API.
 * Overridden automatically by libNativeMtkCharger.a strong symbols during
 * joint kernel link so NativeMtkCamera never races UPM6922@0x6B or UPM7610@0x60
 * on shared I2C5 (0x11017000). */
#include <stdbool.h>
#include <stdint.h>

__attribute__((weak)) bool mtk_charger_available(void) {
    return false;
}

__attribute__((weak)) int mtk_i2c5_read_reg8(uint8_t addr7, uint8_t reg, uint8_t *out) {
    (void)addr7;
    (void)reg;
    (void)out;
    return -19;
}

__attribute__((weak)) int mtk_i2c5_write_reg8(uint8_t addr7, uint8_t reg, uint8_t val) {
    (void)addr7;
    (void)reg;
    (void)val;
    return -19;
}
