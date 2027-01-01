/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Copyright (c) 2026, UniXNU contributors. All rights reserved.
 *
 * Adapted from:
 *   - Denis0x00-UniXNU-j716f/package/sensors/J716fSlpiProbe.cpp @ bb3e147
 *   - shinyquagsire23-UniXNU-pdx203/package/Pdx203Sensors.cpp @ 3983e71
 *
 * SLPI (SSC / DSPS) sensor subsystem bring-up driver for Xiaomi Pad 5 Pro 5G
 * (enuma, SM8250-AC, XNU 10063, pure arm64):
 *   - Read-only BSD VFS firmware loading (zero NativeUfs.cpp changes):
 *       /private/var/ngpu/firmware/slpi/slpi.mbn
 *       /private/var/ngpu/firmware/sensors/sensors.pack (SNSPACK1)
 *   - SLPI PIL boot via AOSS QMP, RPMh ARC rail vote, and TZ PAS 12 SMC64
 *     serialized under AppsSmmuLock, plus TCSR hwlock-guarded SMEM pre-alloc.
 *   - Multi-channel GLINK-SMEM (478/479/480) multiplexing "IPCRTR" (QRTR)
 *     and "fastrpcglink-apps-dsp" (FastRPC reverse listener).
 *   - apps_smmu@15000000 read-only fail-closed verification for SIDs 0x541..0x543
 *     (optional EL1 bypass write gated strictly by enuma-sensors-smmu-write=1),
 *     <4 GiB contiguous DMA buffer, apps_std backed by SNSPACK1 + 12-slot
 *     in-RAM write overlay with tombstones (zero disk writes).
 *   - QRTR/QMI/SEE sensor client: accel + gyro (20 Hz), ambient_light +
 *     device_orient (on-change), EnumaOrientFilter, and HID sensor sinks.
 *
 * Boot-arg: enuma-sensors=1 (default) auto-starts asynchronously after ADSP;
 *           enuma-sensors=0 disables completely for instant rollback.
 */

#include "EnumaSlpiBoard.h"
#include "EnumaFastRpcCore.h"
#include "EnumaQrtrCore.h"
#include "EnumaSensorsPack.h"
#include "J716fExt4Ro.h"
#include "../audio/J716fFat16.h"
#include "../audio/Sm8250LpassAudio.h"
#include "../AppsSmmuLock.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <stdint.h>
#include <string.h>

extern "C" {
extern void native_sensor_set_sink(void (*fn)(void *, int32_t, int32_t, int32_t, uint32_t), void *ctx);
extern void native_gyro_set_sink(void (*fn)(void *, int32_t, int32_t, int32_t), void *ctx);
extern void native_orient_set_sink(void (*fn)(void *, uint32_t), void *ctx);
extern void native_als_set_sink(void (*fn)(void *, int32_t), void *ctx);
extern void native_prox_set_sink(void (*fn)(void *, uint32_t, uint32_t), void *ctx);
extern void native_prox_set_demand(uint32_t enable);
/* [0]near [1]raw_adc [2]demand [3]ev_cnt [4]subscribed */
volatile uint32_t enuma_prox_diag[5] = {0u, 0u, 0u, 0u, 0u};
extern int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first_lba, uint64_t *blocks) __attribute__((weak_import));
extern int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst) __attribute__((weak_import));
extern uint32_t enuma_audio_diag[4] __attribute__((weak_import));
}

