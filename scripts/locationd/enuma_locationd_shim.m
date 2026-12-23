// SPDX-License-Identifier: MIT
// Derived from Kerfand-UniXNU-fuxi (package/FuxiAppleID.mm, commit f241c32, MIT License).
// Disables CLAutoCohortUtilities in 21H461 locationd to prevent cohort/FPAC crashes on enuma.

#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <unistd.h>

static id enuma_loc_compute_cohort_map(id self, SEL _cmd, id graph) {
    (void)self;
    (void)_cmd;
    (void)graph;
    return ((id (*)(Class, SEL))objc_msgSend)(objc_getClass("NSDictionary"), sel_registerName("dictionary"));
}

static void enuma_loc_enable_auto_cohort(id self, SEL _cmd, id path) {
    (void)self;
    (void)_cmd;
    (void)path;
}

__attribute__((constructor))
static void enuma_locationd_shim_init(void) {
    dlopen("/System/Library/PrivateFrameworks/LocationSupport.framework/LocationSupport", RTLD_NOW);
    Class cls = objc_getClass("CLAutoCohortUtilities");
    int hooked = 0;
    if (cls) {
        Class meta = object_getClass((id)cls);
        SEL computeSel = sel_registerName("computeAutoCohortMapWithStarterGraph:");
        Method m1 = class_getClassMethod(cls, computeSel);
        if (m1) {
            method_setImplementation(m1, (IMP)enuma_loc_compute_cohort_map);
            hooked++;
        } else if (meta) {
            if (class_addMethod(meta, computeSel, (IMP)enuma_loc_compute_cohort_map, "@@:@")) {
                hooked++;
            }
        }
        SEL enableSel = sel_registerName("enableAutoCohortingForProcessAtPath:");
        Method m2 = class_getClassMethod(cls, enableSel);
        if (m2) {
            method_setImplementation(m2, (IMP)enuma_loc_enable_auto_cohort);
            hooked++;
        }
    }

    int loc_en = -1, wifi_loc = -1, wifi_svc = -1;
    CFStringRef key = CFSTR("LocationServicesEnabledIn8.0");
    CFStringRef app = CFSTR("com.apple.locationd");
    CFStringRef user = CFSTR("mobile");
    CFPropertyListRef cur = CFPreferencesCopyValue(key, app, user, kCFPreferencesCurrentHost);
    if (!cur || (CFGetTypeID(cur) == CFBooleanGetTypeID() && !CFBooleanGetValue((CFBooleanRef)cur))) {
        CFPreferencesSetValue(key, kCFBooleanTrue, app, user, kCFPreferencesCurrentHost);
        CFPreferencesSynchronize(app, user, kCFPreferencesCurrentHost);
        loc_en = 2;
    } else if (CFGetTypeID(cur) == CFBooleanGetTypeID()) {
        loc_en = CFBooleanGetValue((CFBooleanRef)cur) ? 1 : 0;
    }
    if (cur) CFRelease(cur);

    typedef BOOL (*BoolClsMsgFn)(Class, SEL);
    SEL supSel = sel_registerName("isSupported");
    Class wLocCls = objc_getClass("CLWifiLocationProviderAdapter");
    if (wLocCls && class_getClassMethod(wLocCls, supSel)) {
        wifi_loc = ((BoolClsMsgFn)objc_msgSend)(wLocCls, supSel) ? 1 : 0;
    }
    Class wSvcCls = objc_getClass("CLWifiServiceAdapter");
    if (wSvcCls && class_getClassMethod(wSvcCls, supSel)) {
        wifi_svc = ((BoolClsMsgFn)objc_msgSend)(wSvcCls, supSel) ? 1 : 0;
    }

    int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
    if (fd >= 0) {
        char buf[160];
        int n = snprintf(buf, sizeof(buf),
                         "[enuma-loc] CLAutoCohortUtilities disabled (cls=%d hooked=%d) loc_en=%d wifi_loc=%d wifi_svc=%d\n",
                         cls != Nil, hooked, loc_en, wifi_loc, wifi_svc);
        if (n > 0) {
            size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
            (void)write(fd, buf, len);
        }
        close(fd);
    }
}
