// SPDX-License-Identifier: BSD-2-Clause-Patent
// EnumaAudioPlugIn.c: CoreAudio AudioServerPlugIn (HAL) for enuma (SM8250-AC, iPadOS 17.7.11).
// Exposes a Built-In Speaker output device (48 kHz stereo, volume + mute controls) so
// audiomxd / MediaExperience / AVSystemController un-grey the Control Center volume slider
// and route speaker volume/mute changes to kernel EnumaAudioDriver.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Exact Darwin arm64 pthread_mutex_t ABI (64 bytes, _PTHREAD_MUTEX_SIG_init = 0x32AAABA7)
typedef struct _opaque_pthread_mutex_t {
    long __sig;
    char __opaque[56];
} pthread_mutex_t;

#define PTHREAD_MUTEX_INITIALIZER { 0x32AAABA7L, { 0 } }

extern int   pthread_mutex_lock(pthread_mutex_t *mutex);
extern int   pthread_mutex_unlock(pthread_mutex_t *mutex);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);

// ---------------------------------------------------------------------------
// Minimal ABI-exact CoreFoundation / CoreAudio / Mach / IOKit declarations
// (avoids external iOS SDK header dependency on Linux cross-build hosts)
// ---------------------------------------------------------------------------

typedef uint8_t  Boolean;
typedef int32_t  OSStatus;
typedef int32_t  SInt32;
typedef uint32_t UInt32;
typedef int64_t  SInt64;
typedef uint64_t UInt64;
typedef float    Float32;
typedef double   Float64;
typedef int32_t  HRESULT;
typedef uint32_t ULONG;
typedef void    *LPVOID;
typedef int32_t  pid_t;
typedef int64_t  CFIndex;
typedef uint32_t CFStringEncoding;
typedef uint32_t mach_port_t;
typedef uint32_t io_object_t;
typedef io_object_t io_registry_entry_t;
typedef io_object_t io_service_t;
typedef int32_t  kern_return_t;

typedef const void *CFTypeRef;
typedef const struct __CFAllocator *CFAllocatorRef;
typedef const struct __CFUUID *CFUUIDRef;
typedef const struct __CFString *CFStringRef;
typedef const struct __CFDictionary *CFDictionaryRef;
typedef struct __CFDictionary *CFMutableDictionaryRef;
typedef const struct __CFNumber *CFNumberRef;
typedef const struct __CFBoolean *CFBooleanRef;
typedef CFTypeRef CFPropertyListRef;

typedef struct {
    uint8_t byte0, byte1, byte2, byte3;
    uint8_t byte4, byte5, byte6, byte7;
    uint8_t byte8, byte9, byte10, byte11;
    uint8_t byte12, byte13, byte14, byte15;
} CFUUIDBytes;

typedef CFUUIDBytes REFIID;

typedef struct {
    uint32_t numer;
    uint32_t denom;
} mach_timebase_info_data_t;

enum {
    kCFStringEncodingUTF8 = 0x08000100u,
    kCFNumberSInt32Type   = 3,
};

extern const CFAllocatorRef kCFAllocatorDefault;
extern const CFBooleanRef   kCFBooleanTrue;
extern const CFBooleanRef   kCFBooleanFalse;
extern const char           kCFTypeDictionaryKeyCallBacks[];
extern const char           kCFTypeDictionaryValueCallBacks[];

extern CFUUIDRef CFUUIDGetConstantUUIDWithBytes(
    CFAllocatorRef alloc,
    uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3,
    uint8_t b4, uint8_t b5, uint8_t b6, uint8_t b7,
    uint8_t b8, uint8_t b9, uint8_t b10, uint8_t b11,
    uint8_t b12, uint8_t b13, uint8_t b14, uint8_t b15);
extern CFUUIDRef CFUUIDCreateFromUUIDBytes(CFAllocatorRef alloc, CFUUIDBytes bytes);
extern Boolean   CFEqual(CFTypeRef cf1, CFTypeRef cf2);
extern void      CFRelease(CFTypeRef cf);
extern CFStringRef CFStringCreateWithCString(CFAllocatorRef alloc, const char *cStr,
                                             CFStringEncoding encoding);
extern CFNumberRef CFNumberCreate(CFAllocatorRef allocator, CFIndex theType, const void *valuePtr);
extern CFMutableDictionaryRef CFDictionaryCreateMutable(
    CFAllocatorRef allocator, CFIndex capacity,
    const void *keyCallBacks, const void *valueCallBacks);
extern void CFDictionarySetValue(CFMutableDictionaryRef theDict, const void *key, const void *value);

extern uint64_t      mach_absolute_time(void);
extern kern_return_t mach_timebase_info(mach_timebase_info_data_t *info);
extern mach_port_t   mach_task_self_;

typedef io_object_t  io_connect_t;
extern CFMutableDictionaryRef IOServiceMatching(const char *name);
extern io_service_t  IOServiceGetMatchingService(mach_port_t mainPort, CFDictionaryRef matching);
extern kern_return_t IORegistryEntrySetCFProperties(io_registry_entry_t entry,
                                                    CFTypeRef properties);
extern kern_return_t IOServiceOpen(io_service_t service, mach_port_t owningTask,
                                   uint32_t type, io_connect_t *connect);
extern kern_return_t IOServiceClose(io_connect_t connect);
extern kern_return_t IOConnectCallStructMethod(io_connect_t connection, uint32_t selector,
                                               const void *inputStruct, size_t inputStructCnt,
                                               void *outputStruct, size_t *outputStructCnt);
extern kern_return_t IOObjectRelease(io_object_t object);

// ---------------------------------------------------------------------------
// CoreAudio / AudioServerPlugIn ABI definitions
// ---------------------------------------------------------------------------

#define FOURCC(a, b, c, d) \
    (((UInt32)(uint8_t)(a) << 24) | ((UInt32)(uint8_t)(b) << 16) | \
     ((UInt32)(uint8_t)(c) << 8)  |  (UInt32)(uint8_t)(d))

typedef UInt32 AudioObjectID;
typedef UInt32 AudioClassID;
typedef UInt32 AudioObjectPropertySelector;
typedef UInt32 AudioObjectPropertyScope;
typedef UInt32 AudioObjectPropertyElement;

typedef struct AudioObjectPropertyAddress {
    AudioObjectPropertySelector mSelector;
    AudioObjectPropertyScope    mScope;
    AudioObjectPropertyElement  mElement;
} AudioObjectPropertyAddress;

typedef struct AudioValueRange {
    Float64 mMinimum;
    Float64 mMaximum;
} AudioValueRange;

typedef struct AudioStreamBasicDescription {
    Float64 mSampleRate;
    UInt32  mFormatID;
    UInt32  mFormatFlags;
    UInt32  mBytesPerPacket;
    UInt32  mFramesPerPacket;
    UInt32  mBytesPerFrame;
    UInt32  mChannelsPerFrame;
    UInt32  mBitsPerChannel;
    UInt32  mReserved;
} AudioStreamBasicDescription;

typedef struct AudioStreamRangedDescription {
    AudioStreamBasicDescription mFormat;
    AudioValueRange             mSampleRateRange;
} AudioStreamRangedDescription;

typedef struct AudioChannelDescription {
    UInt32  mChannelLabel;
    UInt32  mChannelFlags;
    Float32 mCoordinates[3];
} AudioChannelDescription;

typedef struct AudioChannelLayout {
    UInt32                  mChannelLayoutTag;
    UInt32                  mChannelBitmap;
    UInt32                  mNumberChannelDescriptions;
    AudioChannelDescription mChannelDescriptions[1];
} AudioChannelLayout;

typedef struct AudioServerPlugInClientInfo {
    UInt32      mClientID;
    pid_t       mProcessID;
    Boolean     mIsNativeEndian;
    CFStringRef mBundleID;
} AudioServerPlugInClientInfo;

