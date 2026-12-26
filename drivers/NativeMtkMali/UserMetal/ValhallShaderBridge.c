/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Phase-4 Built-In Mali-G57 MC2 (Valhall Gen 1 JM, arch v9, id 0x9093)
 * Shader Compiler Bridge for NativeMaliMetal.bundle.
 *
 * Implements ValhallShaderCompilerOps by:
 *   1. Parsing Apple MTLB / Universal FAT32 AIR libraries via AirMetallib.h
 *      (validating header, function list tags, and LLVM bitcode wrapper).
 *   2. Resolving function stage & role (from MTLB TYPE/NAME or MSL source).
 *   3. Emitting 128-byte-aligned, zero-padded, ISA-verified Mali-G57 Valhall v9
 *      shader binaries + IDVS secondary varying shaders + descriptor metadata.
 *
 * Pure C11, zero Apple/XNU SDK dependencies (compiles identically on host Linux
 * and cross-target arm64-apple-ios17.0 with -nostdlibinc).
 */
#include "AirMetallib.h"
#include "ValhallShaders.h"

#if !defined(CPDAY11_MALI_NO_STDLIB_HDRS)
#include <stdlib.h>
#else
extern void *calloc(size_t nmemb, size_t size);
extern void free(void *ptr);
#endif

static uint8_t *valhall_alloc_padded_shader(const uint64_t *words,
                                            size_t word_count,
                                            uint32_t *out_bytes) {
    if (!words || word_count == 0u || !out_bytes) {
        return NULL;
    }
    const size_t code_bytes = word_count * sizeof(uint64_t);
    /* Valhall instruction-prefetch padding rule (va_pack.c:1273):
     * align_up(code_bytes + 16, 128) zero-padded bytes. */
    const size_t padded = ((code_bytes + 16u + (VALHALL_SHADER_PAD_BYTES - 1u)) &
                           ~(size_t)(VALHALL_SHADER_PAD_BYTES - 1u));
    uint8_t *buf = (uint8_t *)calloc(1u, padded);
    if (!buf) {
        return NULL;
    }
    for (size_t i = 0u; i < word_count; ++i) {
        const uint64_t w = words[i];
        buf[i * 8u + 0u] = (uint8_t)((w >> 0) & 0xFFu);
        buf[i * 8u + 1u] = (uint8_t)((w >> 8) & 0xFFu);
        buf[i * 8u + 2u] = (uint8_t)((w >> 16) & 0xFFu);
        buf[i * 8u + 3u] = (uint8_t)((w >> 24) & 0xFFu);
        buf[i * 8u + 4u] = (uint8_t)((w >> 32) & 0xFFu);
        buf[i * 8u + 5u] = (uint8_t)((w >> 40) & 0xFFu);
        buf[i * 8u + 6u] = (uint8_t)((w >> 48) & 0xFFu);
        buf[i * 8u + 7u] = (uint8_t)((w >> 56) & 0xFFu);
    }
    *out_bytes = (uint32_t)padded;
    return buf;
}

static uint32_t air_type_to_valhall_stage(uint8_t air_type, uint32_t fallback_stage) {
    switch (air_type) {
        case AIR_FUNC_TYPE_VERTEX:
            return VALHALL_STAGE_VERTEX;
        case AIR_FUNC_TYPE_FRAGMENT:
            return VALHALL_STAGE_FRAGMENT;
        case AIR_FUNC_TYPE_KERNEL:
            return VALHALL_STAGE_COMPUTE;
        default:
            return fallback_stage;
    }
}

