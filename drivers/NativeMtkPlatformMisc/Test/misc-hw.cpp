// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host C++20 ASan/UBSan test suite for MtkMiscHw.h (TRNG, AW3641E torch, GPIO12 switch).

#include "../MtkMiscHw.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

struct MockMisc {
    uint32_t spm_pwr_sta = 0x0000001Bu;
    uint32_t spm_pwr_2nd = 0x0000001Bu;
    uint32_t mmio_writes = 0u;
    uint32_t smc_calls = 0u;

    uint32_t trng_ctrl = 0u;
    bool trng_dead = false;
    bool trng_tfa_blocked = false;
    uint32_t rng_counter = 0x12345678u;

    uint32_t pio_dir4 = 0u;
    uint32_t pio_dout4 = 0u;
    uint32_t pio_din0 = MTK_GPIO_SIDE_SWITCH_BIT;  // released (high)
    uint32_t pio_mode19 = 0xFFFFFFFFu;
    bool pio_dead = false;

    bool support_smccc_v1 = false;
    uint64_t support_sip_fid = 0ULL;
    bool smc_return_stuck_zero = false;

    uint32_t irq_locks = 0u;
    uint32_t irq_unlocks = 0u;
    uint32_t total_delay_us = 0u;
    std::vector<uint32_t> enm_transitions;
};

static uint32_t nextWord(MockMisc *m) {
    m->rng_counter = m->rng_counter * 1664525u + 1013904223u;
    return m->rng_counter;
}

static uint32_t mockSpmRd(void *ctx, uint32_t off) {
    auto *m = static_cast<MockMisc *>(ctx);
    if (off == MTK_SPM_PWR_STATUS) return m->spm_pwr_sta;
    if (off == MTK_SPM_PWR_STATUS_2ND) return m->spm_pwr_2nd;
    return 0u;
}

static uint32_t mockTrngRd(void *ctx, uint32_t off) {
    auto *m = static_cast<MockMisc *>(ctx);
    if (m->trng_dead) return 0xFFFFFFFFu;
    if (off == MTK_TRNG_CTRL) {
        if (m->trng_tfa_blocked) return 0u;
        return m->trng_ctrl | ((m->trng_ctrl & MTK_TRNG_CTRL_EN) ? MTK_TRNG_CTRL_READY : 0u);
    }
    if (off == MTK_TRNG_DATA) {
        return nextWord(m);
    }
    return 0u;
}

static void mockTrngWr(void *ctx, uint32_t off, uint32_t val) {
    auto *m = static_cast<MockMisc *>(ctx);
    m->mmio_writes++;
    if (off == MTK_TRNG_CTRL && !m->trng_tfa_blocked) {
        m->trng_ctrl = val;
    }
}

static uint32_t mockPioRd(void *ctx, uint32_t off) {
    auto *m = static_cast<MockMisc *>(ctx);
    if (m->pio_dead) return 0xFFFFFFFFu;
    if (off == MTK_PIO_DIR4) return m->pio_dir4;
    if (off == MTK_PIO_DOUT4) return m->pio_dout4;
    if (off == MTK_PIO_DIN0) return m->pio_din0;
    if (off == MTK_PIO_MODE19) return m->pio_mode19;
    return 0u;
}

static void mockPioWr(void *ctx, uint32_t off, uint32_t val) {
    auto *m = static_cast<MockMisc *>(ctx);
    m->mmio_writes++;
    if (off == MTK_PIO_DIR4_SET) m->pio_dir4 |= val;
    else if (off == MTK_PIO_MODE19_CLR) m->pio_mode19 &= ~val;
    else if (off == MTK_PIO_DOUT4_SET) {
        m->pio_dout4 |= val;
        if (val & MTK_GPIO_TORCH_ENM_BIT) m->enm_transitions.push_back(1u);
    } else if (off == MTK_PIO_DOUT4_CLR) {
        m->pio_dout4 &= ~val;
        if (val & MTK_GPIO_TORCH_ENM_BIT) m->enm_transitions.push_back(0u);
    }
}

static MtkSmcRes mockSmc(void *ctx, uint64_t fid, uint64_t a1, uint64_t, uint64_t) {
    auto *m = static_cast<MockMisc *>(ctx);
    m->smc_calls++;
    MtkSmcRes r = { MTK_SMCCC_NOT_SUPPORTED, 0ULL, 0ULL, 0ULL };
    if (m->support_smccc_v1) {
        if (fid == MTK_SMCCC_TRNG_VERSION) {
            r.a0 = 0x10000ULL;
            return r;
        }
        if (fid == MTK_SMCCC_TRNG_RND64 && a1 <= 192ULL) {
            r.a0 = 0ULL;
            if (!m->smc_return_stuck_zero) {
                r.a1 = (static_cast<uint64_t>(nextWord(m)) << 32) | nextWord(m);
                r.a2 = (static_cast<uint64_t>(nextWord(m)) << 32) | nextWord(m);
                r.a3 = (static_cast<uint64_t>(nextWord(m)) << 32) | nextWord(m);
            }
            return r;
        }
    }
    if (m->support_sip_fid != 0ULL && fid == m->support_sip_fid) {
        r.a0 = 0ULL;
        r.a1 = m->smc_return_stuck_zero ? 0ULL : static_cast<uint64_t>(nextWord(m));
        return r;
    }
    return r;
}