typedef struct AudioServerPlugInIOCycleInfo AudioServerPlugInIOCycleInfo;

typedef const struct AudioServerPlugInHostInterface *AudioServerPlugInHostRef;
typedef struct AudioServerPlugInDriverInterface    **AudioServerPlugInDriverRef;

typedef struct AudioServerPlugInHostInterface {
    OSStatus (*PropertiesChanged)(AudioServerPlugInHostRef inHost, AudioObjectID inObjectID,
                                  UInt32 inNumberAddresses,
                                  const AudioObjectPropertyAddress *inAddresses);
    OSStatus (*CopyFromStorage)(AudioServerPlugInHostRef inHost, CFStringRef inKey,
                                CFPropertyListRef *outData);
    OSStatus (*WriteToStorage)(AudioServerPlugInHostRef inHost, CFStringRef inKey,
                               CFPropertyListRef inData);
    OSStatus (*DeleteFromStorage)(AudioServerPlugInHostRef inHost, CFStringRef inKey);
    OSStatus (*RequestDeviceConfigurationChange)(AudioServerPlugInHostRef inHost,
                                                 AudioObjectID inDeviceObjectID,
                                                 UInt64 inChangeAction, void *inChangeInfo);
} AudioServerPlugInHostInterface;

typedef struct AudioServerPlugInDriverInterface {
    void    *_reserved;
    HRESULT  (*QueryInterface)(void *inDriver, REFIID inUUID, LPVOID *outInterface);
    ULONG    (*AddRef)(void *inDriver);
    ULONG    (*Release)(void *inDriver);
    OSStatus (*Initialize)(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost);
    OSStatus (*CreateDevice)(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription,
                             const AudioServerPlugInClientInfo *inClientInfo,
                             AudioObjectID *outDeviceObjectID);
    OSStatus (*DestroyDevice)(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID);
    OSStatus (*AddDeviceClient)(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                const AudioServerPlugInClientInfo *inClientInfo);
    OSStatus (*RemoveDeviceClient)(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                   const AudioServerPlugInClientInfo *inClientInfo);
    OSStatus (*PerformDeviceConfigurationChange)(AudioServerPlugInDriverRef inDriver,
                                                 AudioObjectID inDeviceObjectID,
                                                 UInt64 inChangeAction, void *inChangeInfo);
    OSStatus (*AbortDeviceConfigurationChange)(AudioServerPlugInDriverRef inDriver,
                                               AudioObjectID inDeviceObjectID,
                                               UInt64 inChangeAction, void *inChangeInfo);
    Boolean  (*HasProperty)(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                            pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress);
    OSStatus (*IsPropertySettable)(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                   pid_t inClientProcessID,
                                   const AudioObjectPropertyAddress *inAddress,
                                   Boolean *outIsSettable);
    OSStatus (*GetPropertyDataSize)(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                    pid_t inClientProcessID,
                                    const AudioObjectPropertyAddress *inAddress,
                                    UInt32 inQualifierDataSize, const void *inQualifierData,
                                    UInt32 *outDataSize);
    OSStatus (*GetPropertyData)(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                pid_t inClientProcessID,
                                const AudioObjectPropertyAddress *inAddress,
                                UInt32 inQualifierDataSize, const void *inQualifierData,
                                UInt32 inDataSize, UInt32 *outDataSize, void *outData);
    OSStatus (*SetPropertyData)(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                pid_t inClientProcessID,
                                const AudioObjectPropertyAddress *inAddress,
                                UInt32 inQualifierDataSize, const void *inQualifierData,
                                UInt32 inDataSize, const void *inData);
    OSStatus (*StartIO)(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                        UInt32 inClientID);
    OSStatus (*StopIO)(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                       UInt32 inClientID);
    OSStatus (*GetZeroTimeStamp)(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                 UInt32 inClientID, Float64 *outSampleTime, UInt64 *outHostTime,
                                 UInt64 *outSeed);
    OSStatus (*WillDoIOOperation)(AudioServerPlugInDriverRef inDriver,
                                  AudioObjectID inDeviceObjectID, UInt32 inClientID,
                                  UInt32 inOperationID, Boolean *outWillDo,
                                  Boolean *outWillDoInPlace);
    OSStatus (*BeginIOOperation)(AudioServerPlugInDriverRef inDriver,
                                 AudioObjectID inDeviceObjectID, UInt32 inClientID,
                                 UInt32 inOperationID, UInt32 inIOBufferFrameSize,
                                 const AudioServerPlugInIOCycleInfo *inIOCycleInfo);
    OSStatus (*DoIOOperation)(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                              AudioObjectID inStreamObjectID, UInt32 inClientID,
                              UInt32 inOperationID, UInt32 inIOBufferFrameSize,
                              const AudioServerPlugInIOCycleInfo *inIOCycleInfo,
                              void *ioMainBuffer, void *ioSecondaryBuffer);
    OSStatus (*EndIOOperation)(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                               UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize,
                               const AudioServerPlugInIOCycleInfo *inIOCycleInfo);
} AudioServerPlugInDriverInterface;

// Error codes
enum {
    kAudioHardwareNoError                = 0,
    kAudioHardwareNotRunningError        = (OSStatus)FOURCC('s','t','o','p'),
    kAudioHardwareUnspecifiedError       = (OSStatus)FOURCC('w','h','a','t'),
    kAudioHardwareUnknownPropertyError   = (OSStatus)FOURCC('w','h','o','?'),
    kAudioHardwareBadPropertySizeError   = (OSStatus)FOURCC('!','s','i','z'),
    kAudioHardwareIllegalOperationError  = (OSStatus)FOURCC('n','o','p','e'),
    kAudioHardwareBadObjectError         = (OSStatus)FOURCC('!','o','b','j'),
    kAudioHardwareBadDeviceError         = (OSStatus)FOURCC('!','d','e','v'),
    kAudioHardwareBadStreamError         = (OSStatus)FOURCC('!','s','t','r'),
    kAudioHardwareUnsupportedOperationError = (OSStatus)FOURCC('u','n','o','p'),
};

#define S_OK           ((HRESULT)0x00000000)
#define E_NOINTERFACE  ((HRESULT)0x80000004L)

// Class IDs
enum {
    kAudioObjectClassID          = FOURCC('a','o','b','j'),
    kAudioPlugInClassID          = FOURCC('a','p','l','g'),
    kAudioDeviceClassID          = FOURCC('a','d','e','v'),
    kAudioStreamClassID          = FOURCC('a','s','t','r'),
    kAudioControlClassID         = FOURCC('a','c','t','l'),
    kAudioLevelControlClassID    = FOURCC('l','e','v','l'),
    kAudioVolumeControlClassID   = FOURCC('v','l','m','e'),
    kAudioBooleanControlClassID  = FOURCC('t','o','g','l'),
    kAudioMuteControlClassID     = FOURCC('m','u','t','e'),
};

// Scopes & elements
enum {
    kAudioObjectPropertyScopeGlobal   = FOURCC('g','l','o','b'),
    kAudioObjectPropertyScopeInput    = FOURCC('i','n','p','t'),
    kAudioObjectPropertyScopeOutput   = FOURCC('o','u','t','p'),
    kAudioObjectPropertyScopeWildcard = FOURCC('*','*','*','*'),
    kAudioObjectPropertyElementMain   = 0u,
};

// Common Object properties
enum {
    kAudioObjectPropertyBaseClass            = FOURCC('b','c','l','s'),
    kAudioObjectPropertyClass                = FOURCC('c','l','a','s'),
    kAudioObjectPropertyOwner                = FOURCC('s','t','d','v'),
    kAudioObjectPropertyName                 = FOURCC('l','n','a','m'),
    kAudioObjectPropertyManufacturer         = FOURCC('l','m','a','k'),
    kAudioObjectPropertyOwnedObjects         = FOURCC('o','w','n','d'),
    kAudioObjectPropertyControlList          = FOURCC('c','t','r','l'),
    kAudioObjectPropertyCustomPropertyInfoList = FOURCC('c','u','s','t'),
};

