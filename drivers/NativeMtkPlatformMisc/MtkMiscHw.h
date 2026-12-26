/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * Pure C11 / C++20 Hardware Abstraction for Coolpad CPDAY11 (MediaTek MT6789)
 * Platform Miscellaneous Peripherals:
 *   1. Hardware TRNG:
 *      - ARM SMCCC TRNG v1.0 (0x84000050 / 0xC4000053)
 *      - MediaTek TF-A SiP RNG (0xC2000550 / 0x82000550 / 0xC200026A / 0x8200026A)
 *      - Direct MTK TRNG MMIO fallback (trng@1020F000, GIC SPI 239)
 *      - Strict statistical sanity filter (rejects stuck 0x0/0xFFFFFFFF/repeated words)
 *   2. Rear Camera Flash / Torch LED (awinic,aw3641e 2-GPIO 1-wire pulse IC):
 *      - ENM = GPIO157 (pio@10005000 bank 4 bit 29, MODE19[23:20])
 *      - ENF = GPIO158 (pio@10005000 bank 4 bit 30, MODE19[27:24])
 *      - Verified CPDAY11 pulse params: torch=7 pulses, flash=2 pulses,
 *        initial delay=50 us, width=2 us, max flash strobe timeout=300 ms
 *   3. Side Switch (GPIO12, active-low, pio@10005000 bank 0 bit 12):
 *      - Non-overlapping read-only debounced monitor (never touches GPIO9/GPIO43/EINT)
 *
 * Zero XNU headers, zero floating-point arithmetic, 100% host-testable.
 */

#ifndef MTK_MISC_HW_H
#define MTK_MISC_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Verified MT6789 Physical Addresses (stock_base.dts, mt6789-coolpad-cpday11.dts)
 * ------------------------------------------------------------------------- */
#define MTK_MISC_MMIO_SIZE              0x1000u
#define MTK_TRNG_PHYS                   0x1020F000ULL  /* GIC SPI 239 (0xEF) */
#define MTK_PIO_PHYS                    0x10005000ULL
#define MTK_SPM_PHYS                    0x10006000ULL
#define MTK_SPM_PWR_STATUS              0x016Cu
#define MTK_SPM_PWR_STATUS_2ND          0x0170u

/* MTK TRNG MMIO registers (mtk-rng.c) */
#define MTK_TRNG_CTRL                   0x0000u
#define MTK_TRNG_CTRL_EN                (1u << 0)
#define MTK_TRNG_CTRL_READY             (1u << 31)
#define MTK_TRNG_DATA                   0x0008u

/* SMCCC / MTK TF-A SiP TRNG Function IDs */
#define MTK_SMCCC_TRNG_VERSION          0x84000050ULL
#define MTK_SMCCC_TRNG_RND64            0xC4000053ULL
#define MTK_SMCCC_TRNG_RND32            0x84000053ULL
#define MTK_SIP_KERNEL_GET_RND_64       0xC2000550ULL  /* MTK_SIP_SMC_CMD(0x550) */
#define MTK_SIP_KERNEL_GET_RND_32       0x82000550ULL
#define MTK_SIP_KERNEL_GET_RND_LEG64    0xC200026AULL  /* Legacy MTK TF-A RNG FID */
#define MTK_SIP_KERNEL_GET_RND_LEG32    0x8200026AULL
#define MTK_SMCCC_NOT_SUPPORTED         0xFFFFFFFFFFFFFFFFULL

/* pio@10005000 registers (SET=+0x4, CLR=+0x8) */
#define MTK_PIO_DIR0                    0x0000u  /* GPIO 0..31 */
#define MTK_PIO_DIR4                    0x0040u  /* GPIO 128..159 */
#define MTK_PIO_DIR4_SET                0x0044u
#define MTK_PIO_DOUT4                   0x0140u
#define MTK_PIO_DOUT4_SET               0x0144u
#define MTK_PIO_DOUT4_CLR               0x0148u
#define MTK_PIO_DIN0                    0x0200u  /* GPIO 0..31 */
#define MTK_PIO_MODE19                  0x0430u  /* GPIO 152..159 (4 bits each) */
#define MTK_PIO_MODE19_CLR              0x0438u

