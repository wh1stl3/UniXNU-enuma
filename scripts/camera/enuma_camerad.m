/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * enuma_camerad.m — C6 CoreMediaIO camera extension daemon for Xiaomi Pad 5 Pro 5G (enuma).
 * Derived in architecture from rui12366B-UniXNU-gts7xlwifi/tools/t970camerad/t970camerad.m (BSD-2-Clause-Patent).
 * Uses package/camera/EnumaCameraAbi.h and EnumaCameraDemosaic.h.
 */
#include <os/availability.h>
#undef API_UNAVAILABLE
#define API_UNAVAILABLE(...)
#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <IOKit/IOKitLib.h>
#import <CoreMediaIO/CMIOExtension.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "EnumaCameraAbi.h"
#include "EnumaCameraDemosaic.h"

static uint32_t gStage = 0u;
static uint32_t gFramesSent = 0u;
static io_connect_t gConn = 0;
static EnumaCameraControl *gCtl = NULL;
static const uint8_t *gFrames = NULL;
static uint64_t gFrameBytes = 0u;
static uint32_t gBayerOrder = ENUMA_CAM_BAYER_BGGR;
static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;

static void report_slot(uint32_t slot, uint32_t val)
{
    if (!gConn || slot >= 8u) return;
    const uint64_t in[2] = { slot, val };
    (void)IOConnectCallScalarMethod(gConn, EnumaCameraReport, in, 2, NULL, NULL);
}

static void mark_stage(uint32_t bit)
{
    pthread_mutex_lock(&gLock);
    gStage |= bit;
    uint32_t v = gStage;
    pthread_mutex_unlock(&gLock);
    report_slot(0u, v);
}

static void mark_fail(uint32_t at, int code)
{
    fprintf(stderr, "enuma-camerad: error %d at stage 0x%x\n", code, at);
    fflush(stderr);
    report_slot(3u, ((uint32_t)code & 0xFFFFu) | ((at & 0xFFFFu) << 16));
}

static BOOL open_camera_service(void)
{
    if (gConn) return YES;
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("EnumaCamera"));
    if (!svc) return NO;
    io_connect_t conn = 0;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        mark_fail(0x02u, kr);
        return NO;
    }
    mach_vm_address_t ctl_va = 0, frm_va = 0;
    mach_vm_size_t ctl_sz = 0, frm_sz = 0;
    kr = IOConnectMapMemory64(conn, EnumaCameraMemoryControl, mach_task_self(),
                              &ctl_va, &ctl_sz, kIOMapAnywhere);
    if (kr == KERN_SUCCESS) {
        kr = IOConnectMapMemory64(conn, EnumaCameraMemoryFrames, mach_task_self(),
                                  &frm_va, &frm_sz,
                                  kIOMapAnywhere | kIOMapReadOnly | kIOMapWriteCombineCache);
    }
    EnumaCameraControl *ctl = (EnumaCameraControl *)(uintptr_t)ctl_va;
    if (kr != KERN_SUCCESS || !ctl || ctl_sz < sizeof(EnumaCameraControl) ||
        ctl->magic != ENUMA_CAMERA_MAGIC ||
        ctl->version != ENUMA_CAMERA_VERSION) {
        mark_fail(0x03u, kr ? kr : -1);
        IOServiceClose(conn);
        return NO;
    }
    gConn = conn;
    gCtl = ctl;
    gFrames = (const uint8_t *)(uintptr_t)frm_va;
    gFrameBytes = frm_sz;
    ctl->reading = ENUMA_CAMERA_NONE;
    mark_stage(0x02u);
    fprintf(stderr, "enuma-camerad: connected to EnumaCamera, frames=%llu bytes\n",
            (unsigned long long)frm_sz);
    fflush(stderr);
    return YES;
}

typedef struct { uint32_t width, height; OSType pixfmt; } EnumaOutFmt;
static const EnumaOutFmt kOutFmts[2] = {
    { 1280u,  720u, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange }, /* 0: '420f' */
    { 1640u, 1232u, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange }, /* 1: '420f' */
};

static pthread_mutex_t gHwLock = PTHREAD_MUTEX_INITIALIZER;
static BOOL gHwStreaming = NO;