// PlugIn properties
enum {
    kAudioPlugInPropertyDeviceList              = FOURCC('d','e','v','#'),
    kAudioPlugInPropertyTranslateUIDToDevice    = FOURCC('u','i','d','d'),
    kAudioPlugInPropertyBoxList                 = FOURCC('b','o','x','#'),
    kAudioPlugInPropertyClockDeviceList         = FOURCC('c','l','k','#'),
    kAudioPlugInPropertyResourceBundle          = FOURCC('r','s','r','c'),
    kAudioObjectPlugInObject                    = 1u,
};

// Device properties
enum {
    kAudioDevicePropertyDeviceUID                  = FOURCC('u','i','d',' '),
    kAudioDevicePropertyModelUID                   = FOURCC('m','u','i','d'),
    kAudioDevicePropertyTransportType              = FOURCC('t','r','a','n'),
    kAudioDevicePropertyRelatedDevices             = FOURCC('a','k','i','n'),
    kAudioDevicePropertyClockDomain                = FOURCC('c','l','k','d'),
    kAudioDevicePropertyClockAlgorithm             = FOURCC('c','l','k','a'),
    kAudioDevicePropertyDeviceIsAlive              = FOURCC('l','i','v','n'),
    kAudioDevicePropertyDeviceIsRunning            = FOURCC('g','o','i','n'),
    kAudioDevicePropertyDeviceCanBeDefaultDevice   = FOURCC('d','f','l','t'),
    kAudioDevicePropertyDeviceCanBeDefaultSystemDevice = FOURCC('s','f','l','t'),
    kAudioDevicePropertyLatency                    = FOURCC('l','t','n','c'),
    kAudioDevicePropertyStreams                    = FOURCC('s','t','m','#'),
    kAudioDevicePropertySafetyOffset               = FOURCC('s','a','f','t'),
    kAudioDevicePropertyNominalSampleRate          = FOURCC('n','s','r','t'),
    kAudioDevicePropertyAvailableNominalSampleRates = FOURCC('n','s','r','#'),
    kAudioDevicePropertyIsHidden                   = FOURCC('h','i','d','n'),
    kAudioDevicePropertyZeroTimeStampPeriod        = FOURCC('r','i','n','g'),
    kAudioDevicePropertyClockIsStable              = FOURCC('c','s','t','b'),
    kAudioDevicePropertyPreferredChannelsForStereo = FOURCC('d','c','h','2'),
    kAudioDevicePropertyPreferredChannelLayout     = FOURCC('s','r','n','d'),
    kAudioDevicePropertyAccs                       = FOURCC('a','c','c','s'),
    kAudioDevicePropertyAuto                       = FOURCC('a','u','t','o'),
    kAudioDeviceTransportTypeThunderbolt           = FOURCC('t','h','u','n'),
    kAudioDeviceClockAlgorithmRaw                  = FOURCC('r','a','w','c'),
};

// Stream properties
enum {
    kAudioStreamPropertyIsActive                = FOURCC('s','a','c','t'),
    kAudioStreamPropertyDirection               = FOURCC('s','d','i','r'),
    kAudioStreamPropertyTerminalType            = FOURCC('t','e','r','m'),
    kAudioStreamPropertyStartingChannel         = FOURCC('s','c','h','n'),
    kAudioStreamPropertyLatency                 = FOURCC('l','t','n','c'),
    kAudioStreamPropertyVirtualFormat           = FOURCC('s','f','m','t'),
    kAudioStreamPropertyAvailableVirtualFormats = FOURCC('s','f','m','a'),
    kAudioStreamPropertyPhysicalFormat          = FOURCC('p','f','t',' '),
    kAudioStreamPropertyAvailablePhysicalFormats = FOURCC('p','f','t','a'),
    kAudioStreamTerminalTypeSpeaker             = FOURCC('s','p','k','r'),
    kAudioFormatLinearPCM                       = FOURCC('l','p','c','m'),
    kAudioFormatFlagIsFloat                     = (1u << 0),
    kAudioFormatFlagIsPacked                    = (1u << 3),
    kAudioChannelLayoutTag_Stereo               = (101u << 16) | 2u,
};

// Control properties
enum {
    kAudioControlPropertyScope                      = FOURCC('c','s','c','p'),
    kAudioControlPropertyElement                    = FOURCC('c','e','l','m'),
    kAudioLevelControlPropertyScalarValue           = FOURCC('l','c','s','v'),
    kAudioLevelControlPropertyDecibelValue          = FOURCC('l','c','d','v'),
    kAudioLevelControlPropertyDecibelRange          = FOURCC('l','c','d','r'),
    kAudioLevelControlPropertyConvertScalarToDecibels = FOURCC('l','c','s','d'),
    kAudioLevelControlPropertyConvertDecibelsToScalar = FOURCC('l','c','d','s'),
    kAudioBooleanControlPropertyValue               = FOURCC('b','c','v','l'),
};

// IO Operations
enum {
    kAudioServerPlugInIOOperationWriteMix = FOURCC('m','i','x',' '),
};

// ---------------------------------------------------------------------------
// Object IDs & Constants
// ---------------------------------------------------------------------------

enum {
    kObjectID_PlugIn               = kAudioObjectPlugInObject, // 1
    kObjectID_Device               = 2u,
    kObjectID_Stream_Output        = 3u,
    kObjectID_Volume_Output_Master = 4u,
    kObjectID_Mute_Output_Master   = 5u,
};

#define ENUMA_SAMPLE_RATE        48000.0
#define ENUMA_CHANNELS           2u
#define ENUMA_ZERO_TS_PERIOD     512u
#define ENUMA_SAFETY_OFFSET      64u
#define ENUMA_VOLUME_MIN_DB      (-64.0f)
#define ENUMA_VOLUME_MAX_DB      (0.0f)
#define ENUMA_DEVICE_UID         "EnumaSpeaker_UID"
#define ENUMA_MODEL_UID          "EnumaSpeaker_ModelUID"
#define ENUMA_DEVICE_NAME        "iPad Speakers"
#define ENUMA_MANUFACTURER       "Xiaomi"

// ---------------------------------------------------------------------------
// Global Plugin State
// ---------------------------------------------------------------------------

static pthread_mutex_t          gStateLock = PTHREAD_MUTEX_INITIALIZER;
static AudioServerPlugInHostRef gHost = NULL;
static ULONG                    gRefCount = 0;

static UInt32   gIOClientCount = 0;
static UInt64   gAnchorHostTime = 0;
static UInt64   gTimestampSeed = 1;
static Float64  gHostTicksPerFrame = 0.0;

static Float32  gVolumeScalar = 0.75f;  // -16.0 dB default
static Boolean  gMuted = 0;
static Boolean  gStreamActive = 1;
static io_service_t gKernelAudioSvc = 0;
static io_connect_t gKernelAudioConn = 0;

#define ENUMA_AUDIO_SEL_START_IO      0u
#define ENUMA_AUDIO_SEL_STOP_IO       1u
#define ENUMA_AUDIO_SEL_WRITE_PCM_S16 2u
#define ENUMA_PCM_CHUNK_FRAMES        512u

// ---------------------------------------------------------------------------
// Kernel EnumaAudioDriver Bridge (IORegistryEntrySetCFProperties + IOUserClient)
// ---------------------------------------------------------------------------

static io_service_t get_kernel_audio_service_locked(void)
{
    if (gKernelAudioSvc != 0) {
        return gKernelAudioSvc;
    }
    CFMutableDictionaryRef matching = IOServiceMatching("EnumaAudioDriver");
    if (!matching) {
        return 0;
    }
    gKernelAudioSvc = IOServiceGetMatchingService(0, matching);
    return gKernelAudioSvc;
}

