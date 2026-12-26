/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Apple Metal Library (MTLB) & Universal FAT32 Container Parser + AIR Function
 * Inspector for NativeMaliMetal.bundle (iPadOS 17.7.11 / 21H461, arm64).
 *
 * Pure C11 / C++20, zero Apple SDK / XNU dependencies, zero dynamic allocation.
 * Verified against real 21H461 system metallibs from 044-76040-038.dmg:
 *   - QuartzCore.framework/default.metallib  (FAT32 2 slices -> MTLB v2.7, 167 funcs)
 *   - RenderBox.framework/default.metallib   (raw MTLB v2.7, 73 funcs)
 *   - CoreImage.framework/ci_stdlib.metallib (raw MTLB v2.7 ftype=1, 200 funcs)
 *   - CoreImage.framework/ci_filters.metallib(raw MTLB v2.7 ftype=1, 563 funcs)
 */
#ifndef CPDAY11_AIR_METALLIB_H
#define CPDAY11_AIR_METALLIB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if !defined(CPDAY11_MALI_NO_STDLIB_HDRS)
#include <string.h>
#else
#ifdef __cplusplus
extern "C" {
#endif
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);
extern int memcmp(const void *a, const void *b, size_t n);
extern size_t strlen(const char *s);
#ifdef __cplusplus
}
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. Container & Tag Constants (Verified Against 21H461 Apple Metallibs)
 * ============================================================================ */

#define AIR_FAT_MAGIC_BE         UINT32_C(0xCAFEBABE)
#define AIR_MTLB_MAGIC_LE        UINT32_C(0x424C544D) /* "MTLB" */
#define AIR_MTLB_HEADER_BYTES    88u
#define AIR_FAT_MAX_SLICES       64u

#define AIR_BC_WRAPPER_MAGIC     UINT32_C(0x0B17C0DE)
#define AIR_BC_RAW_MAGIC         UINT32_C(0xDEC04342) /* "BC\xC0\xDE" */

/* 4-byte little-endian tag constants */
#define AIR_TAG4(a, b, c, d) \
    ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) | \
     ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))

#define AIR_TAG_NAME             AIR_TAG4('N', 'A', 'M', 'E')
#define AIR_TAG_TYPE             AIR_TAG4('T', 'Y', 'P', 'E')
#define AIR_TAG_VERS             AIR_TAG4('V', 'E', 'R', 'S')
#define AIR_TAG_HASH             AIR_TAG4('H', 'A', 'S', 'H')
#define AIR_TAG_OFFT             AIR_TAG4('O', 'F', 'F', 'T')
#define AIR_TAG_MDSZ             AIR_TAG4('M', 'D', 'S', 'Z')
#define AIR_TAG_BITC             AIR_TAG4('B', 'I', 'T', 'C')
#define AIR_TAG_RFLT             AIR_TAG4('R', 'F', 'L', 'T')
#define AIR_TAG_RLST             AIR_TAG4('R', 'L', 'S', 'T')
#define AIR_TAG_UUID             AIR_TAG4('U', 'U', 'I', 'D')
#define AIR_TAG_ENDT             AIR_TAG4('E', 'N', 'D', 'T')

/* Apple MTLB TYPE tag values (verified against 21H461 QuartzCore/RenderBox/CoreImage) */
#define AIR_FUNC_TYPE_VERTEX       0u
#define AIR_FUNC_TYPE_FRAGMENT     1u
#define AIR_FUNC_TYPE_KERNEL       2u
#define AIR_FUNC_TYPE_UNQUALIFIED  3u
#define AIR_FUNC_TYPE_VISIBLE      4u
#define AIR_FUNC_TYPE_STITCHABLE   5u /* CoreImage / dynamic linked functions */
#define AIR_FUNC_TYPE_INTERSECTION 6u
#define AIR_FUNC_TYPE_MESH         7u
#define AIR_FUNC_TYPE_OBJECT       8u
#define AIR_FUNC_TYPE_UNKNOWN      255u

/* Apple MTLB file_type byte (header offset 10) */
#define AIR_MTLB_FILE_EXECUTABLE   0u
#define AIR_MTLB_FILE_COREIMAGE    1u
#define AIR_MTLB_FILE_DYNAMIC      2u
#define AIR_MTLB_FILE_COMPANION    3u

