// SPDX-License-Identifier: BSD-2-Clause-Patent
// EnumaAudioPlugIn.c: CoreAudio AudioServerPlugIn (HAL) for enuma (SM8250-AC, iPadOS 17.7.11).
// Exposes a Built-In Speaker output device (48 kHz stereo, volume + mute controls) so
// audiomxd / MediaExperience / AVSystemController un-grey the Control Center volume slider
// and route speaker volume/mute changes to kernel EnumaAudioDriver.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "EnumaAudioVolume.h"
#include "../EnumaAudioAbi.h"

// Exact Darwin arm64 pthread_mutex_t ABI (64 bytes, _PTHREAD_MUTEX_SIG_init = 0x32AAABA7)
typedef struct _opaque_pthread_mutex_t {
    long __sig;
    char __opaque[56];
} pthread_mutex_t;

#define PTHREAD_MUTEX_INITIALIZER { 0x32AAABA7L, { 0 } }

typedef void *pthread_t;
struct timespec {
    long tv_sec;
    long tv_nsec;
};

extern int   pthread_mutex_lock(pthread_mutex_t *mutex);
extern int   pthread_mutex_unlock(pthread_mutex_t *mutex);
extern int   pthread_create(pthread_t *thread, const void *attr,
                            void *(*start_routine)(void *), void *arg);
extern int   pthread_detach(pthread_t thread);
extern int   nanosleep(const struct timespec *rqtp, struct timespec *rmtp);
extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);
extern int   strcmp(const char *s1, const char *s2);
extern char *strstr(const char *haystack, const char *needle);
extern int   getpagesize(void);
extern int   mprotect(void *addr, size_t len, int prot);

typedef struct dl_info {
    const char *dli_fname;
    void       *dli_fbase;
    const char *dli_sname;
    void       *dli_saddr;
} Dl_info;

#define RTLD_LAZY    0x1
#define RTLD_DEFAULT ((void *)(intptr_t)-2)

struct mach_header;
extern int   dladdr(const void *addr, Dl_info *info);
extern void *dlopen(const char *path, int mode);
extern void *dlsym(void *handle, const char *symbol);
extern void  _dyld_register_func_for_add_image(void (*func)(const struct mach_header *mh,
                                                            intptr_t vmaddr_slide));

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
typedef unsigned long CFTypeID;
extern CFTypeID  CFGetTypeID(CFTypeRef cf);
extern CFTypeID  CFNumberGetTypeID(void);
extern Boolean   CFNumberGetValue(CFNumberRef number, CFIndex theType, void *valuePtr);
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
extern kern_return_t vm_protect(mach_port_t target_task, uintptr_t address,
                                uintptr_t size, int set_maximum, int new_protection);

typedef io_object_t  io_connect_t;
extern CFMutableDictionaryRef IOServiceMatching(const char *name);
extern io_service_t  IOServiceGetMatchingService(mach_port_t mainPort, CFDictionaryRef matching);
extern kern_return_t IORegistryEntrySetCFProperties(io_registry_entry_t entry,
                                                    CFTypeRef properties);
extern kern_return_t IOServiceOpen(io_service_t service, mach_port_t owningTask,
                                   uint32_t type, io_connect_t *connect);
extern kern_return_t IOServiceClose(io_connect_t connect);
extern kern_return_t IOConnectCallScalarMethod(io_connect_t connection, uint32_t selector,
                                               const uint64_t *input, uint32_t inputCnt,
                                               uint64_t *output, uint32_t *outputCnt);
extern kern_return_t IOConnectCallStructMethod(io_connect_t connection, uint32_t selector,
                                               const void *inputStruct, size_t inputStructCnt,
                                               void *outputStruct, size_t *outputStructCnt);
extern kern_return_t IOConnectMapMemory64(io_connect_t connect, uint32_t memoryType,
                                          mach_port_t intoTask, uint64_t *atAddress,
                                          uint64_t *ofSize, uint32_t options);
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

typedef struct AudioTimeStamp {
    Float64 mSampleTime;
    UInt64  mHostTime;
    Float64 mRateScalar;
    UInt64  mWordClockTime;
    UInt32  mSMPTETime[6];
    UInt32  mFlags;
    UInt32  mReserved;
} AudioTimeStamp;

typedef struct AudioServerPlugInIOCycleInfo {
    UInt64         mIOCycleCounter;
    UInt32         mNominalIOBufferFrameSize;
    AudioTimeStamp mCurrentTime;
    AudioTimeStamp mInputTime;
    AudioTimeStamp mOutputTime;
    Float64        mMasterHostTicksPerFrame;
    Float64        mDeviceHostTicksPerFrame;
} AudioServerPlugInIOCycleInfo;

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
    kAudioDeviceUnsupportedFormatError   = (OSStatus)FOURCC('!','d','a','t'),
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
    kAudioObjectPropertyModelName            = FOURCC('l','m','o','d'),
    kAudioObjectPropertyManufacturer         = FOURCC('l','m','a','k'),
    kAudioObjectPropertyOwnedObjects         = FOURCC('o','w','n','d'),
    kAudioObjectPropertyControlList          = FOURCC('c','t','r','l'),
    kAudioObjectPropertyTapList              = FOURCC('t','a','p','s'),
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
    kAudioDevicePropertyJackIsConnected            = FOURCC('j','a','c','k'),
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
    // Apple CoreAudio AudioServerPlugIn.h: kAudioServerPlugInIOOperationWriteMix = 'rite'
    // ('mix ' is ProcessMix, NOT WriteMix — using 'mix ' caused audiomxd to skip DoIOOperation!)
    kAudioServerPlugInIOOperationReadInput = FOURCC('r','e','a','d'),
    kAudioServerPlugInIOOperationWriteMix  = FOURCC('r','i','t','e'),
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
    kObjectID_MicDevice            = 6u,
    kObjectID_MicStream_Input      = 7u,
};