namespace {

constexpr const char kSlpiMbnPath[]     = "/private/var/ngpu/firmware/slpi/slpi.mbn";
constexpr const char kSensorsPackPath[] = "/private/var/ngpu/firmware/sensors/sensors.pack";

constexpr size_t kSlpiMbnMinBytes   = 4097u;
constexpr size_t kSlpiMbnMaxBytes   = 24u * 1024u * 1024u;
constexpr size_t kSnsPackMinBytes   = 12u;
constexpr size_t kSnsPackMaxBytes   = 4u * 1024u * 1024u;
constexpr size_t kVfsChunkBytes     = 256u * 1024u;

constexpr uint32_t kFrpcDmaBytes    = 128u * 1024u;
constexpr uint32_t kFrpcInWireCap   = 4096u;
constexpr uint32_t kFrpcOutWireCap  = 16384u;

using SensorHidSinkFn = void (*)(void *, int32_t, int32_t, int32_t, uint32_t);
using GyroHidSinkFn   = void (*)(void *, int32_t, int32_t, int32_t);
using OrientHidSinkFn = void (*)(void *, uint32_t);
using AlsHidSinkFn    = void (*)(void *, int32_t);

IOLock *volatile gSinkLock = nullptr;

SensorHidSinkFn gHidSinkFn    = nullptr;
void           *gHidSinkCtx   = nullptr;
GyroHidSinkFn   gGyroSinkFn   = nullptr;
void           *gGyroSinkCtx  = nullptr;
OrientHidSinkFn gOrientSinkFn = nullptr;
void           *gOrientSinkCtx = nullptr;
AlsHidSinkFn    gAlsSinkFn    = nullptr;
void           *gAlsSinkCtx   = nullptr;
using ProxHidSinkFn = void (*)(void *, uint32_t, uint32_t);
ProxHidSinkFn   gProxSinkFn   = nullptr;
void           *gProxSinkCtx  = nullptr;

volatile uint32_t gHidPendingAccel  = 0u;
volatile uint32_t gHidPendingGyro   = 0u;
volatile uint32_t gHidPendingOrient = 0xFFu;
volatile int32_t gOrientOverride = -1;
extern "C" volatile uint32_t enuma_slpi_audio_orient = ENUMA_ORIENT_PORTRAIT;
static uint32_t gLastCardinalOrient = ENUMA_ORIENT_PORTRAIT;
volatile uint32_t gHidPendingAls    = 0u;
volatile uint32_t gHidPendingProx   = 0u;
volatile uint32_t gProxDemand       = 0u;
volatile uint32_t gProxDemandDirty  = 0u;
uint32_t gHidLastAccelMs = 0u;
uint32_t gHidLastGyroMs  = 0u;
uint32_t gHidLastAlsMs   = 0u;

IOLock *getSinkLock() {
    IOLock *l = __atomic_load_n(&gSinkLock, __ATOMIC_ACQUIRE);
    if (!l) {
        IOLock *fresh = IOLockAlloc();
        if (!fresh) return nullptr;
        IOLock *expected = nullptr;
        if (!__atomic_compare_exchange_n(&gSinkLock, &expected, fresh, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            IOLockFree(fresh);
            l = expected;
        } else {
            l = fresh;
        }
    }
    return l;
}

enum SlpiStage : int32_t {
    kStIdle       = 0,
    kStMapped     = 1,
    kStPackLoaded = 2,
    kStFwLoaded   = 3,
    kStSmp2pReady = 4,
    kStQmpRails   = 5,
    kStPilLoaded  = 6,
    kStPasStarted = 7,
    kStSlpiUp     = 8,
    kStGlinkUp    = 9,
    kStQrtrOpen   = 10,
    kStStreaming  = 11,
};

struct MmWin {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    volatile uint8_t *va = nullptr;
};

bool mapDeviceWindow(MmWin &w, uint64_t phys, uint64_t size, IOOptionBits cache = kIOMapInhibitCache) {
    if (w.va) return true;
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    if (!mem) return false;
    IOMemoryMap *m = mem->map(kIOMapAnywhere | cache);
    if (!m || m->getVirtualAddress() == 0) {
        OSSafeReleaseNULL(m);
        mem->release();
        return false;
    }
    w.desc = mem;
    w.map = m;
    w.va = reinterpret_cast<volatile uint8_t *>(m->getVirtualAddress());
    return true;
}

void unmapWindow(MmWin &w) {
    OSSafeReleaseNULL(w.map);
    OSSafeReleaseNULL(w.desc);
    w.va = nullptr;
}

inline uint32_t winRd32(const MmWin &w, uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(w.va + off);
}

inline void winWr32(const MmWin &w, uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(w.va + off) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

void cleanDcacheRange(const void *addr, size_t len) {
    if (!addr || len == 0u) {
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4u) << ((ctr >> 16) & 15u);
    uintptr_t a = reinterpret_cast<uintptr_t>(addr) & ~(line - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
    for (; a < end; a += line) {
        __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void invDcacheRange(const void *addr, size_t len) {
    if (!addr || len == 0u) {
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4u) << ((ctr >> 16) & 15u);
    uintptr_t a = reinterpret_cast<uintptr_t>(addr) & ~(line - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
    for (; a < end; a += line) {
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t nowMs() {
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return static_cast<uint32_t>(ns / 1000000ULL);
}

void pasDelayUs(void *, uint32_t us) { IODelay(us); }
void qmpDelayUs(void *, unsigned us) { IODelay(us); }

/* ==================== Multi-channel GLINK over SMEM (478/479/480) ==================== */
/* Adapted from Denis0x00-UniXNU-j716f/package/audio/QcomGlink.c @ bb3e147 (BSD-2-Clause-Patent) */

constexpr uint32_t kGlinkMaxChannels      = 6u;
constexpr uint32_t kGlinkMaxRemoteIntents = 48u;
constexpr uint32_t kGlinkMaxLocalIntents  = 24u;
constexpr uint32_t kGlinkNameCap          = 32u;
constexpr uint32_t kGlinkFeatIntentReuse  = 1u;
constexpr uint32_t kGlinkFullReserve      = 8u;
constexpr uint32_t kGlinkBlockedReserve   = 16u;

enum : uint16_t {
    kGlCmdVersion         = 0u,
    kGlCmdVersionAck      = 1u,
    kGlCmdOpen            = 2u,
    kGlCmdClose           = 3u,
    kGlCmdOpenAck         = 4u,
    kGlCmdIntent          = 5u,
    kGlCmdRxDone          = 6u,
    kGlCmdRxIntentReq     = 7u,
    kGlCmdRxIntentReqAck  = 8u,
    kGlCmdTxData          = 9u,
    kGlCmdCloseAck        = 11u,
    kGlCmdTxDataCont      = 12u,
    kGlCmdReadNotif       = 13u,
    kGlCmdRxDoneReuse     = 14u,
    kGlCmdSignals         = 15u,
};

enum : int {
    kGlOk       = 0,
    kGlAgain    = -1,
    kGlNotOpen  = -2,
    kGlTooBig   = -3,
    kGlCorrupt  = -5,
    kGlArg      = -6,
};

struct GlinkFifo {
    volatile uint32_t *head;
    volatile uint32_t *tail;
    volatile uint8_t  *data;
    uint32_t length;
};

struct GlinkMux;
struct GlinkChannel;

struct GlinkClient {
    void (*state)(void *ctx, GlinkChannel *ch, int up);
    void (*receive)(void *ctx, GlinkChannel *ch, const uint8_t *data, uint32_t len);
};

struct GlinkChannel {
    char name[kGlinkNameCap];
    uint16_t lcid;
    uint16_t rcid;
    uint8_t used;
    uint8_t initiator;
    uint8_t openSent;
    uint8_t openAcked;
    uint8_t remoteOpen;
    uint8_t up;
    uint8_t intentAsked;
    GlinkClient client;
    void *ctx;
    uint8_t *storage;
    uint32_t intentSize;
    uint32_t intentCount;
    struct { uint32_t fill; uint8_t advertised; uint8_t busy; } local[kGlinkMaxLocalIntents];
    struct { uint32_t id; uint32_t size; uint8_t valid; uint8_t busy; } remote[kGlinkMaxRemoteIntents];
};

struct GlinkMux {
    GlinkFifo tx;
    GlinkFifo rx;
    void (*kick)(void *ctx);
    void *kickCtx;
    uint32_t features;
    uint8_t versionSent;
    uint8_t versionAgreed;
    uint8_t broken;
    uint8_t kickPending;
    uint8_t notifySent;
    uint16_t nextLcid;
    GlinkChannel ch[kGlinkMaxChannels];
    uint32_t rxMsgs;
    uint32_t txMsgs;
    uint32_t rxData;
    uint32_t unknownOpens;
    uint32_t dropped;
};

inline uint32_t glAlign8(uint32_t v) { return (v + 7u) & ~7u; }

inline uint32_t glLe32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0])
         | (static_cast<uint32_t>(p[1]) << 8)
         | (static_cast<uint32_t>(p[2]) << 16)
         | (static_cast<uint32_t>(p[3]) << 24);
}

inline void glPut32(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline uint32_t glRxAvail(const GlinkFifo *f) {
    if (!f->data || !f->length) return 0u;
    const uint32_t head = *f->head;
    const uint32_t tail = *f->tail;
    if (head >= f->length || tail >= f->length) return 0u;
    return (head >= tail) ? (head - tail) : (f->length - tail + head);
}

inline uint32_t glTxAvail(const GlinkFifo *f) {
    if (!f->data || !f->length) return 0u;
    const uint32_t head = *f->head;
    const uint32_t tail = *f->tail;
    if (head >= f->length || tail >= f->length) return 0u;
    const uint32_t avail = (tail <= head) ? (f->length - head + tail) : (tail - head);
    return (avail < kGlinkFullReserve + kGlinkBlockedReserve)
               ? 0u
               : (avail - kGlinkFullReserve - kGlinkBlockedReserve);
}

void glRxPeek(const GlinkFifo *f, uint32_t offset, uint8_t *to, uint32_t count) {
    uint32_t at = *f->tail + offset;
    if (at >= f->length) at -= f->length;
    for (uint32_t i = 0u; i < count; ++i) {
        to[i] = f->data[at];
        if (++at == f->length) at = 0u;
    }
}

void glRxAdvance(GlinkFifo *f, uint32_t count) {
    uint32_t tail = *f->tail + count;
    if (tail >= f->length) tail -= f->length;
    __asm__ volatile("dmb osh" ::: "memory");
    *f->tail = tail;
}

void glTxWrite(GlinkMux *g, const uint8_t *hdr, uint32_t hdrLen,
               const uint8_t *data, uint32_t dataLen) {
    GlinkFifo *f = &g->tx;
    uint32_t head = *f->head;
    for (uint32_t i = 0u; i < hdrLen; ++i) {
        f->data[head] = hdr[i];
        if (++head == f->length) head = 0u;
    }
    for (uint32_t i = 0u; i < dataLen; ++i) {
        f->data[head] = data[i];
        if (++head == f->length) head = 0u;
    }
    const uint32_t total = hdrLen + dataLen;
    const uint32_t pad = glAlign8(total) - total;
    for (uint32_t i = 0u; i < pad; ++i) {
        f->data[head] = 0u;
        if (++head == f->length) head = 0u;
    }
    __asm__ volatile("dmb osh" ::: "memory");
    *f->head = head;
    ++g->txMsgs;
    g->kickPending = 1u;
}

int glTx(GlinkMux *g, const uint8_t *hdr, uint32_t hdrLen,
         const uint8_t *data, uint32_t dataLen) {
    if (dataLen > g->tx.length || hdrLen > g->tx.length - dataLen) return kGlTooBig;
    const uint32_t frame = glAlign8(hdrLen + dataLen);
    if (frame > glTxAvail(&g->tx)) return kGlAgain;
    glTxWrite(g, hdr, hdrLen, data, dataLen);
    return kGlOk;
}

int glCommand(GlinkMux *g, uint16_t cmd, uint16_t p1, uint32_t p2) {
    uint8_t m[8];
    m[0] = static_cast<uint8_t>(cmd & 0xFFu);
    m[1] = static_cast<uint8_t>(cmd >> 8);
    m[2] = static_cast<uint8_t>(p1 & 0xFFu);
    m[3] = static_cast<uint8_t>(p1 >> 8);
    glPut32(m + 4u, p2);
    return glTx(g, m, 8u, nullptr, 0u);
}

void glInit(GlinkMux *g, GlinkFifo txf, GlinkFifo rxf, void (*kick)(void *), void *kickCtx) {
    memset(g, 0, sizeof(*g));
    g->tx = txf;
    g->rx = rxf;
    g->kick = kick;
    g->kickCtx = kickCtx;
    g->features = kGlinkFeatIntentReuse;
    g->nextLcid = 1u;
    *g->tx.head = 0u;
    *g->rx.tail = 0u;
    __asm__ volatile("dmb osh" ::: "memory");
}

void glSetRx(GlinkMux *g, volatile uint8_t *data, uint32_t len) {
    g->rx.data = data;
    g->rx.length = len;
}

GlinkChannel *glAddChannel(GlinkMux *g, const char *name, uint32_t intentSize,
                           uint32_t intentCount, uint8_t *storage,
                           const GlinkClient *client, void *ctx, int openNow) {
    if (!name || !client || intentCount > kGlinkMaxLocalIntents ||
        (intentCount && (!storage || !intentSize))) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < kGlinkMaxChannels; ++i) {
        GlinkChannel *c = &g->ch[i];
        if (c->used) continue;
        memset(c, 0, sizeof(*c));
        strlcpy(c->name, name, sizeof(c->name));
        c->used = 1u;
        c->lcid = g->nextLcid++;
        c->client = *client;
        c->ctx = ctx;
        c->storage = storage;
        c->intentSize = intentSize;
        c->intentCount = intentCount;
        c->initiator = openNow ? 1u : 0u;
        c->openSent = openNow ? 0u : 2u;
        return c;
    }
    return nullptr;
}

GlinkChannel *glByLcid(GlinkMux *g, uint32_t lcid) {
    for (uint32_t i = 0u; i < kGlinkMaxChannels; ++i) {
        if (g->ch[i].used && g->ch[i].lcid == lcid) return &g->ch[i];
    }
    return nullptr;
}

GlinkChannel *glByRcid(GlinkMux *g, uint32_t rcid) {
    for (uint32_t i = 0u; i < kGlinkMaxChannels; ++i) {
        if (g->ch[i].used && g->ch[i].remoteOpen && g->ch[i].rcid == rcid) return &g->ch[i];
    }
    return nullptr;
}

int glSendOpen(GlinkMux *g, GlinkChannel *c) {
    uint8_t m[8];
    const uint32_t n = static_cast<uint32_t>(strlen(c->name)) + 1u;
    if (n > g->tx.length / 2u) return kGlTooBig;
    const uint32_t frame = glAlign8(8u + n);
    m[0] = static_cast<uint8_t>(kGlCmdOpen);
    m[1] = 0u;
    m[2] = static_cast<uint8_t>(c->lcid & 0xFFu);
    m[3] = static_cast<uint8_t>(c->lcid >> 8);
    glPut32(m + 4u, n);
    if (frame > glTxAvail(&g->tx)) return kGlAgain;
    glTxWrite(g, m, 8u, reinterpret_cast<const uint8_t *>(c->name), n);
    c->openSent = 1u;
    return kGlOk;
}

int glAdvertise(GlinkMux *g, GlinkChannel *c, uint32_t index) {
    uint8_t m[16];
    m[0] = static_cast<uint8_t>(kGlCmdIntent);
    m[1] = 0u;
    m[2] = static_cast<uint8_t>(c->lcid & 0xFFu);
    m[3] = static_cast<uint8_t>(c->lcid >> 8);
    glPut32(m + 4u, 1u);
    glPut32(m + 8u, c->intentSize);
    glPut32(m + 12u, index + 1u);
    const int rc = glTx(g, m, 16u, nullptr, 0u);
    if (rc == kGlOk) {
        c->local[index].advertised = 1u;
        c->local[index].fill = 0u;
    }
    return rc;
}

void glResetChan(GlinkChannel *c) {
    c->openAcked = c->remoteOpen = c->up = c->intentAsked = 0u;
    c->openSent = c->initiator ? 0u : 2u;
    for (uint32_t i = 0u; i < kGlinkMaxLocalIntents; ++i) {
        c->local[i].advertised = 0u;
        c->local[i].busy = 0u;
        c->local[i].fill = 0u;
    }
    for (uint32_t i = 0u; i < kGlinkMaxRemoteIntents; ++i) {
        c->remote[i].valid = 0u;
    }
}

void glProgress(GlinkMux *g) {
    if (!g->versionSent) {
        if (glCommand(g, kGlCmdVersion, 1u, g->features) != kGlOk) return;
        g->versionSent = 1u;
    }
    if (!g->versionAgreed) return;
    for (uint32_t i = 0u; i < kGlinkMaxChannels; ++i) {
        GlinkChannel *c = &g->ch[i];
        if (!c->used) continue;
        if (c->openSent == 0u || (c->openSent == 2u && c->remoteOpen)) {
            if (glSendOpen(g, c) != kGlOk) return;
        }
        if (c->openSent == 1u && c->openAcked && c->remoteOpen && !c->up) {
            for (uint32_t k = 0u; k < c->intentCount; ++k) {
                if (!c->local[k].advertised && glAdvertise(g, c, k) != kGlOk) return;
            }
            c->up = 1u;
            if (c->client.state) c->client.state(c->ctx, c, 1);
        }
        if (c->up) {
            for (uint32_t k = 0u; k < c->intentCount; ++k) {
                if (!c->local[k].advertised && !c->local[k].busy && glAdvertise(g, c, k) != kGlOk) return;
            }
        }
    }
}

int glHandleData(GlinkMux *g, uint16_t cmd, uint32_t rcid, uint32_t liid, uint32_t avail) {
    uint8_t h[16];
    if (avail < 16u) return 0;
    glRxPeek(&g->rx, 0u, h, 16u);
    const uint32_t chunk = glLe32(h + 8u);
    const uint32_t left  = glLe32(h + 12u);
    if (chunk > g->rx.length / 2u || left > g->rx.length) return kGlCorrupt;
    const uint32_t frame = glAlign8(16u + chunk);
    if (frame > g->rx.length) return kGlCorrupt;
    if (avail < frame) return 0;

    GlinkChannel *c = glByRcid(g, rcid);
    const uint32_t idx = liid - 1u;
    if (!c || !liid || idx >= c->intentCount || !c->local[idx].advertised) {
        ++g->dropped;
    } else {
        uint32_t fill = (cmd == kGlCmdTxData) ? 0u : c->local[idx].fill;
        if (static_cast<uint64_t>(fill) + chunk + left > c->intentSize) {
            ++g->dropped;
            fill = 0u;
        } else {
            glRxPeek(&g->rx, 16u, c->storage + static_cast<size_t>(idx) * c->intentSize + fill, chunk);
            fill += chunk;
            if (left == 0u) {
                c->local[idx].busy = 1u;
                ++g->rxData;
                if (c->client.receive) {
                    c->client.receive(c->ctx, c,
                                      c->storage + static_cast<size_t>(idx) * c->intentSize, fill);
                }
                c->local[idx].busy = 0u;
                fill = 0u;
                const bool reuse = (g->features & kGlinkFeatIntentReuse) != 0u;
                if (glCommand(g, reuse ? kGlCmdRxDoneReuse : kGlCmdRxDone, c->lcid, liid) == kGlOk && !reuse) {
                    c->local[idx].advertised = 0u;
                }
            }
        }
        c->local[idx].fill = fill;
    }
    glRxAdvance(&g->rx, frame);
    return 1;
}

int glReceiveOne(GlinkMux *g) {
    const uint32_t avail = glRxAvail(&g->rx);
    uint8_t m[8];
    if (avail < 8u) return 0;
    glRxPeek(&g->rx, 0u, m, 8u);
    const uint16_t cmd    = static_cast<uint16_t>(m[0] | (m[1] << 8));
    const uint16_t param1 = static_cast<uint16_t>(m[2] | (m[3] << 8));
    const uint32_t param2 = glLe32(m + 4u);
    GlinkChannel *c = nullptr;

    switch (cmd) {
    case kGlCmdVersion:
        if (param1 == 1u) g->features &= param2;
        if (param1 && glCommand(g, kGlCmdVersionAck, 1u, g->features) != kGlOk) return 0;
        g->versionAgreed = (param1 != 0u) ? 1u : 0u;
        break;
    case kGlCmdVersionAck:
        if (param1 == 1u && param2 != g->features) {
            g->features &= param2;
            if (glCommand(g, kGlCmdVersion, 1u, g->features) != kGlOk) return 0;
        }
        g->versionAgreed = (param1 != 0u) ? 1u : 0u;
        break;
    case kGlCmdOpen: {
        const uint32_t n = param2 & 0xFFFFu;
        if (n == 0u || n > g->rx.length / 2u) return kGlCorrupt;
        const uint32_t frame = glAlign8(8u + n);
        if (frame > g->rx.length) return kGlCorrupt;
        if (avail < frame) return 0;
        char name[kGlinkNameCap] = {};
        const uint32_t copy = (n < kGlinkNameCap - 1u) ? n : (kGlinkNameCap - 1u);
        glRxPeek(&g->rx, 8u, reinterpret_cast<uint8_t *>(name), copy);
        name[copy] = '\0';
        for (uint32_t i = 0u; i < kGlinkMaxChannels; ++i) {
            if (g->ch[i].used && strcmp(g->ch[i].name, name) == 0) {
                c = &g->ch[i];
                break;
            }
        }
        if (!c) {
            ++g->unknownOpens;
        } else {
            if (c->remoteOpen && c->up && c->client.state) c->client.state(c->ctx, c, 0);
            if (c->remoteOpen) glResetChan(c);
            if (glCommand(g, kGlCmdOpenAck, param1, 0u) != kGlOk) return 0;
            c->rcid = param1;
            c->remoteOpen = 1u;
        }
        glRxAdvance(&g->rx, frame);
        ++g->rxMsgs;
        return 1;
    }
    case kGlCmdOpenAck:
        if ((c = glByLcid(g, param1)) && c->openSent == 1u) c->openAcked = 1u;
        break;
    case kGlCmdClose:
        if (glCommand(g, kGlCmdCloseAck, param1, 0u) != kGlOk) return 0;
        if ((c = glByRcid(g, param1))) {
            const int was = c->up;
            if (c->openSent == 1u && glCommand(g, kGlCmdClose, c->lcid, 0u) != kGlOk) return 0;
            glResetChan(c);
            if (was && c->client.state) c->client.state(c->ctx, c, 0);
        }
        break;
    case kGlCmdCloseAck:
        break;
    case kGlCmdIntent: {
        if (g->rx.length < 8u || param2 > (g->rx.length - 8u) / 8u) return kGlCorrupt;
        const uint32_t bytes = 8u + 8u * param2;
        const uint32_t frame = glAlign8(bytes);
        if (frame > g->rx.length) return kGlCorrupt;
        if (avail < frame) return 0;
        c = glByRcid(g, param1);
        for (uint32_t i = 0u; i < param2; ++i) {
            uint8_t pair[8];
            glRxPeek(&g->rx, 8u + 8u * i, pair, 8u);
            if (!c) continue;
            uint32_t slot = kGlinkMaxRemoteIntents;
            for (uint32_t k = 0u; k < kGlinkMaxRemoteIntents; ++k) {
                if (!c->remote[k].valid) { slot = k; break; }
            }
            if (slot == kGlinkMaxRemoteIntents) {
                for (uint32_t k = 0u; k < kGlinkMaxRemoteIntents; ++k) {
                    if (!c->remote[k].busy && c->remote[k].size < glLe32(pair) &&
                        (slot == kGlinkMaxRemoteIntents || c->remote[k].size < c->remote[slot].size)) {
                        slot = k;
                    }
                }
            }
            if (slot == kGlinkMaxRemoteIntents) { ++g->dropped; continue; }
            c->remote[slot].size = glLe32(pair);
            c->remote[slot].id   = glLe32(pair + 4u);
            c->remote[slot].valid = 1u;
            c->remote[slot].busy  = 0u;
        }
        if (c) c->intentAsked = 0u;
        glRxAdvance(&g->rx, frame);
        ++g->rxMsgs;
        return 1;
    }
    case kGlCmdRxDone:
    case kGlCmdRxDoneReuse:
        if ((c = glByRcid(g, param1))) {
            for (uint32_t k = 0u; k < kGlinkMaxRemoteIntents; ++k) {
                if (c->remote[k].valid && c->remote[k].id == param2) {
                    c->remote[k].busy = 0u;
                    if (cmd == kGlCmdRxDone) c->remote[k].valid = 0u;
                    break;
                }
            }
        }
        break;
    case kGlCmdRxIntentReq: {
        uint32_t granted = 0u;
        if ((c = glByRcid(g, param1)) && c->up && param2 <= c->intentSize) {
            for (uint32_t k = 0u; k < c->intentCount; ++k) {
                if (!c->local[k].advertised && !c->local[k].busy) {
                    if (glAdvertise(g, c, k) != kGlOk) return 0;
                    granted = 1u;
                    break;
                }
            }
        }
        if (glCommand(g, kGlCmdRxIntentReqAck, c ? c->lcid : param1, granted) != kGlOk) return 0;
        break;
    }
    case kGlCmdRxIntentReqAck:
        if ((c = glByRcid(g, param1)) && !param2) c->intentAsked = 0u;
        break;
    case kGlCmdTxData:
    case kGlCmdTxDataCont: {
        const int rc = glHandleData(g, cmd, param1, param2, avail);
        if (rc == 1) ++g->rxMsgs;
        return rc;
    }
    case kGlCmdReadNotif:
        g->kickPending = 1u;
        break;
    case kGlCmdSignals:
        break;
    default:
        return kGlCorrupt;
    }
    glRxAdvance(&g->rx, 8u);
    ++g->rxMsgs;
    return 1;
}

int glPoll(GlinkMux *g) {
    if (g->broken) return kGlCorrupt;
    int handled = 0;
    g->notifySent = 0u;
    glProgress(g);
    for (uint32_t budget = g->rx.length / 8u + 1u; g->rx.data && budget; --budget) {
        const int rc = glReceiveOne(g);
        if (rc < 0) { g->broken = 1u; handled = rc; break; }
        if (rc == 0) break;
        ++handled;
    }
    if (!g->broken) glProgress(g);
    if (g->kickPending && g->kick) {
        g->kickPending = 0u;
        g->kick(g->kickCtx);
    }
    return handled;
}

int glSend(GlinkMux *g, GlinkChannel *c, const void *data, uint32_t len) {
    if (!g || !c || (!data && len)) return kGlArg;
    if (g->broken || !c->up) return kGlNotOpen;
    if (len > g->tx.length / 2u || glAlign8(16u + len) > g->tx.length / 2u) return kGlTooBig;

    uint32_t best = kGlinkMaxRemoteIntents;
    for (uint32_t k = 0u; k < kGlinkMaxRemoteIntents; ++k) {
        if (c->remote[k].valid && !c->remote[k].busy && c->remote[k].size >= len &&
            (best == kGlinkMaxRemoteIntents || c->remote[k].size < c->remote[best].size)) {
            best = k;
        }
    }
    if (best == kGlinkMaxRemoteIntents) {
        if (!c->intentAsked && glCommand(g, kGlCmdRxIntentReq, c->lcid, len) == kGlOk) {
            c->intentAsked = 1u;
        }
        if (g->kickPending && g->kick) {
            g->kickPending = 0u;
            g->kick(g->kickCtx);
        }
        return kGlAgain;
    }

    uint8_t h[16];
    h[0] = static_cast<uint8_t>(kGlCmdTxData);
    h[1] = 0u;
    h[2] = static_cast<uint8_t>(c->lcid & 0xFFu);
    h[3] = static_cast<uint8_t>(c->lcid >> 8);
    glPut32(h + 4u, c->remote[best].id);
    glPut32(h + 8u, len);
    glPut32(h + 12u, 0u);
    if (glTx(g, h, 16u, static_cast<const uint8_t *>(data), len) != kGlOk) {
        const uint32_t head = *g->tx.head;
        const uint32_t tail = *g->tx.tail;
        if (!g->notifySent && head < g->tx.length && tail < g->tx.length) {
            const uint32_t raw = (tail <= head) ? (g->tx.length - head + tail) : (tail - head);
            if (raw >= kGlinkFullReserve + 8u) {
                uint8_t rn[8] = {static_cast<uint8_t>(kGlCmdReadNotif), 0u, 0u, 0u, 0u, 0u, 0u, 0u};
                glTxWrite(g, rn, 8u, nullptr, 0u);
                g->notifySent = 1u;
            }
        }
        if (g->kickPending && g->kick) {
            g->kickPending = 0u;
            g->kick(g->kickCtx);
        }
        return kGlAgain;
    }
    c->remote[best].busy = 1u;
    if (g->kick) {
        g->kickPending = 0u;
        g->kick(g->kickCtx);
    }
    return kGlOk;
}

/* ==================== Driver State & BSS Buffers ==================== */

struct KnownSensor {
    const char *name;
    bool found;
    EnumaSnsSuid suid;
    uint32_t count;
    volatile bool streaming;
};

struct PendingResume {
    uint32_t dstNode;
    uint32_t dstPort;
    uint32_t clientNode;
    uint32_t clientPort;
};

struct PendingReply {
    bool sendHello;
    PendingResume resumes[8];
    uint32_t resumeHead;
    uint32_t resumeTail;
};

struct SlpiState {
    IOLock *opLock = nullptr;
    IOLock *glinkLock = nullptr;
    IOLock *telemLock = nullptr;

    int32_t stage = kStIdle;
    int32_t lastErr = 0;
    char crashText[80] = {};

    MmWin smemW;
    MmWin ipccW;
    MmWin hwlockW;
    MmWin qmpW;
    MmWin cmdDbW;
    MmWin rscW;
    MmWin smmuW;

    uint32_t smemPartOff = 0u;
    uint32_t smemPartSize = 0u;
    bool smemPartValid = false;

    volatile uint32_t *smp2pOut = nullptr;
    volatile uint32_t *smp2pIn  = nullptr;
    int sleepEntryIdx = -1;
    bool smp2pNegotiated = false;
    bool smp2pSsrAckEnabled = false;
    bool smp2pSsrAcked = false;
    bool slpiReady = false;
    uint32_t smp2pLastBits = 0u;

    uint8_t *packBuf = nullptr;
    size_t packLen = 0u;
    EnumaSnsPack pack = {};
    bool packLoaded = false;

    GlinkMux glink = {};
    GlinkChannel *ipcrtrCh = nullptr;
    GlinkChannel *frpcCh = nullptr;
    bool ipcrtrOpen = false;
    bool frpcOpen = false;
    bool glinkRunning = false;
    bool pollThreadStarted = false;
    bool frpcThreadStarted = false;
    uint32_t glinkRx = 0u;
    uint32_t glinkTx = 0u;

    bool smmuReady = false;
    IOBufferMemoryDescriptor *frpcDmaMem = nullptr;
    bool frpcDmaPrepared = false;
    uint8_t *frpcDmaVa = nullptr;
    uint64_t frpcDmaPa = 0ULL;
    uint64_t frpcDmaIova = 0ULL;
    uint32_t frpcSeq = 1u;
    uint32_t frpcPd = ENUMA_FRPC_PD_SENSORS;
    uint32_t frpcReqs = 0u;
    int32_t frpcLastErr = 0;
    int32_t attachRc = 0;
    int32_t attachDspRet = 0;
    uint32_t smmuGfsr = 0;
    uint32_t smmuGfsynr0 = 0;
    uint32_t smmuGfsynr1 = 0;

    EnumaQrtrState qrtr = {};
    uint16_t qmiTxnSeq = 1u;
    uint32_t qmiRespRx = 0u;
    uint32_t qmiIndRx = 0u;

    KnownSensor sensors[5] = {
        {ENUMA_SNS_DATA_TYPE_ACCEL,  false, {0u, 0u}, 0u, false},
        {ENUMA_SNS_DATA_TYPE_GYRO,   false, {0u, 0u}, 0u, false},
        {ENUMA_SNS_DATA_TYPE_ALS,    false, {0u, 0u}, 0u, false},
        {ENUMA_SNS_DATA_TYPE_ORIENT, false, {0u, 0u}, 0u, false},
        {ENUMA_SNS_DATA_TYPE_PROX,   false, {0u, 0u}, 0u, false},
    };

    EnumaOrientFilter orientFilter = {};
    bool orientFilterInited = false;

    int32_t accelMilli[3] = {0, 0, 0}; /* SLPI milli-m/s^2 */
    int32_t accelMg[3]    = {0, 0, 0}; /* Apple milli-g */
    int32_t gyroMilli[3]  = {0, 0, 0}; /* SLPI milli-rad/s */
    int32_t gyroMdps[3]   = {0, 0, 0}; /* Apple milli-deg/s */
    int32_t alsMlux       = 0;
    uint32_t proxNear     = 0u;
    uint32_t proxRawAdc   = 0u;
    uint32_t orient       = 0u;
    uint32_t seeOrient    = 0u;
    uint32_t hidAccelCnt  = 0u;
    uint32_t hidOrientCnt = 0u;
    uint32_t hidAlsCnt    = 0u;
};

SlpiState g;
PendingReply gPendingReply = {};

uint8_t gIpcrtrStorage[4096u * 8u];
uint8_t gFrpcStorage[256u * 8u];
uint8_t gFrpcInWire[kFrpcInWireCap];
uint8_t gFrpcOutWire[kFrpcOutWireCap];

volatile uint32_t gFrpcRspFlag = 0u;
EnumaFrpcRsp gFrpcRsp = {};

/* ==================== BSD VFS Firmware / Pack Loader ==================== */

int vfsLoadFile(const char *path, size_t minBytes, size_t maxBytes,
                uint8_t **outBuf, size_t *outLen) {
    if (!path || !outBuf || !outLen || minBytes == 0u || maxBytes < minBytes) return -22;
    *outBuf = nullptr;
    *outLen = 0u;

    vfs_context_t ctx = vfs_context_current();
    if (!ctx) return -16;

    vnode_t vp = NULLVP;
    errno_t err = vnode_lookup(path, 0, &vp, ctx);
    if (err != 0 || vp == NULLVP) {
        return -2;
    }
    if (vnode_vtype(vp) != VREG) {
        (void)vnode_put(vp);
        return -5;
    }

    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    err = vnode_getattr(vp, &va, ctx);
    if (err != 0 || !VATTR_IS_SUPPORTED(&va, va_data_size) ||
        va.va_data_size < minBytes || va.va_data_size > maxBytes) {
        (void)vnode_put(vp);
        return -71;
    }

    const size_t fileSize = static_cast<size_t>(va.va_data_size);
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(fileSize));
    if (!buf) {
        (void)vnode_put(vp);
        return -12;
    }

    size_t offset = 0u;
    bool readOk = true;
    kauth_cred_t cred = vfs_context_ucred(ctx);
    proc_t proc = vfs_context_proc(ctx);
    while (offset < fileSize) {
        const size_t rem = fileSize - offset;
        const int chunk = static_cast<int>(rem > kVfsChunkBytes ? kVfsChunkBytes : rem);
        int resid = 0;
        const int rerr = vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(buf + offset),
                                 chunk, static_cast<off_t>(offset), UIO_SYSSPACE,
                                 IO_NOAUTH, cred, &resid, proc);
        if (rerr != 0 || resid < 0 || resid >= chunk) {
            readOk = false;
            break;
        }
        offset += static_cast<size_t>(chunk - resid);
    }
    (void)vnode_put(vp);

    if (!readOk || offset != fileSize) {
        IOFreeData(buf, fileSize);
        return -5;
    }
    *outBuf = buf;
    *outLen = fileSize;
    return 0;
}

int loadSensorsPackFromVfs() {
    if (g.packLoaded) return 0;
    uint8_t *buf = nullptr;
    size_t len = 0u;
    int rc = vfsLoadFile(kSensorsPackPath, kSnsPackMinBytes, kSnsPackMaxBytes, &buf, &len);
    if (rc != 0) return rc;

    if (enuma_snspack_init(&g.pack, buf, len) != 0) {
        IOFreeData(buf, len);
        return -71;
    }
    g.packBuf = buf;
    g.packLen = len;
    g.packLoaded = true;
    if (g.stage < kStPackLoaded) g.stage = kStPackLoaded;
    IOLog("[enuma slpi] loaded sensors.pack (%u entries, %zu bytes)\n", g.pack.count, len);
    return 0;
}

/* ==================== apps_std VFS (SNSPACK1 + 12-slot RAM Overlay + Tombstones) ==================== */

struct VirtFile {
    const char *path;
    const char *data;
};

constexpr VirtFile kSysSocFiles[] = {
    {"/sys/devices/soc0/hw_platform",         "MTP\n"},
    {"/sys/devices/soc0/platform_subtype",    "0\n"},
    {"/sys/devices/soc0/platform_subtype_id", "0\n"},
    {"/sys/devices/soc0/platform_version",    "65536\n"},
    {"/sys/devices/soc0/soc_id",              "356\n"},
    {"/sys/devices/soc0/revision",            "2.1\n"},
};

constexpr uint32_t kRamFilesMax   = 64u;
constexpr uint32_t kRamFileCap    = 4096u;
constexpr uint32_t kTombstonesMax = 64u;

struct RamFile {
    bool used;
    char path[256];
    uint32_t size;
    uint8_t data[kRamFileCap];
};
RamFile gRamFiles[kRamFilesMax];
char gTombstones[kTombstonesMax][256];

enum OpenKind : uint8_t {
    kOpenNone = 0,
    kOpenRam  = 1,
    kOpenPack = 2,
    kOpenVirt = 3,
    kOpenExt4 = 4,
};

struct OpenFile {
    OpenKind kind;
    uint32_t ramIdx;
    const uint8_t *roPtr;
    uint32_t size;
    uint32_t pos;
    J716fExt4Node ext4Node;
};

struct OpenDir {
    bool used;
    char path[256];
    uint32_t packIdx;
    uint32_t ramIdx;
    uint8_t dots;
    bool ext4DirActive;
    uint64_t ext4Cursor;
    J716fExt4Node ext4Dir;
};

/* Read-only UFS LUN 0 persist ext4 volume (strictly zero physical writes). */
J716fExt4Vol gPersistVol;
uint32_t     gPersistLun     = 0u;
int8_t       gPersistMounted = 0; /* 0=uninitialized, 1=mounted, -1=unavailable */

int slpiUfsReadCb(void *ctx, uint64_t lba4k, uint32_t count4k, uint8_t *dst) {
    const uint32_t lun = *static_cast<const uint32_t *>(ctx);
    if (!&native_ufs_part_read) return -5;
    return native_ufs_part_read(lun, lba4k, count4k, dst) ? 0 : -5;
}

bool ensurePersistMounted() {
    if (gPersistMounted != 0) return (gPersistMounted > 0);
    if (!&native_ufs_part_find || !&native_ufs_part_read) {
        gPersistMounted = -1;
        return false;
    }
    uint32_t lun = 0u;
    uint64_t first = 0ULL, blocks = 0ULL;
    if (!native_ufs_part_find("persist", &lun, &first, &blocks)) {
        IOLog("[enuma slpi] persist GPT partition not found\n");
        gPersistMounted = -1;
        return false;
    }
    gPersistLun = lun;
    const int rc = j716f_ext4_mount(&gPersistVol, slpiUfsReadCb, &gPersistLun, first, blocks);
    if (rc != 0) {
        IOLog("[enuma slpi] persist ext4 RO mount failed rc=%d lun=%u lba=%llu\n",
              rc, lun, static_cast<unsigned long long>(first));
        gPersistMounted = -1;
        return false;
    }
    gPersistMounted = 1;
    IOLog("[enuma slpi] persist ext4 RO mounted lun=%u lba=%llu blks=%llu\n",
          lun, static_cast<unsigned long long>(first), static_cast<unsigned long long>(blocks));
    return true;
}

/* Strip leading "/persist" prefix for lookup inside the RO persist ext4 volume. */
bool ext4PersistSubpath(const char *canon, const char **outSub) {
    if (!canon || !outSub) return false;
    if (strcmp(canon, "/persist") == 0) {
        *outSub = "/";
        return true;
    }
    if (strncmp(canon, "/persist/", 9) == 0) {
        *outSub = canon + 8; /* keeps leading '/' */
        return true;
    }
    return false;
}

bool isTombstoned(const char *canon);

bool ext4FindPersist(const char *canon, J716fExt4Node *outNode) {
    if (!canon || !outNode || isTombstoned(canon)) return false;
    const char *sub = nullptr;
    if (!ext4PersistSubpath(canon, &sub)) return false;
    if (!ensurePersistMounted()) return false;
    return (j716f_ext4_lookup(&gPersistVol, sub, outNode) == 0);
}

constexpr uint32_t kFirstFd = 3u;  /* Hexagon libc sys_close drops fd <= 2 */
constexpr uint32_t kMaxFds  = 64u;
constexpr uint32_t kMaxDirs = 16u;
OpenFile gFds[kMaxFds];
OpenDir  gDirs[kMaxDirs];

bool isTombstoned(const char *canon) {
    for (uint32_t i = 0u; i < kTombstonesMax; ++i) {
        if (gTombstones[i][0] != '\0' && strcmp(gTombstones[i], canon) == 0) return true;
    }
    return false;
}

void addTombstone(const char *canon) {
    if (!canon || !canon[0] || isTombstoned(canon)) return;
    for (uint32_t i = 0u; i < kTombstonesMax; ++i) {
        if (gTombstones[i][0] == '\0') {
            strlcpy(gTombstones[i], canon, sizeof(gTombstones[i]));
            return;
        }
    }
}

void clearTombstone(const char *canon) {
    for (uint32_t i = 0u; i < kTombstonesMax; ++i) {
        if (gTombstones[i][0] != '\0' && strcmp(gTombstones[i], canon) == 0) {
            gTombstones[i][0] = '\0';
        }
    }
}

bool isRamSlotOpen(uint32_t idx) {
    for (uint32_t fd = kFirstFd; fd < kMaxFds; ++fd) {
        if (gFds[fd].kind == kOpenRam && gFds[fd].ramIdx == idx) return true;
    }
    return false;
}

int findRamFile(const char *canon) {
    for (uint32_t i = 0u; i < kRamFilesMax; ++i) {
        if (gRamFiles[i].used && strcmp(gRamFiles[i].path, canon) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int allocRamSlot(const char *canon) {
    const int existing = findRamFile(canon);
    if (existing >= 0) return existing;
    for (uint32_t i = 0u; i < kRamFilesMax; ++i) {
        if (!gRamFiles[i].used) return static_cast<int>(i);
    }
    return -28; /* Do not evict existing RAM registry files */
}

bool canonicalizeSensorPath(const char *raw, char *out, size_t cap) {
    if (!raw || !raw[0]) return false;
    return enuma_snspack_canonicalize("/vendor/etc/sensors", raw, out, cap) > 0u;
}

bool findPackOrFallback(const char *rawPath, char *canonOut, size_t canonCap,
                        const uint8_t **outData, uint32_t *outSize) {
    if (!canonicalizeSensorPath(rawPath, canonOut, canonCap)) return false;
    if (!isTombstoned(canonOut) && g.packLoaded &&
        enuma_snspack_find(&g.pack, canonOut, outData, outSize) == 0) {
        return true;
    }
    if (rawPath[0] != '/') {
        char alt[256];
        if (enuma_snspack_canonicalize("/vendor/etc/sensors/config", rawPath, alt, sizeof(alt)) > 0u &&
            !isTombstoned(alt) && g.packLoaded &&
            enuma_snspack_find(&g.pack, alt, outData, outSize) == 0) {
            strlcpy(canonOut, alt, canonCap);
            return true;
        }
    }
    return false;
}

bool isRamDir(const char *dir) {
    const size_t dlen = strlen(dir);
    for (uint32_t i = 0u; i < kRamFilesMax; ++i) {
        if (!gRamFiles[i].used) continue;
        if (dlen == 1u && dir[0] == '/') return true;
        if (strlen(gRamFiles[i].path) > dlen &&
            memcmp(gRamFiles[i].path, dir, dlen) == 0 &&
            gRamFiles[i].path[dlen] == '/') {
            return true;
        }
    }
    return false;
}

int vfsOpenFile(void *, const char *path, const char *mode) {
    if (!path || !mode) return -22;

    int slot = -1;
    for (uint32_t i = kFirstFd; i < kMaxFds; ++i) {
        if (gFds[i].kind == kOpenNone) { slot = static_cast<int>(i); break; }
    }
    if (slot < 0) return -24;

    char canon[256];
    if (!canonicalizeSensorPath(path, canon, sizeof(canon))) return -22;

    const bool isWrite = (mode[0] == 'w' || mode[0] == 'a' || strchr(mode, '+') != nullptr);
    if (isWrite) {
        int ri = findRamFile(canon);
        if (ri < 0 && mode[0] == 'r') {
            const uint8_t *pdata = nullptr;
            uint32_t psz = 0u;
            J716fExt4Node enode = {};
            if (ext4FindPersist(canon, &enode) && !enode.is_dir) {
                ri = allocRamSlot(canon);
                if (ri < 0) return ri;
                gRamFiles[ri].used = true;
                strlcpy(gRamFiles[ri].path, canon, sizeof(gRamFiles[ri].path));
                const uint32_t copy = (enode.size <= kRamFileCap) ? static_cast<uint32_t>(enode.size) : kRamFileCap;
                size_t nrd = 0u;
                if (copy > 0u) (void)j716f_ext4_read(&gPersistVol, &enode, 0ULL, gRamFiles[ri].data, copy, &nrd);
                gRamFiles[ri].size = static_cast<uint32_t>(nrd);
            } else if (findPackOrFallback(path, canon, sizeof(canon), &pdata, &psz)) {
                ri = allocRamSlot(canon);
                if (ri < 0) return ri;
                gRamFiles[ri].used = true;
                strlcpy(gRamFiles[ri].path, canon, sizeof(gRamFiles[ri].path));
                const uint32_t copy = (psz <= kRamFileCap) ? psz : kRamFileCap;
                if (copy > 0u) memcpy(gRamFiles[ri].data, pdata, copy);
                gRamFiles[ri].size = copy;
            } else {
                return -2;
            }
        } else if (ri < 0) {
            ri = allocRamSlot(canon);
            if (ri < 0) return ri;
            gRamFiles[ri].used = true;
            strlcpy(gRamFiles[ri].path, canon, sizeof(gRamFiles[ri].path));
            gRamFiles[ri].size = 0u;
        } else if (mode[0] == 'w') {
            gRamFiles[ri].size = 0u;
        }
        clearTombstone(canon);
        gFds[slot].kind = kOpenRam;
        gFds[slot].ramIdx = static_cast<uint32_t>(ri);
        gFds[slot].roPtr = nullptr;
        gFds[slot].size = gRamFiles[ri].size;
        gFds[slot].pos = (mode[0] == 'a') ? gRamFiles[ri].size : 0u;
        return slot;
    }

    const int ri = findRamFile(canon);
    if (ri >= 0) {
        gFds[slot].kind = kOpenRam;
        gFds[slot].ramIdx = static_cast<uint32_t>(ri);
        gFds[slot].roPtr = nullptr;
        gFds[slot].size = gRamFiles[ri].size;
        gFds[slot].pos = 0u;
        return slot;
    }

    J716fExt4Node enode = {};
    if (ext4FindPersist(canon, &enode) && !enode.is_dir) {
        gFds[slot].kind = kOpenExt4;
        gFds[slot].ramIdx = 0u;
        gFds[slot].roPtr = nullptr;
        gFds[slot].size = static_cast<uint32_t>(enode.size <= UINT32_MAX ? enode.size : UINT32_MAX);
        gFds[slot].pos = 0u;
        gFds[slot].ext4Node = enode;
        return slot;
    }

    const uint8_t *pdata = nullptr;
    uint32_t psz = 0u;
    if (findPackOrFallback(path, canon, sizeof(canon), &pdata, &psz)) {
        gFds[slot].kind = kOpenPack;
        gFds[slot].ramIdx = 0u;
        gFds[slot].roPtr = pdata;
        gFds[slot].size = psz;
        gFds[slot].pos = 0u;
        return slot;
    }

    if (!isTombstoned(canon)) {
        for (uint32_t i = 0u; i < sizeof(kSysSocFiles) / sizeof(kSysSocFiles[0]); ++i) {
            if (strcmp(canon, kSysSocFiles[i].path) == 0) {
                gFds[slot].kind = kOpenVirt;
                gFds[slot].ramIdx = 0u;
                gFds[slot].roPtr = reinterpret_cast<const uint8_t *>(kSysSocFiles[i].data);
                gFds[slot].size = static_cast<uint32_t>(strlen(kSysSocFiles[i].data));
                gFds[slot].pos = 0u;
                return slot;
            }
        }
    }

    return -2;
}

int vfsCloseFile(void *, int fd) {
    if (fd < static_cast<int>(kFirstFd) || fd >= static_cast<int>(kMaxFds) || gFds[fd].kind == kOpenNone) return -9;
    gFds[fd].kind = kOpenNone;
    return 0;
}

int vfsReadFile(void *, int fd, uint8_t *dst, uint32_t cap, uint32_t *outRead, int *outEof) {
    if (fd < static_cast<int>(kFirstFd) || fd >= static_cast<int>(kMaxFds) || gFds[fd].kind == kOpenNone) return -9;
    OpenFile &f = gFds[fd];
    if (f.kind == kOpenExt4) {
        size_t nrd = 0u;
        const int rc = j716f_ext4_read(&gPersistVol, &f.ext4Node, f.pos, dst, cap, &nrd);
        if (rc != 0) { *outRead = 0u; *outEof = 1; return rc; }
        f.pos += static_cast<uint32_t>(nrd);
        *outRead = static_cast<uint32_t>(nrd);
        *outEof = (nrd < cap) ? 1 : 0;
        return 0;
    }
    const uint8_t *src = (f.kind == kOpenRam) ? gRamFiles[f.ramIdx].data : f.roPtr;
    const uint32_t len = (f.kind == kOpenRam) ? gRamFiles[f.ramIdx].size : f.size;
    const uint32_t rem = (f.pos < len) ? (len - f.pos) : 0u;
    const uint32_t got = (rem < cap) ? rem : cap;
    if (got > 0u && src && dst) memcpy(dst, src + f.pos, got);
    f.pos += got;
    *outRead = got;
    *outEof = (got < cap) ? 1 : 0;
    return 0;
}

int vfsWriteFile(void *, int fd, const uint8_t *src, uint32_t len, uint32_t *outWr) {
    if (fd < static_cast<int>(kFirstFd) || fd >= static_cast<int>(kMaxFds) || gFds[fd].kind != kOpenRam) return -9;
    OpenFile &f = gFds[fd];
    RamFile &rf = gRamFiles[f.ramIdx];
    if (f.pos >= kRamFileCap) {
        *outWr = 0u;
        return (len == 0u) ? 0 : -28;
    }
    if (f.pos > rf.size) {
        memset(rf.data + rf.size, 0, f.pos - rf.size);
    }
    const uint32_t avail = kRamFileCap - f.pos;
    const uint32_t take = (len < avail) ? len : avail;
    if (take > 0u && src) memcpy(rf.data + f.pos, src, take);
    f.pos += take;
    if (f.pos > rf.size) rf.size = f.pos;
    f.size = rf.size;
    *outWr = take;
    return (take < len) ? -28 : 0;
}

int vfsSeekFile(void *, int fd, int32_t off, uint32_t whence) {
    if (fd < static_cast<int>(kFirstFd) || fd >= static_cast<int>(kMaxFds) || gFds[fd].kind == kOpenNone) return -9;
    if (whence > 2u) return -22;
    OpenFile &f = gFds[fd];
    const uint32_t len = (f.kind == kOpenRam) ? gRamFiles[f.ramIdx].size : f.size;
    const int64_t base = (whence == 0u) ? 0
                       : (whence == 1u) ? static_cast<int64_t>(f.pos)
                                        : static_cast<int64_t>(len);
    const int64_t np = base + static_cast<int64_t>(off);
    if (np < 0 || np > static_cast<int64_t>(UINT32_MAX)) return -22;
    f.pos = static_cast<uint32_t>(np);
    return 0;
}

int vfsTellFile(void *, int fd, int32_t *outPos) {
    if (fd < static_cast<int>(kFirstFd) || fd >= static_cast<int>(kMaxFds) || gFds[fd].kind == kOpenNone) return -9;
    *outPos = static_cast<int32_t>(gFds[fd].pos);
    return 0;
}

int vfsLenFile(void *, int fd, uint64_t *outLen) {
    if (fd < static_cast<int>(kFirstFd) || fd >= static_cast<int>(kMaxFds) || gFds[fd].kind == kOpenNone) return -9;
    OpenFile &f = gFds[fd];
    *outLen = (f.kind == kOpenRam) ? gRamFiles[f.ramIdx].size : f.size;
    return 0;
}

int vfsTruncFile(void *, int fd, uint32_t newLen) {
    if (fd < static_cast<int>(kFirstFd) || fd >= static_cast<int>(kMaxFds) || gFds[fd].kind != kOpenRam) return -9;
    if (newLen > kRamFileCap) return -28;
    OpenFile &f = gFds[fd];
    RamFile &rf = gRamFiles[f.ramIdx];
    if (newLen > rf.size) {
        memset(rf.data + rf.size, 0, newLen - rf.size);
    }
    rf.size = newLen;
    f.size = newLen;
    if (f.pos > newLen) f.pos = newLen;
    for (uint32_t i = 1u; i < kMaxFds; ++i) {
        if (gFds[i].kind == kOpenRam && gFds[i].ramIdx == f.ramIdx) {
            gFds[i].size = newLen;
        }
    }
    return 0;
}

bool extractChildName(const char *dir, size_t dlen, const char *entryPath, size_t plen,
                      char *outName, size_t cap) {
    const char *child = nullptr;
    size_t rem = 0u;
    if (dlen == 1u && dir[0] == '/') {
        if (plen <= 1u || entryPath[0] != '/') return false;
        child = entryPath + 1u;
        rem = plen - 1u;
    } else {
        if (plen <= dlen + 1u || memcmp(entryPath, dir, dlen) != 0 || entryPath[dlen] != '/') {
            return false;
        }
        child = entryPath + dlen + 1u;
        rem = plen - (dlen + 1u);
    }
    size_t n = 0u;
    while (n < rem && child[n] != '/') ++n;
    if (n == 0u || n + 1u > cap) return false;
    memcpy(outName, child, n);
    outName[n] = '\0';
    return true;
}

int vfsOpenDir(void *, const char *path) {
    char canon[256];
    if (!canonicalizeSensorPath(path, canon, sizeof(canon))) return -22;
    J716fExt4Node edir = {};
    const bool hasExt4Dir = (ext4FindPersist(canon, &edir) && edir.is_dir);
    const bool ok = hasExt4Dir || (g.packLoaded && enuma_snspack_is_dir(&g.pack, canon) != 0) || isRamDir(canon);
    if (!ok) return -2;

    for (uint32_t i = 1u; i < kMaxDirs; ++i) {
        if (!gDirs[i].used) {
            gDirs[i].used = true;
            strlcpy(gDirs[i].path, canon, sizeof(gDirs[i].path));
            gDirs[i].packIdx = 0u;
            gDirs[i].ramIdx = 0u;
            gDirs[i].dots = 0u;
            gDirs[i].ext4DirActive = hasExt4Dir;
            gDirs[i].ext4Cursor = 0ULL;
            gDirs[i].ext4Dir = edir;
            return static_cast<int>(i);
        }
    }
    return -24;
}

int vfsCloseDir(void *, int dd) {
    if (dd <= 0 || dd >= static_cast<int>(kMaxDirs) || !gDirs[dd].used) return -9;
    gDirs[dd].used = false;
    return 0;
}

int vfsReadDir(void *, int dd, char *outName, uint32_t nameCap, uint32_t *outIno, int *outEof) {
    if (dd <= 0 || dd >= static_cast<int>(kMaxDirs) || !gDirs[dd].used) return -9;
    OpenDir &d = gDirs[dd];
    if (d.dots < 2u) {
        strlcpy(outName, d.dots == 0u ? "." : "..", nameCap);
        *outIno = d.dots + 1u;
        *outEof = 0;
        ++d.dots;
        return 0;
    }

    const size_t dlen = strlen(d.path);
    char prev[256];
    char entPath[256];

    while (d.ext4DirActive) {
        J716fExt4DirEnt de = {};
        const int rc = j716f_ext4_readdir(&gPersistVol, &d.ext4Dir, &d.ext4Cursor, &de);
        if (rc <= 0) {
            d.ext4DirActive = false;
            break;
        }
        if (strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0) continue;
        strlcpy(outName, de.name, nameCap);
        *outIno = 5000u + de.ino;
        *outEof = 0;
        return 0;
    }

    while (g.packLoaded && d.packIdx < g.pack.count) {
        EnumaSnsPackEntry ent = {};
        if (enuma_snspack_entry_at(&g.pack, d.packIdx, &ent) != 0) {
            ++d.packIdx;
            continue;
        }
        const uint32_t curIdx = d.packIdx++;
        if (ent.path_len < sizeof(entPath)) {
            memcpy(entPath, ent.path, ent.path_len);
            entPath[ent.path_len] = '\0';
            if (isTombstoned(entPath)) continue;
        }
        if (!extractChildName(d.path, dlen, ent.path, ent.path_len, outName, nameCap)) continue;
        bool seen = false;
        for (uint32_t j = 0u; j < curIdx; ++j) {
            EnumaSnsPackEntry pe = {};
            if (enuma_snspack_entry_at(&g.pack, j, &pe) == 0 &&
                extractChildName(d.path, dlen, pe.path, pe.path_len, prev, sizeof(prev)) &&
                strcmp(prev, outName) == 0) {
                if (pe.path_len < sizeof(entPath)) {
                    memcpy(entPath, pe.path, pe.path_len);
                    entPath[pe.path_len] = '\0';
                    if (isTombstoned(entPath)) continue;
                }
                seen = true;
                break;
            }
        }
        if (seen) continue;
        *outIno = 1000u + curIdx;
        *outEof = 0;
        return 0;
    }

    while (d.ramIdx < kRamFilesMax) {
        const uint32_t curIdx = d.ramIdx++;
        if (!gRamFiles[curIdx].used) continue;
        const size_t rlen = strlen(gRamFiles[curIdx].path);
        if (!extractChildName(d.path, dlen, gRamFiles[curIdx].path, rlen, outName, nameCap)) continue;
        bool seen = false;
        if (g.packLoaded) {
            for (uint32_t j = 0u; j < g.pack.count; ++j) {
                EnumaSnsPackEntry pe = {};
                if (enuma_snspack_entry_at(&g.pack, j, &pe) == 0 &&
                    extractChildName(d.path, dlen, pe.path, pe.path_len, prev, sizeof(prev)) &&
                    strcmp(prev, outName) == 0) {
                    if (pe.path_len < sizeof(entPath)) {
                        memcpy(entPath, pe.path, pe.path_len);
                        entPath[pe.path_len] = '\0';
                        if (isTombstoned(entPath)) continue;
                    }
                    seen = true;
                    break;
                }
            }
        }
        for (uint32_t j = 0u; j < curIdx && !seen; ++j) {
            if (gRamFiles[j].used &&
                extractChildName(d.path, dlen, gRamFiles[j].path, strlen(gRamFiles[j].path), prev, sizeof(prev)) &&
                strcmp(prev, outName) == 0) {
                seen = true;
            }
        }
        if (seen) continue;
        *outIno = 200u + curIdx;
        *outEof = 0;
        return 0;
    }

    outName[0] = '\0';
    *outIno = 0u;
    *outEof = 1;
    return 0;
}

int vfsStatPath(void *, const char *path, EnumaFrpcStat *outSt) {
    if (!path || !outSt) return -22;
    char canon[256];
    if (!canonicalizeSensorPath(path, canon, sizeof(canon))) return -22;

    const int ri = findRamFile(canon);
    if (ri >= 0) {
        outSt->size = gRamFiles[ri].size;
        outSt->mode = 0100644u;
        outSt->ino  = 200u + static_cast<uint64_t>(ri);
        return 0;
    }

    J716fExt4Node enode = {};
    if (ext4FindPersist(canon, &enode)) {
        outSt->size = enode.size;
        outSt->mode = enode.is_dir ? 0040755u : 0100644u;
        outSt->ino  = 5000u + static_cast<uint64_t>(enode.ino);
        return 0;
    }

    const uint8_t *pdata = nullptr;
    uint32_t psz = 0u;
    if (findPackOrFallback(path, canon, sizeof(canon), &pdata, &psz)) {
        outSt->size = psz;
        outSt->mode = 0100644u;
        outSt->ino  = 1000u;
        return 0;
    }

    if (!isTombstoned(canon)) {
        for (uint32_t i = 0u; i < sizeof(kSysSocFiles) / sizeof(kSysSocFiles[0]); ++i) {
            if (strcmp(canon, kSysSocFiles[i].path) == 0) {
                outSt->size = strlen(kSysSocFiles[i].data);
                outSt->mode = 0100444u;
                outSt->ino  = 100u + i;
                return 0;
            }
        }
    }

    if ((g.packLoaded && enuma_snspack_is_dir(&g.pack, canon) != 0) || isRamDir(canon)) {
        outSt->size = 0ULL;
        outSt->mode = 0040755u;
        outSt->ino  = 2ULL;
        return 0;
    }
    return -2;
}

int vfsRemovePath(void *, const char *path) {
    char canon[256];
    if (!canonicalizeSensorPath(path, canon, sizeof(canon))) return 0;
    const int ri = findRamFile(canon);
    if (ri >= 0 && !isRamSlotOpen(static_cast<uint32_t>(ri))) {
        gRamFiles[ri].used = false;
    }
    addTombstone(canon);
    return 0;
}

int vfsRenamePath(void *, const char *oldPath, const char *newPath) {
    char oldC[256], newC[256];
    if (!canonicalizeSensorPath(oldPath, oldC, sizeof(oldC)) ||
        !canonicalizeSensorPath(newPath, newC, sizeof(newC))) {
        return 0;
    }
    int ri = findRamFile(oldC);
    if (ri < 0) {
        const uint8_t *pdata = nullptr;
        uint32_t psz = 0u;
        if (findPackOrFallback(oldPath, oldC, sizeof(oldC), &pdata, &psz)) {
            ri = allocRamSlot(newC);
            if (ri < 0) return -28;
            gRamFiles[ri].used = true;
            const uint32_t copy = (psz <= kRamFileCap) ? psz : kRamFileCap;
            if (copy > 0u) memcpy(gRamFiles[ri].data, pdata, copy);
            gRamFiles[ri].size = copy;
        }
    }
    if (ri >= 0) {
        const int existing = findRamFile(newC);
        if (existing >= 0 && existing != ri && !isRamSlotOpen(static_cast<uint32_t>(existing))) {
            gRamFiles[existing].used = false;
        }
        strlcpy(gRamFiles[ri].path, newC, sizeof(gRamFiles[ri].path));
        clearTombstone(newC);
        addTombstone(oldC);
    }
    return 0;
}

static char gFrpcTrace[768] = {};
static uint32_t gFrpcTraceLen = 0u;
static uint32_t gFrpcTraceCount = 0u;

void vfsLogCall(void *, uint32_t handle, uint32_t method, uint32_t sc,
                const char *info, uint32_t rc) {
    if (gFrpcTraceCount < 16u || (rc != 0u && gFrpcTraceCount < 24u)) {
        const uint32_t rem = (gFrpcTraceLen < sizeof(gFrpcTrace)) ? (static_cast<uint32_t>(sizeof(gFrpcTrace)) - gFrpcTraceLen) : 0u;
        if (rem > 1u) {
            const int n = snprintf(gFrpcTrace + gFrpcTraceLen, rem,
                                   "[%u] h=%u m=%u rc=%u '%s'\r\n",
                                   gFrpcTraceCount, handle, method, rc, info ? info : "");
            if (n > 0) {
                gFrpcTraceLen += (static_cast<uint32_t>(n) < rem) ? static_cast<uint32_t>(n) : (rem - 1u);
            }
        }
        ++gFrpcTraceCount;
    }
    if (g.frpcReqs < 32u || (rc != 0u && g.frpcReqs < 64u)) {
        IOLog("[enuma slpi] frpc h=%u m=%u sc=0x%08x '%s' -> %u\n",
              handle, method, sc, info ? info : "", rc);
    }
}

/* ==================== SMEM / SMP2P / Crash Diagnostics ==================== */

bool ensureHardwareMapped() {
    if (!mapDeviceWindow(g.smemW, ENUMA_SLPI_SMEM_PHYS, ENUMA_SLPI_SMEM_SIZE)) return false;
    if (!mapDeviceWindow(g.ipccW, ENUMA_SLPI_IPCC_PHYS, ENUMA_SLPI_IPCC_SIZE)) return false;
    if (!mapDeviceWindow(g.hwlockW, SM8250_TCSR_HWLOCK_SMEM_PHYS, SM8250_TCSR_HWLOCK_SIZE)) return false;
    if (!mapDeviceWindow(g.qmpW, SM8250_AOSS_QMP_PHYS, SM8250_AOSS_QMP_MBOX_LIMIT)) return false;
    if (!mapDeviceWindow(g.cmdDbW, SM8250_LPASS_CMD_DB_PHYS, SM8250_LPASS_CMD_DB_SIZE)) return false;
    if (!mapDeviceWindow(g.rscW, SM8250_LPASS_RSC_DRV2_PHYS, SM8250_LPASS_RSC_DRV2_SIZE)) return false;
    if (g.stage < kStMapped) g.stage = kStMapped;
    return true;
}

void smp2pKick() {
    if (g.ipccW.va) {
        sm8250_ipcc_ring_doorbell(reinterpret_cast<volatile uint32_t *>(g.ipccW.va),
                                  ENUMA_SLPI_IPCC_CLIENT_SLPI,
                                  ENUMA_SLPI_IPCC_SIGNAL_SMP2P);
    }
}

void glinkKickCb(void *) {
    if (g.ipccW.va) {
        sm8250_ipcc_ring_doorbell(reinterpret_cast<volatile uint32_t *>(g.ipccW.va),
                                  ENUMA_SLPI_IPCC_CLIENT_SLPI,
                                  ENUMA_SLPI_IPCC_SIGNAL_GLINK);
    }
}

bool ensureSmemPartition() {
    if (g.smemPartValid) return true;
    if (!g.smemW.va) return false;
    uint32_t off = 0u, sz = 0u;
    if (sm8250_smem_find_partition(const_cast<const uint8_t *>(reinterpret_cast<volatile const uint8_t *>(g.smemW.va)),
                                   ENUMA_SLPI_SMEM_SIZE,
                                   SMEM_HOST_APPS, ENUMA_SLPI_REMOTE_PID,
                                   &off, &sz) != LPASS_OK) {
        return false;
    }
    g.smemPartOff = off;
    g.smemPartSize = sz;
    g.smemPartValid = true;
    return true;
}

void readSlpiCrashReason() {
    if (!g.smemW.va) return;
    const uint8_t *base = const_cast<const uint8_t *>(reinterpret_cast<volatile const uint8_t *>(g.smemW.va));
    const uint8_t *crashPtr = nullptr;
    uint32_t crashLen = 0u;

    if (g.smemPartValid) {
        uint32_t off = 0u, sz = 0u;
        if (sm8250_smem_find_item(base + g.smemPartOff, g.smemPartSize,
                                  ENUMA_SLPI_SMEM_ITEM_CRASH, &off, &sz) == LPASS_OK && sz > 0u) {
            crashPtr = base + g.smemPartOff + off;
            crashLen = sz;
        }
    }
    if (!crashPtr) {
        uint32_t gOff = 0u, gSz = 0u;
        if (sm8250_smem_find_partition(base, ENUMA_SLPI_SMEM_SIZE,
                                       SMEM_HOST_GLOBAL, SMEM_HOST_GLOBAL,
                                       &gOff, &gSz) == LPASS_OK) {
            uint32_t off = 0u, sz = 0u;
            if (sm8250_smem_find_item(base + gOff, gSz,
                                      ENUMA_SLPI_SMEM_ITEM_CRASH, &off, &sz) == LPASS_OK && sz > 0u) {
                crashPtr = base + gOff + off;
                crashLen = sz;
            }
        }
    }
    if (crashPtr && crashLen > 0u) {
        const volatile uint8_t *src = crashPtr;
        size_t out = 0u;
        const size_t limit = (crashLen < sizeof(g.crashText) - 1u) ? crashLen : (sizeof(g.crashText) - 1u);
        for (size_t i = 0u; i < limit; ++i) {
            const uint8_t c = src[i];
            if (c == 0u) break;
            g.crashText[out++] = (c >= 0x20u && c <= 0x7Eu) ? static_cast<char>(c) : ' ';
        }
        g.crashText[out] = '\0';
        if (out > 0u) {
            static char sLastCrash[128] = {};
            if (strcmp(sLastCrash, g.crashText) != 0) {
                strlcpy(sLastCrash, g.crashText, sizeof(sLastCrash));
                IOLog("[enuma slpi] crash reason (424): %s\n", g.crashText);
            }
        }
    }
}

void initSmp2pSleepState(volatile uint32_t *outItem) {
    if (!outItem || outItem[0] != SM8250_SMP2P_MAGIC) return;
    const uint32_t ver = outItem[1];
    if (((ver >> 8) & 1u) == 0u) {
        outItem[1] = ver | (1u << 8);
        __asm__ volatile("dsb sy" ::: "memory");
    }

    const uint32_t counts = outItem[3];
    const uint32_t total = counts & 0xFFFFu;
    uint32_t valid = counts >> 16;
    if (total > SM8250_SMP2P_MAX_ENTRIES || valid > total) return;

    int sleepIdx = -1;
    for (uint32_t i = 0u; i < valid; ++i) {
        volatile uint32_t *ent = &outItem[5u + 5u * i];
        char name[17] = {};
        for (uint32_t b = 0u; b < 16u; ++b) {
            name[b] = static_cast<char>((ent[b / 4u] >> (8u * (b % 4u))) & 0xFFu);
        }
        if (strcmp(name, "sleepstate") == 0) {
            sleepIdx = static_cast<int>(i);
            break;
        }
    }
    if (sleepIdx < 0 && valid < total) {
        static const char kSleep[] = "sleepstate";
        volatile uint32_t *ent = &outItem[5u + 5u * valid];
        for (uint32_t w = 0u; w < 4u; ++w) {
            uint32_t word = 0u;
            for (uint32_t b = 0u; b < 4u; ++b) {
                const uint32_t idx = w * 4u + b;
                if (idx < sizeof(kSleep) - 1u) {
                    word |= static_cast<uint32_t>(static_cast<uint8_t>(kSleep[idx])) << (8u * b);
                }
            }
            ent[w] = word;
        }
        ent[4] = 0x1001u;
        __asm__ volatile("dsb sy" ::: "memory");
        outItem[3] = total | ((valid + 1u) << 16);
        __asm__ volatile("dsb sy" ::: "memory");
        sleepIdx = static_cast<int>(valid);
    } else if (sleepIdx >= 0) {
        outItem[5u + 5u * static_cast<uint32_t>(sleepIdx) + 4u] = 0x1001u;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    g.smp2pOut = outItem;
    g.sleepEntryIdx = sleepIdx;
}

void serviceSmp2p() {
    if (!g.smemPartValid || !g.smemW.va) return;
    const uint8_t *partBase = const_cast<const uint8_t *>(
        reinterpret_cast<volatile const uint8_t *>(g.smemW.va)) + g.smemPartOff;

    if (!g.smp2pIn) {
        uint32_t off = 0u, sz = 0u;
        if (sm8250_smem_find_item(partBase, g.smemPartSize,
                                  ENUMA_SLPI_SMEM_ITEM_SMP2P_IN, &off, &sz) == LPASS_OK &&
            sz >= 20u) {
            volatile uint32_t *inItem = reinterpret_cast<volatile uint32_t *>(g.smemW.va + g.smemPartOff + off);
            const uint32_t expPids = ENUMA_SLPI_REMOTE_PID | (static_cast<uint32_t>(SMEM_HOST_APPS) << 16);
            if (inItem[0] == SM8250_SMP2P_MAGIC &&
                (inItem[1] & 0xFFu) == 1u &&
                inItem[2] == expPids) {
                g.smp2pIn = inItem;
            }
        }
    }

    bool kick = false;
    if (g.smp2pOut && g.smp2pIn) {
        if (!g.smp2pNegotiated) {
            const uint32_t ours = g.smp2pOut[1];
            const uint32_t theirs = g.smp2pIn[1];
            if ((ours & 0xFFu) == (theirs & 0xFFu)) {
                const uint32_t feats = (ours >> 8) & (theirs >> 8);
                if (feats != (ours >> 8)) {
                    g.smp2pOut[1] = (ours & 0xFFu) | (feats << 8);
                    __asm__ volatile("dsb sy" ::: "memory");
                    kick = true;
                }
                g.smp2pSsrAckEnabled = (feats & 1u) != 0u;
                g.smp2pNegotiated = true;
            }
        }
        if (g.smp2pSsrAckEnabled) {
            const bool done = (g.smp2pIn[4] & 1u) != 0u;
            if (done != g.smp2pSsrAcked) {
                g.smp2pSsrAcked = done;
                const uint32_t flags = g.smp2pOut[4];
                g.smp2pOut[4] = done ? (flags | 2u) : (flags & ~2u);
                __asm__ volatile("dsb sy" ::: "memory");
                kick = true;
            }
        }
    }
    if (kick) smp2pKick();

    uint32_t bits = 0u;
    if (sm8250_smp2p_read_bits(partBase, g.smemPartSize,
                               ENUMA_SLPI_SMEM_ITEM_SMP2P_IN, &bits) == LPASS_OK) {
        g.smp2pLastBits = bits;
        if (bits & SM8250_SMP2P_BIT_FATAL) {
            readSlpiCrashReason();
        }
        if (bits & SM8250_SMP2P_BIT_READY) {
            g.slpiReady = true;
        }
    }
}

/* ==================== apps_smmu@15000000 Verification / Optional Bypass ==================== */

static inline unsigned smmuAddrBits(unsigned code) {
    switch (code) {
    case 0u: return 32u;
    case 1u: return 36u;
    case 2u: return 40u;
    case 3u: return 42u;
    case 4u: return 44u;
    case 5u: return 48u;
    default: return 0u;
    }
}

int verifyOrConfigureSidBypassLocked(uint16_t sid, uint64_t dmaPa, uint64_t dmaBytes, bool allowSmmuWrite) {
    if (!g.smmuW.va) return -12;
    const uint32_t idr0 = winRd32(g.smmuW, 0x20u);
    const uint32_t idr1 = winRd32(g.smmuW, 0x24u);
    const uint32_t idr2 = winRd32(g.smmuW, 0x28u);
    const bool exids = ((idr0 >> 8) & 1u) != 0u;
    if ((idr0 & (1u << 30)) == 0u || (idr2 & (1u << 12)) == 0u) return -102;

    for (unsigned shift = 0u; shift <= 8u; shift += 4u) {
        const unsigned bits = smmuAddrBits((idr2 >> shift) & 0xFu);
        if (!bits || !dmaBytes || dmaPa >= (1ULL << bits) || dmaBytes > (1ULL << bits) - dmaPa) {
            return -102;
        }
    }

    const uint32_t pg = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    const uint32_t pages = 1u << (((idr1 >> 28) & 0x7u) + 1u);
    const uint32_t banks = idr1 & 0xFFu;
    uint32_t numSmr = idr0 & 0xFFu;
    if (numSmr == 0u || numSmr > 128u) numSmr = 128u;
    if (pg != 0x1000u || pages > 128u || banks < 2u || banks > 128u ||
        static_cast<uint64_t>(pages + banks) * pg > ENUMA_SLPI_SMMU_SIZE) {
        return -102;
    }

    const uint32_t idBits = exids ? 0xFFFFu : 0x7FFFu;
    const uint32_t lastBank = banks - 1u;
    const uint32_t lastCbOff = (pages + lastBank) * pg;

    /* 1. Read-only check: if sid is already mapped as bypass (TYPE=1 or CB.SCTLR.M==0), preserve! */
    uint32_t freeSlot = 0xFFFFFFFFu;
    uint32_t sharing = 0u;
    for (uint32_t i = 0u; i < numSmr; ++i) {
        const uint32_t smr  = winRd32(g.smmuW, 0x800u + i * 4u);
        const uint32_t s2cr = winRd32(g.smmuW, 0xC00u + i * 4u);
        const bool valid = exids ? ((s2cr & (1u << 10)) != 0u) : ((smr & (1u << 31)) != 0u);
        if (!valid) {
            if (freeSlot == 0xFFFFFFFFu && (!exids || ((s2cr >> 16) & 3u) == 2u)) {
                freeSlot = i;
            }
            continue;
        }
        const uint32_t id   = smr & idBits;
        const uint32_t mask = (smr >> 16) & idBits;
        if ((id & ~mask) == (static_cast<uint32_t>(sid) & ~mask)) {
            const uint32_t s2crType = (s2cr >> 16) & 3u;
            if (s2crType == 1u) {
                return 0; /* S2CR TYPE=BYPASS: already bypass, preserve read-only */
            }
            if (s2crType == 0u) {
                const uint32_t cb = s2cr & 0xFFu;
                const uint32_t cbOff = (pages + cb) * pg;
                if (cb < banks && cbOff + pg <= ENUMA_SLPI_SMMU_SIZE) {
                    const uint32_t sctlr = winRd32(g.smmuW, cbOff);
                    if ((sctlr & 1u) == 0u) {
                        return 0; /* M=0 bypass CB already mapped: preserve read-only */
                    }
                    if (cb == 8u) {
                        const uint32_t ttbr0Lo = winRd32(g.smmuW, cbOff + 0x20u);
                        const uint32_t ttbr0Hi = winRd32(g.smmuW, cbOff + 0x24u);
                        if ((ttbr0Lo | (ttbr0Hi & 0xFFFFu)) != 0u) {
                            return 0; /* Venus CB8 Stage-1 identity-maps 0x80000000..0xFFFFFFFF */
                        }
                    }
                }
            }
            IOLog("[enuma slpi] SMMU SID 0x%x conflicting mapping slot=%u s2cr=0x%x\n",
                  sid, i, s2cr);
            return -102;
        }
        if (((s2cr >> 16) & 3u) == 0u && (s2cr & 0xFFu) == lastBank) {
            ++sharing;
        }
    }

    /* Default fail-closed read-only: never write HYP-locked GR0/GR1 unless explicitly requested */
    if (!allowSmmuWrite) {
        IOLog("[enuma slpi] SMMU SID 0x%x unmapped (fail-closed read-only; "
              "requires uefi-enuma ArmSmmuDetachLib or enuma-sensors-smmu-write=1)\n", sid);
        return -102;
    }

    if (freeSlot == 0xFFFFFFFFu) {
        g.smmuGfsr = 0xDF000000u | (numSmr & 0xFFu);
        g.smmuGfsynr0 = sid;
        IOLog("[enuma slpi] SMMU no free SMR slot for SID 0x%x\n", sid);
        return -102;
    }

    /* Explicit fallback (enuma-sensors-smmu-write=1): scan from banks-1 down to 9
     * for a bank that is either already configured as VA64 bypass (ready) or free & unused.
     * Avoids hardcoding bank 73 which has cbar=0 on enuma SM8250-AC. */
    uint32_t chosenBank = 0xFFFFFFFFu;
    bool bankReady = false;
    uint32_t chosenSctlr = 0u, chosenCbar = 0u;
    for (int32_t bi = static_cast<int32_t>(banks) - 1; bi >= 9; --bi) {
        const uint32_t b = static_cast<uint32_t>(bi);
        const uint32_t cbOff = (pages + b) * pg;
        const uint32_t bsctlr = winRd32(g.smmuW, cbOff);
        const uint32_t bcbar  = winRd32(g.smmuW, 0x1000u + b * 4u);
        const uint32_t bcba2r = winRd32(g.smmuW, 0x1800u + b * 4u);
        const bool isReady = ((bsctlr & 1u) == 0u) && (bcbar == 0x10000u) && ((bcba2r & 1u) != 0u);
        if (isReady) {
            chosenBank = b;
            bankReady = true;
            chosenSctlr = bsctlr;
            chosenCbar = bcbar;
            break;
        }
        uint32_t bshare = 0u;
        for (uint32_t i = 0u; i < numSmr; ++i) {
            const uint32_t smr  = winRd32(g.smmuW, 0x800u + i * 4u);
            const uint32_t s2cr = winRd32(g.smmuW, 0xC00u + i * 4u);
            const bool valid = exids ? ((s2cr & (1u << 10)) != 0u) : ((smr & (1u << 31)) != 0u);
            if (valid && ((s2cr >> 16) & 3u) == 0u && (s2cr & 0xFFu) == b) {
                ++bshare;
            }
        }
        const bool isFree = (bshare == 0u) && ((bsctlr & 1u) == 0u) &&
                            (((bcbar >> 16) & 3u) == 1u || ((bcbar >> 16) & 3u) == 2u);
        if (isFree && chosenBank == 0xFFFFFFFFu) {
            chosenBank = b;
            bankReady = false;
            chosenSctlr = bsctlr;
            chosenCbar = bcbar;
        }
    }
    if (chosenBank == 0xFFFFFFFFu) {
        g.smmuGfsr    = 0xE0000000u | (banks & 0xFFu);
        g.smmuGfsynr0 = winRd32(g.smmuW, lastCbOff);
        g.smmuGfsynr1 = winRd32(g.smmuW, 0x1000u + lastBank * 4u);
        IOLog("[enuma slpi] SMMU no ready/free bypass bank (banks=%u)\n", banks);
        return -102;
    }
    const uint32_t useBank = chosenBank;
    const uint32_t useCbOff = (pages + useBank) * pg;
    (void)sharing;
    (void)chosenSctlr;
    (void)chosenCbar;
    if (!bankReady) {
        winWr32(g.smmuW, useCbOff, 0u);
        winWr32(g.smmuW, 0x1800u + useBank * 4u, 1u);
        winWr32(g.smmuW, 0x1000u + useBank * 4u, 0x10000u);
        const uint32_t rbSctlr = winRd32(g.smmuW, useCbOff);
        const uint32_t rbCba2r = winRd32(g.smmuW, 0x1800u + useBank * 4u);
        const uint32_t rbCbar  = winRd32(g.smmuW, 0x1000u + useBank * 4u);
        if (rbSctlr != 0u || (rbCba2r & 1u) == 0u || rbCbar != 0x10000u) {
            g.smmuGfsr    = 0xE1000000u | (useBank & 0xFFu);
            g.smmuGfsynr0 = rbSctlr;
            g.smmuGfsynr1 = rbCbar;
            IOLog("[enuma slpi] SMMU bank %u readback failed (HYP-protected)\n", useBank);
            return -102;
        }
    }

    const uint32_t s2crVal = useBank | (exids ? (1u << 10) : 0u);
    const uint32_t smrVal  = (exids ? 0u : (1u << 31)) | static_cast<uint32_t>(sid);
    winWr32(g.smmuW, 0xC00u + freeSlot * 4u, s2crVal);
    const uint32_t rbS2cr = winRd32(g.smmuW, 0xC00u + freeSlot * 4u);
    if (rbS2cr != s2crVal) {
        g.smmuGfsr    = 0xE2000000u | (freeSlot & 0xFFu);
        g.smmuGfsynr0 = rbS2cr;
        g.smmuGfsynr1 = s2crVal;
        IOLog("[enuma slpi] SMMU S2CR[%u] readback failed for SID 0x%x\n", freeSlot, sid);
        return -102;
    }
    winWr32(g.smmuW, 0x800u + freeSlot * 4u, smrVal);
    const uint32_t rbSmr = winRd32(g.smmuW, 0x800u + freeSlot * 4u);
    if (rbSmr != smrVal) {
        g.smmuGfsr    = 0xE3000000u | (freeSlot & 0xFFu);
        g.smmuGfsynr0 = rbSmr;
        g.smmuGfsynr1 = smrVal;
        IOLog("[enuma slpi] SMMU SMR[%u] readback failed for SID 0x%x\n", freeSlot, sid);
        return -102;
    }
    return 0;
}

int setupSlpiSmmuAndDma() {
    if (!g.frpcDmaMem) {
        IOBufferMemoryDescriptor *bmd = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
            static_cast<IOOptionBits>(kIOMemoryMapperNone),
            kFrpcDmaBytes,
            0x00000000FFFFF000ULL);
        if (!bmd || bmd->prepare(kIODirectionInOut) != kIOReturnSuccess) {
            OSSafeReleaseNULL(bmd);
            return -12;
        }
        IOByteCount segLen = 0;
        const uint64_t pa = static_cast<uint64_t>(
            bmd->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone));
        uint8_t *va = static_cast<uint8_t *>(bmd->getBytesNoCopy());
        if (!va || pa == 0ULL || segLen < kFrpcDmaBytes || (pa + kFrpcDmaBytes) > 0x100000000ULL) {
            bmd->complete(kIODirectionInOut);
            bmd->release();
            return -12;
        }
        g.frpcDmaMem = bmd;
        g.frpcDmaPrepared = true;
        g.frpcDmaPa = pa;
        g.frpcDmaVa = va;
        g.frpcDmaIova = (static_cast<uint64_t>(ENUMA_SLPI_SMMU_SID_IDX) << 32) |
                        (pa & 0xFFFFFFFFULL);
    }

    if (!g.smmuReady) {
        if (!mapDeviceWindow(g.smmuW, ENUMA_SLPI_SMMU_PHYS, ENUMA_SLPI_SMMU_SIZE)) {
            return -12;
        }
        uint32_t smmuWriteArg = 1u;
        (void)PE_parse_boot_argn("enuma-sensors-smmu-write", &smmuWriteArg, sizeof(smmuWriteArg));
        const bool allowSmmuWrite = (smmuWriteArg == 1u);

        AppsSmmuLock smmuGuard;
        static const uint16_t kSids[3] = {
            ENUMA_SLPI_SMMU_SID_CB13,
            ENUMA_SLPI_SMMU_SID_CB14,
            ENUMA_SLPI_SMMU_SID_CB15,
        };
        for (unsigned i = 0u; i < 3u; ++i) {
            const int rc = verifyOrConfigureSidBypassLocked(
                kSids[i], g.frpcDmaPa, kFrpcDmaBytes, allowSmmuWrite);
            if (rc != 0) return rc;
        }
        g.smmuReady = true;
        IOLog("[enuma slpi] FastRPC DMA pa=0x%llx iova=0x%llx (SIDs 0x541..0x543 %s OK)\n",
              static_cast<unsigned long long>(g.frpcDmaPa),
              static_cast<unsigned long long>(g.frpcDmaIova),
              allowSmmuWrite ? "bypass" : "RO-verified");
    }
    return 0;
}

/* ==================== QRTR / QMI / SEE Event Handling ==================== */

int sendQrtrLocked(const uint8_t *pkt, uint32_t len) {
    if (!g.ipcrtrOpen || !g.ipcrtrCh) return -19;
    const int rc = glSend(&g.glink, g.ipcrtrCh, pkt, len);
    if (rc == kGlOk) {
        __atomic_fetch_add(&g.glinkTx, 1u, __ATOMIC_RELAXED);
        ++g.qrtr.tx_packets;
    }
    return rc;
}

int sendQrtrRetry(const uint8_t *pkt, uint32_t len, uint32_t timeoutMs) {
    const uint32_t t0 = nowMs();
    int rc = kGlAgain;
    while (nowMs() - t0 < timeoutMs) {
        if (g.glinkLock) IOLockLock(g.glinkLock);
        rc = sendQrtrLocked(pkt, len);
        if (g.glinkLock) IOLockUnlock(g.glinkLock);
        if (rc != kGlAgain) return rc;
        IOSleep(2u);
    }
    return rc;
}

void onSnsEvent(void *, EnumaSnsSuid suid, uint32_t msgId, uint64_t,
                const uint8_t *payload, uint32_t payloadLen) {
    if (!payload || payloadLen == 0u) return;

    if (msgId == ENUMA_SNS_MSGID_SUID_EVENT) {
        EnumaSnsSuidEvent ev = {};
        if (enuma_sns_decode_suid_event(payload, payloadLen, &ev) == 0) {
            for (unsigned i = 0u; i < 5u; ++i) {
                if (strcmp(g.sensors[i].name, ev.data_type) == 0) {
                    g.sensors[i].count = ev.count;
                    if (ev.count > 0u) {
                        g.sensors[i].found = true;
                        g.sensors[i].suid = ev.suids[0];
                    }
                    IOLog("[enuma slpi] SUID '%s': count=%u first=0x%016llx:%016llx\n",
                          ev.data_type, ev.count,
                          ev.count ? static_cast<unsigned long long>(ev.suids[0].high) : 0ULL,
                          ev.count ? static_cast<unsigned long long>(ev.suids[0].low) : 0ULL);
                    break;
                }
            }
        }
        return;
    }

    if (msgId == ENUMA_SNS_MSGID_STD_SENSOR_EV) {
        EnumaSnsSensorSample sample = {};
        if (enuma_sns_decode_sensor_event(payload, payloadLen, &sample) != 0) return;

        if (g.sensors[0].found &&
            suid.low == g.sensors[0].suid.low && suid.high == g.sensors[0].suid.high) {
            if (sample.count >= 3u) {
                const int32_t mg0 = -enuma_accel_mps2_to_mg(sample.milli[0]);
                const int32_t mg1 = -enuma_accel_mps2_to_mg(sample.milli[1]);
                const int32_t mg2 = -enuma_accel_mps2_to_mg(sample.milli[2]);
                bool orientChanged = false;
                uint32_t newOrient = 0u;

                if (!g.orientFilterInited) {
                    enuma_orient_filter_init(&g.orientFilter, 2u);
                    enuma_orient_filter_set_portrait(&g.orientFilter, 1u);
                    g.orientFilterInited = true;
                }
                if (enuma_orient_filter_update(&g.orientFilter,
                                               sample.milli[0], sample.milli[1], sample.milli[2])) {
                    orientChanged = true;
                    newOrient = g.orientFilter.current;
                }

                if (g.telemLock) IOLockLock(g.telemLock);
                g.accelMilli[0] = sample.milli[0];
                g.accelMilli[1] = sample.milli[1];
                g.accelMilli[2] = sample.milli[2];
                g.accelMg[0] = mg0;
                g.accelMg[1] = mg1;
                g.accelMg[2] = mg2;
                if (orientChanged) {
                    g.orient = newOrient;
                }
                if (g.telemLock) IOLockUnlock(g.telemLock);

                if (orientChanged && newOrient >= 1u && newOrient <= 4u) {
                    __atomic_store_n(&gLastCardinalOrient, newOrient, __ATOMIC_RELEASE);
                }
                if (orientChanged && __atomic_load_n(&gOrientOverride, __ATOMIC_ACQUIRE) < 0) {
                    if (newOrient >= 1u && newOrient <= 4u) {
                        __atomic_store_n(&enuma_slpi_audio_orient, newOrient & 0xFu, __ATOMIC_RELEASE);
                    }
                    __atomic_store_n(&gHidPendingOrient, newOrient, __ATOMIC_RELEASE);
                }
                __atomic_store_n(&gHidPendingAccel, 1u, __ATOMIC_RELEASE);
            }
        } else if (g.sensors[1].found &&
                   suid.low == g.sensors[1].suid.low && suid.high == g.sensors[1].suid.high) {
            if (sample.count >= 3u) {
                const int32_t d0 = static_cast<int32_t>((static_cast<int64_t>(sample.milli[0]) * 57296LL) / 1000LL);
                const int32_t d1 = static_cast<int32_t>((static_cast<int64_t>(sample.milli[1]) * 57296LL) / 1000LL);
                const int32_t d2 = static_cast<int32_t>((static_cast<int64_t>(sample.milli[2]) * 57296LL) / 1000LL);
                if (g.telemLock) IOLockLock(g.telemLock);
                g.gyroMilli[0] = sample.milli[0];
                g.gyroMilli[1] = sample.milli[1];
                g.gyroMilli[2] = sample.milli[2];
                g.gyroMdps[0] = d0;
                g.gyroMdps[1] = d1;
                g.gyroMdps[2] = d2;
                if (g.telemLock) IOLockUnlock(g.telemLock);
                __atomic_store_n(&gHidPendingGyro, 1u, __ATOMIC_RELEASE);
            }
        } else if (g.sensors[2].found &&
                   suid.low == g.sensors[2].suid.low && suid.high == g.sensors[2].suid.high) {
            if (sample.count >= 1u) {
                if (g.telemLock) IOLockLock(g.telemLock);
                g.alsMlux = sample.milli[0];
                if (g.telemLock) IOLockUnlock(g.telemLock);
                __atomic_store_n(&gHidPendingAls, 1u, __ATOMIC_RELEASE);
            }
        } else if (g.sensors[3].found &&
                   suid.low == g.sensors[3].suid.low && suid.high == g.sensors[3].suid.high) {
            if (sample.count >= 1u) {
                const uint32_t rawSee = static_cast<uint32_t>(sample.milli[0] / 1000);
                const uint32_t mapped = enuma_see_orient_to_apple(rawSee);
                if (mapped != ENUMA_ORIENT_AMBIGUOUS) {
                    if (g.telemLock) IOLockLock(g.telemLock);
                    g.seeOrient = mapped;
                    if ((!g.orientFilterInited || !g.sensors[0].streaming) &&
                        __atomic_load_n(&gOrientOverride, __ATOMIC_ACQUIRE) < 0 &&
                        mapped != g.orient) {
                        g.orient = mapped;
                        g.orientFilter.current = mapped;
                        if (mapped >= 1u && mapped <= 4u) {
                            __atomic_store_n(&gLastCardinalOrient, mapped, __ATOMIC_RELEASE);
                            __atomic_store_n(&enuma_slpi_audio_orient, mapped & 0xFu, __ATOMIC_RELEASE);
                        }
                        __atomic_store_n(&gHidPendingOrient, mapped, __ATOMIC_RELEASE);
                    }
                    if (g.telemLock) IOLockUnlock(g.telemLock);
                }
            }
        }
        return;
    }

    if ((msgId == ENUMA_SNS_MSGID_PROXIMITY_EV || msgId == ENUMA_SNS_MSGID_PROXIMITY_RECURRENT_EV) &&
        g.sensors[4].found &&
        suid.low == g.sensors[4].suid.low && suid.high == g.sensors[4].suid.high) {
        EnumaSnsProxEvent pev = {};
        if (enuma_sns_decode_proximity_event(payload, payloadLen, &pev) == 0) {
            if (g.telemLock) IOLockLock(g.telemLock);
            g.proxNear = pev.near;
            g.proxRawAdc = pev.raw_adc;
            if (g.telemLock) IOLockUnlock(g.telemLock);
            __atomic_store_n(&enuma_prox_diag[0], pev.near, __ATOMIC_RELAXED);
            __atomic_store_n(&enuma_prox_diag[1], pev.raw_adc, __ATOMIC_RELAXED);
            __atomic_add_fetch(&enuma_prox_diag[3], 1u, __ATOMIC_RELAXED);
            __atomic_store_n(&gHidPendingProx, 1u, __ATOMIC_RELEASE);
        }
        return;
    }

    if (msgId == 1026u && g.sensors[3].found &&
        suid.low == g.sensors[3].suid.low && suid.high == g.sensors[3].suid.high) {
        uint32_t state = 0u;
        if (enuma_sns_decode_device_orient_event(payload, payloadLen, &state) == 0) {
            const uint32_t mapped = enuma_see_orient_to_apple(state);
            if (mapped != ENUMA_ORIENT_AMBIGUOUS) {
                if (g.telemLock) IOLockLock(g.telemLock);
                g.seeOrient = mapped;
                if ((!g.orientFilterInited || !g.sensors[0].streaming) &&
                    __atomic_load_n(&gOrientOverride, __ATOMIC_ACQUIRE) < 0 &&
                    mapped != g.orient) {
                    g.orient = mapped;
                    g.orientFilter.current = mapped;
                    if (mapped >= 1u && mapped <= 4u) {
                        __atomic_store_n(&gLastCardinalOrient, mapped, __ATOMIC_RELEASE);
                        __atomic_store_n(&enuma_slpi_audio_orient, mapped & 0xFu, __ATOMIC_RELEASE);
                    }
                    __atomic_store_n(&gHidPendingOrient, mapped, __ATOMIC_RELEASE);
                }
                if (g.telemLock) IOLockUnlock(g.telemLock);
            }
        }
    }
}

void glinkStateCb(void *, GlinkChannel *ch, int up) {
    if (strcmp(ch->name, ENUMA_SLPI_QRTR_CHANNEL) == 0) {
        if (up) {
            g.ipcrtrCh = ch;
            g.ipcrtrOpen = true;
            if (g.stage < kStQrtrOpen) g.stage = kStQrtrOpen;
            IOLog("[enuma slpi] GLINK channel '%s' up\n", ch->name);
        } else if (ch == g.ipcrtrCh) {
            g.ipcrtrOpen = false;
        }
    } else if (strcmp(ch->name, ENUMA_SLPI_FASTRPC_CHANNEL) == 0) {
        if (up) {
            g.frpcCh = ch;
            g.frpcOpen = true;
            IOLog("[enuma slpi] GLINK channel '%s' up\n", ch->name);
        } else if (ch == g.frpcCh) {
            g.frpcOpen = false;
        }
    }
}

void glinkReceiveCb(void *, GlinkChannel *ch, const uint8_t *data, uint32_t length) {
    ++g.glinkRx;
    if (!data) return;

    if (ch == g.frpcCh) {
        EnumaFrpcRsp rsp = {};
        if (enuma_frpc_parse_rsp(data, length, &rsp) == 0) {
            if ((rsp.ctx & 0xFFFFFFFFULL) == 0xABCDABCDULL) {
                return; /* DSP PD exit notification */
            }
            gFrpcRsp = rsp;
            __atomic_store_n(&gFrpcRspFlag, 1u, __ATOMIC_RELEASE);
        }
        return;
    }

    if (ch != g.ipcrtrCh || length < ENUMA_QRTR_HDR_BYTES) return;

    EnumaQrtrRx rx = {};
    if (enuma_qrtr_ingest(&g.qrtr, data, length, &rx) != 0) return;

    if (rx.need_hello_reply) {
        gPendingReply.sendHello = true;
    }
    if (rx.need_resume_tx) {
        const uint32_t next = (gPendingReply.resumeHead + 1u) & 7u;
        if (next != gPendingReply.resumeTail) {
            gPendingReply.resumes[gPendingReply.resumeHead] = {
                rx.hdr.src_node,
                rx.hdr.src_port,
                rx.hdr.dst_node,
                rx.hdr.dst_port,
            };
            gPendingReply.resumeHead = next;
        }
    }

    if ((rx.hdr.type == ENUMA_QRTR_TYPE_NEW_SERVER || rx.hdr.type == ENUMA_QRTR_TYPE_NEW_LOOKUP) &&
        rx.payload_len >= ENUMA_QRTR_CTRL_BYTES) {
        const uint32_t svc  = enuma_qr_rd32(rx.payload + 4u);
        const uint32_t inst = enuma_qr_rd32(rx.payload + 8u);
        const uint32_t node = enuma_qr_rd32(rx.payload + 12u);
        const uint32_t port = enuma_qr_rd32(rx.payload + 16u);
        IOLog("[enuma slpi] QRTR %s svc=%u inst=0x%x node=%u port=%u\n",
              (rx.hdr.type == ENUMA_QRTR_TYPE_NEW_SERVER) ? "NEW_SERVER" : "NEW_LOOKUP",
              svc, inst, node, port);
    } else if (rx.hdr.type == ENUMA_QRTR_TYPE_DATA && rx.payload_len >= ENUMA_QMI_HDR_BYTES) {
        EnumaQmiMsg qm = {};
        if (enuma_qmi_parse(rx.payload, rx.payload_len, &qm) == 0) {
            if (qm.flags == ENUMA_QMI_FLAG_RESP && qm.msg_id == ENUMA_QMI_SNS_CLIENT_RESP_V01) {
                ++g.qmiRespRx;
            } else if (qm.flags == ENUMA_QMI_FLAG_IND &&
                       (qm.msg_id == ENUMA_QMI_SNS_CLIENT_REPORT_IND_V01 ||
                        qm.msg_id == ENUMA_QMI_SNS_CLIENT_JUMBO_IND_V01)) {
                ++g.qmiIndRx;
                uint64_t cid = 0ULL;
                const uint8_t *pb = nullptr;
                uint32_t pbLen = 0u;
                if (enuma_qmi_sns_parse_ind(&qm, &cid, &pb, &pbLen) == 0 && pb && pbLen > 0u) {
                    (void)enuma_sns_decode_client_event_msg(pb, pbLen, onSnsEvent, nullptr);
                }
            }
        }
    }
}

void serviceGlink() {
    if (g.glinkLock) IOLockLock(g.glinkLock);
    if (!g.glink.rx.data && g.smemPartValid && g.smemW.va) {
        const uint8_t *partBase = const_cast<const uint8_t *>(
            reinterpret_cast<volatile const uint8_t *>(g.smemW.va)) + g.smemPartOff;
        uint32_t rxOff = 0u, rxSize = 0u;
        if (sm8250_smem_find_item(partBase, g.smemPartSize,
                                  ENUMA_SLPI_SMEM_ITEM_GLINK_RX, &rxOff, &rxSize) == LPASS_OK &&
            rxSize >= 256u) {
            glSetRx(&g.glink, reinterpret_cast<volatile uint8_t *>(g.smemW.va + g.smemPartOff + rxOff), rxSize);
        }
    }
    (void)glPoll(&g.glink);

    if (g.ipcrtrOpen) {
        if (gPendingReply.sendHello) {
            uint8_t hbuf[64];
            const uint32_t hlen = enuma_qrtr_build_hello(hbuf, sizeof(hbuf), g.qrtr.local_node);
            if (hlen > 0u && sendQrtrLocked(hbuf, hlen) == kGlOk) {
                g.qrtr.hello_tx = 1u;
                gPendingReply.sendHello = false;
            }
        }
        while (gPendingReply.resumeTail != gPendingReply.resumeHead) {
            const PendingResume &pr = gPendingReply.resumes[gPendingReply.resumeTail];
            uint8_t rbuf[64];
            const uint32_t rlen = enuma_qrtr_build_resume_tx_ports(
                rbuf, sizeof(rbuf), g.qrtr.local_node,
                pr.clientPort, pr.dstNode, pr.dstPort,
                pr.clientNode, pr.clientPort);
            if (rlen > 0u && sendQrtrLocked(rbuf, rlen) == kGlOk) {
                ++g.qrtr.resume_tx_sent;
                gPendingReply.resumeTail = (gPendingReply.resumeTail + 1u) & 7u;
            } else {
                break;
            }
        }
    }
    if (g.glinkLock) IOLockUnlock(g.glinkLock);
}

void pumpHidDeliver() {
    const uint32_t now = nowMs();

    int32_t ax = 0, ay = 0, az = 0;
    int32_t gx = 0, gy = 0, gz = 0;
    int32_t als = 0;
    if (g.telemLock) IOLockLock(g.telemLock);
    ax = g.accelMg[0]; ay = g.accelMg[1]; az = g.accelMg[2];
    gx = g.gyroMdps[0]; gy = g.gyroMdps[1]; gz = g.gyroMdps[2];
    als = g.alsMlux;
    if (g.telemLock) IOLockUnlock(g.telemLock);

    IOLock *slock = getSinkLock();
    if (slock) IOLockLock(slock);

    SensorHidSinkFn sfn = __atomic_load_n(&gHidSinkFn, __ATOMIC_ACQUIRE);
    void *sctx = __atomic_load_n(&gHidSinkCtx, __ATOMIC_ACQUIRE);
    OrientHidSinkFn ofn = __atomic_load_n(&gOrientSinkFn, __ATOMIC_ACQUIRE);
    void *octx = __atomic_load_n(&gOrientSinkCtx, __ATOMIC_ACQUIRE);

    const uint32_t orientCmd = (sfn || ofn)
                                   ? __atomic_exchange_n(&gHidPendingOrient, 0xFFu, __ATOMIC_ACQ_REL)
                                   : 0xFFu;
    uint32_t addAccel = 0u, addOrient = 0u, addAls = 0u;

    if (ofn && orientCmd != 0xFFu) {
        ofn(octx, orientCmd);
        ++addOrient;
    }
    if (sfn) {
        static int32_t sLastSentAx = 0, sLastSentAy = 0, sLastSentAz = 0;
        static uint32_t sLastMotionMs = 0u;
        static bool sHasSentAccel = false;
        bool sendAccel = false;
        if (__atomic_load_n(&gHidPendingAccel, __ATOMIC_ACQUIRE) && (now - gHidLastAccelMs >= 50u)) {
            __atomic_store_n(&gHidPendingAccel, 0u, __ATOMIC_RELEASE);
            gHidLastAccelMs = now;
            const int32_t dx = (ax >= sLastSentAx) ? (ax - sLastSentAx) : (sLastSentAx - ax);
            const int32_t dy = (ay >= sLastSentAy) ? (ay - sLastSentAy) : (sLastSentAy - ay);
            const int32_t dz = (az >= sLastSentAz) ? (az - sLastSentAz) : (sLastSentAz - az);
            if (!sHasSentAccel || dx >= 15 || dy >= 15 || dz >= 15 || orientCmd != 0xFFu) {
                sLastSentAx = ax; sLastSentAy = ay; sLastSentAz = az;
                sLastMotionMs = now;
                sHasSentAccel = true;
                sendAccel = true;
            } else if ((now - sLastMotionMs) < 1500u) {
                sendAccel = true;
            }
        }
        if (sendAccel || (!ofn && orientCmd != 0xFFu)) {
            sfn(sctx,
                sendAccel ? ax : 0x7FFFFFFF,
                sendAccel ? ay : 0,
                sendAccel ? az : 0,
                ofn ? 0xFFu : orientCmd);
            if (sendAccel) ++addAccel;
            if (!ofn && orientCmd != 0xFFu) ++addOrient;
        }
    }

    GyroHidSinkFn gfn = __atomic_load_n(&gGyroSinkFn, __ATOMIC_ACQUIRE);
    void *gctx = __atomic_load_n(&gGyroSinkCtx, __ATOMIC_ACQUIRE);
    if (gfn && __atomic_load_n(&gHidPendingGyro, __ATOMIC_ACQUIRE) && (now - gHidLastGyroMs >= 50u)) {
        __atomic_store_n(&gHidPendingGyro, 0u, __ATOMIC_RELEASE);
        gHidLastGyroMs = now;
        gfn(gctx, gx, gy, gz);
    }

    AlsHidSinkFn afn = __atomic_load_n(&gAlsSinkFn, __ATOMIC_ACQUIRE);
    void *actx = __atomic_load_n(&gAlsSinkCtx, __ATOMIC_ACQUIRE);
    if (afn && __atomic_load_n(&gHidPendingAls, __ATOMIC_ACQUIRE) && (now - gHidLastAlsMs >= 50u)) {
        __atomic_store_n(&gHidPendingAls, 0u, __ATOMIC_RELEASE);
        static bool sAlsSeenPositive = false;
        if (als > 0) {
            sAlsSeenPositive = true;
        }
        if (sAlsSeenPositive) {
            gHidLastAlsMs = now;
            afn(actx, als);
            ++addAls;
        }
    }

    ProxHidSinkFn pfn = __atomic_load_n(&gProxSinkFn, __ATOMIC_ACQUIRE);
    void *pctx = __atomic_load_n(&gProxSinkCtx, __ATOMIC_ACQUIRE);
    if (pfn && __atomic_exchange_n(&gHidPendingProx, 0u, __ATOMIC_ACQ_REL) != 0u) {
        uint32_t pn = 0u, padc = 0u;
        if (g.telemLock) IOLockLock(g.telemLock);
        pn = g.proxNear; padc = g.proxRawAdc;
        if (g.telemLock) IOLockUnlock(g.telemLock);
        pfn(pctx, pn, padc);
    }

    if (slock) IOLockUnlock(slock);

    if (addAccel || addOrient || addAls) {
        if (g.telemLock) IOLockLock(g.telemLock);
        g.hidAccelCnt  += addAccel;
        g.hidOrientCnt += addOrient;
        g.hidAlsCnt    += addAls;
        if (g.telemLock) IOLockUnlock(g.telemLock);
    }
}

extern "C" volatile uint32_t enuma_bl_diag[8] __attribute__((weak_import));
extern "C" IOReturn armcpu_spi_share(uint32_t intid, void (*handler)(void *), void *context) __attribute__((weak_import));
extern "C" void enuma_ipcc_notify_lpass_irq(void) __attribute__((weak_import));

static volatile uint32_t g_slpi_rx_wake = 0u;
static volatile uint32_t g_slpi_ipcc_irqs = 0u;
static constexpr uint32_t kIpccGicIntid = 261u; // SPI 229 -> INTID 261 (level-high)
static constexpr uint32_t kIpccClientLpass = 3u;
static constexpr uint32_t kIpccSigGlink = 0u;
static constexpr uint32_t kIpccRecvIdOff = 0x10u;
static constexpr uint32_t kIpccRecvEnableOff = 0x14u;
static constexpr uint32_t kIpccRecvClearOff = 0x1Cu;

extern "C" void enuma_ipcc_notify_slpi_irq(void) {
    __atomic_fetch_add(&g_slpi_ipcc_irqs, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_slpi_rx_wake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_slpi_rx_wake)));
}

static void ipccSlpiIsr(void *) {
    volatile uint32_t *ipcc = reinterpret_cast<volatile uint32_t *>(g.ipccW.va);
    if (!ipcc) return;
    uint32_t slpi_drained = 0u;
    uint32_t lpass_drained = 0u;
    for (unsigned i = 0u; i < 32u; ++i) {
        const uint32_t id = ipcc[kIpccRecvIdOff / 4u];
        if (id == 0xFFFFFFFFu) break;
        const uint32_t client = id >> 16;
        const uint32_t sig = id & 0xFFFFu;
        ipcc[kIpccRecvClearOff / 4u] = id;
        __asm__ volatile("dsb sy" ::: "memory");
        if (client == ENUMA_SLPI_IPCC_CLIENT_SLPI &&
            (sig == ENUMA_SLPI_IPCC_SIGNAL_GLINK || sig == ENUMA_SLPI_IPCC_SIGNAL_SMP2P)) {
            ++slpi_drained;
        } else if (client == kIpccClientLpass && sig == kIpccSigGlink) {
            ++lpass_drained;
        }
    }
    if (slpi_drained) {
        __atomic_fetch_add(&g_slpi_ipcc_irqs, slpi_drained - 1u, __ATOMIC_RELAXED);
        enuma_ipcc_notify_slpi_irq();
    }
    if (lpass_drained && &enuma_ipcc_notify_lpass_irq) {
        enuma_ipcc_notify_lpass_irq();
    }
}

extern "C" void enuma_slpi_standby_notify(bool standby) {
    if (g.smp2pOut && g.sleepEntryIdx >= 0) {
        const uint32_t val = standby ? 0x1000u : 0x1001u;
        g.smp2pOut[5u + 5u * static_cast<uint32_t>(g.sleepEntryIdx) + 4u] = val;
        __asm__ volatile("dsb sy" ::: "memory");
        smp2pKick();
    }
    if (standby) {
        __atomic_store_n(&g.sensors[0].streaming, false, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&g.sensors[0].streaming, true, __ATOMIC_RELEASE);
        __atomic_store_n(&g_slpi_rx_wake, 1u, __ATOMIC_RELEASE);
        thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_slpi_rx_wake)));
    }
}

void slpiBackgroundLoop(void *, wait_result_t) {
    bool irq_mode = false;
    if (g.ipccW.va && &armcpu_spi_share) {
        volatile uint32_t *ipcc = reinterpret_cast<volatile uint32_t *>(g.ipccW.va);
        // Enable ONLY SLPI GLINK (client 4, sig 0) and SMP2P (client 4, sig 2).
        const uint32_t glink_id = (ENUMA_SLPI_IPCC_CLIENT_SLPI << 16) | ENUMA_SLPI_IPCC_SIGNAL_GLINK;
        const uint32_t smp2p_id = (ENUMA_SLPI_IPCC_CLIENT_SLPI << 16) | ENUMA_SLPI_IPCC_SIGNAL_SMP2P;
        if (armcpu_spi_share(kIpccGicIntid, ipccSlpiIsr, nullptr) == kIOReturnSuccess) {
            ipcc[kIpccRecvEnableOff / 4u] = glink_id;
            ipcc[kIpccRecvEnableOff / 4u] = smp2p_id;
            __asm__ volatile("dsb sy" ::: "memory");
            irq_mode = true;
            IOLog("[enuma slpi] IPCC IRQ enabled intid=%u\n", kIpccGicIntid);
        }
    }
    while (g.glinkRunning) {
        serviceSmp2p();
        serviceGlink();
        pumpHidDeliver();
        if (irq_mode) {
            const uint32_t wait_ms = (g.stage < kStStreaming) ? 2u : 5000u;
            assert_wait_timeout(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_slpi_rx_wake)),
                                THREAD_UNINT, wait_ms, NSEC_PER_MSEC);
            if (__atomic_exchange_n(&g_slpi_rx_wake, 0u, __ATOMIC_ACQ_REL) != 0u) {
                clear_wait(current_thread(), THREAD_AWAKENED);
            } else {
                thread_block(THREAD_CONTINUE_NULL);
                __atomic_store_n(&g_slpi_rx_wake, 0u, __ATOMIC_RELEASE);
            }
        } else {
            IOSleep((g.stage < kStStreaming) ? 1u : 4u);
        }
    }
}