static io_connect_t get_kernel_audio_conn_locked(void)
{
    io_connect_t conn = __atomic_load_n(&gKernelAudioConn, __ATOMIC_ACQUIRE);
    if (conn != 0) {
        return conn;
    }
    io_service_t svc = get_kernel_audio_service_locked();
    if (svc == 0) {
        return 0;
    }
    io_connect_t opened = 0;
    if (IOServiceOpen(svc, mach_task_self_, 0u, &opened) == 0 && opened != 0) {
        __atomic_store_n(&gKernelAudioConn, opened, __ATOMIC_RELEASE);
        return opened;
    }
    return 0;
}

static void kernel_notify_io_locked(Boolean active)
{
    io_connect_t conn = get_kernel_audio_conn_locked();
    if (conn == 0) {
        return;
    }
    uint32_t sel = active ? ENUMA_AUDIO_SEL_START_IO : ENUMA_AUDIO_SEL_STOP_IO;
    kern_return_t kr = IOConnectCallStructMethod(conn, sel, NULL, 0u, NULL, NULL);
    if (kr != 0) {
        __atomic_store_n(&gKernelAudioConn, 0, __ATOMIC_RELEASE);
        IOServiceClose(conn);
    }
}

static void kernel_sync_volume_locked(Float32 scalar)
{
    io_service_t svc = get_kernel_audio_service_locked();
    if (svc == 0) {
        return;
    }
    Float32 db = ENUMA_VOLUME_MIN_DB + scalar * (ENUMA_VOLUME_MAX_DB - ENUMA_VOLUME_MIN_DB);
    SInt32 db_q8 = (SInt32)(db * 256.0f);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1,
        kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    CFStringRef key = CFStringCreateWithCString(kCFAllocatorDefault, "volume", kCFStringEncodingUTF8);
    CFNumberRef val = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &db_q8);
    if (dict && key && val) {
        CFDictionarySetValue(dict, key, val);
        kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
        if (kr != 0) {
            IOObjectRelease(gKernelAudioSvc);
            gKernelAudioSvc = 0;
        }
    }
    if (val) CFRelease(val);
    if (key) CFRelease(key);
    if (dict) CFRelease(dict);
}

