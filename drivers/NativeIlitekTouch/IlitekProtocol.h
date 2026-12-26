// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Pure-C Ilitek IL79505A (TDDI v3) touch packet decoder, contact tracker,
// physical button debouncer, and combined USB HID Digitizer Touch Screen +
// Consumer Control report descriptor for Coolpad CPDAY11 (720x1158 portrait
// panel, I2C0 @ 0x41, iPadOS 17.7.11 21H461).
//
// Protocol facts verified against nura/mtk_g99-mainline
// drivers/input/touchscreen/ilitek_ts_i2c.c (ilitek,il79505a):
//   - Report 0x5B (72 B): [0]=0x5B, [1..3]=hdr, [4+i*5..+4]=X_be16,Y_be16,P
//     for i=0..9 (0xFF,0xFF,0xFF,0xFF = lifted), [71] = (uint8_t)(-sum(0..70))
//   - Report 0x5A (43 B): [0]=0x5A, [1+i*4..+3]=X12/Y12/P (0xFF,0xFF,0xFF =
//     lifted), [42] = (uint8_t)(-sum(0..41))
//   - Report 0x00: idle / empty frame (ignored, no state change)
//   - TP_INFO (0xF6 0x20 -> 0x20 -> 16 B), PANEL_INFO (0x29 -> 8 B)
//
// iPadOS 17 (21H461) IOHIDEventDriver / backboardd HID contract:
//   - Report ID 1 (62 B): 10-finger Touch Screen (0x0D/0x04), normalized
//     0..32767 X/Y, Tip Switch (0x42) + Touch Valid/Confidence (0x47) +
//     In Range (0x32), unique non-zero Contact Identifier (1..10 active/lifted,
//     16..25 unused so unused slots never share contactId=0), Contact Count.
//   - Report ID 2 (2 B): Consumer Control (0x0C/0x01) matching 21H461's
//     Peppy Touch Display (Transport="FIFO", zero IOMatchDefer) and carrying
//     Home/Menu (0x40), Power (0x30), Vol+ (0xE9), Vol- (0xEA).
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
static const uint16_t kIlitekHidLogicalMax = 32767u;  // 0x7FFF normalized axis
static const uint8_t kIlitekHidReportId = 0x01u;
static const uint8_t kIlitekHidButtonReportId = 0x02u;

// Consumer Control Report ID 2 button bit positions.
static const uint8_t kIlitekBtnHomeBit    = 1u << 0;  // 0x0C:0x40 Menu/Home (GPIO43 Action Key)
static const uint8_t kIlitekBtnPowerBit   = 1u << 1;  // 0x0C:0x30 Power (MT6358 TOPSTATUS b1)
static const uint8_t kIlitekBtnVolUpBit   = 1u << 2;  // 0x0C:0xE9 Vol+ (KP_MEM1 b0)
static const uint8_t kIlitekBtnVolDownBit = 1u << 3;  // 0x0C:0xEA Vol- (MT6358 TOPSTATUS b3)
static const uint8_t kIlitekBtnAllMask    = 0x0Fu;

// Default timings for single-key long-press Power -> Slide-to-Power-Off chord on
// iPadOS 17 (21H461) under home-button-type=2 (verified against SpringBoard.framework):
//   - SBLockHardwareButton longPressTimeInterval = 0.4 s (singlePress fails > 0.4 s)
//   - SBLockHardwareButtonActions::performLongPressActions sends homeButtonType==2
//     unconditionally to Siri (silent no-op when Siri is unconfigured)
//   - SBCombinationHardwareButton ("LockVolumeButtons-Shutdown") triggers
//     presentPowerDownTransientOverlay on simultaneous Power+VolDown (or Power+VolUp)
//     held >= 1.1 s (maximumClickFormationDuration = 0.4 s, minimumPressDuration = 1.1 s).
static const uint32_t kIlitekPowerLongDefaultTriggerMs = 850u;   // > 400 ms Siri/singlePress cutoff
static const uint32_t kIlitekPowerLongMinTriggerMs     = 500u;
static const uint32_t kIlitekPowerLongMaxTriggerMs     = 3000u;
static const uint32_t kIlitekPowerLongGapMs            = 60u;    // clean release gap before chord
static const uint32_t kIlitekPowerLongChordHoldMs      = 1250u;  // > 1100 ms Shutdown minimumPressDuration
static const uint8_t  kIlitekBtnInvalidFailSafeTicks   = 16u;    // ~192 ms dead-source fail-safe release

