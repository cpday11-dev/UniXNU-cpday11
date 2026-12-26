// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host C++20 (+ ASan/UBSan) verification suite for Phase-3 + Phase-4 NativeMaliMetal:
//   1. ValhallDesc.h: bit-exact verification against Mesa v9.xml (Mali-G57 0x9093)
//      including MallocVertexJob (384B), Resource, GenericPlane, Texture, Sampler,
//      DepthStencil, fixed-function Blend (Opaque/AlphaOver/PremulOver), and 2D Clear.
//   2. AirMetallib.h: FAT32 universal + standalone MTLB v2.7 container parser,
//      function tags (NAME/TYPE/VERS/HASH/OFFT/MDSZ/BITC/RFLT/RLST/UUID/ENDT),
//      SHA-256 verification, LLVM bitcode unwrapping (0x0B17C0DE -> BC\xC0\xDE),
//      malformed/corrupt rejection, AND optional audit of real 21H461 metallibs!
//   3. ValhallShaders.h + ValhallShaderBridge.c: compiles Solid 2D, Textured BGRA8
//      Quad (IDVS Position + Varying + TEX_SINGLE/ATEST/BLEND), Direct ST_TILE,
//      and Compute Fill/2D Copy shaders, runs Valhall v9 instruction decode sanity
//      checks, and verifies 128B zero-padding + zero leaks under ASan/UBSan.
//   4. MaliKernelBridge.h: end-to-end mock NativeMtkMaliUserClient simulation across
//      JS0 (Fragment), JS1 (MallocVertex + Tiler), and JS2 (Compute + FAU).

#include "../AirMetallib.h"
#include "../MaliKernelBridge.h"
#include "../ValhallDesc.h"
#include "../ValhallShaders.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

uint64_t rd64le(const uint8_t *p) {
    uint64_t v = 0u;
    memcpy(&v, p, sizeof(v));
    return v;
}

void pushU16LE(std::vector<uint8_t> &b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void pushU32LE(std::vector<uint8_t> &b, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (i * 8u)) & 0xFFu));
}