static void kernel_sync_mute_locked(Boolean muted)
{
    io_service_t svc = get_kernel_audio_service_locked();
    if (svc == 0) {
        return;
    }
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1,
        kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    CFStringRef key = CFStringCreateWithCString(kCFAllocatorDefault, "mute", kCFStringEncodingUTF8);
    if (dict && key) {
        CFDictionarySetValue(dict, key, muted ? (const void *)kCFBooleanTrue : (const void *)kCFBooleanFalse);
        kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
        if (kr != 0) {
            IOObjectRelease(gKernelAudioSvc);
            gKernelAudioSvc = 0;
        }
    }
    if (key) CFRelease(key);
    if (dict) CFRelease(dict);
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static Float32 scalar_to_db(Float32 s)
{
    if (s < 0.0f) s = 0.0f;
    if (s > 1.0f) s = 1.0f;
    return ENUMA_VOLUME_MIN_DB + s * (ENUMA_VOLUME_MAX_DB - ENUMA_VOLUME_MIN_DB);
}

static Float32 db_to_scalar(Float32 db)
{
    if (db <= ENUMA_VOLUME_MIN_DB) return 0.0f;
    if (db >= ENUMA_VOLUME_MAX_DB) return 1.0f;
    return (db - ENUMA_VOLUME_MIN_DB) / (ENUMA_VOLUME_MAX_DB - ENUMA_VOLUME_MIN_DB);
}

static AudioStreamBasicDescription make_float32_stereo_asbd(void)
{
    AudioStreamBasicDescription d;
    memset(&d, 0, sizeof(d));
    d.mSampleRate       = ENUMA_SAMPLE_RATE;
    d.mFormatID         = kAudioFormatLinearPCM;
    d.mFormatFlags      = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    d.mBytesPerPacket   = ENUMA_CHANNELS * sizeof(Float32);
    d.mFramesPerPacket  = 1u;
    d.mBytesPerFrame    = ENUMA_CHANNELS * sizeof(Float32);
    d.mChannelsPerFrame = ENUMA_CHANNELS;
    d.mBitsPerChannel   = 32u;
    return d;
}

static void init_host_ticks_per_frame(void)
{
    mach_timebase_info_data_t tb = {1, 1};
    (void)mach_timebase_info(&tb);
    if (tb.numer == 0 || tb.denom == 0) {
        tb.numer = 1;
        tb.denom = 1;
    }
    // ns per host tick = numer / denom -> host ticks per second = 1e9 * denom / numer
    Float64 ticks_per_sec = 1000000000.0 * ((Float64)tb.denom / (Float64)tb.numer);
    gHostTicksPerFrame = ticks_per_sec / ENUMA_SAMPLE_RATE;
}

// ---------------------------------------------------------------------------
// Forward declaration of the driver vtable
// ---------------------------------------------------------------------------

static AudioServerPlugInDriverInterface  gDriverInterface;
static AudioServerPlugInDriverInterface *gDriverInterfacePtr = &gDriverInterface;

// ---------------------------------------------------------------------------
// COM IUnknown
// ---------------------------------------------------------------------------

static HRESULT Enuma_QueryInterface(void *inDriver, REFIID inUUID, LPVOID *outInterface)
{
    if (!outInterface) {
        return E_NOINTERFACE;
    }
    *outInterface = NULL;

    CFUUIDRef req = CFUUIDCreateFromUUIDBytes(kCFAllocatorDefault, inUUID);
    if (!req) {
        return E_NOINTERFACE;
    }

    // IUnknown: 00000000-0000-0000-C000-000000000046
    CFUUIDRef iunknown = CFUUIDGetConstantUUIDWithBytes(
        kCFAllocatorDefault,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
    // kAudioServerPlugInDriverInterfaceUUID: EEA5773D-CC43-49F1-8E00-8F96E7D23B17
    CFUUIDRef driverIface = CFUUIDGetConstantUUIDWithBytes(
        kCFAllocatorDefault,
        0xEE, 0xA5, 0x77, 0x3D, 0xCC, 0x43, 0x49, 0xF1,
        0x8E, 0x00, 0x8F, 0x96, 0xE7, 0xD2, 0x3B, 0x17);

    Boolean match = CFEqual(req, iunknown) || CFEqual(req, driverIface);
    CFRelease(req);

    if (match) {
        gDriverInterface.AddRef(inDriver);
        *outInterface = &gDriverInterfacePtr;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG Enuma_AddRef(void *inDriver)
{
    (void)inDriver;
    pthread_mutex_lock(&gStateLock);
    ULONG r = ++gRefCount;
    pthread_mutex_unlock(&gStateLock);
    return r;
}

static ULONG Enuma_Release(void *inDriver)
{
    (void)inDriver;
    pthread_mutex_lock(&gStateLock);
    ULONG r = (gRefCount > 0) ? --gRefCount : 0;
    pthread_mutex_unlock(&gStateLock);
    return r;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

static OSStatus Enuma_Initialize(AudioServerPlugInDriverRef inDriver,
                                 AudioServerPlugInHostRef inHost)
{
    (void)inDriver;
    pthread_mutex_lock(&gStateLock);
    gHost = inHost;
    init_host_ticks_per_frame();
    kernel_sync_volume_locked(gVolumeScalar);
    kernel_sync_mute_locked(gMuted);
    pthread_mutex_unlock(&gStateLock);
    return kAudioHardwareNoError;
}

static OSStatus Enuma_CreateDevice(AudioServerPlugInDriverRef inDriver,
                                   CFDictionaryRef inDescription,
                                   const AudioServerPlugInClientInfo *inClientInfo,
                                   AudioObjectID *outDeviceObjectID)
{
    (void)inDriver; (void)inDescription; (void)inClientInfo; (void)outDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus Enuma_DestroyDevice(AudioServerPlugInDriverRef inDriver,
                                    AudioObjectID inDeviceObjectID)
{
    (void)inDriver; (void)inDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus Enuma_AddDeviceClient(AudioServerPlugInDriverRef inDriver,
                                      AudioObjectID inDeviceObjectID,
                                      const AudioServerPlugInClientInfo *inClientInfo)
{
    (void)inDriver; (void)inClientInfo;
    return (inDeviceObjectID == kObjectID_Device) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static OSStatus Enuma_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver,
                                         AudioObjectID inDeviceObjectID,
                                         const AudioServerPlugInClientInfo *inClientInfo)
{
    (void)inDriver; (void)inClientInfo;
    return (inDeviceObjectID == kObjectID_Device) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static OSStatus Enuma_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver,
                                                       AudioObjectID inDeviceObjectID,
                                                       UInt64 inChangeAction,
                                                       void *inChangeInfo)
{
    (void)inDriver; (void)inChangeAction; (void)inChangeInfo;
    return (inDeviceObjectID == kObjectID_Device) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static OSStatus Enuma_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver,
                                                     AudioObjectID inDeviceObjectID,
                                                     UInt64 inChangeAction,
                                                     void *inChangeInfo)
{
    (void)inDriver; (void)inChangeAction; (void)inChangeInfo;
    return (inDeviceObjectID == kObjectID_Device) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

// ---------------------------------------------------------------------------
// Property Discovery
// ---------------------------------------------------------------------------

static Boolean has_plugin_property(const AudioObjectPropertyAddress *addr)
{
    switch (addr->mSelector) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioObjectPropertyManufacturer:
    case kAudioObjectPropertyOwnedObjects:
    case kAudioObjectPropertyCustomPropertyInfoList:
    case kAudioPlugInPropertyDeviceList:
    case kAudioPlugInPropertyTranslateUIDToDevice:
    case kAudioPlugInPropertyBoxList:
    case kAudioPlugInPropertyClockDeviceList:
    case kAudioPlugInPropertyResourceBundle:
        return 1;
    default:
        return 0;
    }
}

static Boolean has_device_property(const AudioObjectPropertyAddress *addr)
{
    switch (addr->mSelector) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioObjectPropertyName:
    case kAudioObjectPropertyManufacturer:
    case kAudioObjectPropertyOwnedObjects:
    case kAudioObjectPropertyControlList:
    case kAudioObjectPropertyCustomPropertyInfoList:
    case kAudioDevicePropertyDeviceUID:
    case kAudioDevicePropertyModelUID:
    case kAudioDevicePropertyTransportType:
    case kAudioDevicePropertyRelatedDevices:
    case kAudioDevicePropertyClockDomain:
    case kAudioDevicePropertyClockAlgorithm:
    case kAudioDevicePropertyDeviceIsAlive:
    case kAudioDevicePropertyDeviceIsRunning:
    case kAudioDevicePropertyStreams:
    case kAudioDevicePropertyNominalSampleRate:
    case kAudioDevicePropertyAvailableNominalSampleRates:
    case kAudioDevicePropertyIsHidden:
    case kAudioDevicePropertyZeroTimeStampPeriod:
    case kAudioDevicePropertyClockIsStable:
    case kAudioDevicePropertyAccs:
    case kAudioDevicePropertyAuto:
        return 1;
    case kAudioDevicePropertyDeviceCanBeDefaultDevice:
    case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
    case kAudioDevicePropertyLatency:
    case kAudioDevicePropertySafetyOffset:
    case kAudioDevicePropertyPreferredChannelsForStereo:
    case kAudioDevicePropertyPreferredChannelLayout:
        return (addr->mScope != kAudioObjectPropertyScopeInput) ? 1 : 0;
    default:
        return 0;
    }
}

static Boolean has_stream_property(const AudioObjectPropertyAddress *addr)
{
    switch (addr->mSelector) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioStreamPropertyIsActive:
    case kAudioStreamPropertyDirection:
    case kAudioStreamPropertyTerminalType:
    case kAudioStreamPropertyStartingChannel:
    case kAudioStreamPropertyLatency:
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyPhysicalFormat:
    case kAudioStreamPropertyAvailablePhysicalFormats:
        return 1;
    default:
        return 0;
    }
}

static Boolean has_volume_property(const AudioObjectPropertyAddress *addr)
{
    switch (addr->mSelector) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioControlPropertyScope:
    case kAudioControlPropertyElement:
    case kAudioLevelControlPropertyScalarValue:
    case kAudioLevelControlPropertyDecibelValue:
    case kAudioLevelControlPropertyDecibelRange:
    case kAudioLevelControlPropertyConvertScalarToDecibels:
    case kAudioLevelControlPropertyConvertDecibelsToScalar:
        return 1;
    default:
        return 0;
    }
}

static Boolean has_mute_property(const AudioObjectPropertyAddress *addr)
{
    switch (addr->mSelector) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioControlPropertyScope:
    case kAudioControlPropertyElement:
    case kAudioBooleanControlPropertyValue:
        return 1;
    default:
        return 0;
    }
}

static Boolean Enuma_HasProperty(AudioServerPlugInDriverRef inDriver,
                                 AudioObjectID inObjectID,
                                 pid_t inClientProcessID,
                                 const AudioObjectPropertyAddress *inAddress)
{
    (void)inDriver; (void)inClientProcessID;
    if (!inAddress) return 0;
    switch (inObjectID) {
    case kObjectID_PlugIn:               return has_plugin_property(inAddress);
    case kObjectID_Device:               return has_device_property(inAddress);
    case kObjectID_Stream_Output:        return has_stream_property(inAddress);
    case kObjectID_Volume_Output_Master: return has_volume_property(inAddress);
    case kObjectID_Mute_Output_Master:   return has_mute_property(inAddress);
    default:                             return 0;
    }
}

static OSStatus Enuma_IsPropertySettable(AudioServerPlugInDriverRef inDriver,
                                         AudioObjectID inObjectID,
                                         pid_t inClientProcessID,
                                         const AudioObjectPropertyAddress *inAddress,
                                         Boolean *outIsSettable)
{
    (void)inDriver; (void)inClientProcessID;
    if (!inAddress || !outIsSettable) return kAudioHardwareIllegalOperationError;
    if (!Enuma_HasProperty(inDriver, inObjectID, inClientProcessID, inAddress)) {
        return kAudioHardwareUnknownPropertyError;
    }
    *outIsSettable = 0;
    if (inObjectID == kObjectID_Volume_Output_Master &&
        (inAddress->mSelector == kAudioLevelControlPropertyScalarValue ||
         inAddress->mSelector == kAudioLevelControlPropertyDecibelValue)) {
        *outIsSettable = 1;
    } else if (inObjectID == kObjectID_Mute_Output_Master &&
               inAddress->mSelector == kAudioBooleanControlPropertyValue) {
        *outIsSettable = 1;
    } else if (inObjectID == kObjectID_Stream_Output &&
               inAddress->mSelector == kAudioStreamPropertyIsActive) {
        *outIsSettable = 1;
    }
    return kAudioHardwareNoError;
}

// ---------------------------------------------------------------------------
// Property Data Size
// ---------------------------------------------------------------------------

static OSStatus Enuma_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver,
                                          AudioObjectID inObjectID,
                                          pid_t inClientProcessID,
                                          const AudioObjectPropertyAddress *inAddress,
                                          UInt32 inQualifierDataSize,
                                          const void *inQualifierData,
                                          UInt32 *outDataSize)
{
    (void)inDriver; (void)inClientProcessID;
    (void)inQualifierDataSize; (void)inQualifierData;
    if (!inAddress || !outDataSize) return kAudioHardwareIllegalOperationError;

    switch (inObjectID) {
    case kObjectID_PlugIn:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
        case kAudioPlugInPropertyTranslateUIDToDevice:
            *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioPlugInPropertyBoxList:
        case kAudioPlugInPropertyClockDeviceList:
        case kAudioObjectPropertyCustomPropertyInfoList:
            *outDataSize = 0u; return kAudioHardwareNoError;
        case kAudioObjectPropertyManufacturer:
        case kAudioPlugInPropertyResourceBundle:
            *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_Device:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
        case kAudioDevicePropertyRelatedDevices:
            *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyCustomPropertyInfoList:
            *outDataSize = 0u; return kAudioHardwareNoError;
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
            *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
            if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                *outDataSize = 0;
            } else {
                *outDataSize = 3u * sizeof(AudioObjectID);
            }
            return kAudioHardwareNoError;
        case kAudioObjectPropertyControlList:
            if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                *outDataSize = 0;
            } else {
                *outDataSize = 2u * sizeof(AudioObjectID);
            }
            return kAudioHardwareNoError;
        case kAudioDevicePropertyStreams:
            if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                *outDataSize = 0;
            } else {
                *outDataSize = sizeof(AudioObjectID);
            }
            return kAudioHardwareNoError;
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyClockAlgorithm:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyZeroTimeStampPeriod:
        case kAudioDevicePropertyClockIsStable:
        case kAudioDevicePropertyAccs:
        case kAudioDevicePropertyAuto:
            *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyNominalSampleRate:
            *outDataSize = sizeof(Float64); return kAudioHardwareNoError;
        case kAudioDevicePropertyAvailableNominalSampleRates:
            *outDataSize = sizeof(AudioValueRange); return kAudioHardwareNoError;
        case kAudioDevicePropertyPreferredChannelsForStereo:
            *outDataSize = 2u * sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioDevicePropertyPreferredChannelLayout:
            *outDataSize = offsetof(AudioChannelLayout, mChannelDescriptions);
            return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_Stream_Output:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
            *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            *outDataSize = sizeof(AudioStreamBasicDescription); return kAudioHardwareNoError;
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            *outDataSize = sizeof(AudioStreamRangedDescription); return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_Volume_Output_Master:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
            *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
        case kAudioLevelControlPropertyScalarValue:
        case kAudioLevelControlPropertyDecibelValue:
        case kAudioLevelControlPropertyConvertScalarToDecibels:
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            *outDataSize = sizeof(Float32); return kAudioHardwareNoError;
        case kAudioLevelControlPropertyDecibelRange:
            *outDataSize = sizeof(AudioValueRange); return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_Mute_Output_Master:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
        case kAudioBooleanControlPropertyValue:
            *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    default:
        return kAudioHardwareBadObjectError;
    }
}

