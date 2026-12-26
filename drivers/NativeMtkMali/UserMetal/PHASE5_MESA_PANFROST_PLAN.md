# Phase-5 Standalone Cross-Compilation Plan: Mesa `libpanfrost_compiler.a` + AIR -> NIR -> Valhall v9

## Goal
Replace Phase 4's verified built-in Mali-G57 Valhall v9 shader table (`ValhallShaderBridge.c`) with an arbitrary dynamic shader compiler inside `NativeMaliMetal.bundle` (or a sibling helper dylib staged under `/private/var/ngpu/addons/`) supporting all 167 `QuartzCore`, 73 `RenderBox`, and 763 `CoreImage` AIR functions on `iPadOS 17.7.11` (`21H461`, non-PAC `arm64`, 4 KiB pages) targeting **ARM Mali-G57 MC2 (`arch=9`, `0x9093 r0p1`)**.

## Compiler Pipeline
```
Apple MTLB / FAT32 (.metallib)
   │  AirMetallib.h (Phase 4 — already verified against 21H461 QuartzCore/RenderBox/CoreImage)
   ▼
LLVM 17–24 Bitcode (air64-apple-ios17.7.0)
   │  AIR-to-NIR Frontend (LLVM BitcodeReader -> NIR SSA builder)
   ▼
NIR (nir_shader)
   │  pan_preprocess_nir(nir, /*arch=*/9)
   │  pan_nir_collect_varyings / pan_nir_lower_{vs_inputs,vs_outputs,fs_inputs,fs_outputs,tex}
   │  pan_postprocess_nir(nir, /*arch=*/9)
   ▼
Mesa Bifrost/Valhall Backend (libpanfrost_compiler.a, arch=9, product=0x9093)
   │  pan_shader_compile(nir, &inputs, &binary, &info)
   │    -> bifrost_compile.c -> va_lower_isel.c -> bi_ra.c
   │    -> va_insert_flow.c -> va_merge_flow.c -> va_pack.c
   ▼
128B-aligned Valhall v9 machine code + ValhallCompiledShader metadata
   │  registered via native_mali_register_shader_compiler(&kMesaPanfrostOps)
   ▼
NativeMaliMetal.bundle -> NativeMtkMaliAccelerator (IOAcceleratorES) -> Mali-G57 MC2
```

## Exact Mesa Static Archives Required (`nura/repos/mali-panvk/`)
From Mesa's Meson graph (`src/panfrost/compiler/meson.build` and `src/panfrost/compiler/bifrost/meson.build`), compiling **ONLY** the compiler backend (zero Vulkan/Gallium/DRM/LLVM/Rust runtime dependencies!) requires 5 static archives:

1. `src/util/libmesa_util.a` (minimal `ralloc`, `u_dynarray`, `hash_table`, `bitset`, `u_math`, `blob`, `half_float` — disable `zstd`, `zlib`, `libxml2`, `futex`).
2. `src/compiler/nir/libnir.a` + `src/compiler/libcompiler.a` (core NIR IR, algebraic opts, SSA lowering, `shader_enums`).
3. `src/panfrost/model/libpanfrost_model.a` (`pan_model.c` — GPU ID `0x9093` Mali-G57 quirks & properties).
4. `src/panfrost/compiler/bifrost/libpanfrost_bifrost.a` (44 `.c` files + 7 Python-generated C/H files from `valhall/ISA.xml` and `IR_pseudo.xml`; set `-Dpanfrost-disassemble=false` for release builds to save ~300 KiB).
5. `src/panfrost/compiler/libpanfrost_compiler.a` (23 `pan_nir_*.c` + `pan_compiler.c`; disable `-Dwith_panfrost_rust=false` so Kraid/5th-Gen Rust is excluded — Mali-G57 is 4th-Gen Valhall v9 pure C!).

## Meson Cross-File for Linux -> `arm64-apple-ios17.0` (Non-PAC `21H461`)
Use `/home/mahoshojohcg/cpday11/unixnu/toolchain/llvm/bin/clang-24` + `/usr/bin/ld64.lld` + iOS 17.0 minimal C-library headers (matching `UniXNU/scripts/build-native-metal-plugin.py` pattern, but with `-target arm64-apple-ios17.0` instead of `arm64e`!):

- **Cross target**: `cpu_family = 'aarch64'`, `cpu = 'arm64'`, `system = 'darwin'`, `endian = 'little'`.
- **C/C++ flags**:
  `-target arm64-apple-ios17.0 -miphoneos-version-min=17.0 -O2 -fno-exceptions -fno-rtti -fvisibility=hidden -D_DARWIN_C_SOURCE -DHAVE_PTHREAD -DHAVE_TIMESPEC_GET`
  (NO `-mbranch-protection` / NO PAC because `21H461` is non-PAC `arm64`!).
- **Meson options**:
  `-Dplatforms= -Dgallium-drivers= -Dvulkan-drivers= -Dglx=disabled -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false -Dllvm=disabled -Dvalgrind=disabled -Dzstd=disabled -Dzlib=disabled -Dxmlconfig=disabled -Dbuild-tests=false -Dtools=panfrost`
  Then invoke `ninja src/panfrost/compiler/libpanfrost_compiler.a src/panfrost/model/libpanfrost_model.a src/compiler/nir/libnir.a src/util/libmesa_util.a`.
- **Expected Footprint**: ~2.4–3.2 MiB stripped inside `NativeMaliMetal.bundle` (with `-dead_strip` via `ld64.lld`), 4 KiB-paged `CS_ADHOC` signed identically via `scripts/build-native-mali-metal.py`.

## AIR-to-NIR Frontend Bridge (`21H461` Specifics)
Auditing `QuartzCore.framework/default.metallib` (167 functions, 41 VS / 111 FS / 15 CS) and `RenderBox.framework/default.metallib` (73 functions, 22 VS / 33 FS / 18 Visible) confirmed:
- Target triple is always **`air64-apple-ios17.7.0`** (`AIR v2.6`, `Metal v3.1`, LLVM bitcode wrapper `0x0B17C0DE`).
- Either:
  1. **Offline/Runtime Pre-Compile Cache** (matching `UniXNU`'s `prime-list.txt` design): cross-compile the ~240 static system shaders from `QuartzCore` + `RenderBox` on host Linux using `llvm-24` + `air-to-nir` + host `libpanfrost_compiler.a(arch=9)` into a compact `valhall-v9-cache.bin` keyed by the 32-byte `MTLB` `HASH` tag (zero LLVM footprint on device! Fast O(1) lookup by `fn.hash`!), **AND**
  2. **On-Device Dynamic Fallback**: link minimal `libLLVMCore` + `libLLVMBitReader` (or lightweight standalone LLVM bitstream reader) + `air-to-nir` + `libpanfrost_compiler.a` for runtime `newLibraryWithSource:` / third-party app `.metallib` shaders, registering its `ValhallShaderCompilerOps` via `native_mali_register_shader_compiler()`.

## Integration Seam Already Ready (Phase 4)
`NativeMaliMetalPlugin.m` and `ValhallDesc.h` already support full IDVS (`MALLOC_VERTEX_JOB` Position + Varying binaries), `ValhallResourceDesc` tables, `ValhallTextureDesc` + `ValhallGenericPlaneDesc` + `ValhallSamplerDesc`, fixed-function `ValhallBlendDesc`, `FAU` uniform uploads, and `ValhallComputeJob`. Phase 5 simply plugs a `ValhallShaderCompilerOps` implementation into `native_mali_register_shader_compiler()` without changing a single kernel ioctl or ObjC Metal API entry point.