@interface EnumaStreamSource : NSObject <CMIOExtensionStreamSource>
@property(nonatomic, strong) CMIOExtensionStream *stream;
@property(atomic, strong) NSArray<CMIOExtensionStreamFormat *> *formats;
@property(nonatomic) NSUInteger activeFormatIndex;
@property(nonatomic) uint32_t cameraSlot; /* 0=Front OV8856, 1=Back OV50C40 */
@end

@interface EnumaDeviceSource : NSObject <CMIOExtensionDeviceSource>
@property(nonatomic, strong) CMIOExtensionDevice *device;
@property(nonatomic, strong) EnumaStreamSource *streamSource;
@property(nonatomic, copy) NSString *modelName;
@end

@interface EnumaProviderSource : NSObject <CMIOExtensionProviderSource>
@property(nonatomic, strong) CMIOExtensionProvider *provider;
@property(nonatomic, strong) NSArray<EnumaDeviceSource *> *deviceSources;
@end

static void *cam_capture_thread(void *arg);

@implementation EnumaStreamSource {
    volatile BOOL _running;
    pthread_t _thread;
    CVPixelBufferPoolRef _pool;
    CMVideoFormatDescriptionRef _fd;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObjects:CMIOExtensionPropertyStreamActiveFormatIndex,
                                 CMIOExtensionPropertyStreamFrameDuration, nil];
}

- (CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties error:(NSError **)error {
    CMIOExtensionStreamProperties *p = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyStreamActiveFormatIndex]) {
        p.activeFormatIndex = @(self.activeFormatIndex);
    }
    if ([properties containsObject:CMIOExtensionPropertyStreamFrameDuration]) {
        CMTime d = CMTimeMake(1, 30);
        p.frameDuration = CFBridgingRelease(CMTimeCopyAsDictionary(d, kCFAllocatorDefault));
    }
    return p;
}

- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)p error:(NSError **)error {
    if (p.activeFormatIndex && p.activeFormatIndex.unsignedIntegerValue < self.formats.count) {
        self.activeFormatIndex = p.activeFormatIndex.unsignedIntegerValue;
        mark_stage(0x400u);
    }
    return YES;
}

- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client {
    return YES;
}

- (BOOL)startStreamAndReturnError:(NSError **)error {
    mark_stage(0x20u);
    if (!open_camera_service()) {
        if (error) *error = [NSError errorWithDomain:NSOSStatusErrorDomain code:kIOReturnNotReady userInfo:nil];
        return NO;
    }
    if (_running) return YES;
    const EnumaOutFmt fmt = kOutFmts[self.activeFormatIndex < 2u ? self.activeFormatIndex : 0u];
    if (_pool) { CVPixelBufferPoolRelease(_pool); _pool = NULL; }
    if (_fd) { CFRelease(_fd); _fd = NULL; }
    NSDictionary *attrs = @{
        (id)kCVPixelBufferPixelFormatTypeKey: @(fmt.pixfmt),
        (id)kCVPixelBufferWidthKey: @(fmt.width),
        (id)kCVPixelBufferHeightKey: @(fmt.height),
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
    };
    CVReturn cr = CVPixelBufferPoolCreate(kCFAllocatorDefault,
                                          (__bridge CFDictionaryRef)@{ (id)kCVPixelBufferPoolMinimumBufferCountKey: @4 },
                                          (__bridge CFDictionaryRef)attrs, &_pool);
    if (cr != kCVReturnSuccess) {
        mark_fail(0x21u, cr);
        return NO;
    }
    pthread_mutex_lock(&gHwLock);
    if (gHwStreaming) {
        (void)IOConnectCallScalarMethod(gConn, EnumaCameraStop, NULL, 0, NULL, NULL);
        gHwStreaming = NO;
    }
    const uint64_t slotArg = (self.cameraSlot <= 1u) ? self.cameraSlot : 0u;
    kern_return_t kr = IOConnectCallScalarMethod(gConn, EnumaCameraStart, &slotArg, 1, NULL, NULL);
    if (kr != KERN_SUCCESS) {
        pthread_mutex_unlock(&gHwLock);
        mark_fail(0x22u, kr);
        if (error) *error = [NSError errorWithDomain:NSOSStatusErrorDomain code:kr userInfo:nil];
        return NO;
    }
    gHwStreaming = YES;
    _running = YES;
    if (pthread_create(&_thread, NULL, cam_capture_thread, (__bridge void *)self) != 0) {
        _running = NO;
        gHwStreaming = NO;
        (void)IOConnectCallScalarMethod(gConn, EnumaCameraStop, NULL, 0, NULL, NULL);
        pthread_mutex_unlock(&gHwLock);
        mark_fail(0x23u, -2);
        return NO;
    }
    pthread_mutex_unlock(&gHwLock);
    return YES;
}

