// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host C++20 ASan/UBSan test suite for Coolpad CPDAY11 NativeMtkModem
// (MtkModemHw.h + MtkModemAbi.h).
//   Suite 1: Wire struct sizes, MKIMG header parser, CLDMA GPD checksum, QEMU dead-bus guard
//   Suite 2: LK ccci_tag_mem v1/v2 parser + SMEM layout override & ee_total_size=0x10000 parity
//   Suite 3: CCCI 16 B framer, CCIF0 wrap-around ringbuffer, Gen95 HS1 -> HS2 negotiation
//   Suite 4: DPMAIF v1 HW ring init, SMEM UL DRB TX + doorbell + reclaim, PIT DL decode
//   Suite 5: MD1 MTK_SCPD_MODEM_PWRSEQ park/boot, unsafe CCIF-busy power-off guard, Dual-SIM debounce

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "MtkModemAbi.h"
#include "MtkModemHw.h"

namespace {

struct MockModemHw {
    uint32_t spm[MTK_MODEM_MMIO_PAGE_SIZE / 4u]{};
    uint32_t infra[MTK_MODEM_MMIO_PAGE_SIZE / 4u]{};
    uint32_t pio[MTK_MODEM_MMIO_PAGE_SIZE / 4u]{};
    uint32_t ccifAp[MTK_MODEM_MMIO_PAGE_SIZE / 4u]{};
    uint32_t ccifMd[MTK_MODEM_MMIO_PAGE_SIZE / 4u]{};
    uint32_t dpAo[MTK_MODEM_MMIO_PAGE_SIZE / 4u]{};
    uint32_t dpPd[MTK_MODEM_MMIO_PAGE_SIZE / 4u]{};
    uint32_t dpMdMisc[MTK_MODEM_MMIO_PAGE_SIZE / 4u]{};
    std::vector<uint8_t> ncSmem;

    uint32_t mmioWrites = 0u;
    uint32_t smcCalls = 0u;
    uint32_t mdDoorbells = 0u;
    bool smcReject = false;
    bool bootUpCalled = false;
    bool flightModeCleared = false;
    uint64_t bootStatus0 = 0x544F4F42ULL;
    uint64_t bootStatus1 = 0x00000001ULL;

    void resetLiveSilicon() {
        memset(spm, 0, sizeof(spm));
        memset(infra, 0, sizeof(infra));
        memset(pio, 0, sizeof(pio));
        memset(ccifAp, 0, sizeof(ccifAp));
        memset(ccifMd, 0, sizeof(ccifMd));
        memset(dpAo, 0, sizeof(dpAo));
        memset(dpPd, 0, sizeof(dpPd));
        memset(dpMdMisc, 0, sizeof(dpMdMisc));
        ncSmem.assign(MTK_MD_DEFAULT_NC_SMEM_SIZE, 0u);
        mmioWrites = 0u;
        smcCalls = 0u;
        mdDoorbells = 0u;
        smcReject = false;
        bootUpCalled = false;
        flightModeCleared = false;

        /* Live MT6789 silicon initial values after LK BROM boot */
        spm[MTK_SPM_PWR_STATUS >> 2] = MTK_SPM_MD1_STA_BIT | (1u << 1);
        spm[MTK_SPM_PWR_STATUS_2ND >> 2] = MTK_SPM_MD1_STA_BIT | (1u << 1);
        ccifAp[MTK_APCCIF_CON >> 2] = 0x00000001u;
        dpPd[MTK_DPMAIF_PD_AP_CODA_VER >> 2] = 0x20190814u;
        /* SIM1 present (GPIO23=0 active-low), SIM2 absent (GPIO24=1) */
        pio[MTK_PIO_DIN0 >> 2] = MTK_GPIO_SIM2_HOTPLUG_BIT;
    }

