# NativeMtkAudio — Coolpad CPDAY11 (`MT6789`) Speaker Driver

Pure-kernel `IOAudio2Device` bottom-speaker driver for Coolpad CPDAY11 (`MediaTek MT6789`) on UniXNU (`iPadOS 17.7.11`, `21H461`, `arm64`).

## Hardware Audio Path
```
CoreAudio (audiomxd / HALS_IOA2Engine)
  └─ 48 kHz stereo S16_LE 4096-frame shared ring (16 KiB, kIOMemoryKernelUserShared)
       └─ 5 ms IOWorkLoop/IOTimerEventSource pump (Q15 linear-in-dB -36..0 dB, S16 -> MSB S32_LE)
            └─ MT6789 AFE DL1 (AFE_AGENT_ON@0x11211B00 bit 4, 32 KiB 34-bit contiguous DMA)
                 └─ Crossbar AFE_CONN0[5]/CONN1[6] + AFE_CONN_24BIT -> I2S3 (AFE_I2S_CON3, 48 kHz 32-bit)
                      ├─ APLL2 = 196.608 MHz (PCW=0x3C7EA932, postdiv=8) -> I2S3 MCLK = 6.144 MHz (/32)
                      ├─ GPIO50/51/52 (I2S3_DO/BCK/LRCK), GPIO136/137 (I2C3), GPIO35 (AW88394 RST)
                      └─ Awinic AW88394 @ I2C3 (0x11015000) addr 0x34 (ID 0x2049, 47-reg DSP-bypass mode)
```

## Key Design Points
- **DSP-bypass mode (`REG 0x04 |= BIT(2)`)**: Uses the exact 47-register Music profile from CPDAY11 `aw88395_acf.bin` (`@ 0x26C`), avoiding any 36 KB DSP firmware upload.
- **Pop-free clock/PA sequencing**:
  - `startIOEngine()`: starts `DL1` (`AFE_AGENT_ON` bit 4) + `I2S3` (`AFE_I2S_CON3`) FIRST, then clears `PWDN`, polls `SYSST (0x01) & 0x0011 == 0x0011` (with `CCO_MUX` mode-2 fallback), clears `AMPPD`, polls `SYSST & 0x0311 == 0x0311`, and clears `HMUTE`.
  - `stopIOEngine()`: sets `HMUTE -> AMPPD -> PWDN` strictly BEFORE stopping `DL1` and `I2S3`.
- **`21H461` `IOAudio2Device` ABI**: Audited directly against `stage7_esp/EFI/UniXNU/Payloads/kernel.macho` (`sizeof(IOAudio2Device) == 0xe8`, `sizeof(IOAudio2EngineStatus) == 0x28`, 197 vtable slots, non-PAC `arm64` slide-adjusted thunks in `audio2-original-bindings.o`).
- **Deferred metaclass & QEMU guard**: Zero `__DATA,__mod_init_func`; `native_mtk_audio_late_probe()` checks `SPM_PWR_STATUS`/`PIO_DIN0` `0xFFFFFFFF` first (clean no-op on QEMU), loads `com.apple.iokit.IOAudio2Family`, verifies runtime `getClassSize() == 0xe8`, and registers via `OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...)`.

## Boot Arguments
- `mtk-audio=0`: disable probe (`stage=1`). Default is `1`.
- `mtk-audio-diag=1`: verbose `startIOEngine`/`stopIOEngine` diagnostics.

## Build & Host Verification
```bash
# Host ASan/UBSan tests (C++20) + strict C11 header check:
clang++ -std=c++20 -O2 -Wall -Wextra -Werror -Wconversion -fsanitize=address,undefined \
    -I drivers/NativeMtkAudio drivers/NativeMtkAudio/Test/afe-audio.cpp -o /tmp/afe-audio && /tmp/afe-audio

# Cross-compile arm64-apple-ios17.0 archive + 21H461 ABI audit + symbol check:
python3 scripts/build-native-mtk-audio.py --output-dir /tmp/mtk-audio-out
```
