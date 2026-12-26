# NativeMtkUsb — MT6789 USB 2.0 Device Controller (`IOUSBDeviceController`)

Native UniXNU (iPadOS 17.7.11 / `21H461` `arm64`) USB 2.0 Peripheral driver for
Coolpad CPDAY11 (MediaTek MT6789 / Helio G99).

Subclasses stock `21H461` `com.apple.iokit.IOUSBDeviceFamily`'s
`IOUSBDeviceController` via deferred metaclass registration (zero
`__DATA,__mod_init_func` constructors) so Apple's unmodified
`IOUSBDeviceFamily`, `IOUSBDeviceConfigurator`, `AppleUSBDeviceMux`
(`usbmuxd` / `lockdownd` / `idevicesyslog` / `libimobiledevice`), and
`AppleUSBDeviceNCM` (USB Ethernet) run natively over CPDAY11's USB-C port.

## Hardware Baseline (Verified from `nura/mtk_g99-mainline`)

- **Controller**: Mentor Graphics MUSB-HDRC `usb2@11200000` (`0x10000`, GIC SPI `128` -> INTID `160`),
  8 hardware endpoints (`EP0` + `EP1..EP7` TX/RX), 16 KiB dynamic FIFO RAM (`ram_bits=11`).
- **MediaTek MUSB Quirks**:
  - W1C interrupt status registers (`INTRUSB`, `INTRTX`, `INTRRX`),
  - L1 interrupt aggregation (`USB_L1INTS = 0xA0`, `USB_L1INTM = 0xA4`),
  - `MTK_MUSB_SWRST = 0x74` (`BIT(1)|BIT(0)`),
  - `TXTOGEN = 0x86`, `RXTOGEN = 0x82` (`0xFFFF`),
  - `MUSB_FADDR` programmed in `handleSetAddressPostStatusPhase()`.
- **Clocks**:
  - `APMIXEDSYS` (`0x1000C000`): `USBPLL` (`0x3C4`/`0x3CC`, `RST_BAR = BIT(23)`),
  - `TOPCKGEN` (`0x10000000`): `CLK_CFG_9` (`0xA0/A4/A8`, `CLK_TOP_USB_TOP_SEL` bits `[25:24]=1`, gate `BIT(31)`, update `0x08 BIT(8)`),
  - `INFRACFG_AO` (`0x10001000`): `INFRA_AO2` (`0xA4/A8/AC`, `CLK_IFRAO_SSUSB = BIT(1)`).
- **PHY**: MediaTek T-PHY v2 `u2phy@11F40000` (`V2` `U2PHY_COM` at `+0x300`),
  CPDAY11 eye tuning (`eye-src=4`, `eye-vrt=4`, `eye-term=4`, `discth=7`),
  cold-boot suspend wake pulse, and `U2PHYDTM1` session forcing
  (`DEVICE = 0x3f2f`, `INVALID = 0x3f11`).
- **QEMU / Dead-Bus Safety**: `NativeMtkUsbInit.cpp` performs a strictly
  read-only probe of `0x11200000` (`EPINFO`/`RAMINFO`/`CONFIGDATA`) before
  loading any USB kexts or registering `NativeMtkUsbController`, performing zero
  MMIO writes when MUSB hardware is absent.

## Audited `21H461` `IOUSBDeviceFamily` ABI

Verified directly against `ipsw_cache/ipsw/21H461/kernelcache.decompressed` by
`scripts/build-native-mtk-usb.py`:

- `com.apple.iokit.IOUSBDeviceFamily` (`v2.0.0`): depends only on
  `com.apple.driver.usb.AppleUSBCommon` + standard KPIs (zero Apple silicon
  hardware kext dependencies).
- `sizeof(IOUSBDeviceController) == 0x228` (`552` bytes; verified at runtime
  via `OSMetaClass::getClassSize()` before deferred metaclass registration).
- `sizeof(IOUSBDeviceIOData) == 0x68` (`104` bytes; offsets statically asserted
  and verified against `IOUSBDeviceController::io2` and `completeIO`).
- `__ZTV21IOUSBDeviceController`: **234 slots** (`0..167` `IOService` +
  `168..233` controller), **18 pure-virtual HAL slots**, all implemented by
  `NativeMtkUsbController`.
- `NativeMtkUsbController` overrides:
  - `IOService::init(OSDictionary *)` (**slot 21**, `+0xA8`),
  - `IOService::getWorkLoop() const` (**slot 111**, `+0x378` — required because
    `IOUSBDeviceController::start()` dereferences `this->getWorkLoop()`
    unconditionally to attach its `IOCommandGate` and `IOCommandPool`),
  - All 18 pure-virtual HAL methods + bus event hooks (`handleTestMode`,
    `handleUSBSuspend`, `handleUSBReset`, `handleUSBConnectionDone`,
    `handleUSBResume`).
- Sets `"ConfigurationType"` **after** `IOUSBDeviceController::start()` because
  `IOUSBDeviceController::prepareDefaults()` resets `"ConfigurationType"` to
  `"unknownHardware"` inside `super::start()`.

## Boot Arguments

- `mtk-usb=0|1` — Opt-in enable (default `0` until Stage 9 prelinks
  `IOUSBDeviceFamily` + `AppleUSBDeviceMux`).
- `mtk-usb-config=0|1|2` — `IOUSBDeviceConfigurator` match personality:
  - `0` (default): `standardBringup` (`AppleUSBMux` -> `usbmuxd`/`lockdownd`),
  - `1`: `iBridgeBringup` (`AppleUSBMux` + `AppleUSBNCMControl` + `AppleUSBNCMData`),
  - `2`: `ncmBringup` (`AppleUSBNCMControl` + `AppleUSBNCMData`).
- `mtk-usb-vbus=0|1` — Initial cable presence (default `1`; runtime override
  via `extern "C" void native_mtk_usb_vbus(int connected)`).
- `mtk-usb-diag=0|1` — Verbose EP0 / lifecycle logging (default `0`).

## Stage 9 Prelink Roots

To activate at boot in Stage 9:
1. Prelink `com.apple.iokit.IOUSBDeviceFamily` (pulls `com.apple.driver.usb.AppleUSBCommon`),
2. Prelink `com.apple.driver.AppleUSBDeviceMux` (for `usbmuxd`/`idevicesyslog`/`lockdownd`),
3. Optionally prelink `com.apple.driver.AppleUSBDeviceNCM` (for USB Ethernet with `mtk-usb-config=1` or `2`),
4. Link `libNativeMtkUsb.a` and invoke `native_mtk_usb_late_probe()` during late board init.

## Build & Host Tests

```bash
# Pure C11 header check
printf '#include "MtkMusbHw.h"\nint ok;\n' | clang -std=c11 -O2 -Wall -Wextra -Werror -Wconversion -Idrivers/NativeMtkUsb -x c -fsyntax-only -
printf '#include "MtkMusbHw.h"\nint ok;\n' | gcc   -std=c11 -O2 -Wall -Wextra -Werror -Wconversion -Idrivers/NativeMtkUsb -x c -fsyntax-only -

# Host C++20 ASan/UBSan test suite
clang++ -std=c++20 -O2 -Wall -Wextra -Werror -Wconversion -fsanitize=address,undefined -Idrivers/NativeMtkUsb drivers/NativeMtkUsb/Test/musb-hw.cpp -o /tmp/musb-hw-test && /tmp/musb-hw-test

# Darwin arm64 cross-build + ABI/vtable/FP/symbol audit
scripts/build-native-mtk-usb.py --output-dir /tmp/native-mtk-usb-build
```