#define ENUMA_SAMPLE_RATE        48000.0
#define ENUMA_CHANNELS           2u
#define ENUMA_ZERO_TS_PERIOD     4096u
#define ENUMA_SAFETY_OFFSET      (ENUMA_AUDIO_LEAD_FRAMES + 2u * ENUMA_AUDIO_PERIOD_FRAMES)
#define ENUMA_DEVICE_UID         "EnumaSpeaker_UID"
#define ENUMA_MODEL_UID          "EnumaSpeaker_ModelUID"
#define ENUMA_DEVICE_NAME        "iPad Speakers"
#define ENUMA_MIC_UID            "DigitalMic"
#define ENUMA_MIC_MODEL_UID      "EnumaMic_ModelUID"
#define ENUMA_MIC_NAME           "iPad Microphone"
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

static UInt32   gMicIOClientCount = 0;
static UInt64   gMicAnchorHostTime = 0;
static UInt64   gMicTimestampSeed = 1;
static Boolean  gMicStreamActive = 1;
static int16_t  gMicPcmScratch[2048];

static Float32  gVolumeScalar = 0.75f;  // -5.0 dB default (17-point perceptual curve)
static Boolean  gMuted = 0;
static Boolean  gStreamActive = 1;
static EnumaSoftLimiterState gLimiterState = { ENUMA_LIMITER_Q16_UNITY };
static io_service_t gKernelAudioSvc = 0;
static io_connect_t gKernelAudioConn = 0;
static Boolean      gHostClockPatched = 0;
static EnumaAudioControl *gAudioCtrl = NULL;
static int16_t           *gAudioRing = NULL;

#define ENUMA_AUDIO_SEL_START_IO       0u
#define ENUMA_AUDIO_SEL_STOP_IO        1u
#define ENUMA_AUDIO_SEL_WRITE_PCM_S16  2u
#define ENUMA_AUDIO_SEL_SET_HOST_CLOCK 3u
#define ENUMA_PCM_CHUNK_FRAMES         512u

// ---------------------------------------------------------------------------
// Kernel EnumaAudioDriver Bridge (IORegistryEntrySetCFProperties + IOUserClient)
// ---------------------------------------------------------------------------

static uint64_t scan_host_clock_const(const uint32_t *code, unsigned maxInsns, unsigned depth)
{
    if (!code) {
        return 0;
    }
    for (unsigned i = 0; i + 1u < maxInsns; ++i) {
        const uint32_t insn = code[i];
        if (insn == 0xD65F03C0u) {
            break; // ret
        }
        if ((insn & 0x9F000000u) == 0x90000000u) {
            const uint32_t rd = insn & 31u;
            int64_t page = (int64_t)(((insn >> 5) & 0x7FFFFu) << 2 | ((insn >> 29) & 3u));
            if (page & (1 << 20)) {
                page -= (1 << 21);
            }
            const uint64_t pageBase = (((uintptr_t)&code[i]) & ~(uintptr_t)0xFFF) + (uint64_t)(page << 12);
            for (unsigned j = i + 1u; j < i + 6u && j < maxInsns; ++j) {
                const uint32_t nxt = code[j];
                if ((nxt & 0xFFC00000u) == 0xFD400000u && ((nxt >> 5) & 31u) == rd) {
                    return pageBase + ((nxt >> 10) & 0xFFFu) * 8u;
                }
                if ((nxt & 0xFFC00000u) == 0x91000000u && ((nxt >> 5) & 31u) == rd && j + 1u < maxInsns) {
                    const uint32_t imm12 = (nxt >> 10) & 0xFFFu;
                    const uint32_t addRd = nxt & 31u;
                    const uint32_t ldr = code[j + 1u];
                    if ((ldr & 0xFFC00000u) == 0xFD400000u && ((ldr >> 5) & 31u) == addRd) {
                        return pageBase + imm12 + ((ldr >> 10) & 0xFFFu) * 8u;
                    }
                }
            }
        }
        if (depth < 1u &&
            ((insn & 0xFC000000u) == 0x94000000u || (insn & 0xFC000000u) == 0x14000000u)) {
            int32_t imm26 = (int32_t)(insn & 0x03FFFFFFu);
            if (imm26 & 0x02000000) {
                imm26 |= (int32_t)0xFC000000u;
            }
            const uint32_t *callee = code + i + imm26;
            uint64_t sub = scan_host_clock_const(callee, 24u, depth + 1u);
            if (sub) {
                return sub;
            }
        }
    }
    return 0;
}

