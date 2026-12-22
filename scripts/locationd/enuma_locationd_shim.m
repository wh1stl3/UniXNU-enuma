// SPDX-License-Identifier: MIT
// Derived from Kerfand-UniXNU-fuxi (package/FuxiAppleID.mm, commit f241c32, MIT License).
// Disables CLAutoCohortUtilities in 21H461 locationd to prevent cohort/FPAC crashes on enuma.

#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <unistd.h>

static NSDictionary *enuma_loc_compute_cohort_map(id self, SEL _cmd, id graph) {
    (void)self;
    (void)_cmd;
    (void)graph;
    return @{};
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

    int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
    if (fd >= 0) {
        char buf[96];
        int n = snprintf(buf, sizeof(buf),
                         "[enuma-loc] CLAutoCohortUtilities disabled (cls=%d hooked=%d)\n",
                         cls != Nil, hooked);
        if (n > 0) {
            size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
            (void)write(fd, buf, len);
        }
        close(fd);
    }
}
