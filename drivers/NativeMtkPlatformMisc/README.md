# `NativeMtkPlatformMisc` — Coolpad CPDAY11 (`MT6789`) Platform Misc Peripherals

Deferred, zero-constructor IOKit driver covering Coolpad CPDAY11's remaining small platform peripherals:
- **Hardware TRNG Entropy Seeder**: probes ARM SMCCC TRNG v1.0 (`0x84000050`/`0xC4000053`), MediaTek TF-A SiP RNG (`0xC2000550`/`0x82000550` and legacy `0xC200026A`/`0x8200026A`), and direct MMIO (`trng@1020F000`, GIC SPI 239) with strict statistical sanity filtering (rejecting all-0/all-FF/stuck words) and feeds XNU's PRNG via `write_random()` at startup and every 60 s.
- **AW3641E Rear Flash / Torch LED**: 2-GPIO 1-wire pulse control on `pio@10005000` (`GPIO157` ENM, `GPIO158` ENF; torch=7 pulses, flash=2 pulses, 50 us init delay, 2 us pulse width, interrupt-disabled burst, 300 ms hardware-safety flash strobe watchdog).
- **GPIO12 Side Switch**: read-only debounced monitor on `pio@10005000` `DIN0` bit 12 (active-low, 2-sample debounce, non-overlapping with `NativeIlitekTouch`'s `GPIO9`/`GPIO43`/`EINT9`).

## Boot-Args
- `mtk-misc=0|1` (default `1`), `mtk-trng-smc=0|1` (default `1`), `mtk-torch=0|1` (default `1`), `mtk-side-switch=0|1` (default `1`), `mtk-misc-diag=0|1` (default `0`).
