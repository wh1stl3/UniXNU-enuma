// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC (kona) Venus 5.x backend implementing the 8-function IrisMedia.h
// stateful V4L2 decoder abstraction for VtHost.cpp.
// Uses zero-copy CB8 Stage-1 SMMU-500 mapping (0x26000000..0x35FFFFFF) and a
// background HFI RX event dispatcher thread calling g_sink with no lock held.
// Strictly gated behind boot-arg enuma-venus=1 (default 0 / disabled).

#include "IrisMedia.h"
#include "EnumaVenus.h"
#include "EnumaVenusCore.h"
#include "EnumaVenusLifecycleCore.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <libkern/OSAtomic.h>
#include <string.h>

extern "C" {
volatile uint32_t enuma_venus_media_diag[14] = {0};
}

namespace {

enum : uint32_t {
    IocGFmt = 4,
    IocSFmt = 5,
    IocReqbufs = 8,
    IocQuerybuf = 9,
    IocQbuf = 15,
    IocStreamon = 18,
    IocStreamoff = 19,
    IocGCtrl = 27,
    IocSCtrl = 28,
    IocEnumFramesizes = 74,
    IocSubscribeEvent = 90,
    IocDecoderCmd = 96,
    TypeCaptureMplane = 9,
    TypeOutputMplane = 10,
    MemoryUserPtr = 2,
    EventEos = 2,
    EventSourceChange = 5,
    BufFlagError = 0x40u,
    BufFlagLast = 0x00100000u,
    CidMinBuffersForCapture = 0x00980927u,
    CidDecDisplayDelay = 0x00990b8du,
    CidDecDisplayDelayEnable = 0x00990b8eu,
    DecCmdStart = 0,
    DecCmdStop = 1,
    MediaEvtError = 0,
    MediaEvtDqbuf = 1,
    MediaEvtEvent = 2,
    FrmsizeStepwise = 3, /* V4L2_FRMSIZE_TYPE_STEPWISE */
};

constexpr uint32_t PixH264 = 0x34363248u; /* 'H264' */
constexpr uint32_t PixHevc = 0x43564548u; /* 'HEVC' */
constexpr uint32_t PixNv12 = 0x3231564Eu; /* 'NV12' */
constexpr uint32_t kOutputBytes = 4u << 20;

struct V4l2Buffer {
    uint32_t index, type, bytesused, flags, field, pad0;
    int64_t sec, usec;
    uint8_t timecode[16];
    uint32_t sequence, memory;
    uint64_t m;
    uint32_t length, reserved2, request_fd, pad1;
    struct { uint32_t bytesused, length; uint64_t m; uint32_t data_offset, reserved[11]; } plane;
};
static_assert(sizeof(V4l2Buffer) == 88 + 64, "v4l2_buffer + v4l2_plane");

struct V4l2Format {
    uint32_t type, pad;
    uint32_t width, height, pixelformat, field, colorspace;
    struct { uint32_t sizeimage, bytesperline; uint16_t reserved[6]; } planes[8];
    uint8_t num_planes, flags, ycbcr, quantization, xfer, reserved[7];
    uint8_t rest[8];
};
static_assert(sizeof(V4l2Format) == 208, "v4l2_format");

struct V4l2Reqbufs {
    uint32_t count, type, memory, capabilities;
    uint8_t flags;
    uint8_t reserved[3];
};

struct V4l2FrmSizeEnum {
    uint32_t index, pixel_format, type;
    union {
        struct { uint32_t width, height; } discrete;
        struct { uint32_t min_w, max_w, step_w, min_h, max_h, step_h; } stepwise;
    };
    uint32_t reserved[2];
};

struct V4l2Control {
    uint32_t id;
    int32_t value;
};

struct V4l2DecoderCmd {
    uint32_t cmd;
    uint32_t flags;
    uint32_t raw[16];
};

struct ExtSlot {
    IOMemoryDescriptor *memory;
    uint32_t iova;
    uint32_t length;
    uint64_t user;
    bool mapped;
    bool queued;
};

struct IntBuf {
    IOBufferMemoryDescriptor *bmd;
    uint32_t type;
    uint32_t size;
    uint32_t iova;
};

struct DpbSlot {
    IOBufferMemoryDescriptor *bmd;
    uint32_t size;
    uint32_t iova;
    bool queued;
};

struct EvtNote {
    uint32_t kind;
    uint32_t session;
    V4l2Buffer buffer;
    uint32_t event;
};

constexpr unsigned kMaxSessions = 4u;
constexpr unsigned kMaxInputs = 8u;
constexpr unsigned kMaxCaptures = 32u;
constexpr unsigned kMaxIntBufs = 24u;
constexpr unsigned kMaxDpbs = 24u;
constexpr unsigned kEvtQueueCap = 64u;

struct MediaSession {
    bool used;
    bool hfi_open;
    bool closing;
    bool out_streaming;
    bool cap_streaming;
    bool reconf_ready;
    bool reconf_done;
    bool reconf_pending;
    bool need_src_change;
    bool display_delay_en;
    int32_t display_delay;
    uint32_t id;
    uint32_t codec;
    uint32_t out_pixfmt;
    uint32_t width;
    uint32_t height;
    uint32_t cap_stride;
    uint32_t cap_h_align;
    uint32_t cap_sizeimage;
    uint32_t in_count;
    uint32_t cap_count;
    uint32_t dpb_count;
    uint32_t dpb_size;
    uint32_t opb_req_count;
    uint32_t opb_req_size;
    uint32_t int_count;

    /* Sync waiter state (protected by g_media_lock) */
    struct enuma_venus_ctrl_wait ctrl_wait;
    uint32_t wait_type;
    bool wait_done;
    uint32_t wait_err;
    uint32_t wait_gen;
    uint8_t prop_buf[1024];
    uint32_t prop_len;
    bool prop_ready;
    uint32_t quarantined_bufs;

