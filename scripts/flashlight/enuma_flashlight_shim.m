// SPDX-License-Identifier: MIT
// Control Center flashlight UI bridge for enuma (PM8150L torch via EnumaTorchService).
// Derived from Kerfand-UniXNU-fuxi/package/FuxiAppleID.mm (lines 1330-1513, MIT License).
// Build with -fno-objc-arc so enuma_avf_init preserves Objective-C init ownership semantics.

#import <Foundation/Foundation.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static float gEnumaTorchLevel = 0.0f;
static uint32_t gTorchConn = 0;
static int gLastSentPct = -1;
static pthread_mutex_t gTorchMutex = PTHREAD_MUTEX_INITIALIZER;

static void (*gOrigSbSetLevel)(id, SEL, NSUInteger) = NULL;
static void (*gOrigSbOn)(id, SEL, id) = NULL;
static void (*gOrigSbOff)(id, SEL, id) = NULL;
static void (*gOrigSbPrivOn)(id, SEL) = NULL;
static void (*gOrigSbPrivOff)(id, SEL) = NULL;
static IMP gOrigAvfDummy = NULL;

static bool gHookedAvfHas = false, gHookedAvfInit = false, gHookedAvfAvail = false;
static bool gHookedAvfOver = false, gHookedAvfLevel = false, gHookedAvfOn = false;
static bool gHookedAvfOff = false, gHookedAvfSet = false, gHookedAvfBeam = false;
static bool gHookedSbHas = false, gHookedSbAvail = false, gHookedSbOver = false;
static bool gHookedSbSetLevel = false, gHookedSbOn = false, gHookedSbOff = false;
static bool gHookedSbPrivOn = false, gHookedSbPrivOff = false;

static void enuma_log_console(const char *msg) {
    int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
    if (fd >= 0) {
        size_t len = strlen(msg);
        (void)write(fd, msg, len);
        close(fd);
    }
}

typedef CFMutableDictionaryRef (*fn_match)(const char *);
typedef uint32_t (*fn_get)(uint32_t, CFDictionaryRef);
typedef int (*fn_open)(uint32_t, uint32_t, uint32_t, uint32_t *);
typedef int (*fn_call)(uint32_t, uint32_t, const uint64_t *, uint32_t, uint64_t *, uint32_t *);
typedef int (*fn_rel)(uint32_t);

static fn_match gMatch = NULL;
static fn_get gGet = NULL;
static fn_open gOpen = NULL;
static fn_call gCall = NULL;
static fn_rel gRel = NULL;

static void enuma_load_iokit_once(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_LAZY);
        if (iokit) {
            gMatch = (fn_match)dlsym(iokit, "IOServiceMatching");
            gGet = (fn_get)dlsym(iokit, "IOServiceGetMatchingService");
            gOpen = (fn_open)dlsym(iokit, "IOServiceOpen");
            gCall = (fn_call)dlsym(iokit, "IOConnectCallScalarMethod");
            gRel = (fn_rel)dlsym(iokit, "IOObjectRelease");
        }
    });
}

static void enuma_torch_send_pct(float level) {
    if (level < 0.0f) level = 0.0f;
    if (level > 1.0f) level = 1.0f;
    int pct = (int)(level * 100.0f + 0.5f);
    if (level > 0.0f && pct == 0) pct = 1;

    enuma_load_iokit_once();

    pthread_mutex_lock(&gTorchMutex);
    if (pct == gLastSentPct) {
        pthread_mutex_unlock(&gTorchMutex);
        return;
    }
    if (!gTorchConn && gMatch && gGet && gOpen) {
        uint32_t svc = gGet(0, gMatch("EnumaTorchService"));
        if (svc) {
            (void)gOpen(svc, mach_task_self(), 0, &gTorchConn);
            if (gRel) gRel(svc);
        }
    }
    if (gTorchConn && gCall) {
        uint64_t arg = (uint64_t)pct;
        int kr = gCall(gTorchConn, 0, &arg, 1, NULL, NULL);
        if (kr == 0) {
            gLastSentPct = pct;
        } else {
            char buf[96];
            snprintf(buf, sizeof(buf), "[enuma-torch] call pct=%d kr=0x%x\n", pct, kr);
            enuma_log_console(buf);
        }
    } else {
        char buf[96];
        snprintf(buf, sizeof(buf), "[enuma-torch] service unavailable conn=%u\n", gTorchConn);
        enuma_log_console(buf);
    }
    pthread_mutex_unlock(&gTorchMutex);
}