// ---------------------------------------------------------------------------
// Property Data Get
// ---------------------------------------------------------------------------

static OSStatus Enuma_GetPropertyData(AudioServerPlugInDriverRef inDriver,
                                      AudioObjectID inObjectID,
                                      pid_t inClientProcessID,
                                      const AudioObjectPropertyAddress *inAddress,
                                      UInt32 inQualifierDataSize,
                                      const void *inQualifierData,
                                      UInt32 inDataSize,
                                      UInt32 *outDataSize,
                                      void *outData)
{
    (void)inDriver; (void)inClientProcessID;
    if (!inAddress || !outDataSize || (inDataSize > 0 && !outData)) return kAudioHardwareIllegalOperationError;

    switch (inObjectID) {
    case kObjectID_PlugIn:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioObjectClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioPlugInClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = 0u;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioPlugInPropertyBoxList:
        case kAudioPlugInPropertyClockDeviceList:
        case kAudioObjectPropertyCustomPropertyInfoList:
            *outDataSize = 0u;
            return kAudioHardwareNoError;
        case kAudioObjectPropertyManufacturer:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_MANUFACTURER, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioPlugInPropertyResourceBundle:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, "", kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = kObjectID_Device;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            AudioObjectID dev = 0u;
            if (inQualifierDataSize == sizeof(CFStringRef) && inQualifierData) {
                CFStringRef q = *(const CFStringRef *)inQualifierData;
                CFStringRef expected = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_DEVICE_UID, kCFStringEncodingUTF8);
                if (q && expected && CFEqual(q, expected)) {
                    dev = kObjectID_Device;
                }
                if (expected) CFRelease(expected);
            }
            *(AudioObjectID *)outData = dev;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        }
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_Device:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioObjectClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioDeviceClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = kObjectID_PlugIn;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyName:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_DEVICE_NAME, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyManufacturer:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_MANUFACTURER, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceUID:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_DEVICE_UID, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyModelUID:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_MODEL_UID, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects: {
            if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                *outDataSize = 0;
                return kAudioHardwareNoError;
            }
            AudioObjectID objs[3] = {
                kObjectID_Stream_Output,
                kObjectID_Volume_Output_Master,
                kObjectID_Mute_Output_Master,
            };
            UInt32 n = inDataSize / sizeof(AudioObjectID);
            if (n > 3u) n = 3u;
            memcpy(outData, objs, n * sizeof(AudioObjectID));
            *outDataSize = n * sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        }
        case kAudioObjectPropertyControlList: {
            if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                *outDataSize = 0;
                return kAudioHardwareNoError;
            }
            AudioObjectID ctrls[2] = {
                kObjectID_Volume_Output_Master,
                kObjectID_Mute_Output_Master,
            };
            UInt32 n = inDataSize / sizeof(AudioObjectID);
            if (n > 2u) n = 2u;
            memcpy(outData, ctrls, n * sizeof(AudioObjectID));
            *outDataSize = n * sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        }
        case kAudioDevicePropertyStreams:
            if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                *outDataSize = 0;
                return kAudioHardwareNoError;
            }
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = kObjectID_Stream_Output;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyRelatedDevices:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = kObjectID_Device;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyCustomPropertyInfoList:
            *outDataSize = 0u;
            return kAudioHardwareNoError;
        case kAudioDevicePropertyTransportType:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = kAudioDeviceTransportTypeThunderbolt;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyClockAlgorithm:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = kAudioDeviceClockAlgorithmRaw;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertyIsHidden:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = 0u;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyClockIsStable:
        case kAudioDevicePropertyAccs:
        case kAudioDevicePropertyAuto:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = 1u;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceIsRunning:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            pthread_mutex_lock(&gStateLock);
            *(UInt32 *)outData = (gIOClientCount > 0u) ? 1u : 0u;
            pthread_mutex_unlock(&gStateLock);
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = (inAddress->mScope == kAudioObjectPropertyScopeInput) ? 0u : 1u;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertySafetyOffset:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = ENUMA_SAFETY_OFFSET;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyZeroTimeStampPeriod:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = ENUMA_ZERO_TS_PERIOD;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyNominalSampleRate:
            if (inDataSize < sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
            *(Float64 *)outData = ENUMA_SAMPLE_RATE;
            *outDataSize = sizeof(Float64);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyAvailableNominalSampleRates: {
            if (inDataSize < sizeof(AudioValueRange)) return kAudioHardwareBadPropertySizeError;
            AudioValueRange r = { ENUMA_SAMPLE_RATE, ENUMA_SAMPLE_RATE };
            *(AudioValueRange *)outData = r;
            *outDataSize = sizeof(AudioValueRange);
            return kAudioHardwareNoError;
        }
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            if (inDataSize < 2u * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            UInt32 *ch = (UInt32 *)outData;
            ch[0] = 1u;
            ch[1] = 2u;
            *outDataSize = 2u * sizeof(UInt32);
            return kAudioHardwareNoError;
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            UInt32 sz = (UInt32)offsetof(AudioChannelLayout, mChannelDescriptions);
            if (inDataSize < sz) return kAudioHardwareBadPropertySizeError;
            AudioChannelLayout *cl = (AudioChannelLayout *)outData;
            cl->mChannelLayoutTag = kAudioChannelLayoutTag_Stereo;
            cl->mChannelBitmap = 0u;
            cl->mNumberChannelDescriptions = 0u;
            *outDataSize = sz;
            return kAudioHardwareNoError;
        }
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_Stream_Output:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioObjectClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioStreamClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = kObjectID_Device;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyIsActive:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            pthread_mutex_lock(&gStateLock);
            *(UInt32 *)outData = gStreamActive ? 1u : 0u;
            pthread_mutex_unlock(&gStateLock);
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyLatency:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = 0u; // 0 = output
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyTerminalType:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = kAudioStreamTerminalTypeSpeaker;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyStartingChannel:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = 1u;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            if (inDataSize < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
            *(AudioStreamBasicDescription *)outData = make_float32_stereo_asbd();
            *outDataSize = sizeof(AudioStreamBasicDescription);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            if (inDataSize < sizeof(AudioStreamRangedDescription)) return kAudioHardwareBadPropertySizeError;
            AudioStreamRangedDescription rd;
            rd.mFormat = make_float32_stereo_asbd();
            rd.mSampleRateRange.mMinimum = ENUMA_SAMPLE_RATE;
            rd.mSampleRateRange.mMaximum = ENUMA_SAMPLE_RATE;
            *(AudioStreamRangedDescription *)outData = rd;
            *outDataSize = sizeof(AudioStreamRangedDescription);
            return kAudioHardwareNoError;
        }
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_Volume_Output_Master:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioLevelControlClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioVolumeControlClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = kObjectID_Device;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioControlPropertyScope:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = kAudioObjectPropertyScopeOutput;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioControlPropertyElement:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = kAudioObjectPropertyElementMain;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioLevelControlPropertyScalarValue:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            pthread_mutex_lock(&gStateLock);
            *(Float32 *)outData = gVolumeScalar;
            pthread_mutex_unlock(&gStateLock);
            *outDataSize = sizeof(Float32);
            return kAudioHardwareNoError;
        case kAudioLevelControlPropertyDecibelValue:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            pthread_mutex_lock(&gStateLock);
            *(Float32 *)outData = scalar_to_db(gVolumeScalar);
            pthread_mutex_unlock(&gStateLock);
            *outDataSize = sizeof(Float32);
            return kAudioHardwareNoError;
        case kAudioLevelControlPropertyDecibelRange: {
            if (inDataSize < sizeof(AudioValueRange)) return kAudioHardwareBadPropertySizeError;
            AudioValueRange r = { (Float64)ENUMA_VOLUME_MIN_DB, (Float64)ENUMA_VOLUME_MAX_DB };
            *(AudioValueRange *)outData = r;
            *outDataSize = sizeof(AudioValueRange);
            return kAudioHardwareNoError;
        }
        case kAudioLevelControlPropertyConvertScalarToDecibels:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = scalar_to_db(*(Float32 *)outData);
            *outDataSize = sizeof(Float32);
            return kAudioHardwareNoError;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = db_to_scalar(*(Float32 *)outData);
            *outDataSize = sizeof(Float32);
            return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_Mute_Output_Master:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioBooleanControlClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyClass:
            if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
            *(AudioClassID *)outData = kAudioMuteControlClassID;
            *outDataSize = sizeof(AudioClassID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = kObjectID_Device;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioControlPropertyScope:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = kAudioObjectPropertyScopeOutput;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioControlPropertyElement:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = kAudioObjectPropertyElementMain;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioBooleanControlPropertyValue:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            pthread_mutex_lock(&gStateLock);
            *(UInt32 *)outData = gMuted ? 1u : 0u;
            pthread_mutex_unlock(&gStateLock);
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    default:
        return kAudioHardwareBadObjectError;
    }
}

