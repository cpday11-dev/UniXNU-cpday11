# UniXNU-cpday11

Format 2 UniXNU board repository for **Coolpad CPDAY11** (MediaTek MT6789 / Helio G99), targeting **iPadOS 17.7.11 (`21H461`, `arm64`, 4 KiB pages)** against clean upstream `apple-oss-distributions/xnu` (`10063.141.1`) plus a minimal 3-patch series.

## Verified Hardware Baseline

- **SoC**: MediaTek MT6789 (via local `../UniXNU-mt6789-common`) — 6× Cortex-A55 (`0x000..0x500`, `E`) + 2× Cortex-A76 (`0x600..0x700`, `P`), 13.00 MHz ARM Generic Timer, PSCI 1.0/1.1 `smc`, GICv3 `0x0C000000/0x40000` + `0x0C040000/0x200000` (stride `0x20000`).
- **DRAM**: 12 GiB LPDDR4X (`0x40000000..0x33FFFFFFF`), `owned_memory_size = 0xA0000000` (2.5 GiB) + `darwinboot-largest-window = 1` selecting from `0x1C0000000..0x33E000000` (~6 GiB) or `0x100000000..0x1BE000000` (~3 GiB) with zero overlap against the 28 LK reserved mblocks.
- **Panic Region**: `CONFIG_XNU_DT_PANIC_REGION=y` targeting AP-writable `pstore`/`ramoops` at `0x48090000` (size `0xE0000`, `embedded-panic-log-size = 0x80000`), outside all EMI-MPU protected `no-map` carveouts.
- **Display**: `720×1158` (stride `736` px = `2944` B, BGRA32, PA `0xFF580000`), `DISP_OVL0` / `DISP_OVL0_2L` active per-pixel alpha (`ARGB8888` requires byte 3 = `0xFF` on direct FB writes).
- **Storage (Stage 6)**: Samsung `KM8F8001MM-B813` 256 GB UFS 2.2 (`ufs@11270000`, clock/reset `0x10000000`, SMC `0xC2000276`, LUN2 4 KiB LBAs) via safe, non-destructive `drivers/NativeMtkUfs/` (disabled by default in Stage 5 `cpday11_defconfig`).

## Patch Series (`patches/xnu/series`)

Applied after `arch:patches/xnu/series`, `soc:patches/xnu/series` (upstream `native-smp-secondary.patch` for `MAX_CPUS=8` + `MPIDR_EL1 & 0xFFFF`), and `os:patches/xnu/series`:

1. `01-el2-secondary-cpu-drop.patch` — Self-contained EL2→EL1h drop stub at `LowResetVectorBase` (`0x000..0x09C`, zero shift to `reset_vector`/`_start`/`--panic-screen` padding) so PSCI `CPU_ON`/`CPU_SUSPEND` entering at EL2 seamlessly drops to EL1h for `smp=1`.
2. `02-mtk-ovl0-alpha-console.patch` — Forces opaque `Alpha=0xFF` (`|= 0xFF000000U`) across XNU 32bpp `video_console.c` palette, initial colors, clear, glyph paint, cursor invert, and rect/LZSS blits for MTK `DISP_OVL0`.
3. `03-offline-ignition-blob.patch` — Returns `ENOENT` for userspace `security.mac.img4.ignition_blob` sysctl queries in `bsd/kern/kern_newsysctl.c` so offline `launchd` does not hang in Stage 6.

## Verification Commands

```sh
# Validate Format 2 status, profiles, components, and patch order
./UniXNU/unixnu status --json -D ./UniXNU-cpday11

# Compile hardware DTB & generate ADT
dtc -I dts -O dtb -i UniXNU-mt6789-common/dts -o /tmp/cpday11.dtb UniXNU-cpday11/dts/cpday11.dts
PYTHONPATH=UniXNU/scripts python3 UniXNU/scripts/make-adt.py \
  --dtb /tmp/cpday11.dtb \
  --os-profile UniXNU/profiles/os/ipados-17.7.11-21H461/profile.toml \
  --board UniXNU-cpday11/board.toml \
  --unique-chip-id 00000001 --trust-cache \
  --output /tmp/cpday11.adt
```
