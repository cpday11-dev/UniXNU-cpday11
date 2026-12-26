// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host C++20 ASan/UBSan test suite for MtkDispHw.h (MT6789 display engine).

#include "../MtkDispHw.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

struct MockDispRegs {
    uint32_t reg[MTK_DISP_BLK_COUNT][MTK_DISP_MMIO_SIZE / 4]{};
    bool dead_all_ff[MTK_DISP_BLK_COUNT]{};
    bool mutex_stall = false;
    bool dsi_busy_stall = false;
    bool dsi_cmd_stall = false;
    uint32_t dsi_busy_polls_left = 0;
    uint32_t dsi_cmd_polls_left = 0;
    uint32_t rdma_vsync_polls_left = 0;
    uint32_t dsi_vsync_polls_left = 0;
    uint32_t total_delay_us = 0;
    uint32_t total_sleep_ms = 0;
    uint32_t mutex_acquires = 0;
    uint32_t mutex_releases = 0;
    std::vector<uint8_t> dcs_cmds;
};

static uint32_t mockRead(void *ctx, MtkDispBlock blk, uint32_t off) {
    auto *m = static_cast<MockDispRegs *>(ctx);
    assert(blk < MTK_DISP_BLK_COUNT && (off & 3u) == 0u && off < MTK_DISP_MMIO_SIZE);
    if (m->dead_all_ff[blk]) {
        return 0xFFFFFFFFu;
    }
    if (blk == MTK_DISP_BLK_MUTEX0 && off == MTK_MUTEX_GET(0u)) {
        if (!m->mutex_stall && (m->reg[blk][off >> 2] & 1u) != 0u) {
            return m->reg[blk][off >> 2] | MTK_MUTEX_INT_MUTEX;
        }
        return m->reg[blk][off >> 2] & ~MTK_MUTEX_INT_MUTEX;
    }
    if (blk == MTK_DISP_BLK_RDMA0 && off == MTK_RDMA_INT_STATUS) {
        if (m->rdma_vsync_polls_left > 0u) {
            m->rdma_vsync_polls_left--;
            if (m->rdma_vsync_polls_left == 0u) {
                m->reg[blk][off >> 2] |= MTK_RDMA_FRAME_END_INT;
            }
        }
    }
    if (blk == MTK_DISP_BLK_DSI0 && off == MTK_DSI_INTSTA) {
        uint32_t v = m->reg[blk][off >> 2];
        if (m->dsi_busy_stall) {
            v |= MTK_DSI_BUSY;
        } else if (m->dsi_busy_polls_left > 0u) {
            m->dsi_busy_polls_left--;
            if (m->dsi_busy_polls_left > 0u) {
                v |= MTK_DSI_BUSY;
            } else {
                v &= ~MTK_DSI_BUSY;
                m->reg[blk][off >> 2] = v;
            }
        }
        if (!m->dsi_cmd_stall && m->dsi_cmd_polls_left > 0u) {
            m->dsi_cmd_polls_left--;
            if (m->dsi_cmd_polls_left == 0u) {
                v |= MTK_DSI_CMD_DONE_INT;
                m->reg[blk][off >> 2] = v;
            }
        }
        if (m->dsi_vsync_polls_left > 0u) {
            m->dsi_vsync_polls_left--;
            if (m->dsi_vsync_polls_left == 0u) {
                v |= MTK_DSI_VM_DONE_INT;
                m->reg[blk][off >> 2] = v;
            }
        }
        return v;
    }
    return m->reg[blk][off >> 2];
}