/* ==================== FastRPC Synchronous Invoke + Reverse Listener ==================== */

static EnumaFrpcSlotPool gFrpcSlots = {};

int frpcInvokeSync(int32_t clientId, uint32_t handle, uint32_t sc,
                   const EnumaFrpcArg *args, uint32_t timeoutMs, int32_t *outRetval) {
    if (!g.frpcOpen || !g.frpcCh || !g.frpcDmaVa) return -19;
    const uint64_t ctx = (static_cast<uint64_t>(g.frpcSeq++) << 16) | (1ULL << 8) | (g.frpcPd & 0xFFu);
    const int slot = enuma_frpc_slot_acquire(&gFrpcSlots, nowMs(), ctx);
    if (slot < 0) return -16;
    const uint32_t slotOff = static_cast<uint32_t>(slot) * ENUMA_FRPC_DMA_SLOT_BYTES;
    uint8_t *slotVa = g.frpcDmaVa + slotOff;
    const uint64_t slotIova = g.frpcDmaIova + slotOff;
    EnumaFrpcLayout lay = {};
    EnumaFrpcMsg msg = {};
    int rc = enuma_frpc_pack_invoke(slotVa, slotIova, ENUMA_FRPC_DMA_SLOT_BYTES,
                                    clientId, 1, ctx, handle, sc, args, &lay, &msg);
    if (rc != 0) {
        enuma_frpc_slot_release(&gFrpcSlots, slot);
        return rc;
    }
    cleanDcacheRange(slotVa, lay.aligned_size);
    __atomic_store_n(&gFrpcRspFlag, 0u, __ATOMIC_RELEASE);

    const uint32_t t0 = nowMs();
    unsigned txSpin = 0u;
    rc = kGlAgain;
    while (nowMs() - t0 < 2000u) {
        if (g.glinkLock) IOLockLock(g.glinkLock);
        rc = glSend(&g.glink, g.frpcCh, &msg, sizeof(msg));
        if (g.glinkLock) IOLockUnlock(g.glinkLock);
        if (rc != kGlAgain) break;
        if (g.stage < kStStreaming && (++txSpin % 20u) != 0u) {
            serviceGlink();
            IODelay(50u);
        } else {
            IOSleep(1u);
        }
    }
    if (rc != kGlOk) {
        enuma_frpc_slot_release(&gFrpcSlots, slot);
        return rc;
    }
    __atomic_fetch_add(&g.glinkTx, 1u, __ATOMIC_RELAXED);

    const uint32_t tWait = nowMs();
    unsigned rxSpin = 0u;
    while (timeoutMs == 0u || (nowMs() - tWait < timeoutMs)) {
        if (!g.frpcOpen || !g.glinkRunning) {
            enuma_frpc_slot_quarantine(&gFrpcSlots, slot, nowMs());
            return -19;
        }
        if (__atomic_load_n(&gFrpcRspFlag, __ATOMIC_ACQUIRE)) {
            const EnumaFrpcRsp rsp = gFrpcRsp;
            __atomic_store_n(&gFrpcRspFlag, 0u, __ATOMIC_RELEASE);
            if (rsp.ctx == ctx) {
                invDcacheRange(slotVa, lay.aligned_size);
                enuma_frpc_unpack_outputs(slotVa, &lay, args);
                if (outRetval) *outRetval = rsp.retval;
                enuma_frpc_slot_release(&gFrpcSlots, slot);
                return 0;
            }
            /* Late reply for a previously timed-out ctx reclaims its quarantined slot. */
            (void)enuma_frpc_slot_reclaim_ctx(&gFrpcSlots, rsp.ctx);
        }
        if (g.stage < kStStreaming && (++rxSpin % 20u) != 0u) {
            serviceGlink();
            IODelay(50u);
        } else {
            IOSleep(1u);
        }
    }
    enuma_frpc_slot_quarantine(&gFrpcSlots, slot, nowMs());
    return -110;
}

