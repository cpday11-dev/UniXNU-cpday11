# `cpday11-icon-cpu` — 21H461 CPU-GOP Settings Icon Shim (Linux Builder)

Pure-C99 userspace compatibility shim and rootless Linux cross-builder for iPadOS 17.7.11 (`21H461`, `arm64`) on Coolpad CPDAY11 before `NativeMtkMali` Metal lands.

## Why It Exists
- On `21H461`, `iconservicesagent` renders Settings sidebar / sub-item SF Symbol graphic variants through `ISCompositor` (`_renderingMode = 1`) -> `_CUIGraphicVariantVectorGlyph::_createGraphicVariantImageAtScale:...` (`CoreUI`, `0x1a318679c`) -> `+[CUIShapeEffectStack sharedCIContext]` (`0x1a31d7b20`).
- Under CPU-GOP without GPU acceleration, our `text_fixup` returns `nil` from `sharedCIContext` to avoid `CI::GLContext::init+0xdc` `SIGSEGV`, which leaves graphic-variant SF Symbols blank.
- `Cpday11IconCpu.c` runs strictly inside `iconservicesagent`, verifies exact `21H461` `IconServices` (`5bb7473e-...`) and `CoreUI` (`d62914c6-...`) `LC_UUID`s, method encodings, slid IMP addresses, and ARM64 prologue bytes, then forces `ISCompositor::renderingMode = 0` and composites the already-CG-rasterized background + symbol `CGImageRef`s via `CGBitmapContext`.

## Build & Verify (100% Linux, Zero Xcode/SDK)
```bash
python3 tools/cpday11-icon-cpu/build.py \
  --clone-agent /home/mahoshojohcg/cpday11/unixnu/ipsw_cache/ipsw/21H461/044-76040-038.dmg \
  --append-trustcache /home/mahoshojohcg/cpday11/unixnu/ipsw_cache/ipsw/21H461/trustcache.bundle
```
All outputs are written strictly under `/home/mahoshojohcg/cpday11/unixnu/work/icon-cpu/`. Zero binaries are placed inside `UniXNU-cpday11/`.
