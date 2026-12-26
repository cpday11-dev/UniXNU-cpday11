/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Real ARM Mali-G57 MC2 (Valhall Gen 1 JM, arch v9, id 0x9093 r0p1) executable
 * shader kernels for NativeMaliMetal.bundle Phase-4 Shader Engine.
 *
 * Every single 64-bit Valhall instruction word below was assembled and
 * round-trip verified bit-for-bit against Mesa's official Valhall ISA spec:
 *   nura/repos/mali-panvk/src/panfrost/compiler/bifrost/valhall/ISA.xml
 *   nura/repos/mali-panvk/src/panfrost/compiler/bifrost/valhall/asm.py
 *   nura/repos/mali-panvk/src/panfrost/compiler/bifrost/valhall/disasm.py
 *
 * Shader Padding Invariant (va_pack.c:1272-1277):
 *   Every shader binary is zero-padded to >= (code_bytes + 16) aligned to 128 B
 *   so hardware instruction prefetch never faults on trailing words.
 */
#ifndef CPDAY11_VALHALL_V9_SHADERS_H
#define CPDAY11_VALHALL_V9_SHADERS_H

#include "ValhallDesc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VALHALL_SHADER_PAD_BYTES 128u

/* Valhall v9 Preload register bitmasks (v9.xml:911-922, compiler.h:1173-1238) */
#define VALHALL_PRELOAD_R59      (UINT16_C(1) << 11) /* VS: internal_id; FS: pos_xy */
#define VALHALL_PRELOAD_R60      (UINT16_C(1) << 12) /* VS: vertex_id; FS: coverage; CS: gid.x */
#define VALHALL_PRELOAD_R61      (UINT16_C(1) << 13) /* VS: instance_id; FS: sample/bary; CS: gid.y */
#define VALHALL_PRELOAD_R62      (UINT16_C(1) << 14) /* CS: gid.z */

/* Valhall v9 packed texture/sampler handle for TEX_SINGLE (pan_nir_lower_tex.c:752):
 *   bits [31:27]=tex_table, [25:16]=tex_index, [15:11]=samp_table, [9:0]=samp_index */
static inline uint32_t valhall_pack_tex_handle(uint32_t tex_table, uint32_t tex_idx,
                                               uint32_t samp_table, uint32_t samp_idx) {
    return ((tex_table & 0x1Fu) << 27) | ((tex_idx & 0x3FFu) << 16) |
           ((samp_table & 0x1Fu) << 11) | (samp_idx & 0x3FFu);
}

/* Default resource table 0 layout for Textured Quad FS:
 *   descriptor[0] = ValhallTextureDesc (32 B)
 *   descriptor[1] = ValhallSamplerDesc (32 B) */
#define VALHALL_TEX2D_DEFAULT_HANDLE  UINT32_C(0x00000001) /* table 0, tex 0, table 0, samp 1 */

/* Pixel indices descriptor for ST_TILE on current pixel, RT0, sample 0 (pan_nir.h:19-26):
 *   byte 0 = sample (0), byte 1 = rt (0), byte 2 = x (0), byte 3 = y (255 = current pixel) */
#define VALHALL_TILE_PIXEL_CURRENT_RT0 UINT32_C(0xFF000000)

/* ============================================================================
 * 1. Solid-Color 2D Vertex Position Shader (JS1 MALLOC_VERTEX_JOB.Position)
 *    ABI:
 *      Preload: R59 (internal_id), R60 (vertex_id), R61 (instance_id) = 0x3800
 *      FAU u0 (64-bit): VBO GPU IOVA (stride 16 B: float4 clip position x,y,z,w)
 *      Output: IDVS hardware buffer (table 0xD, index 0x0), 16 B position slot
 * ============================================================================ */
static const uint64_t kValhallVsSolid2D[] = {
    UINT64_C(0x01A3C60020477C80), /* SHADDX.u64 [r6:r7], u0, [r60^:r61^].w0, shift:0x4 */
    UINT64_C(0x006080F838000046), /* LOAD.i128.unsigned.slot0 @r0:r1:r2:r3, [r6^:r7^], offset:0 */
    UINT64_C(0x185E840440000D7B), /* LEA_BUF_IMM.slot1.wait01 @r4:r5, r59^, table:0xD, index:0x0 */
    UINT64_C(0x7861400839000044), /* STORE.i128.istream.slot0.end @r0:r1:r2:r3, [r4^:r5^], offset:0 */
};