void pushU32BE(std::vector<uint8_t> &b, uint32_t v) {
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    b.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void pushU64LE(std::vector<uint8_t> &b, uint64_t v) {
    for (unsigned i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>((v >> (i * 8u)) & 0xFFu));
}

void pushTag(std::vector<uint8_t> &b, const char tag[4], const void *data, uint16_t len) {
    b.insert(b.end(), reinterpret_cast<const uint8_t *>(tag),
             reinterpret_cast<const uint8_t *>(tag) + 4);
    pushU16LE(b, len);
    const auto *p = static_cast<const uint8_t *>(data);
    b.insert(b.end(), p, p + len);
}

std::vector<uint8_t> makeBitcodeWrapper(const char *tagPayload) {
    std::vector<uint8_t> bc;
    pushU32LE(bc, AIR_BC_RAW_MAGIC);
    const size_t n = std::strlen(tagPayload);
    bc.insert(bc.end(), reinterpret_cast<const uint8_t *>(tagPayload),
              reinterpret_cast<const uint8_t *>(tagPayload) + n);
    while ((bc.size() & 3u) != 0u) bc.push_back(0u);

    std::vector<uint8_t> wrap;
    pushU32LE(wrap, AIR_BC_WRAPPER_MAGIC);
    pushU32LE(wrap, 0u);  // version
    pushU32LE(wrap, 20u); // offset
    pushU32LE(wrap, static_cast<uint32_t>(bc.size()));
    pushU32LE(wrap, 0xFFFFFFFFu);
    wrap.insert(wrap.end(), bc.begin(), bc.end());
    return wrap;
}

std::vector<uint8_t> buildSyntheticMtlb() {
    struct Spec { const char *name; uint8_t type; const char *payload; };
    const Spec specs[3] = {
        { "textured_quad_vertex",   AIR_FUNC_TYPE_VERTEX,   "vs_quad_air" },
        { "textured_quad_fragment", AIR_FUNC_TYPE_FRAGMENT, "fs_quad_air" },
        { "compute_fill_u32",       AIR_FUNC_TYPE_KERNEL,   "cs_fill_air" },
    };

    std::vector<uint8_t> bitcodeSec;
    std::vector<uint64_t> bcOffs(3), bcSizes(3);
    uint8_t hashes[3][32];
    for (int i = 0; i < 3; ++i) {
        auto wrap = makeBitcodeWrapper(specs[i].payload);
        bcOffs[i] = bitcodeSec.size();
        bcSizes[i] = wrap.size();
        air_sha256(wrap.data(), wrap.size(), hashes[i]);
        bitcodeSec.insert(bitcodeSec.end(), wrap.begin(), wrap.end());
    }

    std::vector<uint8_t> records;
    for (int i = 0; i < 3; ++i) {
        std::vector<uint8_t> rec;
        pushU32LE(rec, 0u); // placeholder rec_size
        pushTag(rec, "NAME", specs[i].name, static_cast<uint16_t>(std::strlen(specs[i].name) + 1u));
        pushTag(rec, "TYPE", &specs[i].type, 1u);
        pushTag(rec, "HASH", hashes[i], 32u);
        uint64_t offt[3] = { 0u, 0u, bcOffs[i] };
        pushTag(rec, "OFFT", offt, 24u);
        uint16_t vers[4] = { 2u, 6u, 3u, 1u };
        pushTag(rec, "VERS", vers, 8u);
        pushTag(rec, "MDSZ", &bcSizes[i], 8u);
        uint64_t rflt = 0u;
        pushTag(rec, "RFLT", &rflt, 8u);
        rec.insert(rec.end(), {'E', 'N', 'D', 'T'});
        const uint32_t rsz = static_cast<uint32_t>(rec.size());
        memcpy(rec.data(), &rsz, 4u);
        records.insert(records.end(), rec.begin(), rec.end());
    }

    const uint64_t funcOff = AIR_MTLB_HEADER_BYTES;
    const uint64_t funcSize = records.size();
    const uint64_t trailerSize = 48u; // RLST(22) + UUID(22) + ENDT(4)
    const uint64_t pubOff = funcOff + 4u + funcSize + trailerSize;
    const uint64_t pubSize = 16u;
    const uint64_t privOff = pubOff + pubSize;
    const uint64_t privSize = 16u;
    const uint64_t bcOff = privOff + privSize;
    const uint64_t bcSize = bitcodeSec.size();
    const uint64_t rlstOff = bcOff + bcSize;
    const uint64_t rlstSize = 16u;
    const uint64_t totalSize = rlstOff + rlstSize;

    std::vector<uint8_t> out;
    out.insert(out.end(), {'M', 'T', 'L', 'B'});
    pushU16LE(out, 1u);    // platform_flags
    pushU16LE(out, 2u);    // fmt_major
    pushU16LE(out, 7u);    // fmt_minor
    out.push_back(AIR_MTLB_FILE_EXECUTABLE);
    out.push_back(AIR_MTLB_OS_IOS_21H461);
    pushU16LE(out, 17u);   // os_major
    pushU16LE(out, 7u);    // os_minor
    pushU64LE(out, totalSize);
    pushU64LE(out, funcOff);  pushU64LE(out, funcSize);
    pushU64LE(out, pubOff);   pushU64LE(out, pubSize);
    pushU64LE(out, privOff);  pushU64LE(out, privSize);
    pushU64LE(out, bcOff);    pushU64LE(out, bcSize);
    assert(out.size() == AIR_MTLB_HEADER_BYTES);

    pushU32LE(out, 3u);
    out.insert(out.end(), records.begin(), records.end());

    // Trailer: RLST + UUID + ENDT
    uint64_t rlstPair[2] = { rlstOff, rlstSize };
    pushTag(out, "RLST", rlstPair, 16u);
    uint8_t uuid[16] = { 0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,
                         0x99,0xAA,0xBB,0xCC,0xDD,0xEE,0xFF,0x01 };
    pushTag(out, "UUID", uuid, 16u);
    out.insert(out.end(), {'E', 'N', 'D', 'T'});
    assert(out.size() == pubOff);

    out.resize(static_cast<size_t>(bcOff), 0u);
    out.insert(out.end(), bitcodeSec.begin(), bitcodeSec.end());
    out.resize(static_cast<size_t>(totalSize), 0u);
    return out;
}

void testValhallV9Descriptors() {
    // 1. Swizzle encoding (v9.xml Channel enum + pan_util.c).
    assert(valhall_swizzle(VALHALL_CH_R, VALHALL_CH_G, VALHALL_CH_B, VALHALL_CH_A) == VALHALL_SWIZZLE_RGBA);
    assert(valhall_swizzle(VALHALL_CH_B, VALHALL_CH_G, VALHALL_CH_R, VALHALL_CH_A) == VALHALL_SWIZZLE_BGRA);
    assert(VALHALL_SWIZZLE_RGBA == 0x688u);
    assert(VALHALL_SWIZZLE_BGRA == 0x60Au);

    // 2. Write Value Job + Cache Flush Job.
    ValhallWriteValueJob wv = {};
    valhall_emit_write_value_job(&wv, 7u, 3u, UINT64_C(0x10000180),
                                 UINT64_C(0x10000400), VALHALL_WV_IMM_64,
                                 UINT64_C(0x1122334455667788));
    assert((wv.hdr.flags_and_index & 1u) == 0u);
    assert(((wv.hdr.flags_and_index >> 1) & 0x7Fu) == VALHALL_JOB_TYPE_WRITE_VALUE);
    assert(((wv.hdr.flags_and_index >> 8) & 1u) == 1u);
    assert((wv.hdr.flags_and_index >> 16) == 7u);
    assert((wv.hdr.dependencies & 0xFFFFu) == 3u);
    assert(wv.hdr.next == UINT64_C(0x10000180));
    assert(wv.immediate_value == UINT64_C(0x1122334455667788));

    ValhallCacheFlushJob cf = {};
    valhall_emit_cache_flush_job(&cf, 1u, 0u, UINT64_C(0x10000080), true, true);
    assert(((cf.hdr.flags_and_index >> 1) & 0x7Fu) == VALHALL_JOB_TYPE_CACHE_FLUSH);
    assert(cf.flush_word1 == 0x3u);

    // 3. Framebuffer Pointer tag & RGBA8 clear packing.
    const uint64_t mfbdIova = UINT64_C(0x0000000012345100);
    const uint64_t fbp = valhall_pack_fb_pointer(mfbdIova, 1u, false);
    assert((fbp & 0x3Fu) == 1u && (fbp & ~UINT64_C(0x3F)) == mfbdIova);
    assert(valhall_pack_rgba8_clear(1.0, 0.5, 0.0, 1.0) == 0xFF0080FFu);

    // 4. Self-contained 2D Hardware Clear Chain (JS0, 1200x2000 BGRA8Unorm).
    alignas(128) uint8_t cmdBuf[VALHALL_CLEAR_CMD_BO_MIN_BYTES] = {};
    ValhallClear2DParams cp = {};
    cp.target_iova = UINT64_C(0x0000000020000000);
    cp.width = 1200u;
    cp.height = 2000u;
    cp.row_stride = 1200u * 4u;
    cp.internal_fmt = VALHALL_CB_FMT_R8G8B8A8;
    cp.wb_fmt = VALHALL_WB_FMT_R8G8B8A8;
    cp.swizzle = VALHALL_SWIZZLE_BGRA;
    cp.clear_rgba_word = valhall_pack_rgba8_clear(0.2, 0.4, 0.6, 1.0);
    assert(valhall_build_2d_clear_chain(cmdBuf, UINT64_C(0x10000040), sizeof(cmdBuf), &cp) == 0u);
    const uint64_t cmdIova = UINT64_C(0x0000000010000000);
    const uint64_t headIova = valhall_build_2d_clear_chain(cmdBuf, cmdIova, sizeof(cmdBuf), &cp);
    assert(headIova == cmdIova + VALHALL_CLEAR_OFF_FRAG_JOB);

    ValhallRgbRenderTarget rt0 = {};
    memcpy(&rt0, cmdBuf + VALHALL_CLEAR_OFF_RT0, sizeof(rt0));
    assert(((rt0.writeback_cfg >> 16) & 0xFFFu) == VALHALL_SWIZZLE_BGRA);
    assert(((rt0.writeback_cfg >> 31) & 1u) == 1u);

    // 5. Phase-4 Resource, GenericPlane, Texture, Sampler, DepthStencil, Blend, MallocVertexJob!
    ValhallResourceDesc rdesc = {};
    valhall_emit_resource_desc(&rdesc, UINT64_C(0x20000240), 64u, true);
    assert((rdesc.addr_and_flags & UINT64_C(0x00FFFFFFFFFFFFFF)) == UINT64_C(0x20000240));
    assert(((rdesc.addr_and_flags >> 56) & 1u) == 1u);
    assert(rdesc.size == 64u);

    ValhallGenericPlaneDesc gplane = {};
    valhall_emit_generic_plane(&gplane, UINT64_C(0x30000000), 4800u, 4800u * 2000u,
                               VALHALL_CLUMP_FMT_RAW32);
    assert((gplane.header & 0xFu) == VALHALL_DESC_PLANE);
    assert(((gplane.header >> 4) & 0xFu) == VALHALL_PLANE_GENERIC);
    assert(((gplane.header >> 8) & 0xFu) == VALHALL_CLUMP_LINEAR);
    assert(((gplane.header >> 24) & 0xFFu) == VALHALL_CLUMP_FMT_RAW32);
    assert(gplane.pointer == UINT64_C(0x30000000) && gplane.row_stride == 4800u);

    ValhallTextureDesc tdesc = {};
    valhall_emit_texture_2d(&tdesc, 1200u, 2000u, VALHALL_PIXFMT_BGRA8_UNORM,
                            VALHALL_SWIZZLE_RGBA, UINT64_C(0x20000280));
    assert((tdesc.header & 0xFu) == VALHALL_DESC_TEXTURE);
    assert(((tdesc.header >> 4) & 0x7u) == VALHALL_TEX_DIM_2D);
    assert(((tdesc.header >> 10) & 0x3FFFFFu) == VALHALL_PIXFMT_BGRA8_UNORM);
    assert((tdesc.width_height & 0xFFFFu) == 1199u && (tdesc.width_height >> 16) == 1999u);
    assert((tdesc.swizzle_levels & 0xFFFu) == VALHALL_SWIZZLE_RGBA);
    assert(tdesc.surfaces == UINT64_C(0x20000280));

    ValhallSamplerDesc sdesc = {};
    valhall_emit_sampler_2d(&sdesc, false, true);
    assert((sdesc.flags & 0xFu) == VALHALL_DESC_SAMPLER);
    assert(((sdesc.flags >> 8) & 0xFu) == VALHALL_WRAP_CLAMP_TO_EDGE);
    assert(((sdesc.flags >> 25) & 1u) == 1u); // Normalized coordinates
    assert(((sdesc.flags >> 27) & 3u) == 0u); // Bilinear (not nearest)

    ValhallDepthStencilDesc zsd = {};
    valhall_emit_depth_stencil_disabled(&zsd);
    assert((zsd.stencil_ops & 0xFu) == VALHALL_DESC_DEPTH_STENCIL);
    assert(((zsd.depth_cfg >> 29) & 0x7u) == VALHALL_FUNC_ALWAYS);

    ValhallBlendDesc bdOpaque = {}, bdPremul = {}, bdAlpha = {};
    valhall_emit_blend_desc(&bdOpaque, 0u, VALHALL_CONV_RGBA8_TB, false, false, true);
    assert((bdOpaque.internal0 & 0x3u) == VALHALL_BLEND_MODE_OPAQUE);
    assert(((bdOpaque.internal0 >> 3) & 0x3u) == 3u); // 4 components
    assert(bdOpaque.internal1 == VALHALL_CONV_RGBA8_TB);
    assert(bdOpaque.equation == VALHALL_BLEND_EQ(0x132u, 0x132u, 0xFu));

    valhall_emit_blend_desc(&bdPremul, 0u, VALHALL_CONV_RGBA8_TB, false, true, true);
    assert((bdPremul.cfg & 1u) == 1u); // Load destination
    assert((bdPremul.internal0 & 0x3u) == VALHALL_BLEND_MODE_FIXED);
    assert(bdPremul.equation == VALHALL_BLEND_EQ(0xD32u, 0xD32u, 0xFu));

    valhall_emit_blend_desc(&bdAlpha, 0u, VALHALL_CONV_RGBA8_TB_SRGB, true, true, false);
    assert(((bdAlpha.cfg >> 10) & 1u) == 1u); // sRGB
    assert(bdAlpha.equation == VALHALL_BLEND_EQ(0x503u, 0x503u, 0xFu));

    ValhallDrawDesc dcd = {};
    valhall_emit_draw_desc(&dcd, UINT64_C(0x200001C0), UINT64_C(0x20000200),
                           UINT64_C(0x20000280), UINT64_C(0x200001E0), 1u, 0x1u);
    ValhallShaderEnv posEnv = {}, varEnv = {};
    posEnv.shader = UINT64_C(0x20000180); posEnv.fau = UINT64_C(0x200002A0); posEnv.fau_count = 1u;
    varEnv.shader = UINT64_C(0x200001A0); varEnv.fau = UINT64_C(0x200002A0); varEnv.fau_count = 1u;

    ValhallMallocVertexJob mvj = {};
    valhall_emit_malloc_vertex_job(&mvj, 1u, 0u, 0u, VALHALL_DRAW_TRIANGLES, 6u, 1u, 16u,
                                   0u, 0u, 1199u, 1999u, UINT64_C(0x20000040),
                                   &dcd, &posEnv, &varEnv);
    assert(((mvj.hdr.flags_and_index >> 1) & 0x7Fu) == VALHALL_JOB_TYPE_MALLOC_VERTEX);
    assert(((mvj.prim.flags >> 18) & 1u) == 1u); // secondary_shader enabled
    assert((mvj.allocation & 0xFFFFu) == 32u);   // packet_stride = 16 + 16
    assert((mvj.allocation >> 16) == 16u);       // attr_stride = 16
    assert((mvj.draw.vertex_array[0] & 1u) == 1u); // packet = true
    assert(mvj.position.shader == UINT64_C(0x20000180));
    assert(mvj.varying.shader == UINT64_C(0x200001A0));

    std::printf("[PASS] testValhallV9Descriptors (all Phase-3+4 v9.xml structs, MallocVertex, Tex/Sampler/Blend)\n");
}

void verifyRealMetallibFile(const char *path,
                            uint32_t expectedMinFuncs,
                            bool expectFat) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return;
    }
    const auto sz = static_cast<size_t>(ifs.tellg());
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(sz);
    ifs.read(reinterpret_cast<char *>(data.data()), static_cast<std::streamsize>(sz));

    AirMetallibInfo lib = {};
    assert(air_mtlb_parse(data.data(), data.size(), &lib) == 0);
    assert(lib.was_universal_fat == expectFat);
    assert(lib.fmt_major == 2u && lib.fmt_minor == 7u);
    assert(lib.os_type == AIR_MTLB_OS_IOS_21H461 && lib.os_major == 17u && lib.os_minor == 7u);
    assert(lib.has_uuid);
    assert(lib.function_count >= expectedMinFuncs);

    uint32_t verifiedBc = 0u;
    for (uint32_t i = 0u; i < lib.function_count; ++i) {
        AirFunctionInfo fn = {};
        assert(air_mtlb_get_function(&lib, i, &fn) == 0);
        assert(fn.name != nullptr && fn.name_len > 0u);
        assert(fn.has_hash && fn.has_offt && fn.has_mdsz && fn.has_vers);
        assert(fn.air_major == 2u && fn.air_minor == 6u);
        const uint8_t *bc = nullptr;
        size_t bcLen = 0u;
        // Full FIPS 180-4 SHA-256 verification against HASH tag + LLVM BC\xC0\xDE magic!
        assert(air_mtlb_extract_bitcode(&lib, &fn, &bc, &bcLen, true) == 0);
        assert(bc != nullptr && bcLen >= 4u && air_rd32_le(bc) == AIR_BC_RAW_MAGIC);
        ++verifiedBc;
    }
    std::printf("[PASS] Real 21H461 MTLB verified: %s (%u/%u funcs SHA-256 + BC\\xC0\\xDE OK, fat=%d)\n",
                path, verifiedBc, lib.function_count, lib.was_universal_fat ? 1 : 0);
}