static void mockWrite(void *ctx, MtkDispBlock blk, uint32_t off, uint32_t val) {
    auto *m = static_cast<MockDispRegs *>(ctx);
    assert(blk < MTK_DISP_BLK_COUNT && (off & 3u) == 0u && off < MTK_DISP_MMIO_SIZE);
    m->reg[blk][off >> 2] = val;

    if (blk == MTK_DISP_BLK_MUTEX0 && off == MTK_MUTEX_GET(0u)) {
        if ((val & 1u) != 0u) {
            m->mutex_acquires++;
        } else {
            m->mutex_releases++;
        }
    }
    if (blk == MTK_DISP_BLK_DSI0 && off == MTK_DSI_START && val == 1u) {
        const uint32_t mode = m->reg[MTK_DISP_BLK_DSI0][MTK_DSI_MODE_CTRL >> 2];
        if ((mode & MTK_DSI_MODE_MASK) == MTK_DSI_CMD_MODE) {
            const uint32_t word = m->reg[MTK_DISP_BLK_DSI0][MTK_DSI_CMDQ_BASE >> 2];
            m->dcs_cmds.push_back(static_cast<uint8_t>((word >> 16) & 0xFFu));
            m->dsi_cmd_polls_left = 2u;
        }
    }
}

static void mockDelayUs(void *ctx, uint32_t us) {
    static_cast<MockDispRegs *>(ctx)->total_delay_us += us;
}

static void mockSleepMs(void *ctx, uint32_t ms) {
    static_cast<MockDispRegs *>(ctx)->total_sleep_ms += ms;
}

static MtkDispHwState makeLiveState(MockDispRegs &m, bool useOvl2l = false, bool bypassShadow = false) {
    m = MockDispRegs{};
    MtkDispHwState s{};
    s.ops.read32 = mockRead;
    s.ops.write32 = mockWrite;
    s.ops.delay_us = mockDelayUs;
    s.ops.sleep_ms = mockSleepMs;
    s.ops.ctx = &m;

    // Live LK-configured MT6789 MMSYS CG_CON0: APB/MUTEX/RDMA/DSI + active OVL un-gated (0).
    uint32_t cg0 = 0xFFF7FFE0u;  // unused gates = 1
    if (useOvl2l) {
        cg0 |= MTK_MM0_CG_DISP_OVL0;       // OVL0 gated
        cg0 &= ~MTK_MM0_CG_DISP_OVL0_2L;   // OVL0_2L active
    } else {
        cg0 &= ~MTK_MM0_CG_DISP_OVL0;      // OVL0 active
        cg0 |= MTK_MM0_CG_DISP_OVL0_2L;    // OVL0_2L gated (simulates unmapped 0x14006000!)
    }
    m.reg[MTK_DISP_BLK_MMSYS][MTK_MMSYS_CG_CON0 >> 2] = cg0;
    m.reg[MTK_DISP_BLK_MMSYS][MTK_MMSYS_CG_CON1 >> 2] = 0xFFFFFBFEu;
    m.reg[MTK_DISP_BLK_MMSYS][MTK_MMSYS_OVL_CON >> 2] =
        useOvl2l ? MTK_MMSYS_OVL0_2L_GO_BLEND : MTK_MMSYS_OVL0_GO_BLEND;
    m.reg[MTK_DISP_BLK_MMSYS][(useOvl2l ? MTK_MMSYS_OVL0_2L_MOUT_EN : MTK_MMSYS_OVL0_MOUT_EN) >> 2] = 1u;

    const MtkDispBlock ovl = useOvl2l ? MTK_DISP_BLK_OVL0_2L : MTK_DISP_BLK_OVL0;
    m.reg[ovl][MTK_OVL_EN >> 2] = MTK_OVL_EN_BIT | (bypassShadow ? MTK_OVL_BYPASS_SHADOW : 0u);
    m.reg[ovl][MTK_OVL_ROI_SIZE >> 2] = (1158u << 16) | 720u;
    m.reg[ovl][MTK_OVL_SRC_CON >> 2] = 1u;  // layer 0 active
    m.reg[ovl][MTK_OVL_L_CON(0u) >> 2] = MTK_OVL_CLRFMT_ARGB8888 | MTK_OVL_CON_AEN | 0xFFu;
    m.reg[ovl][MTK_OVL_L_PITCH(0u) >> 2] = 720u * 4u;  // CONST_BLEND=0 (LK per-pixel alpha quirk)
    m.reg[ovl][MTK_OVL_L_ADDR(0u) >> 2] = 0x7F000000u;

    m.reg[MTK_DISP_BLK_DSI0][MTK_DSI_CON_CTRL >> 2] = MTK_DSI_EN;
    m.reg[MTK_DISP_BLK_DSI0][MTK_DSI_MODE_CTRL >> 2] = MTK_DSI_BURST_MODE;

    s.block_present[MTK_DISP_BLK_MMSYS] = true;
    assert(mtk_disp_probe_mmsys(&s) == MTK_DISP_OK);
    for (unsigned i = 1u; i < MTK_DISP_BLK_COUNT; ++i) {
        const MtkDispBlock b = static_cast<MtkDispBlock>(i);
        s.block_present[b] = mtk_disp_cg0_block_enabled(s.cg_con0, b);
    }
    return s;
}