    ExtSlot in[kMaxInputs];
    ExtSlot cap[kMaxCaptures];
    IntBuf int_bufs[kMaxIntBufs];
    DpbSlot dpb[kMaxDpbs];
    IOBufferMemoryDescriptor *eos_bmd;
    uint32_t eos_iova;
};

static IOLock *g_media_lock = nullptr;
static void (*g_sink)(void *, const uint8_t *, uint32_t) = nullptr;
static void *g_sink_ctx = nullptr;
static bool g_rx_started = false;
static MediaSession g_sessions[kMaxSessions] = {};
static uint32_t g_next_sid = 0x300u;

static inline uint32_t le32(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

static inline uint32_t align_up(uint32_t v, uint32_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

static inline void ensure_lock(void)
{
    if (!g_media_lock) g_media_lock = IOLockAlloc();
}

static void update_capture_geom(MediaSession *s)
{
    if (s->width < 128u) s->width = 128u;
    if (s->height < 128u) s->height = 128u;
    s->cap_stride = align_up(s->width, 128u);
    s->cap_h_align = align_up(s->height, 32u);
    uint32_t uv_h = align_up((s->height + 1u) / 2u, 16u);
    s->cap_sizeimage = s->cap_stride * s->cap_h_align + s->cap_stride * uv_h;
}

static MediaSession *find_session_locked(uint32_t sid)
{
    for (unsigned i = 0; i < kMaxSessions; ++i) {
        if (g_sessions[i].used && g_sessions[i].id == sid) return &g_sessions[i];
    }
    return nullptr;
}

static void deliver_events(const EvtNote *notes, unsigned count,
                           void (*sink)(void *, const uint8_t *, uint32_t), void *ctx)
{
    if (!sink || count == 0u) return;
    for (unsigned i = 0u; i < count; ++i) {
        const EvtNote &n = notes[i];
        uint8_t bytes[8 + sizeof(V4l2Buffer)];
        memcpy(bytes, &n.kind, 4);
        memcpy(bytes + 4, &n.session, 4);
        uint32_t sz = 8u;
        if (n.kind == MediaEvtDqbuf) {
            memcpy(bytes + 8, &n.buffer, sizeof(n.buffer));
            sz += static_cast<uint32_t>(sizeof(n.buffer));
        } else if (n.kind == MediaEvtEvent) {
            memcpy(bytes + 8, &n.event, 4);
            sz += 4u;
        }
        sink(ctx, bytes, sz);
    }
}

static void push_evt(EvtNote *q, unsigned &cnt, uint32_t kind, uint32_t sid, uint32_t event)
{
    if (cnt >= kEvtQueueCap) return;
    EvtNote &n = q[cnt++];
    memset(&n, 0, sizeof(n));
    n.kind = kind;
    n.session = sid;
    n.event = event;
}

static void push_dqbuf(EvtNote *q, unsigned &cnt, uint32_t sid, uint32_t type, uint32_t index,
                       const ExtSlot &slot, uint32_t bytesused, uint32_t flags, uint64_t ts)
{
    if (cnt >= kEvtQueueCap) return;
    EvtNote &n = q[cnt++];
    memset(&n, 0, sizeof(n));
    n.kind = MediaEvtDqbuf;
    n.session = sid;
    n.buffer.index = index;
    n.buffer.type = type;
    n.buffer.flags = flags;
    n.buffer.memory = MemoryUserPtr;
    n.buffer.length = 1u;
    n.buffer.sec = static_cast<int64_t>(ts);
    n.buffer.plane.bytesused = bytesused;
    n.buffer.plane.length = slot.length;
    n.buffer.plane.m = slot.user;
}

static bool unmap_ext_slot(ExtSlot &slot, int fw_ack_rc = 0)
{
    int unmap_rc = 0;
    if (slot.mapped && slot.iova) {
        unmap_rc = enuma_venus_smmu_unmap(slot.iova, align_up(slot.length, 4096u));
        if (unmap_rc == 0) {
            slot.iova = 0u;
            slot.mapped = false;
        }
    }
    const enum enuma_venus_buf_owner cur = slot.queued ? ENUMA_VENUS_OWNER_FW : ENUMA_VENUS_OWNER_HOST;
    if (enuma_venus_decide_release(cur, fw_ack_rc, unmap_rc) == ENUMA_VENUS_OWNER_QUARANTINED) {
        /* Quarantine: retain IOMemoryDescriptor ref and IOVA so Venus DMA cannot hit freed RAM. */
        return false;
    }
    if (slot.memory) {
        slot.memory->complete(kIODirectionInOut);
        slot.memory->release();
        slot.memory = nullptr;
    }
    slot.queued = false;
    return true;
}

static bool release_int_buf(IntBuf &ib, int fw_ack_rc = 0)
{
    int unmap_rc = 0;
    if (ib.iova && ib.size) {
        unmap_rc = enuma_venus_smmu_unmap(ib.iova, align_up(ib.size, 4096u));
        if (unmap_rc == 0) {
            ib.iova = 0u;
        }
    }
    const enum enuma_venus_buf_owner cur = (ib.bmd != nullptr) ? ENUMA_VENUS_OWNER_FW : ENUMA_VENUS_OWNER_HOST;
    if (enuma_venus_decide_release(cur, fw_ack_rc, unmap_rc) == ENUMA_VENUS_OWNER_QUARANTINED) {
        return false;
    }
    if (ib.bmd) {
        ib.bmd->complete(kIODirectionInOut);
        ib.bmd->release();
        ib.bmd = nullptr;
    }
    ib.type = 0u;
    ib.size = 0u;
    return true;
}

static bool release_dpb_slot(DpbSlot &ds, int fw_ack_rc = 0)
{
    int unmap_rc = 0;
    if (ds.iova && ds.size) {
        unmap_rc = enuma_venus_smmu_unmap(ds.iova, align_up(ds.size, 4096u));
        if (unmap_rc == 0) {
            ds.iova = 0u;
        }
    }
    const enum enuma_venus_buf_owner cur = ds.queued ? ENUMA_VENUS_OWNER_FW : ENUMA_VENUS_OWNER_HOST;
    if (enuma_venus_decide_release(cur, fw_ack_rc, unmap_rc) == ENUMA_VENUS_OWNER_QUARANTINED) {
        return false;
    }
    if (ds.bmd) {
        ds.bmd->complete(kIODirectionInOut);
        ds.bmd->release();
        ds.bmd = nullptr;
    }
    ds.size = 0u;
    ds.queued = false;
    return true;
}

static bool alloc_paged_buf(uint32_t size, IOBufferMemoryDescriptor **out_bmd, uint32_t *out_iova)
{
    const uint32_t alloc_sz = align_up(size, 4096u);
    IOBufferMemoryDescriptor *bm = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, kIODirectionInOut | kIOMemoryPageable, alloc_sz, 4096u);
    if (!bm || bm->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        if (bm) bm->release();
        return false;
    }
    void *va = bm->getBytesNoCopy();
    uint32_t iova = 0u;
    if (!va || enuma_venus_smmu_map_desc(bm, alloc_sz, &iova) != 0) {
        bm->complete(kIODirectionInOut);
        bm->release();
        return false;
    }
    memset(va, 0, alloc_sz);
    enuma_venus_dcache_sync(va, alloc_sz);
    *out_bmd = bm;
    *out_iova = iova;
    return true;
}

static int wait_sync_locked(MediaSession *s, uint32_t msg_type, uint32_t timeout_ms,
                            uint32_t *out_err, bool allow_closing = false)
{
    /* Serialize concurrent control waits on this session so IOLockSleepDeadline()
     * never lets another caller clobber wait_type/wait_done/wait_err. */
    uint64_t deadline = 0ULL;
    clock_interval_to_deadline(timeout_ms, kMillisecondScale, &deadline);
    while (s->ctrl_wait.busy && (allow_closing || !s->closing)) {
        int wr = IOLockSleepDeadline(g_media_lock, &s->ctrl_wait.busy, deadline, THREAD_UNINT);
        if (wr == THREAD_TIMED_OUT && s->ctrl_wait.busy) return -110;
    }
    if (s->ctrl_wait.busy) return -110;
    if (s->ctrl_wait.next_gen == 0u) enuma_venus_ctrl_init(&s->ctrl_wait);
    const uint32_t gen = enuma_venus_ctrl_begin(&s->ctrl_wait, msg_type);
    if (gen == 0u) return -16;
    s->wait_type = msg_type;
    s->wait_done = false;
    s->wait_err = 0u;
    s->wait_gen = gen;
    while (!s->ctrl_wait.done && (allow_closing || !s->closing)) {
        int wr = IOLockSleepDeadline(g_media_lock, &s->wait_done, deadline, THREAD_UNINT);
        if (wr == THREAD_TIMED_OUT && !s->ctrl_wait.done) break;
    }
    const bool ok = s->ctrl_wait.done;
    const uint32_t err = s->ctrl_wait.err;
    s->wait_type = 0u;
    s->wait_done = ok;
    s->wait_err = err;
    enuma_venus_ctrl_end(&s->ctrl_wait, gen);
    IOLockWakeup(g_media_lock, &s->ctrl_wait.busy, false);
    if (!ok) return -110;
    if (out_err) *out_err = err;
    return 0;
}

static int query_bufreq_locked(MediaSession *s, bool alloc_intbufs, bool scratch_only)
{
    uint8_t pkt[64];
    size_t plen = 0u;
    s->prop_ready = false;
    if (enuma_venus_encode_session_get_prop(pkt, sizeof(pkt), s->id,
                                            ENUMA_HFI_PROP_CONFIG_BUFFER_REQUIREMENTS, &plen) != 0 ||
        enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) != 0) {
        return -5;
    }
    uint64_t deadline = 0ULL;
    clock_interval_to_deadline(500u, kMillisecondScale, &deadline);
    while (!s->prop_ready && !s->closing) {
        int wr = IOLockSleepDeadline(g_media_lock, &s->prop_ready, deadline, THREAD_UNINT);
        if (wr == THREAD_TIMED_OUT && !s->prop_ready) break;
    }
    if (!s->prop_ready || s->prop_len < 24u) return -110;

    uint32_t local_len = s->prop_len;
    uint8_t local_buf[1024];
    memcpy(local_buf, s->prop_buf, local_len);
    size_t pos = 20u;
    while (pos + 32u <= local_len) {
        uint32_t btype = le32(local_buf + pos + 0u);
        uint32_t bsize = le32(local_buf + pos + 4u);
        /* On HFI 4XX/6XX (SM8250), count_min is at offset +12 (hold_count). */
        uint32_t cmin  = le32(local_buf + pos + 12u);
        uint32_t chost = le32(local_buf + pos + 16u);
        uint32_t cact  = le32(local_buf + pos + 20u);
        uint32_t bcnt  = cmin;
        if (chost > bcnt) bcnt = chost;
        if (cact > bcnt) bcnt = cact;
        if (btype == ENUMA_HFI_BUFFER_OUTPUT) {
            if (bsize > 0u) s->dpb_size = bsize;
            if (bcnt > 0u) s->dpb_count = bcnt;
        } else if (btype == ENUMA_HFI_BUFFER_OUTPUT2) {
            if (bsize > 0u) s->opb_req_size = bsize;
            if (bcnt > 0u) s->opb_req_count = bcnt;
        }
        if (alloc_intbufs && s->int_count < kMaxIntBufs) {
            bool want = scratch_only
                ? (enuma_venus_reconf_should_release(btype) != 0)
                : (btype >= ENUMA_HFI_BUFFER_INTERNAL_PERSIST &&
                   btype <= ENUMA_HFI_BUFFER_INTERNAL_SCRATCH_2);
            if (want && bsize > 0u && bsize <= 0x04000000u) {
                if (bcnt == 0u) bcnt = 1u;
                if (bcnt > 4u) bcnt = 4u;
                for (uint32_t bi = 0u; bi < bcnt && s->int_count < kMaxIntBufs; ++bi) {
                    IOBufferMemoryDescriptor *bm = nullptr;
                    uint32_t iova = 0u;
                    if (alloc_paged_buf(bsize, &bm, &iova)) {
                        if (enuma_venus_encode_set_buffer(pkt, sizeof(pkt), s->id, btype,
                                                          bsize, iova, &plen) == 0) {
                            (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
                        }
                        s->int_bufs[s->int_count++] = { bm, btype, bsize, iova };
                    }
                }
            }
        }
        pos += 32u;
    }
    return 0;
}

static int alloc_intbufs_from_bufreq(MediaSession *s, bool scratch_only)
{
    return query_bufreq_locked(s, true, scratch_only);
}

static void queue_all_dpbs(MediaSession *s)
{
    uint8_t pkt[64];
    size_t plen = 0u;
    for (uint32_t i = 0u; i < kMaxDpbs; ++i) {
        DpbSlot &d = s->dpb[i];
        if (!d.bmd || !d.iova || d.queued) continue;
        if (enuma_venus_encode_ftb_stream(pkt, sizeof(pkt), s->id, 0u, d.iova,
                                          d.size, i, &plen) == 0 &&
            enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
            d.queued = true;
        }
    }
}

/* Step 1 (SEQUENCE_CHANGED): only query post-DRC BUFFER_REQUIREMENTS & notify VtHost.
 * Do NOT send SESSION_CONTINUE until VtHost calls IocStreamon(TypeCaptureMplane) with OPBs queued! */
static void prepare_source_change(MediaSession *s)
{
    if (s->closing || !s->hfi_open) return;
    update_capture_geom(s);
    (void)query_bufreq_locked(s, false, false);
    if (s->opb_req_size > s->cap_sizeimage) {
        s->cap_sizeimage = align_up(s->opb_req_size, 4096u);
    }
    s->reconf_ready = true;
    enuma_venus_media_diag[0] = enuma_venus_media_diag[0] + 1u;
    enuma_venus_media_diag[5] = s->dpb_count;
    enuma_venus_media_diag[6] = s->dpb_size;
    enuma_venus_media_diag[7] = s->opb_req_count;
    enuma_venus_media_diag[8] = s->opb_req_size;
}

/* Step 2 (IocStreamon TypeCaptureMplane): exact Linux vdec_start_capture() sequence. */
static void venus_update_opp_for_sessions_locked(void)
{
    uint64_t total_px = 0ULL;
    uint32_t max_fps = 30u;
    for (unsigned i = 0; i < kMaxSessions; ++i) {
        const MediaSession &ms = g_sessions[i];
        if (!ms.used || !ms.hfi_open || ms.closing) continue;
        const uint64_t px = static_cast<uint64_t>(ms.width) * static_cast<uint64_t>(ms.height);
        total_px += px;
        if (ms.width >= 1920u && ms.height >= 1080u && ms.display_delay_en && ms.display_delay == 0) {
            max_fps = 60u;
        }
    }
    const uint32_t want_opp = enuma_venus_select_opp(total_px, max_fps);
    (void)enuma_venus_set_opp(want_opp);
}

static void finish_capture_reconf_locked(MediaSession *s)
{
    if (s->closing || !s->hfi_open || s->reconf_done) return;
    update_capture_geom(s);
    venus_update_opp_for_sessions_locked();
    uint8_t pkt[64];
    size_t plen = 0u;

    uint32_t actual_opb = 0u;
    for (unsigned i = 0; i < kMaxCaptures; ++i) {
        if (s->cap[i].mapped) actual_opb++;
    }
    if (actual_opb == 0u) actual_opb = s->cap_count ? s->cap_count : 6u;
    uint32_t dpb_slots = s->dpb_count ? (s->dpb_count + 2u) : 10u;
    if (dpb_slots < 10u) dpb_slots = 10u;
    if (dpb_slots > kMaxDpbs) dpb_slots = kMaxDpbs;
    uint32_t dpb_sz = s->dpb_size > s->cap_sizeimage ? s->dpb_size : s->cap_sizeimage;
    dpb_sz = align_up(dpb_sz, 4096u);
    uint32_t opb_sz = s->opb_req_size > s->cap_sizeimage ? s->opb_req_size : s->cap_sizeimage;
    opb_sz = align_up(opb_sz, 4096u);

    const uint32_t opb_cnt = (actual_opb < s->opb_req_count) ? s->opb_req_count : actual_opb;
    if (enuma_venus_encode_set_frame_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, s->width, s->height, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_frame_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT2, s->width, s->height, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    /* #59: Do NOT send SET_BUF_COUNT for ENUMA_HFI_BUFFER_INPUT during capture-port DRC pause;
     * Venus V6 rejects INPUT reconfig while started with HFI_ERR_SESSION_INCORRECT_STATE_OPERATION (0x1007). */
    if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, dpb_slots, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT2, opb_cnt, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_buf_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, dpb_sz, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_buf_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT2, opb_sz, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));

    /* Release SCRATCH* buffers and reallocate from updated BUFFER_REQUIREMENTS */
    for (uint32_t i = 0u; i < s->int_count; ++i) {
        IntBuf &ib = s->int_bufs[i];
        if (!ib.bmd || !enuma_venus_reconf_should_release(ib.type)) continue;
        int rel_rc = 0;
        if (enuma_venus_encode_release_buffer(pkt, sizeof(pkt), s->id, ib.type, ib.size, ib.iova, 1u, &plen) == 0) {
            if (enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
                rel_rc = wait_sync_locked(s, ENUMA_HFI_MSG_SESSION_REL_BUF_DONE, 300u, nullptr);
            } else {
                rel_rc = -5;
            }
        }
        if (!release_int_buf(ib, rel_rc)) {
            s->quarantined_bufs++;
        }
    }
    (void)alloc_intbufs_from_bufreq(s, true);

    /* Re-read firmware's post-SET_BUF_COUNT DPB requirement if larger */
    bool dpb_updated = false;
    if (s->dpb_count > dpb_slots) {
        dpb_slots = (s->dpb_count <= kMaxDpbs) ? s->dpb_count : kMaxDpbs;
        dpb_updated = true;
    }
    if (s->dpb_size > dpb_sz) {
        dpb_sz = align_up(s->dpb_size, 4096u);
        dpb_updated = true;
    }
    if (dpb_updated) {
        if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, dpb_slots, &plen) == 0)
            (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
        if (enuma_venus_encode_set_buf_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, dpb_sz, &plen) == 0)
            (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    }

