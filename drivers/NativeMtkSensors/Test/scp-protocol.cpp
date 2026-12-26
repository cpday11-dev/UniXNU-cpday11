// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan verification suite for MtkScpProtocol.h (MT6789 SCP RV55
// Sensorhub 2.0 wire structs, CRC-8, SHM rings, QEMU overlap guard, CPDAY11
// mount matrix, unit conversions, orientation state machine, Apple HID
// descriptors/packers, and simulated end-to-end MMIO/SHM protocol).

#include "MtkScpProtocol.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

static uint64_t gFakeUs = 1000000ULL;
static uint64_t fakeNowUs(void) { return gFakeUs; }
static void fakeDelayUs(uint32_t us) { gFakeUs += us; }
static void fakeSleepMs(uint32_t ms) { gFakeUs += (uint64_t)ms * 1000ULL; }

static uint8_t referenceBitwiseCrc8(const uint8_t *buf, size_t len) {
    uint8_t crc = 0u;
    for (size_t i = 0; i < len; ++i) {
        crc ^= buf[i];
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 1u) crc = (uint8_t)((crc >> 1) ^ 0x8Cu);
            else crc >>= 1;
        }
    }
    return crc;
}

static void testCrc8() {
    const uint8_t vec1[4] = {0x00u, 0x00u, 0x04u, 0x00u}; // READY notify hdr
    assert(mtk_scp_crc8(vec1, sizeof(vec1)) == referenceBitwiseCrc8(vec1, sizeof(vec1)));
    const uint8_t vec2[4] = {0x05u, 0x01u, 0x01u, 0x10u}; // ACCEL ENABLE hdr
    assert(mtk_scp_crc8(vec2, sizeof(vec2)) == referenceBitwiseCrc8(vec2, sizeof(vec2)));
    for (uint32_t b = 0; b < 256u; ++b) {
        const uint8_t one = (uint8_t)b;
        assert(mtk_scp_crc8(&one, 1u) == referenceBitwiseCrc8(&one, 1u));
    }
}

static void testShmOverlapGuard() {
    // QEMU virt: XNU owns [0x40000000, 0xE0000000) -> overlaps 0x8F000000!
    assert(mtk_scp_shm_disjoint_from_ram(MTK_SCP_SHARE_PHYS, MTK_SCP_SHARE_SIZE,
                                         0x40000000ULL, 0xA0000000ULL) == 0);
    // Boundary overlap by 1 byte
    assert(mtk_scp_shm_disjoint_from_ram(MTK_SCP_SHARE_PHYS, MTK_SCP_SHARE_SIZE,
                                         0x8F6AFFFFULL, 0x10000ULL) == 0);
    // CPDAY11 3 GiB window [0x100000000, 0x1A0000000) -> disjoint!
    assert(mtk_scp_shm_disjoint_from_ram(MTK_SCP_SHARE_PHYS, MTK_SCP_SHARE_SIZE,
                                         0x100000000ULL, 0xA0000000ULL) == 1);
    // CPDAY11 6 GiB window [0x1C0000000, 0x260000000) -> disjoint!
    assert(mtk_scp_shm_disjoint_from_ram(MTK_SCP_SHARE_PHYS, MTK_SCP_SHARE_SIZE,
                                         0x1C0000000ULL, 0xA0000000ULL) == 1);
    // Zero-size guards
    assert(mtk_scp_shm_disjoint_from_ram(MTK_SCP_SHARE_PHYS, 0u, 0x100000000ULL, 0x1000u) == 0);
    assert(mtk_scp_shm_disjoint_from_ram(MTK_SCP_SHARE_PHYS, 0x1000u, 0x100000000ULL, 0u) == 0);
}

