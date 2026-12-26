# NativeMtkAudioInput — Coolpad CPDAY11 (`MT6789` + `MT6358`/`MT6366`)

Standalone companion driver to `NativeMtkAudio` (`DL1 -> I2S3 -> AW88394` Bottom Speaker)
exposing Coolpad CPDAY11's **Internal Microphone Capture (`UL1`/`VUL12`)** and
**Earpiece / Headphone Playback (`DL2 -> ADDA`)** directly to iPadOS `17.7.11` (`21H461`)
`com.apple.iokit.IOAudio2Family`.

## Verified Hardware Paths (`cpday11.dts`, `ucm2-HiFi.conf`, `mt8186-dai-adda.c`, `mt6358.c`)
- **Microphone Capture (`HPMic`, 48 kHz stereo S16_LE / S32_LE MSB DMA)**:
  - `MT6358`/`MT6366` PMIC codec (`mtk_pwrap_*`): `VAUD28` (`0x1AC4`), `LCLDO_ENC` 1.8 V,
    `MICBIAS0` 1.9 V (`ACC` mode), `AIN0` Main Mic (default) / `AIN2` Sub Mic (`kDataSourceControlID=2`),
    PGA gain `+24 dB` (`4`), `MTKAIF` Protocol 1 TX (`GPIO173..176` func 1).
  - `MT6789` AFE (`0x11210000`): 35 Hz HPF IIR, `AFE_ADDA_UL_SRC_CON0`, `AFE_CONN21/22`
    (`I_ADDA_UL_CH1/2`), `VUL12` 34-bit DMA ring, atomic `AFE_AGENT_ON_SET/CLR` bit `31`.
- **Earpiece (`Receiver`) & Headphone (`Headphone L/R`) Playback (`DL2 -> ADDA`)**:
  - `MT6789` AFE: `DL2` 34-bit DMA ring, atomic `AFE_AGENT_ON_SET/CLR` bit `5`, `AFE_CONN3/4`
    (`I_DL2_CH1/2`), `AFE_ADDA_DL_SRC2_CON0/1` (`48 kHz`, `UP_SAMPLING_RATE_X8`, 2nd-order SDM),
    `GPIO169..172` func 1 (`MOSI`).
  - `MT6358`/`MT6366`: `AUDNCP` 604 kHz charge pump + cap-less LDO + `-1.2 V` NV rail +
    `RCV Mux` (`ZCD_CON3`) or `HPL/HPR Mux` (`ZCD_CON2`) with software + hardware volume sync.
- **Zero Interference with `NativeMtkAudio`**:
  - Uses atomic `AFE_AGENT_ON_SET/CLR` (bits `31` and `5`, never touches `DL1` bit `4`),
    never clears `AFE_DAC_CON0.AFE_ON` or `I2S3`/`CONN0,1`, and marks `IOAudio2Device`
    jump thunks `.weak_definition` so `libNativeMtkAudioInput.a` links cleanly both
    standalone and jointly alongside `libNativeMtkAudio.a` + `libNativeMtkPwrap.a`.

## Boot Arguments
- `mtk-audio-in=0|1` (default `1`) — enable/disable deferred `native_mtk_audio_input_late_probe()`
- `mtk-audio-in-diag=0|1` (default `0`) — verbose diagnostics
- `mtk-audio-in-mic=0|1` (default `0` = Main Mic `AIN0`, `1` = Sub Mic `AIN2`)
- `mtk-audio-in-out=0|1|2` (default `1` = Earpiece `Receiver`, `0` = Mic only, `2` = Headphone)

## Building & Testing
```bash
clang++ -std=c++20 -O2 -g -Wall -Wextra -Werror -Wconversion -fsanitize=address,undefined \
  -Idrivers/NativeMtkAudioInput drivers/NativeMtkAudioInput/Test/audio-in-hw.cpp -o /tmp/test-audin && /tmp/test-audin
python3 scripts/build-native-mtk-audio-input.py --output-dir /tmp/out-mtk-audio-input
```
