# NativeMtkTypec — MT6789 `UPM7610` Type-C / USB-PD TCPCi Driver

Native UniXNU (iPadOS 17.7.11 / `21H461` `arm64`) USB Type-C / USB-PD 2.0/3.0
port controller driver for Coolpad CPDAY11 (MediaTek MT6789 / Helio G99).

## Hardware Baseline

Verified against `nura/mtk_g99-mainline/drivers/usb/typec/tcpm/{tcpci_upm7610.c,tcpci.c}`,
`nura/mtk_g99-mainline/arch/arm64/boot/dts/mediatek/mt6789-coolpad-cpday11.dts:1042`,
and `nura/hw_dump/stock_dtbo.dts:1066`:

- **IC**: Unisemipower **`UPM7610`** TCPCi-compliant Type-C / USB-PD controller
  - I2C bus: `i2c5@11017000`, 7-bit address **`0x60`**
  - IDs: `VID = 0x362F`, `PID = 0x7610`, `DID = 0x0100`
  - IRQ: **`GPIO69`** (`0x45`, active-low, input + pull-up preconfigured by LK
    in `iocfg_bl`; sensed read-only via `pio@10005000` `DIN2` bit 5 so
    `NativeMtkTypec` never races `NativeMtkSensors`/`NativeIlitekTouch` on `iocfg_bl`).
- **Vendor Quirks**:
  - Software reset via `0xA0 = 1`,
  - Exit shutdown (`0x92` bit 6 clear),
  - `DID == 0x0100` `TCPC_FAULT_CTRL = BIT(7)` (disable VCONN OV false trip),
  - Hidden-mode trim (`0xB0 = 0x6E` -> check `0xB9[7:4] != 1` -> `0xC5[2:0] = 3`,
    `0xC6[1:0] = 2` -> `0xB0 = 0x00`).

## Cross-Driver Bus Sharing (`i2c5`) & Weak Stubs

`NativeMtkTypec` shares `i2c5` safely with `UPM6922@0x6B` (`NativeMtkCharger`)
and `ET5907@0x35` (`NativeMtkCamera`) via serialized `mtk_i2c5_{read,write}_reg8`
and hooks `mtk_charger_{set_input_limit_ma,set_otg_vbus}` + `native_mtk_usb_vbus`.

- Weak fallback stubs live in `MtkTypecI2c5Stubs.c` so `libNativeMtkTypec.a`
  links standalone with zero undefined symbols.
- Linking jointly with `libNativeMtkCharger.a` (verified via `/usr/bin/ld64.lld`
  in `scripts/build-native-mtk-typec.py`) strongly overrides all 4 charger/I2C5
  symbols with zero duplicate symbols.

## Boot Arguments

- `mtk-typec=0|1` — Opt-in enable (default `0`; start after `NativeMtkCharger`).
- `mtk-typec-pd=0|1` — Enable USB-PD 2.0/3.0 Sink negotiation (default `1`).
- `mtk-typec-max-mv=5000..9000` — Max safe PD voltage cap (default `9000` mV).
- `mtk-typec-drp=0|1` — Enable DRP toggling vs safe Sink-only (default `0`).
- `mtk-typec-otg=0|1` — Permit 5V OTG boost when acting as SOURCE (default `0`).
- `mtk-typec-diag=0|1` — Verbose UPM7610 / PD event logging (default `0`).

## Build & Host Tests

```bash
# Pure C11 header check
printf '#include "MtkTypecHw.h"\nint ok;\n' | clang -std=c11 -O2 -Wall -Wextra -Werror -Wconversion -pedantic -Idrivers/NativeMtkTypec -x c -fsyntax-only -
printf '#include "MtkTypecHw.h"\nint ok;\n' | gcc   -std=c11 -O2 -Wall -Wextra -Werror -Wconversion -pedantic -Idrivers/NativeMtkTypec -x c -fsyntax-only -

# Host C++20 ASan/UBSan test suite
clang++ -std=c++20 -O2 -Wall -Wextra -Werror -Wconversion -fsanitize=address,undefined -Idrivers/NativeMtkTypec drivers/NativeMtkTypec/Test/typec-hw.cpp -o /tmp/typec-hw && /tmp/typec-hw

# Darwin arm64 cross-build + Mach-O/slot-21/FP/symbol + ld64.lld joint Charger link proof
scripts/build-native-mtk-typec.py --output-dir /tmp/native-mtk-typec-build
```
