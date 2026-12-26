// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// iPadOS 17.7.11 (21H461, arm64 non-PAC) com.apple.iokit.IOGPUFamily ABI
// for IOAcceleratorES.
//
// Verified directly against stage7_esp/EFI/UniXNU/Payloads/kernel.macho by
// scripts/build-native-mtk-mali.py:
//   - Kext bundle:        com.apple.iokit.IOGPUFamily (ver 93.40.4)
//   - Kext load addr:     0xfffffff004312a40
//   - __TEXT_EXEC,__text: 0xfffffff004bb9000 .. 0xfffffff004bdec00 (0x25c00 B)
//   - __ZTV15IOAcceleratorES vptr: 0xfffffff005d439a0 (168 slots, 0..167)
//   - sizeof(IOService)       == 0x88 (136 B, 168 vtable slots)
//   - sizeof(IOAcceleratorES) == 0x88 (136 B, 0 added fields, 0 added slots)
//   - Operational overrides beyond IOService: NONE (only metadata [0, 1, 7]:
//     D1=0xfffffff004bd3b64, D0=0xfffffff004bd3b68, getMetaClass=0xfffffff004bd3bac;
//     plus non-vtable C2=0xfffffff004bd3b20 / C1=0xfffffff004bd3b40, D2=0xfffffff004bd3b60,
//     gMetaClass=0xfffffff006aeb688).
//
// Follows UniXNU late-bound subclass header convention (see
// UniXNU/drivers/AdrenoMetal/OriginalAcceleratorABI.h & NativeMtkAudio/OriginalIOAudio2ABI.h).
#pragma once

#include <IOKit/IOService.h>

class IOAcceleratorES : public IOService {
    OSDeclareAbstractStructors(IOAcceleratorES)
};

static_assert(sizeof(IOService) == 0x88, "IOService ABI mismatch");
static_assert(sizeof(IOAcceleratorES) == 0x88, "IOAcceleratorES instance ABI mismatch");