static void testDeadBusGuards() {
    MockDispRegs m{};
    MtkDispHwState s{};
    s.ops = { mockRead, mockWrite, mockDelayUs, mockSleepMs, &m };
    s.block_present[MTK_DISP_BLK_MMSYS] = true;

    // QEMU all-0xFF dead bus
    m.dead_all_ff[MTK_DISP_BLK_MMSYS] = true;
    assert(mtk_disp_probe_mmsys(&s) == MTK_DISP_ERR_DEAD_BUS);

    // QEMU all-0x00 dead bus
    m.dead_all_ff[MTK_DISP_BLK_MMSYS] = false;
    assert(mtk_disp_probe_mmsys(&s) == MTK_DISP_ERR_DEAD_BUS);

    // Clock-gated APB/OVL refused
    m.reg[MTK_DISP_BLK_MMSYS][MTK_MMSYS_CG_CON0 >> 2] =
        MTK_MM0_CG_DISP_OVL0 | MTK_MM0_CG_DISP_OVL0_2L;
    assert(mtk_disp_probe_mmsys(&s) == MTK_DISP_ERR_DEAD_BUS);
}

static void testOvlDiscoveryAndAlphaBypass() {
    MockDispRegs m{};
    MtkDispHwState s = makeLiveState(m, /*useOvl2l=*/false, /*bypassShadow=*/false);
    // OVL0_2L was clock-gated, so must NOT be marked present.
    assert(!s.block_present[MTK_DISP_BLK_OVL0_2L]);
    assert(s.block_present[MTK_DISP_BLK_OVL0]);

    assert(mtk_disp_discover_active_ovl(&s, 0x7F000000ULL) == MTK_DISP_OK);
    assert(s.active_ovl == MTK_DISP_BLK_OVL0 && s.active_layer == 0u);
    assert(s.roi_width == 720u && s.roi_height == 1158u);
    assert(!s.alpha_bypass_enabled);

    // Enable hardware constant-alpha bypass under MUTEX0 lock.
    assert(mtk_disp_ovl_set_alpha_bypass(&s, true) == MTK_DISP_OK);
    assert(s.alpha_bypass_enabled);
    assert(m.mutex_acquires == 1u && m.mutex_releases == 1u);
    const uint32_t con = m.reg[MTK_DISP_BLK_OVL0][MTK_OVL_L_CON(0u) >> 2];
    const uint32_t pitch = m.reg[MTK_DISP_BLK_OVL0][MTK_OVL_L_PITCH(0u) >> 2];
    assert((con & MTK_OVL_CON_AEN) == 0u);
    assert((con & MTK_OVL_CON_ALPHA_MASK) == 0xFFu);
    assert((con & MTK_OVL_CON_CLRFMT_MASK) == MTK_OVL_CLRFMT_ARGB8888);
    assert((pitch & MTK_OVL_CONST_BLEND) != 0u);
    assert((pitch & MTK_OVL_PITCH_LSB_MASK) == 720u * 4u);
    assert(m.reg[MTK_DISP_BLK_OVL0][MTK_OVL_ROI_BGCLR >> 2] == MTK_OVL_ROI_BGCLR_OPAQUE_BLACK);

    // Restore original per-pixel alpha state.
    assert(mtk_disp_ovl_set_alpha_bypass(&s, false) == MTK_DISP_OK);
    assert(!s.alpha_bypass_enabled);
    assert((m.reg[MTK_DISP_BLK_OVL0][MTK_OVL_L_CON(0u) >> 2] & MTK_OVL_CON_AEN) != 0u);
    assert((m.reg[MTK_DISP_BLK_OVL0][MTK_OVL_L_PITCH(0u) >> 2] & MTK_OVL_CONST_BLEND) == 0u);

    // Verify OVL0_2L + shadow-bypass discovery path as well.
    MtkDispHwState s2 = makeLiveState(m, /*useOvl2l=*/true, /*bypassShadow=*/true);
    assert(mtk_disp_discover_active_ovl(&s2, 0x7F000000ULL) == MTK_DISP_OK);
    assert(s2.active_ovl == MTK_DISP_BLK_OVL0_2L && s2.ovl_bypass_shadow);
    assert(mtk_disp_ovl_set_alpha_bypass(&s2, true) == MTK_DISP_OK);
    assert(m.mutex_acquires == 0u);  // bypass-shadow skips MUTEX lock
}

