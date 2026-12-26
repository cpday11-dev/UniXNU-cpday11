/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Coolpad CPDAY11 Wi-Fi 802.11 Management, BSS Cache, RFC1042 Framing, and
 * WPA2-PSK (IEEE 802.11i / CCMP-128 / 4-Way EAPOL) Pure C11/C++20 Engine.
 *
 * Zero XNU dependencies and zero floating-point arithmetic (-mgeneral-regs-only
 * safe). Self-contained cryptographic primitives (SHA-1, HMAC-SHA1, PBKDF2-SHA1,
 * PRF-384, AES-128 Decrypt, RFC 3394 AES Key Unwrap) verified against official
 * FIPS-180-4 / RFC-6070 / FIPS-197 / RFC-3394 test vectors in host ASan/UBSan.
 */
#ifndef MTK_WIFI_WPA_H
#define MTK_WIFI_WPA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constant-Time Comparison & Big-Endian Helpers
 * ========================================================================= */
static inline int mtk_ct_memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    uint8_t diff = 0U;
    for (size_t i = 0; i < n; ++i) diff |= (uint8_t)(pa[i] ^ pb[i]);
    return (int)diff;
}

static inline uint32_t mtk_be32_rd(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void mtk_be32_wr(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static inline uint16_t mtk_be16_rd(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void mtk_be16_wr(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFU);
    p[1] = (uint8_t)(v & 0xFFU);
}

static inline uint16_t mtk_le16_rd(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void mtk_le16_wr(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

/* =========================================================================
 * SHA-1 (FIPS 180-4) & HMAC-SHA1 (RFC 2104)
 * ========================================================================= */
typedef struct {
    uint32_t h[5];
    uint64_t total_bits;
    uint8_t  buf[64];
    size_t   buf_len;
} MtkSha1Ctx;

static inline uint32_t mtk_rol32(uint32_t v, unsigned n) {
    return (v << n) | (v >> (32U - n));
}

static inline void mtk_sha1_compress(uint32_t h[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (unsigned i = 0U; i < 16U; ++i) w[i] = mtk_be32_rd(block + i * 4U);
    for (unsigned i = 16U; i < 80U; ++i) {
        w[i] = mtk_rol32(w[i - 3U] ^ w[i - 8U] ^ w[i - 14U] ^ w[i - 16U], 1U);
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (unsigned i = 0U; i < 80U; ++i) {
        uint32_t f = 0U, k = 0U;
        if (i < 20U) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999U;
        } else if (i < 40U) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1U;
        } else if (i < 60U) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCU;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6U;
        }
        const uint32_t tmp = mtk_rol32(a, 5U) + f + e + k + w[i];
        e = d;
        d = c;
        c = mtk_rol32(b, 30U);
        b = a;
        a = tmp;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

static inline void mtk_sha1_init(MtkSha1Ctx *c) {
    c->h[0] = 0x67452301U;
    c->h[1] = 0xEFCDAB89U;
    c->h[2] = 0x98BADCFEU;
    c->h[3] = 0x10325476U;
    c->h[4] = 0xC3D2E1F0U;
    c->total_bits = 0ULL;
    c->buf_len = 0U;
}

static inline void mtk_sha1_update(MtkSha1Ctx *c, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    c->total_bits += (uint64_t)len * 8ULL;
    while (len > 0U) {
        if (c->buf_len == 0U && len >= 64U) {
            mtk_sha1_compress(c->h, p);
            p += 64U;
            len -= 64U;
        } else {
            const size_t take = (64U - c->buf_len < len) ? (64U - c->buf_len) : len;
            memcpy(c->buf + c->buf_len, p, take);
            c->buf_len += take;
            p += take;
            len -= take;
            if (c->buf_len == 64U) {
                mtk_sha1_compress(c->h, c->buf);
                c->buf_len = 0U;
            }
        }
    }
}

static inline void mtk_sha1_final(MtkSha1Ctx *c, uint8_t digest[20]) {
    c->buf[c->buf_len++] = 0x80U;
    if (c->buf_len > 56U) {
        memset(c->buf + c->buf_len, 0, 64U - c->buf_len);
        mtk_sha1_compress(c->h, c->buf);
        c->buf_len = 0U;
    }
    memset(c->buf + c->buf_len, 0, 56U - c->buf_len);
    mtk_be32_wr(c->buf + 56U, (uint32_t)(c->total_bits >> 32));
    mtk_be32_wr(c->buf + 60U, (uint32_t)(c->total_bits & 0xFFFFFFFFULL));
    mtk_sha1_compress(c->h, c->buf);
    for (unsigned i = 0U; i < 5U; ++i) mtk_be32_wr(digest + i * 4U, c->h[i]);
}

static inline void mtk_hmac_sha1(const uint8_t *key, size_t key_len,
                                 const uint8_t *msg, size_t msg_len,
                                 uint8_t out[20]) {
    uint8_t kpad[64];
    memset(kpad, 0, sizeof(kpad));
    if (key_len > 64U) {
        MtkSha1Ctx kc;
        mtk_sha1_init(&kc);
        mtk_sha1_update(&kc, key, key_len);
        mtk_sha1_final(&kc, kpad);
    } else if (key_len > 0U) {
        memcpy(kpad, key, key_len);
    }

    uint8_t ipad[64], opad[64];
    for (unsigned i = 0U; i < 64U; ++i) {
        ipad[i] = (uint8_t)(kpad[i] ^ 0x36U);
        opad[i] = (uint8_t)(kpad[i] ^ 0x5CU);
    }

    uint8_t inner[20];
    MtkSha1Ctx c;
    mtk_sha1_init(&c);
    mtk_sha1_update(&c, ipad, 64U);
    if (msg_len > 0U) mtk_sha1_update(&c, msg, msg_len);
    mtk_sha1_final(&c, inner);

    mtk_sha1_init(&c);
    mtk_sha1_update(&c, opad, 64U);
    mtk_sha1_update(&c, inner, 20U);
    mtk_sha1_final(&c, out);
}

/* IEEE 802.11i PBKDF2-HMAC-SHA1 (4096 iterations -> 32-byte PMK) */
static inline void mtk_wpa2_pbkdf2_sha1(const uint8_t *pass, size_t pass_len,
                                        const uint8_t *ssid, size_t ssid_len,
                                        uint32_t iterations, uint8_t pmk[32]) {
    uint8_t salt[36];
    const size_t slen = (ssid_len <= 32U) ? ssid_len : 32U;
    if (slen > 0U) memcpy(salt, ssid, slen);

    uint8_t out40[40];
    for (uint32_t blk = 1U; blk <= 2U; ++blk) {
        uint8_t u[20], t[20];
        mtk_be32_wr(salt + slen, blk);
        mtk_hmac_sha1(pass, pass_len, salt, slen + 4U, u);
        memcpy(t, u, 20U);
        for (uint32_t it = 1U; it < iterations; ++it) {
            mtk_hmac_sha1(pass, pass_len, u, 20U, u);
            for (unsigned j = 0U; j < 20U; ++j) t[j] ^= u[j];
        }
        memcpy(out40 + (size_t)(blk - 1U) * 20U, t, 20U);
    }
    memcpy(pmk, out40, 32U);
}

/* IEEE 802.11i PRF-384 ("Pairwise key expansion") -> 48B PTK (KCK[16]|KEK[16]|TK[16]) */
static inline void mtk_wpa2_prf384(const uint8_t pmk[32],
                                   const uint8_t mac1[6], const uint8_t mac2[6],
                                   const uint8_t nonce1[32], const uint8_t nonce2[32],
                                   uint8_t ptk[48]) {
    static const uint8_t kLabel[] = "Pairwise key expansion";
    uint8_t data[23U + 76U + 1U]; /* 22B label + NUL + 12B MACs + 64B nonces + 1B counter */
    memcpy(data, kLabel, 23U);

    const bool m1_lt = (memcmp(mac1, mac2, 6U) < 0);
    memcpy(data + 23U, m1_lt ? mac1 : mac2, 6U);
    memcpy(data + 29U, m1_lt ? mac2 : mac1, 6U);

    const bool n1_lt = (memcmp(nonce1, nonce2, 32U) < 0);
    memcpy(data + 35U, n1_lt ? nonce1 : nonce2, 32U);
    memcpy(data + 67U, n1_lt ? nonce2 : nonce1, 32U);

    uint8_t out60[60];
    for (uint8_t ctr = 0U; ctr < 3U; ++ctr) {
        data[99U] = ctr;
        mtk_hmac_sha1(pmk, 32U, data, sizeof(data), out60 + (size_t)ctr * 20U);
    }
    memcpy(ptk, out60, 48U);
}

/* =========================================================================
 * AES-128 (FIPS 197) & RFC 3394 AES Key Wrap/Unwrap (128-bit KEK)
 * ========================================================================= */
static inline uint8_t mtk_aes_xtime(uint8_t x) {
    return (uint8_t)((((uint32_t)x) << 1) ^ ((x & 0x80U) ? 0x1BU : 0x00U));
}

static inline uint8_t mtk_aes_mul(uint8_t a, uint8_t b) {
    uint8_t r = 0U;
    for (unsigned i = 0U; i < 8U; ++i) {
        if (b & 1U) r ^= a;
        a = mtk_aes_xtime(a);
        b >>= 1;
    }
    return r;
}

static const uint8_t kMtkAesSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

static const uint8_t kMtkAesInvSbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d,
};

static inline void mtk_aes128_expand_key(const uint8_t key[16], uint8_t rk[176]) {
    static const uint8_t kRcon[10] = { 0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1B,0x36 };
    memcpy(rk, key, 16U);
    for (unsigned r = 0U; r < 10U; ++r) {
        const uint8_t *prev = rk + r * 16U;
        uint8_t *cur = rk + (r + 1U) * 16U;
        uint8_t t[4] = {
            (uint8_t)(kMtkAesSbox[prev[13]] ^ kRcon[r]),
            kMtkAesSbox[prev[14]],
            kMtkAesSbox[prev[15]],
            kMtkAesSbox[prev[12]],
        };
        for (unsigned j = 0U; j < 4U; ++j) cur[j] = (uint8_t)(prev[j] ^ t[j]);
        for (unsigned j = 4U; j < 16U; ++j) cur[j] = (uint8_t)(prev[j] ^ cur[j - 4U]);
    }
}

static inline void mtk_aes128_encrypt_block(const uint8_t rk[176],
                                            const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (unsigned i = 0U; i < 16U; ++i) s[i] = (uint8_t)(in[i] ^ rk[i]);
    for (unsigned r = 1U; r <= 10U; ++r) {
        uint8_t t[16];
        for (unsigned i = 0U; i < 16U; ++i) s[i] = kMtkAesSbox[s[i]];
        /* ShiftRows */
        t[0]=s[0];  t[4]=s[4];  t[8]=s[8];   t[12]=s[12];
        t[1]=s[5];  t[5]=s[9];  t[9]=s[13];  t[13]=s[1];
        t[2]=s[10]; t[6]=s[14]; t[10]=s[2];  t[14]=s[6];
        t[3]=s[15]; t[7]=s[3];  t[11]=s[7];  t[15]=s[11];
        if (r < 10U) {
            for (unsigned c = 0U; c < 4U; ++c) {
                const uint8_t a0=t[c*4U], a1=t[c*4U+1U], a2=t[c*4U+2U], a3=t[c*4U+3U];
                const uint8_t x = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
                s[c*4U+0U] = (uint8_t)(a0 ^ x ^ mtk_aes_xtime((uint8_t)(a0 ^ a1)));
                s[c*4U+1U] = (uint8_t)(a1 ^ x ^ mtk_aes_xtime((uint8_t)(a1 ^ a2)));
                s[c*4U+2U] = (uint8_t)(a2 ^ x ^ mtk_aes_xtime((uint8_t)(a2 ^ a3)));
                s[c*4U+3U] = (uint8_t)(a3 ^ x ^ mtk_aes_xtime((uint8_t)(a3 ^ a0)));
            }
        } else {
            memcpy(s, t, 16U);
        }
        const uint8_t *kr = rk + r * 16U;
        for (unsigned i = 0U; i < 16U; ++i) s[i] ^= kr[i];
    }
    memcpy(out, s, 16U);
}

static inline void mtk_aes128_decrypt_block(const uint8_t rk[176],
                                            const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (unsigned i = 0U; i < 16U; ++i) s[i] = (uint8_t)(in[i] ^ rk[160U + i]);
    for (unsigned r = 9U; ; --r) {
        uint8_t t[16];
        /* InvShiftRows */
        t[0]=s[0];  t[4]=s[4];  t[8]=s[8];   t[12]=s[12];
        t[1]=s[13]; t[5]=s[1];  t[9]=s[5];   t[13]=s[9];
        t[2]=s[10]; t[6]=s[14]; t[10]=s[2];  t[14]=s[6];
        t[3]=s[7];  t[7]=s[11]; t[11]=s[15]; t[15]=s[3];
        for (unsigned i = 0U; i < 16U; ++i) t[i] = kMtkAesInvSbox[t[i]];
        const uint8_t *kr = rk + r * 16U;
        for (unsigned i = 0U; i < 16U; ++i) t[i] ^= kr[i];
        if (r == 0U) {
            memcpy(out, t, 16U);
            return;
        }
        /* InvMixColumns */
        for (unsigned c = 0U; c < 4U; ++c) {
            const uint8_t a0=t[c*4U], a1=t[c*4U+1U], a2=t[c*4U+2U], a3=t[c*4U+3U];
            s[c*4U+0U] = (uint8_t)(mtk_aes_mul(a0,14)^mtk_aes_mul(a1,11)^mtk_aes_mul(a2,13)^mtk_aes_mul(a3,9));
            s[c*4U+1U] = (uint8_t)(mtk_aes_mul(a0,9)^mtk_aes_mul(a1,14)^mtk_aes_mul(a2,11)^mtk_aes_mul(a3,13));
            s[c*4U+2U] = (uint8_t)(mtk_aes_mul(a0,13)^mtk_aes_mul(a1,9)^mtk_aes_mul(a2,14)^mtk_aes_mul(a3,11));
            s[c*4U+3U] = (uint8_t)(mtk_aes_mul(a0,11)^mtk_aes_mul(a1,13)^mtk_aes_mul(a2,9)^mtk_aes_mul(a3,14));
        }
    }
}

/* RFC 3394 AES-128 Key Wrap (for host testing & AP simulation): plain_len = 8*n */
static inline int mtk_aes_key_wrap(const uint8_t kek[16], const uint8_t *plain, size_t n_blocks,
                                   uint8_t *out) {
    if (!kek || !plain || !out || n_blocks == 0U || n_blocks > 32U) return -22;
    uint8_t rk[176];
    mtk_aes128_expand_key(kek, rk);
    uint8_t a[8];
    memset(a, 0xA6, 8U);
    memcpy(out + 8U, plain, n_blocks * 8U);

    for (uint32_t j = 0U; j < 6U; ++j) {
        for (size_t i = 1U; i <= n_blocks; ++i) {
            uint8_t blk[16], enc[16];
            memcpy(blk, a, 8U);
            memcpy(blk + 8U, out + i * 8U, 8U);
            mtk_aes128_encrypt_block(rk, blk, enc);
            const uint32_t t = (uint32_t)(n_blocks * (size_t)j + i);
            memcpy(a, enc, 8U);
            a[4] ^= (uint8_t)((t >> 24) & 0xFFU);
            a[5] ^= (uint8_t)((t >> 16) & 0xFFU);
            a[6] ^= (uint8_t)((t >> 8) & 0xFFU);
            a[7] ^= (uint8_t)(t & 0xFFU);
            memcpy(out + i * 8U, enc + 8U, 8U);
        }
    }
    memcpy(out, a, 8U);
    return 0;
}

/* RFC 3394 AES-128 Key Unwrap: cipher_len = (n_blocks + 1) * 8 -> plain[n_blocks * 8] */
static inline int mtk_aes_key_unwrap(const uint8_t kek[16], const uint8_t *cipher,
                                     size_t cipher_len, uint8_t *plain_out) {
    if (!kek || !cipher || !plain_out || cipher_len < 16U || (cipher_len & 7U) != 0U) return -22;
    const size_t n = (cipher_len / 8U) - 1U;
    if (n == 0U || n > 32U) return -22;

    uint8_t rk[176];
    mtk_aes128_expand_key(kek, rk);
    uint8_t a[8];
    memcpy(a, cipher, 8U);
    memcpy(plain_out, cipher + 8U, n * 8U);

    for (int j = 5; j >= 0; --j) {
        for (size_t i = n; i >= 1U; --i) {
            const uint32_t t = (uint32_t)(n * (size_t)j + i);
            uint8_t blk[16], dec[16];
            memcpy(blk, a, 8U);
            blk[4] ^= (uint8_t)((t >> 24) & 0xFFU);
            blk[5] ^= (uint8_t)((t >> 16) & 0xFFU);
            blk[6] ^= (uint8_t)((t >> 8) & 0xFFU);
            blk[7] ^= (uint8_t)(t & 0xFFU);
            memcpy(blk + 8U, plain_out + (i - 1U) * 8U, 8U);
            mtk_aes128_decrypt_block(rk, blk, dec);
            memcpy(a, dec, 8U);
            memcpy(plain_out + (i - 1U) * 8U, dec + 8U, 8U);
        }
    }

    static const uint8_t kIv[8] = { 0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6 };
    if (mtk_ct_memcmp(a, kIv, 8U) != 0) {
        memset(plain_out, 0, n * 8U);
        return -74; /* -EBADMSG */
    }
    return 0;
}

/* =========================================================================
 * 802.11 BSS Scan Cache & Management Frame Builders / Parsers
 * ========================================================================= */
#define MTK_WIFI_BSS_CACHE_MAX          64U
#define MTK_WIFI_BSS_IE_MAX             512U

typedef struct {
    uint8_t  valid;
    uint8_t  bssid[6];
    uint8_t  ssid[32];
    uint8_t  ssid_len;
    uint8_t  channel;
    int8_t   rssi_dbm;
    uint8_t  is_wpa2;
    uint8_t  country[2];
    uint16_t beacon_interval;
    uint16_t capability;
    uint16_t ie_len;
    uint64_t last_seen_ms;
    uint8_t  ie[MTK_WIFI_BSS_IE_MAX];
} MtkWifiBssEntry;

typedef struct {
    MtkWifiBssEntry entries[MTK_WIFI_BSS_CACHE_MAX];
    uint32_t        count;
} MtkWifiBssCache;

/* Ingest an 802.11 Beacon (0x80) or Probe Response (0x50) into the BSS cache */
static inline bool mtk_wifi_bss_ingest_mgmt(MtkWifiBssCache *cache,
                                            const uint8_t *frame, size_t len,
                                            uint8_t rx_channel, int8_t rssi_dbm,
                                            uint64_t now_ms) {
    if (!cache || !frame || len < 36U) return false;
    const uint16_t fc = mtk_le16_rd(frame);
    const uint8_t ftype = (uint8_t)((fc >> 2) & 0x03U);
    const uint8_t stype = (uint8_t)((fc >> 4) & 0x0FU);
    if (ftype != 0U || (stype != 8U && stype != 5U)) return false;

    const uint8_t *bssid = frame + 16U;
    const uint16_t bcn_int = mtk_le16_rd(frame + 32U);
    const uint16_t capab = mtk_le16_rd(frame + 34U);
    const uint8_t *ies = frame + 36U;
    const size_t ie_len = len - 36U;

    uint8_t ssid[32];
    uint8_t ssid_len = 0U;
    uint8_t ch = rx_channel;
    uint8_t is_wpa2 = 0U;
    uint8_t cc[2] = { 0U, 0U };

    for (size_t off = 0U; off + 2U <= ie_len; ) {
        const uint8_t id = ies[off];
        const uint8_t elen = ies[off + 1U];
        if (off + 2U + elen > ie_len) break;
        const uint8_t *v = ies + off + 2U;
        if (id == 0U && elen <= 32U) {
            ssid_len = elen;
            if (elen > 0U) memcpy(ssid, v, elen);
        } else if (id == 3U && elen == 1U && v[0] != 0U) {
            ch = v[0];
        } else if (id == 7U && elen >= 2U && v[0] >= 'A' && v[0] <= 'Z' &&
                   v[1] >= 'A' && v[1] <= 'Z') {
            cc[0] = v[0]; cc[1] = v[1];
        } else if (id == 48U && elen >= 2U) {
            is_wpa2 = 1U;
        }
        off += (size_t)(2U + elen);
    }

    int slot = -1;
    uint64_t oldest_ms = UINT64_MAX;
    int oldest_idx = 0;
    for (uint32_t i = 0U; i < MTK_WIFI_BSS_CACHE_MAX; ++i) {
        if (cache->entries[i].valid && memcmp(cache->entries[i].bssid, bssid, 6U) == 0) {
            slot = (int)i;
            break;
        }
        if (!cache->entries[i].valid && slot < 0) {
            slot = (int)i;
        } else if (cache->entries[i].valid && cache->entries[i].last_seen_ms < oldest_ms) {
            oldest_ms = cache->entries[i].last_seen_ms;
            oldest_idx = (int)i;
        }
    }
    if (slot < 0) slot = oldest_idx;

    MtkWifiBssEntry *e = &cache->entries[slot];
    const bool was_valid = (e->valid != 0U);
    e->valid = 1U;
    memcpy(e->bssid, bssid, 6U);
    if (ssid_len > 0U || !was_valid) {
        e->ssid_len = ssid_len;
        memset(e->ssid, 0, sizeof(e->ssid));
        if (ssid_len > 0U) memcpy(e->ssid, ssid, ssid_len);
    }
    e->channel = (ch != 0U) ? ch : 1U;
    e->rssi_dbm = rssi_dbm;
    e->is_wpa2 = is_wpa2;
    if (cc[0] != 0U) { e->country[0] = cc[0]; e->country[1] = cc[1]; }
    e->beacon_interval = bcn_int;
    e->capability = capab;
    e->last_seen_ms = now_ms;
    const size_t copy_ie = (ie_len < MTK_WIFI_BSS_IE_MAX) ? ie_len : MTK_WIFI_BSS_IE_MAX;
    e->ie_len = (uint16_t)copy_ie;
    if (copy_ie > 0U) memcpy(e->ie, ies, copy_ie);

    uint32_t cnt = 0U;
    for (uint32_t i = 0U; i < MTK_WIFI_BSS_CACHE_MAX; ++i) {
        if (cache->entries[i].valid) cnt++;
    }
    cache->count = cnt;
    return true;
}

/* Standard 22-byte WPA2-PSK CCMP-128 RSN Information Element */
static const uint8_t kMtkWpa2RsnIe[22] = {
    0x30U, 20U,             /* RSN IE tag=48, len=20 */
    0x01U, 0x00U,           /* Version 1 */
    0x00U, 0x0FU, 0xACU, 4U,/* Group cipher: CCMP-128 */
    0x01U, 0x00U,           /* Pairwise cipher count: 1 */
    0x00U, 0x0FU, 0xACU, 4U,/* Pairwise cipher: CCMP-128 */
    0x01U, 0x00U,           /* AKM count: 1 */
    0x00U, 0x0FU, 0xACU, 2U,/* AKM: PSK */
    0x00U, 0x00U,           /* RSN capabilities */
};

static inline size_t mtk_wifi_build_auth_req(uint8_t *out, size_t cap,
                                             const uint8_t bssid[6], const uint8_t sa[6],
                                             uint16_t seq_num) {
    if (!out || cap < 30U) return 0U;
    memset(out, 0, 30U);
    mtk_le16_wr(out + 0U, 0x00B0U); /* Mgmt Auth */
    memcpy(out + 4U, bssid, 6U);
    memcpy(out + 10U, sa, 6U);
    memcpy(out + 16U, bssid, 6U);
    mtk_le16_wr(out + 22U, (uint16_t)(seq_num << 4));
    mtk_le16_wr(out + 24U, 0U); /* Open System */
    mtk_le16_wr(out + 26U, 1U); /* Auth Seq 1 */
    mtk_le16_wr(out + 28U, 0U); /* Status 0 */
    return 30U;
}

static inline size_t mtk_wifi_build_assoc_req(uint8_t *out, size_t cap,
                                              const uint8_t bssid[6], const uint8_t sa[6],
                                              const uint8_t *ssid, uint8_t ssid_len,
                                              bool is_5g, bool wpa2, uint16_t seq_num) {
    if (!out || !ssid || ssid_len > 32U || cap < 128U) return 0U;
    size_t pos = 0U;
    memset(out, 0, 28U);
    mtk_le16_wr(out + 0U, 0x0000U); /* Mgmt AssocReq */
    memcpy(out + 4U, bssid, 6U);
    memcpy(out + 10U, sa, 6U);
    memcpy(out + 16U, bssid, 6U);
    mtk_le16_wr(out + 22U, (uint16_t)(seq_num << 4));
    const uint16_t capab = (uint16_t)(0x0401U | (wpa2 ? 0x0010U : 0U)); /* ESS|ShortSlot[|Priv] */
    mtk_le16_wr(out + 24U, capab);
    mtk_le16_wr(out + 26U, 10U); /* Listen interval */
    pos = 28U;

    /* SSID IE (0) */
    out[pos++] = 0U;
    out[pos++] = ssid_len;
    memcpy(out + pos, ssid, ssid_len);
    pos += ssid_len;

    /* Supported Rates IE (1) */
    if (is_5g) {
        static const uint8_t kRates5g[] = { 0x8CU, 0x12U, 0x98U, 0x24U, 0xB0U, 0x48U, 0x60U, 0x6CU };
        out[pos++] = 1U;
        out[pos++] = (uint8_t)sizeof(kRates5g);
        memcpy(out + pos, kRates5g, sizeof(kRates5g));
        pos += sizeof(kRates5g);
    } else {
        static const uint8_t kRates2g[] = { 0x82U, 0x84U, 0x8BU, 0x96U, 0x0CU, 0x12U, 0x18U, 0x24U };
        static const uint8_t kExt2g[] = { 0x30U, 0x48U, 0x60U, 0x6CU };
        out[pos++] = 1U;
        out[pos++] = (uint8_t)sizeof(kRates2g);
        memcpy(out + pos, kRates2g, sizeof(kRates2g));
        pos += sizeof(kRates2g);
        out[pos++] = 50U;
        out[pos++] = (uint8_t)sizeof(kExt2g);
        memcpy(out + pos, kExt2g, sizeof(kExt2g));
        pos += sizeof(kExt2g);
    }

    if (wpa2) {
        memcpy(out + pos, kMtkWpa2RsnIe, sizeof(kMtkWpa2RsnIe));
        pos += sizeof(kMtkWpa2RsnIe);
    }
    return pos;
}

static inline size_t mtk_wifi_build_deauth(uint8_t *out, size_t cap,
                                           const uint8_t bssid[6], const uint8_t sa[6],
                                           uint16_t reason, uint16_t seq_num) {
    if (!out || cap < 26U) return 0U;
    memset(out, 0, 26U);
    mtk_le16_wr(out + 0U, 0x00C0U); /* Mgmt Deauth */
    memcpy(out + 4U, bssid, 6U);
    memcpy(out + 10U, sa, 6U);
    memcpy(out + 16U, bssid, 6U);
    mtk_le16_wr(out + 22U, (uint16_t)(seq_num << 4));
    mtk_le16_wr(out + 24U, reason);
    return 26U;
}

/* Convert 802.11 Data frame (RFC1042 LLC/SNAP) into 14B Ethernet-II + payload */
static inline size_t mtk_wifi_80211_data_to_eth(const uint8_t *frame, size_t len,
                                                uint8_t *eth_out, size_t cap) {
    if (!frame || !eth_out || len < 32U) return 0U;
    const uint16_t fc = mtk_le16_rd(frame);
    const uint8_t ftype = (uint8_t)((fc >> 2) & 0x03U);
    const uint8_t stype = (uint8_t)((fc >> 4) & 0x0FU);
    if (ftype != 2U || (stype & 0x04U)) return 0U; /* Must be data with payload */

    const bool to_ds = (fc & 0x0100U) != 0U;
    const bool from_ds = (fc & 0x0200U) != 0U;
    if (to_ds && from_ds) return 0U;
    const size_t hdr_len = (stype & 0x08U) ? 26U : 24U;
    if (len < hdr_len + 8U) return 0U;

    const uint8_t *llc = frame + hdr_len;
    if (llc[0] != 0xAAU || llc[1] != 0xAAU || llc[2] != 0x03U ||
        llc[3] != 0x00U || llc[4] != 0x00U || (llc[5] != 0x00U && llc[5] != 0xF8U)) {
        return 0U;
    }

    const size_t pay_len = len - (hdr_len + 8U);
    if (14U + pay_len > cap) return 0U;

    const uint8_t *da = from_ds ? (frame + 4U) : (to_ds ? (frame + 16U) : (frame + 4U));
    const uint8_t *sa = from_ds ? (frame + 16U) : (frame + 10U);
    memcpy(eth_out, da, 6U);
    memcpy(eth_out + 6U, sa, 6U);
    eth_out[12] = llc[6];
    eth_out[13] = llc[7];
    if (pay_len > 0U) memcpy(eth_out + 14U, frame + hdr_len + 8U, pay_len);
    return 14U + pay_len;
}

/* Wrap an EAPOL payload (ethertype 0x888E) in an 802.11 ToDS Data + RFC1042 LLC frame */
static inline size_t mtk_wifi_wrap_80211_eapol(uint8_t *out, size_t cap,
                                               const uint8_t bssid[6], const uint8_t sa[6],
                                               const uint8_t *eapol, size_t eapol_len,
                                               uint16_t seq_num) {
    if (!out || !eapol || 32U + eapol_len > cap) return 0U;
    memset(out, 0, 24U);
    mtk_le16_wr(out + 0U, 0x0108U); /* Data | ToDS */
    memcpy(out + 4U, bssid, 6U);    /* Addr1 = BSSID */
    memcpy(out + 10U, sa, 6U);      /* Addr2 = STA */
    memcpy(out + 16U, bssid, 6U);   /* Addr3 = DA (AP) */
    mtk_le16_wr(out + 22U, (uint16_t)(seq_num << 4));
    static const uint8_t kLlcEapol[8] = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8E };
    memcpy(out + 24U, kLlcEapol, 8U);
    memcpy(out + 32U, eapol, eapol_len);
    return 32U + eapol_len;
}

/* =========================================================================
 * WPA2-PSK 4-Way EAPOL Handshake State Machine (CCMP-128 / HMAC-SHA1-128)
 * ========================================================================= */
#define MTK_EAPOL_KEY_INFO_VER_MASK     0x0007U
#define MTK_EAPOL_KEY_INFO_PAIRWISE     (1U << 3)
#define MTK_EAPOL_KEY_INFO_INSTALL      (1U << 6)
#define MTK_EAPOL_KEY_INFO_ACK          (1U << 7)
#define MTK_EAPOL_KEY_INFO_MIC          (1U << 8)
#define MTK_EAPOL_KEY_INFO_SECURE       (1U << 9)
#define MTK_EAPOL_KEY_INFO_ENC_DATA     (1U << 12)

enum {
    MTK_WPA2_RX_IGNORED    = 0,
    MTK_WPA2_RX_SEND_MSG2  = 1,
    MTK_WPA2_RX_SEND_MSG4  = 2, /* PTK & optional GTK ready to install */
    MTK_WPA2_RX_BAD_MIC    = -1,
};

typedef struct {
    uint8_t pmk[32];
    uint8_t sta_mac[6];
    uint8_t bssid[6];
    uint8_t snonce[32];
    uint8_t anonce[32];
    uint8_t ptk[48]; /* [0..15] KCK, [16..31] KEK, [32..47] TK */
    uint8_t gtk[16];
    uint8_t gtk_id;
    uint8_t has_ptk;
    uint8_t has_gtk;
    uint8_t msg1_seen;
    uint8_t msg3_seen;
} MtkWpa2State;

static inline void mtk_wpa2_init(MtkWpa2State *st, const uint8_t pmk[32],
                                 const uint8_t sta_mac[6], const uint8_t bssid[6],
                                 const uint8_t snonce[32]) {
    memset(st, 0, sizeof(*st));
    memcpy(st->pmk, pmk, 32U);
    memcpy(st->sta_mac, sta_mac, 6U);
    memcpy(st->bssid, bssid, 6U);
    memcpy(st->snonce, snonce, 32U);
}

static inline void mtk_wpa2_extract_gtk_kde(MtkWpa2State *st, const uint8_t *kd, size_t kd_len) {
    for (size_t off = 0U; off + 2U <= kd_len; ) {
        const uint8_t eid = kd[off];
        const uint8_t elen = kd[off + 1U];
        /* IEEE 802.11-2016 12.7.2: 0xDD with elen==0 marks trailing zero padding. */
        if (eid == 0xDDU && elen == 0U) break;
        if (off + 2U + elen > kd_len) break;
        if (eid == 0xDDU && elen >= 22U && kd[off + 2U] == 0x00U && kd[off + 3U] == 0x0FU &&
            kd[off + 4U] == 0xACU && kd[off + 5U] == 0x01U) {
            /* GTK KDE: OUI 00-0F-AC, Data Type 01, KeyID[1:0], rsv, 16B CCMP GTK */
            st->gtk_id = (uint8_t)(kd[off + 6U] & 0x03U);
            memcpy(st->gtk, kd + off + 8U, 16U);
            st->has_gtk = 1U;
            return;
        }
        /* Skip non-GTK IEs (e.g. RSN IE 0x30, Mobility Domain 0x36, PMKID KDE). */
        off += (size_t)(2U + elen);
    }
}

/* Process incoming EAPOL packet (starts at EAPOL 4-byte header, after 0x888E ethertype).
 * On SEND_MSG2 or SEND_MSG4, populates reply_out[0..*reply_len_out). */
static inline int mtk_wpa2_handle_eapol(MtkWpa2State *st,
                                        const uint8_t *eapol, size_t eapol_len,
                                        uint8_t *reply_out, size_t reply_cap,
                                        size_t *reply_len_out) {
    if (!st || !eapol || !reply_out || !reply_len_out || eapol_len < 99U) return MTK_WPA2_RX_IGNORED;
    if (eapol[1] != 0x03U) return MTK_WPA2_RX_IGNORED; /* Must be EAPOL-Key */
    const uint16_t body_len = mtk_be16_rd(eapol + 2U);
    if ((size_t)(4U + body_len) > eapol_len || body_len < 95U) return MTK_WPA2_RX_IGNORED;
    if (eapol[4] != 0x02U) return MTK_WPA2_RX_IGNORED; /* RSN Key Descriptor */

    const uint16_t key_info = mtk_be16_rd(eapol + 5U);
    const uint16_t key_ver = (uint16_t)(key_info & MTK_EAPOL_KEY_INFO_VER_MASK);
    const uint16_t key_data_len = mtk_be16_rd(eapol + 97U);
    if ((size_t)(99U + key_data_len) > eapol_len) return MTK_WPA2_RX_IGNORED;
    if (!(key_info & MTK_EAPOL_KEY_INFO_PAIRWISE) || !(key_info & MTK_EAPOL_KEY_INFO_ACK)) {
        return MTK_WPA2_RX_IGNORED;
    }

    /* Message 1: Pairwise + Ack, NO MIC, NO Install */
    if (!(key_info & MTK_EAPOL_KEY_INFO_MIC) && !(key_info & MTK_EAPOL_KEY_INFO_INSTALL)) {
        memcpy(st->anonce, eapol + 17U, 32U);
        mtk_wpa2_prf384(st->pmk, st->sta_mac, st->bssid, st->snonce, st->anonce, st->ptk);
        st->has_ptk = 1U;
        st->msg1_seen = 1U;

        const size_t msg2_len = 99U + sizeof(kMtkWpa2RsnIe);
        if (reply_cap < msg2_len) return MTK_WPA2_RX_IGNORED;
        memset(reply_out, 0, msg2_len);
        reply_out[0] = 0x01U; /* EAPOL v1 */
        reply_out[1] = 0x03U; /* EAPOL-Key */
        mtk_be16_wr(reply_out + 2U, (uint16_t)(msg2_len - 4U));
        reply_out[4] = 0x02U; /* RSN descriptor */
        mtk_be16_wr(reply_out + 5U, (uint16_t)(MTK_EAPOL_KEY_INFO_PAIRWISE |
                                               MTK_EAPOL_KEY_INFO_MIC | key_ver));
        mtk_be16_wr(reply_out + 7U, 0U);
        memcpy(reply_out + 9U, eapol + 9U, 8U); /* Replay counter */
        memcpy(reply_out + 17U, st->snonce, 32U);
        mtk_be16_wr(reply_out + 97U, (uint16_t)sizeof(kMtkWpa2RsnIe));
        memcpy(reply_out + 99U, kMtkWpa2RsnIe, sizeof(kMtkWpa2RsnIe));

        uint8_t mic[20];
        mtk_hmac_sha1(st->ptk, 16U, reply_out, msg2_len, mic);
        memcpy(reply_out + 81U, mic, 16U);
        *reply_len_out = msg2_len;
        return MTK_WPA2_RX_SEND_MSG2;
    }

    /* Message 3: Pairwise + Ack + MIC (+ Secure/Install) */
    if ((key_info & MTK_EAPOL_KEY_INFO_MIC) && st->has_ptk) {
        if (memcmp(st->anonce, eapol + 17U, 32U) != 0) return MTK_WPA2_RX_BAD_MIC;

        /* Verify HMAC-SHA1-128 MIC (zeroing MIC field [81..96]) */
        uint8_t tmp[512];
        const size_t full_len = (size_t)(4U + body_len);
        if (full_len > sizeof(tmp)) return MTK_WPA2_RX_BAD_MIC;
        memcpy(tmp, eapol, full_len);
        memset(tmp + 81U, 0, 16U);
        uint8_t expect_mic[20];
        mtk_hmac_sha1(st->ptk, 16U, tmp, full_len, expect_mic);
        if (mtk_ct_memcmp(expect_mic, eapol + 81U, 16U) != 0) return MTK_WPA2_RX_BAD_MIC;

        /* Unwrap encrypted Key Data (RFC 3394 AES-128 KEK = PTK[16..31]) to get GTK */
        if ((key_info & MTK_EAPOL_KEY_INFO_ENC_DATA) != 0U) {
            if (key_data_len < 16U || key_data_len > 256U || (key_data_len & 7U) != 0U) {
                return MTK_WPA2_RX_BAD_MIC;
            }
            uint8_t plain[256];
            const int urc = mtk_aes_key_unwrap(st->ptk + 16U, eapol + 99U, key_data_len, plain);
            if (urc != 0) {
                memset(plain, 0, sizeof(plain));
                return MTK_WPA2_RX_BAD_MIC;
            }
            mtk_wpa2_extract_gtk_kde(st, plain, (size_t)(key_data_len - 8U));
            memset(plain, 0, sizeof(plain));
        }
        st->msg3_seen = 1U;

        const size_t msg4_len = 99U;
        if (reply_cap < msg4_len) return MTK_WPA2_RX_IGNORED;
        memset(reply_out, 0, msg4_len);
        reply_out[0] = 0x01U;
        reply_out[1] = 0x03U;
        mtk_be16_wr(reply_out + 2U, (uint16_t)(msg4_len - 4U));
        reply_out[4] = 0x02U;
        mtk_be16_wr(reply_out + 5U, (uint16_t)(MTK_EAPOL_KEY_INFO_PAIRWISE |
                                               MTK_EAPOL_KEY_INFO_MIC |
                                               MTK_EAPOL_KEY_INFO_SECURE | key_ver));
        memcpy(reply_out + 9U, eapol + 9U, 8U); /* Replay counter */

        uint8_t mic[20];
        mtk_hmac_sha1(st->ptk, 16U, reply_out, msg4_len, mic);
        memcpy(reply_out + 81U, mic, 16U);
        *reply_len_out = msg4_len;
        return MTK_WPA2_RX_SEND_MSG4;
    }

    return MTK_WPA2_RX_IGNORED;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_WIFI_WPA_H */
