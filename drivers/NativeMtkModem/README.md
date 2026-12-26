# NativeMtkModem — Coolpad CPDAY11 (`MT6789` Gen95 `MD1`) Cellular Baseband Driver

Standalone Phase-1 cellular baseband driver for Coolpad CPDAY11 (`MediaTek MT6789` / Helio G99, 4G LTE Dual-SIM + eSIM), targeting UniXNU `iPadOS 17.7.11` (`21H461`, `arm64`, 4 KiB native pages).

## Verified Hardware Map (Live CPDAY11 LK FDT & Mainline `mtk_ccci`)

| Block | Physical Base | IRQ / Notes |
| --- | --- | --- |
| `MD_RGU` | `0x0D0CF000` (4 KiB) | GIC SPI `110` (`0x6E`) MD watchdog |
| `SPM / SCPSYS` | `0x10006000` (4 KiB) | `MD1_PWR_CON 0x300` (`MTK_SCPD_MODEM_PWRSEQ`), `EXT_BUCK_ISO 0x398`, `SRCLKEN_O1 0x008` bit 21 (`0x200000`), `PWR_STATUS 0x16C/0x170` |
| `INFRACFG_AO` | `0x10001000` (4 KiB) | CCIF CGs (`IFRAO1` b12/13/23/26, `IFRAO3` b10/29), DPMAIF CGs (`IFRAO2` b3 `CLDMA_BCLK`, `IFRAO3` b26 `DPMAIF_MAIN`), `RST3` b8 CCIF0 reset, MD bus-prot (`0x2A0/2A4/228` `0x80`, `0xB84/B88/B90` `0x8401`), `INFRA_DPMAIF_CTRL 0x0C00` |
| `PIO` | `0x10005000` (4 KiB) | `SIM1` hot-plug `GPIO23` (`DIN0` b23), `SIM2` hot-plug `GPIO24` (`DIN0` b24), `SIM1/2` bus `GPIO77..82` |
| `AP_CCIF0` / `MD_CCIF0` | `0x10209000` / `0x1020A000` | GIC SPI `226/227` (`0xE2/0xE3`), 512 B SRAM at `+0x100`, `RTBN` footer at tail `-12` |
| `DPMAIF v1` | `0x10014000` (`AO_UL`/`AO_DL`), `0x1022D000` (`PD_UL`/`PD_DL`/`PD_MISC`), `0x1022C000` (`PD_MD_MISC` doorbell `+0x1C=3`), `0x1022E000` (`PD_SRAM`) | GIC SPI `241` (`0xF1`), PIT+BAT+FRG DL DMA + SMEM UL 3×1024 DRB rings |
| LK EMI Defaults | `ccci_tag_mem 0xBF5F0000` (64 KiB), `ap_md_nc_smem 0x8E000000` (`0xE20000`), `ap_md_c_smem 0x8C000000` (`0x16A0000`), `md_mem0 0xDE000000` (`0x1410000`) | EL3 BL31 SiP SMC `MTK_SIP_KERNEL_CCCI_CONTROL` (`0xC2000505`) |
| `stock/modem_a.img` | MKIMG chain (`0x58881688`) | `md1rom` (`20,999,760 B`), `md1drdi` (`568,096 B`), `md1dsp` (`6,832,412 B`), plus `cert1md`/`cert1`/`cert2` and filter tables |

## Verified `21H461` (`J120AP`) Cellular Contract

- **Userspace (`044-76040-038.dmg`)**: Ships `/System/Library/Frameworks/CoreTelephony.framework/Support/CommCenter` (`26,425,408 B`), `CommCenterRootHelper`, `CommCenterMobileHelper`, `com.apple.CommCenter.plist`, `com.apple.CommCenter-noncellular.plist`, `SIMSetupUIService.app`, `CTNotifyUIService.app`, `AppleBasebandManager.framework`, `AppleBasebandServices.framework`, and `BasebandVoice.driver`.
- **Kernel (`stage8` `kernel.macho` / `mach.development.bcm2837.a`)**: `IOSerialFamily`, `AppleBasebandPCI*`, and `pdp_ip` kexts are **not** prelinked in the `J120AP` Wi-Fi kernel image. However, core XNU natively exports:
  - `IFNET_FAMILY_CELLULAR` (`15`) / `IFT_CELLULAR` (`0xFF`) + `ifnet_allocate_extended` / `ifnet_attach` / `ifnet_input` / `bpf_attach(DLT_RAW)` (`pdp_ip0` raw-IP interface),
  - BSD `cdevsw_add` + `devfs_make_node` (`/dev/mtk_at0`, `/dev/ccci_fs`, `/dev/ccci_rpc`, `/dev/ccci_ctrl`),
  - IOKit `IOService` + `IOUserClient` (`NativeMtkModem` + `NativeMtkModemUserClient`, selectors `0..7`).

## Safety & Boot-Args

- `mtk-modem=0|1` (default `1`): Master enable. Read-only QEMU dead-bus guard aborts cleanly with zero MMIO writes and zero SMCs when SPM/CCIF0 are absent.
- `mtk-modem-park=0|1` (default `0`): Safe MD1 MTCMOS park (refuses power-off if `APCCIF_RCHNUM != 0` to prevent AXI hang).
- `mtk-modem-boot=0|1` (default `0`): Auto-trigger `MD_KERNEL_BOOT_UP` at probe (leave `0` until userspace `ccci_fsd` is ready; can also be triggered via `/dev/ccci_ctrl` `"boot"` or admin UserClient selector `2`).
- `mtk-modem-net=0|1` (default `0`): Attach BSD raw-IP `pdp_ip0` cellular interface.
- `mtk-modem-sim-active-low=0|1` (default `1`): Hot-plug polarity for `GPIO23`/`GPIO24`.
- `mtk-modem-diag=0|1` (default `0`): Periodic telemetry logging.

## Build & Host Verification

```bash
# Pure C11 header check
cc -std=c11 -O2 -Wall -Wextra -Werror -Wconversion -pedantic -x c -c - \
  -Idrivers/NativeMtkModem -o /dev/null <<< '#include "MtkModemHw.h"
#include "MtkModemAbi.h"'

# Host C++20 ASan+UBSan 5-suite test
c++ -std=c++20 -O2 -g -Wall -Wextra -Werror -Wconversion \
  -fsanitize=address,undefined -Idrivers/NativeMtkModem \
  drivers/NativeMtkModem/Test/modem-hw.cpp -o /tmp/test-modem-hw && /tmp/test-modem-hw

# Darwin arm64 cross-build + full Mach-O / FP / slot-21 / symbol audit
python3 scripts/build-native-mtk-modem.py
```