void testAirMetallibParser() {
    // 1. Standalone synthetic MTLB v2.7 verification.
    auto mtlb = buildSyntheticMtlb();
    AirMetallibInfo lib = {};
    assert(air_mtlb_parse(mtlb.data(), mtlb.size(), &lib) == 0);
    assert(!lib.was_universal_fat && lib.function_count == 3u);
    assert(lib.fmt_major == 2u && lib.fmt_minor == 7u);
    assert(lib.os_major == 17u && lib.os_minor == 7u);
    assert(lib.has_reflection_list && lib.has_uuid && lib.uuid[0] == 0x11u && lib.uuid[15] == 0x01u);

    AirFunctionInfo fn = {};
    assert(air_mtlb_find_function(&lib, "textured_quad_fragment", &fn) == 0);
    assert(fn.type == AIR_FUNC_TYPE_FRAGMENT && fn.has_vers && fn.air_major == 2u && fn.lang_major == 3u);
    const uint8_t *bc = nullptr;
    size_t bcLen = 0u;
    assert(air_mtlb_extract_bitcode(&lib, &fn, &bc, &bcLen, true) == 0);
    assert(bcLen >= 4u && air_rd32_le(bc) == AIR_BC_RAW_MAGIC);

    // 2. Wrap in FAT32 universal binary (slice 0 = fake Mach-O binary, slice 1 = MTLB).
    std::vector<uint8_t> fat;
    pushU32BE(fat, AIR_FAT_MAGIC_BE);
    pushU32BE(fat, 2u); // nfat
    const uint32_t s0Off = 64u, s0Sz = 128u;
    const uint32_t s1Off = 256u, s1Sz = static_cast<uint32_t>(mtlb.size());
    pushU32BE(fat, 0x01000013u); pushU32BE(fat, 0x61u); pushU32BE(fat, s0Off); pushU32BE(fat, s0Sz); pushU32BE(fat, 4u);
    pushU32BE(fat, 0x01000017u); pushU32BE(fat, 0x0Au); pushU32BE(fat, s1Off); pushU32BE(fat, s1Sz); pushU32BE(fat, 3u);
    fat.resize(s0Off, 0u);
    pushU32LE(fat, 0xFEEDFACFu); // Precompiled Apple GPU Mach-O (must be skipped!)
    fat.resize(s1Off, 0u);
    fat.insert(fat.end(), mtlb.begin(), mtlb.end());

    AirMetallibInfo fatLib = {};
    assert(air_mtlb_parse(fat.data(), fat.size(), &fatLib) == 0);
    assert(fatLib.was_universal_fat && fatLib.fat_slice_count == 2u && fatLib.fat_selected_index == 1u);
    assert(fatLib.fat_cpu_type == 0x01000017u && fatLib.function_count == 3u);

    // 3. Corrupt SHA-256 detection & truncated input rejection.
    auto badMtlb = mtlb;
    badMtlb[static_cast<size_t>(lib.bitcode.offset + 24u)] ^= 0xFFu;
    AirMetallibInfo badLib = {};
    assert(air_mtlb_parse(badMtlb.data(), badMtlb.size(), &badLib) == 0);
    assert(air_mtlb_get_function(&badLib, 0u, &fn) == 0);
    assert(air_mtlb_extract_bitcode(&badLib, &fn, &bc, &bcLen, true) == -6);
    assert(air_mtlb_parse(mtlb.data(), 40u, &badLib) != 0);

    // 4. Optional audit against REAL 21H461 Apple metallibs if staged in env/path.
    const char *auditDir = std::getenv("MALI_AIR_AUDIT_DIR");
    if (auditDir && auditDir[0]) {
        const std::string base(auditDir);
        verifyRealMetallibFile((base + "/System/Library/Frameworks/QuartzCore.framework/default.metallib").c_str(), 167u, true);
        verifyRealMetallibFile((base + "/System/Library/PrivateFrameworks/RenderBox.framework/default.metallib").c_str(), 73u, false);
        verifyRealMetallibFile((base + "/System/Library/Frameworks/CoreImage.framework/ci_stdlib.metallib").c_str(), 200u, false);
        verifyRealMetallibFile((base + "/System/Library/Frameworks/CoreImage.framework/ci_filters.metallib").c_str(), 563u, false);
    }

    std::printf("[PASS] testAirMetallibParser (MTLB v2.7 + FAT32 + SHA-256 + bitcode unwrap + error guards)\n");
}