/* Apple MTLB os_type byte (header offset 11) */
#define AIR_MTLB_OS_IOS_21H461     0x82u

/* Classified built-in Valhall v9 shader role (for Phase-4 fast-path kernels) */
typedef enum AirBuiltinRole {
    AIR_ROLE_UNKNOWN = 0,
    AIR_ROLE_SOLID_2D_VS = 1,
    AIR_ROLE_SOLID_2D_FS = 2,
    AIR_ROLE_TEX2D_QUAD_VS = 3,
    AIR_ROLE_TEX2D_QUAD_FS = 4,
    AIR_ROLE_TILE_STORE_FS = 5,
    AIR_ROLE_COMPUTE_FILL_U32 = 6,
    AIR_ROLE_COMPUTE_COPY_2D = 7
} AirBuiltinRole;

/* ============================================================================
 * 2. Parsed Metadata Structures
 * ============================================================================ */

typedef struct AirMetallibSection {
    uint64_t offset;
    uint64_t size;
} AirMetallibSection;

typedef struct AirMetallibInfo {
    const uint8_t     *slice_data;       /* Pointer to selected MTLB slice */
    size_t             slice_size;
    size_t             slice_offset_in_input;
    bool               was_universal_fat;
    uint32_t           fat_slice_count;
    uint32_t           fat_selected_index;
    uint32_t           fat_cpu_type;
    uint32_t           fat_cpu_subtype;

    /* Parsed 88-byte MTLB header */
    uint16_t           platform_flags;
    uint16_t           fmt_major;
    uint16_t           fmt_minor;
    uint8_t            file_type;
    uint8_t            os_type;
    uint16_t           os_major;
    uint16_t           os_minor;
    uint64_t           declared_file_size;

    AirMetallibSection func_list;        /* sections[0] */
    AirMetallibSection public_meta;      /* sections[1] */
    AirMetallibSection private_meta;     /* sections[2] */
    AirMetallibSection bitcode;          /* sections[3] */

    /* Header trailer (between func_list end and public_meta.offset) */
    bool               has_reflection_list;
    AirMetallibSection reflection_list;  /* RLST */
    bool               has_uuid;
    uint8_t            uuid[16];         /* UUID */

    uint32_t           function_count;
} AirMetallibInfo;

typedef struct AirFunctionInfo {
    uint32_t           index;
    const char        *name;             /* Points inside slice_data, NUL-terminated */
    uint16_t           name_len;
    uint8_t            type;             /* AIR_FUNC_TYPE_* */
    bool               has_vers;
    uint16_t           air_major;
    uint16_t           air_minor;
    uint16_t           lang_major;
    uint16_t           lang_minor;
    bool               has_hash;
    uint8_t            hash[32];         /* SHA-256 of bitcode wrapper */
    bool               has_offt;
    uint64_t           public_meta_off;
    uint64_t           private_meta_off;
    uint64_t           bitcode_off;
    bool               has_mdsz;
    uint64_t           module_size;
    bool               has_bitc_tag;
    uint64_t           bitc_tag_off;
    uint64_t           bitc_tag_len;
    bool               has_rflt;
    uint64_t           rflt_off;
} AirFunctionInfo;

/* ============================================================================
 * 3. Endian & Bounds-Safe Helpers
 * ============================================================================ */

static inline uint16_t air_rd16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static inline uint32_t air_rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t air_rd32_be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint64_t air_rd64_le(const uint8_t *p) {
    return (uint64_t)air_rd32_le(p) | ((uint64_t)air_rd32_le(p + 4) << 32);
}

static inline bool air_range_ok(size_t total, uint64_t off, uint64_t len) {
    return off <= (uint64_t)total && len <= ((uint64_t)total - off);
}

/* ============================================================================
 * 4. Self-Contained SHA-256 (FIPS 180-4, zero external dependencies)
 *    Used to verify MTLB HASH tags against bitcode wrapper bytes.
 * ============================================================================ */

