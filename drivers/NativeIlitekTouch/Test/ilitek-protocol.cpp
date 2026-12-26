// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host ASan/UBSan unit tests for IlitekProtocol.h (IL79505A TDDI v3 0x5B/0x5A
// packet decoding, two's-complement checksums, trans_xy scaling, 10-slot
// contact tracking, lift transitions, and error-release behavior).
#include "../IlitekProtocol.h"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace native_ilitek;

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

int main() {
    // 1. Default CPDAY11 config & HID report sizes.
    IlitekPanelConfig cfg;
    ilitek_panel_config_default(&cfg);
    assert(cfg.displayWidth == 720u && cfg.displayHeight == 1158u);
    assert(cfg.rawMaxX == 719u && cfg.rawMaxY == 1157u);
    assert(cfg.maxPoints == 10u && cfg.transXy == 1u);
    assert(sizeof(IlitekHidReport) == 62u);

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
    set5bContact(pkt, 5, 900, 100, 40);  // X > 719 rejected
    set5bContact(pkt, 9, 719, 1157, 100);
    assert(ilitek_decode_packet(pkt, 72u, &cfg, &frame) == kIlitekPktOk);
    assert(frame.reportId == kIlitekDemoId5B);
    assert(frame.activeCount == 3u);
    assert(frame.activeMask == ((1u << 0) | (1u << 3) | (1u << 9)));
    assert(frame.slots[0].id == 1u && frame.slots[0].x == 0u && frame.slots[0].y == 0u);
    assert(frame.slots[3].id == 4u && frame.slots[3].x == 360u && frame.slots[3].y == 579u);
    assert(frame.slots[9].id == 10u && frame.slots[9].x == 719u && frame.slots[9].y == 1157u);

    // 4. Tracker down -> move + partial lift -> all-lift -> idle no-op.
    IlitekContactTracker tr;
    ilitek_tracker_reset(&tr);
    IlitekHidReport rep;
    assert(ilitek_tracker_update(&tr, &frame, &rep) == 1);
    assert(rep.reportId == kIlitekHidReportId && rep.contactCount == 3u);
    assert(rep.slots[0].contactId == 1u && rep.slots[0].flags == 0x03u);
    assert(rep.slots[1].contactId == 4u && rep.slots[1].flags == 0x03u && rep.slots[1].x == 360u);
    assert(rep.slots[2].contactId == 10u && rep.slots[2].flags == 0x03u && rep.slots[2].y == 1157u);

    // Lift slot 0 & 9, keep slot 3 moving to (400, 600).
    make5bPacket(pkt);
    set5bContact(pkt, 3, 400, 600, 82);
    assert(ilitek_decode_packet(pkt, 72u, &cfg, &frame) == kIlitekPktOk);
    assert(ilitek_tracker_update(&tr, &frame, &rep) == 1);
    assert(rep.contactCount == 3u);
    assert(rep.slots[0].contactId == 1u && rep.slots[0].flags == 0x00u && rep.slots[0].x == 0u);
    assert(rep.slots[1].contactId == 4u && rep.slots[1].flags == 0x03u && rep.slots[1].x == 400u && rep.slots[1].y == 600u);
    assert(rep.slots[2].contactId == 10u && rep.slots[2].flags == 0x00u && rep.slots[2].x == 719u && rep.slots[2].y == 1157u);

    // Error release must lift remaining slot 3 cleanly, then second release is a no-op.
    assert(ilitek_tracker_release_all(&tr, &rep) == 1);
    assert(rep.contactCount == 1u && rep.slots[0].contactId == 4u && rep.slots[0].flags == 0x00u);
    assert(rep.slots[0].x == 400u && rep.slots[0].y == 600u);
    assert(ilitek_tracker_release_all(&tr, &rep) == 0);

    // Idle packet after all-lifted produces no duplicate report.
    make5bPacket(pkt);
    assert(ilitek_decode_packet(pkt, 72u, &cfg, &frame) == kIlitekPktOk);
    assert(frame.activeCount == 0u);
    assert(ilitek_tracker_update(&tr, &frame, &rep) == 0);

    // 5. 0x5A 43-byte fallback with trans_xy=0 scaling from [0..2047] -> 720x1158.
    uint8_t tpReply[16] = {0};
    tpReply[0] = kIlitekCmdGetTpRes;
    tpReply[3] = 0xFFu; tpReply[4] = 0x07u;  // rawMaxX = 2047
    tpReply[5] = 0xFFu; tpReply[6] = 0x07u;  // rawMaxY = 2047
    tpReply[9] = 10u;
    assert(ilitek_parse_tp_info(tpReply, &cfg) == 1);
    assert(cfg.transXy == 0u && cfg.rawMaxX == 2047u && cfg.rawMaxY == 2047u);

    uint8_t panelReply[8] = {kIlitekCmdGetPanelInfo, 0x02u, 0xD0u, 0x04u, 0x86u, 0x00u, 0, 0};
    assert(ilitek_parse_panel_info(panelReply, &cfg) == 1);
    assert(cfg.displayWidth == 720u && cfg.displayHeight == 1158u && cfg.transXy == 0u);

    uint8_t pkt5a[43];
    make5aPacket(pkt5a);
    set5aContact(pkt5a, 0, 0, 0, 10);
    set5aContact(pkt5a, 1, 1024, 1024, 20);
    set5aContact(pkt5a, 2, 2047, 2047, 30);
    assert(ilitek_decode_packet(pkt5a, sizeof(pkt5a), &cfg, &frame) == kIlitekPktOk);
    assert(frame.activeCount == 3u);
    assert(frame.slots[0].x == 0u && frame.slots[0].y == 0u);
    assert(frame.slots[1].x == 360u && frame.slots[1].y == 579u);
    assert(frame.slots[2].x == 719u && frame.slots[2].y == 1157u);

    // 6. PANEL_INFO with trans_xy=1 switches back to 1:1 pixel coordinates.
    panelReply[5] = 1u;
    assert(ilitek_parse_panel_info(panelReply, &cfg) == 1);
    assert(cfg.transXy == 1u && cfg.rawMaxX == 719u && cfg.rawMaxY == 1157u);

    std::printf("PASS ilitek-protocol: 0x5B(72B), 0x5A(43B), csum, trans_xy scaling, 10-slot tracker/lift/error-release\n");
    return 0;
}
