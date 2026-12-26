# NativeMtkUfs (Coolpad CPDAY11 / MT6789 Stage 6 Port)

Polled MediaTek MT6789 UFSHCI 2.2 block driver for XNU (`arm64`, 4 KiB pages),
ported from `woaphone/UniXNU-yunluo` for Coolpad CPDAY11 (Samsung
`KM8F8001MM-B813` 256 GB UFS 2.2, LUN2 4096-byte logical blocks).

## Verified CPDAY11 Hardware Constants

- UFSHCI MMIO: `0x11270000` (window `0x2300`), GIC SPI 137 (polled mode)
- Clock/Reset MMIO: `0x10000000` (window `0x2000`, TOPCKGEN + INFRACFG_AO)
- ATF SiP SMC: `0xC2000276` (device reset, refclk notification, host/device power)
- User LUN: `2`, logical block size `4096` bytes

## Non-Destructive Safety Policy (CPDAY11)

- **Disabled by default** in Stage 5 (`configs/cpday11_defconfig`, `mockfs`);
  enabled only via `configs/cpday11_ufs.config` in Stage 6.
- **Zero hardcoded partition LBAs**: all Android/Nura partitions (`super`,
  `userdata`, `expdb`) are untouched. Every window defaults to `0` (disabled)
  and must be configured explicitly via boot-args:
  - `mtkufs-root-lba=<4K_LBA>` and `mtkufs-root-blocks=<4K_BLOCKS>`
  - `mtkufs-cryptex-lba=<4K_LBA>` and `mtkufs-cryptex-blocks=<4K_BLOCKS>`
  - `mtkufs-log-lba=<4K_LBA>` and `mtkufs-log-blocks=<4K_BLOCKS>`
  - `mtkufs-store-lba=<4K_LBA>` and `mtkufs-store-blocks=<4K_BLOCKS>`
- **Read-only by default**: `WRITE(10)` is unconditionally refused unless
  `mtkufs-allow-write=1` AND the target LBA range falls strictly inside a
  configured, non-overlapping `log` or `store` window validated by
  `LbaWindow.h`.
- **Clean upstream XNU compatibility**: no dependencies on `woaphone/xnu-mtk`'s
  `yunluo_*` kernel trace globals.