static void testShmRingWrapAndGuards() {
    // Ring buffer holding exactly 4 MtkScpShmData items (16 + 4*36 = 160 B + slack).
    alignas(4) uint8_t mem[172];
    memset(mem, 0, sizeof(mem));
    const uint32_t usable = mtk_scp_shm_ring_init(mem, sizeof(mem), sizeof(MtkScpShmData));
    assert(usable == 4u * sizeof(MtkScpShmData));

    // Write 3 items at offsets 0, 36, 72 -> wp = 108
    MtkScpShmData in[5];
    for (uint32_t i = 0; i < 5u; ++i) {
        memset(&in[i], 0, sizeof(in[i]));
        in[i].sensor_type = MTK_SCP_SENSOR_ACCEL;
        in[i].action = MTK_SCP_ACTION_DATA;
        in[i].timestamp_lo = 0x1000u + i;
        in[i].timestamp_hi = 0x2u;
        in[i].value[0] = (int32_t)(100 + i);
        in[i].value[1] = (int32_t)(200 + i);
        in[i].value[2] = (int32_t)(9807 + i);
    }
    memcpy(mem + sizeof(MtkScpShmBase) + 0u * 36u, &in[0], 36u);
    memcpy(mem + sizeof(MtkScpShmBase) + 1u * 36u, &in[1], 36u);
    memcpy(mem + sizeof(MtkScpShmBase) + 2u * 36u, &in[2], 36u);

    MtkScpShmData out[4];
    int32_t got = mtk_scp_shm_ring_read(mem, 3u * 36u, out, sizeof(out), sizeof(MtkScpShmData));
    assert(got == 3 * 36);
    assert(mtk_scp_read32(mem, 0u) == 3u * 36u); // rp advanced to 108
    assert(mtk_scp_shm_data_timestamp(&out[2]) == ((2ULL << 32) | 0x1002ULL));
    assert(out[2].value[2] == 9809);

    // Wrap-around: write item 3 at slot 3 (108) and item 4 at slot 0 (0) -> wp = 36
    memcpy(mem + sizeof(MtkScpShmBase) + 3u * 36u, &in[3], 36u);
    memcpy(mem + sizeof(MtkScpShmBase) + 0u * 36u, &in[4], 36u);
    got = mtk_scp_shm_ring_read(mem, 1u * 36u, out, sizeof(out), sizeof(MtkScpShmData));
    assert(got == 2 * 36);
    assert(mtk_scp_read32(mem, 0u) == 1u * 36u);
    assert(out[0].value[0] == 103 && out[1].value[0] == 104);

    // Empty read returns 0
    assert(mtk_scp_shm_ring_read(mem, 1u * 36u, out, sizeof(out), sizeof(MtkScpShmData)) == 0);
    // Out-of-bounds wp or misaligned wp returns -1
    assert(mtk_scp_shm_ring_read(mem, usable, out, sizeof(out), sizeof(MtkScpShmData)) == -1);
    assert(mtk_scp_shm_ring_read(mem, 7u, out, sizeof(out), sizeof(MtkScpShmData)) == -1);
    // Wrong item_size returns -1
    assert(mtk_scp_shm_ring_read(mem, 0u, out, sizeof(out), 40u) == -1);
}