// Per-finger flags in IlitekHidSlot.flags (Report ID 1).
// Touch Valid (0x47) MUST be 1 for every active or lifting finger so
// IOHIDEventDriver never downgrades a contact to a palm/hand.
static const uint8_t kHidFlagTipSwitch  = 1u << 0;  // Usage 0x42
static const uint8_t kHidFlagTouchValid = 1u << 1;  // Usage 0x47 (Confidence)
static const uint8_t kHidFlagInRange    = 1u << 2;  // Usage 0x32
static const uint8_t kHidFlagDown       = kHidFlagTipSwitch | kHidFlagTouchValid | kHidFlagInRange;
static const uint8_t kHidFlagLift       = kHidFlagTouchValid;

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
// Each slot is 6 bytes: [flags: b0=TipSwitch, b1=TouchValid, b2=InRange],
// [contactId: 1..10 active/lifted, 16..25 unused], [x_lo, x_hi (0..32767)],
// [y_lo, y_hi (0..32767)]. Total = 1 + 10*6 + 1 = 62 bytes.
typedef struct __attribute__((packed)) IlitekHidSlot {
    uint8_t flags;
    uint8_t contactId;
    uint16_t x;
    uint16_t y;
} IlitekHidSlot;

typedef struct __attribute__((packed)) IlitekHidReport {
    uint8_t reportId;   // kIlitekHidReportId (1)
    IlitekHidSlot slots[10];
    uint8_t contactCount;
} IlitekHidReport;

// Packed USB HID Consumer Control report (Report ID 2): 2 bytes.
// bits: b0=Menu/Home (0x40), b1=Power (0x30), b2=Vol+ (0xE9), b3=Vol- (0xEA).
typedef struct __attribute__((packed)) IlitekHidButtonReport {
    uint8_t reportId;   // kIlitekHidButtonReportId (2)
    uint8_t buttons;
} IlitekHidButtonReport;

typedef struct IlitekContactTracker {
    uint16_t prevActiveMask;
    uint16_t lastNormX[10];
    uint16_t lastNormY[10];
    uint32_t consecutiveErrors;
} IlitekContactTracker;

// Hardware button debouncer with boot stuck-low guard, independent per-bit
// debounce, and transient PMIC/pwrap dropout immunity:
//   - A button bit only arms once observed released (0) with valid=1 so a
//     floating/unmapped pin stuck low at boot never emits phantom presses.
//   - Each of the 4 buttons debounces independently (2 consecutive matching
//     valid samples = 24 ms @ 12 ms poll) so bounce on one key never disturbs
//     another held key (e.g. pressing Volume while holding Power).
//   - If a hardware source transiently returns valid=0 (e.g. a PWRAP retry),
//     the debouncer preserves the button's last reported state for up to
//     kIlitekBtnInvalidFailSafeTicks (~192 ms) instead of injecting a phantom
//     release mid-hold, and only fail-safe releases if the source stays dead.
typedef struct IlitekButtonDebouncer {
    uint8_t armedMask;
    uint8_t candidateMask;
    uint8_t reportedMask;
    uint8_t stableCount[4];
    uint8_t invalidCount[4];
} IlitekButtonDebouncer;

static inline void ilitek_button_debouncer_reset(IlitekButtonDebouncer *db) {
    memset(db, 0, sizeof(*db));
}