bool findSnsServerLocked(uint32_t *outNode, uint32_t *outPort, uint32_t *outLocalNode) {
    bool found = false;
    if (g.glinkLock) IOLockLock(g.glinkLock);
    const EnumaQrtrService *sns = enuma_qrtr_find_server(&g.qrtr, ENUMA_QMI_SVC_SNS_CLIENT);
    if (sns) {
        if (outNode) *outNode = sns->node;
        if (outPort) *outPort = sns->port;
        found = true;
    }
    if (outLocalNode) *outLocalNode = g.qrtr.local_node;
    if (g.glinkLock) IOLockUnlock(g.glinkLock);
    return found;
}

void slpiListenerThread(void *, wait_result_t) {
    /* FastRPC DMA/SMMU is pre-allocated before PAS_AUTH_AND_RESET(12); attach immediately
     * so SNS_REG_INIT never hits ENOLINK(67) -> 17.36-minute sleep inside slpi.mbn. */
    int rc = setupSlpiSmmuAndDma();
    if (rc != 0) {
        g.frpcLastErr = rc;
        IOLog("[enuma slpi] FastRPC DMA/SMMU setup failed rc=%d\n", rc);
        return;
    }

    const uint32_t t0 = nowMs();
    while (!g.frpcOpen && g.glinkRunning && (nowMs() - t0 < 4000u)) IOSleep(1u);
    if (!g.frpcOpen) {
        g.frpcLastErr = -110;
        IOLog("[enuma slpi] fastrpcglink-apps-dsp did not open\n");
        return;
    }

    constexpr int32_t kClientId = 1;
    int32_t dspRet = -1;
    int32_t cidArg = kClientId;
    EnumaFrpcArg attachArgs[1] = { {&cidArg, sizeof(cidArg)} };

    g.frpcPd = ENUMA_FRPC_PD_SENSORS;
    for (unsigned attempt = 0u; attempt < 400u && g.glinkRunning; ++attempt) {
        dspRet = -1;
        rc = frpcInvokeSync(0, ENUMA_FRPC_HANDLE_INIT,
                            enuma_frpc_scalars(ENUMA_FRPC_RMID_INIT_ATTACH, 1u, 0u),
                            attachArgs, 3000u, &dspRet);
        g.attachRc = rc;
        g.attachDspRet = dspRet;
        if (rc == 0 && dspRet == 0) {
            IOLog("[enuma slpi] FastRPC INIT_ATTACH(PD=2) OK on attempt %u\n", attempt + 1u);
            break;
        }
        if (attempt == 0u || attempt == 10u || attempt == 399u) {
            IOLog("[enuma slpi] FastRPC INIT_ATTACH(PD=2) attempt=%u rc=%d dsp=0x%x\n",
                  attempt + 1u, rc, static_cast<unsigned>(dspRet));
        }
        if (attempt < 50u) {
            serviceGlink();
            IODelay(100u);
        } else {
            IOSleep(2u);
        }
    }
    if (rc != 0 || dspRet != 0) {
        if (g.smmuW.va) {
            g.smmuGfsr    = winRd32(g.smmuW, 0x48u);
            g.smmuGfsynr0 = winRd32(g.smmuW, 0x50u);
            g.smmuGfsynr1 = winRd32(g.smmuW, 0x54u);
            IOLog("[enuma slpi] SMMU GFSR=0x%x GFSYNR0=0x%x GFSYNR1=0x%x\n",
                  g.smmuGfsr, g.smmuGfsynr0, g.smmuGfsynr1);
        }
        g.frpcLastErr = rc ? rc : dspRet;
        IOLog("[enuma slpi] FastRPC INIT_ATTACH(PD=2) failed rc=%d dsp=%d\n", rc, dspRet);
        return;
    }

    /* remotectl_open("adsp_default_listener") -> register() -> close() */
    const char kDefMod[] = "adsp_default_listener";
    uint32_t openIn0[2] = {static_cast<uint32_t>(sizeof(kDefMod)), 128u};
    uint32_t openOut0[2] = {0u, 0u};
    char dlErr[128] = {};
    EnumaFrpcArg openArgs[4] = {
        {openIn0, sizeof(openIn0)},
        {const_cast<char *>(kDefMod), static_cast<uint32_t>(sizeof(kDefMod))},
        {openOut0, sizeof(openOut0)},
        {dlErr, sizeof(dlErr)},
    };
    rc = frpcInvokeSync(kClientId, ENUMA_FRPC_HANDLE_REMOTECTL,
                        enuma_frpc_scalars(0u, 2u, 2u), openArgs, 3000u, &dspRet);
    if (rc == 0 && dspRet == 0 && openOut0[1] == 0u) {
        const uint32_t regHandle = openOut0[0];
        (void)frpcInvokeSync(kClientId, regHandle,
                             enuma_frpc_scalars(0u, 0u, 0u), nullptr, 3000u, &dspRet);
        uint32_t clsIn0[2] = {regHandle, 128u};
        uint32_t clsOut0[1] = {0u};
        EnumaFrpcArg clsArgs[3] = {
            {clsIn0, sizeof(clsIn0)},
            {clsOut0, sizeof(clsOut0)},
            {dlErr, sizeof(dlErr)},
        };
        (void)frpcInvokeSync(kClientId, ENUMA_FRPC_HANDLE_REMOTECTL,
                             enuma_frpc_scalars(1u, 1u, 2u), clsArgs, 2000u, &dspRet);
    }

    /* adsp_listener_init2 (handle=3, method=3) */
    rc = frpcInvokeSync(kClientId, ENUMA_FRPC_HANDLE_LISTENER,
                        enuma_frpc_scalars(ENUMA_FRPC_LISTENER_INIT2, 0u, 0u),
                        nullptr, 3000u, &dspRet);
    if (rc != 0 || dspRet != 0) {
        g.frpcLastErr = rc ? rc : dspRet;
        IOLog("[enuma slpi] adsp_listener_init2 failed rc=%d dsp=%d\n", rc, dspRet);
        return;
    }

    EnumaAppsStdOps ops = {};
    ops.open_file   = vfsOpenFile;
    ops.close_file  = vfsCloseFile;
    ops.read_file   = vfsReadFile;
    ops.write_file  = vfsWriteFile;
    ops.seek_file   = vfsSeekFile;
    ops.tell_file   = vfsTellFile;
    ops.len_file    = vfsLenFile;
    ops.open_dir    = vfsOpenDir;
    ops.close_dir   = vfsCloseDir;
    ops.read_dir    = vfsReadDir;
    ops.stat_path   = vfsStatPath;
    ops.remove_path = vfsRemovePath;
    ops.trunc_file  = vfsTruncFile;
    ops.rename_path = vfsRenamePath;
    ops.log_call    = vfsLogCall;

    uint32_t retRctx   = 0u;
    uint32_t retRes    = 0xFFFFFFFFu;
    uint32_t retOutLen = 0u;

    while (g.glinkRunning && g.frpcOpen) {
        uint32_t nextIn0[4] = {retRctx, retRes, retOutLen, kFrpcInWireCap};
        uint32_t nextOut0[4] = {0u, 0u, 0u, 0u};
        EnumaFrpcArg nextArgs[4] = {
            {nextIn0, sizeof(nextIn0)},
            {gFrpcOutWire, retOutLen},
            {nextOut0, sizeof(nextOut0)},
            {gFrpcInWire, kFrpcInWireCap},
        };
        rc = frpcInvokeSync(kClientId, ENUMA_FRPC_HANDLE_LISTENER,
                            enuma_frpc_scalars(ENUMA_FRPC_LISTENER_NEXT2, 2u, 2u),
                            nextArgs, 0u, &dspRet);
        if (rc != 0 || dspRet != 0) {
            g.frpcLastErr = rc ? rc : dspRet;
            break;
        }
        const uint32_t rctx    = nextOut0[0];
        const uint32_t rhandle = nextOut0[1];
        const uint32_t rsc     = nextOut0[2];
        const uint32_t rinLen  = nextOut0[3];
        const uint32_t reqNum = __atomic_fetch_add(&g.frpcReqs, 1u, __ATOMIC_RELAXED);

        uint32_t outLen = 0u;
        if (rinLen <= kFrpcInWireCap) {
            retRes = enuma_frpc_dispatch_reverse(&ops, rhandle, rsc,
                                                 gFrpcInWire, rinLen,
                                                 gFrpcOutWire, kFrpcOutWireCap, &outLen);
        } else {
            retRes = ENUMA_FRPC_AEE_ENOMEMORY;
        }
        if (reqNum < 16u || (retRes != 0u && gFrpcTraceCount < 28u)) {
            const uint32_t rem = (gFrpcTraceLen < sizeof(gFrpcTrace)) ? (static_cast<uint32_t>(sizeof(gFrpcTrace)) - gFrpcTraceLen) : 0u;
            if (rem > 1u) {
                int n = 0;
                if ((rsc >> 24) == 4u && outLen >= 16u) {
                    const uint32_t got = enuma_fr_rd32(gFrpcOutWire + 8u);
                    const uint32_t eof = enuma_fr_rd32(gFrpcOutWire + 12u);
                    n = snprintf(gFrpcTrace + gFrpcTraceLen, rem,
                                 "R%u h=%u m=4 rc=%u in=%u out=%u got=%u eof=%u\r\n",
                                 reqNum, rhandle, retRes, rinLen, outLen, got, eof);
                } else {
                    n = snprintf(gFrpcTrace + gFrpcTraceLen, rem,
                                 "R%u h=%u m=%u rc=%u in=%u out=%u\r\n",
                                 reqNum, rhandle, (rsc >> 24), retRes, rinLen, outLen);
                }
                if (n > 0) {
                    gFrpcTraceLen += (static_cast<uint32_t>(n) < rem) ? static_cast<uint32_t>(n) : (rem - 1u);
                }
            }
        }
        retRctx = rctx;
        retOutLen = outLen;
    }
}