    for (uint32_t i = 0u; i < kMaxDpbs; ++i) {
        if (s->dpb[i].bmd) release_dpb_slot(s->dpb[i]);
    }
    s->dpb_size = dpb_sz;
    s->dpb_count = dpb_slots;
    uint32_t dpb_ok = 0u;
    for (uint32_t i = 0u; i < dpb_slots; ++i) {
        IOBufferMemoryDescriptor *bm = nullptr;
        uint32_t iova = 0u;
        if (alloc_paged_buf(dpb_sz, &bm, &iova)) {
            s->dpb[i] = { bm, dpb_sz, iova, false };
            dpb_ok++;
        }
    }

    enuma_venus_media_diag[5] = dpb_ok;
    enuma_venus_media_diag[6] = dpb_sz;
    enuma_venus_media_diag[7] = actual_opb;
    enuma_venus_media_diag[8] = opb_sz;

    enuma_venus_ensure_mvs0_on();
    if (enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SESSION_CONTINUE, s->id, &plen) == 0) {
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    }
    queue_all_dpbs(s);
    s->reconf_done = true;
}

static void reconf_worker(void *arg, wait_result_t)
{
    uint32_t sid = static_cast<uint32_t>(uintptr_t(arg));
    IOLockLock(g_media_lock);
    MediaSession *s = find_session_locked(sid);
    if (!s || s->closing || !s->hfi_open) {
        IOLockUnlock(g_media_lock);
        return;
    }
    prepare_source_change(s);
    s->reconf_pending = false;
    bool notify = !s->closing && s->need_src_change;
    s->need_src_change = false;
    void (*sink)(void *, const uint8_t *, uint32_t) = g_sink;
    void *ctx = g_sink_ctx;
    IOLockUnlock(g_media_lock);

    if (notify) {
        EvtNote q[1];
        unsigned cnt = 0u;
        push_evt(q, cnt, MediaEvtEvent, sid, EventSourceChange);
        deliver_events(q, cnt, sink, ctx);
    }
}