static void mockDelay(void *ctx, uint32_t us) {
    static_cast<MockMisc *>(ctx)->total_delay_us += us;
}
static void mockIrqLock(void *ctx, uint64_t *s) {
    static_cast<MockMisc *>(ctx)->irq_locks++;
    *s = 1ULL;
}
static void mockIrqUnlock(void *ctx, uint64_t s) {
    assert(s == 1ULL);
    static_cast<MockMisc *>(ctx)->irq_unlocks++;
}

static MtkMiscHwState makeState(MockMisc &m) {
    MtkMiscHwState s{};
    s.ops = { mockSpmRd, mockTrngRd, mockTrngWr, mockPioRd, mockPioWr, mockSmc, mockDelay, mockIrqLock, mockIrqUnlock, &m };
    s.silicon_verified = mtk_misc_spm_alive(m.spm_pwr_sta, m.spm_pwr_2nd);
    s.trng_mmio_present = true;
    s.pio_present = true;
    s.smc_allowed = true;
    return s;
}

static void testQemuDeadBusGuards() {
    for (uint32_t fill : { 0x00000000u, 0xFFFFFFFFu }) {
        MockMisc m{};
        m.spm_pwr_sta = fill;
        m.spm_pwr_2nd = fill;
        m.pio_dir4 = fill;
        m.pio_din0 = fill;
        m.pio_mode19 = fill;
        m.trng_ctrl = fill;
        m.trng_dead = (fill == 0xFFFFFFFFu);
        m.pio_dead = (fill == 0xFFFFFFFFu);

        MtkMiscHwState s = makeState(m);
        assert(!mtk_misc_probe_silicon(&s));
        assert(!s.silicon_verified);
        assert(mtk_trng_probe(&s) == MTK_TRNG_BACKEND_NONE);
        assert(!mtk_torch_configure_gpios(&s));
        assert(!s.torch_configured);
        bool pressed = false;
        assert(!mtk_side_switch_poll(&s, &pressed));
        assert(!s.switch_valid);
        assert(m.mmio_writes == 0u);
        assert(m.smc_calls == 0u);
    }
}

static void testTrngBackendsAndSanity() {
    // 1. Sanity filter rejects all-zero, all-FF, and repeated identical 32-bit words.
    uint8_t zeros[16] = {};
    uint8_t ffs[16];
    for (auto &b : ffs) b = 0xFFu;
    uint8_t rep[16] = { 1,2,3,4, 1,2,3,4, 1,2,3,4, 1,2,3,4 };
    uint8_t good[16] = { 1,2,3,4, 5,6,7,8, 9,10,11,12, 13,14,15,16 };
    assert(!mtk_trng_buffer_sane(zeros, sizeof(zeros)));
    assert(!mtk_trng_buffer_sane(ffs, sizeof(ffs)));
    assert(!mtk_trng_buffer_sane(rep, sizeof(rep)));
    assert(mtk_trng_buffer_sane(good, sizeof(good)));

    // 2. QEMU dead-bus (no SMC + 0xFFFFFFFF MMIO) -> NONE.
    MockMisc m{};
    m.trng_dead = true;
    MtkMiscHwState s = makeState(m);
    assert(mtk_trng_probe(&s) == MTK_TRNG_BACKEND_NONE);

    // 3. ARM SMCCC TRNG v1.0 preferred when present.
    m = MockMisc{};
    m.support_smccc_v1 = true;
    s = makeState(m);
    assert(mtk_trng_probe(&s) == MTK_TRNG_BACKEND_SMCCC_TRNG);
    uint8_t out[64] = {};
    assert(mtk_trng_read_bytes(&s, out, sizeof(out)) == 64u);
    assert(s.trng_bytes_read == 64ULL);

    // Stuck-zero SMC output is rejected cleanly.
    m.smc_return_stuck_zero = true;
    assert(mtk_trng_read_bytes(&s, out, sizeof(out)) == 0u);
    assert(s.trng_rejects == 1u);

    // 4. MediaTek TF-A SiP 0xC2000550 fallback when SMCCC v1 absent.
    m = MockMisc{};
    m.support_sip_fid = MTK_SIP_KERNEL_GET_RND_64;
    m.trng_tfa_blocked = true;
    s = makeState(m);
    assert(mtk_trng_probe(&s) == MTK_TRNG_BACKEND_MTK_SIP_550);
    assert(mtk_trng_read_bytes(&s, out, 32u) == 32u);

    // 5. Legacy MTK TF-A SiP 0xC200026A fallback.
    m = MockMisc{};
    m.support_sip_fid = MTK_SIP_KERNEL_GET_RND_LEG64;
    m.trng_tfa_blocked = true;
    s = makeState(m);
    assert(mtk_trng_probe(&s) == MTK_TRNG_BACKEND_MTK_SIP_26A);
    assert(mtk_trng_read_bytes(&s, out, 32u) == 32u);

    // 6. Direct MMIO trng@1020F000 fallback when SMC unavailable.
    m = MockMisc{};
    s = makeState(m);
    assert(mtk_trng_probe(&s) == MTK_TRNG_BACKEND_MMIO);
    assert(mtk_trng_read_bytes(&s, out, 32u) == 32u);
    assert((m.trng_ctrl & MTK_TRNG_CTRL_EN) == 0u);  // disabled after read
}