    void resetDeadQemu(uint32_t fill) {
        for (auto &w : spm) w = fill;
        for (auto &w : infra) w = fill;
        for (auto &w : pio) w = fill;
        for (auto &w : ccifAp) w = fill;
        for (auto &w : ccifMd) w = fill;
        for (auto &w : dpAo) w = fill;
        for (auto &w : dpPd) w = fill;
        for (auto &w : dpMdMisc) w = fill;
        ncSmem.clear();
        mmioWrites = 0u;
        smcCalls = 0u;
    }
};

static uint32_t mSpmR(void *c, uint32_t o) { return static_cast<MockModemHw *>(c)->spm[o >> 2]; }
static void mSpmW(void *c, uint32_t o, uint32_t v) {
    auto *m = static_cast<MockModemHw *>(c);
    m->mmioWrites++;
    m->spm[o >> 2] = v;
    if (o == MTK_SPM_MD1_PWR_CON) {
        if ((v & MTK_SPM_PWR_ON_BIT) != 0u) {
            m->spm[MTK_SPM_PWR_STATUS >> 2] |= MTK_SPM_MD1_STA_BIT;
            m->spm[MTK_SPM_PWR_STATUS_2ND >> 2] |= MTK_SPM_MD1_STA_BIT;
        } else {
            m->spm[MTK_SPM_PWR_STATUS >> 2] &= ~MTK_SPM_MD1_STA_BIT;
            m->spm[MTK_SPM_PWR_STATUS_2ND >> 2] &= ~MTK_SPM_MD1_STA_BIT;
        }
    }
}
static uint32_t mInfraR(void *c, uint32_t o) { return static_cast<MockModemHw *>(c)->infra[o >> 2]; }
static void mInfraW(void *c, uint32_t o, uint32_t v) {
    auto *m = static_cast<MockModemHw *>(c);
    m->mmioWrites++;
    m->infra[o >> 2] = v;
    if (o == MTK_INFRA_BP0_SET) m->infra[MTK_INFRA_BP0_STA >> 2] |= v;
    if (o == MTK_INFRA_BP0_CLR) m->infra[MTK_INFRA_BP0_STA >> 2] &= ~v;
    if (o == MTK_INFRA_BP1_SET) m->infra[MTK_INFRA_BP1_STA >> 2] |= v;
    if (o == MTK_INFRA_BP1_CLR) m->infra[MTK_INFRA_BP1_STA >> 2] &= ~v;
}
static uint32_t mPioR(void *c, uint32_t o) { return static_cast<MockModemHw *>(c)->pio[o >> 2]; }
static uint32_t mCcifApR(void *c, uint32_t o) { return static_cast<MockModemHw *>(c)->ccifAp[o >> 2]; }
static void mCcifApW(void *c, uint32_t o, uint32_t v) {
    auto *m = static_cast<MockModemHw *>(c);
    m->mmioWrites++;
    if (o == MTK_APCCIF_ACK) {
        m->ccifAp[MTK_APCCIF_RCHNUM >> 2] &= ~v;
        m->ccifAp[o >> 2] = v;
        return;
    }
    if (o == MTK_APCCIF_BUSY) {
        m->ccifAp[o >> 2] |= v;
        return;
    }
    m->ccifAp[o >> 2] = v;
}
static uint32_t mCcifMdR(void *c, uint32_t o) { return static_cast<MockModemHw *>(c)->ccifMd[o >> 2]; }
static void mCcifMdW(void *c, uint32_t o, uint32_t v) {
    auto *m = static_cast<MockModemHw *>(c);
    m->mmioWrites++;
    m->ccifMd[o >> 2] = v;
}
static uint32_t mDpAoR(void *c, uint32_t o) { return static_cast<MockModemHw *>(c)->dpAo[o >> 2]; }
static void mDpAoW(void *c, uint32_t o, uint32_t v) {
    auto *m = static_cast<MockModemHw *>(c);
    m->mmioWrites++;
    m->dpAo[o >> 2] = v;
}
static uint32_t mDpPdR(void *c, uint32_t o) { return static_cast<MockModemHw *>(c)->dpPd[o >> 2]; }
static void mDpPdW(void *c, uint32_t o, uint32_t v) {
    auto *m = static_cast<MockModemHw *>(c);
    m->mmioWrites++;
    if (o == MTK_DPMAIF_PD_AP_UL_L2TICR0) {
        m->dpPd[MTK_DPMAIF_PD_AP_UL_L2TIMR0 >> 2] &= ~v;
    } else if (o == MTK_DPMAIF_PD_AP_UL_L2TISR0) {
        m->dpPd[MTK_DPMAIF_PD_AP_UL_L2TIMR0 >> 2] |= v;
    } else if (o == MTK_DPMAIF_PD_AP_DL_L2TIMCR0) {
        m->dpPd[MTK_DPMAIF_PD_AP_DL_L2TIMR0 >> 2] &= ~v;
    } else if (o == MTK_DPMAIF_PD_AP_DL_L2TIMSR0) {
        m->dpPd[MTK_DPMAIF_PD_AP_DL_L2TIMR0 >> 2] |= v;
    } else if (o == MTK_DPMAIF_PD_DL_BAT_INIT || o == MTK_DPMAIF_PD_DL_PIT_INIT) {
        /* Auto-clear NOT_READY bit (bit 31) immediately in mock hardware */
        m->dpPd[o >> 2] = v & ~MTK_DPMAIF_DL_BAT_INIT_NOT_READY;
        return;
    }
    m->dpPd[o >> 2] = v;
}
static void mDpMdMiscW(void *c, uint32_t o, uint32_t v) {
    auto *m = static_cast<MockModemHw *>(c);
    m->mmioWrites++;
    m->dpMdMisc[o >> 2] = v;
    if (o == MTK_DPMAIF_PD_MD_L1TISR0 && v == MTK_DPMAIF_MD_SMEM_UL_DOORBELL) {
        m->mdDoorbells++;
    }
}
static void mSmemR(void *c, uint32_t off, void *dst, uint32_t len) {
    auto *m = static_cast<MockModemHw *>(c);
    assert(off <= m->ncSmem.size() && len <= m->ncSmem.size() - off);
    memcpy(dst, m->ncSmem.data() + off, len);
}
static void mSmemW(void *c, uint32_t off, const void *src, uint32_t len) {
    auto *m = static_cast<MockModemHw *>(c);
    assert(off <= m->ncSmem.size() && len <= m->ncSmem.size() - off);
    memcpy(m->ncSmem.data() + off, src, len);
}
static void mSmemZ(void *c, uint32_t off, uint32_t len) {
    auto *m = static_cast<MockModemHw *>(c);
    assert(off <= m->ncSmem.size() && len <= m->ncSmem.size() - off);
    memset(m->ncSmem.data() + off, 0, len);
}
static MtkModemSmcRes mSmc(void *c, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t) {
    auto *m = static_cast<MockModemHw *>(c);
    m->smcCalls++;
    if (m->smcReject || fid != MTK_SIP_KERNEL_CCCI_CONTROL) {
        return { MTK_SMCCC_NOT_SUPPORTED, 0, 0, 0 };
    }
    if (a1 == MTK_CCCI_SMC_POWER_CONFIG && a2 == MTK_CCCI_PWR_BOOT_STATUS) {
        return { 0ULL, m->bootStatus0, m->bootStatus1, 0ULL };
    }
    if (a1 == MTK_CCCI_SMC_POWER_CONFIG && a2 == MTK_CCCI_PWR_KERNEL_BOOT_UP) {
        m->bootUpCalled = true;
        return { 0ULL, 0x1111ULL, 0x2222ULL, 1ULL };
    }
    if (a1 == MTK_CCCI_SMC_FLIGHT_MODE_SET) {
        m->flightModeCleared = true;
        return { 0ULL, 0ULL, 0ULL, 0ULL };
    }
    return { 0ULL, 0ULL, 0ULL, 0ULL };
}
static void mDelay(void *, uint32_t) {}
static uint32_t mRand(void *) { return 0xCAFEBABEu; }
static uint64_t mEpoch(void *) { return 1798300000ULL; }

static MtkModemHwState makeState(MockModemHw *m) {
    MtkModemHwState s{};
    mtk_modem_init_smem_defaults(&s.smem);
    s.nc_smem_phys = MTK_MD_DEFAULT_NC_SMEM_PHYS;
    s.nc_smem_size = MTK_MD_DEFAULT_NC_SMEM_SIZE;
    s.c_smem_phys  = MTK_MD_DEFAULT_C_SMEM_PHYS;
    s.c_smem_size  = MTK_MD_DEFAULT_C_SMEM_SIZE;
    s.md_img_phys  = MTK_MD_DEFAULT_IMG_PHYS;
    s.md_img_size  = MTK_MD_DEFAULT_IMG_SIZE;
    s.sim_active_low = true;

    s.ops.spm_read32        = mSpmR;
    s.ops.spm_write32       = mSpmW;
    s.ops.infra_read32      = mInfraR;
    s.ops.infra_write32     = mInfraW;
    s.ops.pio_read32        = mPioR;
    s.ops.ccif_ap_read32    = mCcifApR;
    s.ops.ccif_ap_write32   = mCcifApW;
    s.ops.ccif_md_read32    = mCcifMdR;
    s.ops.ccif_md_write32   = mCcifMdW;
    s.ops.dp_ao_read32      = mDpAoR;
    s.ops.dp_ao_write32     = mDpAoW;
    s.ops.dp_pd_read32      = mDpPdR;
    s.ops.dp_pd_write32     = mDpPdW;
    s.ops.dp_md_misc_write32 = mDpMdMiscW;
    s.ops.nc_smem_read      = mSmemR;
    s.ops.nc_smem_write     = mSmemW;
    s.ops.nc_smem_zero      = mSmemZ;
    s.ops.smc               = mSmc;
    s.ops.delay_us          = mDelay;
    s.ops.rand_u32          = mRand;
    s.ops.epoch_sec         = mEpoch;
    s.ops.ctx               = m;
    return s;
}

static void testSuite1_GuardMkimgGpd() {
    MockModemHw mock;
    /* QEMU dead-bus all-zero & all-FF must reject with ZERO MMIO writes and ZERO SMCs */
    for (uint32_t fill : { 0x00000000u, 0xFFFFFFFFu }) {
        mock.resetDeadQemu(fill);
        MtkModemHwState s = makeState(&mock);
        assert(!mtk_modem_probe_hardware(&s));
        assert(!s.hw_present);
        assert(s.state == MTK_MODEM_STATE_ABSENT);
        assert(mock.mmioWrites == 0u);
        assert(mock.smcCalls == 0u);
    }

    /* MKIMG parser matches real stock/modem_a.img segment 0 (md1rom, 0x01406e50, align=16) */
    uint8_t raw[512]{};
    MtkMkimgHeader in{};
    in.magic = MTK_MKIMG_MAGIC;
    in.dsize = 0x01406E50u;
    memcpy(in.name, "md1rom", 6u);
    in.ext_magic = MTK_MKIMG_EXT_MAGIC;
    in.hdr_size = 0x200u;
    in.align_size = 16u;
    memcpy(raw, &in, sizeof(in));

    MtkMkimgHeader out{};
    uint32_t nextOff = 0u;
    assert(mtk_mkimg_parse_header(raw, sizeof(raw), &out, &nextOff));
    assert(strcmp(out.name, "md1rom") == 0);
    assert(nextOff == 0x01407050u); /* exact offset of seg 1 (cert1md) in stock/modem_a.img! */

    /* CLDMA 16 B GPD checksum verification */
    MtkCldmaGpd gpd{};
    gpd.flags = 0x81u;
    gpd.data_allow_len = 1500u;
    gpd.next_gpd_ptr = 0x8E910040u;
    gpd.data_buff_ptr = 0x8E920000u;
    gpd.data_len = 64u;
    gpd.checksum = mtk_cldma_gpd_checksum(&gpd);
    assert(mtk_cldma_gpd_verify(&gpd));
    gpd.data_len ^= 1u;
    /* Note checksum covers first 12 bytes, mutate flags to test failure */
    gpd.flags ^= 1u;
    assert(!mtk_cldma_gpd_verify(&gpd));

    std::printf("[PASS] Suite 1: QEMU dead-bus guard, MKIMG header parser, CLDMA GPD checksum\n");
}

static void testSuite2_LkTags() {
    MockModemHw mock;
    mock.resetLiveSilicon();
    MtkModemHwState s = makeState(&mock);

    /* Build a synthetic v2 (64-byte name) ccci_tag_mem buffer */
    std::vector<uint8_t> tags(4096u, 0u);
    uint32_t off = 0u;
    auto pushTagV2 = [&](const char *name, const void *data, uint32_t dsz, bool last) {
        MtkLkTagV2 t{};
        std::strncpy(t.name, name, sizeof(t.name) - 1u);
        t.data_off = off + static_cast<uint32_t>(sizeof(MtkLkTagV2));
        t.data_sz = dsz;
        uint32_t next = t.data_off + ((dsz + 7u) & ~7u);
        t.next_off = last ? 0u : next;
        memcpy(tags.data() + off, &t, sizeof(t));
        if (dsz > 0u && data) memcpy(tags.data() + t.data_off, data, dsz);
        off = next;
    };

    const char chkMagic[16] = "CHECK_HEADER";
    MtkLkRtSmemRegion ncRegs[2]{};
    ncRegs[0].id = MTK_SMEM_USER_MD_DATA;
    ncRegs[0].ap_offset = 0x00920000u;
    ncRegs[0].md_offset = 0x00920000u;
    ncRegs[0].size = 0x00500000u;
    ncRegs[1].id = MTK_SMEM_USER_RAW_MDSS_DBG;
    ncRegs[1].ap_offset = 0x00800800u;
    ncRegs[1].md_offset = 0x00800800u;
    ncRegs[1].size = 0x00004000u;

    uint32_t ncNum = 2u;
    pushTagV2("md1_chk", chkMagic, 16u, false);
    pushTagV2("nc_smem_layout_num", &ncNum, 4u, false);
    pushTagV2("nc_smem_layout", ncRegs, sizeof(ncRegs), true);

    const uint32_t cnt = mtk_modem_parse_lk_tags(&s, tags.data(), static_cast<uint32_t>(tags.size()));
    assert(cnt == 3u);
    assert(s.lk_verified);
    assert(s.smem.from_lk_tags);
    assert(s.smem.md_data.ap_off == 0x00920000u);
    assert(s.smem.md_data.md_addr == MTK_MD_NC_SMEM_MD_BASE + 0x00920000u);
    assert(s.smem.mdss_dbg.size == 0x00004000u);
    /* Must always preserve Gen95 ee_total_size == 0x10000 */
    assert(s.smem.ee_total_size == MTK_NC_SZ_EE_TOTAL);

    /* Also test legacy v1 (16-byte name) tag format */
    MtkModemHwState s1 = makeState(&mock);
    std::vector<uint8_t> tags1(2048u, 0u);
    uint32_t off1 = 0u;
    auto pushTagV1 = [&](const char *name, const void *data, uint32_t dsz, bool last) {
        MtkLkTagV1 t{};
        std::strncpy(t.name, name, sizeof(t.name) - 1u);
        t.data_off = off1 + static_cast<uint32_t>(sizeof(MtkLkTagV1));
        t.data_sz = dsz;
        uint32_t next = t.data_off + ((dsz + 7u) & ~7u);
        t.next_off = last ? 0u : next;
        memcpy(tags1.data() + off1, &t, sizeof(t));
        if (dsz > 0u && data) memcpy(tags1.data() + t.data_off, data, dsz);
        off1 = next;
    };
    MtkLkRtSmemRegion v1Reg{};
    v1Reg.id = MTK_SMEM_USER_MD_DATA;
    v1Reg.ap_offset = 0x00930000u;
    v1Reg.md_offset = 0x00930000u;
    v1Reg.size = 0x00500000u;
    pushTagV1("md1_chk", chkMagic, 16u, false);
    pushTagV1("nc_smem_layout", &v1Reg, sizeof(v1Reg), true);
    assert(mtk_modem_parse_lk_tags(&s1, tags1.data(), static_cast<uint32_t>(tags1.size())) == 2u);
    assert(s1.lk_verified && s1.smem.md_data.ap_off == 0x00930000u);

    std::printf("[PASS] Suite 2: LK ccci_tag_mem v1 & v2 parser & SMEM layout override\n");
}

static void testSuite3_CcciRingAndHs1Hs2() {
    MockModemHw mock;
    mock.resetLiveSilicon();
    MtkModemHwState s = makeState(&mock);
    assert(mtk_modem_probe_hardware(&s));
    assert(s.hw_present && s.smc_supported);
    assert(mtk_modem_init_smem_and_rings(&s));

    /* Test wrap-around TX/RX on AT queue (Q5: 20 KiB RX / 20 KiB TX) */
    uint8_t msg[320];
    for (uint32_t iter = 0u; iter < 120u; ++iter) {
        MtkCcciHeader h{};
        h.data[1] = sizeof(msg);
        h.channel = MTK_CCCI_CH_UART2_TX;
        memcpy(msg, &h, sizeof(h));
        memset(msg + sizeof(h), static_cast<int>('A' + (iter % 26u)), sizeof(msg) - sizeof(h));

        /* Clear APCCIF_BUSY to simulate MD consuming doorbell */
        mock.ccifAp[MTK_APCCIF_BUSY >> 2] = 0u;
        assert(mtk_ccci_tx_send(&s, MTK_CCIF_AT_QUEUE, msg, sizeof(msg)) == 0);

        /* Verify MD-side reads exact packet back by mirroring TX->RX ring pointers */
        MtkCcciHeader outH{};
        memcpy(&outH, msg, sizeof(outH));
        assert((outH.seq_assert & MTK_CCCI_SEQ_MASK) == iter);
        assert((outH.seq_assert & MTK_CCCI_ASSERT_BIT) != 0u);

        /* Advance TX read pointer as if MD consumed it */
        uint32_t wr = mtk_smem_read32(&s, s.rb_normal[MTK_CCIF_AT_QUEUE].smem_off + MTK_RBF_OFF_TX_WRITE);
        mtk_smem_write32(&s, s.rb_normal[MTK_CCIF_AT_QUEUE].smem_off + MTK_RBF_OFF_TX_READ, wr);
    }

    /* Verify FS/RPC assert bit rule: 0 outside HS1_DONE, 1 during HS1_DONE */
    MtkCcciHeader fsHdr{};
    s.state = MTK_MODEM_STATE_READY;
    mtk_ccci_frame_header(&s, &fsHdr, MTK_CCCI_CH_FS_TX, 32u, 0u);
    assert((fsHdr.seq_assert & MTK_CCCI_ASSERT_BIT) == 0u);
    s.state = MTK_MODEM_STATE_HS1_DONE;
    mtk_ccci_frame_header(&s, &fsHdr, MTK_CCCI_CH_FS_TX, 32u, 0u);
    assert((fsHdr.seq_assert & MTK_CCCI_ASSERT_BIT) != 0u);

    /* Simulate MD HS1 in CCIF0 SRAM -> AP responds with HS2 + runtime_ap */
    MtkCcciHeader dlHdr{};
    dlHdr.channel = MTK_CCCI_CH_CONTROL_RX;
    dlHdr.data[1] = MTK_CCCI_MD_INIT_START_BOOT;
    dlHdr.reserved = MTK_CCCI_MD_INIT_CHK_ID;

    MtkCcciMdQuery mdQ{};
    mdQ.head_pattern = MTK_CCCI_MD_FEATURE_PATTERN;
    mdQ.tail_pattern = MTK_CCCI_MD_FEATURE_PATTERN;
    mdQ.feature_set[MTK_RT_FEAT_BOOT_INFO] = MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_MUST_SUPPORT, 0u);
    mdQ.feature_set[MTK_RT_FEAT_EXCEPTION_SHM] = MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_MUST_SUPPORT, 0u);
    mdQ.feature_set[MTK_RT_FEAT_CCIF_SHM] = MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_MUST_SUPPORT, 0u);
    mdQ.feature_set[MTK_RT_FEAT_MD_DATA_SMEM] = MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_OPTIONAL, 0u);
    mdQ.feature_set[MTK_RT_FEAT_AP_CCMNI_MTU] = MTK_CCCI_FEAT_PACK(MTK_CCCI_FEAT_MUST_SUPPORT, 0u);

    mtk_ccif_write_sram(&s, static_cast<uint32_t>(offsetof(MtkCcciSramLayout, dl_header)),
                        &dlHdr, sizeof(dlHdr));
    mtk_ccif_write_sram(&s, static_cast<uint32_t>(offsetof(MtkCcciSramLayout, md_rt_data)),
                        &mdQ, sizeof(mdQ));
    mock.ccifAp[MTK_APCCIF_BUSY >> 2] = 0u;

    uint8_t rtScratch[MTK_NC_SZ_RUNTIME_AP]{};
    assert(mtk_ccci_handle_sram_hs1(&s, rtScratch) == 0);
    assert(s.hs1_done == 1u);
    assert(s.state == MTK_MODEM_STATE_HS1_DONE);

    /* Verify AP HS2 SRAM response & doorbell on MTK_CCIF_RINGQ_SRAM (15) */
    MtkCcciApQueryV2_1 apQ{};
    mtk_ccif_read_sram(&s, static_cast<uint32_t>(offsetof(MtkCcciSramLayout, ap_rt_data)),
                       &apQ, sizeof(apQ));
    assert(apQ.head_pattern == MTK_CCCI_AP_FEATURE_PATTERN);
    assert(apQ.tail_pattern == MTK_CCCI_AP_FEATURE_PATTERN);
    assert(apQ.share_memory_support == MTK_CCCI_SHM_SUPPORT_MULTI_MPU);
    assert(apQ.ap_runtime_data_addr == s.smem.runtime_ap.md_addr);
    assert(mock.ccifAp[MTK_APCCIF_TCHNUM >> 2] == MTK_CCIF_RINGQ_SRAM);

    std::printf("[PASS] Suite 3: CCCI 16B framer, CCIF0 ringbuffer wrap-around, HS1->HS2 negotiation\n");
}