static void rx_dispatcher_thread(void *, wait_result_t)
{
    static uint8_t rx[4096];
    static EvtNote batch[kEvtQueueCap];
    for (;;) {
        if (!enuma_venus_is_ready() || enuma_venus_rx_paused()) {
            if (&enuma_venus_wait_rx) {
                enuma_venus_wait_rx(50u);
            } else {
                IOSleep(5u);
            }
            continue;
        }
        const uint32_t rx_gen = (&enuma_venus_rx_gen_snapshot) ? enuma_venus_rx_gen_snapshot() : 0u;
        uint32_t rlen = 0u;
        bool got_any = false;
        while (!enuma_venus_rx_paused() &&
               enuma_venus_read_msg(rx, sizeof(rx), &rlen) == 0) {
            got_any = true;
            if (rlen < 12u) continue;
            uint32_t mt = le32(rx + 4u);
            uint32_t sid = le32(rx + 8u);
            unsigned bcnt = 0u;
            void (*sink)(void *, const uint8_t *, uint32_t) = nullptr;
            void *ctx = nullptr;

            IOLockLock(g_media_lock);
            sink = g_sink;
            ctx = g_sink_ctx;
            if (mt == ENUMA_HFI_MSG_EVENT_NOTIFY && rlen >= 16u && le32(rx + 12u) == 1u) {
                uint32_t err_code = (rlen >= 20u) ? le32(rx + 16u) : 1u;
                enuma_venus_media_diag[9] = err_code;
                for (unsigned i = 0u; i < kMaxSessions; ++i) {
                    MediaSession &sess = g_sessions[i];
                    if (!sess.used) continue;
                    sess.ctrl_wait.err = err_code;
                    sess.ctrl_wait.done = true;
                    sess.wait_err = err_code;
                    sess.wait_done = true;
                    IOLockWakeup(g_media_lock, &sess.wait_done, false);
                    push_evt(batch, bcnt, MediaEvtError, sess.id, 0u);
                }
                IOLockUnlock(g_media_lock);
                deliver_events(batch, bcnt, sink, ctx);
                continue;
            }
            MediaSession *s = find_session_locked(sid);
            if (!s) {
                IOLockUnlock(g_media_lock);
                continue;
            }
            if (mt == ENUMA_HFI_MSG_SESSION_PROPERTY_INFO) {
                uint32_t cp = rlen < sizeof(s->prop_buf) ? rlen : static_cast<uint32_t>(sizeof(s->prop_buf));
                memcpy(s->prop_buf, rx, cp);
                s->prop_len = cp;
                s->prop_ready = true;
                IOLockWakeup(g_media_lock, &s->prop_ready, false);
            } else if (mt == s->wait_type && s->wait_type != 0u) {
                const uint32_t err_w = (rlen >= 16u) ? le32(rx + 12u) : 0u;
                if (enuma_venus_ctrl_complete(&s->ctrl_wait, mt, s->wait_gen, err_w)) {
                    s->wait_err = err_w;
                    s->wait_done = true;
                    IOLockWakeup(g_media_lock, &s->wait_done, false);
                }
            } else if (mt == ENUMA_HFI_MSG_SESSION_EBD && rlen >= 28u) {
                uint32_t err_w = le32(rx + 12u);
                uint32_t tag = le32(rx + 24u);
                enuma_venus_media_diag[1] = enuma_venus_media_diag[1] + 1u;
                if (err_w) enuma_venus_media_diag[9] = err_w;
                if (tag < kMaxInputs) {
                    s->in[tag].queued = false;
                    push_dqbuf(batch, bcnt, sid, TypeOutputMplane, tag, s->in[tag],
                               0u, err_w ? BufFlagError : 0u, 0ULL);
                }
            } else if (mt == ENUMA_HFI_MSG_SESSION_FBD) {
                struct enuma_hfi_fbd_info fi = {};
                if (enuma_venus_parse_fbd(rx, rlen, &fi) == 0) {
                    if (fi.error_type) enuma_venus_media_diag[9] = fi.error_type;
                    if (fi.stream_id == 0u) {
                        enuma_venus_media_diag[2] = enuma_venus_media_diag[2] + 1u;
                        if (fi.output_tag < kMaxDpbs) {
                            DpbSlot &d = s->dpb[fi.output_tag];
                            d.queued = false;
                            if (!s->closing && s->hfi_open && d.bmd && d.iova) {
                                uint8_t pkt[64];
                                size_t plen = 0u;
                                if (enuma_venus_encode_ftb_stream(pkt, sizeof(pkt), sid, 0u,
                                                                  d.iova, d.size, fi.output_tag, &plen) == 0 &&
                                    enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
                                    d.queued = true;
                                }
                            }
                        }
                    } else if (fi.output_tag < kMaxCaptures) {
                        enuma_venus_media_diag[3] = enuma_venus_media_diag[3] + 1u;
                        if (fi.filled_len > 0u) {
                            enuma_venus_media_diag[4] = enuma_venus_media_diag[4] + 1u;
                        }
                        ExtSlot &c = s->cap[fi.output_tag];
                        c.queued = false;
                        // Filter HFI_BUFFERFLAG_DATACORRUPT (0x00000008), DROP_FRAME (0x20000000),
                        // and non-EOS zero-byte FBD1 so VtHost always releases pendingFrames.
                        const bool bad_frame = enuma_venus_is_dropped_fbd1(fi.filled_len, fi.flags, fi.error_type);
                        uint32_t vflags = (bad_frame ? BufFlagError : 0u) |
                                          ((fi.flags & 1u) ? BufFlagLast : 0u);
                        push_dqbuf(batch, bcnt, sid, TypeCaptureMplane, fi.output_tag, c,
                                   fi.filled_len, vflags, fi.timestamp);
                        if ((fi.flags & 1u) && fi.filled_len == 0u) {
                            push_evt(batch, bcnt, MediaEvtEvent, sid, EventEos);
                        }
                    }
                }
            } else if (mt == ENUMA_HFI_MSG_EVENT_NOTIFY && rlen >= 16u) {
                uint32_t evt_id = le32(rx + 12u);
                if (evt_id == 0x1000001u || evt_id == 0x1000002u || evt_id == 0x1000003u) {
                    /* Extract updated frame size if firmware attached ENUMA_HFI_PROP_PARAM_FRAME_SIZE */
                    if (rlen >= 40u) {
                        for (uint32_t off = 20u; off + 16u <= rlen; off += 4u) {
                            if (le32(rx + off) == ENUMA_HFI_PROP_PARAM_FRAME_SIZE) {
                                uint32_t fw = le32(rx + off + 8u);
                                uint32_t fh = le32(rx + off + 12u);
                                if (fw >= 128u && fw <= 3840u && fh >= 128u && fh <= 2160u) {
                                    s->width = fw;
                                    s->height = fh;
                                }
                                break;
                            }
                        }
                    }
                    if (!s->reconf_pending && !s->closing) {
                        s->reconf_pending = true;
                        s->need_src_change = true;
                        thread_t th = THREAD_NULL;
                        if (kernel_thread_start(reconf_worker,
                                                reinterpret_cast<void *>(uintptr_t(sid)), &th) == KERN_SUCCESS && th) {
                            thread_deallocate(th);
                        } else {
                            s->reconf_pending = false;
                        }
                    }
                } else if (evt_id == 1u) {
                    enuma_venus_media_diag[9] = (rlen >= 20u) ? le32(rx + 16u) : 1u;
                    push_evt(batch, bcnt, MediaEvtError, sid, 0u);
                } else if (evt_id == 2u) {
                    uint32_t err_code = (rlen >= 20u) ? le32(rx + 16u) : 2u;
                    if (err_code != 0x1008u) { /* ignore benign UNSUPPORTED_PROPERTY warning */
                        enuma_venus_media_diag[9] = err_code;
                        push_evt(batch, bcnt, MediaEvtError, sid, 0u);
                    }
                }
            }
            IOLockUnlock(g_media_lock);
            deliver_events(batch, bcnt, sink, ctx);
        }
        if (!got_any) {
            bool any_active = false;
            IOLockLock(g_media_lock);
            for (unsigned i = 0; i < kMaxSessions; ++i) {
                /* Keep 5 ms watchdog active while SESSION_INIT or SESSION_STOP/END is in flight. */
                if (g_sessions[i].used) {
                    any_active = true;
                    break;
                }
            }
            IOLockUnlock(g_media_lock);
            if (&enuma_venus_wait_rx_since) {
                /* Wave 14 P2-8: Generation-checked event sleep (0 Hz idle; 5 ms active watchdog). */
                enuma_venus_wait_rx_since(rx_gen, any_active ? 5u : 0u);
            } else if (&enuma_venus_wait_rx) {
                enuma_venus_wait_rx(any_active ? 5u : 0u);
            } else {
                IOSleep(any_active ? 1u : 10u);
            }
        }
    }
}