// ---------------------------------------------------------------------------
// Property Data Set
// ---------------------------------------------------------------------------

static OSStatus Enuma_SetPropertyData(AudioServerPlugInDriverRef inDriver,
                                      AudioObjectID inObjectID,
                                      pid_t inClientProcessID,
                                      const AudioObjectPropertyAddress *inAddress,
                                      UInt32 inQualifierDataSize,
                                      const void *inQualifierData,
                                      UInt32 inDataSize,
                                      const void *inData)
{
    (void)inDriver; (void)inClientProcessID;
    (void)inQualifierDataSize; (void)inQualifierData;
    if (!inAddress || !inData) return kAudioHardwareIllegalOperationError;

    AudioServerPlugInHostRef host = NULL;
    AudioObjectPropertyAddress changed[2];
    UInt32 numChanged = 0;

    if (inObjectID == kObjectID_Volume_Output_Master) {
        Float32 newScalar;
        if (inAddress->mSelector == kAudioLevelControlPropertyScalarValue) {
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            newScalar = *(const Float32 *)inData;
        } else if (inAddress->mSelector == kAudioLevelControlPropertyDecibelValue) {
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            newScalar = db_to_scalar(*(const Float32 *)inData);
        } else {
            return kAudioHardwareUnknownPropertyError;
        }
        if (newScalar < 0.0f) newScalar = 0.0f;
        if (newScalar > 1.0f) newScalar = 1.0f;

        pthread_mutex_lock(&gStateLock);
        gVolumeScalar = newScalar;
        kernel_sync_volume_locked(gVolumeScalar);
        host = gHost;
        pthread_mutex_unlock(&gStateLock);

        changed[0] = (AudioObjectPropertyAddress){
            kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
        };
        changed[1] = (AudioObjectPropertyAddress){
            kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
        };
        numChanged = 2;
    } else if (inObjectID == kObjectID_Mute_Output_Master &&
               inAddress->mSelector == kAudioBooleanControlPropertyValue) {
        if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
        Boolean newMuted = (*(const UInt32 *)inData != 0u) ? 1 : 0;

        pthread_mutex_lock(&gStateLock);
        gMuted = newMuted;
        kernel_sync_mute_locked(gMuted);
        host = gHost;
        pthread_mutex_unlock(&gStateLock);

        changed[0] = (AudioObjectPropertyAddress){
            kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
        };
        numChanged = 1;
    } else if (inObjectID == kObjectID_Stream_Output &&
               inAddress->mSelector == kAudioStreamPropertyIsActive) {
        if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
        pthread_mutex_lock(&gStateLock);
        gStreamActive = (*(const UInt32 *)inData != 0u) ? 1 : 0;
        host = gHost;
        pthread_mutex_unlock(&gStateLock);
        changed[0] = (AudioObjectPropertyAddress){
            kAudioStreamPropertyIsActive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
        };
        numChanged = 1;
    } else {
        return kAudioHardwareUnsupportedOperationError;
    }

    if (host && host->PropertiesChanged && numChanged > 0) {
        host->PropertiesChanged(host, inObjectID, numChanged, changed);
    }
    return kAudioHardwareNoError;
}

// ---------------------------------------------------------------------------
// IO Operations & Zero-Timestamp Clock
// ---------------------------------------------------------------------------

static OSStatus Enuma_StartIO(AudioServerPlugInDriverRef inDriver,
                              AudioObjectID inDeviceObjectID,
                              UInt32 inClientID)
{
    (void)inDriver; (void)inClientID;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;

    pthread_mutex_lock(&gStateLock);
    if (gIOClientCount == 0u) {
        if (gHostTicksPerFrame <= 0.0) {
            init_host_ticks_per_frame();
        }
        gAnchorHostTime = mach_absolute_time();
        gTimestampSeed++;
        kernel_sync_volume_locked(gVolumeScalar);
        kernel_sync_mute_locked(gMuted);
        kernel_notify_io_locked(1);
    }
    gIOClientCount++;
    pthread_mutex_unlock(&gStateLock);
    return kAudioHardwareNoError;
}

