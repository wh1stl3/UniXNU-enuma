// SPDX-License-Identifier: BSD-2-Clause-Patent
// EnumaAudioHal: CoreAudio IOAudio2Device HAL subclass for enuma (Xiaomi Pad 5 Pro 5G).
#pragma once

#include "OriginalAudio2DeviceABI.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/c++/OSDictionary.h>
#include <stdint.h>

class EnumaAudioHal : public IOAudio2Device {
    OSDeclareDefaultStructors(EnumaAudioHal)

private:
    static constexpr uint32_t kSampleRate     = 48000u;
    static constexpr uint32_t kChannels       = 2u;
    static constexpr uint32_t kBitsPerChannel = 16u;
    static constexpr uint32_t kBytesPerFrame  = kChannels * (kBitsPerChannel / 8u);
    static constexpr uint32_t kIoBufferFrames = 2048u;
    static constexpr uint32_t kBufferBytes    = kIoBufferFrames * kBytesPerFrame;  // 8192
    static constexpr uint32_t kTimerPeriodUs  = 42667u;  // 2048 frames @ 48 kHz
    static constexpr uint32_t kStreamId       = 1u;
    static constexpr uint32_t kCtrlVolumeId   = 1u;
    static constexpr uint32_t kCtrlMuteId     = 2u;
    static constexpr uint32_t kVolMaxStep     = 16u;
    static constexpr uint32_t kVolDefaultStep = 13u;     // -12 dB

    IOBufferMemoryDescriptor *mOutputBuffer = nullptr;
    IOTimerEventSource *mTimer              = nullptr;
    OSDictionary *mVolControlDict           = nullptr;
    OSDictionary *mMuteControlDict          = nullptr;
    uint64_t mSampleTime                    = 0u;
    uint64_t mHostTime                      = 0u;
    uint32_t mVolumeStep                    = kVolDefaultStep;
    uint32_t mUserClientCalls               = 0u;
    uint32_t mUserClientFails               = 0u;
    bool mMuted                             = false;
    bool mRunning                           = false;

    bool buildAudioProperties();
    static void timerFired(OSObject *owner, IOTimerEventSource *sender);

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties,
                           IOUserClient **handler) override;

    IOReturn startIO() override;
    IOReturn stopIO() override;
    IOReturn setControlValue(uint32_t controlID, uint32_t value,
                             uint32_t *outValue) override;
    IOReturn getMemoryForOutputStream(uint32_t streamID, IOOptionBits *options,
                                      IOMemoryDescriptor **memory) override;
};

#ifdef __cplusplus
extern "C" {
#endif

// Diag layout:
//   [0] = [31:16]=newUserClient calls, [15:8]=newUserClient fails, [7:0]=published (1=ok, 0xE1..0xE4=error)
//   [1] = running (0/1)
//   [2] = vol_step (0..16)
//   [3] = muted (0/1)
//   [4] = start_io_cnt
//   [5] = ctrl_set_cnt
extern volatile uint32_t enuma_audio_hal_diag[6];

IOService *enuma_audio_hal_allocate(void);
unsigned enuma_audio_hal_instance_size(void);
void enuma_audio_hal_publish(void);
void enuma_audio_set_io_active(int active);
void enuma_audio_submit_stereo_pcm(const int16_t *stereo_in, uint32_t frames);

#ifdef __cplusplus
}
#endif
