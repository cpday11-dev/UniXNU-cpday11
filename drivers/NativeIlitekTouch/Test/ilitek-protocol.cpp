// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host ASan/UBSan unit tests for IlitekProtocol.h and MtkI2cV3.h:
//   - IL79505A TDDI v3 0x5B (72 B) & 0x5A (43 B) packet decode + checksums
//   - Normalized 0..32767 HID coordinates, Touch Valid (0x47) on down & lift,
//     unique non-zero Contact Identifiers across all 10 slots (never 0)
//   - Combined Touch Screen (Report 1) + Consumer Control (Report 2) descriptor
//   - Physical button debouncer (stuck-low boot guard + 2-tick debounce)
//   - MT6789 I2C0 pinmux/IOCFG, clocks, unconditional 400 kHz timing, EINT9 latch,
//     INTR_MASK + APDMA drain, and SWINF2 PMIC/keypad/GPIO43 button sampling.
#include "../IlitekProtocol.h"
#include "../MtkI2cV3.h"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace native_ilitek;

static uint64_t gFakeNowUs = 1000ULL;
static uint64_t fakeNowUs() { gFakeNowUs += 10ULL; return gFakeNowUs; }
static void fakeDelayUs(uint32_t us) { gFakeNowUs += us; }

static void make5bPacket(uint8_t buf[72]) {
    memset(buf, 0xFF, 72);
    buf[0] = kIlitekDemoId5B;
    buf[1] = 0x00;
    buf[2] = 0x48;
    buf[3] = 0xF9;
    buf[54] = 0x00;
    memset(buf + 55, 0x00, 16);
    buf[71] = ilitek_tddi_v3_checksum(buf, 71);
}

static void set5bContact(uint8_t buf[72], unsigned slot, uint16_t x, uint16_t y, uint8_t p) {
    uint8_t *dst = buf + 4u + slot * 5u;
    dst[0] = (uint8_t)(x >> 8);
    dst[1] = (uint8_t)(x & 0xFFu);
    dst[2] = (uint8_t)(y >> 8);
    dst[3] = (uint8_t)(y & 0xFFu);
    dst[4] = p;
    buf[71] = ilitek_tddi_v3_checksum(buf, 71);
}

static void make5aPacket(uint8_t buf[43]) {
    memset(buf, 0xFF, 43);
    buf[0] = kIlitekDemoId5A;
    buf[41] = 0x00;
    buf[42] = ilitek_tddi_v3_checksum(buf, 42);
}

static void set5aContact(uint8_t buf[43], unsigned slot, uint16_t x, uint16_t y, uint8_t p) {
    uint8_t *dst = buf + 1u + slot * 4u;
    dst[0] = (uint8_t)(((x >> 4) & 0xF0u) | ((y >> 8) & 0x0Fu));
    dst[1] = (uint8_t)(x & 0xFFu);
    dst[2] = (uint8_t)(y & 0xFFu);
    dst[3] = p;
    buf[42] = ilitek_tddi_v3_checksum(buf, 42);
}

static void assertNoSharedZeroContactId(const IlitekHidReport &rep) {
    for (unsigned i = 0u; i < kIlitekMaxPoints; ++i) {
        assert(rep.slots[i].contactId != 0u);
        for (unsigned j = i + 1u; j < kIlitekMaxPoints; ++j) {
            assert(rep.slots[i].contactId != rep.slots[j].contactId);
        }
    }
}