static void patch_host_clock_locked(io_connect_t conn)
{
    if (gHostClockPatched || conn == 0) {
        return;
    }
    void *ca = dlopen("/System/Library/Frameworks/CoreAudio.framework/CoreAudio", RTLD_LAZY);
    void *sym = ca ? dlsym(ca, "AudioGetHostClockFrequency") : dlsym(RTLD_DEFAULT, "AudioGetHostClockFrequency");
    if (!sym) {
        sym = dlsym(RTLD_DEFAULT, "AudioGetHostClockFrequency");
    }
    uintptr_t addr = (uintptr_t)sym & (((uintptr_t)1 << 47) - 1);
    if (!addr) {
        return;
    }
    const uint32_t *code = (const uint32_t *)addr;
    uint64_t target = scan_host_clock_const(code, 24u, 0u);
    if (!target) {
        return;
    }
    if (IOConnectCallScalarMethod(conn, ENUMA_AUDIO_SEL_SET_HOST_CLOCK, &target, 1u, NULL, NULL) == 0) {
        gHostClockPatched = 1;
    }
}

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
        if (!gHostClockPatched) {
            patch_host_clock_locked(conn);
        }
        return conn;
    }
    io_service_t svc = get_kernel_audio_service_locked();
    if (svc == 0) {
        return 0;
    }
    io_connect_t opened = 0;
    if (IOServiceOpen(svc, mach_task_self_, 0u, &opened) == 0 && opened != 0) {
        __atomic_store_n(&gKernelAudioConn, opened, __ATOMIC_RELEASE);
        patch_host_clock_locked(opened);
        uint64_t ctrlAddr = 0, ctrlSize = 0, ringAddr = 0, ringSize = 0;
        if (IOConnectMapMemory64(opened, EnumaAudioMemoryControl, mach_task_self_,
                                 &ctrlAddr, &ctrlSize, 1u) == 0 &&
            ctrlAddr != 0 && ctrlSize >= sizeof(EnumaAudioControl) &&
            IOConnectMapMemory64(opened, EnumaAudioMemoryOutput, mach_task_self_,
                                 &ringAddr, &ringSize, 1u) == 0 &&
            ringAddr != 0 && ringSize >= ENUMA_AUDIO_RING_BYTES) {
            EnumaAudioControl *ctrl = (EnumaAudioControl *)(uintptr_t)ctrlAddr;
            if (ctrl->magic == ENUMA_AUDIO_MAGIC && ctrl->version == ENUMA_AUDIO_VERSION) {
                gAudioRing = (int16_t *)(uintptr_t)ringAddr;
                __atomic_store_n(&gAudioCtrl, ctrl, __ATOMIC_RELEASE);
            }
        }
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
    Float32 db = (scalar <= 0.0f) ? -72.0f : enuma_volume_to_db(scalar);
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

static AudioStreamBasicDescription make_float32_mono_asbd(void)
{
    AudioStreamBasicDescription d;
    memset(&d, 0, sizeof(d));
    d.mSampleRate       = ENUMA_SAMPLE_RATE;
    d.mFormatID         = kAudioFormatLinearPCM;
    d.mFormatFlags      = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    d.mBytesPerPacket   = sizeof(Float32);
    d.mFramesPerPacket  = 1u;
    d.mBytesPerFrame    = sizeof(Float32);
    d.mChannelsPerFrame = 1u;
    d.mBitsPerChannel   = 32u;
    return d;
}

static void kernel_mic_read_s16(int16_t *dst, uint32_t frames)
{
    if (!dst || frames == 0u) return;
    io_connect_t conn = __atomic_load_n(&gKernelAudioConn, __ATOMIC_ACQUIRE);
    if (conn == 0) {
        memset(dst, 0, frames * sizeof(int16_t));
        return;
    }
    size_t outSz = (size_t)frames * sizeof(int16_t);
    kern_return_t kr = IOConnectCallStructMethod(conn, kEnumaAudioSelReadInputPcm,
                                                 NULL, 0u, dst, &outSz);
    if (kr != 0) {
        memset(dst, 0, frames * sizeof(int16_t));
    }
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

static void *connect_retry_thread(void *arg)
{
    (void)arg;
    for (unsigned i = 0; i < 40u; ++i) {
        pthread_mutex_lock(&gStateLock);
        io_connect_t conn = get_kernel_audio_conn_locked();
        if (conn != 0) {
            kernel_sync_volume_locked(gVolumeScalar);
            kernel_sync_mute_locked(gMuted);
        }
        pthread_mutex_unlock(&gStateLock);
        if (conn != 0) {
            break;
        }
        struct timespec ts = { 2, 0 };
        (void)nanosleep(&ts, NULL);
    }
    return NULL;
}

static void load_persisted_audio_state(AudioServerPlugInHostRef host, Float32 *outVol, Boolean *outMuted)
{
    if (!host || !host->CopyFromStorage) {
        return;
    }
    CFStringRef kVol = CFStringCreateWithCString(kCFAllocatorDefault, "enuma.volume.milli", kCFStringEncodingUTF8);
    if (kVol) {
        CFPropertyListRef val = NULL;
        if (host->CopyFromStorage(host, kVol, &val) == kAudioHardwareNoError && val) {
            if (CFGetTypeID(val) == CFNumberGetTypeID()) {
                int32_t milli = 0;
                if (CFNumberGetValue((CFNumberRef)val, kCFNumberSInt32Type, &milli)) {
                    if (milli < 0) milli = 0;
                    if (milli > 1000) milli = 1000;
                    *outVol = (Float32)milli / 1000.0f;
                }
            }
            CFRelease(val);
        }
        CFRelease(kVol);
    }
    CFStringRef kMute = CFStringCreateWithCString(kCFAllocatorDefault, "enuma.muted", kCFStringEncodingUTF8);
    if (kMute) {
        CFPropertyListRef val = NULL;
        if (host->CopyFromStorage(host, kMute, &val) == kAudioHardwareNoError && val) {
            if (CFGetTypeID(val) == CFNumberGetTypeID()) {
                int32_t m = 0;
                if (CFNumberGetValue((CFNumberRef)val, kCFNumberSInt32Type, &m)) {
                    *outMuted = (m != 0) ? 1 : 0;
                }
            }
            CFRelease(val);
        }
        CFRelease(kMute);
    }
}

static void save_persisted_audio_int(AudioServerPlugInHostRef host, const char *key, int32_t value)
{
    if (!host || !host->WriteToStorage || !key) {
        return;
    }
    CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, key, kCFStringEncodingUTF8);
    CFNumberRef n = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &value);
    if (k && n) {
        (void)host->WriteToStorage(host, k, n);
    }
    if (n) CFRelease(n);
    if (k) CFRelease(k);
}