static inline int ilitek_button_debouncer_update(IlitekButtonDebouncer *db,
                                                 uint8_t rawPressed,
                                                 uint8_t validMask,
                                                 IlitekHidButtonReport *outReport) {
    if (!db || !outReport) {
        return 0;
    }
    const uint8_t known = (uint8_t)(validMask & kIlitekBtnAllMask);
    uint8_t nextReported = db->reportedMask;
    for (unsigned b = 0u; b < 4u; ++b) {
        const uint8_t bit = (uint8_t)(1u << b);
        uint8_t desired = (db->reportedMask & bit) ? 1u : 0u;
        if (known & bit) {
            db->invalidCount[b] = 0u;
            if ((rawPressed & bit) == 0u) {
                db->armedMask |= bit;
            }
            desired = ((rawPressed & bit) && (db->armedMask & bit)) ? 1u : 0u;
        } else {
            if (db->invalidCount[b] < 255u) {
                db->invalidCount[b]++;
            }
            if (db->invalidCount[b] >= kIlitekBtnInvalidFailSafeTicks) {
                desired = 0u;
            } else {
                // Transient unreadable tick: hold current state and reset bounce count.
                db->stableCount[b] = 0u;
                continue;
            }
        }
        const uint8_t cand = (db->candidateMask & bit) ? 1u : 0u;
        if (desired == cand) {
            if (db->stableCount[b] < 2u) {
                db->stableCount[b]++;
            }
        } else {
            if (desired) {
                db->candidateMask |= bit;
            } else {
                db->candidateMask = (uint8_t)(db->candidateMask & (uint8_t)(~bit));
            }
            db->stableCount[b] = 1u;
        }
        if (db->stableCount[b] >= 2u) {
            if (desired) {
                nextReported |= bit;
            } else {
                nextReported = (uint8_t)(nextReported & (uint8_t)(~bit));
            }
        }
    }
    if (nextReported != db->reportedMask) {
        db->reportedMask = nextReported;
        outReport->reportId = kIlitekHidButtonReportId;
        outReport->buttons = db->reportedMask;
        return 1;
    }
    return 0;
}

// Single-key long-press Power -> Slide-to-Power-Off chord synthesizer for
// iPadOS 17 (21H461) under home-button-type=2:
//   - Normal short Power taps (< triggerMs) pass through with zero latency.
//   - Native Power+VolUp / Power+VolDown chords (screenshots and native 1.1 s
//     Slide-to-Power-Off) immediately latch `blocked=1` until Power release so
//     they pass through 100% untouched.
//   - Holding ONLY Power continuously for `triggerMs` (default 850 ms, strictly
//     past SBLockHardwareButton's 400 ms longPress/singlePress cutoff so release
//     never locks the screen) emits a 60 ms release gap followed by a 1250 ms
//     simultaneous Power|VolDown (0x0A) hold, satisfying 21H461 SpringBoard's
//     LockVolumeButtons-Shutdown (minimumPressDuration=1.1 s, formation<=0.4 s)
//     to present "Slide to Power Off" without accidental screenshots or volume steps.
typedef enum IlitekPowerLongState {
    kIlitekPwrLongIdle    = 0,
    kIlitekPwrLongHolding = 1,
    kIlitekPwrLongGap     = 2,
    kIlitekPwrLongChord   = 3,
    kIlitekPwrLongDone    = 4,
} IlitekPowerLongState;

typedef struct IlitekPowerLongChord {
    uint32_t triggerMs;
    uint32_t gapMs;
    uint32_t chordHoldMs;
    uint8_t state;
    uint8_t blocked;
    uint8_t outputMask;
    uint8_t reserved;
    uint64_t stateStartUs;
    uint32_t triggerCount;
} IlitekPowerLongChord;

static inline void ilitek_power_long_init(IlitekPowerLongChord *plc, uint32_t triggerMs) {
    memset(plc, 0, sizeof(*plc));
    plc->triggerMs = triggerMs;
    plc->gapMs = kIlitekPowerLongGapMs;
    plc->chordHoldMs = kIlitekPowerLongChordHoldMs;
}