static void ensure_rx_thread_locked(void)
{
    if (g_rx_started) return;
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(rx_dispatcher_thread, nullptr, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
        g_rx_started = true;
    }
}

static int start_hfi_session_locked(MediaSession *s)
{
    if (s->hfi_open) return 0;
    if (!enuma_venus_is_ready()) return 19;
    ensure_rx_thread_locked();
    enuma_venus_ensure_mvs0_on();
    uint8_t pkt[64];
    size_t plen = 0u;
    uint32_t err_w = 0u;
    int wrc = 0;
    if (enuma_venus_encode_session_init(pkt, sizeof(pkt), s->id,
                                        ENUMA_HFI_SESSION_TYPE_DEC, s->codec, &plen) != 0 ||
        enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) != 0) {
        enuma_venus_media_diag[12] = ((s->codec & 0xFFFFu) << 16) | 1u;
        enuma_venus_media_diag[13] = 0xFFFF0001u;
        return 5;
    }
    if (&enuma_venus_wake_rx) enuma_venus_wake_rx();
    if ((wrc = wait_sync_locked(s, ENUMA_HFI_MSG_SYS_SESSION_INIT_DONE, 1000u, &err_w)) != 0 || err_w != 0u) {
        enuma_venus_media_diag[12] = ((s->codec & 0xFFFFu) << 16) | 1u;
        enuma_venus_media_diag[13] = (wrc != 0) ? (0xFFFF0000u | static_cast<uint32_t>(-wrc)) : err_w;
        return 5;
    }
    s->hfi_open = true;
    update_capture_geom(s);
    venus_update_opp_for_sessions_locked();
    const bool decode_order = s->display_delay_en && (s->display_delay == 0);
    /* WORK_MODE_2 conflicts with OUTPUT_ORDER_DECODE on SM8250 Venus V6 (causes ~2s B-frame
     * stall + zeroed NV12 green frames). Default to golden work_mode=1 unless enuma-venus-wm2=1. */
    uint32_t wm2_en = 0u;
    PE_parse_boot_argn("enuma-venus-wm2", &wm2_en, sizeof(wm2_en));
    uint32_t work_mode = (!decode_order && wm2_en != 0u) ? 2u : 1u;
    uint32_t cap_cnt = s->cap_count ? s->cap_count : 8u;
    if (cap_cnt < 8u) cap_cnt = 8u;
    if (enuma_venus_encode_set_u32_prop(pkt, sizeof(pkt), s->id, ENUMA_HFI_PROP_PARAM_WORK_MODE, work_mode, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_u32_prop(pkt, sizeof(pkt), s->id, ENUMA_HFI_PROP_PARAM_WORK_ROUTE, 4u, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_u32_prop(pkt, sizeof(pkt), s->id,
                                        ENUMA_HFI_PROP_PARAM_VDEC_OUTPUT_ORDER,
                                        decode_order ? ENUMA_HFI_OUTPUT_ORDER_DECODE
                                                     : ENUMA_HFI_OUTPUT_ORDER_DISPLAY,
                                        &plen) == 0) {
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    }
    if (enuma_venus_encode_set_frame_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_INPUT, s->width, s->height, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_uncompressed_fmt(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, ENUMA_HFI_COLOR_FORMAT_NV12_UBWC, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_multistream(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, 0u, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_multistream(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT2, 1u, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_uncompressed_fmt(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT2, ENUMA_HFI_COLOR_FORMAT_NV12, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_plane_constraints(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT2, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_frame_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, s->width, s->height, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_frame_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT2, s->width, s->height, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_INPUT, s->in_count, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, cap_cnt, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_buf_count(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT2, cap_cnt, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_buf_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT, s->cap_sizeimage, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
    if (enuma_venus_encode_set_buf_size(pkt, sizeof(pkt), s->id, ENUMA_HFI_BUFFER_OUTPUT2, s->cap_sizeimage, &plen) == 0)
        (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));

    (void)alloc_intbufs_from_bufreq(s, false);
    enuma_venus_ensure_mvs0_on();

    wrc = 0;
    err_w = 0u;
    if (enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SESSION_LOAD_RESOURCES, s->id, &plen) != 0 ||
        enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) != 0 ||
        (wrc = wait_sync_locked(s, ENUMA_HFI_MSG_SESSION_LOAD_RES_DONE, 2000u, &err_w)) != 0 || err_w != 0u) {
        enuma_venus_media_diag[12] = ((s->codec & 0xFFFFu) << 16) | 2u;
        enuma_venus_media_diag[13] = (wrc != 0) ? (0xFFFF0000u | static_cast<uint32_t>(-wrc)) : err_w;
        return 5;
    }
    wrc = 0;
    err_w = 0u;
    if (enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SESSION_START, s->id, &plen) != 0 ||
        enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) != 0 ||
        (wrc = wait_sync_locked(s, ENUMA_HFI_MSG_SESSION_START_DONE, 1000u, &err_w)) != 0 || err_w != 0u) {
        enuma_venus_media_diag[12] = ((s->codec & 0xFFFFu) << 16) | 3u;
        enuma_venus_media_diag[13] = (wrc != 0) ? (0xFFFF0000u | static_cast<uint32_t>(-wrc)) : err_w;
        return 5;
    }
    return 0;
}

} // namespace

unsigned iris_media_devices(void)
{
    return IrisMediaDevices;
}

bool iris_media_is_up(unsigned device)
{
    return device == IrisMediaDecoder && enuma_venus_is_ready() != 0;
}

const char *iris_media_card(unsigned device)
{
    return (device == IrisMediaDecoder) ? "qcom-venus-sm8250-decoder" : "";
}

void iris_media_set_sink(unsigned device,
                         void (*sink)(void *context, const uint8_t *event, uint32_t size),
                         void *context)
{
    if (device != IrisMediaDecoder) return;
    ensure_lock();
    IOLockLock(g_media_lock);
    g_sink = sink;
    g_sink_ctx = context;
    ensure_rx_thread_locked();
    IOLockUnlock(g_media_lock);
}

int iris_media_open(unsigned device, uint32_t *session)
{
    if (device != IrisMediaDecoder || !session) return 22;
    if (!enuma_venus_is_ready()) return 19;
    ensure_lock();
    IOLockLock(g_media_lock);
    MediaSession *slot = nullptr;
    for (unsigned i = 0; i < kMaxSessions; ++i) {
        if (!g_sessions[i].used) { slot = &g_sessions[i]; break; }
    }
    if (!slot) {
        IOLockUnlock(g_media_lock);
        return 12;
    }
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    slot->id = g_next_sid++;
    slot->codec = ENUMA_HFI_VIDEO_CODEC_H264;
    slot->out_pixfmt = PixH264;
    slot->width = 320u;
    slot->height = 240u;
    slot->in_count = 4u;
    slot->cap_count = 8u;
    update_capture_geom(slot);
    ensure_rx_thread_locked();
    *session = slot->id;
    IOLockUnlock(g_media_lock);
    if (&enuma_venus_wake_rx) enuma_venus_wake_rx();
    return 0;
}

int iris_media_close(unsigned device, uint32_t session)
{
    if (device != IrisMediaDecoder) return 22;
    ensure_lock();
    IOLockLock(g_media_lock);
    MediaSession *s = find_session_locked(session);
    if (!s) {
        IOLockUnlock(g_media_lock);
        return 2;
    }
    s->closing = true;
    IOLockWakeup(g_media_lock, &s->wait_done, false);
    IOLockWakeup(g_media_lock, &s->prop_ready, false);
    int close_ack_rc = 0;
    if (s->hfi_open) {
        uint8_t pkt[32];
        size_t plen = 0u;
        if (enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SESSION_STOP, s->id, &plen) == 0) {
            if (enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
                if (&enuma_venus_wake_rx) enuma_venus_wake_rx();
                const int rc = wait_sync_locked(s, ENUMA_HFI_MSG_SESSION_STOP_DONE, 1000u, nullptr, true);
                if (rc != 0) close_ack_rc = rc;
            } else {
                close_ack_rc = -5;
            }
        }
        if (enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SESSION_RELEASE_RES, s->id, &plen) == 0) {
            if (enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
                if (&enuma_venus_wake_rx) enuma_venus_wake_rx();
                const int rc = wait_sync_locked(s, ENUMA_HFI_MSG_SESSION_REL_RES_DONE, 600u, nullptr, true);
                if (rc != 0 && close_ack_rc == 0) close_ack_rc = rc;
            } else if (close_ack_rc == 0) {
                close_ack_rc = -5;
            }
        }
        if (enuma_venus_encode_session_cmd(pkt, sizeof(pkt), ENUMA_HFI_CMD_SYS_SESSION_END, s->id, &plen) == 0) {
            if (enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
                if (&enuma_venus_wake_rx) enuma_venus_wake_rx();
                const int rc = wait_sync_locked(s, ENUMA_HFI_MSG_SYS_SESSION_END_DONE, 600u, nullptr, true);
                if (rc != 0 && close_ack_rc == 0) close_ack_rc = rc;
            } else if (close_ack_rc == 0) {
                close_ack_rc = -5;
            }
        }
    }
    uint32_t q_cnt = 0u;
    for (unsigned i = 0; i < kMaxInputs; ++i) {
        if (!unmap_ext_slot(s->in[i], close_ack_rc)) q_cnt++;
    }
    for (unsigned i = 0; i < kMaxCaptures; ++i) {
        if (!unmap_ext_slot(s->cap[i], close_ack_rc)) q_cnt++;
    }
    for (unsigned i = 0; i < kMaxDpbs; ++i) {
        if (!release_dpb_slot(s->dpb[i], close_ack_rc)) q_cnt++;
    }
    for (unsigned i = 0; i < s->int_count; ++i) {
        if (!release_int_buf(s->int_bufs[i], close_ack_rc)) q_cnt++;
    }
    int eos_unmap_rc = 0;
    if (s->eos_iova) eos_unmap_rc = enuma_venus_smmu_unmap(s->eos_iova, 4096u);
    if (enuma_venus_decide_release(ENUMA_VENUS_OWNER_HOST, close_ack_rc, eos_unmap_rc) == ENUMA_VENUS_OWNER_HOST) {
        if (s->eos_bmd) { s->eos_bmd->complete(kIODirectionInOut); s->eos_bmd->release(); }
    } else {
        q_cnt++;
    }
    if (q_cnt > 0u) {
        enuma_venus_media_diag[9] = 0xDEADBAFFu;
    }
    memset(s, 0, sizeof(*s));
    venus_update_opp_for_sessions_locked();
    IOLockUnlock(g_media_lock);
    return 0;
}

