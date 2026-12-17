// SPDX-License-Identifier: BSD-2-Clause-Patent
// EnumaAudioHal: CoreAudio IOAudio2Device HAL subclass for enuma (Xiaomi Pad 5 Pro 5G).
// Compiled with __DATA,__mod_init_func removed and __GLOBAL__sub_I_EnumaAudioHal.cpp
// late-globalized so IOAudio2Family loads before EnumaAudioHal::gMetaClass registers.
#include "EnumaAudioHal.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include <string.h>

extern "C" {
int enuma_audio_set_volume(int32_t db_q8);
int enuma_audio_set_mute(int mute);

volatile uint32_t enuma_audio_hal_diag[6] = {0u, 0u, 13u, 0u, 0u, 0u};
}

OSDefineMetaClassAndStructors(EnumaAudioHal, IOAudio2Device)

static bool dictSetU32(OSDictionary *dict, const char *key, uint32_t val)
{
    OSNumber *num = OSNumber::withNumber(val, 32);
    if (!num) {
        return false;
    }
    bool ok = dict->setObject(key, num);
    num->release();
    return ok;
}

static bool dictSetU64(OSDictionary *dict, const char *key, uint64_t val)
{
    OSNumber *num = OSNumber::withNumber(val, 64);
    if (!num) {
        return false;
    }
    bool ok = dict->setObject(key, num);
    num->release();
    return ok;
}

static bool dictSetStr(OSDictionary *dict, const char *key, const char *val)
{
    OSString *str = OSString::withCString(val);
    if (!str) {
        return false;
    }
    bool ok = dict->setObject(key, str);
    str->release();
    return ok;
}

static OSDictionary *makeLpcmFormatDict(bool includeRange);

static OSArray *makeStreamArray(uint32_t streamId, uint32_t terminalType)
{
    OSArray *streams = OSArray::withCapacity(1u);
    OSDictionary *streamDict = OSDictionary::withCapacity(6u);
    OSDictionary *curFmt = makeLpcmFormatDict(false);
    OSDictionary *availFmt = makeLpcmFormatDict(true);
    OSArray *availArray = OSArray::withCapacity(1u);
    if (!streams || !streamDict || !curFmt || !availFmt || !availArray) {
        OSSafeReleaseNULL(availArray);
        OSSafeReleaseNULL(availFmt);
        OSSafeReleaseNULL(curFmt);
        OSSafeReleaseNULL(streamDict);
        OSSafeReleaseNULL(streams);
        return nullptr;
    }

    const bool ok = availArray->setObject(availFmt) &&
                    dictSetU32(streamDict, "stream ID", streamId) &&
                    dictSetU32(streamDict, "starting channel", 1u) &&
                    dictSetU32(streamDict, "terminal type", terminalType) &&
                    dictSetU32(streamDict, "buffer mapping options", 0u) &&
                    streamDict->setObject("current format", curFmt) &&
                    streamDict->setObject("available formats", availArray) &&
                    streams->setObject(streamDict);

    availArray->release();
    availFmt->release();
    curFmt->release();
    streamDict->release();
    if (!ok) {
        streams->release();
        return nullptr;
    }
    return streams;
}