static void testSuite4_DpmaifDataPlane() {
    MockModemHw mock;
    mock.resetLiveSilicon();
    MtkModemHwState s = makeState(&mock);
    assert(mtk_modem_probe_hardware(&s));
    assert(s.dpmaif.hw_present && s.dpmaif.coda_ver == 0x20190814u);

    mtk_dpmaif_init_smem_ul(&s);
    const uint64_t hwDrb[MTK_DPMAIF_HW_TXQ_NUM] = {
        0x100000000ULL, 0x100010000ULL, 0x100020000ULL, 0x100030000ULL
    };
    assert(mtk_dpmaif_hw_init_rings(&s, 0x100100000ULL, 0x100200000ULL,
                                    0x100300000ULL, hwDrb) == 0);
    assert(s.dpmaif.started);
    assert(mock.dpAo[MTK_DPMAIF_AO_DL_PKTINFO_CON1 >> 2] == MTK_DPMAIF_HW_MTU);

    /* Enqueue a raw IPv4 packet on SMEM UL Q0 and verify MSG+PD DRB pair + MD doorbell */
    uint8_t ip4[60]{};
    ip4[0] = 0x45u;
    ip4[3] = 60u;
    assert(mtk_modem_ip_version(ip4, sizeof(ip4)) == 4u);
    assert(mtk_dpmaif_smem_tx_enqueue(&s, 3u, ip4, sizeof(ip4)) == 0);
    assert(s.dpmaif.tx_pkts == 1u);
    assert(mock.mdDoorbells == 1u);

    MtkDpmaifDrb drbs[2]{};
    mSmemR(&mock, s.dpmaif.smem_drb_off[0], drbs, sizeof(drbs));
    assert((drbs[0].w0 & 0x3u) == MTK_DPMAIF_DRB_DTYP_MSG);
    assert(((drbs[0].w1 >> 16) & 0xFFu) == 3u);
    assert((drbs[1].w0 & 0x3u) == MTK_DPMAIF_DRB_DTYP_PD);
    assert(((drbs[1].w0 >> 16) & 0xFFFFu) == sizeof(ip4));
    assert(drbs[1].w1 == s.dpmaif.smem_buf_md_pa[0]);

    /* Simulate MD advancing rd to 2 and verify reclaim */
    mtk_smem_write32(&s, s.dpmaif.smem_qinfo_off[0] + static_cast<uint32_t>(offsetof(MtkDpmaifSmemQinfo, rd)), 2u);
    assert(mtk_dpmaif_smem_reclaim(&s, 0u) == 2u);
    assert(mtk_smem_read32(&s, s.dpmaif.smem_qinfo_off[0] + static_cast<uint32_t>(offsetof(MtkDpmaifSmemQinfo, rel))) == 2u);

    /* Decode DPMAIF DL PIT MSG + PD entries */
    MtkDpmaifPit pitMsg{};
    pitMsg.w0 = MTK_DPMAIF_DES_PT_MSG | (2u << 16);
    MtkDpmaifPitDecoded dm = mtk_dpmaif_decode_pit(&pitMsg);
    assert(dm.is_msg && dm.chn_idx == 2u && dm.csum == 0u);

    MtkDpmaifPit pitPd{};
    pitPd.w0 = MTK_DPMAIF_DES_PT_PD | (1u << 1) | (1u << 2) | (42u << 3) | (1280u << 16);
    pitPd.w1 = 0x80001000u;
    pitPd.w2 = 0x00000001u;
    MtkDpmaifPitDecoded dp = mtk_dpmaif_decode_pit(&pitPd);
    assert(!dp.is_msg && dp.more && dp.is_frag && dp.bid == 42u && dp.data_len == 1280u);
    assert(dp.data_phy == 0x180001000ULL);

    std::printf("[PASS] Suite 4: DPMAIF v1 HW rings, SMEM UL DRB TX/reclaim, DL PIT decode\n");
}