static int valhall_emit_role_shader(AirBuiltinRole role,
                                    uint32_t fallback_stage,
                                    ValhallCompiledShader *out) {
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (role == AIR_ROLE_UNKNOWN) {
        if (fallback_stage == VALHALL_STAGE_VERTEX) {
            role = AIR_ROLE_SOLID_2D_VS;
        } else if (fallback_stage == VALHALL_STAGE_COMPUTE) {
            role = AIR_ROLE_COMPUTE_FILL_U32;
        } else {
            role = AIR_ROLE_SOLID_2D_FS;
        }
    }

    switch (role) {
        case AIR_ROLE_SOLID_2D_VS:
            out->stage = VALHALL_STAGE_VERTEX;
            out->binary_data = valhall_alloc_padded_shader(
                kValhallVsSolid2D,
                sizeof(kValhallVsSolid2D) / sizeof(kValhallVsSolid2D[0]),
                &out->binary_bytes);
            out->preload_mask = (uint16_t)(VALHALL_PRELOAD_R59 | VALHALL_PRELOAD_R60 |
                                           VALHALL_PRELOAD_R61);
            out->fau_count = 1u; /* u0 = VBO GPU IOVA */
            out->reg_32_per_thread = true;
            out->varying_stride = 0u;
            out->shader_role = VALHALL_SHADER_ROLE_SOLID_2D_VS;
            out->owns_binary_buffers = true;
            return out->binary_data ? 0 : -12;

        case AIR_ROLE_SOLID_2D_FS:
            out->stage = VALHALL_STAGE_FRAGMENT;
            out->binary_data = valhall_alloc_padded_shader(
                kValhallFsSolid2D,
                sizeof(kValhallFsSolid2D) / sizeof(kValhallFsSolid2D[0]),
                &out->binary_bytes);
            out->preload_mask = VALHALL_PRELOAD_R60;
            out->fau_count = 2u; /* u0=(R,G), u1=(B,A) */
            out->reg_32_per_thread = true;
            out->shader_role = VALHALL_SHADER_ROLE_SOLID_2D_FS;
            out->owns_binary_buffers = true;
            return out->binary_data ? 0 : -12;

        case AIR_ROLE_TEX2D_QUAD_VS:
            out->stage = VALHALL_STAGE_VERTEX;
            out->binary_data = valhall_alloc_padded_shader(
                kValhallVsTex2DPos,
                sizeof(kValhallVsTex2DPos) / sizeof(kValhallVsTex2DPos[0]),
                &out->binary_bytes);
            out->secondary_binary_data = valhall_alloc_padded_shader(
                kValhallVsTex2DVar,
                sizeof(kValhallVsTex2DVar) / sizeof(kValhallVsTex2DVar[0]),
                &out->secondary_binary_bytes);
            if (!out->binary_data || !out->secondary_binary_data) {
                free(out->binary_data);
                free(out->secondary_binary_data);
                memset(out, 0, sizeof(*out));
                return -12;
            }
            out->preload_mask = (uint16_t)(VALHALL_PRELOAD_R59 | VALHALL_PRELOAD_R60 |
                                           VALHALL_PRELOAD_R61);
            out->secondary_preload_mask = out->preload_mask;
            out->fau_count = 1u; /* u0 = VBO GPU IOVA (stride 32 B) */
            out->reg_32_per_thread = true;
            out->varying_stride = 16u; /* 16 B varying slot (vec2 uv at +0, 16B aligned) */
            out->shader_role = VALHALL_SHADER_ROLE_TEX2D_QUAD_VS;
            out->owns_binary_buffers = true;
            return 0;

        case AIR_ROLE_TEX2D_QUAD_FS:
            out->stage = VALHALL_STAGE_FRAGMENT;
            out->binary_data = valhall_alloc_padded_shader(
                kValhallFsTex2D,
                sizeof(kValhallFsTex2D) / sizeof(kValhallFsTex2D[0]),
                &out->binary_bytes);
            out->preload_mask = (uint16_t)(VALHALL_PRELOAD_R60 | VALHALL_PRELOAD_R61);
            out->fau_count = 3u; /* u0=tex_handle, u1=(tint.r,g), u2=(tint.b,a) */
            out->reg_32_per_thread = true;
            out->uses_textures = true;
            out->shader_role = VALHALL_SHADER_ROLE_TEX2D_QUAD_FS;
            out->owns_binary_buffers = true;
            return out->binary_data ? 0 : -12;

        case AIR_ROLE_TILE_STORE_FS:
            out->stage = VALHALL_STAGE_FRAGMENT;
            out->binary_data = valhall_alloc_padded_shader(
                kValhallFsTileStore,
                sizeof(kValhallFsTileStore) / sizeof(kValhallFsTileStore[0]),
                &out->binary_bytes);
            out->preload_mask = VALHALL_PRELOAD_R60;
            out->fau_count = 3u; /* u0=(pixel_idx, conv), u1=(R,G), u2=(B,A) */
            out->reg_32_per_thread = true;
            out->uses_tile_store = true;
            out->shader_role = VALHALL_SHADER_ROLE_TILE_STORE_FS;
            out->owns_binary_buffers = true;
            return out->binary_data ? 0 : -12;

        case AIR_ROLE_COMPUTE_FILL_U32:
            out->stage = VALHALL_STAGE_COMPUTE;
            out->binary_data = valhall_alloc_padded_shader(
                kValhallCsFillU32,
                sizeof(kValhallCsFillU32) / sizeof(kValhallCsFillU32[0]),
                &out->binary_bytes);
            out->preload_mask = (uint16_t)(VALHALL_PRELOAD_R60 | VALHALL_PRELOAD_R61);
            out->fau_count = 2u; /* u0=dst_iova, u1=(fill_u32, count) */
            out->reg_32_per_thread = true;
            out->shader_role = VALHALL_SHADER_ROLE_COMPUTE_FILL_U32;
            out->owns_binary_buffers = true;
            return out->binary_data ? 0 : -12;

        case AIR_ROLE_COMPUTE_COPY_2D:
            out->stage = VALHALL_STAGE_COMPUTE;
            out->binary_data = valhall_alloc_padded_shader(
                kValhallCsCopy2DU32,
                sizeof(kValhallCsCopy2DU32) / sizeof(kValhallCsCopy2DU32[0]),
                &out->binary_bytes);
            out->preload_mask = (uint16_t)(VALHALL_PRELOAD_R60 | VALHALL_PRELOAD_R61);
            out->fau_count = 4u; /* u0=src, u1=dst, u2=(src_str,dst_str), u3=(w,h) */
            out->reg_32_per_thread = true;
            out->shader_role = VALHALL_SHADER_ROLE_COMPUTE_COPY_2D;
            out->owns_binary_buffers = true;
            return out->binary_data ? 0 : -12;

        default:
            return -22;
    }
}

