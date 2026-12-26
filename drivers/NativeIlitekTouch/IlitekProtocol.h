// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure-C Ilitek IL79505A (TDDI v3) touch packet decoder, contact tracker, and
// USB HID Digitizer Touch Screen report descriptor for Coolpad CPDAY11
// (720x1158 portrait panel, I2C0 @ 0x41).
//
// Protocol facts verified against nura/mtk_g99-mainline
// drivers/input/touchscreen/ilitek_ts_i2c.c (ilitek,il79505a):
//   - Report 0x5B (72 B): [0]=0x5B, [1..3]=hdr, [4+i*5..+4]=X_be16,Y_be16,P
//     for i=0..9 (0xFF,0xFF,0xFF,0xFF = lifted), [71] = (uint8_t)(-sum(0..70))
//   - Report 0x5A (43 B): [0]=0x5A, [1+i*4..+3]=X12/Y12/P (0xFF,0xFF,0xFF =
//     lifted), [42] = (uint8_t)(-sum(0..41))
//   - Report 0x00: idle / empty frame (ignored, no state change)
//   - TP_INFO (0xF6 0x20 -> 0x20 -> 16 B), PANEL_INFO (0x29 -> 8 B)
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
namespace native_ilitek {
#endif

static const uint8_t kIlitekI2cAddr = 0x41u;
static const uint8_t kIlitekCmdPre = 0xF6u;
static const uint8_t kIlitekCmdGetTpRes = 0x20u;
static const uint8_t kIlitekCmdGetPanelInfo = 0x29u;

static const uint8_t kIlitekDemoId5A = 0x5Au;
static const uint8_t kIlitekDemoId5B = 0x5Bu;
static const size_t kIlitekDemoLen5A = 43u;
static const size_t kIlitekDemoLen5B = 72u;
static const unsigned kIlitekMaxPoints = 10u;

static const uint16_t kCpday11DisplayWidth = 720u;
static const uint16_t kCpday11DisplayHeight = 1158u;
static const uint8_t kIlitekHidReportId = 0x01u;

typedef enum IlitekPacketStatus {
    kIlitekPktOk = 0,
    kIlitekPktIdle = 1,
    kIlitekPktIgnored = 2,
    kIlitekPktBadLen = -1,
    kIlitekPktBadCsum = -2,
} IlitekPacketStatus;

typedef struct IlitekPanelConfig {
    uint16_t displayWidth;
    uint16_t displayHeight;
    uint16_t rawMinX;
    uint16_t rawMinY;
    uint16_t rawMaxX;
    uint16_t rawMaxY;
    uint8_t maxPoints;
    uint8_t transXy;
} IlitekPanelConfig;

typedef struct IlitekContact {
    uint8_t active;
    uint8_t id;        // 1..10 (1-based HID Contact Identifier)
    uint8_t pressure;
    uint8_t reserved;
    uint16_t x;        // 0..displayWidth-1
    uint16_t y;        // 0..displayHeight-1
} IlitekContact;

typedef struct IlitekTouchFrame {
    uint8_t reportId;  // 0x5B or 0x5A
    uint8_t activeCount;
    uint16_t activeMask;
    IlitekContact slots[10];
} IlitekTouchFrame;

// Packed USB HID input report (Report ID 1): 10 parallel finger slots + Contact Count.
// Each slot is 6 bytes: [flags: bit0=TipSwitch, bit1=InRange], [contactId: 1..10],
// [x_lo, x_hi], [y_lo, y_hi]. Total = 1 + 10*6 + 1 = 62 bytes.
typedef struct __attribute__((packed)) IlitekHidSlot {
    uint8_t flags;      // bit 0: Tip Switch, bit 1: In Range
    uint8_t contactId;  // 1..10
    uint16_t x;         // little-endian 0..719
    uint16_t y;         // little-endian 0..1157
} IlitekHidSlot;

typedef struct __attribute__((packed)) IlitekHidReport {
    uint8_t reportId;   // kIlitekHidReportId (1)
    IlitekHidSlot slots[10];
    uint8_t contactCount;
} IlitekHidReport;

typedef struct IlitekContactTracker {
    uint16_t prevActiveMask;
    uint16_t lastX[10];
    uint16_t lastY[10];
    uint32_t consecutiveErrors;
} IlitekContactTracker;

static inline void ilitek_panel_config_default(IlitekPanelConfig *cfg) {
    cfg->displayWidth = kCpday11DisplayWidth;
    cfg->displayHeight = kCpday11DisplayHeight;
    cfg->rawMinX = 0u;
    cfg->rawMinY = 0u;
    cfg->rawMaxX = kCpday11DisplayWidth - 1u;
    cfg->rawMaxY = kCpday11DisplayHeight - 1u;
    cfg->maxPoints = (uint8_t)kIlitekMaxPoints;
    cfg->transXy = 1u;
}

static inline void ilitek_tracker_reset(IlitekContactTracker *tr) {
    memset(tr, 0, sizeof(*tr));
}

static inline uint8_t ilitek_tddi_v3_checksum(const uint8_t *buf, size_t len) {
    uint32_t sum = 0u;
    for (size_t i = 0u; i < len; ++i) {
        sum += buf[i];
    }
    return (uint8_t)(0u - sum);
}

static inline uint16_t ilitek_get_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint16_t ilitek_get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

// Parse TP_INFO (0x20) 16-byte reply. Returns 1 on valid header, 0 otherwise.
static inline int ilitek_parse_tp_info(const uint8_t buf[16], IlitekPanelConfig *cfg) {
    if (!buf || !cfg || buf[0] != kIlitekCmdGetTpRes) {
        return 0;
    }
    const uint16_t maxX = ilitek_get_le16(buf + 3);
    const uint16_t maxY = ilitek_get_le16(buf + 5);
    const uint8_t maxTp = buf[9];
    if (maxX > 0u && maxY > 0u && buf[1] < maxX && buf[2] < maxY) {
        cfg->rawMinX = buf[1];
        cfg->rawMinY = buf[2];
        cfg->rawMaxX = maxX;
        cfg->rawMaxY = maxY;
        cfg->transXy = 0u;
    }
    if (maxTp > 0u && maxTp <= kIlitekMaxPoints) {
        cfg->maxPoints = maxTp;
    }
    return 1;
}

// Parse PANEL_INFO (0x29) 8-byte reply. When trans_xy != 0, firmware reports
// coordinates directly in pixel space [0..panelWidth-1] x [0..panelHeight-1].
static inline int ilitek_parse_panel_info(const uint8_t buf[8], IlitekPanelConfig *cfg) {
    if (!buf || !cfg || buf[0] != kIlitekCmdGetPanelInfo) {
        return 0;
    }
    const uint16_t panelW = ilitek_get_be16(buf + 1);
    const uint16_t panelH = ilitek_get_be16(buf + 3);
    const uint8_t transXy = buf[5];
    if (panelW > 0u && panelH > 0u && panelW <= 4096u && panelH <= 4096u) {
        cfg->displayWidth = panelW;
        cfg->displayHeight = panelH;
        if (transXy != 0u) {
            cfg->rawMinX = 0u;
            cfg->rawMinY = 0u;
            cfg->rawMaxX = (uint16_t)(panelW - 1u);
            cfg->rawMaxY = (uint16_t)(panelH - 1u);
            cfg->transXy = 1u;
        }
    }
    return 1;
}

static inline uint16_t ilitek_scale_axis(uint16_t raw, uint16_t rawMin, uint16_t rawMax,
                                         uint16_t displaySize) {
    if (displaySize <= 1u) {
        return 0u;
    }
    const uint16_t dispMax = (uint16_t)(displaySize - 1u);
    if (raw <= rawMin) {
        return 0u;
    }
    if (raw >= rawMax || rawMax <= rawMin) {
        return dispMax;
    }
    if (rawMin == 0u && rawMax == dispMax) {
        return raw;
    }
    const uint32_t span = (uint32_t)(rawMax - rawMin);
    const uint32_t num = (uint32_t)(raw - rawMin) * (uint32_t)dispMax + (span / 2u);
    const uint32_t scaled = num / span;
    return scaled > dispMax ? dispMax : (uint16_t)scaled;
}

static inline IlitekPacketStatus ilitek_decode_packet(const uint8_t *buf, size_t len,
                                                      const IlitekPanelConfig *cfg,
                                                      IlitekTouchFrame *out) {
    if (!buf || !cfg || !out || len == 0u) {
        return kIlitekPktBadLen;
    }
    if (buf[0] == 0x00u) {
        return kIlitekPktIdle;
    }
    size_t pktLen = 0u;
    if (buf[0] == kIlitekDemoId5B) {
        pktLen = kIlitekDemoLen5B;
    } else if (buf[0] == kIlitekDemoId5A) {
        pktLen = kIlitekDemoLen5A;
    } else {
        return kIlitekPktIgnored;
    }
    if (len < pktLen) {
        return kIlitekPktBadLen;
    }
    if (ilitek_tddi_v3_checksum(buf, pktLen - 1u) != buf[pktLen - 1u]) {
        return kIlitekPktBadCsum;
    }

    memset(out, 0, sizeof(*out));
    out->reportId = buf[0];
    const unsigned maxPts = (cfg->maxPoints > 0u && cfg->maxPoints <= kIlitekMaxPoints)
                                ? (unsigned)cfg->maxPoints
                                : kIlitekMaxPoints;

    if (buf[0] == kIlitekDemoId5B) {
        for (unsigned i = 0u; i < maxPts && (4u + i * 5u + 4u) < pktLen; ++i) {
            const uint8_t *p = buf + 4u + i * 5u;
            if (p[0] == 0xFFu && p[1] == 0xFFu && p[2] == 0xFFu && p[3] == 0xFFu) {
                continue;
            }
            const uint16_t rawX = ilitek_get_be16(p);
            const uint16_t rawY = ilitek_get_be16(p + 2);
            if (rawX < cfg->rawMinX || rawX > cfg->rawMaxX ||
                rawY < cfg->rawMinY || rawY > cfg->rawMaxY) {
                continue;
            }
            out->slots[i].active = 1u;
            out->slots[i].id = (uint8_t)(i + 1u);
            out->slots[i].pressure = p[4];
            out->slots[i].x = ilitek_scale_axis(rawX, cfg->rawMinX, cfg->rawMaxX, cfg->displayWidth);
            out->slots[i].y = ilitek_scale_axis(rawY, cfg->rawMinY, cfg->rawMaxY, cfg->displayHeight);
            out->activeMask |= (uint16_t)(1u << i);
            out->activeCount++;
        }
    } else {
        for (unsigned i = 0u; i < maxPts && (1u + i * 4u + 3u) < pktLen; ++i) {
            const uint8_t *p = buf + 1u + i * 4u;
            if (p[0] == 0xFFu && p[1] == 0xFFu && p[2] == 0xFFu) {
                continue;
            }
            const uint16_t rawX = (uint16_t)(((uint16_t)(p[0] & 0xF0u) << 4) | (uint16_t)p[1]);
            const uint16_t rawY = (uint16_t)(((uint16_t)(p[0] & 0x0Fu) << 8) | (uint16_t)p[2]);
            if (rawX < cfg->rawMinX || rawX > cfg->rawMaxX ||
                rawY < cfg->rawMinY || rawY > cfg->rawMaxY) {
                continue;
            }
            out->slots[i].active = 1u;
            out->slots[i].id = (uint8_t)(i + 1u);
            out->slots[i].pressure = p[3];
            out->slots[i].x = ilitek_scale_axis(rawX, cfg->rawMinX, cfg->rawMaxX, cfg->displayWidth);
            out->slots[i].y = ilitek_scale_axis(rawY, cfg->rawMinY, cfg->rawMaxY, cfg->displayHeight);
            out->activeMask |= (uint16_t)(1u << i);
            out->activeCount++;
        }
    }
    return kIlitekPktOk;
}

// Build a parallel multi-touch HID input report from a decoded frame.
// Returns 1 if a report should be emitted (any active contact OR a lift
// transition from previously-active contacts), 0 if idle->idle no-op.
static inline int ilitek_tracker_update(IlitekContactTracker *tr,
                                        const IlitekTouchFrame *frame,
                                        IlitekHidReport *report) {
    if (!tr || !frame || !report) {
        return 0;
    }
    tr->consecutiveErrors = 0u;
    const uint16_t curMask = frame->activeMask;
    const uint16_t prevMask = tr->prevActiveMask;
    if (curMask == 0u && prevMask == 0u) {
        return 0;
    }

    memset(report, 0, sizeof(*report));
    report->reportId = kIlitekHidReportId;
    uint8_t count = 0u;
    // Emit every active slot (Tip=1, InRange=1) AND every just-lifted slot
    // (Tip=0, InRange=0 with its last coordinates) so IOHIDEventDriver sees
    // explicit lift transitions without ghost fingers.
    for (unsigned i = 0u; i < kIlitekMaxPoints; ++i) {
        const uint16_t bit = (uint16_t)(1u << i);
        if (curMask & bit) {
            report->slots[count].flags = 0x03u;  // Tip Switch | In Range
            report->slots[count].contactId = (uint8_t)(i + 1u);
            report->slots[count].x = frame->slots[i].x;
            report->slots[count].y = frame->slots[i].y;
            tr->lastX[i] = frame->slots[i].x;
            tr->lastY[i] = frame->slots[i].y;
            count++;
        } else if (prevMask & bit) {
            report->slots[count].flags = 0x00u;  // Lifted (Tip=0, InRange=0)
            report->slots[count].contactId = (uint8_t)(i + 1u);
            report->slots[count].x = tr->lastX[i];
            report->slots[count].y = tr->lastY[i];
            count++;
        }
    }
    report->contactCount = count;
    tr->prevActiveMask = curMask;
    return count > 0u ? 1 : 0;
}

// Emit an explicit all-lifted report if any contact is currently held down
// (used on stop() or consecutive I2C errors so touches never stick).
static inline int ilitek_tracker_release_all(IlitekContactTracker *tr,
                                             IlitekHidReport *report) {
    if (!tr || !report || tr->prevActiveMask == 0u) {
        return 0;
    }
    IlitekTouchFrame empty;
    memset(&empty, 0, sizeof(empty));
    empty.reportId = kIlitekDemoId5B;
    return ilitek_tracker_update(tr, &empty, report);
}

// Single-finger logical collection macro for the 10-slot parallel Touch Screen
// USB HID Report Descriptor (720x1158 logical coordinates: X=0..719, Y=0..1157).
#define ILITEK_HID_FINGER_COLLECTION \
    0x05u, 0x0Du,             /* Usage Page (Digitizers) */ \
    0x09u, 0x22u,             /* Usage (Finger) */ \
    0xA1u, 0x02u,             /* Collection (Logical) */ \
      0x09u, 0x42u,           /*   Usage (Tip Switch) */ \
      0x09u, 0x32u,           /*   Usage (In Range) */ \
      0x15u, 0x00u,           /*   Logical Minimum (0) */ \
      0x25u, 0x01u,           /*   Logical Maximum (1) */ \
      0x75u, 0x01u,           /*   Report Size (1) */ \
      0x95u, 0x02u,           /*   Report Count (2) */ \
      0x81u, 0x02u,           /*   Input (Data, Var, Abs) */ \
      0x75u, 0x06u,           /*   Report Size (6) - padding */ \
      0x95u, 0x01u,           /*   Report Count (1) */ \
      0x81u, 0x03u,           /*   Input (Const, Var, Abs) */ \
      0x09u, 0x51u,           /*   Usage (Contact Identifier) */ \
      0x25u, 0x0Au,           /*   Logical Maximum (10) */ \
      0x75u, 0x08u,           /*   Report Size (8) */ \
      0x95u, 0x01u,           /*   Report Count (1) */ \
      0x81u, 0x02u,           /*   Input (Data, Var, Abs) */ \
      0x05u, 0x01u,           /*   Usage Page (Generic Desktop) */ \
      0x09u, 0x30u,           /*   Usage (X) */ \
      0x15u, 0x00u,           /*   Logical Minimum (0) */ \
      0x26u, 0xCFu, 0x02u,    /*   Logical Maximum (719 = 0x02CF) */ \
      0x75u, 0x10u,           /*   Report Size (16) */ \
      0x95u, 0x01u,           /*   Report Count (1) */ \
      0x81u, 0x02u,           /*   Input (Data, Var, Abs) */ \
      0x09u, 0x31u,           /*   Usage (Y) */ \
      0x26u, 0x85u, 0x04u,    /*   Logical Maximum (1157 = 0x0485) */ \
      0x81u, 0x02u,           /*   Input (Data, Var, Abs) */ \
    0xC0u                     /* End Collection */

static const uint8_t kIlitekHidReportDescriptor[] = {
    0x05u, 0x0Du,             // Usage Page (Digitizers)
    0x09u, 0x04u,             // Usage (Touch Screen)
    0xA1u, 0x01u,             // Collection (Application)
      0x85u, kIlitekHidReportId, // Report ID (1)
      ILITEK_HID_FINGER_COLLECTION,
      ILITEK_HID_FINGER_COLLECTION,
      ILITEK_HID_FINGER_COLLECTION,
      ILITEK_HID_FINGER_COLLECTION,
      ILITEK_HID_FINGER_COLLECTION,
      ILITEK_HID_FINGER_COLLECTION,
      ILITEK_HID_FINGER_COLLECTION,
      ILITEK_HID_FINGER_COLLECTION,
      ILITEK_HID_FINGER_COLLECTION,
      ILITEK_HID_FINGER_COLLECTION,
      0x05u, 0x0Du,           // Usage Page (Digitizers)
      0x09u, 0x54u,           // Usage (Contact Count)
      0x15u, 0x00u,           // Logical Minimum (0)
      0x25u, 0x0Au,           // Logical Maximum (10)
      0x75u, 0x08u,           // Report Size (8)
      0x95u, 0x01u,           // Report Count (1)
      0x81u, 0x02u,           // Input (Data, Var, Abs)
      0x09u, 0x55u,           // Usage (Contact Count Maximum)
      0xB1u, 0x02u,           // Feature (Data, Var, Abs)
    0xC0u                     // End Collection
};

#ifdef __cplusplus
static_assert(sizeof(IlitekHidSlot) == 6u, "HID finger slot must be 6 bytes");
static_assert(sizeof(IlitekHidReport) == 62u, "HID touch report must be 62 bytes");
}  // namespace native_ilitek
#endif
