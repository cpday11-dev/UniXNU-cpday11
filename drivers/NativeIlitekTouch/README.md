# NativeIlitekTouch (Coolpad CPDAY11 — IL79505A TDDI v3)

Stage 7 `IOHIDDevice` touchscreen driver for the Coolpad CPDAY11 (`MT6789`)
Ilitek `IL79505A` TDDI v3 touch panel (`720x1158`, 10-point multi-touch).

## Hardware Map (verified from `nura/mtk_g99-mainline`)
- **I2C0 (`mt_i2c_regs_v3`)**: `0x11E00000` (`0x1000`), `400 kHz`, `GPIO130=SCL0`/`GPIO131=SDA0`
- **APDMA I2C0 Channel**: `0x10217080` (`0x80`, 36-bit physical addressing for single-transaction 72-byte reads)
- **Clock Gates**: `imp_iic_wrap_w @ 0x11E02000` (`CG_CLR 0xE04` bit 0) + `infracfg_ao @ 0x10001000` (`IFRAO0 0x84` bit 11, `IFRAO5 0xD4` bit 31)
- **Slave Address**: `0x41` (7-bit)
- **INT GPIO**: `GPIO9` (`pio @ 0x10005000` `DIN0 0x0200` bit 9, active-low)
- **Reset GPIO**: `GPIO152` (never toggled on probe so the live DSI panel & panel-flash TDDI firmware remain undisturbed)

## Files
- `IlitekProtocol.h`: Pure-C `0x5B` (72 B) / `0x5A` (43 B) decoder, two's-complement checksum, `TP_INFO`/`PANEL_INFO` parsers, `trans_xy` scaling, 10-slot contact tracker with explicit lift & error-release synthesis, and 10-finger USB HID Digitizer Touch Screen report descriptor (`720x1158`).
- `MtkI2cV3.h`: Polled `mt_i2c_regs_v3` + 36-bit APDMA controller & read-only `GPIO9` INT helper.
- `OriginalHidDeviceABI.h`: Exact iPadOS 17.7.11 (`21H461`) 207-slot `IOHIDDevice` (`sizeof == 0xD0`) abstract class declaration matching `UniXNU/scripts/build-sheng-hid-input.py`.
- `NativeIlitekTouch.cpp`: IOKit `IOHIDDevice` implementation (125 Hz workloop timer + optional `GPIO9` INT gating).
- `Test/ilitek-protocol.cpp`: Host ASan/UBSan unit tests.
- `../../scripts/build-native-ilitek-touch.py`: Replays `IOPlatformExpert.cpo.json` to compile & archive `libNativeIlitekTouch.a` (`arm64-apple-ios17.0`, `-Wall -Wextra -Werror`).

## Boot Arguments
- `ilitek-touch=0`: disable driver completely (default: `1`)
- `ilitek-poll-ms=N`: workloop poll interval in ms (`4..50`, default `8`)
- `ilitek-int-gate=0`: poll I2C unconditionally even when `GPIO9` is high (default `1`)
- `ilitek-query-info=0`: skip `TP_INFO`/`PANEL_INFO` queries on probe (default `1`)
