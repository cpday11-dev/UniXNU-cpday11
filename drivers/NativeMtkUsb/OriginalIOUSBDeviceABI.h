// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// iPadOS 17.7.11 (21H461, arm64 non-PAC) com.apple.iokit.IOUSBDeviceFamily ABI.
// Audited directly against ipsw_cache/ipsw/21H461/kernelcache.decompressed:
//   - Kext bundle:        com.apple.iokit.IOUSBDeviceFamily
//   - __ZTV21IOUSBDeviceController: 234 slots (0..233: 168 IOService + 66 controller)
//   - sizeof(IOService)             == 0x88  (136 B)
//   - sizeof(IOUSBDeviceController) == 0x228 (552 B, mov w3, #552 in MetaClass init)
//   - sizeof(IOUSBDeviceIOData)     == 0x68  (104 B, zeroed in slot 228)
//
// Verified IOUSBDeviceController ivar offsets (21H461 disassembly):
//   +0x088 (136): IOCommandGate *_commandGate
//   +0x1b0 (432): IOUSBDeviceControlRequest *_controlRequest
//   +0x1bc (444): uint32_t _debugFlags
//   +0x1c8 (456): bool _onBus
//
// All slide-adjusted thunks (C2/D2, inherited concrete virtuals, super aliases,
// and IOUSBDeviceFamily helpers) are emitted and verified by
// scripts/build-native-mtk-usb.py.
#pragma once

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSArray.h>
#include <stdint.h>

class IOUSBDeviceInterface;
class IOUSBDevicePipe;
class IOUSBDeviceControlRequest;
class IOUSBDeviceDMACommand;

// Audited 21H461 IOUSBDeviceIOData layout (104 bytes, IOUSBDeviceController::io @ +0x708
// and IOUSBDeviceController::completeIO @ 0xfffffff00617dbdc).
struct IOUSBDeviceIOData {
    uint32_t endpointAddress;           // +0x00 (e.g. 0x00, 0x80, 0x01, 0x81)
    uint32_t _pad04;                    // +0x04
    IOMemoryDescriptor *memory;         // +0x08
    uint64_t _reserved10[3];            // +0x10..+0x27
    IOReturn status;                    // +0x28 (40)
    uint32_t timeoutMs;                 // +0x2c (44)
    uint8_t  is64BitCompletion;         // +0x30 (48)
    uint8_t  keepDescriptor;            // +0x31 (49)
    uint8_t  _pad32[6];                 // +0x32..+0x37
    uint64_t timestamp;                 // +0x38 (56)
    uint64_t requestedLength;           // +0x40 (64)
    uint64_t actualLength;              // +0x48 (72)
    void    *completionTarget;          // +0x50 (80)
    void    *completionAction;          // +0x58 (88)
    void    *completionParam;           // +0x60 (96)
};
static_assert(sizeof(IOUSBDeviceIOData) == 0x68, "IOUSBDeviceIOData ABI mismatch");
static_assert(__builtin_offsetof(IOUSBDeviceIOData, memory) == 0x08, "memory offset mismatch");
static_assert(__builtin_offsetof(IOUSBDeviceIOData, status) == 0x28, "status offset mismatch");
static_assert(__builtin_offsetof(IOUSBDeviceIOData, requestedLength) == 0x40, "requestedLength offset mismatch");
static_assert(__builtin_offsetof(IOUSBDeviceIOData, actualLength) == 0x48, "actualLength offset mismatch");
static_assert(__builtin_offsetof(IOUSBDeviceIOData, completionTarget) == 0x50, "completionTarget offset mismatch");

class IOUSBDeviceController : public IOService {
    OSDeclareAbstractStructors(IOUSBDeviceController)
    // IOService is 0x88 bytes; IOUSBDeviceController adds 0x1a0 bytes (total 0x228).
    unsigned char originalFields[0x1a0];

protected:
    inline IOCommandGate *controllerCommandGate() const {
        return *reinterpret_cast<IOCommandGate *const *>(
            reinterpret_cast<const uint8_t *>(this) + 0x88u);
    }

    inline IOUSBDeviceControlRequest *controllerControlRequest() const {
        return *reinterpret_cast<IOUSBDeviceControlRequest *const *>(
            reinterpret_cast<const uint8_t *>(this) + 0x1b0u);
    }

    inline bool controllerOnBus() const {
        return *(reinterpret_cast<const uint8_t *>(this) + 0x1c8u) != 0u;
    }

    inline void setControllerOnBus(bool onBus) {
        *(reinterpret_cast<uint8_t *>(this) + 0x1c8u) = onBus ? 1u : 0u;
    }

public:
    // IOService overrides implemented by IOUSBDeviceController in 21H461:
    void free() override;                                                             // slot  14
    IOReturn setProperties(OSObject *properties) override;                            // slot  44
    bool start(IOService *provider) override;                                         // slot  86
    void stop(IOService *provider) override;                                          // slot  87
    void systemWillShutdown(IOOptionBits specifier) override;                         // slot 117