/* CPDAY11 verified GPIO assignments */
#define MTK_GPIO_SIDE_SWITCH_BIT        (1u << 12)     /* GPIO12 (bank 0, active-low) */
#define MTK_GPIO_TORCH_ENM_BIT          (1u << 29)     /* GPIO157 (bank 4, active-high) */
#define MTK_GPIO_TORCH_ENF_BIT          (1u << 30)     /* GPIO158 (bank 4, active-high) */
#define MTK_PIO_MODE19_GPIO157_MASK     (0xFu << 20)   /* (157 - 152) * 4 = 20 */
#define MTK_PIO_MODE19_GPIO158_MASK     (0xFu << 24)   /* (158 - 152) * 4 = 24 */

/* CPDAY11 AW3641E verified pulse parameters (mt6789-coolpad-cpday11.dts:107-115) */
#define MTK_AW3641E_TORCH_PULSES        7u
#define MTK_AW3641E_FLASH_PULSES        2u
#define MTK_AW3641E_INIT_DELAY_US       50u
#define MTK_AW3641E_PULSE_WIDTH_US      2u
#define MTK_AW3641E_OFF_SETTLE_US       5000u
#define MTK_AW3641E_FLASH_MAX_US        300000u

typedef enum MtkTrngBackend {
    MTK_TRNG_BACKEND_NONE        = 0,
    MTK_TRNG_BACKEND_SMCCC_TRNG  = 1,
    MTK_TRNG_BACKEND_MTK_SIP_550 = 2,
    MTK_TRNG_BACKEND_MTK_SIP_26A = 3,
    MTK_TRNG_BACKEND_MMIO        = 4
} MtkTrngBackend;

typedef enum MtkTorchMode {
    MTK_TORCH_OFF   = 0,
    MTK_TORCH_ON    = 1,
    MTK_TORCH_FLASH = 2
} MtkTorchMode;

typedef struct MtkSmcRes {
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
} MtkSmcRes;

typedef struct MtkMiscIoOps {
    uint32_t (*spm_read32)(void *ctx, uint32_t off);
    uint32_t (*trng_read32)(void *ctx, uint32_t off);
    void (*trng_write32)(void *ctx, uint32_t off, uint32_t val);
    uint32_t (*pio_read32)(void *ctx, uint32_t off);
    void (*pio_write32)(void *ctx, uint32_t off, uint32_t val);
    MtkSmcRes (*smc)(void *ctx, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3);
    void (*delay_us)(void *ctx, uint32_t us);
    void (*irq_lock)(void *ctx, uint64_t *saved_state);
    void (*irq_unlock)(void *ctx, uint64_t saved_state);
    void *ctx;
} MtkMiscIoOps;

typedef struct MtkMiscHwState {
    MtkMiscIoOps ops;
    bool silicon_verified;
    bool trng_mmio_present;
    bool pio_present;
    bool smc_allowed;

    MtkTrngBackend trng_backend;
    uint64_t trng_sip_fid;
    uint64_t trng_bytes_read;
    uint32_t trng_rejects;

    bool torch_configured;
    MtkTorchMode torch_mode;
    uint32_t torch_toggles;

    /* Side switch (GPIO12) debounce state (2 consecutive matching samples) */
    bool switch_valid;
    bool switch_state;      /* true = pressed/active-low */
    bool switch_raw_prev;
    uint32_t switch_debounce_cnt;
    uint32_t switch_edges;
} MtkMiscHwState;

/* -------------------------------------------------------------------------
 * Strict Read-Only QEMU Dead-Bus Guard (rejects BOTH 0x00000000 & 0xFFFFFFFF)
 * ------------------------------------------------------------------------- */
static inline bool mtk_misc_spm_alive(uint32_t pwr_sta, uint32_t pwr_2nd)
{
    return (pwr_sta != 0u && pwr_sta != 0xFFFFFFFFu &&
            pwr_2nd != 0u && pwr_2nd != 0xFFFFFFFFu);
}

static inline bool mtk_misc_probe_silicon(MtkMiscHwState *s)
{
    if (!s || !s->ops.spm_read32) {
        return false;
    }
    const uint32_t p1 = s->ops.spm_read32(s->ops.ctx, MTK_SPM_PWR_STATUS);
    const uint32_t p2 = s->ops.spm_read32(s->ops.ctx, MTK_SPM_PWR_STATUS_2ND);
    if (!mtk_misc_spm_alive(p1, p2)) {
        s->silicon_verified = false;
        s->trng_mmio_present = false;
        s->pio_present = false;
        s->smc_allowed = false;
        return false;
    }
    s->silicon_verified = true;
    return true;
}