void verifyShaderBinarySanity(const uint8_t *bin, uint32_t bytes, size_t expectedInstrs,
                              uint16_t mustContainOp) {
    assert(bin != nullptr && bytes >= 128u && (bytes % 128u) == 0u);
    assert(bytes >= expectedInstrs * 8u + 16u);
    bool sawOp = false;
    bool sawEnd = false;
    for (size_t i = 0u; i < expectedInstrs; ++i) {
        const uint64_t w = rd64le(bin + i * 8u);
        assert(w != 0u);
        const ValhallInstrSummary s = valhall_decode_instr_summary(w);
        if (s.opcode == mustContainOp) sawOp = true;
        if (s.is_end) sawEnd = true;
    }
    assert(sawOp && sawEnd);
    // Verify zero-padding tail (va_pack.c:1273 invariant).
    for (size_t off = expectedInstrs * 8u; off < bytes; ++off) {
        assert(bin[off] == 0u);
    }
}

void testValhallV9ShaderEngine() {
    const ValhallShaderCompilerOps *ops = valhall_builtin_shader_compiler_ops();
    assert(ops != nullptr && ops->target_arch == 9u && ops->target_product_id == 0x9093u);

    auto mtlb = buildSyntheticMtlb();
    ValhallCompiledShader sh = {};

    // 1. Textured BGRA8 2D Quad Vertex Shader (IDVS Position + Varying).
    assert(ops->compile_air_bitcode(ops->ctx, mtlb.data(), mtlb.size(),
                                    "textured_quad_vertex", VALHALL_STAGE_VERTEX, &sh) == 0);
    assert(sh.stage == VALHALL_STAGE_VERTEX && sh.shader_role == VALHALL_SHADER_ROLE_TEX2D_QUAD_VS);
    assert(sh.preload_mask == 0x3800u && sh.fau_count == 1u && sh.varying_stride == 16u);
    verifyShaderBinarySanity(sh.binary_data, sh.binary_bytes, 4u, 0x05Eu);           // LEA_BUF_IMM
    verifyShaderBinarySanity(sh.secondary_binary_data, sh.secondary_binary_bytes, 4u, 0x061u); // STORE
    ops->free_shader(ops->ctx, &sh);

    // 2. Textured BGRA8 2D Quad Fragment Shader (LD_VAR_BUF_IMM + TEX_SINGLE + ATEST + BLEND).
    assert(ops->compile_air_bitcode(ops->ctx, mtlb.data(), mtlb.size(),
                                    "textured_quad_fragment", VALHALL_STAGE_FRAGMENT, &sh) == 0);
    assert(sh.stage == VALHALL_STAGE_FRAGMENT && sh.uses_textures && sh.preload_mask == 0x3000u && sh.fau_count == 3u);
    verifyShaderBinarySanity(sh.binary_data, sh.binary_bytes, 11u, 0x128u); // TEX_SINGLE
    verifyShaderBinarySanity(sh.binary_data, sh.binary_bytes, 11u, 0x07Du); // ATEST
    verifyShaderBinarySanity(sh.binary_data, sh.binary_bytes, 11u, 0x07Fu); // BLEND
    ops->free_shader(ops->ctx, &sh);

    // 3. Solid-Color 2D Vertex + Fragment via MSL source.
    const char *solidMsl = "vertex float4 solid_vs() { return 0; } fragment float4 solid_fs() { return 1; }";
    assert(ops->compile_msl_source(ops->ctx, solidMsl, std::strlen(solidMsl),
                                   "solid_vs", VALHALL_STAGE_VERTEX, &sh) == 0);
    assert(sh.shader_role == VALHALL_SHADER_ROLE_SOLID_2D_VS && sh.varying_stride == 0u && sh.secondary_binary_data == nullptr);
    verifyShaderBinarySanity(sh.binary_data, sh.binary_bytes, 4u, 0x1A3u); // SHADDX.u64
    ops->free_shader(ops->ctx, &sh);

    assert(ops->compile_msl_source(ops->ctx, solidMsl, std::strlen(solidMsl),
                                   "solid_fs", VALHALL_STAGE_FRAGMENT, &sh) == 0);
    assert(sh.shader_role == VALHALL_SHADER_ROLE_SOLID_2D_FS && !sh.uses_textures);
    verifyShaderBinarySanity(sh.binary_data, sh.binary_bytes, 9u, 0x07Fu); // BLEND
    ops->free_shader(ops->ctx, &sh);

    // 4. Direct Tilebuffer Store Fragment (ST_TILE + ATEST).
    assert(ops->compile_air_bitcode(ops->ctx, nullptr, 0u,
                                    "tile_store_fragment", VALHALL_STAGE_FRAGMENT, &sh) == 0);
    assert(sh.uses_tile_store && sh.shader_role == VALHALL_SHADER_ROLE_TILE_STORE_FS);
    verifyShaderBinarySanity(sh.binary_data, sh.binary_bytes, 7u, 0x079u); // ST_TILE
    ops->free_shader(ops->ctx, &sh);

    // 5. Compute Buffer Fill u32 (JS2, STORE.i32) + Compute 2D Copy (JS2, LOAD.i32 + STORE.i32).
    assert(ops->compile_air_bitcode(ops->ctx, mtlb.data(), mtlb.size(),
                                    "compute_fill_u32", VALHALL_STAGE_COMPUTE, &sh) == 0);
    assert(sh.stage == VALHALL_STAGE_COMPUTE && sh.fau_count == 2u);
    verifyShaderBinarySanity(sh.binary_data, sh.binary_bytes, 6u, 0x061u); // STORE.i32
    // Verify exact BRANCHZ offset == 3 (skips SHADDX, MOV, STORE -> lands on NOP.end).
    assert(((rd64le(sh.binary_data + 8u) >> 8) & 0x7FFFFFFu) == 3u);
    ops->free_shader(ops->ctx, &sh);

    assert(ops->compile_air_bitcode(ops->ctx, nullptr, 0u,
                                    "compute_copy_2d", VALHALL_STAGE_COMPUTE, &sh) == 0);
    assert(sh.stage == VALHALL_STAGE_COMPUTE && sh.fau_count == 4u);
    verifyShaderBinarySanity(sh.binary_data, sh.binary_bytes, 13u, 0x060u); // LOAD.i32
    // Verify exact BRANCHZ offset == 9 (skips 9 body instrs -> lands on NOP.end).
    assert(((rd64le(sh.binary_data + 16u) >> 8) & 0x7FFFFFFu) == 9u);
    ops->free_shader(ops->ctx, &sh);

    // 6. Missing function inside valid MTLB must fail cleanly.
    assert(ops->compile_air_bitcode(ops->ctx, mtlb.data(), mtlb.size(),
                                    "nonexistent_func", VALHALL_STAGE_FRAGMENT, &sh) != 0);

    std::printf("[PASS] testValhallV9ShaderEngine (all 8 Valhall v9 ISA kernels decoded, padded & verified)\n");
}