static void testAtomicScanoutFlip() {
    MockDispRegs m{};
    MtkDispHwState s = makeLiveState(m);
    assert(mtk_disp_discover_active_ovl(&s, 0x7F000000ULL) == MTK_DISP_OK);
    assert(mtk_disp_ovl_set_alpha_bypass(&s, true) == MTK_DISP_OK);

    // Reject invalid / >4 GiB / unaligned addresses and bad strides/formats.
    assert(mtk_disp_flip_scanout(&s, 0ULL, 0u, MTK_DISP_FMT_KEEP) == MTK_DISP_ERR_INVALID);
    assert(mtk_disp_flip_scanout(&s, 0x7F000004ULL, 0u, MTK_DISP_FMT_KEEP) == MTK_DISP_ERR_INVALID);
    assert(mtk_disp_flip_scanout(&s, 0x100000000ULL, 0u, MTK_DISP_FMT_KEEP) == MTK_DISP_ERR_ADDR_64);
    assert(mtk_disp_flip_scanout(&s, 0x7F400000ULL, 1024u, MTK_DISP_FMT_KEEP) == MTK_DISP_ERR_INVALID);
    assert(mtk_disp_flip_scanout(&s, 0x7F400000ULL, 0u, 0xDEADBEEFu) == MTK_DISP_ERR_INVALID);

    // Valid atomic double-buffer flip preserving CONST_BLEND.
    assert(mtk_disp_flip_scanout(&s, 0x7F400000ULL, 2944u, MTK_DISP_FMT_RGBA8) == MTK_DISP_OK);
    assert(m.reg[MTK_DISP_BLK_OVL0][MTK_OVL_L_ADDR(0u) >> 2] == 0x7F400000u);
    assert((m.reg[MTK_DISP_BLK_OVL0][MTK_OVL_L_PITCH(0u) >> 2] & MTK_OVL_PITCH_LSB_MASK) == 2944u);
    assert((m.reg[MTK_DISP_BLK_OVL0][MTK_OVL_L_PITCH(0u) >> 2] & MTK_OVL_CONST_BLEND) != 0u);
    assert((m.reg[MTK_DISP_BLK_OVL0][MTK_OVL_L_CON(0u) >> 2] & MTK_OVL_CON_FMT_CLEAR_MASK) ==
           MTK_OVL_CLRFMT_ABGR8888);
    assert(s.current_addr == 0x7F400000u && s.flip_count == 1ULL);

    // MUTEX stall must timeout cleanly and release lock bit.
    m.mutex_stall = true;
    assert(mtk_disp_flip_scanout(&s, 0x7F800000ULL, 0u, MTK_DISP_FMT_KEEP) == MTK_DISP_ERR_TIMEOUT);
    assert(s.mutex_timeouts == 1u);
    assert((m.reg[MTK_DISP_BLK_MUTEX0][MTK_MUTEX_GET(0u) >> 2] & 1u) == 0u);
}