    // IOUSBDeviceController virtual table slots (vt+0x540 .. vt+0x748, slots 168..233).
    // Every slot index and pure-virtual marker verified against 21H461 kernelcache.
    virtual IOUSBDevicePipe *createPipe(void *pipeParams);                            // slot 168 (+0x540)
    virtual IOReturn _usbdSlot548(void *arg);                                         // slot 169 (+0x548)
    virtual IOReturn _usbdSlot550(void *arg);                                         // slot 170 (+0x550)
    virtual uint16_t getDeviceAddress();                                              // slot 171 (+0x558)
    virtual IOReturn _usbdSlot560(void *arg1, void **arg2);                           // slot 172 (+0x560)
    virtual IOReturn _usbdSlot568(void *arg1);                                        // slot 173 (+0x568)
    virtual IOReturn _usbdSlot570(void *arg1);                                        // slot 174 (+0x570)
    virtual void hardwareDisconnect() = 0;                                            // slot 175 (+0x578) PURE
    virtual void dumpDebugState(uint32_t level);                                      // slot 176 (+0x580)
    virtual IOReturn goOnBus(bool onBus) = 0;                                         // slot 177 (+0x588) PURE
    virtual IOReturn handleUserlandCommand(void *cmd);                                // slot 178 (+0x590)
    virtual bool isCableConnected() = 0;                                              // slot 179 (+0x598) PURE
    virtual IOReturn handleStallEndpoint(uint8_t epAddress, bool stall) = 0;          // slot 180 (+0x5a0) PURE
    virtual IOReturn handleAbortEndpoint(uint8_t epAddress) = 0;                      // slot 181 (+0x5a8) PURE
    virtual IOReturn handleSetAddressPreStatusPhase(uint8_t address) = 0;             // slot 182 (+0x5b0) PURE
    virtual IOReturn handleSetAddressPostStatusPhase(uint8_t address) = 0;            // slot 183 (+0x5b8) PURE
    virtual int32_t getConnectionSpeed() = 0;                                         // slot 184 (+0x5c0) PURE
    virtual IOReturn provideEndpointIDsForConfiguration(OSArray *interfaces,
                                                        uint8_t *endpointIDs) = 0;    // slot 185 (+0x5c8) PURE
    virtual IOReturn prepareConfiguration(OSArray *interfaces) = 0;                   // slot 186 (+0x5d0) PURE
    virtual IOReturn activateEndpoint(uint8_t epAddress, uint32_t epType,
                                      uint32_t maxPacketSize, uint32_t interval) = 0; // slot 187 (+0x5d8) PURE
    virtual IOReturn deactivateEndpoint(uint8_t epAddress) = 0;                       // slot 188 (+0x5e0) PURE
    virtual IOBufferMemoryDescriptor *createBuffer(IOOptionBits options,
                                                   vm_size_t capacity) = 0;           // slot 189 (+0x5e8) PURE
    virtual IOReturn setCurrentLimit(uint32_t mA, uint32_t chargerType);              // slot 190 (+0x5f0)
    virtual IOReturn _usbdSlot5f8(uint32_t arg);                                      // slot 191 (+0x5f8)
    virtual bool isEndpointStalled(uint8_t epAddress) = 0;                            // slot 192 (+0x600) PURE
    virtual IOReturn resetEndpointDataToggle(uint8_t epAddress) = 0;                  // slot 193 (+0x608) PURE
    virtual IOReturn handleTestMode(uint8_t selector);                                // slot 194 (+0x610)
    virtual void handleUSBSuspend();                                                  // slot 195 (+0x618)
    virtual void handleUSBReset();                                                    // slot 196 (+0x620)
    virtual void handleUSBConnectionDone(int32_t speed);                              // slot 197 (+0x628)
    virtual void handleUSBResume();                                                   // slot 198 (+0x630)
    virtual void forceReEnumeration() = 0;                                            // slot 199 (+0x638) PURE
    virtual IOReturn _usbdSlot640(void *arg);                                         // slot 200 (+0x640)
    virtual IOReturn handleSetConfiguration(uint8_t configValue);                     // slot 201 (+0x648)
    virtual IOReturn doRemoteWakeGated() = 0;                                         // slot 202 (+0x650) PURE
    virtual IOReturn _usbdSlot658(uint32_t arg);                                      // slot 203 (+0x658)
    virtual void handleUSBCableConnect();                                             // slot 204 (+0x660)
    virtual void handleUSBCableDisconnect();                                          // slot 205 (+0x668)
    virtual void _usbdSlot670();                                                      // slot 206 (+0x670)
    virtual uint32_t _usbdSlot678();                                                  // slot 207 (+0x678)
    virtual uint32_t _usbdSlot680();                                                  // slot 208 (+0x680)
    virtual uint8_t _usbdSlot688();                                                   // slot 209 (+0x688)
    virtual IOReturn _usbdSlot690(void *arg);                                         // slot 210 (+0x690)
    virtual IOReturn _usbdSlot698();                                                  // slot 211 (+0x698)
    virtual void _usbdSlot6a0(void *ioData, uint32_t event, uint32_t status);         // slot 212 (+0x6a0)
    virtual IOReturn _usbdSlot6a8(void *arg);                                         // slot 213 (+0x6a8)
    virtual void hardwareException(uint32_t type, const char *desc);                  // slot 214 (+0x6b0)
    virtual void _usbdSlot6b8(void *arg1, uint32_t arg2);                             // slot 215 (+0x6b8)
    virtual void _usbdSlot6c0();                                                      // slot 216 (+0x6c0)
    virtual void _usbdSlot6c8();                                                      // slot 217 (+0x6c8)
    virtual void _usbdSlot6d0(uint32_t configIdx);                                    // slot 218 (+0x6d0)
    virtual void _usbdSlot6d8();                                                      // slot 219 (+0x6d8)
    virtual void gotoDeviceState(uint32_t state);                                     // slot 220 (+0x6e0)
    virtual IOReturn startUSBStack();                                                 // slot 221 (+0x6e8)
    virtual IOReturn setupDriverRequest(void *req);                                   // slot 222 (+0x6f0)
    virtual IOReturn io(uint8_t ep, IOMemoryDescriptor *mem, uint64_t len,
                        void *completion, uint64_t arg5, uint32_t timeoutMs);         // slot 223 (+0x6f8)
    virtual IOReturn _usbdSlot700(uint32_t arg1, uint32_t arg2);                      // slot 224 (+0x700)
    virtual IOReturn io2(uint8_t ep, IOMemoryDescriptor *mem, uint64_t len,
                         void *completion, uint64_t arg5, uint32_t timeoutMs);        // slot 225 (+0x708)
    virtual IOReturn io3(uint8_t ep, IOMemoryDescriptor *mem, uint32_t len,
                         uint32_t arg4, void *completion);                            // slot 226 (+0x710)
    virtual IOReturn ioGated(IOUSBDeviceIOData *ioData) = 0;                          // slot 227 (+0x718) PURE
    virtual IOUSBDeviceIOData *allocIOData();                                         // slot 228 (+0x720)
    virtual void freeIOData(IOUSBDeviceIOData *ioData);                               // slot 229 (+0x728)
    virtual IOUSBDeviceDMACommand *getDMACommand();                                   // slot 230 (+0x730)
    virtual void setupDeviceSetSELDataCompletion(void *param, IOReturn st, uint32_t len); // slot 231 (+0x738)
    virtual IOReturn _usbdSlot740();                                                  // slot 232 (+0x740)
    virtual IOReturn _usbdSlot748(uint32_t *outVal);                                  // slot 233 (+0x748)
};

