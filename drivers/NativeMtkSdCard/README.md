# NativeMtkSdCard — Coolpad CPDAY11 (`MT6789 MSDC1@11240000`)

Removable MicroSD card block storage driver for **UniXNU (`iPadOS 17.7.11`, `21H461`, `arm64`)** on Coolpad CPDAY11.

## 1. Verified CPDAY11 Hardware (`stock_base.dts`)
- **`mmc1: mmc@11240000` (`status = "okay"`)**:
  - Core MMIO: `0x11240000` (`0x1000`), GIC SPI `135`
  - TOP Pad/Tune MMIO: `0x11EF0000` (`0x1000`)
  - Clocks: `CLK_TOP_MSDC30_1_SEL` (`topckgen` `CLK_CFG_7` `0x80/84/88`, parent `1` = `univpll_d6_d2` `208 MHz`), `CLK_IFRAO_MSDC1` (`IFRAO1` bit 4) & `CLK_IFRAO_MSDC1_SRC` (`IFRAO1` bit 16)
  - Card Detect: `GPIO7` (`cd-gpios = <&pio 7 0>`), Pins `GPIO71..76` (`MSDC1_CLK/CMD/DAT0..3` func 1)
  - PMIC Rails (MT6358/MT6366 via `mtk_pwrap_*`): `VMCH` (`0x1CD8`/`0x1E48`, 2.9–3.3 V VDD) & `VMC` (`0x1CC4`/`0x1E4C`, 1.8–3.3 V VDDQ)
- **Additional CPDAY11 Tracker Finding (`cpday11.dts:1029`)**:
  - Switching Charger IC: `upm6922_chg: charger@6b` (`compatible = "ti,bq25601"`, `i2c5@0x6B`, IRQ `GPIO4`, `4.3 V / 2.0 A`, paired with `upm7610_typec@60` + 5 V / 1.2 A OTG VBUS boost).

## 2. iPadOS `21H461` `IOBlockStorageDevice` Integration
- Uses the proven runtime `OSMetaClass::getMetaClassWithName("IOBlockStorageDevice")` reparenting + 190-slot dispatch table (`NativeMtkUfs` pattern), requiring **0 external kext link symbols** (binds at runtime to already-prelinked `com.apple.iokit.IOStorageFamily`).
- Publishes `Removable=true`, `Ejectable=true`, `Physical Interconnect="Secure Digital"`, `Physical Interconnect Location="External"`, live CID Vendor/Product/Revision strings, 512 B block geometry, 36-bit GPD/BD DMA (64 KiB bounce) with PIO fallback, and 500 ms `GPIO7` hot-plug notifications (`kIOMessageMediaStateHasChanged`) so iPadOS `Files.app` automatically mounts FAT32/exFAT/APFS SD cards.
- Boot arguments: `mtk-sd=0|1`, `mtk-sd-diag=0|1`, `mtk-sd-cd-active-low=0|1`, `mtk-sd-ro=0|1`.