static void enuma_swizzle(Class cls, const char *name, IMP newImp, IMP *origOut, bool *done) {
    if (!cls || *done) return;
    SEL sel = sel_registerName(name);
    Method m = class_getInstanceMethod(cls, sel);
    if (!m) return;
    IMP orig = method_getImplementation(m);
    if (origOut) *origOut = orig;
    const char *types = method_getTypeEncoding(m);
    if (!class_addMethod(cls, sel, newImp, types)) {
        method_setImplementation(m, newImp);
    }
    *done = true;
}

static void enuma_sb_privOn(id self, SEL _cmd) {
    if (gOrigSbPrivOn) gOrigSbPrivOn(self, _cmd);
    if (gEnumaTorchLevel <= 0.0f) gEnumaTorchLevel = 0.5f;
    enuma_torch_send_pct(gEnumaTorchLevel);
}

static void enuma_sb_privOff(id self, SEL _cmd) {
    if (gOrigSbPrivOff) gOrigSbPrivOff(self, _cmd);
    gEnumaTorchLevel = 0.0f;
    enuma_torch_send_pct(0.0f);
}

static void enuma_sb_setLevel(id self, SEL _cmd, NSUInteger level) {
    if (gOrigSbSetLevel) gOrigSbSetLevel(self, _cmd, level);
    float f = (level == 0) ? 0.0f : ((level >= 4) ? 1.0f : (float)level * 0.25f);
    gEnumaTorchLevel = f;
    enuma_torch_send_pct(f);
}

static void enuma_sb_turnOn(id self, SEL _cmd, id reason) {
    if (gOrigSbOn) gOrigSbOn(self, _cmd, reason);
    if (gEnumaTorchLevel <= 0.0f) {
        gEnumaTorchLevel = 0.5f;
        enuma_torch_send_pct(0.5f);
    }
}

static void enuma_sb_turnOff(id self, SEL _cmd, id reason) {
    if (gOrigSbOff) gOrigSbOff(self, _cmd, reason);
    gEnumaTorchLevel = 0.0f;
    enuma_torch_send_pct(0.0f);
}

static id enuma_avf_init(id self, SEL _cmd) {
    (void)_cmd;
    return self;
}

static BOOL enuma_avf_no(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return NO;
}

static BOOL enuma_avf_yes(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return YES;
}

static float enuma_avf_level(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return gEnumaTorchLevel;
}

static BOOL enuma_avf_turnOn(id self, SEL _cmd, NSError **outError) {
    (void)_cmd;
    if (outError) *outError = nil;
    if (gEnumaTorchLevel <= 0.0f) {
        [self willChangeValueForKey:@"flashlightLevel"];
        gEnumaTorchLevel = 0.5f;
        enuma_torch_send_pct(gEnumaTorchLevel);
        [self didChangeValueForKey:@"flashlightLevel"];
    }
    return YES;
}

static void enuma_avf_turnOff(id self, SEL _cmd) {
    (void)_cmd;
    [self willChangeValueForKey:@"flashlightLevel"];
    gEnumaTorchLevel = 0.0f;
    enuma_torch_send_pct(0.0f);
    [self didChangeValueForKey:@"flashlightLevel"];
}

static BOOL enuma_avf_setLevel(id self, SEL _cmd, float level, NSError **outError) {
    (void)_cmd;
    if (outError) *outError = nil;
    if (level < 0.0f) level = 0.0f;
    if (level > 1.0f) level = 1.0f;
    [self willChangeValueForKey:@"flashlightLevel"];
    gEnumaTorchLevel = level;
    enuma_torch_send_pct(level);
    [self didChangeValueForKey:@"flashlightLevel"];
    return YES;
}