/* ==================== SLPI PIL Boot + QRTR/SEE Bring-up ==================== */

static inline uint16_t slpiLe16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
static inline uint32_t slpiLe32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

int loadSlpiMbnFromModemLun4(uint8_t **outBuf, size_t *outLen) {
    if (!outBuf || !outLen) return -22;
    *outBuf = nullptr;
    *outLen = 0u;
    if (!&native_ufs_part_find || !&native_ufs_part_read) return -2;

    uint32_t lun = 0u;
    uint64_t first = 0ULL, blocks = 0ULL;
    if (!native_ufs_part_find("modem_a", &lun, &first, &blocks) &&
        !native_ufs_part_find("modem_b", &lun, &first, &blocks)) {
        IOLog("[enuma slpi] modem_a/modem_b GPT not found\n");
        return -2;
    }

    J716fFat16Vol vol = {};
    int frc = j716f_fat16_mount(&vol, slpiUfsReadCb, &lun, first, blocks);
    if (frc != J716F_FAT_OK) {
        IOLog("[enuma slpi] modem FAT16 mount failed rc=%d lun=%u\n", frc, lun);
        return -5;
    }

    J716fFat16File mdt = {};
    frc = j716f_fat16_find(&vol, "/image/slpi.mdt", &mdt);
    if (frc != J716F_FAT_OK || mdt.size < 52u || mdt.size > 65536u) {
        IOLog("[enuma slpi] /image/slpi.mdt missing/bad rc=%d sz=%u\n", frc, mdt.size);
        return -2;
    }

    uint8_t *hdr = static_cast<uint8_t *>(IOMallocData(mdt.size));
    if (!hdr) return -12;
    frc = j716f_fat16_read(&vol, &mdt, 0u, hdr, mdt.size);
    if (frc != J716F_FAT_OK || hdr[0] != 0x7Fu || hdr[1] != 'E' || hdr[2] != 'L' || hdr[3] != 'F' || hdr[4] != 1u) {
        IOFreeData(hdr, mdt.size);
        return -5;
    }

    const uint32_t phoff = slpiLe32(hdr + 28u);
    const uint16_t phentsize = slpiLe16(hdr + 42u);
    const uint16_t phnum = slpiLe16(hdr + 44u);
    if (phentsize < 32u || phnum == 0u || phnum > 32u ||
        uint64_t(phoff) + uint64_t(phentsize) * phnum > mdt.size) {
        IOFreeData(hdr, mdt.size);
        return -5;
    }

    uint64_t maxEnd = mdt.size;
    for (uint16_t i = 0u; i < phnum; ++i) {
        const uint8_t *ph = hdr + phoff + uint32_t(i) * phentsize;
        const uint32_t off = slpiLe32(ph + 4u);
        const uint32_t fsz = slpiLe32(ph + 16u);
        if (fsz == 0u) continue;
        const uint64_t end = uint64_t(off) + fsz;
        if (end > maxEnd) maxEnd = end;
    }
    if (maxEnd > kSlpiMbnMaxBytes) {
        IOFreeData(hdr, mdt.size);
        return -12;
    }

    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(static_cast<size_t>(maxEnd)));
    if (!buf) {
        IOFreeData(hdr, mdt.size);
        return -12;
    }
    memset(buf, 0, static_cast<size_t>(maxEnd));
    memcpy(buf, hdr, mdt.size);

    bool ok = true;
    for (uint16_t i = 0u; i < phnum; ++i) {
        const uint8_t *ph = hdr + phoff + uint32_t(i) * phentsize;
        const uint32_t off = slpiLe32(ph + 4u);
        const uint32_t fsz = slpiLe32(ph + 16u);
        if (fsz == 0u) continue;
        char bname[32];
        snprintf(bname, sizeof(bname), "/image/slpi.b%02u", unsigned(i));
        J716fFat16File bf = {};
        if (j716f_fat16_find(&vol, bname, &bf) != J716F_FAT_OK || bf.size < fsz ||
            j716f_fat16_read(&vol, &bf, 0u, buf + off, fsz) != J716F_FAT_OK) {
            IOLog("[enuma slpi] failed reading %s (need=%u got=%u)\n", bname, fsz, bf.size);
            ok = false;
            break;
        }
    }
    IOFreeData(hdr, mdt.size);
    if (!ok) {
        IOFreeData(buf, static_cast<size_t>(maxEnd));
        return -5;
    }
    *outBuf = buf;
    *outLen = static_cast<size_t>(maxEnd);
    IOLog("[enuma slpi] loaded SLPI ELF read-only from LUN%u modem (%u segs, %zu B)\n",
          lun, unsigned(phnum), *outLen);
    return 0;
}