static OSDictionary *makeLpcmFormatDict(bool includeRange)
{
    OSDictionary *fmt = OSDictionary::withCapacity(includeRange ? 9u : 8u);
    if (!fmt) {
        return nullptr;
    }
    // 48 kHz, 2 ch, 16-bit signed integer packed LPCM ('lpcm' = 0x6c70636d).
    // 21H461 IOAudio2Family & AudioHAL (HALS_IOA2UCDevice) encode "sample rate",
    // "min sample rate", and "max sample rate" as 64-bit Q32.32 fixed-point
    // (IOAudio2Fixed64: integer Hz in [63:32], fractional Hz in [31:0]).
    // format flags: kAudioFormatFlagIsSignedInteger (0x4) | kAudioFormatFlagIsPacked (0x8) = 0xC
    const uint64_t rateQ32 = static_cast<uint64_t>(48000u) << 32;
    bool ok = (includeRange
                   ? (dictSetU64(fmt, "min sample rate", rateQ32) &&
                      dictSetU64(fmt, "max sample rate", rateQ32))
                   : dictSetU64(fmt, "sample rate", rateQ32)) &&
              dictSetU32(fmt, "format ID", 0x6c70636du) &&
              dictSetU32(fmt, "format flags", 0x0cu) &&
              dictSetU32(fmt, "bytes per packet", 4u) &&
              dictSetU32(fmt, "frames per packet", 1u) &&
              dictSetU32(fmt, "bytes per frame", 4u) &&
              dictSetU32(fmt, "channels per frame", 2u) &&
              dictSetU32(fmt, "bits per channel", 16u);
    if (!ok) {
        fmt->release();
        return nullptr;
    }
    return fmt;
}