static inline uint32_t air_rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static inline void air_sha256_transform(uint32_t state[8], const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (uint32_t i = 0u; i < 16u; ++i) {
        w[i] = air_rd32_be(block + i * 4u);
    }
    for (uint32_t i = 16u; i < 64u; ++i) {
        const uint32_t s0 = air_rotr32(w[i - 15u], 7u) ^ air_rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        const uint32_t s1 = air_rotr32(w[i - 2u], 17u) ^ air_rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (uint32_t i = 0u; i < 64u; ++i) {
        const uint32_t S1 = air_rotr32(e, 6u) ^ air_rotr32(e, 11u) ^ air_rotr32(e, 25u);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = h + S1 + ch + k[i] + w[i];
        const uint32_t S0 = air_rotr32(a, 2u) ^ air_rotr32(a, 13u) ^ air_rotr32(a, 22u);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

static inline void air_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    uint32_t st[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    size_t pos = 0u;
    while (len - pos >= 64u) {
        air_sha256_transform(st, data + pos);
        pos += 64u;
    }
    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    const size_t rem = len - pos;
    if (rem > 0u) {
        memcpy(tail, data + pos, rem);
    }
    tail[rem] = 0x80u;
    const size_t total_tail = (rem < 56u) ? 64u : 128u;
    const uint64_t bit_len = (uint64_t)len * UINT64_C(8);
    for (uint32_t i = 0u; i < 8u; ++i) {
        tail[total_tail - 1u - i] = (uint8_t)((bit_len >> (i * 8u)) & 0xFFu);
    }
    air_sha256_transform(st, tail);
    if (total_tail == 128u) {
        air_sha256_transform(st, tail + 64u);
    }
    for (uint32_t i = 0u; i < 8u; ++i) {
        out[i * 4u + 0u] = (uint8_t)(st[i] >> 24);
        out[i * 4u + 1u] = (uint8_t)(st[i] >> 16);
        out[i * 4u + 2u] = (uint8_t)(st[i] >> 8);
        out[i * 4u + 3u] = (uint8_t)(st[i] & 0xFFu);
    }
}

/* ============================================================================
 * 5. MTLB + Universal FAT32 Container Parser
 * ============================================================================ */

static inline bool air_version_gt(const uint16_t a[4], const uint16_t b[4]) {
    for (uint32_t i = 0u; i < 4u; ++i) {
        if (a[i] != b[i]) {
            return a[i] > b[i];
        }
    }
    return false;
}

static inline int air_mtlb_parse(const uint8_t *buf, size_t len, AirMetallibInfo *out) {
    if (!buf || !out || len < AIR_MTLB_HEADER_BYTES) {
        return -1;
    }
    memset(out, 0, sizeof(*out));

    const uint8_t *slice = buf;
    size_t slice_sz = len;
    size_t slice_off = 0u;

    /* Handle Mach-O Universal FAT32 metallib (e.g. QuartzCore/default.metallib). */
    if (air_rd32_be(buf) == AIR_FAT_MAGIC_BE) {
        const uint32_t nfat = air_rd32_be(buf + 4u);
        if (nfat == 0u || nfat > AIR_FAT_MAX_SLICES ||
            !air_range_ok(len, 8u, (uint64_t)nfat * 20u)) {
            return -2;
        }
        bool found = false;
        uint16_t best_ver[4] = { 0u, 0u, 0u, 0u };
        uint32_t best_idx = 0u;
        uint32_t best_cpu = 0u, best_sub = 0u;
        size_t best_off = 0u, best_sz = 0u;

        for (uint32_t i = 0u; i < nfat; ++i) {
            const uint8_t *arch = buf + 8u + (size_t)i * 20u;
            const uint32_t cpu = air_rd32_be(arch + 0u);
            const uint32_t sub = air_rd32_be(arch + 4u);
            const uint32_t off = air_rd32_be(arch + 8u);
            const uint32_t sz  = air_rd32_be(arch + 12u);
            if (sz < AIR_MTLB_HEADER_BYTES || !air_range_ok(len, off, sz)) {
                continue;
            }
            if (air_rd32_le(buf + off) != AIR_MTLB_MAGIC_LE) {
                continue; /* Skip precompiled Apple GPU Mach-O binary slices */
            }
            const uint16_t ver[4] = {
                air_rd16_le(buf + off + 6u),  /* fmt_major */
                air_rd16_le(buf + off + 8u),  /* fmt_minor */
                air_rd16_le(buf + off + 12u), /* os_major */
                air_rd16_le(buf + off + 14u)  /* os_minor */
            };
            if (!found || air_version_gt(ver, best_ver)) {
                found = true;
                for (uint32_t k = 0u; k < 4u; ++k) best_ver[k] = ver[k];
                best_idx = i;
                best_cpu = cpu;
                best_sub = sub;
                best_off = off;
                best_sz = sz;
            }
        }
        if (!found) {
            return -3;
        }
        out->was_universal_fat = true;
        out->fat_slice_count = nfat;
        out->fat_selected_index = best_idx;
        out->fat_cpu_type = best_cpu;
        out->fat_cpu_subtype = best_sub;
        slice = buf + best_off;
        slice_sz = best_sz;
        slice_off = best_off;
    }

    if (slice_sz < AIR_MTLB_HEADER_BYTES || air_rd32_le(slice) != AIR_MTLB_MAGIC_LE) {
        return -4;
    }

    out->slice_data = slice;
    out->slice_size = slice_sz;
    out->slice_offset_in_input = slice_off;

    out->platform_flags = air_rd16_le(slice + 4u);
    out->fmt_major = air_rd16_le(slice + 6u);
    out->fmt_minor = air_rd16_le(slice + 8u);
    out->file_type = slice[10u];
    out->os_type = slice[11u];
    out->os_major = air_rd16_le(slice + 12u);
    out->os_minor = air_rd16_le(slice + 14u);
    out->declared_file_size = air_rd64_le(slice + 16u);
    if (out->declared_file_size < AIR_MTLB_HEADER_BYTES ||
        out->declared_file_size > (uint64_t)slice_sz) {
        return -5;
    }

    AirMetallibSection secs[4];
    for (uint32_t i = 0u; i < 4u; ++i) {
        secs[i].offset = air_rd64_le(slice + 24u + (size_t)i * 16u);
        secs[i].size   = air_rd64_le(slice + 32u + (size_t)i * 16u);
        if (!air_range_ok(slice_sz, secs[i].offset, secs[i].size)) {
            return -6;
        }
    }
    out->func_list = secs[0];
    out->public_meta = secs[1];
    out->private_meta = secs[2];
    out->bitcode = secs[3];

    if (out->func_list.offset < AIR_MTLB_HEADER_BYTES ||
        !air_range_ok(slice_sz, out->func_list.offset, 4u)) {
        return -7;
    }
    out->function_count = air_rd32_le(slice + out->func_list.offset);
    if (out->function_count > 16384u) {
        return -8;
    }
    /* Apple MTLB declares func_list.size excluding the 4-byte count prefix. */
    if (!air_range_ok(slice_sz, out->func_list.offset + 4u, out->func_list.size)) {
        return -9;
    }

    /* Parse optional trailer tags between func_list end and public_meta.offset
     * (e.g., RLST 16B reflection extent + UUID 16B + ENDT). */
    const uint64_t trailer_start = out->func_list.offset + 4u + out->func_list.size;
    const uint64_t trailer_end = (out->public_meta.offset >= trailer_start &&
                                  out->public_meta.offset <= (uint64_t)slice_sz)
                                     ? out->public_meta.offset
                                     : trailer_start;
    uint64_t cur = trailer_start;
    while (cur + 4u <= trailer_end) {
        const uint32_t tag = air_rd32_le(slice + cur);
        cur += 4u;
        if (tag == AIR_TAG_ENDT) {
            break;
        }
        if (cur + 2u > trailer_end) {
            break;
        }
        const uint16_t tlen = air_rd16_le(slice + cur);
        cur += 2u;
        if (cur + tlen > trailer_end) {
            break;
        }
        if (tag == AIR_TAG_RLST && tlen == 16u) {
            const uint64_t roff = air_rd64_le(slice + cur);
            const uint64_t rsz  = air_rd64_le(slice + cur + 8u);
            if (air_range_ok(slice_sz, roff, rsz)) {
                out->has_reflection_list = true;
                out->reflection_list.offset = roff;
                out->reflection_list.size = rsz;
            }
        } else if (tag == AIR_TAG_UUID && tlen == 16u) {
            out->has_uuid = true;
            memcpy(out->uuid, slice + cur, 16u);
        }
        cur += tlen;
    }

    return 0;
}

/* ============================================================================
 * 6. Function List Tag Parser & Bitcode Unwrapper
 * ============================================================================ */

static inline int air_mtlb_parse_record_at(const AirMetallibInfo *lib,
                                           uint32_t index,
                                           uint64_t rec_off,
                                           uint64_t list_end,
                                           AirFunctionInfo *out,
                                           uint64_t *next_off) {
    if (!lib || !lib->slice_data || !out || rec_off + 4u > list_end) {
        return -1;
    }
    const uint8_t *s = lib->slice_data;
    const uint32_t rec_size = air_rd32_le(s + rec_off);
    if (rec_size < 8u || rec_off + rec_size > list_end) {
        return -2;
    }
    memset(out, 0, sizeof(*out));
    out->index = index;
    out->type = AIR_FUNC_TYPE_UNKNOWN;

    const uint64_t rec_end = rec_off + rec_size;
    uint64_t p = rec_off + 4u;
    bool saw_endt = false;

    while (p + 4u <= rec_end) {
        const uint32_t tag = air_rd32_le(s + p);
        p += 4u;
        if (tag == AIR_TAG_ENDT) {
            saw_endt = true;
            break;
        }
        if (p + 2u > rec_end) {
            return -3;
        }
        const uint16_t n = air_rd16_le(s + p);
        p += 2u;
        if (p + n > rec_end) {
            return -4;
        }
        switch (tag) {
            case AIR_TAG_NAME:
                if (n >= 1u && s[p + n - 1u] == 0u) {
                    out->name = (const char *)(s + p);
                    out->name_len = (uint16_t)(n - 1u);
                }
                break;
            case AIR_TAG_TYPE:
                if (n == 1u) {
                    out->type = s[p];
                }
                break;
            case AIR_TAG_VERS:
                if (n == 8u) {
                    out->has_vers = true;
                    out->air_major  = air_rd16_le(s + p + 0u);
                    out->air_minor  = air_rd16_le(s + p + 2u);
                    out->lang_major = air_rd16_le(s + p + 4u);
                    out->lang_minor = air_rd16_le(s + p + 6u);
                }
                break;
            case AIR_TAG_HASH:
                if (n == 32u) {
                    out->has_hash = true;
                    memcpy(out->hash, s + p, 32u);
                }
                break;
            case AIR_TAG_OFFT:
                if (n == 24u) {
                    out->has_offt = true;
                    out->public_meta_off  = air_rd64_le(s + p + 0u);
                    out->private_meta_off = air_rd64_le(s + p + 8u);
                    out->bitcode_off      = air_rd64_le(s + p + 16u);
                }
                break;
            case AIR_TAG_MDSZ:
                if (n == 8u) {
                    out->has_mdsz = true;
                    out->module_size = air_rd64_le(s + p);
                }
                break;
            case AIR_TAG_BITC:
                out->has_bitc_tag = true;
                if (n == 16u) {
                    out->bitc_tag_off = air_rd64_le(s + p + 0u);
                    out->bitc_tag_len = air_rd64_le(s + p + 8u);
                } else if (n == 8u) {
                    out->bitc_tag_off = air_rd64_le(s + p);
                    out->bitc_tag_len = 0u;
                } else {
                    out->bitc_tag_off = p;
                    out->bitc_tag_len = n;
                }
                break;
            case AIR_TAG_RFLT:
                if (n == 8u) {
                    out->has_rflt = true;
                    out->rflt_off = air_rd64_le(s + p);
                }
                break;
            default:
                break;
        }
        p += n;
    }

    if (!saw_endt || !out->name) {
        return -5;
    }
    if (next_off) {
        *next_off = rec_end;
    }
    return 0;
}

static inline int air_mtlb_get_function(const AirMetallibInfo *lib,
                                        uint32_t target_index,
                                        AirFunctionInfo *out) {
    if (!lib || !out || target_index >= lib->function_count) {
        return -1;
    }
    uint64_t cur = lib->func_list.offset + 4u;
    const uint64_t end = cur + lib->func_list.size;
    AirFunctionInfo tmp;
    for (uint32_t i = 0u; i <= target_index; ++i) {
        uint64_t next = 0u;
        const int rc = air_mtlb_parse_record_at(lib, i, cur, end, &tmp, &next);
        if (rc != 0) {
            return rc;
        }
        cur = next;
    }
    *out = tmp;
    return 0;
}

static inline int air_mtlb_find_function(const AirMetallibInfo *lib,
                                         const char *name,
                                         AirFunctionInfo *out) {
    if (!lib || !name || !out) {
        return -1;
    }
    const size_t want_len = strlen(name);
    uint64_t cur = lib->func_list.offset + 4u;
    const uint64_t end = cur + lib->func_list.size;
    AirFunctionInfo tmp;
    for (uint32_t i = 0u; i < lib->function_count; ++i) {
        uint64_t next = 0u;
        const int rc = air_mtlb_parse_record_at(lib, i, cur, end, &tmp, &next);
        if (rc != 0) {
            return rc;
        }
        if ((size_t)tmp.name_len == want_len &&
            memcmp(tmp.name, name, want_len) == 0) {
            *out = tmp;
            return 0;
        }
        cur = next;
    }
    return -10; /* Not found */
}

static inline uint32_t air_mtlb_list_functions(const AirMetallibInfo *lib,
                                               AirFunctionInfo *out_arr,
                                               uint32_t max_count) {
    if (!lib || !out_arr || max_count == 0u) {
        return 0u;
    }
    uint64_t cur = lib->func_list.offset + 4u;
    const uint64_t end = cur + lib->func_list.size;
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < lib->function_count && count < max_count; ++i) {
        uint64_t next = 0u;
        if (air_mtlb_parse_record_at(lib, i, cur, end, &out_arr[count], &next) != 0) {
            break;
        }
        ++count;
        cur = next;
    }
    return count;
}

/* Extracts raw LLVM bitcode ("BC\xC0\xDE") from a function's module in sections[3]
 * (or BITC tag). Optionally verifies SHA-256(wrapper) == HASH tag. */
static inline int air_mtlb_extract_bitcode(const AirMetallibInfo *lib,
                                           const AirFunctionInfo *fn,
                                           const uint8_t **out_bc,
                                           size_t *out_len,
                                           bool verify_hash) {
    if (!lib || !lib->slice_data || !fn || !out_bc || !out_len) {
        return -1;
    }
    uint64_t wrap_off = 0u;
    uint64_t wrap_sz = 0u;
    if (fn->has_offt && fn->has_mdsz) {
        if (!air_range_ok(lib->bitcode.size, fn->bitcode_off, fn->module_size)) {
            return -2;
        }
        wrap_off = lib->bitcode.offset + fn->bitcode_off;
        wrap_sz = fn->module_size;
    } else if (fn->has_bitc_tag && fn->bitc_tag_len >= 4u) {
        if (air_range_ok(lib->bitcode.size, fn->bitc_tag_off, fn->bitc_tag_len)) {
            wrap_off = lib->bitcode.offset + fn->bitc_tag_off;
            wrap_sz = fn->bitc_tag_len;
        } else if (air_range_ok(lib->slice_size, fn->bitc_tag_off, fn->bitc_tag_len)) {
            wrap_off = fn->bitc_tag_off;
            wrap_sz = fn->bitc_tag_len;
        } else {
            return -3;
        }
    } else {
        return -4;
    }

    if (!air_range_ok(lib->slice_size, wrap_off, wrap_sz) || wrap_sz < 4u) {
        return -5;
    }
    const uint8_t *wrap = lib->slice_data + wrap_off;

    if (verify_hash && fn->has_hash) {
        uint8_t digest[32];
        air_sha256(wrap, (size_t)wrap_sz, digest);
        if (memcmp(digest, fn->hash, 32u) != 0) {
            return -6; /* SHA-256 mismatch */
        }
    }

    const uint32_t magic = air_rd32_le(wrap);
    if (magic == AIR_BC_WRAPPER_MAGIC) {
        if (wrap_sz < 20u) {
            return -7;
        }
        const uint32_t ver = air_rd32_le(wrap + 4u);
        const uint32_t bc_off = air_rd32_le(wrap + 8u);
        const uint32_t bc_sz = air_rd32_le(wrap + 12u);
        if (ver != 0u || bc_off < 20u || bc_sz < 4u ||
            !air_range_ok((size_t)wrap_sz, bc_off, bc_sz)) {
            return -8;
        }
        if (air_rd32_le(wrap + bc_off) != AIR_BC_RAW_MAGIC) {
            return -9;
        }
        *out_bc = wrap + bc_off;
        *out_len = (size_t)bc_sz;
        return 0;
    }
    if (magic == AIR_BC_RAW_MAGIC) {
        *out_bc = wrap;
        *out_len = (size_t)wrap_sz;
        return 0;
    }
    return -10;
}

/* ============================================================================
 * 7. Built-in Role Classifier (Maps QuartzCore / RenderBox / MSL Names to
 *    Phase-4 Hardware Valhall v9 Shaders)
 * ============================================================================ */

static inline bool air_ascii_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) {
        return false;
    }
    for (const char *h = hay; *h; ++h) {
        const char *a = h;
        const char *b = needle;
        while (*a && *b) {
            char ca = *a;
            char cb = *b;
            if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
            if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
            if (ca != cb) break;
            ++a;
            ++b;
        }
        if (*b == '\0') {
            return true;
        }
    }
    return false;
}