/* -------------------------------------------------------------------------
 * Entropy Sanity Filter (rejects QEMU/dead-bus all-0, all-FF, or stuck RNG)
 * ------------------------------------------------------------------------- */
static inline bool mtk_trng_buffer_sane(const uint8_t *buf, size_t len)
{
    if (!buf || len < 8u) {
        return false;
    }
    bool all_zero = true;
    bool all_ff = true;
    uint32_t first_word = 0u;
    bool all_same_word = true;

    for (size_t i = 0u; i < len; ++i) {
        if (buf[i] != 0x00u) {
            all_zero = false;
        }
        if (buf[i] != 0xFFu) {
            all_ff = false;
        }
    }
    if (all_zero || all_ff) {
        return false;
    }
    for (size_t i = 0u; i + 4u <= len; i += 4u) {
        const uint32_t w =
            (uint32_t)buf[i] |
            ((uint32_t)buf[i + 1u] << 8) |
            ((uint32_t)buf[i + 2u] << 16) |
            ((uint32_t)buf[i + 3u] << 24);
        if (i == 0u) {
            first_word = w;
        } else if (w != first_word) {
            all_same_word = false;
        }
    }
    return !all_same_word;
}

/* -------------------------------------------------------------------------
 * Hardware TRNG Discovery & Sampling
 * Order: ARM SMCCC TRNG -> MTK SiP 0x550 -> MTK SiP 0x26A -> MMIO 0x1020F000
 * ------------------------------------------------------------------------- */
static inline bool mtk_trng_try_smccc_v1(MtkMiscHwState *s)
{
    if (!s || !s->smc_allowed || !s->ops.smc) {
        return false;
    }
    const MtkSmcRes ver = s->ops.smc(s->ops.ctx, MTK_SMCCC_TRNG_VERSION, 0ULL, 0ULL, 0ULL);
    if ((int64_t)ver.a0 < 0 || ver.a0 < 0x10000ULL) {
        return false;
    }
    const MtkSmcRes r = s->ops.smc(s->ops.ctx, MTK_SMCCC_TRNG_RND64, 192ULL, 0ULL, 0ULL);
    if (r.a0 != 0ULL) {
        return false;
    }
    uint8_t sample[24];
    const uint64_t words[3] = { r.a1, r.a2, r.a3 };
    for (size_t w = 0u; w < 3u; ++w) {
        for (size_t b = 0u; b < 8u; ++b) {
            sample[w * 8u + b] = (uint8_t)((words[w] >> (b * 8u)) & 0xFFu);
        }
    }
    return mtk_trng_buffer_sane(sample, sizeof(sample));
}