static void testUnitsAndOrientation() {
    // CPDAY11 mount matrix: (-x, -y, +z)
    const int32_t rawPortrait[3] = {0, -9807, 0}; // raw Y=-9.807 -> dev Y=+9.807 -> iOS y=-1.0 g
    int32_t dev[3];
    mtk_scp_apply_cpday11_mount(rawPortrait, dev);
    assert(dev[0] == 0 && dev[1] == 9807 && dev[2] == 0);
    const int32_t ayQ16 = mtk_scp_accel_to_ios_q16(dev[1], 1000u);
    assert(ayQ16 <= -65530 && ayQ16 >= -65545); // ~ -65536 (-1.0 g)
    const int32_t ayHid = mtk_scp_q16_to_hid_e4(ayQ16);
    assert(ayHid <= -9998 && ayHid >= -10002);  // ~ -10000 (-1.0000 g)

    // Overflow & extreme boundary safety
    const int32_t minRaw[3] = {INT32_MIN, INT32_MIN, INT32_MIN};
    mtk_scp_apply_cpday11_mount(minRaw, dev);
    assert(dev[0] == INT32_MAX && dev[1] == INT32_MAX && dev[2] == INT32_MIN);
    assert(mtk_scp_accel_to_ios_q16(INT32_MAX, 1000u) == INT32_MIN);
    assert(mtk_scp_accel_to_ios_q16(INT32_MIN, 1000u) == INT32_MAX);
    assert(mtk_scp_accel_to_ios_q16(1000, 0u) == 0);
    assert(mtk_scp_gyro_to_ios_q16(1000000, 1000000u) == 65536); // 1.0 rad/s
    assert(mtk_scp_light_to_lux(-5, 1u) == 0u);
    assert(mtk_scp_light_to_lux(12345, 100u) == 123u);
    assert(mtk_scp_light_to_lux(INT32_MAX, 1u) == 0x7FFFFFFFu);

    // Orientation state machine across all 6 orientations + 250 ms hold + shake rejection
    MtkOrientState st;
    mtk_orient_init(&st);
    const int32_t kG = 65536;
    // Portrait (y = -1g): needs >= 250 ms hold
    assert(mtk_orient_update(&st, 0, -kG, 0, 1000u) == -1);
    assert(mtk_orient_update(&st, 0, -kG, 0, 1200u) == -1);
    assert(mtk_orient_update(&st, 0, -kG, 0, 1250u) == MTK_ORIENT_PORTRAIT);
    assert(mtk_orient_update(&st, 0, -kG, 0, 1300u) == -1); // no duplicate

    // Shake (> 1.4g) ignored
    assert(mtk_orient_update(&st, -2 * kG, 0, 0, 2000u) == -1);
    assert(mtk_orient_update(&st, -2 * kG, 0, 0, 2500u) == -1);

    // Diagonal hysteresis (x=-0.75g, y=-0.65g -> ratio 1.15 < 1.3 -> stays Portrait)
    assert(mtk_orient_update(&st, -49152, -42598, 0, 3000u) == -1);
    assert(mtk_orient_update(&st, -49152, -42598, 0, 3500u) == -1);

    // Landscape-left (x = -1g)
    assert(mtk_orient_update(&st, -kG, 0, 0, 4000u) == -1);
    assert(mtk_orient_update(&st, -kG, 0, 0, 4250u) == MTK_ORIENT_LANDSCAPE_LEFT);

    // Landscape-right (x = +1g)
    assert(mtk_orient_update(&st, kG, 0, 0, 5000u) == -1);
    assert(mtk_orient_update(&st, kG, 0, 0, 5250u) == MTK_ORIENT_LANDSCAPE_RIGHT);

    // Upside-down (y = +1g)
    assert(mtk_orient_update(&st, 0, kG, 0, 6000u) == -1);
    assert(mtk_orient_update(&st, 0, kG, 0, 6250u) == MTK_ORIENT_UPSIDE_DOWN);

    // Face-up (z = -1g)
    assert(mtk_orient_update(&st, 0, 0, -kG, 7000u) == -1);
    assert(mtk_orient_update(&st, 0, 0, -kG, 7250u) == MTK_ORIENT_FACE_UP);

    // Face-down (z = +1g)
    assert(mtk_orient_update(&st, 0, 0, kG, 8000u) == -1);
    assert(mtk_orient_update(&st, 0, 0, kG, 8250u) == MTK_ORIENT_FACE_DOWN);
}

static void testHidDescriptorsAndPackers() {
    for (uint32_t k = 0; k < MTK_HID_KIND_COUNT; ++k) {
        const MtkHidSensorSpec *spec = mtk_hid_sensor_spec(k);
        uint32_t len = 0u;
        const uint8_t *desc = mtk_hid_sensor_descriptor(k, &len);
        assert(spec != nullptr && desc != nullptr && len >= 28u);
        assert(desc[len - 1u] == 0xC0u); // End Collection
    }
    assert(mtk_hid_sensor_spec(MTK_HID_KIND_COUNT) == nullptr);

    uint8_t r3[13];
    assert(mtk_hid_pack_3axis_report(r3, -65536, 0, 65536) == 13u);
    assert(r3[0] == 1u);
    int32_t vx = 0, vy = 0, vz = 0;
    memcpy(&vx, r3 + 1, 4u);
    memcpy(&vy, r3 + 5, 4u);
    memcpy(&vz, r3 + 9, 4u);
    assert(vx == -10000 && vy == 0 && vz == 10000);

    uint8_t rAls[5];
    assert(mtk_hid_pack_als_report(rAls, 420u) == 5u);
    uint32_t lux = 0u;
    memcpy(&lux, rAls + 1, 4u);
    assert(rAls[0] == 1u && lux == 420u);

    uint8_t rOri[10];
    assert(mtk_hid_pack_orient_report(rOri, (uint8_t)(1u << MTK_ORIENT_LANDSCAPE_LEFT), 0x0102030405060708ULL) == 10u);
    assert(rOri[0] == 1u && rOri[1] == (1u << 3) && rOri[2] == 0x08u && rOri[9] == 0x01u);

    uint8_t rSpu[10];
    assert(mtk_hid_pack_spu_orient_reply(rSpu, 0x20u, MTK_ORIENT_PORTRAIT, 0x1122334455667788ULL) == 10u);
    assert(rSpu[0] == 0x20u && rSpu[1] == MTK_ORIENT_PORTRAIT && rSpu[2] == 0x88u && rSpu[9] == 0x11u);
}