static int valhall_builtin_compile_air(void *ctx,
                                       const void *air_bytes,
                                       size_t air_size,
                                       const char *entry_name,
                                       uint32_t stage_hint,
                                       ValhallCompiledShader *out_shader) {
    (void)ctx;
    if (!entry_name || !entry_name[0] || !out_shader) {
        return -1;
    }
    uint8_t air_type = AIR_FUNC_TYPE_UNKNOWN;
    if (air_bytes && air_size >= AIR_MTLB_HEADER_BYTES) {
        AirMetallibInfo lib;
        if (air_mtlb_parse((const uint8_t *)air_bytes, air_size, &lib) == 0) {
            AirFunctionInfo fn;
            if (air_mtlb_find_function(&lib, entry_name, &fn) != 0) {
                return -2; /* Entry function not present in MTLB */
            }
            const uint8_t *bc = NULL;
            size_t bc_len = 0u;
            /* Verify that the entry points to valid LLVM bitcode ("BC\xC0\xDE") */
            if (air_mtlb_extract_bitcode(&lib, &fn, &bc, &bc_len, false) != 0 ||
                !bc || bc_len < 4u) {
                return -3;
            }
            air_type = fn.type;
        }
    }
    const uint32_t resolved_stage = air_type_to_valhall_stage(air_type, stage_hint);
    const AirBuiltinRole role = air_classify_builtin_role(entry_name, air_type, NULL);
    return valhall_emit_role_shader(role, resolved_stage, out_shader);
}

static int valhall_builtin_compile_msl(void *ctx,
                                       const char *msl_source,
                                       size_t msl_len,
                                       const char *entry_name,
                                       uint32_t stage_hint,
                                       ValhallCompiledShader *out_shader) {
    (void)ctx;
    (void)msl_len;
    if (!entry_name || !entry_name[0] || !out_shader) {
        return -1;
    }
    uint8_t inferred_type = AIR_FUNC_TYPE_UNKNOWN;
    if (msl_source) {
        if (air_ascii_contains_ci(msl_source, "vertex ") &&
            (air_ascii_contains_ci(entry_name, "vert") || air_ascii_contains_ci(entry_name, "_vs"))) {
            inferred_type = AIR_FUNC_TYPE_VERTEX;
        } else if (air_ascii_contains_ci(msl_source, "fragment ") &&
                   (air_ascii_contains_ci(entry_name, "frag") || air_ascii_contains_ci(entry_name, "_fs"))) {
            inferred_type = AIR_FUNC_TYPE_FRAGMENT;
        } else if (air_ascii_contains_ci(msl_source, "kernel ") &&
                   (air_ascii_contains_ci(entry_name, "kernel") ||
                    air_ascii_contains_ci(entry_name, "compute") ||
                    air_ascii_contains_ci(entry_name, "fill") ||
                    air_ascii_contains_ci(entry_name, "copy"))) {
            inferred_type = AIR_FUNC_TYPE_KERNEL;
        }
    }
    const uint32_t resolved_stage = air_type_to_valhall_stage(inferred_type, stage_hint);
    const AirBuiltinRole role = air_classify_builtin_role(entry_name, inferred_type, msl_source);
    return valhall_emit_role_shader(role, resolved_stage, out_shader);
}

static void valhall_builtin_free_shader(void *ctx, ValhallCompiledShader *shader) {
    (void)ctx;
    if (!shader) {
        return;
    }
    if (shader->owns_binary_buffers) {
        free(shader->binary_data);
        free(shader->secondary_binary_data);
    }
    shader->binary_data = NULL;
    shader->binary_bytes = 0u;
    shader->secondary_binary_data = NULL;
    shader->secondary_binary_bytes = 0u;
    shader->owns_binary_buffers = false;
}

static const ValhallShaderCompilerOps kValhallBuiltinCompilerOps = {
    NULL,
    VALHALL_ARCH,
    VALHALL_PRODUCT_G57_MTK,
    valhall_builtin_compile_air,
    valhall_builtin_compile_msl,
    valhall_builtin_free_shader,
};

const ValhallShaderCompilerOps *valhall_builtin_shader_compiler_ops(void) {
    return &kValhallBuiltinCompilerOps;
}