static inline int ilitek_power_long_update(IlitekPowerLongChord *plc,
                                           uint8_t physicalMask,
                                           uint64_t nowUs,
                                           IlitekHidButtonReport *outReport) {
    if (!plc || !outReport) {
        return 0;
    }
    const uint8_t phys = (uint8_t)(physicalMask & kIlitekBtnAllMask);
    const uint8_t pwrDown = (phys & kIlitekBtnPowerBit) ? 1u : 0u;
    const uint8_t otherMask = (uint8_t)(phys & (uint8_t)(~kIlitekBtnPowerBit & kIlitekBtnAllMask));
    const uint64_t elapsedUs = (nowUs >= plc->stateStartUs) ? (nowUs - plc->stateStartUs) : 0ULL;
    uint8_t nextMask = phys;

    if (plc->triggerMs == 0u) {
        plc->state = (uint8_t)kIlitekPwrLongIdle;
        plc->blocked = 0u;
        nextMask = phys;
    } else {
        switch (plc->state) {
        case kIlitekPwrLongIdle:
            if (!pwrDown) {
                plc->blocked = 0u;
                nextMask = phys;
            } else if (otherMask != 0u || plc->blocked != 0u) {
                plc->blocked = 1u;
                nextMask = phys;
            } else {
                plc->state = (uint8_t)kIlitekPwrLongHolding;
                plc->stateStartUs = nowUs;
                nextMask = phys;
            }
            break;

        case kIlitekPwrLongHolding:
            if (!pwrDown) {
                plc->state = (uint8_t)kIlitekPwrLongIdle;
                plc->blocked = 0u;
                nextMask = phys;
            } else if (otherMask != 0u) {
                plc->state = (uint8_t)kIlitekPwrLongIdle;
                plc->blocked = 1u;
                nextMask = phys;
            } else if (elapsedUs >= (uint64_t)plc->triggerMs * 1000ULL) {
                plc->state = (uint8_t)kIlitekPwrLongGap;
                plc->stateStartUs = nowUs;
                nextMask = 0u;
            } else {
                nextMask = phys;
            }
            break;

        case kIlitekPwrLongGap:
            if (!pwrDown) {
                plc->state = (uint8_t)kIlitekPwrLongIdle;
                plc->blocked = 0u;
                nextMask = phys;
            } else if (otherMask != 0u) {
                plc->state = (uint8_t)kIlitekPwrLongIdle;
                plc->blocked = 1u;
                nextMask = phys;
            } else if (elapsedUs >= (uint64_t)plc->gapMs * 1000ULL) {
                plc->state = (uint8_t)kIlitekPwrLongChord;
                plc->stateStartUs = nowUs;
                plc->triggerCount++;
                nextMask = (uint8_t)(kIlitekBtnPowerBit | kIlitekBtnVolDownBit);
            } else {
                nextMask = 0u;
            }
            break;

        case kIlitekPwrLongChord:
            if (elapsedUs < (uint64_t)plc->chordHoldMs * 1000ULL) {
                // Keep Power|VolDown latched past 1.1 s even if user releases Power
                // mid-chord, preventing accidental iPad screenshot on early release.
                nextMask = (uint8_t)(kIlitekBtnPowerBit | kIlitekBtnVolDownBit);
            } else if (pwrDown) {
                plc->state = (uint8_t)kIlitekPwrLongDone;
                nextMask = otherMask;
            } else {
                plc->state = (uint8_t)kIlitekPwrLongIdle;
                plc->blocked = 0u;
                nextMask = phys;
            }
            break;

        case kIlitekPwrLongDone:
        default:
            if (!pwrDown) {
                plc->state = (uint8_t)kIlitekPwrLongIdle;
                plc->blocked = 0u;
                nextMask = phys;
            } else {
                nextMask = otherMask;
            }
            break;
        }
    }

    if (nextMask != plc->outputMask) {
        plc->outputMask = nextMask;
        outReport->reportId = kIlitekHidButtonReportId;
        outReport->buttons = nextMask;
        return 1;
    }
    return 0;
}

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