/* ============================================================================
 * 2. Solid-Color 2D Fragment Shader (JS0 DCD.Shader)
 *    ABI:
 *      Preload: R60 (cumulative_coverage) = 0x1000
 *      FAU u0: (R, G) f32, u1: (B, A) f32 (fau_count = 2)
 *      Output: ATEST + fixed-function BLEND to RT0 (with blend-shader trampoline)
 * ============================================================================ */
static const uint64_t kValhallFsSolid2D[] = {
    UINT64_C(0x6891C00000000080), /* MOV.i32.discard r0, u0.w0 */
    UINT64_C(0x0091C10000000081), /* MOV.i32 r1, u0.w1 */
    UINT64_C(0x0091C20000000082), /* MOV.i32 r2, u1.w0 */
    UINT64_C(0x4091C30000000083), /* MOV.i32.wait0126 r3, u1.w1 */
    UINT64_C(0x087DBC0200EA033C), /* ATEST.wait0 @r60, r60, r3, atest_datum.w0 */
    UINT64_C(0x4800C00000000000), /* NOP.wait */
    UINT64_C(0x787F4008323C00F0), /* BLEND.slot0.v4.f32.end @r0:r1:r2:r3, blend_descriptor_0.w0, r60, target:0x0 */
    UINT64_C(0x0110F600000000C0), /* IADD_IMM.i32 r54, 0x0, #0x0 */
    UINT64_C(0x082FC1100000F1C0), /* BRANCHZI.eq.absolute.wait0 0x0, blend_descriptor_0.w1 */
};

/* ============================================================================
 * 3. Textured BGRA8 2D Quad Vertex Position + Varying Shaders
 *    ABI:
 *      Preload: R59, R60, R61 = 0x3800
 *      FAU u0 (64-bit): VBO GPU IOVA (stride 32 B: float4 pos @ +0, float2 uv @ +16)
 *      MALLOC_VERTEX_JOB.Allocation: vertex_packet_stride = 32, vertex_attribute_stride = 16
 * ============================================================================ */
static const uint64_t kValhallVsTex2DPos[] = {
    UINT64_C(0x01A3C60020577C80), /* SHADDX.u64 [r6:r7], u0, [r60^:r61^].w0, shift:0x5 */
    UINT64_C(0x006080F838000046), /* LOAD.i128.unsigned.slot0 @r0:r1:r2:r3, [r6^:r7^], offset:0 */
    UINT64_C(0x185E840440000D7B), /* LEA_BUF_IMM.slot1.wait01 @r4:r5, r59^, table:0xD, index:0x0 */
    UINT64_C(0x7861400839000044), /* STORE.i128.istream.slot0.end @r0:r1:r2:r3, [r4^:r5^], offset:0 */
};

static const uint64_t kValhallVsTex2DVar[] = {
    UINT64_C(0x01A3C60020577C80), /* SHADDX.u64 [r6:r7], u0, [r60^:r61^].w0, shift:0x5 */
    UINT64_C(0x006080F428001046), /* LOAD.i64.unsigned.slot0 @r0:r1, [r6^:r7^], offset:16 */
    UINT64_C(0x185E840440000D7B), /* LEA_BUF_IMM.slot1.wait01 @r4:r5, r59^, table:0xD, index:0x0 */
    UINT64_C(0x786140042A000044), /* STORE.i64.estream.slot0.end @r0:r1, [r4^:r5^], offset:0 */
};

/* ============================================================================
 * 4. Textured BGRA8 2D Quad Fragment Shader (QuartzCore / CoreUI Workhorse)
 *    ABI:
 *      Preload: R60 (coverage), R61 (sample/bary) = 0x3000
 *      Resources: table 0 = [ValhallTextureDesc (0), ValhallSamplerDesc (1)]
 *      FAU u0.w0: packed tex/sampler handle (VALHALL_TEX2D_DEFAULT_HANDLE = 0x1), u0.w1 = 0
 *      FAU u1: (tint.r, tint.g) f32, u2: (tint.b, tint.a) f32 (default 1,1,1,1; fau_count = 3)
 *      Pipeline: LD_VAR_BUF_IMM(uv) -> TEX_SINGLE(2D) -> FMA(tint) -> ATEST -> BLEND
 * ============================================================================ */