static_assert(sizeof(IOService) == 0x88, "IOService ABI changed");
static_assert(sizeof(IOUSBDeviceController) == 0x228, "IOUSBDeviceController ABI mismatch");

extern "C" {
// Audited 21H461 IOUSBDeviceFamily C++ helper thunks (emitted in usb-original-bindings.o).
bool native_mtk_usb_super_start(IOUSBDeviceController *self, IOService *provider);
void native_mtk_usb_super_stop(IOUSBDeviceController *self, IOService *provider);
void native_mtk_usb_super_free(IOUSBDeviceController *self);
void native_mtk_usb_super_handleUSBSuspend(IOUSBDeviceController *self);
void native_mtk_usb_super_handleUSBReset(IOUSBDeviceController *self);
void native_mtk_usb_super_handleUSBConnectionDone(IOUSBDeviceController *self, int32_t speed);
void native_mtk_usb_super_handleUSBResume(IOUSBDeviceController *self);

void native_mtk_usb_complete_io(IOUSBDeviceController *self, IOUSBDeviceIOData *ioData);
IOReturn native_mtk_usb_ctrl_input_setup(IOUSBDeviceControlRequest *req, const void *setup8Bytes);
IOReturn native_mtk_usb_ctrl_input_data(IOUSBDeviceControlRequest *req, const void *buf, uint32_t len);
IOReturn native_mtk_usb_ctrl_abort(IOUSBDeviceControlRequest *req);

int32_t native_mtk_usb_iface_alt_count(IOUSBDeviceInterface *iface);
int32_t native_mtk_usb_iface_ep_count(IOUSBDeviceInterface *iface, uint8_t altSetting);
IOUSBDevicePipe *native_mtk_usb_iface_get_pipe(IOUSBDeviceInterface *iface, int32_t epIdx, uint8_t altSetting);
uint32_t native_mtk_usb_pipe_get_direction(IOUSBDevicePipe *pipe);
}