static void testEndToEndTransportSimulation() {
    alignas(4) uint8_t fakeCfg[0x1000] = {};
    alignas(4) uint8_t fakeMb1[0x1000] = {};
    alignas(4) uint8_t fakeMb2[0x1000] = {};
    alignas(4) uint8_t fakeMb3[0x1000] = {};
    alignas(4) uint8_t fakeInf[0x1000] = {};
    alignas(4) uint8_t fakeTop[0x1000] = {};
    alignas(4) uint8_t fakePio[0x1000] = {};
    alignas(4) uint8_t fakeBl[0x1000]  = {};
    alignas(4) uint8_t fakeRt[0x1000]  = {};
    std::vector<uint8_t> fakeShm(MTK_SCP_SHARE_SIZE, 0u);

    MtkScpTransport t{};
    t.cfg      = fakeCfg;
    t.mbox1    = fakeMb1;
    t.mbox2    = fakeMb2;
    t.mbox3    = fakeMb3;
    t.infracfg = fakeInf;
    t.topckgen = fakeTop;
    t.pio      = fakePio;
    t.iocfg_bl = fakeBl;
    t.iocfg_rt = fakeRt;
    t.shm_virt = fakeShm.data();
    t.shm_phys = MTK_SCP_SHARE_PHYS;
    t.shm_size = (uint32_t)fakeShm.size();
    t.delay_us = fakeDelayUs;
    t.sleep_ms = fakeSleepMs;
    t.now_us   = fakeNowUs;

    // Pre-populate SMT bits on GPIO132/133 so we verify mtk_scp_configure_pins_and_clock clears them.
    mtk_scp_write32(fakeBl, MTK_IOCFG_BL_SMT_OFF, MTK_IOCFG_BL_SMT_132_133 | (1u << 2));

    // 1. Pinmux + clock ungate + GPIO2 (stk833x EINT2) + DIR4_CLR + SMT=0 clear on GPIO132/133 check
    mtk_scp_configure_pins_and_clock(&t);
    assert(mtk_scp_read32(fakeTop, MTK_TOP_CLK_CFG_0_CLR) == MTK_TOP_CLK_SCP_PDN_BIT);
    assert(mtk_scp_read32(fakeTop, MTK_TOP_CLK_CFG_UPDATE0) == MTK_TOP_CLK_SCP_UPD_BIT);
    assert(mtk_scp_read32(fakePio, MTK_PIO_DIR4_CLR) ==
           (MTK_PIO_GPIO132_133_BITS | MTK_PIO_GPIO148_149_BITS));
    assert(mtk_scp_read32(fakePio, MTK_PIO_MODE16_SET) == MTK_PIO_SCP_I2C_FUNC2);
    assert(mtk_scp_read32(fakePio, MTK_PIO_MODE18_SET) == MTK_PIO_SCP_I2C_FUNC2);
    assert(mtk_scp_read32(fakePio, MTK_PIO_MODE0_CLR) == MTK_PIO_GPIO2_MODE_MASK);
    assert(mtk_scp_read32(fakePio, MTK_PIO_DIR0_CLR) == MTK_PIO_GPIO2_BIT);
    assert(mtk_scp_read32(fakeBl, MTK_IOCFG_BL_IES_OFF) == MTK_IOCFG_BL_IES_132_133);
    assert(mtk_scp_read32(fakeBl, MTK_IOCFG_BL_SMT_OFF) == (1u << 2)); // GPIO132/133 SMT cleared, others preserved
    assert(mtk_scp_read32(fakeBl, MTK_IOCFG_BL_PU_OFF) == MTK_IOCFG_BL_PUPD_132_133);
    assert(mtk_scp_read32(fakeBl, MTK_IOCFG_BL_RSEL_OFF) == MTK_IOCFG_BL_RSEL_011);
    assert(mtk_scp_read32(fakeRt, MTK_IOCFG_RT_IES_OFF) ==
           (MTK_IOCFG_RT_148_149_BITS | MTK_IOCFG_RT_GPIO2_BIT));
    assert(mtk_scp_read32(fakeRt, MTK_IOCFG_RT_SMT_OFF) ==
           (MTK_IOCFG_RT_148_149_BITS | MTK_IOCFG_RT_GPIO2_BIT));
    assert(mtk_scp_read32(fakeRt, MTK_IOCFG_RT_RSEL_OFF) == MTK_IOCFG_RT_RSEL_011);

    // 2. Simulate SCP clearing awake-lock bit immediately upon polling:
    //    when fakeInf+0xB14 is read, clear the bit so awake_ipc succeeds!
    static volatile uint8_t *gSimInf = nullptr;
    static volatile uint8_t *gSimMb2 = nullptr;
    gSimInf = fakeInf;
    gSimMb2 = fakeMb2;
    t.now_us = []() -> uint64_t {
        // Simulate SCP acknowledging awake lock/unlock & ctrl ACKs automatically.
        const uint32_t irqSet = mtk_scp_read32(gSimInf, MTK_INFRACFG_SCP_IRQ_SET);
        if ((irqSet & MTK_SCP_AWAKE_KEY) == MTK_SCP_AWAKE_KEY && (irqSet & 3u)) {
            mtk_scp_write32(gSimInf, MTK_INFRACFG_SCP_IRQ_SET, MTK_SCP_AWAKE_KEY);
        }
        const uint32_t mbSet = mtk_scp_read32(gSimMb2, MTK_MBOX_SET_IRQ_OFF);
        if (mbSet & MTK_MBOX2_SEND_CTRL_BIT) {
            MtkScpSensCtrlHdr hdr;
            mtk_scp_read_words(&hdr, gSimMb2 + MTK_MBOX2_SEND_CTRL_OFF, sizeof(hdr));
            assert(hdr.crc8 == mtk_scp_crc8(&hdr, offsetof(MtkScpSensCtrlHdr, crc8)));
            MtkScpSensAck ack{};
            ack.sequence = hdr.sequence;
            ack.sensor_type = hdr.sensor_type;
            ack.command = hdr.command;
            ack.ret_val = 0;
            ack.crc8 = mtk_scp_crc8(&ack, offsetof(MtkScpSensAck, crc8));
            mtk_scp_write_words(gSimMb2 + MTK_MBOX2_RECV_CTRL_OFF, &ack, sizeof(ack));
            mtk_scp_write32(gSimMb2, MTK_MBOX_SET_IRQ_OFF, mbSet & ~MTK_MBOX2_SEND_CTRL_BIT);
            mtk_scp_write32(gSimMb2, MTK_MBOX_CLR_IRQ_OFF, MTK_MBOX2_RECV_CTRL_BIT);
        }
        gFakeUs += 100ULL;
        return gFakeUs;
    };

    // 3. Configure all 6 SHM rings (2 ctrl batches of 4 + 2)
    assert(mtk_scp_configure_share_mem(&t) == 0);
    assert(t.tx_seq == 2u);
    assert(t.data_shm == fakeShm.data() + MTK_SCP_DEF_DATA_OFF);
    assert(t.list_shm == fakeShm.data() + MTK_SCP_DEF_LIST_OFF);
    // Verify 2nd batch payload in mbox2 SRAM had available_num == 2 (CUSTOM_W, CUSTOM_R)
    MtkScpSensShareMem secondBatch;
    mtk_scp_read_words(&secondBatch, fakeMb2 + MTK_MBOX2_SEND_CTRL_OFF + sizeof(MtkScpSensCtrlHdr),
                       sizeof(secondBatch));
    assert(secondBatch.available_num == 2u);
    assert(secondBatch.base_info[0].payload_type == MTK_SHM_TYPE_CUSTOM_W);
    assert(secondBatch.base_info[0].payload_base == (uint32_t)(MTK_SCP_SHARE_PHYS + MTK_SCP_DEF_CUSTOM_W_OFF));
    assert(secondBatch.base_info[1].payload_type == MTK_SHM_TYPE_CUSTOM_R);
    assert(secondBatch.base_info[1].payload_base == (uint32_t)(MTK_SCP_SHARE_PHYS + MTK_SCP_DEF_CUSTOM_R_OFF));

    // 4. Simulate incoming DATA notify + ring read
    MtkScpShmData sample{};
    sample.sensor_type = MTK_SCP_SENSOR_ACCEL;
    sample.action = MTK_SCP_ACTION_DATA;
    sample.value[1] = -9807;
    memcpy(fakeShm.data() + MTK_SCP_DEF_DATA_OFF + sizeof(MtkScpShmBase), &sample, sizeof(sample));

    MtkScpSensNotify n{};
    n.sequence = 1u;
    n.sensor_type = MTK_SCP_SENSOR_INVALID;
    n.command = MTK_SENS_NOTIFY_DATA_CMD;
    n.length = 4u;
    n.value[0] = (int32_t)sizeof(MtkScpShmData);
    n.crc8 = mtk_scp_crc8(&n, offsetof(MtkScpSensNotify, crc8));
    mtk_scp_write_words(fakeMb2 + MTK_MBOX2_RECV_NOTIFY_OFF, &n, sizeof(n));
    mtk_scp_write32(fakeMb2, MTK_MBOX_CLR_IRQ_OFF, MTK_MBOX2_RECV_NOTIFY_BIT);

    const uint32_t seen = mtk_scp_poll_mbox2(&t);
    assert((seen & MTK_MBOX2_RECV_NOTIFY_BIT) != 0u);
    assert(t.have_data_wp == 1u && t.data_wp == sizeof(MtkScpShmData));
    MtkScpShmData rx{};
    assert(mtk_scp_shm_ring_read(t.data_shm, t.data_wp, &rx, sizeof(rx), sizeof(rx)) == (int32_t)sizeof(rx));
    assert(rx.sensor_type == MTK_SCP_SENSOR_ACCEL && rx.value[1] == -9807);
}