struct MockBo {
    uint64_t handle;
    uint32_t mapToken;
    uint64_t gpuIova;
    uint64_t sizeBytes;
    uint32_t iosurfaceId;
    bool     imported;
    std::vector<uint8_t> storage;
};

struct MockKernelUserClient {
    uint64_t nextHandle = 1u;
    uint32_t nextToken = 1u;
    uint64_t nextIova = MTK_MALI_CLIENT_VA_BASE;
    uint64_t completedFence = 0u;
    uint64_t cycles = 100000u;
    uint32_t syncToGpuCount = 0u;
    uint32_t syncToCpuCount = 0u;
    uint32_t submitCount[3] = {};
    bool     injectTimeout = false;
    bool     closed = false;
    std::vector<MockBo> bos;
};

static int mockCallStruct(void *raw, uint32_t sel, const void *inBuf, size_t inSz,
                          void *outBuf, size_t *outSz) {
    auto *m = static_cast<MockKernelUserClient *>(raw);
    switch (sel) {
        case MTK_MALI_SEL_GET_INFO: {
            if (!outBuf || !outSz || *outSz < sizeof(MtkMaliGetInfoReply)) return -1;
            MtkMaliGetInfoReply r = {};
            r.abi_version = MTK_MALI_ABI_VERSION;
            r.gpu_id = 0x90930010u; r.product_id = 0x9093u; r.major = 0u; r.minor = 1u;
            r.as_count = 8u; r.js_count = 3u; r.assigned_as = 1u;
            r.va_bits = 48u; r.pa_bits = 40u; r.max_opp_mhz = 1100u; r.cur_opp_mhz = 390u;
            r.as_present = 0xFFu; r.js_present = 0x7u; r.shader_present = 0x3u;
            r.l2_present = 0x1u; r.tiler_present = 0x1u;
            r.va_start = MTK_MALI_CLIENT_VA_BASE; r.va_size = MTK_MALI_CLIENT_VA_SIZE;
            r.max_bo_bytes = MTK_MALI_MAX_BO_BYTES;
            memcpy(outBuf, &r, sizeof(r)); *outSz = sizeof(r);
            return 0;
        }
        case MTK_MALI_SEL_BO_OP: {
            if (!inBuf || inSz != sizeof(MtkMaliBoOpRequest) ||
                !outBuf || !outSz || *outSz < sizeof(MtkMaliBoOpReply)) return -1;
            MtkMaliBoOpRequest req = {}; memcpy(&req, inBuf, sizeof(req));
            MtkMaliBoOpReply rep = {};
            if (req.op == MTK_MALI_BO_OP_ALLOC) {
                MockBo bo;
                bo.handle = m->nextHandle++; bo.mapToken = m->nextToken++;
                bo.gpuIova = m->nextIova; m->nextIova += req.size_bytes + 4096u;
                bo.sizeBytes = req.size_bytes; bo.iosurfaceId = 0u; bo.imported = false;
                bo.storage.assign(static_cast<size_t>(req.size_bytes), 0u);
                m->bos.push_back(std::move(bo));
                const MockBo &b = m->bos.back();
                rep.handle = b.handle; rep.gpu_iova = b.gpuIova; rep.size_bytes = b.sizeBytes;
                rep.map_token = b.mapToken; rep.page_count = static_cast<uint32_t>(b.sizeBytes >> 12);
                memcpy(outBuf, &rep, sizeof(rep)); *outSz = sizeof(rep);
                return 0;
            }
            if (req.op == MTK_MALI_BO_OP_FREE) {
                for (auto it = m->bos.begin(); it != m->bos.end(); ++it) {
                    if (it->handle == req.handle) {
                        rep.handle = it->handle; rep.gpu_iova = it->gpuIova; rep.size_bytes = it->sizeBytes;
                        m->bos.erase(it);
                        memcpy(outBuf, &rep, sizeof(rep)); *outSz = sizeof(rep);
                        return 0;
                    }
                }
                return -2;
            }
            return -1;
        }
        case MTK_MALI_SEL_IMPORT_IOSURFACE: {
            if (!inBuf || inSz != sizeof(MtkMaliImportIOSurfaceRequest) ||
                !outBuf || !outSz || *outSz < sizeof(MtkMaliImportIOSurfaceReply)) return -1;
            MtkMaliImportIOSurfaceRequest req = {}; memcpy(&req, inBuf, sizeof(req));
            MockBo bo;
            bo.handle = m->nextHandle++; bo.mapToken = 0u;
            bo.gpuIova = m->nextIova; m->nextIova += req.size_bytes + 4096u;
            bo.sizeBytes = req.size_bytes; bo.iosurfaceId = req.iosurface_id; bo.imported = true;
            m->bos.push_back(std::move(bo));
            MtkMaliImportIOSurfaceReply rep = {};
            rep.handle = m->bos.back().handle; rep.gpu_iova = m->bos.back().gpuIova;
            rep.size_bytes = req.size_bytes; rep.iosurface_id = req.iosurface_id;
            rep.page_count = static_cast<uint32_t>(req.size_bytes >> 12);
            memcpy(outBuf, &rep, sizeof(rep)); *outSz = sizeof(rep);
            return 0;
        }
        case MTK_MALI_SEL_SUBMIT_JOB: {
            if (!inBuf || inSz != sizeof(MtkMaliSubmitJobRequest) ||
                !outBuf || !outSz || *outSz < sizeof(MtkMaliSubmitJobReply)) return -1;
            MtkMaliSubmitJobRequest req = {}; memcpy(&req, inBuf, sizeof(req));
            assert(req.js_slot <= 2u && (req.head_iova & 0x7Fu) == 0u);
            m->submitCount[req.js_slot]++;
            m->cycles += 2500u;
            MtkMaliSubmitJobReply rep = {};
            if (m->injectTimeout) {
                rep.fence = m->completedFence; rep.gpu_cycles = m->cycles;
                rep.js_status = 0x08u; rep.recovered = 1u;
                memcpy(outBuf, &rep, sizeof(rep)); *outSz = sizeof(rep);
                return -12;
            }
            m->completedFence++;
            rep.fence = m->completedFence; rep.gpu_cycles = m->cycles;
            rep.elapsed_us = 42u; rep.js_status = 0x01u; rep.job_rawstat = (1u << req.js_slot);
            memcpy(outBuf, &rep, sizeof(rep)); *outSz = sizeof(rep);
            return 0;
        }
        case MTK_MALI_SEL_SYNC: {
            if (!inBuf || inSz != sizeof(MtkMaliSyncRequest) ||
                !outBuf || !outSz || *outSz < sizeof(MtkMaliSyncReply)) return -1;
            MtkMaliSyncRequest req = {}; memcpy(&req, inBuf, sizeof(req));
            MtkMaliSyncReply rep = {};
            rep.completed_fence = m->completedFence; rep.gpu_cycles = m->cycles;
            if (req.op == MTK_MALI_SYNC_WAIT_FENCE) {
                if (req.fence > m->completedFence) return -12;
            } else if (req.op == MTK_MALI_SYNC_BO_TO_GPU) {
                m->syncToGpuCount++; rep.synced_bytes = req.size_bytes ? req.size_bytes : 4096u;
            } else if (req.op == MTK_MALI_SYNC_BO_TO_CPU) {
                m->syncToCpuCount++; rep.synced_bytes = req.size_bytes ? req.size_bytes : 4096u;
            }
            memcpy(outBuf, &rep, sizeof(rep)); *outSz = sizeof(rep);
            return 0;
        }
        default:
            return -1;
    }
}

