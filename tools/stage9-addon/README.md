# `tools/stage9-addon/` — Stage 9 Runtime Assets & Trustcache Packager

Reproducible, pure-text packager for Coolpad CPDAY11 Stage 9 runtime files (zero binaries stored in git).

## What It Packages (Strictly Under `/home/mahoshojohcg/cpday11/unixnu/work/stage9-assets/`)
1. **Verified MT6631 (`1d_1`) CONNSYS Firmware (`firmware/connsys/`)**:
   - Extracts all 6 stock-verified files (`WMT_SOC.cfg`, `BT_FW.cfg`, `soc2_2_ram_{mcu,bt,wifi}_1d_1_hdr.bin`, `WIFI_RAM_CODE_soc2_2_1d_1.bin`) from `cpday11-connsys-fw.tar.xz` and enforces exact SHA-256 and byte-length pins.
   - Optional `--nvdata /home/mahoshojohcg/cpday11/stock/nvdata.img` performs strictly read-only `debugfs -R dump` of per-device `WIFI` (`2,050 B`) and `BT_Addr` (`6,138 B`).
2. **Combined Stage 9 Trustcache (`trustcache.stage9.bundle`)**:
   - Extracts verified 20-byte SHA-256 CDHashes from `work/icon-cpu/{Cpday11IconCpu.dylib,iconservicesagent}`, optional `--metal-bundle` (`NativeMaliMetal.bundle`), and `--extra-macho` binaries, appending one version-2 engineering module onto `ipsw_cache/ipsw/21H461/trustcache.bundle` via `UniXNU/scripts/trust-append-module.py`.
3. **Runtime `NGPUADD2` Addon Archive (`stage9-addon.ngpuadd2` -> FAT32 ESP `kernel.macho.gpuaddon`)**:
   - Packs `CoreServices/` (icon shim, mounted via `patches/xnu/07-cpday11-addon-coreservices.patch`), `addons/NativeMaliMetal.bundle/` (mounted over `/System/Library/Extensions` via `zzy-native-gpu-addon-mount.patch`), and `firmware/connsys/connsys-fw.bin` (`MTKFWPK1` self-verifying bundle loaded by `NativeMtkConnsys`) with strict **8-byte padding** and full round-trip validation matching `native_gpu_addon_install()`.
   - Deploy zero-macOS by copying `stage9-addon.ngpuadd2` to `\EFI\UniXNU\kernel.macho.gpuaddon` with `/chosen/memory-map/GpuAddon` in the DT and `gpu-addon=1` in `unixnu.toml`.

## Usage
```bash
python3 tools/stage9-addon/stage-runtime-assets.py --force \
  --nvdata /home/mahoshojohcg/cpday11/stock/nvdata.img
```
