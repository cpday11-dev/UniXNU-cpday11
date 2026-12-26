// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Safe, explicit LBA window configuration and bounds enforcement for MT6789 UFS.
// Unlike hardcoded-offset ports, every window defaults to 0 (disabled) and all
// UFS WRITE(10) operations are refused unless explicitly opted in AND strictly
// bounded inside a validated non-overlapping writable window.
#pragma once
#include <stdint.h>

namespace native_mtkufs {

struct LbaWindow {
  uint64_t firstLba = 0;
  uint64_t blocks = 0;

  constexpr bool configured() const { return firstLba != 0 && blocks != 0; }
};

struct WindowPolicy {
  LbaWindow root;      // Read-only APFS OS container window (4 KiB LBAs on LU2)
  LbaWindow cryptex;   // Optional read-only Cryptex1,SystemOS window
  LbaWindow log;       // Optional writable log ring window (disabled by default)
  LbaWindow store;     // Optional writable persistent Data window (disabled by default)
  bool allowWrite = false;
};

// Every SCSI READ(10)/WRITE(10) CDB carries a 32-bit LBA; validate that the
// whole [firstLba, firstLba + blocks) window fits inside both 32-bit CDB space
// and the detected LUN capacity without overflow.
static inline bool isValidWindow(LbaWindow w, uint64_t lunCapacityBlocks)
{
  if (!w.configured() || lunCapacityBlocks == 0) {
    return false;
  }
  if (w.firstLba >= lunCapacityBlocks || w.blocks > lunCapacityBlocks - w.firstLba) {
    return false;
  }
  if (w.firstLba > 0xFFFFFFFFULL || w.blocks - 1ULL > 0xFFFFFFFFULL - w.firstLba) {
    return false;
  }
  return true;
}

static inline bool windowsOverlap(LbaWindow a, LbaWindow b)
{
  if (!a.configured() || !b.configured()) {
    return false;
  }
  if (a.blocks - 1ULL > UINT64_MAX - a.firstLba ||
      b.blocks - 1ULL > UINT64_MAX - b.firstLba) {
    return true;
  }
  const uint64_t aLast = a.firstLba + a.blocks - 1ULL;
  const uint64_t bLast = b.firstLba + b.blocks - 1ULL;
  return !(aLast < b.firstLba || bLast < a.firstLba);
}

static inline bool rangeWithinWindow(LbaWindow w, uint64_t lunCapacityBlocks,
                                     uint64_t lba, uint64_t count)
{
  if (!count || !isValidWindow(w, lunCapacityBlocks)) {
    return false;
  }
  if (lba < w.firstLba) {
    return false;
  }
  const uint64_t offset = lba - w.firstLba;
  return offset < w.blocks && count <= w.blocks - offset;
}

// A write to [lba, lba + count) is permitted ONLY when:
//   1. policy.allowWrite is explicitly true (default false),
//   2. the target range lies entirely inside policy.log OR policy.store, AND
//   3. that writable window does not overlap policy.root or policy.cryptex.
static inline bool isWriteAllowed(const WindowPolicy &policy,
                                  uint64_t lunCapacityBlocks,
                                  uint64_t lba, uint64_t count)
{
  if (!policy.allowWrite || !count) {
    return false;
  }
  const bool inLog =
      rangeWithinWindow(policy.log, lunCapacityBlocks, lba, count) &&
      !windowsOverlap(policy.log, policy.root) &&
      !windowsOverlap(policy.log, policy.cryptex);
  const bool inStore =
      rangeWithinWindow(policy.store, lunCapacityBlocks, lba, count) &&
      !windowsOverlap(policy.store, policy.root) &&
      !windowsOverlap(policy.store, policy.cryptex);
  return inLog || inStore;
}

}  // namespace native_mtkufs