bool EnumaAudioHal::buildAudioProperties()
{
    const uint64_t rateQ32 = static_cast<uint64_t>(kSampleRate) << 32;
    bool ok = setProperty("IOUserClientClass", "IOAudio2DeviceUserClient") &&
              // Grant audiomxd/mediaserverd/coreaudiod past Sandbox.kext's pre-newUserClient
              // mac_iokit_check_open_service gate (EnumaAudioHal is not in Apple's compiled
              // sandbox profile; IOAudio2Device::newUserClient still enforces the
              // com.apple.private.audio.driver-host entitlement).
              setProperty("NativeSandboxGrantProcess", "audiomxd,mediaserverd,coreaudiod") &&
              setProperty("device UID", "EnumaSpeaker") &&
              setProperty("model UID", "EnumaSpeaker") &&
              setProperty("device name", "Enuma Speaker") &&
              setProperty("device manufacturer", "Xiaomi") &&
              setProperty("hidden", kOSBooleanFalse) &&
              setProperty("is private", kOSBooleanFalse) &&
              // Use 'thun' (Thunderbolt) rather than 'usb ': iPadOS VirtualAudio/CoreAudio
              // expects a USB parent/locationID for 'usb ' and Apple port descriptions for 'bltn',
              // whereas 'thun' is accepted as a standalone driver device (per UniXNU-sheng/evb10).
              setProperty("transport type", 0x7468756eULL, 32) &&  // 'thun'
              setProperty("clock domain", 0ULL, 32) &&
              setProperty("sample rate", rateQ32, 64) &&
              setProperty("io buffer frame size", static_cast<uint64_t>(kIoBufferFrames), 32) &&
              setProperty("output latency", 0ULL, 32) &&
              setProperty("output safety offset", 64ULL, 32) &&
              setProperty("enuma-accs", 1ULL, 32) &&
              setProperty("enuma-auto", 1ULL, 32);
    if (!ok) {
        return false;
    }

    // Custom properties required by iPadOS VirtualAudio to accept 'thun' routing:
    // 'accs' (0x61636373 -> "enuma-accs") and 'auto' (0x6175746f -> "enuma-auto").
    OSArray *customProps = OSArray::withCapacity(2u);
    OSDictionary *accsProp = OSDictionary::withCapacity(3u);
    OSDictionary *autoProp = OSDictionary::withCapacity(3u);
    if (!customProps || !accsProp || !autoProp) {
        OSSafeReleaseNULL(autoProp);
        OSSafeReleaseNULL(accsProp);
        OSSafeReleaseNULL(customProps);
        return false;
    }

    ok = dictSetU32(accsProp, "property selector", 0x61636373u) &&  // 'accs'
         dictSetStr(accsProp, "registry key", "enuma-accs") &&
         dictSetU32(accsProp, "driver tag", 1u) &&
         dictSetU32(autoProp, "property selector", 0x6175746fu) &&  // 'auto'
         dictSetStr(autoProp, "registry key", "enuma-auto") &&
         dictSetU32(autoProp, "driver tag", 2u) &&
         customProps->setObject(accsProp) &&
         customProps->setObject(autoProp) &&
         setProperty("custom property info", customProps);

    autoProp->release();
    accsProp->release();
    customProps->release();
    if (!ok) {
        return false;
    }

    // Output streams array: 1 stereo 48 kHz 16-bit LPCM speaker stream (ID 1, 'spkr').
    OSArray *outStreams = makeStreamArray(kStreamId, 0x73706b72u);
    if (!outStreams) {
        return false;
    }
    ok = setProperty("output streams", outStreams);
    outStreams->release();
    if (!ok) {
        return false;
    }

    // Controls array: ID 1 Volume ('levl'/'vlme'/'outp', 0..16 -> -64..0 dB)
    // and ID 2 Mute ('togl'/'mute'/'outp', 0/1).
    OSArray *controls = OSArray::withCapacity(2u);
    OSDictionary *volDict = OSDictionary::withCapacity(11u);
    OSArray *rangeMap = OSArray::withCapacity(1u);
    OSDictionary *rangeEntry = OSDictionary::withCapacity(4u);
    OSDictionary *muteDict = OSDictionary::withCapacity(6u);
    if (!controls || !volDict || !rangeMap || !rangeEntry || !muteDict) {
        OSSafeReleaseNULL(muteDict);
        OSSafeReleaseNULL(rangeEntry);
        OSSafeReleaseNULL(rangeMap);
        OSSafeReleaseNULL(volDict);
        OSSafeReleaseNULL(controls);
        return false;
    }

    // Range map: raw 0..16 -> -64.0 dB .. 0.0 dB (4.0 dB/step in Q32.32 fixed-point,
    // matching iPadOS 17.7.11 IOAudio2Family keys).
    const uint64_t startDbQ32 = static_cast<uint64_t>(static_cast<int64_t>(-64)) << 32;
    const uint64_t stepDbQ32  = static_cast<uint64_t>(4u) << 32;
    ok = dictSetU32(rangeEntry, "start int value", 0u) &&
         dictSetU32(rangeEntry, "integer steps", kVolMaxStep) &&
         dictSetU64(rangeEntry, "start db value", startDbQ32) &&
         dictSetU64(rangeEntry, "db per step", stepDbQ32) &&
         rangeMap->setObject(rangeEntry) &&
         dictSetU32(volDict, "control ID", kCtrlVolumeId) &&
         dictSetU32(volDict, "base class", 0x6c65766cu) &&  // 'levl'
         dictSetU32(volDict, "class", 0x766c6d65u) &&       // 'vlme'
         dictSetU32(volDict, "scope", 0x6f757470u) &&       // 'outp'
         dictSetU32(volDict, "element", 0u) &&
         dictSetU32(volDict, "value", mVolumeStep) &&
         dictSetU32(volDict, "minimum value", 0u) &&
         dictSetU32(volDict, "maximum value", kVolMaxStep) &&
         dictSetU32(volDict, "transfer function", 0u) &&
         volDict->setObject("read only", kOSBooleanFalse) &&
         volDict->setObject("range map", rangeMap) &&
         dictSetU32(muteDict, "control ID", kCtrlMuteId) &&
         dictSetU32(muteDict, "base class", 0x746f676cu) && // 'togl'
         dictSetU32(muteDict, "class", 0x6d757465u) &&      // 'mute'
         dictSetU32(muteDict, "scope", 0x6f757470u) &&      // 'outp'
         dictSetU32(muteDict, "element", 0u) &&
         muteDict->setObject("read only", kOSBooleanFalse) &&
         dictSetU32(muteDict, "value", mMuted ? 1u : 0u) &&
         controls->setObject(volDict) &&
         controls->setObject(muteDict) &&
         setProperty("controls", controls);

    if (ok) {
        OSSafeReleaseNULL(mVolControlDict);
        OSSafeReleaseNULL(mMuteControlDict);
        mVolControlDict = volDict;
        mVolControlDict->retain();
        mMuteControlDict = muteDict;
        mMuteControlDict->retain();
    }

    muteDict->release();
    rangeEntry->release();
    rangeMap->release();
    volDict->release();
    controls->release();
    return ok;
}

