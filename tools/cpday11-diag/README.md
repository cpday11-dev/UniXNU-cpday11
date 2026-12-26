# `cpday11-ctl` — Coolpad CPDAY11 On-Device UniXNU Diagnostic CLI

Lightweight Linux-cross-built (`arm64-apple-ios17.7` `MH_EXECUTE`) diagnostic utility for Coolpad CPDAY11 (`MT6789`) on UniXNU (`iPadOS 17.7.11` `21H461`).

## Features
- **IORegistry Dump (`cpday11-ctl ioreg [ServiceClass]`)**: Inspects all 23 CPDAY11 `NativeMtk*` / `NativeIlitekTouch` / `IO80211Controller` / `IO80211Interface` services and prints typed properties (`CFString`, `CFNumber`, `CFBoolean`, `CFData`, `CFArray`, `CFDictionary`).
- **Live UserClient Probes (`cpday11-ctl probes`)**:
  - `NativeMtkMaliAccelerator` (`0x4D47`, Selector `0` `GetInfo`, 96 B)
  - `NativeMtkCameraService` (`'CAM1'`, Selector `0` `GET_INFO`, 64 B)
  - `NativeMtkVcodecService` (`'VCOD'`, Selector `0` `GET_INFO`, 64 B)
  - `NativeMtkModem` (Selector `0` `GET_INFO`, 96 B)
  - `IO80211Interface` (`NativeMtkWifiUserClient`, Selector `1` ready + Selector `0` `MTK_SIOCGA80211` `kPower` / `kState` / `kScanResult`)
- **Bluetooth Sysctls (`cpday11-ctl bt [--power-on]`)**: Reads `kern.mtk_bt_firmware` and (when `--power-on` / `--bt-power` is passed) triggers `kern.mtk_bt_power_on`.

## Rootless Linux Build
```bash
python3 tools/cpday11-diag/build.py --force
```
Outputs `cpday11-ctl` (4 KiB SHA-256 ad-hoc signed with XML + DER entitlements), `trust.json` (`cdhash20`), and `manifest.json` strictly under `/home/mahoshojohcg/cpday11/unixnu/work/cpday11-diag/`. Add `cdhash20` to `trustcache.bundle` when staging onto the device.
