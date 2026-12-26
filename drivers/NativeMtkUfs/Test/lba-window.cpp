#include "../LbaWindow.h"
#include <cassert>

using native_mtkufs::LbaWindow;
using native_mtkufs::WindowPolicy;
using native_mtkufs::isValidWindow;
using native_mtkufs::isWriteAllowed;
using native_mtkufs::rangeWithinWindow;
using native_mtkufs::windowsOverlap;

int main()
{
  // Samsung KM8F8001MM-B813 256 GB LU2 ~= 67,088,384 4K blocks.
  constexpr uint64_t kCap = 67088384ULL;

  // Default policy: every window disabled and writes strictly refused.
  WindowPolicy def{};
  assert(!def.allowWrite);
  assert(!def.root.configured());
  assert(!def.cryptex.configured());
  assert(!def.log.configured());
  assert(!def.store.configured());
  assert(!isValidWindow(def.root, kCap));
  assert(!isWriteAllowed(def, kCap, 0x1488ULL, 1));
  assert(!isWriteAllowed(def, kCap, 0x48800ULL, 1));
  assert(!isWriteAllowed(def, kCap, 0x2BC000ULL, 1));

  // Explicit read-only root + cryptex windows: writes still refused even with allowWrite=true
  // because no writable log/store window is configured.
  WindowPolicy ro{};
  ro.root = {0x1000000ULL, 0x200000ULL};
  ro.cryptex = {0x1200000ULL, 0x0C4E00ULL};
  assert(isValidWindow(ro.root, kCap));
  assert(isValidWindow(ro.cryptex, kCap));
  assert(!windowsOverlap(ro.root, ro.cryptex));
  assert(rangeWithinWindow(ro.root, kCap, 0x1000000ULL, 0x200000ULL));
  assert(!rangeWithinWindow(ro.root, kCap, 0x1000000ULL, 0x200001ULL));
  assert(!isWriteAllowed(ro, kCap, 0x1000000ULL, 1));
  ro.allowWrite = true;
  assert(!isWriteAllowed(ro, kCap, 0x1000000ULL, 1));

  // Explicit non-overlapping writable store window: allowed ONLY inside [store] and ONLY when allowWrite=true.
  WindowPolicy rw = ro;
  rw.store = {0x1400000ULL, 0x100000ULL};
  rw.allowWrite = false;
  assert(!isWriteAllowed(rw, kCap, 0x1400000ULL, 1));
  rw.allowWrite = true;
  assert(isWriteAllowed(rw, kCap, 0x1400000ULL, 1));
  assert(isWriteAllowed(rw, kCap, 0x14FFFFFULL, 1));
  assert(!isWriteAllowed(rw, kCap, 0x13FFFFFULL, 1));
  assert(!isWriteAllowed(rw, kCap, 0x1500000ULL, 1));
  assert(!isWriteAllowed(rw, kCap, 0x14FFFFFULL, 2));
  assert(!isWriteAllowed(rw, kCap, 0x1000000ULL, 1));

  // Overlapping writable window with root MUST be refused.
  WindowPolicy badOverlap = ro;
  badOverlap.allowWrite = true;
  badOverlap.log = {0x11FFFF0ULL, 0x20ULL};
  assert(windowsOverlap(badOverlap.log, badOverlap.root));
  assert(!isWriteAllowed(badOverlap, kCap, 0x11FFFF0ULL, 1));

  // Overflow and out-of-capacity rejection.
  assert(!isValidWindow({0ULL, 10ULL}, kCap));
  assert(!isValidWindow({kCap - 1ULL, 2ULL}, kCap));
  assert(!isValidWindow({0xFFFFFFF0ULL, 0x20ULL}, 0x1000000000ULL));
  assert(!isWriteAllowed(rw, kCap, 0x1400000ULL, 0));

  // windowsOverlap must fail-closed (return true) on uint64_t addition overflow
  // so malformed large boot-args for root/cryptex cannot wrap and bypass write checks.
  assert(windowsOverlap({UINT64_MAX - 10ULL, 20ULL}, {0x1000ULL, 0x100ULL}));
  assert(windowsOverlap({0x1000ULL, 0x100ULL}, {UINT64_MAX - 10ULL, 20ULL}));
  WindowPolicy overflowRoot = rw;
  overflowRoot.allowWrite = true;
  overflowRoot.root = {UINT64_MAX - 10ULL, 20ULL};
  assert(!isWriteAllowed(overflowRoot, kCap, 0x1400000ULL, 1));
  WindowPolicy overflowCryptex = rw;
  overflowCryptex.allowWrite = true;
  overflowCryptex.cryptex = {0x8000000000000000ULL, 0x8000000000000002ULL};
  assert(!isWriteAllowed(overflowCryptex, kCap, 0x1400000ULL, 1));

  // Option A: unmodified SHNGROOT OS window (512B GPT partition 0 at +0x4400 = 17408 B).
  // Verified CPDAY11 LUN2 layout: userdata=3317760, OS=3318016 (+0x100000),
  // APFS NXSB=1483776 4K blocks at byteOffset=17408; SystemOS=4802048, 806400 4K blocks.
  constexpr uint64_t kOsLba = 3318016ULL;
  constexpr uint64_t kOsApfsBlocks = 1483776ULL;
  constexpr uint64_t kOsGptOffset = 17408ULL;  // 0x4400 = 4 * 4096 + 1024
  constexpr uint64_t kSysOsLba = 4802048ULL;
  constexpr uint64_t kSysOsBlocks = 806400ULL;
  constexpr uint64_t kStoreLba = 7512064ULL;
  constexpr uint64_t kStoreBlocks = 4194304ULL;

  WindowPolicy cpday11{};
  cpday11.root = {kOsLba, kOsApfsBlocks, kOsGptOffset};
  cpday11.cryptex = {kSysOsLba, kSysOsBlocks, 0ULL};
  cpday11.store = {kStoreLba, kStoreBlocks, 0ULL};
  cpday11.allowWrite = true;

  uint64_t span = 0;
  assert(native_mtkufs::physicalSpanBlocks(cpday11.root, &span));
  assert(span == 4ULL + kOsApfsBlocks + 1ULL);  // 1483781 physical 4K blocks
  assert(isValidWindow(cpday11.root, kCap));
  assert(isValidWindow(cpday11.cryptex, kCap));
  assert(!windowsOverlap(cpday11.root, cpday11.cryptex));
  assert(!windowsOverlap(cpday11.store, cpday11.root));
  assert(!windowsOverlap(cpday11.store, cpday11.cryptex));
  assert(isWriteAllowed(cpday11, kCap, kStoreLba, 16));

  // Verify straddling tail block (kOsLba + 1483780) is protected against writable overlap!
  WindowPolicy tailOverlap = cpday11;
  tailOverlap.log = {kOsLba + span - 1ULL, 16ULL, 0ULL};
  assert(windowsOverlap(tailOverlap.log, tailOverlap.root));
  assert(!isWriteAllowed(tailOverlap, kCap, kOsLba + span - 1ULL, 1));

  // Writable windows MUST reject non-zero byteOffset.
  WindowPolicy unalignedStore = cpday11;
  unalignedStore.store.byteOffset = 512ULL;
  assert(!isWriteAllowed(unalignedStore, kCap, kStoreLba, 1));

  // logicalReadToPhysical: unaligned Option A (max 31 logical -> 32 physical, subOff=1024).
  uint64_t physLba = 0;
  uint32_t physCount = 0;
  uint32_t subOff = 0;
  assert(native_mtkufs::logicalReadToPhysical(cpday11.root, 0ULL, 1U, 32U,
                                              &physLba, &physCount, &subOff));
  assert(physLba == kOsLba + 4ULL && physCount == 2U && subOff == 1024U);
  assert(native_mtkufs::logicalReadToPhysical(cpday11.root, 0ULL, 31U, 32U,
                                              &physLba, &physCount, &subOff));
  assert(physLba == kOsLba + 4ULL && physCount == 32U && subOff == 1024U);
  // 32 logical blocks would need 33 physical blocks (>32 bounce cap) -> refused.
  assert(!native_mtkufs::logicalReadToPhysical(cpday11.root, 0ULL, 32U, 32U,
                                               &physLba, &physCount, &subOff));
  // Last logical block maps cleanly to final straddling physical pair [4801795, 4801796].
  assert(native_mtkufs::logicalReadToPhysical(cpday11.root, kOsApfsBlocks - 1ULL, 1U, 32U,
                                              &physLba, &physCount, &subOff));
  assert(physLba == kOsLba + 4ULL + kOsApfsBlocks - 1ULL && physCount == 2U && subOff == 1024U);
  assert(!native_mtkufs::logicalReadToPhysical(cpday11.root, kOsApfsBlocks, 1U, 32U,
                                               &physLba, &physCount, &subOff));

  // Aligned SystemOS window (byteOffset == 0): full 32 logical -> 32 physical, zero overhead.
  assert(native_mtkufs::logicalReadToPhysical(cpday11.cryptex, 0ULL, 32U, 32U,
                                              &physLba, &physCount, &subOff));
  assert(physLba == kSysOsLba && physCount == 32U && subOff == 0U);
  return 0;
}
