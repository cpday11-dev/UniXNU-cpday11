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
  return 0;
}