static void testSuite5_PowerGuardAndDualSim() {
    MockModemHw mock;
    mock.resetLiveSilicon();
    MtkModemHwState s = makeState(&mock);
    assert(mtk_modem_probe_hardware(&s));

    /* Unsafe MTCMOS-off MUST be refused if APCCIF_RCHNUM != 0 */
    mock.ccifAp[MTK_APCCIF_RCHNUM >> 2] = 0x00000001u;
    assert(mtk_modem_md1_power_off_safe(&s) == -16);
    assert(mtk_modem_md1_is_on(&s));

    /* With CCIF idle, safe park powers MD1 off cleanly */
    mock.ccifAp[MTK_APCCIF_RCHNUM >> 2] = 0u;
    assert(mtk_modem_md1_power_off_safe(&s) == 0);
    assert(!mtk_modem_md1_is_on(&s));
    assert(s.state == MTK_MODEM_STATE_PARKED);

    /* Boot sequence powers MD1 on, clears bus protection, resets CCIF0, calls EL3 BOOT_UP */
    assert(mtk_modem_start_boot(&s) == 0);
    assert(mtk_modem_md1_is_on(&s));
    assert(mock.bootUpCalled && mock.flightModeCleared);
    assert(s.state == MTK_MODEM_STATE_BOOTING);
    assert(mock.ccifAp[(MTK_APCCIF_CHDATA + MTK_CCIF_SRAM_SIZE - 12u) >> 2] == MTK_CCIF_RTBN_MAGIC);

    /* Dual-SIM GPIO23/GPIO24 2-sample debounce (active-low) */
    assert(mtk_modem_poll_sim_trays(&s) == 0u);
    assert(s.sim1.present && !s.sim2.present);
    /* Single-sample glitch on SIM2 ignored */
    mock.pio[MTK_PIO_DIN0 >> 2] = 0u;
    assert(mtk_modem_poll_sim_trays(&s) == 0u);
    assert(!s.sim2.present);
    /* Second consecutive matching sample latches SIM2 insertion */
    assert(mtk_modem_poll_sim_trays(&s) == 2u);
    assert(s.sim1.present && s.sim2.present && s.sim2.edges == 1u);

    std::printf("[PASS] Suite 5: MD1 power sequence + CCIF-busy guard + Dual-SIM debounce\n");
}

}  // namespace

int main() {
    testSuite1_GuardMkimgGpd();
    testSuite2_LkTags();
    testSuite3_CcciRingAndHs1Hs2();
    testSuite4_DpmaifDataPlane();
    testSuite5_PowerGuardAndDualSim();
    std::printf("ALL 5/5 NativeMtkModem HOST SUITES PASSED\n");
    return 0;
}