int main() {
    // 1. Default CPDAY11 config & HID report sizes.
    IlitekPanelConfig cfg;
    ilitek_panel_config_default(&cfg);
    assert(cfg.displayWidth == 720u && cfg.displayHeight == 1158u);
    assert(cfg.rawMaxX == 719u && cfg.rawMaxY == 1157u);
    assert(cfg.maxPoints == 10u && cfg.transXy == 1u);
    assert(sizeof(IlitekHidReport) == 62u);
    assert(sizeof(IlitekHidButtonReport) == 2u);
    assert(ilitek_norm_coord(0u, 720u) == 0u);
    assert(ilitek_norm_coord(719u, 720u) == 32767u);
    assert(ilitek_norm_coord(1157u, 1158u) == 32767u);

    // 2. Idle, ignored, short, and bad checksum rejection.
    uint8_t pkt[72];
    IlitekTouchFrame frame;
    memset(pkt, 0, sizeof(pkt));
    assert(ilitek_decode_packet(pkt, sizeof(pkt), &cfg, &frame) == kIlitekPktIdle);
    pkt[0] = 0x99u;
    assert(ilitek_decode_packet(pkt, sizeof(pkt), &cfg, &frame) == kIlitekPktIgnored);
    make5bPacket(pkt);
    assert(ilitek_decode_packet(pkt, 71u, &cfg, &frame) == kIlitekPktBadLen);
    pkt[71] ^= 0x01u;
    assert(ilitek_decode_packet(pkt, 72u, &cfg, &frame) == kIlitekPktBadCsum);

    // 3. Valid 0x5B multi-touch packet (slots 0, 3, 9 + out-of-bounds slot 5 ignored).
    make5bPacket(pkt);
    set5bContact(pkt, 0, 0, 0, 50);
    set5bContact(pkt, 3, 360, 579, 80);
    set5bContact(pkt, 5, 900, 100, 40);
    set5bContact(pkt, 9, 719, 1157, 100);
    assert(ilitek_decode_packet(pkt, 72u, &cfg, &frame) == kIlitekPktOk);
    assert(frame.activeCount == 3u);
    assert(frame.activeMask == ((1u << 0) | (1u << 3) | (1u << 9)));

    // 4. Tracker down -> move + partial lift -> all-lift -> idle no-op.
    IlitekContactTracker tr;
    ilitek_tracker_reset(&tr);
    IlitekHidReport rep;
    assert(ilitek_tracker_update(&tr, &frame, &rep) == 1);
    assert(rep.reportId == kIlitekHidReportId && rep.contactCount == 3u);
    assertNoSharedZeroContactId(rep);
    assert(rep.slots[0].contactId == 1u && rep.slots[0].flags == kHidFlagDown && rep.slots[0].x == 0u);
    assert(rep.slots[1].contactId == 4u && rep.slots[1].flags == kHidFlagDown);
    assert(rep.slots[1].x == ilitek_norm_coord(360u, 720u));
    assert(rep.slots[2].contactId == 10u && rep.slots[2].flags == kHidFlagDown &&
           rep.slots[2].x == 32767u && rep.slots[2].y == 32767u);

    // Lift slot 0 & 9, keep slot 3 moving to (400, 600).
    // Lifts must carry Touch Valid=1 (kHidFlagLift = 0x02), never palm (0x00).
    make5bPacket(pkt);
    set5bContact(pkt, 3, 400, 600, 82);
    assert(ilitek_decode_packet(pkt, 72u, &cfg, &frame) == kIlitekPktOk);
    assert(ilitek_tracker_update(&tr, &frame, &rep) == 1);
    assert(rep.contactCount == 3u);
    assertNoSharedZeroContactId(rep);
    assert(rep.slots[0].contactId == 1u && rep.slots[0].flags == kHidFlagLift && rep.slots[0].x == 0u);
    assert(rep.slots[1].contactId == 10u && rep.slots[1].flags == kHidFlagLift &&
           rep.slots[1].x == 32767u && rep.slots[1].y == 32767u);
    assert(rep.slots[2].contactId == 4u && rep.slots[2].flags == kHidFlagDown &&
           rep.slots[2].x == ilitek_norm_coord(400u, 720u) &&
           rep.slots[2].y == ilitek_norm_coord(600u, 1158u));

    // Error release lifts remaining slot 3 cleanly with Touch Valid=1.
    assert(ilitek_tracker_release_all(&tr, &rep) == 1);
    assert(rep.contactCount == 1u && rep.slots[0].contactId == 4u && rep.slots[0].flags == kHidFlagLift);
    assertNoSharedZeroContactId(rep);
    assert(ilitek_tracker_release_all(&tr, &rep) == 0);

    // Idle packet after all-lifted produces no duplicate report.
    make5bPacket(pkt);
    assert(ilitek_decode_packet(pkt, 72u, &cfg, &frame) == kIlitekPktOk);
    assert(ilitek_tracker_update(&tr, &frame, &rep) == 0);

    // 5. 0x5A 43-byte fallback with trans_xy=0 scaling.
    uint8_t tpReply[16] = {0};
    tpReply[0] = kIlitekCmdGetTpRes;
    tpReply[3] = 0xFFu; tpReply[4] = 0x07u;
    tpReply[5] = 0xFFu; tpReply[6] = 0x07u;
    tpReply[9] = 10u;
    assert(ilitek_parse_tp_info(tpReply, &cfg) == 1);
    uint8_t pkt5a[43];
    make5aPacket(pkt5a);
    set5aContact(pkt5a, 0, 0, 0, 10);
    set5aContact(pkt5a, 1, 1024, 1024, 20);
    set5aContact(pkt5a, 2, 2047, 2047, 30);
    assert(ilitek_decode_packet(pkt5a, sizeof(pkt5a), &cfg, &frame) == kIlitekPktOk);
    assert(frame.activeCount == 3u && frame.slots[1].x == 360u && frame.slots[1].y == 579u);

    // 6. Descriptor checks: zero Feature (0xB1), includes Touch Valid (0x09 0x47)
    //    and Consumer Control (0x05 0x0C 0x09 0x01) + Report ID 2 (0x85 0x02).
    bool hasTouchValid = false, hasConsumer = false, hasRep2 = false;
    for (size_t i = 0; i < sizeof(kIlitekHidReportDescriptor); ++i) {
        assert(kIlitekHidReportDescriptor[i] != 0xB1u);
        if (i + 1 < sizeof(kIlitekHidReportDescriptor) &&
            kIlitekHidReportDescriptor[i] == 0x09u && kIlitekHidReportDescriptor[i + 1] == 0x47u) {
            hasTouchValid = true;
        }
        if (i + 3 < sizeof(kIlitekHidReportDescriptor) &&
            kIlitekHidReportDescriptor[i] == 0x05u && kIlitekHidReportDescriptor[i + 1] == 0x0Cu &&
            kIlitekHidReportDescriptor[i + 2] == 0x09u && kIlitekHidReportDescriptor[i + 3] == 0x01u) {
            hasConsumer = true;
        }
        if (i + 1 < sizeof(kIlitekHidReportDescriptor) &&
            kIlitekHidReportDescriptor[i] == 0x85u && kIlitekHidReportDescriptor[i + 1] == kIlitekHidButtonReportId) {
            hasRep2 = true;
        }
    }
    assert(hasTouchValid && hasConsumer && hasRep2);

    // 7. Physical button debouncer: stuck-low boot guard + 2-tick debounce.
    IlitekButtonDebouncer db;
    ilitek_button_debouncer_reset(&db);
    IlitekHidButtonReport btnRep = {};
    // Bit 0 stuck low at boot while bit 1..3 released: bit 0 must NOT fire.
    assert(ilitek_button_debouncer_update(&db, 0x01u, 0x0Fu, &btnRep) == 0);
    assert(ilitek_button_debouncer_update(&db, 0x01u, 0x0Fu, &btnRep) == 0);
    // Bit 1 (Power) pressed for 1 tick (not debounced yet), then 2nd tick -> emits!
    assert(ilitek_button_debouncer_update(&db, 0x03u, 0x0Fu, &btnRep) == 0);
    assert(ilitek_button_debouncer_update(&db, 0x03u, 0x0Fu, &btnRep) == 1);
    assert(btnRep.reportId == kIlitekHidButtonReportId && btnRep.buttons == 0x02u);
    // Release both bit 0 and bit 1: bit 0 now arms, bit 1 releases after 2 ticks.
    assert(ilitek_button_debouncer_update(&db, 0x00u, 0x0Fu, &btnRep) == 0);
    assert(ilitek_button_debouncer_update(&db, 0x00u, 0x0Fu, &btnRep) == 1);
    assert(btnRep.buttons == 0x00u);
    // Now bit 0 (Action Key -> Home) pressed for 2 ticks -> fires!
    assert(ilitek_button_debouncer_update(&db, 0x01u, 0x0Fu, &btnRep) == 0);
    assert(ilitek_button_debouncer_update(&db, 0x01u, 0x0Fu, &btnRep) == 1);
    assert(btnRep.buttons == 0x01u);

    // 7b. Per-bit debounce immunity + transient PMIC/pwrap !validMask dropout guard.
    ilitek_button_debouncer_reset(&db);
    // Arm all 4 bits by observing all released.
    assert(ilitek_button_debouncer_update(&db, 0x00u, 0x0Fu, &btnRep) == 0);
    // Hold Power (bit 1) for 2 ticks -> emits 0x02.
    assert(ilitek_button_debouncer_update(&db, kIlitekBtnPowerBit, 0x0Fu, &btnRep) == 0);
    assert(ilitek_button_debouncer_update(&db, kIlitekBtnPowerBit, 0x0Fu, &btnRep) == 1);
    assert(btnRep.buttons == kIlitekBtnPowerBit);
    // Simulate 5 transient PMIC read failures (validMask drops Power & VolDown bits 1,3):
    // debouncer MUST preserve Power held with zero phantom release!
    for (unsigned t = 0u; t < 5u; ++t) {
        assert(ilitek_button_debouncer_update(&db, 0x00u, kIlitekBtnHomeBit | kIlitekBtnVolUpBit, &btnRep) == 0);
        assert(db.reportedMask == kIlitekBtnPowerBit);
    }
    // Cross-key 1-tick VolUp bounce while Power stays held must NOT disturb Power!
    assert(ilitek_button_debouncer_update(&db, kIlitekBtnPowerBit | kIlitekBtnVolUpBit, 0x0Fu, &btnRep) == 0);
    assert(ilitek_button_debouncer_update(&db, kIlitekBtnPowerBit, 0x0Fu, &btnRep) == 0);
    assert(db.reportedMask == kIlitekBtnPowerBit);
    // Sustained 2-tick VolUp press while Power stays held -> emits simultaneous Power|VolUp (0x06)!
    assert(ilitek_button_debouncer_update(&db, kIlitekBtnPowerBit | kIlitekBtnVolUpBit, 0x0Fu, &btnRep) == 0);
    assert(ilitek_button_debouncer_update(&db, kIlitekBtnPowerBit | kIlitekBtnVolUpBit, 0x0Fu, &btnRep) == 1);
    assert(btnRep.buttons == (kIlitekBtnPowerBit | kIlitekBtnVolUpBit));
    // Sustained dead PMIC (>= 16 consecutive invalid ticks + 2 debounce ticks) fail-safe releases Power
    // while keeping valid VolUp intact!
    int sawFailSafe = 0;
    for (unsigned t = 0u; t < 20u; ++t) {
        if (ilitek_button_debouncer_update(&db, kIlitekBtnVolUpBit, kIlitekBtnHomeBit | kIlitekBtnVolUpBit, &btnRep)) {
            assert(btnRep.buttons == kIlitekBtnVolUpBit);
            sawFailSafe = 1;
            break;
        }
    }
    assert(sawFailSafe == 1);

    // 7c. Single-key long-press Power -> Slide-to-Power-Off chord state machine (21H461 home-button-type=2).
    IlitekPowerLongChord plc;
    ilitek_power_long_init(&plc, kIlitekPowerLongDefaultTriggerMs);
    uint64_t tUs = 1000000ULL;
    // Short tap (200 ms < 850 ms): 100% raw pass-through, zero chords.
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs, &btnRep) == 1);
    assert(btnRep.buttons == kIlitekBtnPowerBit);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 200000ULL, &btnRep) == 0);
    assert(ilitek_power_long_update(&plc, 0u, tUs + 210000ULL, &btnRep) == 1);
    assert(btnRep.buttons == 0u && plc.triggerCount == 0u);

    // Native Power + VolUp chord (both held 1.5 s): blocked=1, 100% raw pass-through, zero synthetic chord.
    tUs = 2000000ULL;
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs, &btnRep) == 1);
    assert(btnRep.buttons == kIlitekBtnPowerBit);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit | kIlitekBtnVolUpBit, tUs + 50000ULL, &btnRep) == 1);
    assert(btnRep.buttons == (kIlitekBtnPowerBit | kIlitekBtnVolUpBit) && plc.blocked == 1u);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit | kIlitekBtnVolUpBit, tUs + 1500000ULL, &btnRep) == 0);
    // Releasing VolUp while still holding Power stays blocked until Power is also released.
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 1600000ULL, &btnRep) == 1);
    assert(btnRep.buttons == kIlitekBtnPowerBit && plc.blocked == 1u);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 3000000ULL, &btnRep) == 0);
    assert(plc.triggerCount == 0u);
    assert(ilitek_power_long_update(&plc, 0u, tUs + 3100000ULL, &btnRep) == 1);
    assert(btnRep.buttons == 0u && plc.blocked == 0u);

    // Single-key long-press Power (held 2.6 s):
    //   0..849 ms: Power down (0x02)
    //   850..909 ms: clean release gap (0x00)
    //   910..2159 ms: simultaneous Power|VolDown (0x0A, 1250 ms > 1100 ms LockVolumeButtons-Shutdown)
    //   2160 ms: clean release (0x00) into Done state until physical release
    tUs = 10000000ULL;
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs, &btnRep) == 1);
    assert(btnRep.buttons == kIlitekBtnPowerBit && plc.state == kIlitekPwrLongHolding);
    // Backward clock resilience (must not underflow).
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs - 1000ULL, &btnRep) == 0);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 840000ULL, &btnRep) == 0);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 850000ULL, &btnRep) == 1);
    assert(btnRep.buttons == 0u && plc.state == kIlitekPwrLongGap);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 900000ULL, &btnRep) == 0);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 910000ULL, &btnRep) == 1);
    assert(btnRep.buttons == (kIlitekBtnPowerBit | kIlitekBtnVolDownBit));
    assert(plc.state == kIlitekPwrLongChord && plc.triggerCount == 1u);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 2150000ULL, &btnRep) == 0);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 2160000ULL, &btnRep) == 1);
    assert(btnRep.buttons == 0u && plc.state == kIlitekPwrLongDone);
    // Holding Power longer stays cleanly silent (no second trigger, no re-lock).
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 4000000ULL, &btnRep) == 0);
    // Physical release resets cleanly to Idle with no extra HID event.
    assert(ilitek_power_long_update(&plc, 0u, tUs + 4100000ULL, &btnRep) == 0);
    assert(plc.state == kIlitekPwrLongIdle);

    // Early physical Power release mid-chord (t = 1200 ms): chord MUST stay latched
    // for the full 1250 ms (> 1100 ms) so iPad never takes an accidental screenshot!
    tUs = 20000000ULL;
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs, &btnRep) == 1);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 850000ULL, &btnRep) == 1);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 910000ULL, &btnRep) == 1);
    assert(btnRep.buttons == (kIlitekBtnPowerBit | kIlitekBtnVolDownBit));
    // User lets go at t + 1200 ms: MUST stay 0x0A until t + 2160 ms!
    assert(ilitek_power_long_update(&plc, 0u, tUs + 1200000ULL, &btnRep) == 0);
    assert(plc.outputMask == (kIlitekBtnPowerBit | kIlitekBtnVolDownBit));
    assert(ilitek_power_long_update(&plc, 0u, tUs + 2160000ULL, &btnRep) == 1);
    assert(btnRep.buttons == 0u && plc.state == kIlitekPwrLongIdle && plc.triggerCount == 2u);

    // Release during Gap (t = 880 ms) cleanly aborts with no chord emitted.
    tUs = 30000000ULL;
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs, &btnRep) == 1);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 850000ULL, &btnRep) == 1);
    assert(btnRep.buttons == 0u && plc.state == kIlitekPwrLongGap);
    assert(ilitek_power_long_update(&plc, 0u, tUs + 880000ULL, &btnRep) == 0);
    assert(plc.state == kIlitekPwrLongIdle && plc.triggerCount == 2u);

    // Disabled mode (triggerMs == 0): 100% raw pass-through even after 5 s hold.
    ilitek_power_long_init(&plc, 0u);
    tUs = 40000000ULL;
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs, &btnRep) == 1);
    assert(btnRep.buttons == kIlitekBtnPowerBit);
    assert(ilitek_power_long_update(&plc, kIlitekBtnPowerBit, tUs + 5000000ULL, &btnRep) == 0);
    assert(ilitek_power_long_update(&plc, 0u, tUs + 5100000ULL, &btnRep) == 1);
    assert(btnRep.buttons == 0u && plc.triggerCount == 0u);

    // 8. MT6789 MMIO: pinmux/IOCFG, unconditional 400 kHz timing (even with non-zero POR TIMING),
    //    EINT9 latch, and physical button sampling.
    alignas(4) uint8_t fakeI2c[0x100] = {};
    alignas(4) uint8_t fakeDma[0x100] = {};
    alignas(4) uint8_t fakeTop[0x100] = {};
    alignas(4) uint8_t fakeInfra[0x100] = {};
    alignas(4) uint8_t fakeImp[0x1000] = {};
    alignas(4) uint8_t fakePio[0x500] = {};
    alignas(4) uint8_t fakeLm[0x200] = {};
    alignas(4) uint8_t fakeBl[0x100] = {};
    alignas(4) uint8_t fakeRt[0x200] = {};
    alignas(4) uint8_t fakeEint[0x800] = {};
    alignas(4) uint8_t fakeKp[0x100] = {};
    mtk_i2c_v3::Controller ctrl;
    ctrl.i2c = fakeI2c;
    ctrl.dma = fakeDma;
    ctrl.topckgen = fakeTop;
    ctrl.infraAo = fakeInfra;
    ctrl.impWrap = fakeImp;
    ctrl.pio = fakePio;
    ctrl.iocfgLm = fakeLm;
    ctrl.iocfgBl = fakeBl;
    ctrl.iocfgRt = fakeRt;
    ctrl.eint = fakeEint;
    ctrl.keypad = fakeKp;
    ctrl.delayUs = fakeDelayUs;
    ctrl.nowUs = fakeNowUs;

    ctrl.configurePins();
    assert(mtk_i2c_v3::read32(fakePio, mtk_i2c_v3::kPioMode16Set) == 0x00001100u);
    assert(mtk_i2c_v3::read32(fakePio, mtk_i2c_v3::kPioMode16Clr) == 0x0000FF00u);
    assert(mtk_i2c_v3::read32(fakePio, mtk_i2c_v3::kPioDout4Set) == mtk_i2c_v3::kGpioTouchRstBit);
    assert(mtk_i2c_v3::read32(fakePio, mtk_i2c_v3::kPioDir4Set) == mtk_i2c_v3::kGpioTouchRstBit);
    assert(mtk_i2c_v3::read32(fakeLm, mtk_i2c_v3::kIocfgLmPu) == ((1u << 17) | (1u << 23)));
    assert(mtk_i2c_v3::read32(fakeRt, mtk_i2c_v3::kIocfgRtSmt9) == (1u << 15));
    assert(mtk_i2c_v3::read32(fakeBl, mtk_i2c_v3::kIocfgBlPu43) == (1u << 23));

    // ungateClocks() must force CLK_CFG_10 sel=0 (26 MHz XO, always on) + clear PDN_I2C
    // + trigger UPDATE1, and resetHw() must NOT touch OFFSET_DEBUGCTRL (0xE8).
    mtk_i2c_v3::write32(fakeTop, mtk_i2c_v3::kTopClkCfg10,
                        (2u << mtk_i2c_v3::kTopClkCfg10SelShft) | mtk_i2c_v3::kTopClkCfg10I2cPd);
    ctrl.ungateClocks();
    assert(ctrl.preClkCfg10 == ((2u << mtk_i2c_v3::kTopClkCfg10SelShft) | mtk_i2c_v3::kTopClkCfg10I2cPd));
    assert(mtk_i2c_v3::read32(fakeTop, mtk_i2c_v3::kTopClkCfg10Clr) ==
           ((mtk_i2c_v3::kTopClkCfg10SelMask << mtk_i2c_v3::kTopClkCfg10SelShft) | mtk_i2c_v3::kTopClkCfg10I2cPd));
    assert(mtk_i2c_v3::read32(fakeTop, mtk_i2c_v3::kTopClkCfgUpdate1) == mtk_i2c_v3::kTopClkUpd1I2cBit);

    // Simulate hardware clearing CLK_CFG_10[9:8] to sel=0 -> exact 26 MHz 393.9 kHz tuple!
    mtk_i2c_v3::write32(fakeTop, mtk_i2c_v3::kTopClkCfg10, 0u);
    mtk_i2c_v3::write16(fakeI2c, mtk_i2c_v3::kRegTiming, 0x0003u);
    ctrl.captureTiming();
    assert(ctrl.savedTiming == 0x001Bu && ctrl.savedLtiming == 0x0025u &&
           ctrl.savedExtConf == 0x1301u && ctrl.savedSdaTiming == 0x100Au);

    // Verify resetHw() leaves OFFSET_DEBUGCTRL (0xE8) untouched (matching i2c-mt65xx.c).
    mtk_i2c_v3::write16(fakeI2c, mtk_i2c_v3::kRegDebugCtrl, 0x00A5u);
    ctrl.resetHw();
    assert(mtk_i2c_v3::read16(fakeI2c, mtk_i2c_v3::kRegDebugCtrl) == 0x00A5u);
    assert(mtk_i2c_v3::read16(fakeI2c, mtk_i2c_v3::kRegTiming) == 0x001Bu);

    // Non-zero POR TIMING (0x0003) with sel=2 must still select 124.8 MHz 400 kHz tuple.
    mtk_i2c_v3::write32(fakeTop, mtk_i2c_v3::kTopClkCfg10, 2u << mtk_i2c_v3::kTopClkCfg10SelShft);
    ctrl.captureTiming();
    assert(ctrl.savedTiming == 0x0419u && ctrl.savedLtiming == 0x0123u &&
           ctrl.savedExtConf == 0x5801u && ctrl.savedSdaTiming == 0x100Au);

    // EINT9 latch setup must also clear EINT_DBNC_CLR (0x708, 0xFF << 8).
    ctrl.configureEint9Latch();
    assert(mtk_i2c_v3::read32(fakeEint, mtk_i2c_v3::kEintDbncClr9) == mtk_i2c_v3::kEint9DbncMask);
    assert(mtk_i2c_v3::read32(fakeEint, mtk_i2c_v3::kEintDomEn) == mtk_i2c_v3::kEint9Bit);
    assert(mtk_i2c_v3::read32(fakeEint, mtk_i2c_v3::kEintSensClr) == mtk_i2c_v3::kEint9Bit);
    assert(mtk_i2c_v3::read32(fakeEint, mtk_i2c_v3::kEintPolClr) == mtk_i2c_v3::kEint9Bit);
    mtk_i2c_v3::write32(fakeEint, mtk_i2c_v3::kEintSta, mtk_i2c_v3::kEint9Bit);
    assert(ctrl.consumeEint9Latch() == true);
    assert(mtk_i2c_v3::read32(fakeEint, mtk_i2c_v3::kEintAck) == mtk_i2c_v3::kEint9Bit);

    // Opt-in pulseTouchReset() toggles GPIO152 (DOUT4 CLR then SET) without touching bank 2 (GPIO85).
    mtk_i2c_v3::write32(fakePio, mtk_i2c_v3::kPioDout4Clr, 0u);
    mtk_i2c_v3::write32(fakePio, mtk_i2c_v3::kPioDout4Set, 0u);
    ctrl.pulseTouchReset();
    assert(mtk_i2c_v3::read32(fakePio, mtk_i2c_v3::kPioDout4Clr) == mtk_i2c_v3::kGpioTouchRstBit);
    assert(mtk_i2c_v3::read32(fakePio, mtk_i2c_v3::kPioDout4Set) == mtk_i2c_v3::kGpioTouchRstBit);

    // Diagnostic non-DMA PIO transfer: simulate W1C hardware setting TRANSAC_COMP
    // right as the poll deadline starts (after START is written).
    static volatile uint8_t *gPioFakeI2c = nullptr;
    gPioFakeI2c = fakeI2c;
    ctrl.nowUs = []() -> uint64_t {
        if (gPioFakeI2c) {
            mtk_i2c_v3::write16(gPioFakeI2c, mtk_i2c_v3::kRegIntrStat, mtk_i2c_v3::kIntrTransacComp);
        }
        return fakeNowUs();
    };
    mtk_i2c_v3::write16(fakeI2c, mtk_i2c_v3::kRegDataPort, 0x0029u);
    uint8_t pioBuf[1] = {0u};
    assert(ctrl.transferPio(kIlitekI2cAddr, true, pioBuf, 1u, 1000u) == 0);
    assert(pioBuf[0] == 0x29u);
    ctrl.nowUs = fakeNowUs;

    // Physical button raw sampling (Action Key pressed + VolUp released).
    mtk_i2c_v3::write32(fakePio, mtk_i2c_v3::kPioDin1, 0u);
    mtk_i2c_v3::write32(fakeKp, mtk_i2c_v3::kKpMem1, mtk_i2c_v3::kKpVolUpBit);
    uint8_t validMask = 0u;
    const uint8_t rawBtn = ctrl.sampleButtons(&validMask);
    assert(validMask == (mtk_i2c_v3::kBtnHomeBit | mtk_i2c_v3::kBtnVolUpBit));
    assert(rawBtn == mtk_i2c_v3::kBtnHomeBit);

    // Shared PMIC wrapper callback (mtk_pwrap_read16) overrides raw pwrap MMIO
    // so NativeIlitekTouch never touches SWINF2 directly when NativeMtkPwrap is linked.
    static uint16_t gMockPmicReg = 0u;
    static uint32_t gMockPmicCalls = 0u;
    gMockPmicReg = 0u;
    gMockPmicCalls = 0u;
    ctrl.pwrap = nullptr;
    ctrl.readPmic16 = [](uint16_t reg, uint16_t *outVal) -> bool {
        gMockPmicReg = reg;
        gMockPmicCalls++;
        // Active-low: Power pressed (bit 1 == 0), VolDown released (bit 3 == 1).
        *outVal = static_cast<uint16_t>(mtk_i2c_v3::kMt6358VolDownBit);
        return true;
    };
    validMask = 0u;
    const uint8_t rawBtnPmic = ctrl.sampleButtons(&validMask);
    assert(gMockPmicCalls == 1u && gMockPmicReg == mtk_i2c_v3::kMt6358TopStatus);
    assert(validMask == (mtk_i2c_v3::kBtnHomeBit | mtk_i2c_v3::kBtnVolUpBit |
                         mtk_i2c_v3::kBtnPowerBit | mtk_i2c_v3::kBtnVolDownBit));
    assert(rawBtnPmic == (mtk_i2c_v3::kBtnHomeBit | mtk_i2c_v3::kBtnPowerBit));
    ctrl.readPmic16 = nullptr;

    std::printf("PASS ilitek-protocol: 0x5B/0x5A, 0..32767 norm, TouchValid+uniqueIDs, Report1+2, debouncer, MT6789 pins/timing/EINT9/buttons+pwrap\n");
    return 0;
}