static void testAw3641eTorch() {
    MockMisc m{};
    MtkMiscHwState s = makeState(m);
    assert(mtk_torch_configure_gpios(&s));
    assert((m.pio_mode19 & (MTK_PIO_MODE19_GPIO157_MASK | MTK_PIO_MODE19_GPIO158_MASK)) == 0u);
    assert((m.pio_dir4 & (MTK_GPIO_TORCH_ENM_BIT | MTK_GPIO_TORCH_ENF_BIT)) ==
           (MTK_GPIO_TORCH_ENM_BIT | MTK_GPIO_TORCH_ENF_BIT));

    // Torch mode: ENF=0, initial high + 7 low/high pulse pairs on ENM = 1 + 14 = 15 transitions.
    m.enm_transitions.clear();
    assert(mtk_torch_set_mode(&s, MTK_TORCH_ON));
    assert(m.irq_locks == 1u && m.irq_unlocks == 1u);
    assert((m.pio_dout4 & MTK_GPIO_TORCH_ENF_BIT) == 0u);
    assert((m.pio_dout4 & MTK_GPIO_TORCH_ENM_BIT) != 0u);
    assert(m.enm_transitions.size() == 1u + 2u * MTK_AW3641E_TORCH_PULSES);

    // Flash mode: ENF=1, initial high + 2 low/high pulse pairs on ENM = 5 transitions.
    m.enm_transitions.clear();
    assert(mtk_torch_set_mode(&s, MTK_TORCH_FLASH));
    assert((m.pio_dout4 & MTK_GPIO_TORCH_ENF_BIT) != 0u);
    assert(m.enm_transitions.size() == 1u + 2u * MTK_AW3641E_FLASH_PULSES);

    // Off: both low + 5000 us settle.
    const uint32_t beforeUs = m.total_delay_us;
    assert(mtk_torch_set_mode(&s, MTK_TORCH_OFF));
    assert((m.pio_dout4 & (MTK_GPIO_TORCH_ENM_BIT | MTK_GPIO_TORCH_ENF_BIT)) == 0u);
    assert(m.total_delay_us - beforeUs == MTK_AW3641E_OFF_SETTLE_US);
}

static void testSideSwitchDebounce() {
    MockMisc m{};
    MtkMiscHwState s = makeState(m);
    bool pressed = true;

    // Initial sample captures released state without firing an edge.
    assert(!mtk_side_switch_poll(&s, &pressed));
    assert(s.switch_valid && !pressed);

    // Single-sample bounce glitch is ignored.
    m.pio_din0 = 0u;  // active-low pressed
    assert(!mtk_side_switch_poll(&s, &pressed));
    assert(!pressed);
    m.pio_din0 = MTK_GPIO_SIDE_SWITCH_BIT;  // released again
    assert(!mtk_side_switch_poll(&s, &pressed));
    assert(s.switch_edges == 0u);

    // Two consecutive pressed samples commit edge -> pressed=true.
    m.pio_din0 = 0u;
    assert(!mtk_side_switch_poll(&s, &pressed));
    assert(mtk_side_switch_poll(&s, &pressed));
    assert(pressed && s.switch_edges == 1u);

    // Two consecutive released samples commit edge -> pressed=false.
    m.pio_din0 = MTK_GPIO_SIDE_SWITCH_BIT;
    assert(!mtk_side_switch_poll(&s, &pressed));
    assert(mtk_side_switch_poll(&s, &pressed));
    assert(!pressed && s.switch_edges == 2u);
}

}  // namespace

int main() {
    testQemuDeadBusGuards();
    testTrngBackendsAndSanity();
    testAw3641eTorch();
    testSideSwitchDebounce();
    std::printf("NativeMtkPlatformMisc host tests: ALL 4 SUITES PASS\n");
    return 0;
}
