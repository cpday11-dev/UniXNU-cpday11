// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// iPadOS 17.7.11 (21H461, arm64 non-PAC) com.apple.iokit.IOAudio2Family ABI
// for NativeMtkAudioInput (Microphone UL1 + Earpiece/Headphone DL2->ADDA).
//
// Verified against stage7_esp/EFI/UniXNU/Payloads/kernel.macho:
//   - __ZTV14IOAudio2Device vptr:  0xfffffff005dfc468 (197 slots, 0..196)
//   - sizeof(IOService)            == 0x88 (168 vtable slots, 0x000..0x538)
//   - sizeof(IOAudio2Device)       == 0xe8 (232 B; 29 added slots, 0x540..0x620)
//   - sizeof(IOAudio2EngineStatus) == 0x28 (40 B)
//   - sizeof(IOAudio2Notification) == 0x20 (32 B)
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
    unsigned char originalFields[0x60];

public:
    // IOService overrides implemented by IOAudio2Device in 21H461:
    void free() override;                                                              // slot  14
    bool init(OSDictionary *dictionary = nullptr) override;                            // slot  21
    IOReturn setProperties(OSObject *properties) override;                             // slot  44
    IOReturn configureReport(IOReportChannelList *channels, IOReportConfigureAction action,
                             void *result, void *destination) override;                // slot  81
    IOReturn updateReport(IOReportChannelList *channels, IOReportUpdateAction action,
                          void *result, void *destination) override;                   // slot  82
    bool start(IOService *provider) override;                                          // slot  86
    void stop(IOService *provider) override;                                           // slot  87
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) override; // slot 140

    // IOAudio2Device virtual table slots (vt+0x540 .. vt+0x620, slots 168..196):
    virtual bool isIOEngineRunning() const;                                                            // 0x540
    virtual IOReturn startIOEngine();                                                                  // 0x548
    virtual IOReturn stopIOEngine();                                                                   // 0x550
    virtual IOReturn startIOEngineWithFlags(uint32_t flags, uint64_t *outStatus);                      // 0x558
    virtual IOReturn stopIOEngineWithFlags(uint32_t flags, uint64_t *outStatus);                       // 0x560
    virtual IOReturn _ioa2Slot568(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);         // 0x568
    virtual IOAudio2EngineStatus *getIOEngineStatus() const;                                           // 0x570
    virtual IOReturn _ioa2Slot578(uint32_t, uint32_t, uint32_t);                                       // 0x578
    virtual IOReturn _ioa2Slot580(uint32_t, uint32_t);                                                 // 0x580
    virtual IOReturn _ioa2Slot588(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);         // 0x588
    virtual void _ioa2Slot590(IOAudio2DeviceUserClient *);                                             // 0x590
    virtual IOReturn registerNotificationPort(ipc_port_t port, uint32_t type, uint32_t refCon);        // 0x598
    virtual void sendSingleNotification(uint32_t type, uint32_t objectID, uint32_t arg1,
                                        uint32_t arg2, uint64_t arg3, uint64_t arg4);                  // 0x5a0
    virtual void sendMultiNotification(uint32_t count, const IOAudio2Notification *notifications);     // 0x5a8
    virtual IOReturn clientMemoryForType(uint32_t type, IOOptionBits *options,
                                         IOMemoryDescriptor **memory);                                 // 0x5b0
    virtual IOReturn setControlValue(uint32_t controlID, uint32_t newValue, uint32_t *outValue);       // 0x5b8
    virtual IOReturn setMultiControlValue(uint32_t *inBuf, uint32_t *outBuf,
                                          uint64_t inSize, uint64_t *outSize);                         // 0x5c0
    virtual IOReturn moveBlockControlData(uint32_t controlID, uint32_t direction, uint32_t flags);     // 0x5c8
    virtual void requestConfigChange(uint32_t arg1, uint32_t arg2, uint64_t arg3, uint64_t arg4);      // 0x5d0
    virtual IOReturn handleConfigChange(IOAudio2Notification *notification, uint64_t size);            // 0x5d8
    virtual IOReturn _ioa2Slot5e0(void *data, uint64_t size);                                          // 0x5e0
    virtual IOReturn requestStreamFormatChange(uint32_t streamID, IOAudio2Format *format,
                                               uint64_t size);                                         // 0x5e8
    virtual IOReturn setStreamActive(uint32_t streamID, uint32_t active);                              // 0x5f0
    virtual IOReturn exchangeData(uint32_t blockID, uint32_t arg1, uint32_t arg2);                     // 0x5f8
    virtual IOReturn setClientDescription(uint64_t desc1, int64_t desc2);                              // 0x600
    virtual IOReturn getIOBufferForStream(uint32_t streamID, IOOptionBits *options,
                                          IOMemoryDescriptor **memory);                                // 0x608
    virtual IOReturn getDataExchangeBlock(uint32_t blockID, IOOptionBits *options,
                                          IOMemoryDescriptor **memory);                                // 0x610
    virtual IOReturn getBlockControlBuffer(uint32_t controlID, IOOptionBits *options,
                                           IOMemoryDescriptor **memory);                               // 0x618
    virtual IOReturn performConfigChange(IOAudio2Notification *notification);                          // 0x620
};

static_assert(sizeof(IOService) == 0x88, "IOService ABI changed");
static_assert(sizeof(IOAudio2Device) == 0xe8, "IOAudio2Device instance ABI changed");