__attribute__((constructor))
static void enuma_flashlight_shim_init(void) {
    dlopen("/System/Library/PrivateFrameworks/AVFCapture.framework/AVFCapture", RTLD_LAZY);
    dlopen("/System/Library/PrivateFrameworks/SpringBoardUIServices.framework/SpringBoardUIServices", RTLD_LAZY);

    Class avf = objc_getClass("AVFlashlight");
    if (avf) {
        Class avfMeta = object_getClass((id)avf);
        if (avfMeta) enuma_swizzle(avfMeta, "hasFlashlight", (IMP)enuma_avf_yes, &gOrigAvfDummy, &gHookedAvfHas);
        enuma_swizzle(avf, "init", (IMP)enuma_avf_init, &gOrigAvfDummy, &gHookedAvfInit);
        enuma_swizzle(avf, "isAvailable", (IMP)enuma_avf_yes, &gOrigAvfDummy, &gHookedAvfAvail);
        enuma_swizzle(avf, "isOverheated", (IMP)enuma_avf_no, &gOrigAvfDummy, &gHookedAvfOver);
        enuma_swizzle(avf, "flashlightLevel", (IMP)enuma_avf_level, &gOrigAvfDummy, &gHookedAvfLevel);
        enuma_swizzle(avf, "turnPowerOnWithError:", (IMP)enuma_avf_turnOn, &gOrigAvfDummy, &gHookedAvfOn);
        enuma_swizzle(avf, "turnPowerOff", (IMP)enuma_avf_turnOff, &gOrigAvfDummy, &gHookedAvfOff);
        enuma_swizzle(avf, "setFlashlightLevel:withError:", (IMP)enuma_avf_setLevel, &gOrigAvfDummy, &gHookedAvfSet);
        enuma_swizzle(avf, "beamWidthControlSupported", (IMP)enuma_avf_no, &gOrigAvfDummy, &gHookedAvfBeam);
    }
    Class sb = objc_getClass("SBUIFlashlightController");
    if (sb) {
        Class sbMeta = object_getClass((id)sb);
        if (sbMeta) enuma_swizzle(sbMeta, "deviceSupportsFlashlight", (IMP)enuma_avf_yes, &gOrigAvfDummy, &gHookedSbHas);
        enuma_swizzle(sb, "isAvailable", (IMP)enuma_avf_yes, &gOrigAvfDummy, &gHookedSbAvail);
        enuma_swizzle(sb, "isOverheated", (IMP)enuma_avf_no, &gOrigAvfDummy, &gHookedSbOver);
        enuma_swizzle(sb, "setLevel:", (IMP)enuma_sb_setLevel, (IMP *)&gOrigSbSetLevel, &gHookedSbSetLevel);
        enuma_swizzle(sb, "turnFlashlightOnForReason:", (IMP)enuma_sb_turnOn, (IMP *)&gOrigSbOn, &gHookedSbOn);
        enuma_swizzle(sb, "turnFlashlightOffForReason:", (IMP)enuma_sb_turnOff, (IMP *)&gOrigSbOff, &gHookedSbOff);
        enuma_swizzle(sb, "_turnPowerOn", (IMP)enuma_sb_privOn, (IMP *)&gOrigSbPrivOn, &gHookedSbPrivOn);
        enuma_swizzle(sb, "_turnPowerOff", (IMP)enuma_sb_privOff, (IMP *)&gOrigSbPrivOff, &gHookedSbPrivOff);
    }

    char buf[128];
    snprintf(buf, sizeof(buf),
             "[enuma-torch] init avf=%d%d%d%d%d sb=%d%d%d%d%d\n",
             gHookedAvfHas, gHookedAvfInit, gHookedAvfAvail, gHookedAvfOn, gHookedAvfSet,
             gHookedSbHas, gHookedSbAvail, gHookedSbSetLevel, gHookedSbOn, gHookedSbPrivOn);
    enuma_log_console(buf);
}