static int mockMapMemory(void *raw, uint32_t token, uint64_t *outAddr, uint64_t *outSz) {
    auto *m = static_cast<MockKernelUserClient *>(raw);
    for (auto &bo : m->bos) {
        if (!bo.imported && bo.mapToken == token) {
            *outAddr = reinterpret_cast<uint64_t>(bo.storage.data());
            *outSz = bo.sizeBytes;
            return 0;
        }
    }
    return -1;
}
static int mockUnmapMemory(void *, uint32_t, uint64_t) { return 0; }
static void mockCloseConn(void *raw) { static_cast<MockKernelUserClient *>(raw)->closed = true; }

void testMaliKernelBridgeEndToEnd() {
    MockKernelUserClient mock;
    MaliKernelTransport ops = { &mock, &mockCallStruct, &mockMapMemory, &mockUnmapMemory, &mockCloseConn };
    MaliKernelClient kc = {};
    assert(mali_kc_init(&kc, &ops) == 0);
    assert(kc.connected && kc.info.product_id == 0x9093u && kc.info.max_opp_mhz == 1100u);

    // 1. Alloc command BO + executable shader BO + imported IOSurface.
    MaliMappedBo cmdBo = {}, codeBo = {}, surfBo = {};
    assert(mali_kc_alloc_bo(&kc, 8192u, 128u, 0u, true, &cmdBo) == 0);
    assert(mali_kc_alloc_bo(&kc, 4096u, 128u, MTK_MALI_BO_FLAG_EXEC | MTK_MALI_BO_FLAG_READONLY,
                            true, &codeBo) == 0);
    alignas(4096) static uint8_t fakeSurface[16384u] = {};
    assert(mali_kc_import_iosurface(&kc, 42u, reinterpret_cast<uint64_t>(fakeSurface),
                                    sizeof(fakeSurface), 0u, &surfBo) == 0);

    // 2. Upload real Valhall v9 Compute Fill shader and submit to JS2.
    const ValhallShaderCompilerOps *cops = valhall_builtin_shader_compiler_ops();
    ValhallCompiledShader cs = {};
    assert(cops->compile_air_bitcode(cops->ctx, nullptr, 0u, "compute_fill_u32",
                                     VALHALL_STAGE_COMPUTE, &cs) == 0);
    memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(codeBo.cpu_addr)),
           cs.binary_data, cs.binary_bytes);

    auto *base = reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(cmdBo.cpu_addr));
    ValhallShaderProgram prog = {};
    valhall_emit_shader_program(&prog, VALHALL_STAGE_COMPUTE, codeBo.gpu_iova,
                                cs.preload_mask, cs.reg_32_per_thread);
    memcpy(base + 0x000u, &prog, sizeof(prog));
    ValhallLocalStorage tls = {}; tls.wls_cfg = 0x1Fu;
    memcpy(base + 0x040u, &tls, sizeof(tls));
    uint64_t fau[2] = { surfBo.gpu_iova, UINT64_C(0xDEADBEEF) | (UINT64_C(4096) << 32) };
    memcpy(base + 0x100u, fau, sizeof(fau));
    ValhallComputeJob cj = {};
    valhall_emit_compute_job(&cj, 1u, 0u, 0u, 64u, 1u, 1u, 64u, 1u, 1u,
                             cmdBo.gpu_iova + 0x000u, 0u, cmdBo.gpu_iova + 0x040u,
                             cmdBo.gpu_iova + 0x100u, cs.fau_count);
    memcpy(base + 0x080u, &cj, sizeof(cj));
    cops->free_shader(cops->ctx, &cs);

    MtkMaliSubmitJobReply srep = {};
    assert(mali_kc_submit_job(&kc, 2u, cmdBo.gpu_iova + 0x080u, cmdBo.handle,
                              MTK_MALI_SUBMIT_FLAG_CLEAN_BO | MTK_MALI_SUBMIT_FLAG_FLUSH_L2,
                              100000u, &srep) == 0);
    assert(srep.fence == 1u && mock.submitCount[2] == 1u);

    // 3. Submit JS1 (MallocVertexJob) + JS0 (FragmentJob) pair sharing TilerContext.
    ValhallClear2DParams cp = {};
    cp.target_iova = surfBo.gpu_iova; cp.width = 64u; cp.height = 64u; cp.row_stride = 256u;
    cp.internal_fmt = VALHALL_CB_FMT_R8G8B8A8; cp.wb_fmt = VALHALL_WB_FMT_R8G8B8A8;
    cp.swizzle = VALHALL_SWIZZLE_BGRA; cp.clear_rgba_word = 0xFF112233u;
    const uint64_t headIova = valhall_build_2d_clear_chain(base, cmdBo.gpu_iova, 4096u, &cp);
    assert(headIova != 0u);
    assert(mali_kc_submit_job(&kc, 0u, headIova + 64u, cmdBo.handle, 0u, 100000u, &srep) != 0);
    assert(mali_kc_submit_job(&kc, 0u, headIova, cmdBo.handle,
                              MTK_MALI_SUBMIT_FLAG_CLEAN_BO | MTK_MALI_SUBMIT_FLAG_FLUSH_L2,
                              100000u, &srep) == 0);
    assert(srep.fence == 2u && mock.submitCount[0] == 1u);

    MtkMaliSyncReply syncRep = {};
    assert(mali_kc_sync(&kc, MTK_MALI_SYNC_WAIT_FENCE, 2u, 0u, 0u, 0u, &syncRep) == 0);
    assert(mali_kc_sync(&kc, MTK_MALI_SYNC_WAIT_FENCE, 99u, 0u, 0u, 0u, &syncRep) != 0);
    assert(mali_kc_sync(&kc, MTK_MALI_SYNC_BO_TO_GPU, 0u, surfBo.handle, 0u, 0u, &syncRep) == 0);
    assert(mali_kc_sync(&kc, MTK_MALI_SYNC_BO_TO_CPU, 0u, surfBo.handle, 0u, 0u, &syncRep) == 0);
    assert(mock.syncToGpuCount == 1u && mock.syncToCpuCount == 1u);

    mock.injectTimeout = true;
    MtkMaliSubmitJobReply hangRep = {};
    assert(mali_kc_submit_job(&kc, 1u, cmdBo.gpu_iova, cmdBo.handle, 0u, 5000u, &hangRep) == -12);
    assert(hangRep.recovered == 1u && mock.submitCount[1] == 1u);
    mock.injectTimeout = false;

    assert(mali_kc_free_bo(&kc, &surfBo) == 0);
    assert(mali_kc_free_bo(&kc, &codeBo) == 0);
    assert(mali_kc_free_bo(&kc, &cmdBo) == 0);
    assert(mock.bos.empty());
    mali_kc_close(&kc);
    assert(mock.closed && !kc.connected);

    std::printf("[PASS] testMaliKernelBridgeEndToEnd (JS0/JS1/JS2 + Valhall Compute + ImportIOSurface + Sync)\n");
}

}  // namespace

int main() {
    testValhallV9Descriptors();
    testAirMetallibParser();
    testValhallV9ShaderEngine();
    testMaliKernelBridgeEndToEnd();
    std::printf("ALL NativeMaliMetal Phase-4 host tests PASSED\n");
    return 0;
}