struct FakePmicRegs {
    uint16_t swcid = 0x6601u;
    uint16_t vio18 = 0x0001u;
    uint16_t vio28 = 0x0000u;
    uint16_t vldo28 = 0x0000u;
    uint16_t vldo28Ana = 0x0000u;
    uint32_t writeCount = 0u;
    bool     failReads = false;
};

static int fakePmicRead(void *ctx, uint16_t reg, uint16_t *out) {
    auto *p = static_cast<FakePmicRegs *>(ctx);
    if (!p || p->failReads || !out) return 0;
    switch (reg) {
        case MTK_PMIC_REG_SWCID:       *out = p->swcid; return 1;
        case MTK_PMIC_REG_VIO18_CON0:  *out = p->vio18; return 1;
        case MTK_PMIC_REG_VIO28_CON0:  *out = p->vio28; return 1;
        case MTK_PMIC_REG_VLDO28_CON0: *out = p->vldo28; return 1;
        case MTK_PMIC_REG_VLDO28_ANA:  *out = p->vldo28Ana; return 1;
        default: return 0;
    }
}

static int fakePmicWrite(void *ctx, uint16_t reg, uint16_t val) {
    auto *p = static_cast<FakePmicRegs *>(ctx);
    if (!p || p->failReads) return 0;
    p->writeCount++;
    switch (reg) {
        case MTK_PMIC_REG_VIO18_CON0:  p->vio18 = val; return 1;
        case MTK_PMIC_REG_VIO28_CON0:  p->vio28 = val; return 1;
        case MTK_PMIC_REG_VLDO28_CON0: p->vldo28 = val; return 1;
        case MTK_PMIC_REG_VLDO28_ANA:  p->vldo28Ana = val; return 1;
        default: return 0;
    }
}