int bootSlpiLocked() {
    if (g.ipcrtrOpen && g.stage >= kStQrtrOpen) return 0;

    if (!ensureHardwareMapped()) {
        g.lastErr = -12;
        return -12;
    }

    (void)ensurePersistMounted();

    int smmuRc = setupSlpiSmmuAndDma();
    if (smmuRc != 0) {
        g.lastErr = smmuRc;
        return smmuRc;
    }

    int rc = loadSensorsPackFromVfs();
    if (rc != 0) {
        g.lastErr = rc;
        g.stage = -kStPackLoaded;
        return rc;
    }

    uint8_t *mbnBuf = nullptr;
    size_t mbnLen = 0u;
    rc = loadSlpiMbnFromModemLun4(&mbnBuf, &mbnLen);
    if (rc != 0) {
        rc = vfsLoadFile(kSlpiMbnPath, kSlpiMbnMinBytes, kSlpiMbnMaxBytes, &mbnBuf, &mbnLen);
    }
    if (rc != 0) {
        g.lastErr = rc;
        g.stage = -kStFwLoaded;
        return rc;
    }
    if (mbnBuf[0] != 0x7Fu || mbnBuf[1] != 'E' || mbnBuf[2] != 'L' || mbnBuf[3] != 'F') {
        IOFreeData(mbnBuf, mbnLen);
        g.lastErr = -71;
        g.stage = -kStFwLoaded;
        return -71;
    }

    struct pil_elf_plan plan = {};
    rc = pil_elf_plan_segments(mbnBuf, mbnLen, ENUMA_SLPI_PIL_PHYS, ENUMA_SLPI_PIL_SIZE, &plan);
    if (rc != LPASS_OK || pil_elf_validate_file_bounds(&plan, mbnLen) != LPASS_OK) {
        IOFreeData(mbnBuf, mbnLen);
        g.lastErr = -71;
        g.stage = -kStFwLoaded;
        return -71;
    }
    g.stage = kStFwLoaded;

    if (!ensureSmemPartition()) {
        IOFreeData(mbnBuf, mbnLen);
        g.lastErr = -2;
        g.stage = -kStSmp2pReady;
        return -2;
    }

    IOBufferMemoryDescriptor *metaBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIODirectionOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
        static_cast<mach_vm_size_t>(plan.meta_bytes),
        0x00000000FFFFF000ULL);
    if (!metaBuf || metaBuf->prepare(kIODirectionOut) != kIOReturnSuccess) {
        OSSafeReleaseNULL(metaBuf);
        IOFreeData(mbnBuf, mbnLen);
        g.lastErr = -12;
        g.stage = -kStPilLoaded;
        return -12;
    }
    IOByteCount metaSegLen = 0;
    const uint64_t metaPhys = static_cast<uint64_t>(
        metaBuf->getPhysicalSegment(0, &metaSegLen, kIOMemoryMapperNone));
    uint8_t *metaVa = static_cast<uint8_t *>(metaBuf->getBytesNoCopy());
    if (!metaVa || metaPhys == 0ULL || metaSegLen < plan.meta_bytes) {
        metaBuf->complete(kIODirectionOut);
        metaBuf->release();
        IOFreeData(mbnBuf, mbnLen);
        g.lastErr = -12;
        g.stage = -kStPilLoaded;
        return -12;
    }
    memset(metaVa, 0, static_cast<size_t>(plan.meta_bytes));
    memcpy(metaVa, mbnBuf, static_cast<size_t>(plan.ehdr_bytes));
    memcpy(metaVa + plan.ehdr_bytes, mbnBuf + plan.hash_offset, static_cast<size_t>(plan.hash_bytes));
    cleanDcacheRange(metaVa, static_cast<size_t>(plan.meta_bytes));

    MmWin pilW;
    if (!mapDeviceWindow(pilW, ENUMA_SLPI_PIL_PHYS, ENUMA_SLPI_PIL_SIZE, kIOMapWriteCombineCache)) {
        metaBuf->complete(kIODirectionOut);
        metaBuf->release();
        IOFreeData(mbnBuf, mbnLen);
        g.lastErr = -12;
        g.stage = -kStPilLoaded;
        return -12;
    }

    int smcErr = 0;
    {
        AppsSmmuLock smmuGuard;

        volatile uint32_t *qmp = reinterpret_cast<volatile uint32_t *>(g.qmpW.va);
        volatile uint32_t *ipcc = reinterpret_cast<volatile uint32_t *>(g.ipccW.va);
        if (qmp[QMP_DESC_MAGIC_OFF / 4u] == QMP_DESC_MAGIC) {
            const int qmpRc = sm8250_qmp_send(qmp, ipcc, ENUMA_SLPI_AOSS_LOAD_STATE_ON,
                                              qmpDelayUs, nullptr, 1000u);
            if (qmpRc != LPASS_OK) {
                IOLog("[enuma slpi] AOP QMP load_state=on rc=%d (continuing)\n", qmpRc);
            }
        }

        const int railRc = sm8250_lpass_vote_arc_rails(
            const_cast<const uint8_t *>(reinterpret_cast<volatile const uint8_t *>(g.cmdDbW.va)),
            SM8250_LPASS_CMD_DB_SIZE,
            reinterpret_cast<volatile uint32_t *>(g.rscW.va),
            SM8250_LPASS_ARC_CORNER_TURBO,
            pasDelayUs,
            nullptr);
        if (railRc != LPASS_OK) {
            IOLog("[enuma slpi] RPMh ARC rail vote rc=%d (continuing)\n", railRc);
        }
        g.stage = kStQmpRails;

        struct sm8250_pas_ops pas = {nullptr, sm8250_tz_smc_default, pasDelayUs};
        int64_t smcR0 = 0;
        uint64_t smcR1 = 0;
        rc = sm8250_pas_call_ex(&pas, TZ_PIL_INIT_ID, TZ_PIL_INIT_ARGINFO,
                                ENUMA_SLPI_PAS_ID, metaPhys, 0ULL, &smcR0, &smcR1);
        if (rc != LPASS_OK) {
            smcErr = static_cast<int>(smcR0 ? smcR0 : rc);
            g.stage = -kStPilLoaded;
        }

        if (smcErr == 0) {
            rc = sm8250_pas_call_ex(&pas, TZ_PIL_MEM_ID, TZ_PIL_MEM_ARGINFO,
                                    ENUMA_SLPI_PAS_ID, ENUMA_SLPI_PIL_PHYS, plan.span_size,
                                    &smcR0, &smcR1);
            if (rc != LPASS_OK) {
                smcErr = static_cast<int>(smcR0 ? smcR0 : rc);
                g.stage = -kStPilLoaded;
            }
        }

        if (smcErr == 0) {
            uint8_t *pilVa = const_cast<uint8_t *>(reinterpret_cast<volatile uint8_t *>(pilW.va));
            for (uint32_t i = 0u; i < plan.seg_count; ++i) {
                const struct pil_elf_seg *s = &plan.segs[i];
                uint8_t *dst = pilVa + s->region_offset;
                if (s->filesz > 0u) {
                    memcpy(dst, mbnBuf + s->file_offset, static_cast<size_t>(s->filesz));
                }
                if (s->memsz > s->filesz) {
                    memset(dst + s->filesz, 0, static_cast<size_t>(s->memsz - s->filesz));
                }
            }
            __asm__ volatile("dsb sy" ::: "memory");
            g.stage = kStPilLoaded;

            volatile uint32_t *hwlock = reinterpret_cast<volatile uint32_t *>(g.hwlockW.va);
            if (sm8250_tcsr_hwlock_try_lock(hwlock, 1000u) != LPASS_OK) {
                smcErr = -16; /* EBUSY: never touch SMEM without TCSR hwlock 3 */
                g.stage = -kStSmp2pReady;
                IOLog("[enuma slpi] TCSR hwlock 3 busy, aborting SMEM alloc\n");
            } else {
                uint8_t *partBase = const_cast<uint8_t *>(reinterpret_cast<volatile uint8_t *>(g.smemW.va)) +
                                    g.smemPartOff;
                uint32_t smpOff = 0u, smpSize = 0u;
                uint32_t descOff = 0u, descSize = 0u;
                uint32_t txOff = 0u, txSize = 0u;
                const int smpRc = sm8250_smp2p_init_outbound(partBase, g.smemPartSize,
                                                             ENUMA_SLPI_SMEM_ITEM_SMP2P_OUT,
                                                             SMEM_HOST_APPS, ENUMA_SLPI_REMOTE_PID,
                                                             &smpOff, &smpSize);
                const int dRc = sm8250_smem_alloc_item(partBase, g.smemPartSize,
                                                       ENUMA_SLPI_SMEM_ITEM_GLINK_DESC,
                                                       32u, &descOff, &descSize);
                const int tRc = (dRc == LPASS_OK)
                                    ? sm8250_smem_alloc_item(partBase, g.smemPartSize,
                                                             ENUMA_SLPI_SMEM_ITEM_GLINK_TX,
                                                             ENUMA_SLPI_GLINK_FIFO_BYTES,
                                                             &txOff, &txSize)
                                    : dRc;
                sm8250_tcsr_hwlock_unlock(hwlock);

                if (smpRc != LPASS_OK || smpSize < SM8250_SMP2P_ITEM_SIZE ||
                    dRc != LPASS_OK || descSize < 16u ||
                    tRc != LPASS_OK || txSize < 256u) {
                    smcErr = -12;
                    g.stage = -kStSmp2pReady;
                } else {
                    initSmp2pSleepState(reinterpret_cast<volatile uint32_t *>(g.smemW.va + g.smemPartOff + smpOff));
                    smp2pKick();
                    g.stage = kStSmp2pReady;

                    volatile uint32_t *d32 = reinterpret_cast<volatile uint32_t *>(
                        g.smemW.va + g.smemPartOff + descOff);
                    for (uint32_t wi = 0u; wi < 8u && wi * 4u < descSize; ++wi) d32[wi] = 0u;
                    __asm__ volatile("dsb sy" ::: "memory");
                }
            }
        }

        if (smcErr == 0) {
            rc = sm8250_pas_call_ex(&pas, TZ_PIL_AUTH_RESET_ID, TZ_PIL_AUTH_ARGINFO,
                                    ENUMA_SLPI_PAS_ID, 0ULL, 0ULL, &smcR0, &smcR1);
            if (rc != LPASS_OK) {
                smcErr = static_cast<int>(smcR0 ? smcR0 : rc);
                g.stage = -kStPasStarted;
                IOLog("[enuma slpi] PAS_AUTH_AND_RESET(12) failed rc=%d r0=%lld r1=0x%llx\n",
                      rc, static_cast<long long>(smcR0), static_cast<unsigned long long>(smcR1));
            } else {
                g.stage = kStPasStarted;
            }
        }
    }

    if (smcErr != 0) {
        unmapWindow(pilW);
        IOFreeData(mbnBuf, mbnLen);
        metaBuf->complete(kIODirectionOut);
        metaBuf->release();
        g.lastErr = smcErr;
        return smcErr;
    }

    auto cleanupBootBufs = [&]() {
        unmapWindow(pilW);
        IOFreeData(mbnBuf, mbnLen);
        mbnBuf = nullptr;
        metaBuf->complete(kIODirectionOut);
        metaBuf->release();
    };

    /* Wait up to 5 s for SMP2P 481 slave-kernel READY */
    const uint32_t tStart = nowMs();
    while (nowMs() - tStart < 5000u) {
        serviceSmp2p();
        if (g.smp2pLastBits & SM8250_SMP2P_BIT_FATAL) {
            g.lastErr = -5;
            g.stage = -kStSlpiUp;
            return -5;
        }
        if (g.slpiReady && (g.smp2pLastBits & SM8250_SMP2P_BIT_HANDOVER)) {
            break;
        }
        IOSleep(1u);
    }
    if (!g.slpiReady) {
        readSlpiCrashReason();
        cleanupBootBufs();
        g.lastErr = -110;
        g.stage = -kStSlpiUp;
        IOLog("[enuma slpi] SMP2P 481 READY timeout (bits=0x%x)\n", g.smp2pLastBits);
        return -110;
    }
    g.stage = kStSlpiUp;

    /* Locate GLINK desc (478), TX (479) and wait briefly for SLPI RX (480) (lazy discovery fallback in serviceGlink) */
    const uint8_t *partBase = const_cast<const uint8_t *>(
        reinterpret_cast<volatile const uint8_t *>(g.smemW.va)) + g.smemPartOff;
    uint32_t descOff = 0u, descSize = 0u, txOff = 0u, txSize = 0u, rxOff = 0u, rxSize = 0u;
    if (sm8250_smem_find_item(partBase, g.smemPartSize, ENUMA_SLPI_SMEM_ITEM_GLINK_DESC, &descOff, &descSize) != LPASS_OK ||
        descSize < 16u ||
        sm8250_smem_find_item(partBase, g.smemPartSize, ENUMA_SLPI_SMEM_ITEM_GLINK_TX, &txOff, &txSize) != LPASS_OK ||
        txSize < 256u) {
        cleanupBootBufs();
        g.lastErr = -2;
        g.stage = -kStGlinkUp;
        return -2;
    }
    const uint32_t tRx = nowMs();
    volatile uint8_t *rxFifo = nullptr;
    uint32_t rxFifoSz = 0u;
    while (nowMs() - tRx < 3000u) {
        if (sm8250_smem_find_item(partBase, g.smemPartSize,
                                  ENUMA_SLPI_SMEM_ITEM_GLINK_RX, &rxOff, &rxSize) == LPASS_OK &&
            rxSize >= 256u) {
            rxFifo = reinterpret_cast<volatile uint8_t *>(g.smemW.va + g.smemPartOff + rxOff);
            rxFifoSz = rxSize;
            break;
        }
        IOSleep(1u);
    }

    if (g.glinkLock) IOLockLock(g.glinkLock);
    enuma_qrtr_init(&g.qrtr, ENUMA_QRTR_NODE_LOCAL);
    memset(&gPendingReply, 0, sizeof(gPendingReply));

    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(g.smemW.va + g.smemPartOff + descOff);
    const GlinkFifo tx = {&d[1], &d[0], reinterpret_cast<volatile uint8_t *>(g.smemW.va + g.smemPartOff + txOff), txSize};
    const GlinkFifo rx = {&d[3], &d[2], rxFifo, rxFifoSz};
    glInit(&g.glink, tx, rx, glinkKickCb, nullptr);

    const GlinkClient client = {glinkStateCb, glinkReceiveCb};
    g.ipcrtrCh = glAddChannel(&g.glink, ENUMA_SLPI_QRTR_CHANNEL, 4096u, 8u,
                              gIpcrtrStorage, &client, nullptr, 1);
    g.frpcCh = glAddChannel(&g.glink, ENUMA_SLPI_FASTRPC_CHANNEL, 256u, 8u,
                            gFrpcStorage, &client, nullptr, 1);
    if (g.glinkLock) IOLockUnlock(g.glinkLock);

    if (!g.ipcrtrCh || !g.frpcCh) {
        cleanupBootBufs();
        g.lastErr = -12;
        g.stage = -kStGlinkUp;
        return -12;
    }
    g.stage = kStGlinkUp;

    /* Start GLINK polling + FastRPC listener BEFORE waiting on ipcrtrOpen so
     * INIT_ATTACH(PD=2) beats SNS_REG_INIT's ENOLINK(67) 17.36-min sleep race. */
    if (!g.pollThreadStarted) {
        g.glinkRunning = true;
        thread_t th = THREAD_NULL;
        if (kernel_thread_start(slpiBackgroundLoop, nullptr, &th) == KERN_SUCCESS && th) {
            thread_deallocate(th);
            g.pollThreadStarted = true;
        }
    }
    if (!g.frpcThreadStarted) {
        thread_t th = THREAD_NULL;
        if (kernel_thread_start(slpiListenerThread, nullptr, &th) == KERN_SUCCESS && th) {
            thread_deallocate(th);
            g.frpcThreadStarted = true;
        }
    }

    const uint32_t tOpen = nowMs();
    while (nowMs() - tOpen < 4000u && !g.ipcrtrOpen) {
        IOSleep(1u);
    }
    if (!g.ipcrtrOpen) {
        cleanupBootBufs();
        g.lastErr = -110;
        g.stage = -kStQrtrOpen;
        return -110;
    }
    cleanupBootBufs();

    uint8_t hbuf[64];
    uint32_t localNode = ENUMA_QRTR_NODE_LOCAL;
    (void)findSnsServerLocked(nullptr, nullptr, &localNode);
    const uint32_t hlen = enuma_qrtr_build_hello(hbuf, sizeof(hbuf), localNode);
    if (hlen > 0u && sendQrtrRetry(hbuf, hlen, 1000u) == kGlOk) {
        if (g.glinkLock) IOLockLock(g.glinkLock);
        g.qrtr.hello_tx = 1u;
        if (g.glinkLock) IOLockUnlock(g.glinkLock);
    }
    IOSleep(2000u);
    g.lastErr = 0;
    return 0;
}

