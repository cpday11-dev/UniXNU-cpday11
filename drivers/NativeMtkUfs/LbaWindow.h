// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Safe, explicit LBA window configuration and bounds enforcement for MT6789 UFS.
// Unlike hardcoded-offset ports, every window defaults to 0 (disabled) and all
// UFS WRITE(10) operations are refused unless explicitly opted in AND strictly
// bounded inside a validated non-overlapping writable window.
#pragma once
#include <stdint.h>

namespace native_mtkufs {

static constexpr uint64_t kBlockSize = 4096ULL;

struct LbaWindow {
  uint64_t firstLba = 0;
  uint64_t blocks = 0;
  // Optional byte offset from firstLba to logical block 0 of the exposed APFS
  // container (e.g. 0x4400 = 17408 for an unmodified SHNGROOT whole-disk OS
  // DMG whose 512-byte GPT partition 0 starts at sector 34). Writable windows
  // (log, store) must keep byteOffset == 0.
  uint64_t byteOffset = 0;

  constexpr bool configured() const { return firstLba != 0 && blocks != 0; }
};

struct WindowPolicy {
  LbaWindow root;      // Read-only APFS OS container window (4 KiB LBAs on LU2)
  LbaWindow cryptex;   // Optional read-only Cryptex1,SystemOS window
  LbaWindow log;       // Optional writable log ring window (disabled by default)
  LbaWindow store;     // Optional writable persistent Data window (disabled by default)
  bool allowWrite = false;
  bool ownerTrust = false;  // Explicit opt-in (mtkufs-owner-trust=1) for OWNER_* root/cache binding
};

// Total physical 4 KiB UFS blocks spanned from w.firstLba, including any
// leading whole-block skip and trailing straddle block when byteOffset % 4096 != 0.
// Returns false on unconfigured window or uint64_t overflow.
static inline bool physicalSpanBlocks(LbaWindow w, uint64_t *outBlocks)
{
  if (!w.configured() || !outBlocks) {
    return false;
  }
  const uint64_t skipBlocks = w.byteOffset / kBlockSize;
  const uint64_t tailExtra = (w.byteOffset % kBlockSize) ? 1ULL : 0ULL;
  if (w.blocks > UINT64_MAX - skipBlocks) {
    return false;
  }
  const uint64_t sum = skipBlocks + w.blocks;
  if (tailExtra > UINT64_MAX - sum) {
    return false;
  }
  *outBlocks = sum + tailExtra;
  return true;
}

// Every SCSI READ(10)/WRITE(10) CDB carries a 32-bit LBA; validate that the
// whole physical span [firstLba, firstLba + physicalSpanBlocks) fits inside
// both 32-bit CDB space and the detected LUN capacity without overflow.
static inline bool isValidWindow(LbaWindow w, uint64_t lunCapacityBlocks)
{
  uint64_t span = 0;
  if (!physicalSpanBlocks(w, &span) || span == 0 || lunCapacityBlocks == 0) {
    return false;
  }
  if (w.firstLba >= lunCapacityBlocks || span > lunCapacityBlocks - w.firstLba) {
    return false;
  }
  if (w.firstLba > 0xFFFFFFFFULL || span - 1ULL > 0xFFFFFFFFULL - w.firstLba) {
    return false;
  }
  return true;
}

// Map a logical 4 KiB read [logicalBlock, logicalBlock + logicalCount) within
// window w to the underlying physical 4 KiB UFS read [physLba, physLba + physCount)
// and intra-block byte offset subBlockOffset. When byteOffset is 4 KiB-aligned,
// physCount == logicalCount and subBlockOffset == 0 (zero straddle overhead).
static inline bool logicalReadToPhysical(LbaWindow w,
                                         uint64_t logicalBlock,
                                         uint32_t logicalCount,
                                         uint32_t maxPhysBlocks,
                                         uint64_t *outPhysLba,
                                         uint32_t *outPhysCount,
                                         uint32_t *outSubBlockOffset)
{
  if (!w.configured() || logicalCount == 0 || maxPhysBlocks == 0 ||
      !outPhysLba || !outPhysCount || !outSubBlockOffset) {
    return false;
  }
  const uint32_t subOff = static_cast<uint32_t>(w.byteOffset % kBlockSize);
  const uint32_t extra = subOff ? 1U : 0U;
  if (maxPhysBlocks <= extra) {
    return false;
  }
  const uint32_t maxLogical = maxPhysBlocks - extra;
  if (logicalCount > maxLogical || logicalBlock >= w.blocks ||
      logicalCount > w.blocks - logicalBlock) {
    return false;
  }
  const uint64_t skipBlocks = w.byteOffset / kBlockSize;
  if (skipBlocks > UINT64_MAX - w.firstLba) {
    return false;
  }
  const uint64_t baseLba = w.firstLba + skipBlocks;
  if (logicalBlock > UINT64_MAX - baseLba) {
    return false;
  }
  const uint64_t physLba = baseLba + logicalBlock;
  const uint32_t physCount = logicalCount + extra;
  if (physLba > 0xFFFFFFFFULL ||
      static_cast<uint64_t>(physCount - 1U) > 0xFFFFFFFFULL - physLba) {
    return false;
  }
  *outPhysLba = physLba;
  *outPhysCount = physCount;
  *outSubBlockOffset = subOff;
  return true;
}

static inline bool windowsOverlap(LbaWindow a, LbaWindow b)
{
  if (!a.configured() || !b.configured()) {
    return false;
  }
  uint64_t aSpan = 0, bSpan = 0;
  if (!physicalSpanBlocks(a, &aSpan) || !physicalSpanBlocks(b, &bSpan)) {
    return true;  // fail closed on overflow
  }
  if (aSpan - 1ULL > UINT64_MAX - a.firstLba ||
      bSpan - 1ULL > UINT64_MAX - b.firstLba) {
    return true;
  }
  const uint64_t aLast = a.firstLba + aSpan - 1ULL;
  const uint64_t bLast = b.firstLba + bSpan - 1ULL;
  return !(aLast < b.firstLba || bLast < a.firstLba);
}

static inline bool rangeWithinWindow(LbaWindow w, uint64_t lunCapacityBlocks,
                                     uint64_t lba, uint64_t count)
{
  if (!count || w.byteOffset != 0 || !isValidWindow(w, lunCapacityBlocks)) {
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