static OSStatus Enuma_Initialize(AudioServerPlugInDriverRef inDriver,
                                 AudioServerPlugInHostRef inHost)
{
    (void)inDriver;
    Float32 initVol = gVolumeScalar;
    Boolean initMuted = gMuted;
    load_persisted_audio_state(inHost, &initVol, &initMuted);
    pthread_mutex_lock(&gStateLock);
    gHost = inHost;
    gVolumeScalar = initVol;
    gMuted = initMuted;
    init_host_ticks_per_frame();
    io_connect_t conn = get_kernel_audio_conn_locked();
    kernel_sync_volume_locked(gVolumeScalar);
    kernel_sync_mute_locked(gMuted);
    pthread_mutex_unlock(&gStateLock);
    if (conn == 0) {
        pthread_t th = NULL;
        if (pthread_create(&th, NULL, connect_retry_thread, NULL) == 0) {
            (void)pthread_detach(th);
        }
    }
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
    case kAudioObjectPropertyModelName:
    case kAudioObjectPropertyManufacturer:
    case kAudioObjectPropertyOwnedObjects:
    case kAudioObjectPropertyControlList:
    case kAudioObjectPropertyTapList:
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
    case kAudioDevicePropertyJackIsConnected:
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
    case kAudioObjectPropertyTapList:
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

static Boolean has_mic_device_property(const AudioObjectPropertyAddress *addr)
{
    switch (addr->mSelector) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass:
    case kAudioObjectPropertyOwner:
    case kAudioObjectPropertyName:
    case kAudioObjectPropertyModelName:
    case kAudioObjectPropertyManufacturer:
    case kAudioObjectPropertyOwnedObjects:
    case kAudioObjectPropertyControlList:
    case kAudioObjectPropertyTapList:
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
    case kAudioDevicePropertyJackIsConnected:
    case kAudioDevicePropertyLatency:
    case kAudioDevicePropertySafetyOffset:
        return (addr->mScope != kAudioObjectPropertyScopeOutput) ? 1 : 0;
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
    case kObjectID_MicDevice:            return has_mic_device_property(inAddress);
    case kObjectID_MicStream_Input:      return has_stream_property(inAddress);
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
    } else if ((inObjectID == kObjectID_Device || inObjectID == kObjectID_MicDevice) &&
               inAddress->mSelector == kAudioDevicePropertyNominalSampleRate) {
        *outIsSettable = 1;
    } else if ((inObjectID == kObjectID_Stream_Output || inObjectID == kObjectID_MicStream_Input) &&
               (inAddress->mSelector == kAudioStreamPropertyIsActive ||
                inAddress->mSelector == kAudioStreamPropertyVirtualFormat ||
                inAddress->mSelector == kAudioStreamPropertyPhysicalFormat)) {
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
            *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
            *outDataSize = 2u * sizeof(AudioObjectID); return kAudioHardwareNoError;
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
        case kAudioObjectPropertyTapList:
            *outDataSize = 0u; return kAudioHardwareNoError;
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyModelName:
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
        case kAudioDevicePropertyJackIsConnected:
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

    case kObjectID_MicDevice:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
        case kAudioDevicePropertyRelatedDevices:
            *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyCustomPropertyInfoList:
        case kAudioObjectPropertyTapList:
        case kAudioObjectPropertyControlList:
            *outDataSize = 0u; return kAudioHardwareNoError;
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyModelName:
        case kAudioObjectPropertyManufacturer:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
            *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
            *outDataSize = (inAddress->mScope == kAudioObjectPropertyScopeOutput) ? 0u : sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyClockAlgorithm:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyJackIsConnected:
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
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_MicStream_Input:
    case kObjectID_Stream_Output:
        switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
            *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
        case kAudioObjectPropertyOwner:
            *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
        case kAudioObjectPropertyTapList:
            *outDataSize = 0u; return kAudioHardwareNoError;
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
        case kAudioObjectPropertyTapList:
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
        case kAudioPlugInPropertyDeviceList: {
            if (inDataSize < 2u * sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            AudioObjectID *list = (AudioObjectID *)outData;
            list[0] = kObjectID_Device;
            list[1] = kObjectID_MicDevice;
            *outDataSize = 2u * sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        }
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            AudioObjectID dev = 0u;
            if (inQualifierDataSize == sizeof(CFStringRef) && inQualifierData) {
                CFStringRef q = *(const CFStringRef *)inQualifierData;
                CFStringRef spk = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_DEVICE_UID, kCFStringEncodingUTF8);
                CFStringRef mic = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_MIC_UID, kCFStringEncodingUTF8);
                if (q && spk && CFEqual(q, spk)) dev = kObjectID_Device;
                else if (q && mic && CFEqual(q, mic)) dev = kObjectID_MicDevice;
                if (spk) CFRelease(spk);
                if (mic) CFRelease(mic);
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
        case kAudioObjectPropertyModelName:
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
        case kAudioObjectPropertyTapList:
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
        case kAudioDevicePropertyJackIsConnected:
            if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                return kAudioHardwareUnknownPropertyError;
            }
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = 1u;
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

    case kObjectID_MicDevice:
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
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_MIC_NAME, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyModelName:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_MIC_NAME, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyManufacturer:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_MANUFACTURER, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceUID:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_MIC_UID, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyModelUID:
            if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)outData = CFStringCreateWithCString(kCFAllocatorDefault, ENUMA_MIC_MODEL_UID, kCFStringEncodingUTF8);
            *outDataSize = sizeof(CFStringRef);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyControlList:
        case kAudioObjectPropertyCustomPropertyInfoList:
        case kAudioObjectPropertyTapList:
            *outDataSize = 0u;
            return kAudioHardwareNoError;
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
            if (inAddress->mScope == kAudioObjectPropertyScopeOutput) {
                *outDataSize = 0u;
                return kAudioHardwareNoError;
            }
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = kObjectID_MicStream_Input;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyRelatedDevices:
            if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
            *(AudioObjectID *)outData = kObjectID_MicDevice;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyTransportType:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = FOURCC('b','l','t','n');
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyClockAlgorithm:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyAccs:
        case kAudioDevicePropertyAuto:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = 0u;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyClockIsStable:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyJackIsConnected:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = 1u;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioDevicePropertyDeviceIsRunning:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            pthread_mutex_lock(&gStateLock);
            *(UInt32 *)outData = (gMicIOClientCount > 0u) ? 1u : 0u;
            pthread_mutex_unlock(&gStateLock);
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
        default:
            return kAudioHardwareUnknownPropertyError;
        }

    case kObjectID_MicStream_Input:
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
            *(AudioObjectID *)outData = kObjectID_MicDevice;
            *outDataSize = sizeof(AudioObjectID);
            return kAudioHardwareNoError;
        case kAudioObjectPropertyTapList:
            *outDataSize = 0u;
            return kAudioHardwareNoError;
        case kAudioStreamPropertyIsActive:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            pthread_mutex_lock(&gStateLock);
            *(UInt32 *)outData = gMicStreamActive ? 1u : 0u;
            pthread_mutex_unlock(&gStateLock);
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyStartingChannel:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = 1u; // 1 = input
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyLatency:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = 0u;
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyTerminalType:
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            *(UInt32 *)outData = FOURCC('m','i','c',' ');
            *outDataSize = sizeof(UInt32);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            if (inDataSize < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
            *(AudioStreamBasicDescription *)outData = make_float32_mono_asbd();
            *outDataSize = sizeof(AudioStreamBasicDescription);
            return kAudioHardwareNoError;
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            if (inDataSize < sizeof(AudioStreamRangedDescription)) return kAudioHardwareBadPropertySizeError;
            AudioStreamRangedDescription rd;
            rd.mFormat = make_float32_mono_asbd();
            rd.mSampleRateRange.mMinimum = ENUMA_SAMPLE_RATE;
            rd.mSampleRateRange.mMaximum = ENUMA_SAMPLE_RATE;
            *(AudioStreamRangedDescription *)outData = rd;
            *outDataSize = sizeof(AudioStreamRangedDescription);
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
        case kAudioObjectPropertyTapList:
            *outDataSize = 0u;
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
        case kAudioObjectPropertyTapList:
            *outDataSize = 0u;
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
            *(Float32 *)outData = enuma_volume_to_db(gVolumeScalar);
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
            *(Float32 *)outData = enuma_volume_to_db(*(Float32 *)outData);
            *outDataSize = sizeof(Float32);
            return kAudioHardwareNoError;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = enuma_volume_to_scalar(*(Float32 *)outData);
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
        case kAudioObjectPropertyTapList:
            *outDataSize = 0u;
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
            newScalar = enuma_volume_to_scalar(*(const Float32 *)inData);
        } else {
            return kAudioHardwareUnknownPropertyError;
        }
        if (!(newScalar >= 0.0f) || newScalar <= 1e-4f) newScalar = 0.0f;
        if (newScalar > 1.0f) newScalar = 1.0f;

        Boolean muteChanged = 0;
        Boolean newMuted = 0;
        pthread_mutex_lock(&gStateLock);
        gVolumeScalar = newScalar;
        kernel_sync_volume_locked(gVolumeScalar);
        /* #54: Sync mute when dragging volume to 0 so Control Center stays at 0 on reopen. */
        if (newScalar <= 0.0f && !gMuted) {
            gMuted = 1;
            newMuted = 1;
            muteChanged = 1;
            kernel_sync_mute_locked(1);
        } else if (newScalar > 0.0f && gMuted) {
            gMuted = 0;
            newMuted = 0;
            muteChanged = 1;
            kernel_sync_mute_locked(0);
        }
        host = gHost;
        pthread_mutex_unlock(&gStateLock);

        int32_t milli = (int32_t)(newScalar * 1000.0f + 0.5f);
        if (milli < 0) milli = 0;
        if (milli > 1000) milli = 1000;
        save_persisted_audio_int(host, "enuma.volume.milli", milli);
        if (muteChanged) {
            save_persisted_audio_int(host, "enuma.muted", newMuted ? 1 : 0);
            if (host && host->PropertiesChanged) {
                AudioObjectPropertyAddress muteAddr = {
                    kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
                };
                host->PropertiesChanged(host, kObjectID_Mute_Output_Master, 1, &muteAddr);
            }
        }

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

        save_persisted_audio_int(host, "enuma.muted", newMuted ? 1 : 0);

        changed[0] = (AudioObjectPropertyAddress){
            kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
        };
        numChanged = 1;
    } else if (inObjectID == kObjectID_MicDevice &&
               inAddress->mSelector == kAudioDevicePropertyNominalSampleRate) {
        if (inDataSize < sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
        Float64 sr = *(const Float64 *)inData;
        return (sr == ENUMA_SAMPLE_RATE) ? kAudioHardwareNoError : kAudioDeviceUnsupportedFormatError;
    } else if (inObjectID == kObjectID_MicStream_Input &&
               (inAddress->mSelector == kAudioStreamPropertyVirtualFormat ||
                inAddress->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        if (inDataSize < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
        const AudioStreamBasicDescription *f = (const AudioStreamBasicDescription *)inData;
        return (f->mSampleRate == ENUMA_SAMPLE_RATE && f->mChannelsPerFrame == 1u)
                   ? kAudioHardwareNoError
                   : kAudioDeviceUnsupportedFormatError;
    } else if (inObjectID == kObjectID_MicStream_Input &&
               inAddress->mSelector == kAudioStreamPropertyIsActive) {
        if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
        pthread_mutex_lock(&gStateLock);
        gMicStreamActive = (*(const UInt32 *)inData != 0u) ? 1 : 0;
        host = gHost;
        pthread_mutex_unlock(&gStateLock);
        changed[0] = (AudioObjectPropertyAddress){
            kAudioStreamPropertyIsActive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
        };
        numChanged = 1;
    } else if (inObjectID == kObjectID_Device &&
               inAddress->mSelector == kAudioDevicePropertyNominalSampleRate) {
        if (inDataSize < sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
        Float64 sr = *(const Float64 *)inData;
        return (sr == ENUMA_SAMPLE_RATE) ? kAudioHardwareNoError : kAudioDeviceUnsupportedFormatError;
    } else if (inObjectID == kObjectID_Stream_Output &&
               (inAddress->mSelector == kAudioStreamPropertyVirtualFormat ||
                inAddress->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        if (inDataSize < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
        const AudioStreamBasicDescription *f = (const AudioStreamBasicDescription *)inData;
        return (f->mSampleRate == ENUMA_SAMPLE_RATE && f->mChannelsPerFrame == ENUMA_CHANNELS)
                   ? kAudioHardwareNoError
                   : kAudioDeviceUnsupportedFormatError;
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
    if (inDeviceObjectID == kObjectID_MicDevice) {
        pthread_mutex_lock(&gStateLock);
        if (gMicIOClientCount == 0u) {
            if (gHostTicksPerFrame <= 0.0) init_host_ticks_per_frame();
            gMicAnchorHostTime = mach_absolute_time();
            gMicTimestampSeed++;
            io_connect_t conn = __atomic_load_n(&gKernelAudioConn, __ATOMIC_ACQUIRE);
            if (conn != 0) {
                (void)IOConnectCallStructMethod(conn, kEnumaAudioSelStartInputIO, NULL, 0u, NULL, NULL);
            }
        }
        gMicIOClientCount++;
        pthread_mutex_unlock(&gStateLock);
        return kAudioHardwareNoError;
    }
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;

    pthread_mutex_lock(&gStateLock);
    if (gIOClientCount == 0u) {
        if (gHostTicksPerFrame <= 0.0) {
            init_host_ticks_per_frame();
        }
        gAnchorHostTime = mach_absolute_time();
        gTimestampSeed++;
        __atomic_store_n(&gLimiterState.limiter_q16, ENUMA_LIMITER_Q16_UNITY, __ATOMIC_RELEASE);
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
    if (inDeviceObjectID == kObjectID_MicDevice) {
        pthread_mutex_lock(&gStateLock);
        if (gMicIOClientCount > 0u) {
            gMicIOClientCount--;
            if (gMicIOClientCount == 0u) {
                io_connect_t conn = __atomic_load_n(&gKernelAudioConn, __ATOMIC_ACQUIRE);
                if (conn != 0) {
                    (void)IOConnectCallStructMethod(conn, kEnumaAudioSelStopInputIO, NULL, 0u, NULL, NULL);
                }
            }
        }
        pthread_mutex_unlock(&gStateLock);
        return kAudioHardwareNoError;
    }
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;

    pthread_mutex_lock(&gStateLock);
    if (gIOClientCount > 0u) {
        gIOClientCount--;
        if (gIOClientCount == 0u) {
            __atomic_store_n(&gLimiterState.limiter_q16, ENUMA_LIMITER_Q16_UNITY, __ATOMIC_RELEASE);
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
    if (!outSampleTime || !outHostTime || !outSeed) return kAudioHardwareIllegalOperationError;
    if (inDeviceObjectID == kObjectID_MicDevice) {
        UInt64 now = mach_absolute_time();
        pthread_mutex_lock(&gStateLock);
        UInt64 anchor = gMicAnchorHostTime;
        UInt64 seed = gMicTimestampSeed;
        Float64 ticksPerFrame = gHostTicksPerFrame > 0.0 ? gHostTicksPerFrame : 400.0;
        pthread_mutex_unlock(&gStateLock);
        Float64 ticksPerCycle = ticksPerFrame * (Float64)ENUMA_ZERO_TS_PERIOD;
        UInt64 elapsed = (now >= anchor) ? (now - anchor) : 0ULL;
        UInt64 cycles = (UInt64)((Float64)elapsed / ticksPerCycle);
        *outSampleTime = (Float64)(cycles * (UInt64)ENUMA_ZERO_TS_PERIOD);
        *outHostTime   = anchor + (UInt64)((Float64)cycles * ticksPerCycle);
        *outSeed       = seed;
        return kAudioHardwareNoError;
    }
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;

    UInt64 now = mach_absolute_time();
    EnumaAudioControl *ctrl = __atomic_load_n(&gAudioCtrl, __ATOMIC_ACQUIRE);
    UInt64 anchor = 0;
    UInt64 seed = 1;
    Float64 ticksPerFrame = 0.0;
    if (ctrl && ctrl->out_anchor_host != 0u) {
        uint32_t seq;
        do {
            seq = ctrl->out_seq;
            anchor = ctrl->out_anchor_host;
        } while ((seq & 1u) || seq != ctrl->out_seq);
        seed = 1u + (seq / 2u);
        ticksPerFrame = (Float64)ctrl->ticks_per_frame_q32 / 4294967296.0;
    } else {
        pthread_mutex_lock(&gStateLock);
        anchor = gAnchorHostTime;
        seed = gTimestampSeed;
        ticksPerFrame = gHostTicksPerFrame;
        pthread_mutex_unlock(&gStateLock);
    }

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
    if (!outWillDo || !outWillDoInPlace) return kAudioHardwareIllegalOperationError;
    if (inDeviceObjectID == kObjectID_MicDevice) {
        *outWillDo = (inOperationID == kAudioServerPlugInIOOperationReadInput) ? 1 : 0;
        *outWillDoInPlace = 1;
        return kAudioHardwareNoError;
    }
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;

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
    (void)inDriver; (void)inStreamObjectID;
    (void)inClientID; (void)inIOCycleInfo; (void)ioSecondaryBuffer;
    if (inDeviceObjectID == kObjectID_MicDevice) {
        if (inOperationID == kAudioServerPlugInIOOperationReadInput &&
            ioMainBuffer && inIOBufferFrameSize > 0u) {
            Float32 *dst = (Float32 *)ioMainBuffer;
            UInt32 done = 0u;
            while (done < inIOBufferFrameSize) {
                UInt32 chunk = inIOBufferFrameSize - done;
                if (chunk > 2048u) chunk = 2048u;
                kernel_mic_read_s16(gMicPcmScratch, chunk);
                for (UInt32 i = 0u; i < chunk; ++i) {
                    dst[done + i] = (Float32)gMicPcmScratch[i] * (1.0f / 32768.0f);
                }
                done += chunk;
            }
        }
        return kAudioHardwareNoError;
    }
    if (inOperationID != kAudioServerPlugInIOOperationWriteMix ||
        !ioMainBuffer || inIOBufferFrameSize == 0u) {
        return kAudioHardwareNoError;
    }

    EnumaAudioControl *ctrl = __atomic_load_n(&gAudioCtrl, __ATOMIC_ACQUIRE);
    int16_t *ring = gAudioRing;
    if (ctrl && ring && inIOCycleInfo) {
        const Float32 *src = (const Float32 *)ioMainBuffer;
        uint64_t t = (uint64_t)inIOCycleInfo->mOutputTime.mSampleTime;
        for (UInt32 i = 0u; i < inIOBufferFrameSize; ++i, ++t) {
            int16_t *dst = ring + 2u * (t & (ENUMA_AUDIO_RING_FRAMES - 1u));
            /* #4: -4.0 dBFS linear mix + hard clamp (prevents ring clipping; analog loudness raised to 14.5 dB). */
            int32_t sl = (int32_t)dst[0] + (int32_t)(src[2u * i + 0u] * 20675.0f);
            int32_t sr = (int32_t)dst[1] + (int32_t)(src[2u * i + 1u] * 20675.0f);
            if (sl > 32767) sl = 32767; else if (sl < -32768) sl = -32768;
            if (sr > 32767) sr = 32767; else if (sr < -32768) sr = -32768;
            dst[0] = (int16_t)sl;
            dst[1] = (int16_t)sr;
        }
        if (t > ctrl->out_written) {
            ctrl->out_written = t;
        }
        return kAudioHardwareNoError;
    }

    io_connect_t conn = __atomic_load_n(&gKernelAudioConn, __ATOMIC_ACQUIRE);
    if (conn == 0) {
        return kAudioHardwareNoError;
    }

    const Float32 *src = (const Float32 *)ioMainBuffer;
    int16_t pcmChunk[ENUMA_PCM_CHUNK_FRAMES * ENUMA_CHANNELS];
    EnumaSoftLimiterState lim = {
        __atomic_load_n(&gLimiterState.limiter_q16, __ATOMIC_RELAXED)
    };
    UInt32 framesRemaining = inIOBufferFrameSize;
    UInt32 frameOffset = 0u;
    while (framesRemaining > 0u) {
        UInt32 chunkFrames = (framesRemaining > ENUMA_PCM_CHUNK_FRAMES)
                                 ? ENUMA_PCM_CHUNK_FRAMES
                                 : framesRemaining;
        UInt32 sampleCount = chunkFrames * ENUMA_CHANNELS;
        const Float32 *inPtr = src + (size_t)frameOffset * ENUMA_CHANNELS;
        enuma_soft_limit_s16(&lim, inPtr, pcmChunk, chunkFrames);
        (void)IOConnectCallStructMethod(conn, ENUMA_AUDIO_SEL_WRITE_PCM_S16,
                                        pcmChunk, (size_t)sampleCount * sizeof(int16_t),
                                        NULL, NULL);
        frameOffset += chunkFrames;
        framesRemaining -= chunkFrames;
    }
    __atomic_store_n(&gLimiterState.limiter_q16, lim.limiter_q16, __ATOMIC_RELAXED);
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

// ---------------------------------------------------------------------------
// VirtualAudio.plugin non-PAC arm64 dyld GOT rebind
// Disables VirtualAudio's "siri_ducking_for_speaker" gate so speaker routes
// are not rejected for missing Apple FDR Thiele-Small calibration.
// ---------------------------------------------------------------------------

struct enuma_mh64 {
    uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved;
};
struct enuma_lc {
    uint32_t cmd, cmdsize;
};
struct enuma_seg64 {
    uint32_t cmd, cmdsize;
    char     segname[16];
    uint64_t vmaddr, vmsize, fileoff, filesize;
    uint32_t maxprot, initprot, nsects, flags;
};
struct enuma_sect64 {
    char     sectname[16], segname[16];
    uint64_t addr, size;
    uint32_t offset, align, reloff, nreloc, flags, reserved1, reserved2, reserved3;
};
struct enuma_symtab {
    uint32_t cmd, cmdsize, symoff, nsyms, stroff, strsize;
};
struct enuma_dysym {
    uint32_t cmd, cmdsize, r[12], indirectsymoff, nindirectsyms, r2[4];
};
struct enuma_nlist64 {
    uint32_t n_strx;
    uint8_t  n_type, n_sect;
    uint16_t n_desc;
    uint64_t n_value;
};

static int (*gRealFeatureEnabled)(const char *, const char *);

static int enuma_hook_feature(const char *domain, const char *feature)
{
    if (domain && feature &&
        strcmp(domain, "VirtualAudio") == 0 &&
        strcmp(feature, "siri_ducking_for_speaker") == 0) {
        return 0;
    }
    return gRealFeatureEnabled ? gRealFeatureEnabled(domain, feature) : 0;
}

static void rebind_virtual_audio(const struct enuma_mh64 *h, intptr_t slide)
{
    const struct enuma_lc *lc = (const struct enuma_lc *)(h + 1);
    const struct enuma_seg64 *linkedit = NULL;
    const struct enuma_symtab *symtab = NULL;
    const struct enuma_dysym *dysym = NULL;
    for (uint32_t i = 0; i < h->ncmds; ++i, lc = (const struct enuma_lc *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd == 0x19u && strcmp(((const struct enuma_seg64 *)lc)->segname, "__LINKEDIT") == 0) {
            linkedit = (const struct enuma_seg64 *)lc;
        } else if (lc->cmd == 0x2u) {
            symtab = (const struct enuma_symtab *)lc;
        } else if (lc->cmd == 0xBu) {
            dysym = (const struct enuma_dysym *)lc;
        }
    }
    if (!linkedit || !symtab || !dysym) {
        return;
    }
    const uintptr_t base = (uintptr_t)slide + (uintptr_t)linkedit->vmaddr - (uintptr_t)linkedit->fileoff;
    const struct enuma_nlist64 *syms = (const struct enuma_nlist64 *)(base + symtab->symoff);
    const char *strs = (const char *)(base + symtab->stroff);
    const uint32_t *indirect = (const uint32_t *)(base + dysym->indirectsymoff);
    const size_t pgsz = (size_t)getpagesize();

    lc = (const struct enuma_lc *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; ++i, lc = (const struct enuma_lc *)((const uint8_t *)lc + lc->cmdsize)) {
        if (lc->cmd != 0x19u) {
            continue;
        }
        const struct enuma_seg64 *seg = (const struct enuma_seg64 *)lc;
        const struct enuma_sect64 *sect = (const struct enuma_sect64 *)(seg + 1);
        for (uint32_t s = 0; s < seg->nsects; ++s, ++sect) {
            const uint32_t stype = sect->flags & 0xFFu;
            if (stype != 0x6u && stype != 0x7u) {
                continue; // S_NON_LAZY_SYMBOL_POINTERS / S_LAZY_SYMBOL_POINTERS
            }
            void **slots = (void **)((uintptr_t)slide + (uintptr_t)sect->addr);
            for (uint64_t k = 0; k < sect->size / sizeof(void *); ++k) {
                const uint32_t idx = indirect[sect->reserved1 + k];
                if (idx & 0xC0000000u) {
                    continue;
                }
                const char *name = strs + syms[idx].n_strx;
                if (strcmp(name, "__os_feature_enabled_impl") != 0 || slots[k] == (void *)enuma_hook_feature) {
                    continue;
                }
                const uintptr_t page = (uintptr_t)&slots[k] & ~(pgsz - 1u);
                if (mprotect((void *)page, pgsz, 3) != 0 &&
                    vm_protect(mach_task_self_, page, pgsz, 0, 0x13) != 0) {
                    continue;
                }
                if (!gRealFeatureEnabled) {
                    gRealFeatureEnabled = (int (*)(const char *, const char *))slots[k];
                }
                slots[k] = (void *)enuma_hook_feature;
            }
        }
    }
}

static void enuma_image_added(const struct mach_header *h, intptr_t slide)
{
    const struct enuma_mh64 *mh = (const struct enuma_mh64 *)h;
    Dl_info info;
    if (!mh || mh->magic != 0xFEEDFACFu || !dladdr(h, &info) || !info.dli_fname ||
        !strstr(info.dli_fname, "VirtualAudio.plugin/")) {
        return;
    }
    rebind_virtual_audio(mh, slide);
}

__attribute__((constructor))
static void enuma_watch_virtual_audio(void)
{
    _dyld_register_func_for_add_image(enuma_image_added);
}