static inline AirBuiltinRole air_classify_builtin_role(const char *name,
                                                       uint8_t air_type,
                                                       const char *msl_src) {
    const bool hints_tex =
        air_ascii_contains_ci(name, "tex") ||
        air_ascii_contains_ci(name, "image") ||
        air_ascii_contains_ci(name, "quad") ||
        air_ascii_contains_ci(name, "blit") ||
        air_ascii_contains_ci(name, "sample") ||
        air_ascii_contains_ci(name, "std_vert") ||
        air_ascii_contains_ci(name, "fixed_vert") ||
        air_ascii_contains_ci(name, "fixed_frag") ||
        air_ascii_contains_ci(name, "composite") ||
        (msl_src && (air_ascii_contains_ci(msl_src, "texture2d") ||
                     air_ascii_contains_ci(msl_src, ".sample(")));
    const bool hints_solid =
        air_ascii_contains_ci(name, "solid") ||
        air_ascii_contains_ci(name, "color_frag") ||
        air_ascii_contains_ci(name, "flat");
    const bool hints_tile =
        air_ascii_contains_ci(name, "tile_store") ||
        air_ascii_contains_ci(name, "st_tile");
    const bool hints_copy =
        air_ascii_contains_ci(name, "copy") ||
        air_ascii_contains_ci(name, "blit2d") ||
        air_ascii_contains_ci(name, "downsample") ||
        (msl_src && air_ascii_contains_ci(msl_src, "copy"));
    const bool hints_fill =
        air_ascii_contains_ci(name, "fill") ||
        air_ascii_contains_ci(name, "clear") ||
        air_ascii_contains_ci(name, "memset");

    if (air_type == AIR_FUNC_TYPE_VERTEX ||
        (air_type == AIR_FUNC_TYPE_UNKNOWN &&
         (air_ascii_contains_ci(name, "vert") || air_ascii_contains_ci(name, "_vs")))) {
        return hints_solid ? AIR_ROLE_SOLID_2D_VS :
               (hints_tex ? AIR_ROLE_TEX2D_QUAD_VS : AIR_ROLE_SOLID_2D_VS);
    }
    if (air_type == AIR_FUNC_TYPE_FRAGMENT ||
        (air_type == AIR_FUNC_TYPE_UNKNOWN &&
         (air_ascii_contains_ci(name, "frag") || air_ascii_contains_ci(name, "_fs")))) {
        if (hints_tile) return AIR_ROLE_TILE_STORE_FS;
        if (hints_solid) return AIR_ROLE_SOLID_2D_FS;
        return hints_tex ? AIR_ROLE_TEX2D_QUAD_FS : AIR_ROLE_SOLID_2D_FS;
    }
    if (air_type == AIR_FUNC_TYPE_KERNEL ||
        (air_type == AIR_FUNC_TYPE_UNKNOWN &&
         (air_ascii_contains_ci(name, "compute") || air_ascii_contains_ci(name, "kernel") ||
          hints_fill || hints_copy))) {
        return hints_copy ? AIR_ROLE_COMPUTE_COPY_2D : AIR_ROLE_COMPUTE_FILL_U32;
    }
    return AIR_ROLE_UNKNOWN;
}

#ifdef __cplusplus
}
#endif

#endif /* CPDAY11_AIR_METALLIB_H */
