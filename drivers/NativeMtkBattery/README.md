# NativeMtkBattery (Coolpad CPDAY11 / MT6789 + MT6358 + Optional UPM6922/UPM7610)

Native `IOPMPowerSource` battery and charger telemetry driver for Coolpad CPDAY11 (`MT6789`) on UniXNU (`iPadOS 17.7.11`, `21H461`, `arm64`).

## Hardware Sources
- **PMIC transport**: Shared thread-safe `NativeMtkPwrap` C ABI (`mtk_pwrap_available`, `mtk_pwrap_read16`, `mtk_pwrap_write16`) over `pwrap@10026000` SWINF2. Clean no-op on QEMU where `mtk_pwrap_available()` returns `false`.
- **Optional Stage 9B Charger & USB-PD Hooks** (`MtkBatteryPeerAbi.h` + weak stubs in `MtkBatteryPeerStubs.c`):
  - `mtk_charger_available()` / `mtk_charger_get_status()` (`NativeMtkCharger`, `UPM6922` `i2c5@0x6B`): live `REG08` (`PG_STAT`, `VBUS_STAT`, `CHRG_STAT`), `REG09` health/faults, `IINDPM`/`ICHG`/`VREG`.
  - `mtk_typec_available()` / `mtk_typec_get_state()` (`NativeMtkTypec`, `UPM7610` `i2c5@0x60`): cached USB-PD contract voltage/current (`pd_contract_mv`, `pd_contract_ma`) for 9 V / 18 W `USBCPD` `AdapterDetails`.
  - Links standalone (Stage 7/8/9A) via weak fallback stubs returning `false`, automatically using MT6358 `VCDT` with `250 mV` / `150 mV` Schmitt hysteresis.
- **MT6358 AUXADC (`mt6359-auxadc.c`)**:
  - `BATADC` (`0x1088`, `RQST0` bit 0, 128 samples, 15-bit): `vbat_mV = (raw * 5400) >> 15`.
  - `VCDT` (`0x108C`, `RQST0` bit 2, 8 samples, 12-bit): `vcdt_mV = (raw * 1800) >> 12` (`> 250 mV` connect / `< 150 mV` disconnect Schmitt hysteresis).
  - `BAT_TEMP` (`0x108E`, `RQST0` bit 3, 8 samples, 12-bit): `ntc_mV = (raw * 3600) >> 12` -> piecewise-linear interpolation on CPDAY11's exact 26-point 10 kOhm NTC table (`-40..+85 °C`, `2494..160 mV`, `mt6789-coolpad-cpday11.dts:136-163`).
  - Yielding polling (`100 us` initial check, then `1 ms` `IOSleep` retries) bounds PWRAP IRQ-disabled spinlock traffic and requires `3` consecutive timeouts before asserting `HK_TOP_RST_CON0` (`0x0F90`).
- **MT6358 FGADC (`mt6358-fg.c`)**:
  - Bounded, yielding `RG_FGADC_CON1` (`0x0D0A`) latch/release handshake reading signed `CUR_CON0` (`0x0D8A`), `CAR_CON0/1` (`0x0D14/0x0D16`), and `IAVG_CON0/1` (`0x0D30/0x0D32`).
  - `Rsense = 5 mOhm`, `car_tune = 950`, `R_int = 140 mOhm`: `cur_uA = (int64_t)cur * 724793 / 1000` (`> 0` charging, `< 0` discharging), `ocv_uV = vbat_uV - cur_uA * 140 / 1000`.
  - Piecewise-linear interpolation on CPDAY11's exact 21-point OCV table (`4.372..3.400 V`, `2946 mAh` / `11.401 Wh`, `mt6789-coolpad-cpday11.dts:238-259`), filtered with EMA (`alpha = 1/4`) + `±0.75%` monotonic hysteresis (`1..100%`).

## Verified Apple `IOPMPowerSource` Units & Charging Semantics
- `Temperature`: **centi-Celsius (`0.01 °C`, e.g. `2500` = `25.00 °C`)** on iOS/iPadOS (`!TARGET_OS_OSX`), verified against `AppleSmartBattery.cpp:1522-1530`.
- `CurrentCapacity` / `MaxCapacity`: percentage (`1..100` / `100`), with `DesignCapacity` / `AppleRawMaxCapacity` / `NominalChargeCapacity` = `2946 mAh` and `AppleRawCurrentCapacity` = scaled mAh.
- `Amperage` (`32`-bit) & `InstantAmperage` (**`64`-bit signed** matching `AppleARMPMUCharger`): signed `mA` (`+` charging, `-` discharging).
- `IsCharging` / `ExternalConnected` / `ExternalChargeCapable` / `AppleRawExternalConnected`: external-power charging semantics (UPM6922 `PRECHARGE`/`FAST_CHARGE` or enabled & healthy, or `VCDT` connected & not full) so weak 500 mA USB SDP ports under LCD load still display charging state cleanly.
- `AdapterDetails`: full `FamilyCode` (`USBHost`/`USBAdapter`/`USBChargingPortDedicated`/`USBChargingPortDownstream`/`USBCPD`), `Watts` (`>= 5 W`), `Current` (`>= 1000 mA`), `AdapterVoltage`, `AdapterID`, `Description`, `PMUConfiguration`, `IsWireless`, `SharedSource` + `BestAdapterIndex = 0` when plugged in; cleanly removed from `properties` and IORegistry on unplug.
- `ChargerData`: `IsCharging`, `NotChargingReason`, `SlowChargingReason`, `ChargingCurrent`, `ChargingVoltage`, plus `ChargerConfiguration` and `UpdateTime`.
- Coalesced `updateStatus()`: flushes immediately on any cable/charging/SoC/adapter edge and throttles noisy mV/mA-only updates to `~10 s` (`5` ticks at `2 s`).

## Deferred Registration & Entry Point
- Compiled with **`-mgeneral-regs-only`** (`0` FP/NEON instructions across all objects).
- `NativeMtkBattery.cpp` compiles with `__DATA,__mod_init_func` stripped and `__GLOBAL__sub_I_NativeMtkBattery.cpp` globalized into `NativeMtkBattery.late.o`.
- `NativeMtkBatteryInit.cpp` (0 static constructors) exports `extern "C" void native_mtk_battery_late_probe(void)` using `OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...)` and preserves `IOPMPowerSource::init(void)` vtable slot 13 (`+0x68`).

## Boot Arguments
- `mtk-battery=0` — disable driver (default: `1`)
- `mtk-battery-poll-ms=N` — workloop poll period in ms, `1000..60000` (default: `2000`)
- `mtk-battery-root-notify=0` — disable `IOPMrootDomain::receivePowerNotification` AC edge push (default: `1`)
- `mtk-battery-diag=1` — verbose live battery/charger telemetry in kernel log (default: `0`)