static const uint64_t kValhallFsTex2D[] = {
    UINT64_C(0x085C84341200003D), /* LD_VAR_BUF_IMM.f32.slot0.v2.src_f32.center.clobber.wait0 @r4:r5, r61, index:0x0 */
    UINT64_C(0x0928443417C00080), /* TEX_SINGLE.slot0.f.32.2d.zero.wait0 @r0:r1:r2:r3, @r4:r5, u0 */
    UINT64_C(0x68B2C00400C08240), /* FMA.f32.discard r0, r0^, u1.w0, 0x0.neg */
    UINT64_C(0x00B2C10400C08341), /* FMA.f32 r1, r1^, u1.w1, 0x0.neg */
    UINT64_C(0x00B2C20400C08442), /* FMA.f32 r2, r2^, u2.w0, 0x0.neg */
    UINT64_C(0x40B2C30400C08543), /* FMA.f32.wait0126 r3, r3^, u2.w1, 0x0.neg */
    UINT64_C(0x087DBC0200EA033C), /* ATEST.wait0 @r60, r60, r3, atest_datum.w0 */
    UINT64_C(0x4800C00000000000), /* NOP.wait */
    UINT64_C(0x787F4008323C00F0), /* BLEND.slot0.v4.f32.end @r0:r1:r2:r3, blend_descriptor_0.w0, r60, target:0x0 */
    UINT64_C(0x0110F600000000C0), /* IADD_IMM.i32 r54, 0x0, #0x0 */
    UINT64_C(0x082FC1100000F1C0), /* BRANCHZI.eq.absolute.wait0 0x0, blend_descriptor_0.w1 */
};

/* ============================================================================
 * 5. Direct Tilebuffer Store Fragment Shader (ATEST + ST_TILE)
 *    ABI:
 *      Preload: R60 (coverage) = 0x1000
 *      FAU u0.w0: pixel_indices (VALHALL_TILE_PIXEL_CURRENT_RT0 = 0xFF000000)
 *      FAU u0.w1: internal conversion (VALHALL_CONV_RGBA8_TB = 0x000ED000)
 *      FAU u1: (R, G) f32, u2: (B, A) f32 (fau_count = 3)
 * ============================================================================ */
static const uint64_t kValhallFsTileStore[] = {
    UINT64_C(0x6891C00000000082), /* MOV.i32.discard r0, u1.w0 */
    UINT64_C(0x0091C10000000083), /* MOV.i32 r1, u1.w1 */
    UINT64_C(0x0091C20000000084), /* MOV.i32 r2, u2.w0 */
    UINT64_C(0x4091C30000000085), /* MOV.i32.wait0126 r3, u2.w1 */
    UINT64_C(0x087DBC0200EA033C), /* ATEST.wait0 @r60, r60, r3, atest_datum.w0 */
    UINT64_C(0x4800C00000000000), /* NOP.wait */
    UINT64_C(0x7879400832813C80), /* ST_TILE.slot0.v4.f32.end @r0:r1:r2:r3, u0.w0, r60, u0.w1 */
};

/* ============================================================================
 * 6. Compute Buffer Fill u32 Kernel (JS2 COMPUTE_JOB)
 *    ABI:
 *      Preload: R60 (GLOBAL_ID_0), R61 (GLOBAL_ID_1) = 0x3000
 *      FAU u0: dst_base GPU IOVA (64-bit)
 *      FAU u1.w0: uint32_t fill_value, u1.w1: uint32_t element_count (fau_count = 2)
 * ============================================================================ */
static const uint64_t kValhallCsFillU32[] = {
    UINT64_C(0x00F0C20480C0833C), /* ICMP_OR.u32.lt.m1 r2, r60, u1.w1, 0x0 */
    UINT64_C(0x501FC01000000342), /* BRANCHZ.eq.reconverge r2^, offset:3 */
    UINT64_C(0x01A3C40020277C80), /* SHADDX.u64 [r4:r5], u0, [r60^:r61^].w0, shift:0x2 */
    UINT64_C(0x0091C00000000082), /* MOV.i32 r0, u1.w0 */
    UINT64_C(0x5061400218000044), /* STORE.i32.slot0.reconverge @r0, [r4^:r5^], offset:0 */
    UINT64_C(0x7800C00000000000), /* NOP.end */
};