bool EnumaAudioHal::start(IOService *provider)
{
    mOutputBuffer = IOBufferMemoryDescriptor::withOptions(
        kIODirectionInOut | kIOMemoryKernelUserShared, kBufferBytes, 0x4000u);
    if (!mOutputBuffer) {
        return false;
    }
    if (void *bytes = mOutputBuffer->getBytesNoCopy()) {
        memset(bytes, 0, kBufferBytes);
    }

    if (!buildAudioProperties()) {
        OSSafeReleaseNULL(mOutputBuffer);
        return false;
    }

    if (!IOAudio2Device::start(provider)) {
        OSSafeReleaseNULL(mVolControlDict);
        OSSafeReleaseNULL(mMuteControlDict);
        OSSafeReleaseNULL(mOutputBuffer);
        return false;
    }

    IOWorkLoop *wl = getWorkLoop();
    if (wl) {
        mTimer = IOTimerEventSource::timerEventSource(this, &EnumaAudioHal::timerFired);
        if (mTimer && wl->addEventSource(mTimer) != kIOReturnSuccess) {
            OSSafeReleaseNULL(mTimer);
        }
    }

    enuma_audio_hal_diag[2] = mVolumeStep;
    enuma_audio_hal_diag[3] = mMuted ? 1u : 0u;
    return true;
}

void EnumaAudioHal::stop(IOService *provider)
{
    mRunning = false;
    enuma_audio_hal_diag[1] = 0u;
    if (mTimer) {
        mTimer->cancelTimeout();
        mTimer->disable();
        if (IOWorkLoop *wl = getWorkLoop()) {
            wl->removeEventSource(mTimer);
        }
        OSSafeReleaseNULL(mTimer);
    }
    IOAudio2Device::stop(provider);
}

void EnumaAudioHal::free()
{
    OSSafeReleaseNULL(mTimer);
    OSSafeReleaseNULL(mVolControlDict);
    OSSafeReleaseNULL(mMuteControlDict);
    OSSafeReleaseNULL(mOutputBuffer);
    IOAudio2Device::free();
}

IOReturn EnumaAudioHal::newUserClient(task_t owningTask, void *securityID,
                                      UInt32 type, OSDictionary *properties,
                                      IOUserClient **handler)
{
    const IOReturn rc = IOAudio2Device::newUserClient(owningTask, securityID,
                                                      type, properties, handler);
    if (mUserClientCalls < 0xFFFFu) {
        mUserClientCalls++;
    }
    if (rc != kIOReturnSuccess && mUserClientFails < 0xFFu) {
        mUserClientFails++;
    }
    enuma_audio_hal_diag[0] = (mUserClientCalls << 16) |
                              ((mUserClientFails & 0xFFu) << 8) |
                              (enuma_audio_hal_diag[0] & 0xFFu);
    return rc;
}

IOReturn EnumaAudioHal::getMemoryForOutputStream(uint32_t streamID,
                                                 IOOptionBits *options,
                                                 IOMemoryDescriptor **memory)
{
    if (streamID != kStreamId || !memory || !mOutputBuffer) {
        return kIOReturnBadArgument;
    }
    if (options) {
        *options = 0u;
    }
    mOutputBuffer->retain();
    *memory = mOutputBuffer;
    return kIOReturnSuccess;
}