int querySuidsLocked() {
    if (!g.ipcrtrOpen) return -19;
    uint32_t snsNode = 0u, snsPort = 0u, localNode = ENUMA_QRTR_NODE_LOCAL;
    if (!findSnsServerLocked(&snsNode, &snsPort, &localNode)) return -2;

    uint8_t pb[128], qmi[160], pkt[256];
    for (unsigned i = 0u; i < 5u; ++i) {
        const uint32_t pblen = enuma_sns_build_suid_lookup_pb(pb, sizeof(pb), g.sensors[i].name);
        if (!pblen) continue;
        const uint32_t qlen = enuma_qmi_sns_build_req(qmi, sizeof(qmi), g.qmiTxnSeq++,
                                                      pb, static_cast<uint16_t>(pblen));
        if (!qlen) continue;
        const uint32_t plen = enuma_qrtr_build_data(pkt, sizeof(pkt),
                                                    localNode, ENUMA_QRTR_PORT_CLIENT_BASE,
                                                    snsNode, snsPort, 0u, qmi, qlen);
        if (plen > 0u) {
            (void)sendQrtrRetry(pkt, plen, 500u);
            IOSleep(40u);
        }
    }
    IOSleep(600u);
    return 0;
}

int startStreamLocked() {
    if (!g.ipcrtrOpen) return -19;
    uint32_t snsNode = 0u, snsPort = 0u, localNode = ENUMA_QRTR_NODE_LOCAL;
    if (!findSnsServerLocked(&snsNode, &snsPort, &localNode)) return -2;

    uint8_t pb[128], qmi[160], pkt[256];
    int sent = 0;
    for (unsigned i = 0u; i < 4u; ++i) {
        if (!g.sensors[i].found) continue;
        const uint32_t pblen = (i < 2u)
                                   ? enuma_sns_build_stream_cfg_pb(pb, sizeof(pb), g.sensors[i].suid, (i == 0u) ? 40u : 20u)
                                   : enuma_sns_build_onchange_cfg_pb(pb, sizeof(pb), g.sensors[i].suid);
        if (!pblen) continue;
        const uint32_t qlen = enuma_qmi_sns_build_req(qmi, sizeof(qmi), g.qmiTxnSeq++,
                                                      pb, static_cast<uint16_t>(pblen));
        if (!qlen) continue;
        const uint32_t plen = enuma_qrtr_build_data(pkt, sizeof(pkt),
                                                    localNode,
                                                    ENUMA_QRTR_PORT_CLIENT_BASE + 1u + i,
                                                    snsNode, snsPort, 0u, qmi, qlen);
        if (plen > 0u && sendQrtrRetry(pkt, plen, 500u) == kGlOk) {
            ++sent;
        }
    }
    if (sent > 0) {
        g.stage = kStStreaming;
        g.sensors[0].streaming = true;
    }
    return sent > 0 ? 0 : -2;
}