static void testPmicSensorRails() {
    // 1. NULL callbacks -> safe no-op
    MtkScpPmicSnapshot snap{};
    assert(mtk_scp_enable_sensor_rails(nullptr, nullptr, nullptr, &snap) == 0u);
    assert(snap.valid == 0u && snap.enabled_count == 0u);

    // 2. VIO18 already on, VIO28 & VLDO28 cold-off with VLDO28_ANA selector == 0
    FakePmicRegs pmic{};
    assert(mtk_scp_enable_sensor_rails(fakePmicRead, fakePmicWrite, &pmic, &snap) == 2u);
    assert(snap.valid == 1u && snap.swcid == 0x6601u);
    assert(snap.vio18_pre == 1u && snap.vio18_post == 1u);
    assert(snap.vio28_pre == 0u && snap.vio28_post == 1u);
    assert(snap.vldo28_pre == 0u && snap.vldo28_post == 1u);
    assert((pmic.vldo28Ana & MTK_PMIC_VLDO28_VOSEL_MASK) == MTK_PMIC_VLDO28_VOSEL_2V8);
    assert(pmic.writeCount == 3u); // VIO28_CON0 + VLDO28_ANA + VLDO28_CON0

    // 3. Second call is 100% idempotent (0 writes, 0 newly enabled)
    pmic.writeCount = 0u;
    assert(mtk_scp_enable_sensor_rails(fakePmicRead, fakePmicWrite, &pmic, &snap) == 0u);
    assert(pmic.writeCount == 0u);

    // 4. Preserve existing non-zero VLDO28_ANA selector (e.g. 3.0 V = 0x0300)
    pmic.vldo28 = 0u;
    pmic.vldo28Ana = 0x0300u;
    pmic.writeCount = 0u;
    assert(mtk_scp_enable_sensor_rails(fakePmicRead, fakePmicWrite, &pmic, &snap) == 1u);
    assert(pmic.vldo28Ana == 0x0300u && pmic.vldo28 == 1u && pmic.writeCount == 1u);

    // 5. Failed SWCID read -> invalid snapshot, 0 writes
    pmic.failReads = true;
    pmic.writeCount = 0u;
    assert(mtk_scp_enable_sensor_rails(fakePmicRead, fakePmicWrite, &pmic, &snap) == 0u);
    assert(snap.valid == 0u && pmic.writeCount == 0u);
}