IOReturn EnumaAudioHal::startIO()
{
    const IOReturn rc = IOAudio2Device::startIO();
    if (rc != kIOReturnSuccess) {
        return rc;
    }
    mRunning = true;
    mSampleTime = 0u;
    mHostTime = mach_absolute_time();
    if (IOAudio2DeviceStatus *st = getStatusBuffer()) {
        st->mHostTime = mHostTime;
        st->mSampleTime = mSampleTime;
        __asm__ volatile("dmb ishst" ::: "memory");
        st->mTimestampSeed = st->mTimestampSeed + 1ULL;
        __asm__ volatile("dmb ishst" ::: "memory");
    }
    if (mTimer) {
        mTimer->setTimeoutUS(kTimerPeriodUs);
    }
    enuma_audio_set_io_active(1);
    enuma_audio_hal_diag[1] = 1u;
    enuma_audio_hal_diag[4] = enuma_audio_hal_diag[4] + 1u;
    return kIOReturnSuccess;
}

IOReturn EnumaAudioHal::stopIO()
{
    mRunning = false;
    enuma_audio_hal_diag[1] = 0u;
    if (mTimer) {
        mTimer->cancelTimeout();
    }
    enuma_audio_set_io_active(0);
    return IOAudio2Device::stopIO();
}

IOReturn EnumaAudioHal::setControlValue(uint32_t controlID, uint32_t value,
                                        uint32_t *outValue)
{
    if (controlID == kCtrlVolumeId) {
        if (value > kVolMaxStep) {
            value = kVolMaxStep;
        }
        mVolumeStep = value;
        const int32_t db_q8 = (-64 + static_cast<int32_t>(value) * 4) * 256;
        (void)enuma_audio_set_volume(db_q8);
        if (mVolControlDict) {
            (void)dictSetU32(mVolControlDict, "value", value);
        }
        if (outValue) {
            *outValue = value;
        }
        enuma_audio_hal_diag[2] = value;
        enuma_audio_hal_diag[5] = enuma_audio_hal_diag[5] + 1u;
        return kIOReturnSuccess;
    }
    if (controlID == kCtrlMuteId) {
        const uint32_t muted = (value != 0u) ? 1u : 0u;
        mMuted = (muted != 0u);
        (void)enuma_audio_set_mute(static_cast<int>(muted));
        if (mMuteControlDict) {
            (void)dictSetU32(mMuteControlDict, "value", muted);
        }
        if (outValue) {
            *outValue = muted;
        }
        enuma_audio_hal_diag[3] = muted;
        enuma_audio_hal_diag[5] = enuma_audio_hal_diag[5] + 1u;
        return kIOReturnSuccess;
    }
    return kIOReturnUnsupported;
}

void EnumaAudioHal::timerFired(OSObject *owner, IOTimerEventSource *sender)
{
    auto *self = OSDynamicCast(EnumaAudioHal, owner);
    if (!self || !self->mRunning) {
        return;
    }
    if (self->mOutputBuffer) {
        const auto *pcm = static_cast<const int16_t *>(self->mOutputBuffer->getBytesNoCopy());
        if (pcm) {
            enuma_audio_submit_stereo_pcm(pcm, kIoBufferFrames);
        }
    }
    self->mSampleTime += kIoBufferFrames;
    self->mHostTime = mach_absolute_time();
    if (IOAudio2DeviceStatus *st = self->getStatusBuffer()) {
        st->mHostTime = self->mHostTime;
        __asm__ volatile("dmb ishst" ::: "memory");
        st->mSampleTime = self->mSampleTime;
        __asm__ volatile("dmb ishst" ::: "memory");
    }
    if (sender) {
        sender->setTimeoutUS(kTimerPeriodUs);
    }
}

extern "C" IOService *enuma_audio_hal_allocate(void)
{
    return OSTypeAlloc(EnumaAudioHal);
}

extern "C" unsigned enuma_audio_hal_instance_size(void)
{
    return static_cast<unsigned>(sizeof(EnumaAudioHal));
}
