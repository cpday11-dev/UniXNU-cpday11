// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Weak fallback stubs for cross-driver C ABI hooks used by NativeMtkTypec:
//   - mtk_i2c5_read_reg8 / mtk_i2c5_write_reg8 (strong defs in libNativeMtkCharger.a)
//   - mtk_charger_set_input_limit_ma / mtk_charger_set_otg_vbus (strong defs in libNativeMtkCharger.a)
//   - native_mtk_usb_vbus (strong def in libNativeMtkUsb.a)
//
// Linking NativeMtkTypec standalone resolves cleanly without pulling peers;
// linking jointly with libNativeMtkCharger.a / libNativeMtkUsb.a overrides
// these weak symbols with the strong serialized implementations.

#include <stdbool.h>
#include <stdint.h>

__attribute__((weak))
int mtk_i2c5_read_reg8(uint8_t addr7, uint8_t reg, uint8_t *out) {
    (void)addr7;
    (void)reg;
    if (out) {
        *out = 0xFFu;
    }
    return -1;
}

__attribute__((weak))
int mtk_i2c5_write_reg8(uint8_t addr7, uint8_t reg, uint8_t val) {
    (void)addr7;
    (void)reg;
    (void)val;
    return -1;
}

__attribute__((weak))
int mtk_charger_set_input_limit_ma(uint32_t ma) {
    (void)ma;
    return -1;
}

__attribute__((weak))
int mtk_charger_set_otg_vbus(bool enable) {
    (void)enable;
    return -1;
}

__attribute__((weak))
void native_mtk_usb_vbus(int connected) {
    (void)connected;
}
