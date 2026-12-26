// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// iPadOS 17.7.11 (21H461, arm64 non-PAC) com.apple.iokit.IOAudio2Family ABI.
// Verified directly against stage7_esp/EFI/UniXNU/Payloads/kernel.macho:
//   - Kext load addr:     0xfffffff0043d8ac0
//   - __TEXT_EXEC,__text: 0xfffffff004f7b000 .. 0xfffffff004f7f148 (0x4148 B)
//   - __ZTV14IOAudio2Device vptr: 0xfffffff005dfc468 (197 slots, 0..196)
//   - sizeof(IOService)            == 0x88 (168 vtable slots, 0x000..0x538)
//   - sizeof(IOAudio2Device)       == 0xe8 (232 B; 29 added slots, 0x540..0x620)
//   - sizeof(IOAudio2EngineStatus) == 0x28 (40 B)
//   - sizeof(IOAudio2Notification) == 0x20 (32 B)
//
// Follows the UniXNU late-bound subclass header convention (see
// UniXNU/drivers/NativeIOA2Audio/include/OriginalIOAudio2ABI.h).
#pragma once

#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOReportTypes.h>
#include <IOKit/IOService.h>
#include <stdint.h>

struct IOAudio2EngineStatus {
    uint64_t mSampleTime;       // +0x00
    uint64_t mHostTime;         // +0x08
    uint64_t mSeed;             // +0x10
    uint64_t mClientInputPos;   // +0x18
    uint64_t mClientOutputPos;  // +0x20
};
static_assert(sizeof(IOAudio2EngineStatus) == 0x28, "IOAudio2EngineStatus ABI mismatch");

struct IOAudio2Notification {
    uint32_t mType;      // +0x00
    uint32_t mObjectID;  // +0x04
    uint32_t mArg1;      // +0x08
    uint32_t mArg2;      // +0x0c
    uint64_t mArg3;      // +0x10
    uint64_t mArg4;      // +0x18
};
static_assert(sizeof(IOAudio2Notification) == 0x20, "IOAudio2Notification ABI mismatch");

struct IOAudio2Format;
class IOAudio2DeviceUserClient;