int runAutoBringupLocked() {
    /* Wait for Data/addon firmware dir (similar to EnumaAudioDriver.cpp:1989-2004) */
    int rc = -2;
    for (unsigned attempt = 0u; attempt < 15u; ++attempt) {
        rc = bootSlpiLocked();
        if (rc == 0 || rc != -2) break;
        IOSleep(3000u);
    }
    if (rc != 0) return rc;

    /* Wait for FastRPC sns_registry burst to settle (up to 25 s) */
    const uint32_t t0 = nowMs();
    uint32_t lastReqs = __atomic_load_n(&g.frpcReqs, __ATOMIC_ACQUIRE);
    uint32_t quietSince = t0;
    while (nowMs() - t0 < 25000u) {
        IOSleep(250u);
        const uint32_t cur = __atomic_load_n(&g.frpcReqs, __ATOMIC_ACQUIRE);
        if (cur != lastReqs) {
            lastReqs = cur;
            quietSince = nowMs();
        } else if (cur >= 3000u && (nowMs() - quietSince >= 1500u)) {
            break;
        } else if (cur >= 500u && (nowMs() - quietSince >= 4000u)) {
            break;
        }
    }

    for (unsigned attempt = 0u; attempt < 12u; ++attempt) {
        rc = querySuidsLocked();
        if (rc == 0 && g.sensors[0].found) break;
        IOSleep(1500u);
    }
    if (!g.sensors[0].found) {
        g.lastErr = -2;
        return -2;
    }
    return startStreamLocked();
}

void ensureLocks() {
    if (!g.opLock) g.opLock = IOLockAlloc();
    if (!g.glinkLock) g.glinkLock = IOLockAlloc();
    if (!g.telemLock) g.telemLock = IOLockAlloc();
    (void)getSinkLock();
}

int coldRestartSlpiLocked() {
    g.glinkRunning = false;
    IOSleep(20u);
    {
        AppsSmmuLock smmuGuard;
        struct sm8250_pas_ops pas = {nullptr, sm8250_tz_smc_default, pasDelayUs};
        int64_t r0 = 0;
        uint64_t r1 = 0;
        (void)sm8250_pas_call_ex(&pas, TZ_PIL_SHUTDOWN_ID, TZ_PIL_SHUTDOWN_ARGINFO,
                                 ENUMA_SLPI_PAS_ID, 0ULL, 0ULL, &r0, &r1);
    }
    g.stage = 0;
    g.lastErr = 0;
    g.slpiReady = false;
    g.ipcrtrOpen = false;
    g.frpcOpen = false;
    g.ipcrtrCh = nullptr;
    g.frpcCh = nullptr;
    g.pollThreadStarted = false;
    g.frpcThreadStarted = false;
    __atomic_store_n(&g.frpcReqs, 0u, __ATOMIC_RELEASE);
    IOSleep(200u);
    return runAutoBringupLocked();
}

void sensorBootThread(void *, wait_result_t) {
    /* Wait for ADSP online (enuma_audio_diag[0] >= 5), bounded at 35s, then stagger past first flip. */
    if (&enuma_audio_diag) {
        for (uint32_t waited = 0u; waited < 35000u; waited += 500u) {
            if (enuma_audio_diag[0] >= 5u) break;
            IOSleep(500u);
        }
        IOSleep(1000u);
    } else {
        IOSleep(25000u);
    }
    if (&enuma_wait_lockscreen_flips) {
        enuma_wait_lockscreen_flips(4u, 45000u);
    }
    ensureLocks();
    if (!g.opLock) return;
    IOLockLock(g.opLock);
    int rc = runAutoBringupLocked();
    if (rc == -2 && __atomic_load_n(&g.frpcReqs, __ATOMIC_ACQUIRE) < 20u) {
        for (unsigned cr = 0u; cr < 2u && rc == -2; ++cr) {
            IOLog("[enuma slpi] SNS_REG_INIT missed window (frpc=%u), cold restarting SLPI (%u/2)\n",
                  __atomic_load_n(&g.frpcReqs, __ATOMIC_ACQUIRE), cr + 1u);
            rc = coldRestartSlpiLocked();
        }
    }
    if (rc == -2) {
        for (unsigned retry = 0u; retry < 4u && rc == -2; ++retry) {
            IOLockUnlock(g.opLock);
            IOSleep(5000u);
            IOLockLock(g.opLock);
            if (g.sensors[0].found) {
                rc = startStreamLocked();
                break;
            }
            if (querySuidsLocked() == 0 && g.sensors[0].found) {
                rc = startStreamLocked();
                break;
            }
        }
    }
    if (rc != 0) {
        IOLog("[enuma slpi] bring-up exited cleanly with rc=%d stg=%d\n", rc, g.stage);
    }
    IOLockUnlock(g.opLock);
}

} // namespace

extern "C" {

void native_sensor_set_sink(void (*fn)(void *, int32_t, int32_t, int32_t, uint32_t), void *ctx) {
    IOLock *slock = getSinkLock();
    if (slock) IOLockLock(slock);
    if (!fn) {
        __atomic_store_n(&gHidSinkFn, nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&gHidSinkCtx, nullptr, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&gHidSinkCtx, ctx, __ATOMIC_RELEASE);
        __atomic_store_n(&gHidSinkFn, fn, __ATOMIC_RELEASE);
    }
    if (slock) IOLockUnlock(slock);
}

void native_gyro_set_sink(void (*fn)(void *, int32_t, int32_t, int32_t), void *ctx) {
    IOLock *slock = getSinkLock();
    if (slock) IOLockLock(slock);
    if (!fn) {
        __atomic_store_n(&gGyroSinkFn, nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&gGyroSinkCtx, nullptr, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&gGyroSinkCtx, ctx, __ATOMIC_RELEASE);
        __atomic_store_n(&gGyroSinkFn, fn, __ATOMIC_RELEASE);
    }
    if (slock) IOLockUnlock(slock);
}

void native_orient_set_sink(void (*fn)(void *, uint32_t), void *ctx) {
    IOLock *slock = getSinkLock();
    if (slock) IOLockLock(slock);
    if (!fn) {
        __atomic_store_n(&gOrientSinkFn, nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&gOrientSinkCtx, nullptr, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&gOrientSinkCtx, ctx, __ATOMIC_RELEASE);
        __atomic_store_n(&gOrientSinkFn, fn, __ATOMIC_RELEASE);
    }
    if (slock) IOLockUnlock(slock);
}

extern "C" int enuma_slpi_inject_orient(uint32_t orient) {
    /* orient == 0 means auto (clear software override and restore physical SLPI orient) */
    if (orient == 0u) {
        __atomic_store_n(&gOrientOverride, -1, __ATOMIC_RELEASE);
        uint32_t restore = g.orientFilterInited ? g.orientFilter.current : g.orient;
        if (restore < 1u || restore > 4u) {
            restore = __atomic_load_n(&gLastCardinalOrient, __ATOMIC_ACQUIRE);
        }
        if (restore < 1u || restore > 4u) restore = ENUMA_ORIENT_PORTRAIT;
        __atomic_store_n(&gLastCardinalOrient, restore, __ATOMIC_RELEASE);
        __atomic_store_n(&enuma_slpi_audio_orient, restore & 0xFu, __ATOMIC_RELEASE);
        IOLock *slock = getSinkLock();
        if (slock) IOLockLock(slock);
        OrientHidSinkFn ofn = __atomic_load_n(&gOrientSinkFn, __ATOMIC_ACQUIRE);
        void *octx = __atomic_load_n(&gOrientSinkCtx, __ATOMIC_ACQUIRE);
        if (ofn) {
            ofn(octx, restore);
        } else {
            __atomic_store_n(&gHidPendingOrient, restore, __ATOMIC_RELEASE);
        }
        if (slock) IOLockUnlock(slock);
        return ofn ? 0 : 1;
    }
    if (orient < 1u || orient > 4u) return -1;
    __atomic_store_n(&gOrientOverride, static_cast<int32_t>(orient), __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_slpi_audio_orient, (orient & 0xFu) | 0x10u, __ATOMIC_RELEASE);
    IOLock *slock = getSinkLock();
    if (slock) IOLockLock(slock);
    OrientHidSinkFn ofn = __atomic_load_n(&gOrientSinkFn, __ATOMIC_ACQUIRE);
    void *octx = __atomic_load_n(&gOrientSinkCtx, __ATOMIC_ACQUIRE);
    if (ofn) {
        ofn(octx, orient);
    } else {
        __atomic_store_n(&gHidPendingOrient, orient, __ATOMIC_RELEASE);
    }
    if (slock) IOLockUnlock(slock);
    return ofn ? 0 : 1;
}

void serviceProxDemand();
void serviceProxDemand() {
    if (!g.ipcrtrOpen || !g.sensors[4].found) return;
    uint32_t proxAlways = 0u;
    (void)PE_parse_boot_argn("enuma-prox-always", &proxAlways, sizeof(proxAlways));
    const bool wantOn = (proxAlways != 0u) || (__atomic_load_n(&gProxDemand, __ATOMIC_ACQUIRE) != 0u);
    const bool dirty = (__atomic_exchange_n(&gProxDemandDirty, 0u, __ATOMIC_ACQ_REL) != 0u);
    if (!dirty && wantOn == g.sensors[4].streaming) return;
    if (wantOn == g.sensors[4].streaming) return;
    uint32_t snsNode = 0u, snsPort = 0u, localNode = ENUMA_QRTR_NODE_LOCAL;
    if (!findSnsServerLocked(&snsNode, &snsPort, &localNode)) return;
    uint8_t pb[128], qmi[160], pkt[256];
    const uint32_t pblen = wantOn
        ? enuma_sns_build_onchange_cfg_pb(pb, sizeof(pb), g.sensors[4].suid)
        : enuma_sns_build_disable_req_pb(pb, sizeof(pb), g.sensors[4].suid);
    if (!pblen) return;
    const uint32_t qlen = enuma_qmi_sns_build_req(qmi, sizeof(qmi), g.qmiTxnSeq++, pb, static_cast<uint16_t>(pblen));
    if (!qlen) return;
    const uint32_t plen = enuma_qrtr_build_data(pkt, sizeof(pkt), localNode,
                                                ENUMA_QRTR_PORT_CLIENT_BASE + 5u,
                                                snsNode, snsPort, 0u, qmi, qlen);
    if (plen > 0u && sendQrtrRetry(pkt, plen, 500u) == kGlOk) {
        g.sensors[4].streaming = wantOn;
        __atomic_store_n(&enuma_prox_diag[4], wantOn ? 1u : 0u, __ATOMIC_RELAXED);
    }
}

void native_als_set_sink(void (*fn)(void *, int32_t), void *ctx) {
    IOLock *slock = getSinkLock();
    if (slock) IOLockLock(slock);
    if (!fn) {
        __atomic_store_n(&gAlsSinkFn, nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&gAlsSinkCtx, nullptr, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&gAlsSinkCtx, ctx, __ATOMIC_RELEASE);
        __atomic_store_n(&gAlsSinkFn, fn, __ATOMIC_RELEASE);
    }
    if (slock) IOLockUnlock(slock);
}

void native_prox_set_sink(void (*fn)(void *, uint32_t, uint32_t), void *ctx) {
    IOLock *slock = getSinkLock();
    if (slock) IOLockLock(slock);
    if (!fn) {
        __atomic_store_n(&gProxSinkFn, nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&gProxSinkCtx, nullptr, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&gProxSinkCtx, ctx, __ATOMIC_RELEASE);
        __atomic_store_n(&gProxSinkFn, fn, __ATOMIC_RELEASE);
    }
    if (slock) IOLockUnlock(slock);
}

void native_prox_set_demand(uint32_t enable) {
    const uint32_t on = enable ? 1u : 0u;
    __atomic_store_n(&gProxDemand, on, __ATOMIC_RELEASE);
    __atomic_store_n(&enuma_prox_diag[2], on, __ATOMIC_RELAXED);
    __atomic_store_n(&gProxDemandDirty, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_slpi_rx_wake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&g_slpi_rx_wake)));
}

void enuma_sensors_start(void) {
    static uint32_t sStarted = 0u;
    if (__atomic_exchange_n(&sStarted, 1u, __ATOMIC_ACQ_REL) != 0u) return;

    uint32_t enabled = 1u;
    (void)PE_parse_boot_argn("enuma-sensors", &enabled, sizeof(enabled));
    if (enabled == 0u) {
        IOLog("[enuma slpi] disabled by enuma-sensors=0\n");
        return;
    }

    ensureLocks();
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(sensorBootThread, nullptr, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
    }
}

void enuma_sensors_get_telemetry(struct enuma_sensor_telemetry *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->state        = g.stage;
    out->slpi_ready   = g.slpiReady ? 1u : 0u;
    out->fastrpc_open = g.frpcOpen ? 1u : 0u;
    out->qrtr_open    = g.ipcrtrOpen ? 1u : 0u;
    out->fastrpc_reqs = __atomic_load_n(&g.frpcReqs, __ATOMIC_ACQUIRE);

    if (g.glinkLock) IOLockLock(g.glinkLock);
    out->qrtr_rx = g.qrtr.rx_packets;
    if (g.glinkLock) IOLockUnlock(g.glinkLock);

    if (g.telemLock) IOLockLock(g.telemLock);
    out->accel_mg[0]    = g.accelMg[0];
    out->accel_mg[1]    = g.accelMg[1];
    out->accel_mg[2]    = g.accelMg[2];
    out->gyro_mdps[0]   = g.gyroMdps[0];
    out->gyro_mdps[1]   = g.gyroMdps[1];
    out->gyro_mdps[2]   = g.gyroMdps[2];
    out->als_mlux       = g.alsMlux;
    out->orient         = g.orient;
    out->hid_accel_cnt  = g.hidAccelCnt;
    out->hid_orient_cnt = g.hidOrientCnt;
    out->hid_als_cnt    = g.hidAlsCnt;
    if (g.telemLock) IOLockUnlock(g.telemLock);

    out->err = g.lastErr ? g.lastErr : g.frpcLastErr;
    out->frpc_last_err   = g.frpcLastErr;
    out->attach_rc       = g.attachRc;
    out->attach_dsp_ret  = g.attachDspRet;
    out->smmu_gfsr       = g.smmuGfsr;
    out->smmu_gfsynr0    = g.smmuGfsynr0;
    out->smmu_gfsynr1    = g.smmuGfsynr1;
    out->persist_mounted = gPersistMounted;
}

const char *enuma_sensors_get_frpc_trace(void) {
    readSlpiCrashReason();
    static char sCombined[1024];
    snprintf(sCombined, sizeof(sCombined), "%sSLPI_SFR='%s'\r\n",
             gFrpcTrace, g.crashText[0] ? g.crashText : "(none)");
    return sCombined;
}

} // extern "C"