int iris_media_ioctl(unsigned device, uint32_t session, uint32_t code,
                     void *payload, uint32_t out, uint32_t in)
{
    (void)out; (void)in;
    if (device != IrisMediaDecoder) return 22;
    ensure_lock();
    IOLockLock(g_media_lock);
    MediaSession *s = find_session_locked(session);
    if (!s) {
        IOLockUnlock(g_media_lock);
        return 2;
    }

    int rc = 0;
    switch (code) {
    case IocEnumFramesizes: {
        auto *fs = static_cast<V4l2FrmSizeEnum *>(payload);
        if (!fs || fs->index > 0 || (fs->pixel_format != PixH264 && fs->pixel_format != PixHevc)) {
            rc = 22;
            break;
        }
        fs->type = FrmsizeStepwise;
        fs->stepwise.min_w = 128u;
        fs->stepwise.max_w = 3840u;
        fs->stepwise.step_w = 16u;
        fs->stepwise.min_h = 128u;
        fs->stepwise.max_h = 2160u;
        fs->stepwise.step_h = 16u;
        break;
    }
    case IocSFmt: {
        auto *fmt = static_cast<V4l2Format *>(payload);
        if (!fmt) { rc = 22; break; }
        if (fmt->type == TypeOutputMplane) {
            if (fmt->pixelformat != PixH264 && fmt->pixelformat != PixHevc) { rc = 22; break; }
            s->out_pixfmt = fmt->pixelformat;
            s->codec = (fmt->pixelformat == PixHevc) ? ENUMA_HFI_VIDEO_CODEC_HEVC : ENUMA_HFI_VIDEO_CODEC_H264;
            s->width = fmt->width ? fmt->width : 320u;
            s->height = fmt->height ? fmt->height : 240u;
            update_capture_geom(s);
            fmt->num_planes = 1;
            if (!fmt->planes[0].sizeimage) fmt->planes[0].sizeimage = kOutputBytes;
        } else if (fmt->type == TypeCaptureMplane) {
            update_capture_geom(s);
            fmt->pixelformat = PixNv12;
            fmt->num_planes = 1;
            fmt->width = s->width;
            fmt->height = s->cap_h_align;
            fmt->planes[0].bytesperline = s->cap_stride;
            fmt->planes[0].sizeimage = s->cap_sizeimage;
        } else {
            rc = 22;
        }
        break;
    }
    case IocGFmt: {
        auto *fmt = static_cast<V4l2Format *>(payload);
        if (!fmt) { rc = 22; break; }
        if (fmt->type == TypeCaptureMplane) {
            update_capture_geom(s);
            fmt->pixelformat = PixNv12;
            fmt->width = s->width;
            fmt->height = s->cap_h_align;
            fmt->num_planes = 1;
            fmt->planes[0].bytesperline = s->cap_stride;
            fmt->planes[0].sizeimage = s->cap_sizeimage;
        } else if (fmt->type == TypeOutputMplane) {
            fmt->pixelformat = s->out_pixfmt;
            fmt->width = s->width;
            fmt->height = s->height;
            fmt->num_planes = 1;
            fmt->planes[0].sizeimage = kOutputBytes;
        } else {
            rc = 22;
        }
        break;
    }
    case IocReqbufs: {
        auto *rb = static_cast<V4l2Reqbufs *>(payload);
        if (!rb) { rc = 22; break; }
        if (rb->type == TypeOutputMplane) {
            s->in_count = rb->count ? rb->count : 4u;
            if (s->in_count > kMaxInputs) s->in_count = kMaxInputs;
            rb->count = s->in_count;
        } else if (rb->type == TypeCaptureMplane) {
            s->cap_count = rb->count ? rb->count : 8u;
            if (s->cap_count > kMaxCaptures) s->cap_count = kMaxCaptures;
            rb->count = s->cap_count;
        }
        break;
    }
    case IocQuerybuf: {
        auto *vb = static_cast<V4l2Buffer *>(payload);
        if (!vb) { rc = 22; break; }
        vb->length = 1u;
        vb->memory = MemoryUserPtr;
        if (vb->type == TypeOutputMplane) {
            vb->plane.length = kOutputBytes;
        } else if (vb->type == TypeCaptureMplane) {
            update_capture_geom(s);
            const uint32_t opb_min = align_up(s->opb_req_size, 4096u);
            vb->plane.length = (opb_min > s->cap_sizeimage) ? opb_min : s->cap_sizeimage;
        } else {
            rc = 22;
        }
        break;
    }
    case IocSubscribeEvent:
        break;
    case IocSCtrl: {
        auto *ctrl = static_cast<V4l2Control *>(payload);
        if (!ctrl) { rc = 22; break; }
        if (ctrl->id == CidDecDisplayDelayEnable) {
            s->display_delay_en = (ctrl->value != 0);
        } else if (ctrl->id == CidDecDisplayDelay) {
            s->display_delay = ctrl->value;
        } else {
            rc = 22;
        }
        break;
    }
    case IocGCtrl: {
        auto *ctrl = static_cast<V4l2Control *>(payload);
        if (!ctrl) { rc = 22; break; }
        if (ctrl->id == CidMinBuffersForCapture) {
            int mc = s->opb_req_count ? static_cast<int>(s->opb_req_count) : 6;
            if (mc < 6) mc = 6;
            if (mc > 18) mc = 18;
            ctrl->value = mc;
        } else if (ctrl->id == CidDecDisplayDelay) {
            ctrl->value = s->display_delay;
        } else if (ctrl->id == CidDecDisplayDelayEnable) {
            ctrl->value = s->display_delay_en ? 1 : 0;
        } else {
            rc = 22;
        }
        break;
    }
    case IocStreamon: {
        uint32_t qtype = payload ? *static_cast<uint32_t *>(payload) : 0u;
        if (qtype == TypeOutputMplane) {
            rc = start_hfi_session_locked(s);
            if (rc == 0) s->out_streaming = true;
        } else if (qtype == TypeCaptureMplane) {
            if (s->reconf_ready && !s->reconf_done) {
                finish_capture_reconf_locked(s);
            }
            s->cap_streaming = true;
            uint8_t pkt[64];
            size_t plen = 0u;
            for (unsigned i = 0; i < kMaxCaptures; ++i) {
                if (s->cap[i].mapped && !s->cap[i].queued && s->hfi_open) {
                    if (enuma_venus_encode_ftb_stream(pkt, sizeof(pkt), s->id, 1u,
                                                      s->cap[i].iova, s->cap[i].length, i, &plen) == 0 &&
                        enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
                        s->cap[i].queued = true;
                        enuma_venus_media_diag[11] = enuma_venus_media_diag[11] + 1u;
                    }
                }
            }
        }
        break;
    }
    case IocStreamoff: {
        uint32_t qtype = payload ? *static_cast<uint32_t *>(payload) : 0u;
        if (qtype == TypeOutputMplane) s->out_streaming = false;
        else if (qtype == TypeCaptureMplane) {
            /* Keep capture buffers mapped until iris_media_close() completes SESSION_STOP_DONE. */
            s->cap_streaming = false;
        }
        break;
    }
    case IocDecoderCmd: {
        auto *cmd = static_cast<V4l2DecoderCmd *>(payload);
        if (!cmd) { rc = 22; break; }
        if (cmd->cmd == DecCmdStop && s->hfi_open) {
            if (!s->eos_iova) {
                (void)alloc_paged_buf(4096u, &s->eos_bmd, &s->eos_iova);
            }
            if (s->eos_iova) {
                uint8_t pkt[64];
                size_t plen = 0u;
                if (enuma_venus_encode_etb_ts(pkt, sizeof(pkt), s->id, s->eos_iova,
                                              4096u, 0u, 0xFFFFu, 0x01u, 0ULL, &plen) == 0) {
                    (void)enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen));
                }
            }
        } else if (cmd->cmd == DecCmdStart && s->hfi_open && s->cap_streaming) {
            queue_all_dpbs(s);
            uint8_t pkt[64];
            size_t plen = 0u;
            for (unsigned i = 0; i < kMaxCaptures; ++i) {
                if (s->cap[i].mapped && !s->cap[i].queued) {
                    if (enuma_venus_encode_ftb_stream(pkt, sizeof(pkt), s->id, 1u,
                                                      s->cap[i].iova, s->cap[i].length, i, &plen) == 0 &&
                        enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
                        s->cap[i].queued = true;
                        enuma_venus_media_diag[11] = enuma_venus_media_diag[11] + 1u;
                    }
                }
            }
        }
        break;
    }
    default:
        rc = 25;
        break;
    }
    IOLockUnlock(g_media_lock);
    return rc;
}