static inline bool mtk_trng_try_sip_fid(MtkMiscHwState *s, uint64_t fid)
{
    if (!s || !s->smc_allowed || !s->ops.smc) {
        return false;
    }
    uint8_t sample[16];
    for (size_t w = 0u; w < 4u; ++w) {
        const MtkSmcRes r = s->ops.smc(s->ops.ctx, fid, 0ULL, 0ULL, 0ULL);
        if (r.a0 != 0ULL) {
            return false;
        }
        const uint32_t v = (uint32_t)(r.a1 & 0xFFFFFFFFULL);
        sample[w * 4u + 0u] = (uint8_t)(v & 0xFFu);
        sample[w * 4u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
        sample[w * 4u + 2u] = (uint8_t)((v >> 16) & 0xFFu);
        sample[w * 4u + 3u] = (uint8_t)((v >> 24) & 0xFFu);
    }
    return mtk_trng_buffer_sane(sample, sizeof(sample));
}

static inline bool mtk_trng_mmio_read_word(const MtkMiscHwState *s, uint32_t *out_word)
{
    if (!s || !s->trng_mmio_present || !s->ops.trng_read32 || !s->ops.trng_write32 || !out_word) {
        return false;
    }
    for (unsigned tries = 0u; tries < 40u; ++tries) {
        const uint32_t ctrl = s->ops.trng_read32(s->ops.ctx, MTK_TRNG_CTRL);
        if (ctrl == 0xFFFFFFFFu) {
            return false;
        }
        if ((ctrl & MTK_TRNG_CTRL_READY) != 0u) {
            *out_word = s->ops.trng_read32(s->ops.ctx, MTK_TRNG_DATA);
            return true;
        }
        if (s->ops.delay_us) {
            s->ops.delay_us(s->ops.ctx, 2u);
        }
    }
    return false;
}

static inline bool mtk_trng_try_mmio(MtkMiscHwState *s)
{
    if (!s || !s->trng_mmio_present || !s->ops.trng_read32 || !s->ops.trng_write32) {
        return false;
    }
    if (!s->silicon_verified && s->ops.spm_read32 && !mtk_misc_probe_silicon(s)) {
        return false;
    }
    const uint32_t before = s->ops.trng_read32(s->ops.ctx, MTK_TRNG_CTRL);
    if (before == 0xFFFFFFFFu || (!s->silicon_verified && before == 0u)) {
        return false;
    }
    s->ops.trng_write32(s->ops.ctx, MTK_TRNG_CTRL, before | MTK_TRNG_CTRL_EN);
    const uint32_t after = s->ops.trng_read32(s->ops.ctx, MTK_TRNG_CTRL);
    if (after == 0xFFFFFFFFu || (after & MTK_TRNG_CTRL_EN) == 0u) {
        /* TF-A blocked non-secure MMIO access or QEMU unmapped address. */
        return false;
    }

    uint8_t sample[16];
    bool ok = true;
    for (size_t w = 0u; w < 4u; ++w) {
        uint32_t v = 0u;
        if (!mtk_trng_mmio_read_word(s, &v)) {
            ok = false;
            break;
        }
        sample[w * 4u + 0u] = (uint8_t)(v & 0xFFu);
        sample[w * 4u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
        sample[w * 4u + 2u] = (uint8_t)((v >> 16) & 0xFFu);
        sample[w * 4u + 3u] = (uint8_t)((v >> 24) & 0xFFu);
    }
    s->ops.trng_write32(s->ops.ctx, MTK_TRNG_CTRL, after & ~MTK_TRNG_CTRL_EN);
    return ok && mtk_trng_buffer_sane(sample, sizeof(sample));
}

static inline MtkTrngBackend mtk_trng_probe(MtkMiscHwState *s)
{
    if (!s) {
        return MTK_TRNG_BACKEND_NONE;
    }
    s->trng_backend = MTK_TRNG_BACKEND_NONE;
    s->trng_sip_fid = 0ULL;

    if (mtk_trng_try_smccc_v1(s)) {
        s->trng_backend = MTK_TRNG_BACKEND_SMCCC_TRNG;
        return s->trng_backend;
    }
    static const uint64_t kSip550[2] = { MTK_SIP_KERNEL_GET_RND_64, MTK_SIP_KERNEL_GET_RND_32 };
    for (unsigned i = 0u; i < 2u; ++i) {
        if (mtk_trng_try_sip_fid(s, kSip550[i])) {
            s->trng_backend = MTK_TRNG_BACKEND_MTK_SIP_550;
            s->trng_sip_fid = kSip550[i];
            return s->trng_backend;
        }
    }
    static const uint64_t kSip26a[2] = { MTK_SIP_KERNEL_GET_RND_LEG64, MTK_SIP_KERNEL_GET_RND_LEG32 };
    for (unsigned i = 0u; i < 2u; ++i) {
        if (mtk_trng_try_sip_fid(s, kSip26a[i])) {
            s->trng_backend = MTK_TRNG_BACKEND_MTK_SIP_26A;
            s->trng_sip_fid = kSip26a[i];
            return s->trng_backend;
        }
    }
    if (mtk_trng_try_mmio(s)) {
        s->trng_backend = MTK_TRNG_BACKEND_MMIO;
        return s->trng_backend;
    }
    return MTK_TRNG_BACKEND_NONE;
}

static inline size_t mtk_trng_read_bytes(MtkMiscHwState *s, uint8_t *out, size_t len)
{
    if (!s || !out || len < 8u || len > 256u || s->trng_backend == MTK_TRNG_BACKEND_NONE) {
        return 0u;
    }
    size_t got = 0u;
    if (s->trng_backend == MTK_TRNG_BACKEND_SMCCC_TRNG && s->ops.smc) {
        while (got < len) {
            const size_t rem = len - got;
            const size_t chunk = rem > 24u ? 24u : rem;
            const MtkSmcRes r = s->ops.smc(s->ops.ctx, MTK_SMCCC_TRNG_RND64,
                                           (uint64_t)chunk * 8ULL, 0ULL, 0ULL);
            if (r.a0 != 0ULL) {
                break;
            }
            const uint64_t words[3] = { r.a1, r.a2, r.a3 };
            for (size_t i = 0u; i < chunk; ++i) {
                out[got + i] = (uint8_t)((words[i / 8u] >> ((i % 8u) * 8u)) & 0xFFu);
            }
            got += chunk;
        }
    } else if ((s->trng_backend == MTK_TRNG_BACKEND_MTK_SIP_550 ||
                s->trng_backend == MTK_TRNG_BACKEND_MTK_SIP_26A) && s->ops.smc) {
        while (got < len) {
            const MtkSmcRes r = s->ops.smc(s->ops.ctx, s->trng_sip_fid, 0ULL, 0ULL, 0ULL);
            if (r.a0 != 0ULL) {
                break;
            }
            const uint32_t v = (uint32_t)(r.a1 & 0xFFFFFFFFULL);
            for (size_t b = 0u; b < 4u && got < len; ++b, ++got) {
                out[got] = (uint8_t)((v >> (b * 8u)) & 0xFFu);
            }
        }
    } else if (s->trng_backend == MTK_TRNG_BACKEND_MMIO &&
               s->trng_mmio_present && s->ops.trng_read32 && s->ops.trng_write32) {
        const uint32_t ctrl = s->ops.trng_read32(s->ops.ctx, MTK_TRNG_CTRL);
        if (ctrl == 0xFFFFFFFFu) {
            return 0u;
        }
        s->ops.trng_write32(s->ops.ctx, MTK_TRNG_CTRL, ctrl | MTK_TRNG_CTRL_EN);
        while (got < len) {
            uint32_t v = 0u;
            if (!mtk_trng_mmio_read_word(s, &v)) {
                break;
            }
            for (size_t b = 0u; b < 4u && got < len; ++b, ++got) {
                out[got] = (uint8_t)((v >> (b * 8u)) & 0xFFu);
            }
        }
        s->ops.trng_write32(s->ops.ctx, MTK_TRNG_CTRL, ctrl & ~MTK_TRNG_CTRL_EN);
    }

    if (got < 8u || !mtk_trng_buffer_sane(out, got)) {
        s->trng_rejects += 1u;
        return 0u;
    }
    s->trng_bytes_read += (uint64_t)got;
    return got;
}

/* -------------------------------------------------------------------------
 * AW3641E 2-GPIO Torch / Flash Controller (GPIO157 ENM, GPIO158 ENF)
 * ------------------------------------------------------------------------- */
static inline bool mtk_torch_configure_gpios(MtkMiscHwState *s)
{
    if (!s || !s->pio_present || !s->ops.pio_read32 || !s->ops.pio_write32) {
        return false;
    }
    if (!s->silicon_verified && s->ops.spm_read32 && !mtk_misc_probe_silicon(s)) {
        return false;
    }
    const uint32_t probe = s->ops.pio_read32(s->ops.ctx, MTK_PIO_DIR4);
    const uint32_t din0 = s->ops.pio_read32(s->ops.ctx, MTK_PIO_DIN0);
    const uint32_t mode19 = s->ops.pio_read32(s->ops.ctx, MTK_PIO_MODE19);
    if (probe == 0xFFFFFFFFu ||
        (!s->silicon_verified && probe == 0u && din0 == 0u && mode19 == 0u)) {
        return false;
    }
    /* Ensure both GPIO157 & GPIO158 are driven low before switching to GPIO output. */
    s->ops.pio_write32(s->ops.ctx, MTK_PIO_DOUT4_CLR,
                       MTK_GPIO_TORCH_ENM_BIT | MTK_GPIO_TORCH_ENF_BIT);
    s->ops.pio_write32(s->ops.ctx, MTK_PIO_MODE19_CLR,
                       MTK_PIO_MODE19_GPIO157_MASK | MTK_PIO_MODE19_GPIO158_MASK);
    s->ops.pio_write32(s->ops.ctx, MTK_PIO_DIR4_SET,
                       MTK_GPIO_TORCH_ENM_BIT | MTK_GPIO_TORCH_ENF_BIT);
    s->torch_configured = true;
    s->torch_mode = MTK_TORCH_OFF;
    return true;
}

static inline bool mtk_torch_set_mode(MtkMiscHwState *s, MtkTorchMode mode)
{
    if (!s || !s->torch_configured || !s->ops.pio_write32) {
        return false;
    }
    if (mode == s->torch_mode) {
        return true;
    }
    if (mode == MTK_TORCH_OFF) {
        s->ops.pio_write32(s->ops.ctx, MTK_PIO_DOUT4_CLR,
                           MTK_GPIO_TORCH_ENM_BIT | MTK_GPIO_TORCH_ENF_BIT);
        if (s->ops.delay_us) {
            s->ops.delay_us(s->ops.ctx, MTK_AW3641E_OFF_SETTLE_US);
        }
        s->torch_mode = MTK_TORCH_OFF;
        s->torch_toggles += 1u;
        return true;
    }

    const bool is_flash = (mode == MTK_TORCH_FLASH);
    const uint32_t pulses = is_flash ? MTK_AW3641E_FLASH_PULSES : MTK_AW3641E_TORCH_PULSES;

    /* Disable interrupts across the <100 us 1-wire pulse burst (leds-sgm3140.c:66). */
    uint64_t irq_state = 0ULL;
    if (s->ops.irq_lock) {
        s->ops.irq_lock(s->ops.ctx, &irq_state);
    }
    s->ops.pio_write32(s->ops.ctx,
                       is_flash ? MTK_PIO_DOUT4_SET : MTK_PIO_DOUT4_CLR,
                       MTK_GPIO_TORCH_ENF_BIT);
    s->ops.pio_write32(s->ops.ctx, MTK_PIO_DOUT4_SET, MTK_GPIO_TORCH_ENM_BIT);
    if (s->ops.delay_us) {
        s->ops.delay_us(s->ops.ctx, MTK_AW3641E_INIT_DELAY_US);
    }
    for (uint32_t i = 0u; i < pulses; ++i) {
        s->ops.pio_write32(s->ops.ctx, MTK_PIO_DOUT4_CLR, MTK_GPIO_TORCH_ENM_BIT);
        if (s->ops.delay_us) {
            s->ops.delay_us(s->ops.ctx, MTK_AW3641E_PULSE_WIDTH_US);
        }
        s->ops.pio_write32(s->ops.ctx, MTK_PIO_DOUT4_SET, MTK_GPIO_TORCH_ENM_BIT);
        if (s->ops.delay_us) {
            s->ops.delay_us(s->ops.ctx, MTK_AW3641E_PULSE_WIDTH_US);
        }
    }
    if (s->ops.irq_unlock) {
        s->ops.irq_unlock(s->ops.ctx, irq_state);
    }

    s->torch_mode = mode;
    s->torch_toggles += 1u;
    return true;
}

/* -------------------------------------------------------------------------
 * Side Switch Monitor (GPIO12, active-low, read-only PIO DIN0 poll + debounce)
 * Returns true if the debounced state transitioned.
 * ------------------------------------------------------------------------- */
static inline bool mtk_side_switch_poll(MtkMiscHwState *s, bool *out_pressed)
{
    if (!s || !s->pio_present || !s->ops.pio_read32) {
        return false;
    }
    if (!s->silicon_verified && s->ops.spm_read32 && !mtk_misc_probe_silicon(s)) {
        return false;
    }
    const uint32_t din0 = s->ops.pio_read32(s->ops.ctx, MTK_PIO_DIN0);
    if (din0 == 0xFFFFFFFFu || (!s->silicon_verified && din0 == 0u)) {
        return false;
    }
    const bool raw_pressed = (din0 & MTK_GPIO_SIDE_SWITCH_BIT) == 0u;
    if (!s->switch_valid) {
        s->switch_valid = true;
        s->switch_state = raw_pressed;
        s->switch_raw_prev = raw_pressed;
        s->switch_debounce_cnt = 0u;
        if (out_pressed) {
            *out_pressed = raw_pressed;
        }
        return false;
    }
    if (raw_pressed == s->switch_state) {
        s->switch_debounce_cnt = 0u;
        s->switch_raw_prev = raw_pressed;
        if (out_pressed) {
            *out_pressed = s->switch_state;
        }
        return false;
    }
    if (raw_pressed == s->switch_raw_prev) {
        s->switch_debounce_cnt += 1u;
    } else {
        s->switch_raw_prev = raw_pressed;
        s->switch_debounce_cnt = 1u;
    }
    if (s->switch_debounce_cnt >= 2u) {
        s->switch_state = raw_pressed;
        s->switch_debounce_cnt = 0u;
        s->switch_edges += 1u;
        if (out_pressed) {
            *out_pressed = s->switch_state;
        }
        return true;
    }
    if (out_pressed) {
        *out_pressed = s->switch_state;
    }
    return false;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_MISC_HW_H */