/* ============================================================================
 * 7. Compute 2D Pixel Copy u32 Kernel (JS2 COMPUTE_JOB)
 *    ABI:
 *      Preload: R60 (GLOBAL_ID_0 = x), R61 (GLOBAL_ID_1 = y) = 0x3000
 *      FAU u0: src_base GPU IOVA (64-bit)
 *      FAU u1: dst_base GPU IOVA (64-bit)
 *      FAU u2.w0: src_stride_pixels, u2.w1: dst_stride_pixels
 *      FAU u3.w0: width_pixels,      u3.w1: height_pixels (fau_count = 4)
 * ============================================================================ */
static const uint64_t kValhallCsCopy2DU32[] = {
    UINT64_C(0x00F0C20480C0863C), /* ICMP_OR.u32.lt.m1 r2, r60, u3.w0, 0x0 */
    UINT64_C(0x00F0C2048142873D), /* ICMP_AND.u32.lt.m1 r2, r61, u3.w1, r2^ */
    UINT64_C(0x501FC01000000942), /* BRANCHZ.eq.reconverge r2^, offset:9 */
    UINT64_C(0x0091C500000000C0), /* MOV.i32 r5, 0x0 */
    UINT64_C(0x00A0C400000A843D), /* IMUL.i32 r4, r61, u2.w0 */
    UINT64_C(0x00A0C40000003C44), /* IADD.u32 r4, r4^, r60 */
    UINT64_C(0x01A3C60020270480), /* SHADDX.u64 [r6:r7], u0, [r4:r5].w0, shift:0x2 */
    UINT64_C(0x0860808218000046), /* LOAD.i32.unsigned.slot0.wait0 @r0, [r6^:r7^], offset:0 */
    UINT64_C(0x00A0C400000A857D), /* IMUL.i32 r4, r61^, u2.w1 */
    UINT64_C(0x00A0C40000007C44), /* IADD.u32 r4, r4^, r60^ */
    UINT64_C(0x01A3C60020274482), /* SHADDX.u64 [r6:r7], u1, [r4^:r5^].w0, shift:0x2 */
    UINT64_C(0x5061400218000046), /* STORE.i32.slot0.reconverge @r0, [r6^:r7^], offset:0 */
    UINT64_C(0x7800C00000000000), /* NOP.end */
};

/* ============================================================================
 * 8. Valhall v9 Instruction Decode Sanity Inspector (Pure C11/C++20)
 * ============================================================================ */

typedef struct ValhallInstrSummary {
    uint16_t opcode;      /* bits [56:48] */
    uint8_t  fau_page;    /* bits [58:57] */
    uint8_t  flow;        /* bits [62:59] */
    bool     is_end;      /* flow == 0xF (VA_FLOW_END) */
    bool     is_wait;     /* flow in 1..9 */
    bool     is_discard;  /* flow == 0xD */
    bool     is_reconv;   /* flow == 0xA */
} ValhallInstrSummary;

static inline ValhallInstrSummary valhall_decode_instr_summary(uint64_t word) {
    ValhallInstrSummary s;
    s.opcode = (uint16_t)((word >> 48) & 0x1FFu);
    s.fau_page = (uint8_t)((word >> 57) & 0x3u);
    s.flow = (uint8_t)((word >> 59) & 0xFu);
    s.is_end = (s.flow == 0xFu);
    s.is_wait = (s.flow >= 1u && s.flow <= 9u);
    s.is_discard = (s.flow == 0xDu);
    s.is_reconv = (s.flow == 0xAu);
    return s;
}

/* Built-in Phase-4 Valhall v9 compiler ops implemented in ValhallShaderBridge.c */
const ValhallShaderCompilerOps *valhall_builtin_shader_compiler_ops(void);

#ifdef __cplusplus
}
#endif

#endif /* CPDAY11_VALHALL_V9_SHADERS_H */