// Parse PANEL_INFO (0x29) 8-byte reply. Keeps cfg->displayWidth/Height pinned
// to 720x1158 and updates only the raw coordinate bounds / transXy flag.
static inline int ilitek_parse_panel_info(const uint8_t buf[8], IlitekPanelConfig *cfg) {
    if (!buf || !cfg || buf[0] != kIlitekCmdGetPanelInfo) {
        return 0;
    }
    const uint16_t panelW = ilitek_get_be16(buf + 1);
    const uint16_t panelH = ilitek_get_be16(buf + 3);
    const uint8_t transXy = buf[5];
    if (panelW > 0u && panelH > 0u && panelW <= 4096u && panelH <= 4096u) {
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

// Normalize pixel coordinate [0..displaySize-1] into HID logical range [0..32767].
static inline uint16_t ilitek_norm_coord(uint16_t px, uint16_t displaySize) {
    if (displaySize <= 1u) {
        return 0u;
    }
    const uint32_t maxPx = (uint32_t)(displaySize - 1u);
    if ((uint32_t)px >= maxPx) {
        return kIlitekHidLogicalMax;
    }
    const uint32_t v = ((uint32_t)px * (uint32_t)kIlitekHidLogicalMax + (maxPx / 2u)) / maxPx;
    return v > kIlitekHidLogicalMax ? kIlitekHidLogicalMax : (uint16_t)v;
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

// Build a parallel multi-touch HID input report (Report ID 1) from a decoded frame.
// Returns 1 if a report should be emitted (any active contact OR a lift transition),
// 0 on idle->idle no-op.
// Guarantees:
//   - Normalized 0..32767 coordinates
//   - Touch Valid (0x47) = 1 on every active (0x07) and just-lifted (0x02) contact
//   - Zero shared contactId=0 across any of the 10 slots (unused slots get 16..25)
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

    // Emit lifted contacts first (Tip=0, TouchValid=1, InRange=0) at their last
    // normalized coordinates, then continuing/new active contacts (Tip=1, TouchValid=1,
    // InRange=1). Matches upstream UniXNU NativeHidInput.cpp order.
    for (unsigned i = 0u; i < kIlitekMaxPoints; ++i) {
        const uint16_t bit = (uint16_t)(1u << i);
        if ((prevMask & bit) && !(curMask & bit)) {
            report->slots[count].flags = kHidFlagLift;
            report->slots[count].contactId = (uint8_t)(i + 1u);
            report->slots[count].x = tr->lastNormX[i];
            report->slots[count].y = tr->lastNormY[i];
            count++;
        }
    }
    for (unsigned i = 0u; i < kIlitekMaxPoints && count < kIlitekMaxPoints; ++i) {
        const uint16_t bit = (uint16_t)(1u << i);
        if (curMask & bit) {
            const uint16_t nx = ilitek_norm_coord(frame->slots[i].x, kCpday11DisplayWidth);
            const uint16_t ny = ilitek_norm_coord(frame->slots[i].y, kCpday11DisplayHeight);
            report->slots[count].flags = kHidFlagDown;
            report->slots[count].contactId = (uint8_t)(i + 1u);
            report->slots[count].x = nx;
            report->slots[count].y = ny;
            tr->lastNormX[i] = nx;
            tr->lastNormY[i] = ny;
            count++;
        }
    }
    // Assign distinct non-zero Contact Identifiers (16..25) to all unused slots so
    // IOHIDEventDriver never observes colliding contactId=0 transducers.
    for (unsigned k = count; k < kIlitekMaxPoints; ++k) {
        report->slots[k].flags = 0x00u;
        report->slots[k].contactId = (uint8_t)(16u + k);
        report->slots[k].x = 0u;
        report->slots[k].y = 0u;
    }

    report->contactCount = count;
    tr->prevActiveMask = curMask;
    return count > 0u ? 1 : 0;
}

// Emit an explicit all-lifted report if any contact is currently held down.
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
// USB HID Report Descriptor (0..32767 normalized coordinates, Tip + Touch Valid + In Range).
#define ILITEK_HID_FINGER_COLLECTION \
    0x05u, 0x0Du,             /* Usage Page (Digitizers) */ \
    0x09u, 0x22u,             /* Usage (Finger) */ \
    0xA1u, 0x02u,             /* Collection (Logical) */ \
      0x09u, 0x42u,           /*   Usage (Tip Switch) */ \
      0x09u, 0x47u,           /*   Usage (Touch Valid / Confidence) */ \
      0x09u, 0x32u,           /*   Usage (In Range) */ \
      0x15u, 0x00u,           /*   Logical Minimum (0) */ \
      0x25u, 0x01u,           /*   Logical Maximum (1) */ \
      0x75u, 0x01u,           /*   Report Size (1) */ \
      0x95u, 0x03u,           /*   Report Count (3) */ \
      0x81u, 0x02u,           /*   Input (Data, Var, Abs) */ \
      0x75u, 0x05u,           /*   Report Size (5) - padding */ \
      0x95u, 0x01u,           /*   Report Count (1) */ \
      0x81u, 0x03u,           /*   Input (Const, Var, Abs) */ \
      0x09u, 0x51u,           /*   Usage (Contact Identifier) */ \
      0x15u, 0x00u,           /*   Logical Minimum (0) */ \
      0x26u, 0xFFu, 0x00u,    /*   Logical Maximum (255) */ \
      0x75u, 0x08u,           /*   Report Size (8) */ \
      0x95u, 0x01u,           /*   Report Count (1) */ \
      0x81u, 0x02u,           /*   Input (Data, Var, Abs) */ \
      0x05u, 0x01u,           /*   Usage Page (Generic Desktop) */ \
      0x09u, 0x30u,           /*   Usage (X) */ \
      0x15u, 0x00u,           /*   Logical Minimum (0) */ \
      0x26u, 0xFFu, 0x7Fu,    /*   Logical Maximum (32767 = 0x7FFF) */ \
      0x75u, 0x10u,           /*   Report Size (16) */ \
      0x95u, 0x01u,           /*   Report Count (1) */ \
      0x81u, 0x02u,           /*   Input (Data, Var, Abs) */ \
      0x09u, 0x31u,           /*   Usage (Y) */ \
      0x81u, 0x02u,           /*   Input (Data, Var, Abs) */ \
    0xC0u                     /* End Collection */

// Combined Touch Screen (Report ID 1) + Consumer Control (Report ID 2) descriptor.
// With Transport="FIFO" and HIDDefaultBehavior=true, Consumer Control (0x0C/0x01)
// matches 21H461's in-kernel IOHIDEventDriver ("Peppy Touch Display") immediately
// without IOMatchDefer (under dk=0), while Touch Screen (0x0D/0x04) stays primary
// for backboardd digitizer classification.
static const uint8_t kIlitekHidReportDescriptor[] = {
    // --- Report ID 1: 10-Finger Touch Screen (0x0D/0x04) ---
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
      0x26u, 0xFFu, 0x00u,    // Logical Maximum (255)
      0x75u, 0x08u,           // Report Size (8)
      0x95u, 0x01u,           // Report Count (1)
      0x81u, 0x02u,           // Input (Data, Var, Abs)
    0xC0u,                    // End Collection

    // --- Report ID 2: Consumer Control (0x0C/0x01) Physical Buttons ---
    0x05u, 0x0Cu,             // Usage Page (Consumer)
    0x09u, 0x01u,             // Usage (Consumer Control)
    0xA1u, 0x01u,             // Collection (Application)
      0x85u, kIlitekHidButtonReportId, // Report ID (2)
      0x09u, 0x40u,           //   Usage (Menu / Apple Home Button) - bit 0
      0x09u, 0x30u,           //   Usage (Power)                    - bit 1
      0x09u, 0xE9u,           //   Usage (Volume Increment)         - bit 2
      0x09u, 0xEAu,           //   Usage (Volume Decrement)         - bit 3
      0x15u, 0x00u,           //   Logical Minimum (0)
      0x25u, 0x01u,           //   Logical Maximum (1)
      0x75u, 0x01u,           /*   Report Size (1) */
      0x95u, 0x04u,           /*   Report Count (4) */
      0x81u, 0x02u,           /*   Input (Data, Var, Abs) */
      0x75u, 0x04u,           /*   Report Size (4) - padding */
      0x95u, 0x01u,           /*   Report Count (1) */
      0x81u, 0x03u,           /*   Input (Const, Var, Abs) */
    0xC0u                     // End Collection
};

#ifdef __cplusplus
static_assert(sizeof(IlitekHidSlot) == 6u, "HID finger slot must be 6 bytes");
static_assert(sizeof(IlitekHidReport) == 62u, "HID touch report must be 62 bytes");
static_assert(sizeof(IlitekHidButtonReport) == 2u, "HID button report must be 2 bytes");
}  // namespace native_ilitek
#endif