static void testVsyncHooks() {
    MockDispRegs m{};
    MtkDispHwState s = makeLiveState(m);

    mtk_disp_rdma_enable_vsync_irq(&s, true);
    assert((m.reg[MTK_DISP_BLK_RDMA0][MTK_RDMA_INT_ENABLE >> 2] & MTK_RDMA_FRAME_END_INT) != 0u);

    m.rdma_vsync_polls_left = 3u;
    assert(mtk_disp_wait_vsync(&s, 5000u) == MTK_DISP_OK);
    assert(s.vsync_count == 1ULL);
    assert(m.reg[MTK_DISP_BLK_RDMA0][MTK_RDMA_INT_STATUS >> 2] == 0u);

    m.dsi_vsync_polls_left = 2u;
    assert(mtk_disp_wait_vsync(&s, 5000u) == MTK_DISP_OK);
    assert(s.vsync_count == 2ULL);
    assert((m.reg[MTK_DISP_BLK_DSI0][MTK_DSI_RACK >> 2] & MTK_DSI_RACK_BIT) != 0u);

    // Timeout when neither RDMA nor DSI fires.
    assert(mtk_disp_wait_vsync(&s, 500u) == MTK_DISP_ERR_TIMEOUT);
    assert(s.vsync_count == 2ULL);
}

static void testDsiPanelSleepWake() {
    MockDispRegs m{};
    MtkDispHwState s = makeLiveState(m);
    m.dsi_busy_polls_left = 2u;

    assert(mtk_disp_panel_sleep(&s) == MTK_DISP_OK);
    assert(s.panel_sleeping);
    assert(m.dcs_cmds.size() == 2u && m.dcs_cmds[0] == 0x28u && m.dcs_cmds[1] == 0x10u);
    assert(m.total_sleep_ms == (MTK_IL79505A_DISPLAY_OFF_MS + MTK_IL79505A_SLEEP_IN_MS));
    assert((m.reg[MTK_DISP_BLK_DSI0][MTK_DSI_MODE_CTRL >> 2] & MTK_DSI_MODE_MASK) == MTK_DSI_CMD_MODE);

    // Repeat sleep is an idempotent no-op.
    assert(mtk_disp_panel_sleep(&s) == MTK_DISP_OK);
    assert(m.dcs_cmds.size() == 2u);

    // Wake restores BURST_MODE and restarts DSI_START=1 after 0x11 + 0x29.
    assert(mtk_disp_panel_wake(&s) == MTK_DISP_OK);
    assert(!s.panel_sleeping);
    assert(m.dcs_cmds.size() == 4u && m.dcs_cmds[2] == 0x11u && m.dcs_cmds[3] == 0x29u);
    assert(m.reg[MTK_DISP_BLK_DSI0][MTK_DSI_MODE_CTRL >> 2] == MTK_DSI_BURST_MODE);
    assert(m.reg[MTK_DISP_BLK_DSI0][MTK_DSI_START >> 2] == 1u);

    // Busy-stall on sleep cleanly restores video mode without wedging panel.
    m.dsi_busy_stall = true;
    assert(mtk_disp_panel_sleep(&s) == MTK_DISP_ERR_TIMEOUT);
    assert(!s.panel_sleeping);
    assert(m.reg[MTK_DISP_BLK_DSI0][MTK_DSI_MODE_CTRL >> 2] == MTK_DSI_BURST_MODE);
    assert(m.reg[MTK_DISP_BLK_DSI0][MTK_DSI_START >> 2] == 1u);
}

}  // namespace

int main() {
    testDeadBusGuards();
    testOvlDiscoveryAndAlphaBypass();
    testAtomicScanoutFlip();
    testVsyncHooks();
    testDsiPanelSleepWake();
    std::printf("NativeMtkDisplay host tests: ALL 5 SUITES PASS\n");
    return 0;
}