static OSStatus Enuma_StopIO(AudioServerPlugInDriverRef inDriver,
                             AudioObjectID inDeviceObjectID,
                             UInt32 inClientID)
{
    (void)inDriver; (void)inClientID;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;

    pthread_mutex_lock(&gStateLock);
    if (gIOClientCount > 0u) {
        gIOClientCount--;
        if (gIOClientCount == 0u) {
            kernel_notify_io_locked(0);
        }
    }
    pthread_mutex_unlock(&gStateLock);
    return kAudioHardwareNoError;
}

static OSStatus Enuma_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver,
                                       AudioObjectID inDeviceObjectID,
                                       UInt32 inClientID,
                                       Float64 *outSampleTime,
                                       UInt64 *outHostTime,
                                       UInt64 *outSeed)
{
    (void)inDriver; (void)inClientID;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    if (!outSampleTime || !outHostTime || !outSeed) return kAudioHardwareIllegalOperationError;

    UInt64 now = mach_absolute_time();
    pthread_mutex_lock(&gStateLock);
    UInt64 anchor = gAnchorHostTime;
    UInt64 seed = gTimestampSeed;
    Float64 ticksPerFrame = gHostTicksPerFrame;
    pthread_mutex_unlock(&gStateLock);

    if (ticksPerFrame <= 0.0) {
        ticksPerFrame = 400.0; // 19.2 MHz / 48 kHz fallback
    }
    Float64 ticksPerCycle = ticksPerFrame * (Float64)ENUMA_ZERO_TS_PERIOD;
    UInt64 elapsed = (now >= anchor) ? (now - anchor) : 0ULL;
    UInt64 cycles = (UInt64)((Float64)elapsed / ticksPerCycle);

    *outSampleTime = (Float64)(cycles * (UInt64)ENUMA_ZERO_TS_PERIOD);
    *outHostTime   = anchor + (UInt64)((Float64)cycles * ticksPerCycle);
    *outSeed       = seed;
    return kAudioHardwareNoError;
}

static OSStatus Enuma_WillDoIOOperation(AudioServerPlugInDriverRef inDriver,
                                        AudioObjectID inDeviceObjectID,
                                        UInt32 inClientID,
                                        UInt32 inOperationID,
                                        Boolean *outWillDo,
                                        Boolean *outWillDoInPlace)
{
    (void)inDriver; (void)inClientID;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    if (!outWillDo || !outWillDoInPlace) return kAudioHardwareIllegalOperationError;

    if (inOperationID == kAudioServerPlugInIOOperationWriteMix) {
        *outWillDo = 1;
        *outWillDoInPlace = 1;
    } else {
        *outWillDo = 0;
        *outWillDoInPlace = 1;
    }
    return kAudioHardwareNoError;
}

static OSStatus Enuma_BeginIOOperation(AudioServerPlugInDriverRef inDriver,
                                       AudioObjectID inDeviceObjectID,
                                       UInt32 inClientID,
                                       UInt32 inOperationID,
                                       UInt32 inIOBufferFrameSize,
                                       const AudioServerPlugInIOCycleInfo *inIOCycleInfo)
{
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;
    (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    return kAudioHardwareNoError;
}

static OSStatus Enuma_DoIOOperation(AudioServerPlugInDriverRef inDriver,
                                    AudioObjectID inDeviceObjectID,
                                    AudioObjectID inStreamObjectID,
                                    UInt32 inClientID,
                                    UInt32 inOperationID,
                                    UInt32 inIOBufferFrameSize,
                                    const AudioServerPlugInIOCycleInfo *inIOCycleInfo,
                                    void *ioMainBuffer,
                                    void *ioSecondaryBuffer)
{
    (void)inDriver; (void)inDeviceObjectID; (void)inStreamObjectID;
    (void)inClientID; (void)inIOCycleInfo; (void)ioSecondaryBuffer;
    if (inOperationID != kAudioServerPlugInIOOperationWriteMix ||
        !ioMainBuffer || inIOBufferFrameSize == 0u) {
        return kAudioHardwareNoError;
    }

    io_connect_t conn = __atomic_load_n(&gKernelAudioConn, __ATOMIC_ACQUIRE);
    if (conn == 0) {
        return kAudioHardwareNoError;
    }

    const Float32 *src = (const Float32 *)ioMainBuffer;
    int16_t pcmChunk[ENUMA_PCM_CHUNK_FRAMES * ENUMA_CHANNELS];
    UInt32 framesRemaining = inIOBufferFrameSize;
    UInt32 frameOffset = 0u;
    while (framesRemaining > 0u) {
        UInt32 chunkFrames = (framesRemaining > ENUMA_PCM_CHUNK_FRAMES)
                                 ? ENUMA_PCM_CHUNK_FRAMES
                                 : framesRemaining;
        UInt32 sampleCount = chunkFrames * ENUMA_CHANNELS;
        const Float32 *inPtr = src + (size_t)frameOffset * ENUMA_CHANNELS;
        for (UInt32 i = 0u; i < sampleCount; ++i) {
            Float32 s = inPtr[i];
            if (!(s >= -1.0f)) {
                s = -1.0f;
            } else if (s > 1.0f) {
                s = 1.0f;
            }
            pcmChunk[i] = (int16_t)(s * 32767.0f);
        }
        (void)IOConnectCallStructMethod(conn, ENUMA_AUDIO_SEL_WRITE_PCM_S16,
                                        pcmChunk, (size_t)sampleCount * sizeof(int16_t),
                                        NULL, NULL);
        frameOffset += chunkFrames;
        framesRemaining -= chunkFrames;
    }
    return kAudioHardwareNoError;
}

static OSStatus Enuma_EndIOOperation(AudioServerPlugInDriverRef inDriver,
                                     AudioObjectID inDeviceObjectID,
                                     UInt32 inClientID,
                                     UInt32 inOperationID,
                                     UInt32 inIOBufferFrameSize,
                                     const AudioServerPlugInIOCycleInfo *inIOCycleInfo)
{
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;
    (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    return kAudioHardwareNoError;
}

// ---------------------------------------------------------------------------
// Driver Interface Vtable & CFPlugIn Factory Entry Point
// ---------------------------------------------------------------------------

static AudioServerPlugInDriverInterface gDriverInterface = {
    NULL,
    Enuma_QueryInterface,
    Enuma_AddRef,
    Enuma_Release,
    Enuma_Initialize,
    Enuma_CreateDevice,
    Enuma_DestroyDevice,
    Enuma_AddDeviceClient,
    Enuma_RemoveDeviceClient,
    Enuma_PerformDeviceConfigurationChange,
    Enuma_AbortDeviceConfigurationChange,
    Enuma_HasProperty,
    Enuma_IsPropertySettable,
    Enuma_GetPropertyDataSize,
    Enuma_GetPropertyData,
    Enuma_SetPropertyData,
    Enuma_StartIO,
    Enuma_StopIO,
    Enuma_GetZeroTimeStamp,
    Enuma_WillDoIOOperation,
    Enuma_BeginIOOperation,
    Enuma_DoIOOperation,
    Enuma_EndIOOperation,
};

__attribute__((visibility("default")))
void *EnumaAudioPlugIn_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID)
{
    (void)inAllocator;
    // kAudioServerPlugInTypeUUID: 443ABAB8-E7B3-491A-B985-BEB9187030DB
    CFUUIDRef pluginType = CFUUIDGetConstantUUIDWithBytes(
        kCFAllocatorDefault,
        0x44, 0x3A, 0xBA, 0xB8, 0xE7, 0xB3, 0x49, 0x1A,
        0xB9, 0x85, 0xBE, 0xB9, 0x18, 0x70, 0x30, 0xDB);
    if (inRequestedTypeUUID && CFEqual(inRequestedTypeUUID, pluginType)) {
        return &gDriverInterfacePtr;
    }
    return NULL;
}