class IOAudio2Device : public IOService {
    OSDeclareDefaultStructors(IOAudio2Device)
    // IOService is 0x88 bytes; IOAudio2Device adds 0x60 bytes (total 0xe8).
    // Verified in 21H461 disassembly:
    //   +0x8c: bool mEngineRunning (checked/toggled by startIOEngine/stopIOEngine)
    //   +0x90: IOBufferMemoryDescriptor *mEngineStatusMem (0x28 bytes)
    //   +0x98..0xb0: start/stop flags & status scratch used by *WithFlags
    //   +0xb8..0xe0: notification port, reporter, config change state
    unsigned char originalFields[0x60];

public:
    // IOService overrides implemented by IOAudio2Device in 21H461:
    void free() override;                                                              // slot  14 @ 0xfffffff004f7ca88
    bool init(OSDictionary *dictionary = nullptr) override;                            // slot  21 @ 0xfffffff004f7ca44
    IOReturn setProperties(OSObject *properties) override;                             // slot  44 @ 0xfffffff004f7cd68
    IOReturn configureReport(IOReportChannelList *channels, IOReportConfigureAction action,
                             void *result, void *destination) override;                // slot  81 @ 0xfffffff004f7d830
    IOReturn updateReport(IOReportChannelList *channels, IOReportUpdateAction action,
                          void *result, void *destination) override;                   // slot  82 @ 0xfffffff004f7d72c
    bool start(IOService *provider) override;                                          // slot  86 @ 0xfffffff004f7cb18
    void stop(IOService *provider) override;                                           // slot  87 @ 0xfffffff004f7cd28
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) override; // slot 140 @ 0xfffffff004f7d0ac

    // IOAudio2Device virtual table slots (vt+0x540 .. vt+0x620, slots 168..196).
    // Every address verified against 21H461 __ZTV14IOAudio2Device @ 0xfffffff005dfc468.
    virtual bool isIOEngineRunning() const;                                                            // 0x540 @ 0xfffffff004f7ce14
    virtual IOReturn startIOEngine();                                                                  // 0x548 @ 0xfffffff004f7ce1c
    virtual IOReturn stopIOEngine();                                                                   // 0x550 @ 0xfffffff004f7cf00
    virtual IOReturn startIOEngineWithFlags(uint32_t flags, uint64_t *outStatus);                      // 0x558 @ 0xfffffff004f7cfe0
    virtual IOReturn stopIOEngineWithFlags(uint32_t flags, uint64_t *outStatus);                       // 0x560 @ 0xfffffff004f7d024
    virtual IOReturn _ioa2Slot568(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);         // 0x568 @ 0xfffffff004f7d068
    virtual IOAudio2EngineStatus *getIOEngineStatus() const;                                           // 0x570 @ 0xfffffff004f7d094
    virtual IOReturn _ioa2Slot578(uint32_t, uint32_t, uint32_t);                                       // 0x578 @ 0xfffffff004f7d070
    virtual IOReturn _ioa2Slot580(uint32_t, uint32_t);                                                 // 0x580 @ 0xfffffff004f7d07c
    virtual IOReturn _ioa2Slot588(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);         // 0x588 @ 0xfffffff004f7d088
    virtual void _ioa2Slot590(IOAudio2DeviceUserClient *);                                             // 0x590 @ 0xfffffff004f7d26c
    virtual IOReturn registerNotificationPort(ipc_port_t port, uint32_t type, uint32_t refCon);        // 0x598 @ 0xfffffff004f7d2d8
    virtual void sendSingleNotification(uint32_t type, uint32_t objectID, uint32_t arg1,
                                        uint32_t arg2, uint64_t arg3, uint64_t arg4);                  // 0x5a0 @ 0xfffffff004f7d304
    virtual void sendMultiNotification(uint32_t count, const IOAudio2Notification *notifications);     // 0x5a8 @ 0xfffffff004f7d35c
    virtual IOReturn clientMemoryForType(uint32_t type, IOOptionBits *options,
                                         IOMemoryDescriptor **memory);                                 // 0x5b0 @ 0xfffffff004f7d430
    virtual IOReturn setControlValue(uint32_t controlID, uint32_t newValue, uint32_t *outValue);       // 0x5b8 @ 0xfffffff004f7d4e0
    virtual IOReturn setMultiControlValue(uint32_t *inBuf, uint32_t *outBuf,
                                          uint64_t inSize, uint64_t *outSize);                         // 0x5c0 @ 0xfffffff004f7d4f4
    virtual IOReturn moveBlockControlData(uint32_t controlID, uint32_t direction, uint32_t flags);     // 0x5c8 @ 0xfffffff004f7d500
    virtual void requestConfigChange(uint32_t arg1, uint32_t arg2, uint64_t arg3, uint64_t arg4);      // 0x5d0 @ 0xfffffff004f7d50c
    virtual IOReturn handleConfigChange(IOAudio2Notification *notification, uint64_t size);            // 0x5d8 @ 0xfffffff004f7d600
    virtual IOReturn _ioa2Slot5e0(void *data, uint64_t size);                                          // 0x5e0 @ 0xfffffff004f7d6cc
    virtual IOReturn requestStreamFormatChange(uint32_t streamID, IOAudio2Format *format,
                                               uint64_t size);                                         // 0x5e8 @ 0xfffffff004f7d6d8
    virtual IOReturn setStreamActive(uint32_t streamID, uint32_t active);                              // 0x5f0 @ 0xfffffff004f7d6e4
    virtual IOReturn exchangeData(uint32_t blockID, uint32_t arg1, uint32_t arg2);                     // 0x5f8 @ 0xfffffff004f7d6ec
    virtual IOReturn setClientDescription(uint64_t desc1, int64_t desc2);                              // 0x600 @ 0xfffffff004f7d6f8
    virtual IOReturn getIOBufferForStream(uint32_t streamID, IOOptionBits *options,
                                          IOMemoryDescriptor **memory);                                // 0x608 @ 0xfffffff004f7d700
    virtual IOReturn getDataExchangeBlock(uint32_t blockID, IOOptionBits *options,
                                          IOMemoryDescriptor **memory);                                // 0x610 @ 0xfffffff004f7d70c
    virtual IOReturn getBlockControlBuffer(uint32_t controlID, IOOptionBits *options,
                                           IOMemoryDescriptor **memory);                               // 0x618 @ 0xfffffff004f7d718
    virtual IOReturn performConfigChange(IOAudio2Notification *notification);                          // 0x620 @ 0xfffffff004f7d724
};

static_assert(sizeof(IOService) == 0x88, "IOService ABI changed");
static_assert(sizeof(IOAudio2Device) == 0xe8, "IOAudio2Device instance ABI changed");