int iris_media_qbuf(unsigned device, uint32_t session, void *v4l2_buffer,
                    IOMemoryDescriptor *memory)
{
    if (device != IrisMediaDecoder || !v4l2_buffer || !memory) return 22;
    auto *vb = static_cast<V4l2Buffer *>(v4l2_buffer);
    ensure_lock();
    IOLockLock(g_media_lock);
    MediaSession *s = find_session_locked(session);
    if (!s || s->closing) {
        IOLockUnlock(g_media_lock);
        return 2;
    }
    if (!s->hfi_open) {
        IOLockUnlock(g_media_lock);
        return 19;
    }

    uint32_t len = vb->plane.length;
    if (len == 0u) {
        IOLockUnlock(g_media_lock);
        return 22;
    }

    if (vb->type == TypeOutputMplane) {
        if (vb->index >= kMaxInputs) { IOLockUnlock(g_media_lock); return 22; }
        ExtSlot &slot = s->in[vb->index];
        if (slot.memory != memory || !slot.mapped || slot.length != len) {
            if (slot.mapped && slot.queued) {
                IOLockUnlock(g_media_lock);
                return 16; /* EBUSY: firmware still owns this input IOVA */
            }
            const uint32_t aligned_len = align_up(len, 4096u);
            if (slot.mapped && slot.iova != 0u && align_up(slot.length, 4096u) == aligned_len) {
                if (memory->prepare(kIODirectionInOut) != kIOReturnSuccess) {
                    IOLockUnlock(g_media_lock);
                    return 14;
                }
                if (enuma_venus_smmu_remap_desc(slot.iova, memory, aligned_len) != 0) {
                    memory->complete(kIODirectionInOut);
                    IOLockUnlock(g_media_lock);
                    return 14;
                }
                IOMemoryDescriptor *old_mem = slot.memory;
                memory->retain();
                slot.memory = memory;
                slot.length = len;
                slot.user = vb->plane.m;
                if (old_mem) {
                    old_mem->complete(kIODirectionInOut);
                    old_mem->release();
                }
            } else {
                unmap_ext_slot(slot);
                if (memory->prepare(kIODirectionInOut) != kIOReturnSuccess) {
                    IOLockUnlock(g_media_lock);
                    return 14;
                }
                uint32_t iova = 0u;
                if (enuma_venus_smmu_map_desc(memory, aligned_len, &iova) != 0) {
                    memory->complete(kIODirectionInOut);
                    IOLockUnlock(g_media_lock);
                    return 14;
                }
                memory->retain();
                slot.memory = memory;
                slot.iova = iova;
                slot.length = len;
                slot.user = vb->plane.m;
                slot.mapped = true;
            }
        }
        memory->performOperation(kIOMemoryIncoherentIOFlush, 0, vb->plane.bytesused);
        uint8_t pkt[64];
        size_t plen = 0u;
        int rc = 0;
        if (enuma_venus_encode_etb_ts(pkt, sizeof(pkt), s->id, slot.iova, slot.length,
                                      vb->plane.bytesused, vb->index, 0x10u,
                                      static_cast<uint64_t>(vb->sec), &plen) == 0 &&
            enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
            slot.queued = true;
            enuma_venus_media_diag[10] = enuma_venus_media_diag[10] + 1u;
        } else {
            rc = 5;
        }
        IOLockUnlock(g_media_lock);
        return rc;
    } else if (vb->type == TypeCaptureMplane) {
        if (vb->index >= kMaxCaptures) { IOLockUnlock(g_media_lock); return 22; }
        ExtSlot &slot = s->cap[vb->index];
        if (slot.memory != memory || !slot.mapped || slot.length != len) {
            if (slot.mapped && slot.queued) {
                IOLockUnlock(g_media_lock);
                return 16; /* EBUSY: firmware still owns this capture IOVA */
            }
            const uint32_t aligned_len = align_up(len, 4096u);
            if (slot.mapped && slot.iova != 0u && align_up(slot.length, 4096u) == aligned_len) {
                if (memory->prepare(kIODirectionInOut) != kIOReturnSuccess) {
                    IOLockUnlock(g_media_lock);
                    return 14;
                }
                if (enuma_venus_smmu_remap_desc(slot.iova, memory, aligned_len) != 0) {
                    memory->complete(kIODirectionInOut);
                    IOLockUnlock(g_media_lock);
                    return 14;
                }
                IOMemoryDescriptor *old_mem = slot.memory;
                memory->retain();
                slot.memory = memory;
                slot.length = len;
                slot.user = vb->plane.m;
                if (old_mem) {
                    old_mem->complete(kIODirectionInOut);
                    old_mem->release();
                }
            } else {
                unmap_ext_slot(slot);
                if (memory->prepare(kIODirectionInOut) != kIOReturnSuccess) {
                    IOLockUnlock(g_media_lock);
                    return 14;
                }
                uint32_t iova = 0u;
                if (enuma_venus_smmu_map_desc(memory, aligned_len, &iova) != 0) {
                    memory->complete(kIODirectionInOut);
                    IOLockUnlock(g_media_lock);
                    return 14;
                }
                memory->retain();
                slot.memory = memory;
                slot.iova = iova;
                slot.length = len;
                slot.user = vb->plane.m;
                slot.mapped = true;
            }
            /* Only invalidate the 192 B zero-frame probe regions (full sync opt-in via enuma-venus-fullsync=1). */
            uint64_t y_bytes = static_cast<uint64_t>(s->cap_stride) * static_cast<uint64_t>(s->cap_h_align);
            if (enuma_venus_dcache_inv_probe_desc(memory, y_bytes, slot.length) != 0) {
                unmap_ext_slot(slot);
                IOLockUnlock(g_media_lock);
                return 14;
            }
        }
        int rc = 0;
        if (s->cap_streaming && !slot.queued) {
            uint8_t pkt[64];
            size_t plen = 0u;
            if (enuma_venus_encode_ftb_stream(pkt, sizeof(pkt), s->id, 1u, slot.iova,
                                              slot.length, vb->index, &plen) == 0 &&
                enuma_venus_send_cmd(pkt, static_cast<uint32_t>(plen)) == 0) {
                slot.queued = true;
                enuma_venus_media_diag[11] = enuma_venus_media_diag[11] + 1u;
            } else {
                rc = 5;
            }
        }
        IOLockUnlock(g_media_lock);
        return rc;
    }

    IOLockUnlock(g_media_lock);
    return 22;
}