- (BOOL)stopStreamAndReturnError:(NSError **)error {
    if (_running) {
        _running = NO;
        pthread_join(_thread, NULL);
    }
    pthread_mutex_lock(&gHwLock);
    if (gConn && gHwStreaming) {
        (void)IOConnectCallScalarMethod(gConn, EnumaCameraStop, NULL, 0, NULL, NULL);
        gHwStreaming = NO;
    }
    pthread_mutex_unlock(&gHwLock);
    mark_stage(0x100u);
    return YES;
}

- (void)runCaptureLoop {
    EnumaCameraControl *k = gCtl;
    for (int i = 0; i < 1000 && _running && k->state != EnumaCameraStreaming; ++i) {
        if (k->state == EnumaCameraFailed) { mark_fail(0x40u, k->error); _running = NO; return; }
        usleep(10000);
    }
    if (k->state != EnumaCameraStreaming) { mark_fail(0x41u, -3); _running = NO; return; }
    mark_stage(0x40u);

    const uint32_t sw = k->width, sh = k->height, stride = k->stride;
    if (k->buffers == 0u || k->buffers > ENUMA_CAMERA_MAX_BUFFERS ||
        (uint64_t)k->buffer_offset[k->buffers - 1u] + (uint64_t)stride * sh > gFrameBytes) {
        mark_fail(0x42u, -4);
        _running = NO;
        return;
    }

    mach_timebase_info_data_t tb = { 1, 1 };
    mach_timebase_info(&tb);
    EnumaCamTone tone = { 0 };
    uint32_t last_seq = k->seq;

    while (_running) {
        if (k->state != EnumaCameraStreaming) { mark_fail(0x43u, -5); break; }
        if (k->seq == last_seq) { usleep(4000); continue; }
        const uint32_t s = k->seq;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        const uint32_t idx = k->latest;
        if (idx >= k->buffers) continue;
        k->reading = idx;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (k->seq != s || k->writing == idx) {
            k->reading = ENUMA_CAMERA_NONE;
            continue;
        }
        last_seq = s;
        const uint64_t when = k->timestamp;

        CVPixelBufferRef pb = NULL;
        if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, _pool, &pb) != kCVReturnSuccess || !pb) {
            k->reading = ENUMA_CAMERA_NONE;
            continue;
        }
        const uint32_t ow = (uint32_t)CVPixelBufferGetWidth(pb);
        const uint32_t oh = (uint32_t)CVPixelBufferGetHeight(pb);
        CVReturn lcr = CVPixelBufferLockBaseAddress(pb, 0);
        if (lcr != kCVReturnSuccess) {
            CVPixelBufferRelease(pb);
            k->reading = ENUMA_CAMERA_NONE;
            mark_fail(0x45u, lcr);
            continue;
        }
        uint8_t *yp = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
        uint8_t *cp = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
        const uint32_t ys = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
        const uint32_t cs = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
        if (!yp || !cp) {
            CVPixelBufferUnlockBaseAddress(pb, 0);
            CVPixelBufferRelease(pb);
            k->reading = ENUMA_CAMERA_NONE;
            mark_fail(0x46u, -6);
            continue;
        }
        const uint32_t bayer = (k->bayer_order <= ENUMA_CAM_BAYER_BGGR) ? k->bayer_order : gBayerOrder;
        int rc = enuma_cam_raw10_to_nv12(gFrames + k->buffer_offset[idx], stride, sw, sh,
                                         bayer, yp, ys, cp, cs, ow, oh, &tone);
        CVPixelBufferUnlockBaseAddress(pb, 0);
        k->reading = ENUMA_CAMERA_NONE;
        if (rc != 0) {
            CVPixelBufferRelease(pb);
            mark_fail(0x44u, rc);
            continue;
        }
        CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey,
                              kCVImageBufferYCbCrMatrix_ITU_R_601_4,
                              kCVAttachmentMode_ShouldPropagate);
        if (gFramesSent == 0u || (gFramesSent % 64u) == 0u) {
            report_slot(1u, tone.site_means_packed);
        }

        if (!_fd) CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pb, &_fd);
        CMSampleTimingInfo timing = {
            CMTimeMake(1, 30),
            CMClockMakeHostTimeFromSystemUnits(when),
            kCMTimeInvalid
        };
        CMSampleBufferRef sb = NULL;
        OSStatus st = CMSampleBufferCreateForImageBuffer(kCFAllocatorDefault, pb, true, NULL, NULL, _fd, &timing, &sb);
        CVPixelBufferRelease(pb);
        if (st != noErr || !sb) {
            mark_fail(0x80u, st);
            continue;
        }
        const uint64_t ns = (tb.denom ? (when * tb.numer / tb.denom) : when);
        [self.stream sendSampleBuffer:sb discontinuity:CMIOExtensionStreamDiscontinuityFlagNone hostTimeInNanoseconds:ns];
        CFRelease(sb);
        ++gFramesSent;
        if (gFramesSent == 1u) mark_stage(0x80u);
        if (gFramesSent == 1u || (gFramesSent % 32u) == 0u) report_slot(2u, gFramesSent);
    }
    report_slot(2u, gFramesSent);
}

