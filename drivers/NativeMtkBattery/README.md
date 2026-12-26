# NativeMtkBattery (Coolpad CPDAY11 / MT6789 + MT6358)

Native `IOPMPowerSource` battery and charger telemetry driver for Coolpad CPDAY11 (`MT6789`) on UniXNU (`iPadOS 17.7.11`, `21H461`, `arm64`).

## Hardware Sources
- **PMIC transport**: Shared thread-safe `NativeMtkPwrap` C ABI (`mtk_pwrap_available`, `mtk_pwrap_read16`, `mtk_pwrap_write16`) over `pwrap@10026000` SWINF2. Clean no-op on QEMU where `mtk_pwrap_available()` returns `false`.
- **MT6358 AUXADC (`mt6359-auxadc.c`)**:
  - `BATADC` (`0x1088`, `RQST0` bit 0, 128 samples, 15-bit): `vbat_mV = (raw * 5400) >> 15`.
  - `VCDT` (`0x108C`, `RQST0` bit 2, 8 samples, 12-bit): `vcdt_mV = (raw * 1800) >> 12` (`> 200 mV` => external USB VBUS connected).
  - `BAT_TEMP` (`0x108E`, `RQST0` bit 3, 8 samples, 12-bit): `ntc_mV = (raw * 3600) >> 12` -> piecewise-linear interpolation on CPDAY11's exact 26-point 10 kOhm NTC table (`-40..+85 °C`, `2494..160 mV`, `mt6789-coolpad-cpday11.dts:136-163`).
- **MT6358 FGADC (`mt6358-fg.c`)**:
  - Bounded `RG_FGADC_CON1` (`0x0D0A`) latch/release handshake reading signed `CUR_CON0` (`0x0D8A`), `CAR_CON0/1` (`0x0D14/0x0D16`), and `IAVG_CON0/1` (`0x0D30/0x0D32`).
  - `Rsense = 5 mOhm`, `car_tune = 950`, `R_int = 140 mOhm`: `cur_uA = (int64_t)cur * 724793 / 1000` (`> 0` charging, `< 0` discharging), `ocv_uV = vbat_uV - cur_uA * 140 / 1000`.
  - Piecewise-linear interpolation on CPDAY11's exact 21-point OCV table (`4.372..3.400 V`, `2946 mAh` / `11.401 Wh`, `mt6789-coolpad-cpday11.dts:238-259`), filtered with EMA (`alpha = 1/4`) + `±0.75%` monotonic hysteresis (`1..100%`).

## Verified Apple `IOPMPowerSource` Units
- `Temperature`: **centi-Celsius (`0.01 °C`, e.g. `2500` = `25.00 °C`)** on iOS/iPadOS (`!TARGET_OS_OSX`), verified directly against `apple-oss-distributions/PowerManagement` `AppleSmartBattery.cpp:1522-1530` and `UniXNU-sheng/package/ShengBattmgr.h` (`deci-Kelvin` helper also included for `XNU_TARGET_OS_OSX`).
- `CurrentCapacity` / `MaxCapacity`: percentage (`1..100` / `100`), with `DesignCapacity` / `AppleRawMaxCapacity` / `NominalChargeCapacity` = `2946 mAh` and `AppleRawCurrentCapacity` = scaled mAh.
- `Amperage` / `InstantAmperage`: signed `mA` (`+` charging, `-` discharging).
- `Voltage`: `mV`.
- `AppleRawExternalConnected`, `ExternalConnected`, `ExternalChargeCapable`, `IsCharging`, `FullyCharged`, `BatteryHealth = "Good"`, `BatteryData`, `ChargerData`, `AdapterDetails`.

## Deferred Registration & Entry Point
- `NativeMtkBattery.cpp` compiles with `__DATA,__mod_init_func` stripped and `__GLOBAL__sub_I_NativeMtkBattery.cpp` globalized into `NativeMtkBattery.late.o`.
- `NativeMtkBatteryInit.cpp` (0 static constructors) exports `extern "C" void native_mtk_battery_late_probe(void)` using `OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...)`.

## Boot Arguments
- `mtk-battery=0` — disable driver (default: `1`)
- `mtk-battery-poll-ms=N` — workloop poll period in ms, `1000..60000` (default: `5000`)
- `mtk-battery-diag=1` — verbose live battery telemetry in kernel log (default: `0`)
