# NativeMtkBluetooth — Coolpad CPDAY11 (`MT6789` / `CONNSYS SOC2_2 + MT6631`)

Native Phase-2 Bluetooth driver for **UniXNU (`iPadOS 17.7.11`, `21H461`, `arm64`)** on Coolpad CPDAY11.

## 1. Audited `21H461` (`iPadOS 17.7.11`) Apple Bluetooth Stack
Binary inspection of `21H461/kernelcache.decompressed` confirmed:
- **`IOBluetoothFamily` does not exist on iPadOS `21H461`.**
- `com.apple.driver.AppleBluetooth` (`0xfffffff00561a1c0`, `0x7f8` B) is only a minimal `BTReset` GPIO helper.
- **`com.apple.driver.AppleOnboardSerial`** (`0xfffffff00532ac80`, `__TEXT_EXEC 0xfffffff005c5d000`) provides the real kernel-to-`bluetoothd` / `BlueTool` H4 HCI transport:
  - BSD `kern_control` stream socket: **`com.apple.uart.sk.bluetooth`** (`CTL_FLAG_REG_SOCK_STREAM`)
  - Skywalk kernel pipe provider: **`com.apple.kpipe.uart.bluetooth`** (`NEXUS_TYPE_KERNEL_PIPE`)
  - Verified `21H461` sockopt commands (disassembled directly from `AppleOnboardSerial` `__TEXT_EXEC`):
    - `0x40105412` (`getopt`, 16 B): Skywalk nexus instance `uuid_t`
    - `0x400C5413` (`getopt`, 12 B): channel spec `{buf_size, tx_slots, rx_slots}`
    - `0x800C5414` (`setopt`, 12 B): allocate & bind `NEXUS_TYPE_KERNEL_PIPE` instance to caller PID
    - `0x40487413` (`getopt`, 72 B): `TIOCGETA` (`termios64`)
    - `0x80487414` (`setopt`, 72 B): `TIOCSETA` (`termios64`)
- **BlueTool-compatible read-only sysctls** (`MtkBtSkywalkTransport.c`):
  - `kern.mtk_bt_power_on` (`SYSCTL_PROC` int): reading triggers on-demand CONNSYS + BT power-up & HCI init and returns Darwin errno (`0` = ready) — also triggered automatically on `com.apple.uart.sk.bluetooth` connect!
  - `kern.mtk_bt_boot` (`SYSCTL_PROC` int): returns latest bring-up status (`0` = ready, `ENETDOWN`/errno otherwise).
  - `kern.mtk_bt_firmware` (string): live controller/firmware label (`MT6789-MT6631-soc2_2-1d-hciXX-mfg0046`).
- **Zero extra Apple kexts need prelinking**: all Skywalk, `kern_control`, `mbuf`, `sysctl`, kernel thread, and lock symbols resolve directly inside `21H461` `mach.development.bcm2837.a`.

## 2. Phase-2 Architecture (`NativeMtkConnsys` + BTIF APDMA + `21H461` HCI Quirks)
- **Dedicated BTIF RX/TX Pump Thread (`kernel_thread_start`)**:
  - Started **before** `mtk_connsys_attach_btif_transport()` so synchronous WMT handshakes (`WMT_OP_HIF`, `WMT_OP_TEST`, `WMT_OP_FUNC_CTRL`) receive APDMA/PIO RX within `1 ms` with zero deadlock.
  - Adaptive polling: `1 ms` while bringing up / client connected / active, `25 ms` idle; auto-pulses `BTIF_WAK` (`>=128 us`) after `>=25 ms` TX idle gap.
  - Strict lock hierarchy (`power_lock_ -> MtkConnsys::stpLock -> hw_lock_ -> rx_stage_lock_`): `connsysStpBtRx()` stages payloads under leaf `rx_stage_lock_` and drains to Skywalk after `stpLock` unlocks.
- **Verified MT6789 Wire Protocol**:
  - **`MTK_STP_CH_BT = 0`**, **`MTK_STP_CH_WMT = 4`**, **`MTK_STP_CH_STP = 5`** (CRC-16/ARC `0xA001`).
  - `infracfg_ao@10001000`, `btif@1100C000`, 36-bit `apdma_btif_{tx,rx}@10217B00/B80` (TX W0C / RX W1C, `<8 B` `VFF_FLUSH` + `VFF_EN` re-arm).
- **On-Demand Controller Bring-up Sequence**:
  - Loads factory `BT_Addr` (`/private/var/unixnu/firmware/connsys/BT_Addr`, binary 6 B MSB or ASCII hex) via `mtk_connsys_read_firmware_file()`.
  - Runs bounded-timeout `HCI_Reset (0x0C03)` -> `MTK_SET_BDADDR (0xFC1A)` -> `Read_Local_Version (0x1001)` -> `Read_BD_ADDR (0x1009)` -> `Read_Local_Supported_Features (0x1003)` -> `LE_Read_Buffer_Size (0x2002)` and updates IORegistry `bluetooth` (`local-mac-address`, `hci-version`, `manufacturer`, `le-acl-mtu`).
- **`21H461` `BlueTool`/`bluetoothd` HCI Quirk & 2.4 GHz Coex Engine** (`mtk-bt-quirks=1`, `mtk-bt-coex=1`):
  - Intercepts MT6631's broken `0x0C77` (`Read_Sync_Train_Params`) with synthetic `Command Complete (status=0x01)`.
  - Masks `LMP_SYNC_TRAIN | LMP_SYNC_SCAN` (`0x0C`) in `Read_Local_Extended_Features (0x1004)` Page 2 replies while keeping Secure Connections bits intact.
  - Remaps Broadcom/Apple `0xFC01` (`Write_BD_ADDR`) <-> MTK `0xFC1A` and emulates benign UART-only `0xFC18`/`0xFC27` commands.
  - Clamps 2.4 GHz LE scan duty cycle (`0x200B` & `0x2041`) whenever Wi-Fi (`MTK_CONNSYS_SUBSYS_WIFI`) is active.

## 3. Verified Joint Link with `NativeMtkConnsys`
- `MtkBtConnsysStubs.c` provides **16/16 weak external definitions** matching `drivers/NativeMtkConnsys/MtkConnsys.h` verbatim.
- `scripts/build-native-mtk-bluetooth.py` executes a real `ld64.lld -arch arm64 -r -all_load` joint link of `libNativeMtkBluetooth.a` + `libNativeMtkConnsys.a`, verifying all **16/16** symbols resolve as strong non-weak `T` overrides with **0 duplicate symbols** and **0 unexpected unresolved symbols**.
- **Stage 9 Staging Requirements**: stage stock `soc2_2_ram_{mcu,bt}_1d_1_hdr.bin`, `WMT_SOC.cfg`, and `BT_Addr` under `/private/var/unixnu/firmware/connsys/`, wire `native_mtk_bluetooth_late_probe()` alongside `NativeMtkConnsys`, and stage a `21H461` `BlueTool` XPC bootstrapper reading `kern.mtk_bt_{power_on,boot,firmware}`.