static void *cam_capture_thread(void *arg)
{
    pthread_setname_np("enuma-camerad.capture");
    @autoreleasepool {
        [(__bridge EnumaStreamSource *)arg runCaptureLoop];
    }
    return NULL;
}
@end

@implementation EnumaDeviceSource
- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObjects:CMIOExtensionPropertyDeviceTransportType,
                                 CMIOExtensionPropertyDeviceModel, nil];
}
- (CMIOExtensionDeviceProperties *)devicePropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties error:(NSError **)error {
    CMIOExtensionDeviceProperties *p = [CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyDeviceTransportType]) {
        p.transportType = @(0x75736220); /* 'usb ' */
    }
    if ([properties containsObject:CMIOExtensionPropertyDeviceModel]) {
        p.model = self.modelName ?: @"enuma Camera";
    }
    return p;
}
- (BOOL)setDeviceProperties:(CMIOExtensionDeviceProperties *)p error:(NSError **)error {
    return YES;
}
@end

@implementation EnumaProviderSource
- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObjects:CMIOExtensionPropertyProviderManufacturer, nil];
}
- (CMIOExtensionProviderProperties *)providerPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties error:(NSError **)error {
    CMIOExtensionProviderProperties *p = [CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
    if ([properties containsObject:CMIOExtensionPropertyProviderManufacturer]) {
        p.manufacturer = @"UniXNU";
    }
    return p;
}
- (BOOL)setProviderProperties:(CMIOExtensionProviderProperties *)p error:(NSError **)error {
    return YES;
}
- (BOOL)connectClient:(CMIOExtensionClient *)client error:(NSError **)error {
    fprintf(stderr, "enuma-camerad: client connected pid=%d\n", client.pid);
    fflush(stderr);
    mark_stage(0x10u);
    return YES;
}
- (void)disconnectClient:(CMIOExtensionClient *)client {
    fprintf(stderr, "enuma-camerad: client disconnected pid=%d\n", client.pid);
    fflush(stderr);
    mark_stage(0x200u);
}
@end

static CMIOExtensionStreamFormat *make_format(EnumaOutFmt f)
{
    CMVideoFormatDescriptionRef fd = NULL;
    CMVideoFormatDescriptionCreate(kCFAllocatorDefault, f.pixfmt,
                                   (int32_t)f.width, (int32_t)f.height, NULL, &fd);
    CMIOExtensionStreamFormat *fmt = [[CMIOExtensionStreamFormat alloc] initWithFormatDescription:fd
                                                                                 maxFrameDuration:CMTimeMake(1, 5)
                                                                                 minFrameDuration:CMTimeMake(1, 30)
                                                                              validFrameDurations:nil];
    CFRelease(fd);
    return fmt;
}

static EnumaDeviceSource *make_camera_device(NSString *devUUID,
                                             NSString *strUUID,
                                             NSString *legacyID,
                                             NSString *name,
                                             NSString *streamName,
                                             uint32_t cameraSlot,
                                             NSError **errOut)
{
    NSUUID *devID = [[NSUUID alloc] initWithUUIDString:devUUID];
    EnumaDeviceSource *ds = [[EnumaDeviceSource alloc] init];
    ds.modelName = name;
    CMIOExtensionDevice *device = [[CMIOExtensionDevice alloc] initWithLocalizedName:name
                                                                              deviceID:devID
                                                                        legacyDeviceID:legacyID
                                                                                source:ds];
    ds.device = device;

    NSUUID *strID = [[NSUUID alloc] initWithUUIDString:strUUID];
    EnumaStreamSource *ss = [[EnumaStreamSource alloc] init];
    ss.cameraSlot = cameraSlot;
    ss.formats = @[
        make_format(kOutFmts[0]),
        make_format(kOutFmts[1]),
    ];
    ss.activeFormatIndex = 0u;
    CMIOExtensionStream *stream = [[CMIOExtensionStream alloc] initWithLocalizedName:streamName
                                                                              streamID:strID
                                                                             direction:CMIOExtensionStreamDirectionSource
                                                                             clockType:CMIOExtensionStreamClockTypeHostTime
                                                                                source:ss];
    ss.stream = stream;
    ds.streamSource = ss;

    if (![device addStream:stream error:errOut]) {
        return nil;
    }
    return ds;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        (void)argc; (void)argv;
        mark_stage(0x01u);

        dispatch_queue_t q = dispatch_queue_create("org.unixnu.enuma.camerad", DISPATCH_QUEUE_SERIAL);
        EnumaProviderSource *ps = [[EnumaProviderSource alloc] init];
        CMIOExtensionProvider *provider = [[CMIOExtensionProvider alloc] initWithSource:ps clientQueue:q];
        ps.provider = provider;

        NSError *err = nil;
        EnumaDeviceSource *backDS = make_camera_device(@"E0A10001-5A20-4C45-9D11-0000000050C4",
                                                       @"E0A10002-5A20-4C45-9D11-0000000050C4",
                                                       @"enuma-back-ov50c40",
                                                       @"enuma Back Camera",
                                                       @"enuma Back Video",
                                                       1u, &err);
        if (!backDS) {
            mark_fail(0x04u, (int)(err ? err.code : -1));
            return 1;
        }
        EnumaDeviceSource *frontDS = make_camera_device(@"E0A10001-5A20-4C45-9D11-000000008856",
                                                        @"E0A10002-5A20-4C45-9D11-000000008856",
                                                        @"enuma-front-ov8856",
                                                        @"enuma Front Camera",
                                                        @"enuma Front Video",
                                                        0u, &err);
        if (!frontDS) {
            mark_fail(0x04u, (int)(err ? err.code : -3));
            return 1;
        }
        ps.deviceSources = @[ backDS, frontDS ];

        if (![provider addDevice:backDS.device error:&err]) {
            mark_fail(0x05u, (int)(err ? err.code : -2));
            return 1;
        }
        if (![provider addDevice:frontDS.device error:&err]) {
            mark_fail(0x05u, (int)(err ? err.code : -4));
            return 1;
        }
        mark_stage(0x08u);

        [CMIOExtensionProvider startServiceWithProvider:provider];
        mark_stage(0x04u);

        /* Poll for EnumaCamera IOService in the background so boot ordering never blocks startup */
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            for (int i = 0; i < 60 && !gConn; ++i) {
                if (open_camera_service()) break;
                sleep(2);
            }
        });

        CFRunLoopRun();
    }
    return 0;
}