static void testSramLogExtractor() {
    const uint8_t raw[] =
        "\x00\x01\xFFnoise\r\n"
        "[I2C-SCP] 10: i2c0: poll wait fail transfer_timeout\n"
        "[I2C-SCP] 10: i2c0: poll wait fail transfer_timeout\n" // duplicate collapsed
        "   [accel] stk833x_init 42: stk833x pid = 0x37\r\n"
        "unrelated boot line ok 12345\n"
        "VTC af6133e: probe ok on i2c0\0"
        "stk6a7x_als ready\n";

    char lines[6][MTK_SCP_LOG_LINE_MAX];
    const uint32_t n = mtk_scp_extract_sram_log_lines(raw, sizeof(raw) - 1u, lines, 6u, 1);
    assert(n == 4u);
    assert(strstr(lines[0], "I2C-SCP") != nullptr);
    assert(strstr(lines[1], "stk833x pid = 0x37") != nullptr);
    assert(strstr(lines[2], "af6133e") != nullptr);
    assert(strstr(lines[3], "stk6a7x_als") != nullptr);

    // Unfiltered fallback keeps last 2 non-empty lines when no keyword matches
    const char plain[] = "first line here\nsecond line here\nthird line here\n";
    assert(mtk_scp_extract_sram_log_lines(reinterpret_cast<const uint8_t *>(plain),
                                          sizeof(plain) - 1u, lines, 4u, 1) == 0u);
    const uint32_t tail = mtk_scp_extract_sram_log_lines(reinterpret_cast<const uint8_t *>(plain),
                                                         sizeof(plain) - 1u, lines, 2u, 0);
    assert(tail == 2u);
    assert(strcmp(lines[0], "second line here") == 0);
    assert(strcmp(lines[1], "third line here") == 0);
}

int main() {
    testCrc8();
    testShmOverlapGuard();
    testShmRingWrapAndGuards();
    testUnitsAndOrientation();
    testHidDescriptorsAndPackers();
    testEndToEndTransportSimulation();
    testPmicSensorRails();
    testSramLogExtractor();
    std::printf("PASS scp-protocol: CRC-8, SHM rings/wrap, RAM overlap guard, mount+units, 6-state orient, Apple HID descriptors, E2E mbox2 sim, PMIC LDO rails, SCP SRAM log filter\n");
    return 0;
}
