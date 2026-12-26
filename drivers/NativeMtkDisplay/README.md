# `NativeMtkDisplay` — Coolpad CPDAY11 (`MT6789`) Hardware Display Engine

Deferred, zero-constructor IOKit driver for the MediaTek MT6789 display pipeline (`mmsys@14000000`, `disp_mutex0@14001000`, `disp_ovl0@14005000`, `disp_ovl0_2l@14006000`, `disp_rdma0@14007000`, `dsi0@14013000`) and Ilitek `IL79505A` `720x1158` MIPI-DSI panel.

## Capabilities
- **Safe QEMU & Clock-Gate Guard**: probes ONLY `mmsys@14000000` (`CG_CON0`/`CG_CON1`/`OVL_CON`) before metaclass registration; maps `0x1400xxxx` submodules strictly when their active-low `CG_CON0` clock bit is un-gated (never touches unmapped/gated `0x14006000` `disp_ovl0_2l`).
- **Hardware OVL Constant-Alpha Bypass**: clears `OVL_CON_AEN` (bit 8), sets constant alpha `0xFF`, sets `OVL_CONST_BLEND` (bit 28 of `OVL_L_PITCH`), and sets `ROI_BGCLR = 0xFF000000` under `DISP_MUTEX0` shadow lock. Exposes `native_mtk_display_alpha_bypass_active()`.
- **Atomic Scanout Flip**: updates `OVL_L_ADDR` (`0x0F40 + 0x20*n`, strictly validated 32-bit 16 B-aligned physical address) + optional stride/FourCC via `DISP_MUTEX0` lock/release (`native_mtk_display_flip_scanout()`).
- **Hardware VSync Hook**: `DISP_RDMA0` `FRAME_END` / `DSI0` `VM_DONE` polling (`native_mtk_display_wait_vsync()`, `native_mtk_display_vsync_state()`, `native_mtk_display_register_vsync_cb()`).
- **IL79505A DSI0 LP Sleep/Wake**: opt-in (`mtk-disp-dsi-sleep=1`) LP11 DCS `0x28`/`0x10` <-> `0x11`/`0x29` sequence (`native_mtk_display_set_power()`) preserving panel bias/calibration.

## Runtime Boot-Args
- `mtk-disp=0|1` (default `1`): enable/disable driver
- `mtk-disp-alpha-bypass=0|1` (default `1`): enable hardware constant-alpha bypass on start
- `mtk-disp-vsync-poll=0|1` (default `0`): enable 16 ms workloop RDMA0/DSI0 VSync telemetry poll
- `mtk-disp-dsi-sleep=0|1` (default `0`): opt-in DSI0 LP sleep/wake on `native_mtk_display_set_power()`
- `mtk-disp-diag=0|1` (default `0`): verbose diagnostics
