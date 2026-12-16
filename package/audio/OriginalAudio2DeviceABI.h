// SPDX-License-Identifier: BSD-2-Clause-Patent
// Verified ipados-17.7.11-21H461 (IOAudio2Family) IOAudio2Device ABI contract.
// Opaque private storage only; virtual table layout matches all 197 slots
// (0..167 inherited from IOService, 168..196 defined by IOAudio2Device).
#pragma once

#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <stdint.h>

struct IOAudio2DeviceStatus {
    volatile uint64_t mSampleTime;
    volatile uint64_t mHostTime;
    volatile uint64_t mTimestampSeed;
    volatile uint64_t mClientInputPosition;
    volatile uint64_t mClientOutputPosition;
};

static_assert(sizeof(IOAudio2DeviceStatus) == 40, "IOAudio2DeviceStatus size");

class IOAudio2Device : public IOService {
    OSDeclareAbstractStructors(IOAudio2Device)
    unsigned char originalPrivate[0xe8 - sizeof(IOService)];

public:
    // IOService overrides in IOAudio2Device (slots within 0..167)
    void free() override;
    bool init(OSDictionary *properties = nullptr) override;
    IOReturn setProperties(OSObject *properties) override;
    IOReturn configureReport(IOReportChannelList *channels,
                             IOReportConfigureAction action,
                             void *result, void *destination) override;
    IOReturn updateReport(IOReportChannelList *channels,
                          IOReportUpdateAction action,
                          void *result, void *destination) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties,
                           IOUserClient **handler) override;

    // IOAudio2Device virtual slots 168..196 (29 slots, total 197)
    virtual bool isRunning();                                                      // 168
    virtual IOReturn startIO();                                                    // 169
    virtual IOReturn stopIO();                                                     // 170
    virtual void opaque171();                                                      // 171
    virtual void opaque172();                                                      // 172
    virtual void opaque173();                                                      // 173
    virtual IOAudio2DeviceStatus *getStatusBuffer();                               // 174
    virtual void opaque175();                                                      // 175
    virtual void opaque176();                                                      // 176
    virtual void opaque177();                                                      // 177
    virtual void opaque178();                                                      // 178
    virtual void opaque179();                                                      // 179
    virtual void sendNotification(uint32_t msg, uint32_t p1, uint32_t p2,
                                  uint32_t p3, uint64_t p4, uint64_t p5);          // 180
    virtual void opaque181();                                                      // 181
    virtual void opaque182();                                                      // 182
    virtual IOReturn setControlValue(uint32_t controlID, uint32_t value,
                                     uint32_t *outValue);                          // 183
    virtual void opaque184();                                                      // 184
    virtual void opaque185();                                                      // 185
    virtual void opaque186();                                                      // 186
    virtual void opaque187();                                                      // 187
    virtual void opaque188();                                                      // 188
    virtual void opaque189();                                                      // 189
    virtual void opaque190();                                                      // 190
    virtual void opaque191();                                                      // 191
    virtual void opaque192();                                                      // 192
    virtual void opaque193();                                                      // 193
    virtual IOReturn getMemoryForOutputStream(uint32_t streamID,
                                              IOOptionBits *options,
                                              IOMemoryDescriptor **memory);        // 194
    virtual void opaque195();                                                      // 195
    virtual void opaque196();                                                      // 196
};

static_assert(sizeof(IOAudio2Device) == 0xe8, "Original IOAudio2Device instance size");
