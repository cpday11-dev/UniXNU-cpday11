# NativeIlitekTouch (Coolpad CPDAY11 — IL79505A TDDI v3)

Stage 7 `IOHIDDevice` touchscreen driver for the Coolpad CPDAY11 (`MT6789`)
Ilitek `IL79505A` TDDI v3 touch panel (`720x1158`, 10-point multi-touch).

## Hardware Map (verified from `nura/mtk_g99-mainline`)
- **I2C0 (`mt_i2c_regs_v3`)**: `0x11E00000` (`0x1000`), `400 kHz`, `GPIO130=SCL0`/`GPIO131=SDA0`
- **APDMA I2C0 Channel**: `0x10217080` (`0x80`, 36-bit physical addressing for single-transaction 72-byte reads)
- **Clock Gates**: `topckgen @ 0x10000000` (`CLK_CFG_10_CLR 0xB8` b15 + `CLK_CFG_UPDATE1 0x08` b10), `infracfg_ao @ 0x10001000` (`IFRAO0 0x84` b11 `I2C_PSEUDO` + b12 `APDMA_PSEUDO`, `IFRAO5 0xD4` b31 `AP_DMA`), and `imp_iic_wrap_w @ 0x11E02000` (`CG_CLR 0xE04` b0)
- **Slave Address**: `0x41` (7-bit)
- **INT GPIO**: `GPIO9` (`pio @ 0x10005000` `DIN0 0x0200` bit 9, falling-edge pulsed)
- **Reset GPIO**: `GPIO152` (never toggled on probe so the live DSI panel & panel-flash TDDI firmware remain undisturbed)

## Files
- `IlitekProtocol.h`: Pure-C `0x5B` (72 B) / `0x5A` (43 B) decoder, two's-complement checksum, `TP_INFO`/`PANEL_INFO` parsers (keeping `displayWidth/Height` pinned to `720x1158`), `trans_xy` scaling, 10-slot contact tracker with explicit lift & error-release synthesis, and 10-finger USB HID Digitizer Touch Screen report descriptor (`720x1158`, Input-only).
- `MtkI2cV3.h`: Polled `mt_i2c_regs_v3` + 36-bit APDMA controller (`I2C_RS_MUL_TRIG`), `topckgen`/`infracfg_ao`/`imp_iic_wrap_w` clock ungating, exact Linux `mtk_i2c_set_speed()` 400 kHz fallback timing by `CLK_CFG_10[9:8]`, and read-only `GPIO9` INT helper.
- `OriginalHidDeviceABI.h`: Exact iPadOS 17.7.11 (`21H461`) 207-slot `IOHIDDevice` (`sizeof == 0xD0`) abstract class declaration matching `UniXNU/scripts/build-sheng-hid-input.py`.
- `NativeIlitekTouch.cpp`: IOKit `IOHIDDevice` implementation (125 Hz workloop timer, workloop-serialized `stop()`, `extern "C" native_ilitek_touch_allocate()`).
- `Test/ilitek-protocol.cpp`: Host ASan/UBSan unit tests (protocol, tracker, descriptor, MT6789 I2C clock/timing).
- `../../scripts/build-native-ilitek-touch.py`: Replays `IOPlatformExpert.cpo.json` to compile (`arm64-apple-ios17.0`, `-Wall -Wextra -Werror`), strips `__DATA,__mod_init_func` and globalizes `__GLOBAL__sub_I_NativeIlitekTouch.cpp` into `NativeIlitekTouch.late.o`, and archives `libNativeIlitekTouch.a`.

## Boot Arguments
- `ilitek-touch=0`: disable driver completely (default: `1`)
- `ilitek-poll-ms=N`: workloop poll interval in ms (`4..50`, default `8`)
- `ilitek-int-gate=1`: optional GPIO9 low-level gate before I2C reads (default `0` so falling-edge tap pulses are never missed)
- `ilitek-query-info=0`: skip `TP_INFO`/`PANEL_INFO` queries on probe (default `1`)
