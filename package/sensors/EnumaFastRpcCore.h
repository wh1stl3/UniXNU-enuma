/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Copyright (c) 2026, UniXNU contributors. All rights reserved.
 *
 * Pure-C, allocation-free Qualcomm FastRPC SMQ v2 + Reverse Listener
 * (adsp_listener_next2 / remotectl / apps_std) protocol engine for enuma SLPI
 * sensorspd bring-up.
 *
 * Adapted from Denis0x00-UniXNU-j716f/package/sensors/J716fFastRpcCore.{h,c} @ bb3e147
 * and cross-checked against shinyquagsire23-UniXNU-pdx203/package/Pdx203Sensors.cpp @ 3983e71.
 * Wire layout verified against mainline Linux drivers/misc/fastrpc.c and
 * open-source hexagonrpcd 0.5.0. Host-testable under ASan/UBSan.
 */
#ifndef ENUMA_FASTRPC_CORE_H
#define ENUMA_FASTRPC_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- FastRPC SMQ v2 constants (drivers/misc/fastrpc.c) ---- */
#define ENUMA_FRPC_ALIGN                128u
#define ENUMA_FRPC_MAX_FDLIST           16u
#define ENUMA_FRPC_MAX_CRCLIST          64u
#define ENUMA_FRPC_MAX_ARGS             8u

#define ENUMA_FRPC_HANDLE_REMOTECTL     0u
#define ENUMA_FRPC_HANDLE_INIT          1u
#define ENUMA_FRPC_HANDLE_LISTENER      3u

#define ENUMA_FRPC_RMID_INIT_ATTACH     0u
#define ENUMA_FRPC_RMID_INIT_RELEASE    1u

#define ENUMA_FRPC_PD_ROOT              0u
#define ENUMA_FRPC_PD_USER              1u
#define ENUMA_FRPC_PD_SENSORS           2u

#define ENUMA_FRPC_LISTENER_INIT2       3u
#define ENUMA_FRPC_LISTENER_NEXT2       4u

#define ENUMA_FRPC_AEE_SUCCESS          0u
#define ENUMA_FRPC_AEE_EFAILED          1u
#define ENUMA_FRPC_AEE_ENOMEMORY        2u
#define ENUMA_FRPC_AEE_EUNSUPPORTED     5u
#define ENUMA_FRPC_AEE_EBADPARM         7u

#define ENUMA_FRPC_LOCAL_HANDLE_APPS_STD 1u

static inline uint32_t enuma_fr_rd32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static inline uint64_t enuma_fr_rd64(const uint8_t *p) {
    return (uint64_t)enuma_fr_rd32(p) | ((uint64_t)enuma_fr_rd32(p + 4) << 32);
}

static inline void enuma_fr_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void enuma_fr_wr64(uint8_t *p, uint64_t v) {
    enuma_fr_wr32(p, (uint32_t)(v & 0xFFFFFFFFu));
    enuma_fr_wr32(p + 4, (uint32_t)(v >> 32));
}

static inline uint32_t enuma_fr_align_up(uint32_t v, uint32_t a) {
    return (v + (a - 1u)) & ~(a - 1u);
}

/* Scalars bitmask helpers */
static inline uint32_t enuma_frpc_scalars(uint32_t method, uint32_t in_bufs, uint32_t out_bufs) {
    return ((method & 0x1Fu) << 24) | ((in_bufs & 0xFFu) << 16) | ((out_bufs & 0xFFu) << 8);
}

static inline uint32_t enuma_frpc_sc_method(uint32_t sc)  { return (sc >> 24) & 0x1Fu; }
static inline uint32_t enuma_frpc_sc_inbufs(uint32_t sc)  { return (sc >> 16) & 0xFFu; }
static inline uint32_t enuma_frpc_sc_outbufs(uint32_t sc) { return (sc >> 8)  & 0xFFu; }

/* GLINK wire structures (32 B request + 8 B size/addr = 40 B total, 16 B response) */
typedef struct {
    int32_t  client_id;
    int32_t  tid;
    uint64_t ctx;
    uint32_t handle;
    uint32_t sc;
    uint64_t addr;
    uint64_t size;
} EnumaFrpcMsg;

typedef struct {
    uint64_t ctx;
    int32_t  retval;
    uint32_t pad;
} EnumaFrpcRsp;

typedef struct {
    void    *ptr;
    uint32_t len;
} EnumaFrpcArg;

typedef struct {
    uint32_t in_count;
    uint32_t out_count;
    uint32_t total_count;
    uint32_t pkt_size;
    uint32_t aligned_size;
    uint32_t arg_off[ENUMA_FRPC_MAX_ARGS];
    uint32_t arg_len[ENUMA_FRPC_MAX_ARGS];
} EnumaFrpcLayout;

/* Pack a FastRPC SMQ v2 invoke request into a physically contiguous DMA buffer
 * (dma_va / dma_iova, where dma_iova already includes (sid << 32) if needed)
 * and fill the GLINK message header out_msg. Returns 0 or negative errno. */
static inline int enuma_frpc_pack_invoke(uint8_t *dma_va, uint64_t dma_iova, uint32_t dma_cap,
                                         int32_t client_id, int32_t tid, uint64_t ctx,
                                         uint32_t handle, uint32_t sc,
                                         const EnumaFrpcArg *args,
                                         EnumaFrpcLayout *out_layout,
                                         EnumaFrpcMsg *out_msg) {
    if (!dma_va || !out_layout || !out_msg) return -22;
    const uint32_t in_cnt = enuma_frpc_sc_inbufs(sc);
    const uint32_t out_cnt = enuma_frpc_sc_outbufs(sc);
    const uint32_t n = in_cnt + out_cnt;
    if (n > ENUMA_FRPC_MAX_ARGS || (n > 0u && !args)) return -22;

    memset(out_layout, 0, sizeof(*out_layout));
    out_layout->in_count = in_cnt;
    out_layout->out_count = out_cnt;
    out_layout->total_count = n;

    const uint32_t rpra_off  = 0u;
    const uint32_t list_off  = rpra_off + n * 16u;
    const uint32_t pages_off = list_off + n * 8u;
    const uint32_t metalen   = pages_off + n * 16u + ENUMA_FRPC_MAX_FDLIST * 8u
                             + ENUMA_FRPC_MAX_CRCLIST * 4u + 4u;

    uint32_t cur = enuma_fr_align_up(metalen, ENUMA_FRPC_ALIGN);
    for (uint32_t i = 0; i < n; ++i) {
        if (args[i].len > 0u) {
            cur = enuma_fr_align_up(cur, ENUMA_FRPC_ALIGN);
            out_layout->arg_off[i] = cur;
            out_layout->arg_len[i] = args[i].len;
            if (args[i].len > dma_cap || cur > dma_cap - args[i].len) return -12;
            cur += args[i].len;
        }
    }
    const uint32_t aligned_sz = enuma_fr_align_up(cur, 4096u);
    if (aligned_sz < cur || aligned_sz > dma_cap) return -12;

    memset(dma_va, 0, aligned_sz);
    out_layout->pkt_size = cur;
    out_layout->aligned_size = aligned_sz;

    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t len = args[i].len;
        uint8_t *rpra_p = dma_va + rpra_off + i * 16u;
        uint8_t *list_p = dma_va + list_off + i * 8u;
        uint8_t *page_p = dma_va + pages_off + i * 16u;

        enuma_fr_wr64(rpra_p + 8u, len);
        enuma_fr_wr32(list_p + 0u, len ? 1u : 0u);
        enuma_fr_wr32(list_p + 4u, i);

        if (len > 0u) {
            const uint32_t off = out_layout->arg_off[i];
            const uint64_t arg_iova = dma_iova + off;
            const uint64_t pg_start = arg_iova & ~4095ULL;
            const uint64_t pg_end   = (arg_iova + len - 1ULL) & ~4095ULL;
            const uint64_t pg_size  = (pg_end - pg_start) + 4096ULL;

            enuma_fr_wr64(rpra_p + 0u, arg_iova);
            enuma_fr_wr64(page_p + 0u, pg_start);
            enuma_fr_wr64(page_p + 8u, pg_size);

            if (i < in_cnt && args[i].ptr) {
                memcpy(dma_va + off, args[i].ptr, len);
            }
        }
    }

    out_msg->client_id = client_id;
    out_msg->tid       = tid;
    out_msg->ctx       = ctx;
    out_msg->handle    = handle;
    out_msg->sc        = sc;
    out_msg->addr      = dma_iova;
    out_msg->size      = aligned_sz;
    return 0;
}

/* Copy DSP-written output buffers back from dma_va into caller args[in..in+out-1]. */
static inline void enuma_frpc_unpack_outputs(const uint8_t *dma_va, const EnumaFrpcLayout *layout,
                                             const EnumaFrpcArg *args) {
    if (!dma_va || !layout || !args) return;
    for (uint32_t i = layout->in_count; i < layout->total_count; ++i) {
        if (layout->arg_len[i] > 0u && args[i].ptr) {
            memcpy(args[i].ptr, dma_va + layout->arg_off[i], layout->arg_len[i]);
        }
    }
}

/* Parse 12/16-byte FastRPC GLINK response frame. */
static inline int enuma_frpc_parse_rsp(const uint8_t *buf, uint32_t len, EnumaFrpcRsp *out) {
    if (!buf || !out || len < 12u) return -71;
    out->ctx    = enuma_fr_rd64(buf + 0u);
    out->retval = (int32_t)enuma_fr_rd32(buf + 8u);
    out->pad    = (len >= 16u) ? enuma_fr_rd32(buf + 12u) : 0u;
    return 0;
}

/* ---- Reverse listener (adsp_listener_next2) 8-byte aligned iobuffer codec ---- */
typedef struct {
    const uint8_t *ptr;
    uint32_t len;
} EnumaFrpcInBuf;

typedef struct {
    uint8_t *ptr;
    uint32_t len;
} EnumaFrpcOutBuf;

static inline int enuma_frpc_decode_inbufs(uint32_t n_inbufs, const uint8_t *wire, uint32_t wire_len,
                                           EnumaFrpcInBuf *out_bufs, uint32_t max_bufs) {
    if (n_inbufs > max_bufs) return -22;
    if (n_inbufs == 0u) return 0;
    if (!wire || !out_bufs) return -22;

    uint32_t pos = 0u;
    for (uint32_t i = 0; i < n_inbufs; ++i) {
        if (pos + 4u > wire_len) return -71;
        const uint32_t sz = enuma_fr_rd32(wire + pos);
        pos += 4u;
        if (sz > 0u) {
            const uint32_t rem = pos & 7u;
            if (rem) {
                const uint32_t pad = 8u - rem;
                if (pos > wire_len - pad) return -71;
                pos += pad;
            }
            if (sz > wire_len || pos > wire_len - sz) return -71;
            out_bufs[i].ptr = wire + pos;
            out_bufs[i].len = sz;
            pos += sz;
        } else {
            out_bufs[i].ptr = wire + pos;
            out_bufs[i].len = 0u;
        }
    }
    return 0;
}

static inline uint32_t enuma_frpc_encode_outbufs(uint32_t n_outbufs, const EnumaFrpcOutBuf *out_bufs,
                                                 uint8_t *dst, uint32_t dst_cap) {
    if (n_outbufs == 0u || !out_bufs || !dst) return 0u;

    uint32_t pos = 0u;
    for (uint32_t i = 0; i < n_outbufs; ++i) {
        if (pos + 4u > dst_cap) return 0u;
        const uint32_t sz = out_bufs[i].len;
        enuma_fr_wr32(dst + pos, sz);
        pos += 4u;
        if (sz > 0u) {
            const uint32_t rem = pos & 7u;
            if (rem) {
                const uint32_t pad = 8u - rem;
                if (pad > dst_cap - pos) return 0u;
                memset(dst + pos, 0, pad);
                pos += pad;
            }
            if (sz > dst_cap - pos) return 0u;
            if (out_bufs[i].ptr) memcpy(dst + pos, out_bufs[i].ptr, sz);
            else memset(dst + pos, 0, sz);
            pos += sz;
        }
    }
    return pos;
}

/* ---- Reverse RPC AppsStd filesystem callback interface ---- */
typedef struct {
    uint64_t size;
    uint32_t mode;
    uint64_t ino;
} EnumaFrpcStat;

typedef struct {
    void *ctx;
    int (*open_file)(void *ctx, const char *path, const char *mode);
    int (*close_file)(void *ctx, int fd);
    int (*read_file)(void *ctx, int fd, uint8_t *dst, uint32_t cap, uint32_t *out_read, int *out_eof);
    int (*write_file)(void *ctx, int fd, const uint8_t *src, uint32_t len, uint32_t *out_written);
    int (*seek_file)(void *ctx, int fd, int32_t offset, uint32_t whence);
    int (*tell_file)(void *ctx, int fd, int32_t *out_pos);
    int (*len_file)(void *ctx, int fd, uint64_t *out_len);
    int (*open_dir)(void *ctx, const char *path);
    int (*close_dir)(void *ctx, int dd);
    int (*read_dir)(void *ctx, int dd, char *out_name, uint32_t name_cap, uint32_t *out_ino, int *out_eof);
    int (*stat_path)(void *ctx, const char *path, EnumaFrpcStat *out_st);
    int (*remove_path)(void *ctx, const char *path);
    int (*trunc_file)(void *ctx, int fd, uint32_t length);
    int (*rename_path)(void *ctx, const char *old_path, const char *new_path);
    void (*log_call)(void *ctx, uint32_t handle, uint32_t method, uint32_t sc, const char *info, uint32_t aee_rc);
} EnumaAppsStdOps;

static inline int enuma_fr_cstr_valid(const EnumaFrpcInBuf *b) {
    return b && b->ptr && b->len > 0u && b->ptr[b->len - 1u] == '\0';
}

static inline uint32_t enuma_fr_pack_reply(uint8_t *out_wire, uint32_t cap,
                                           uint32_t n_out, const EnumaFrpcOutBuf *ob,
                                           uint32_t *out_wire_len) {
    if (n_out == 0u) {
        *out_wire_len = 0u;
        return ENUMA_FRPC_AEE_SUCCESS;
    }
    const uint32_t n = enuma_frpc_encode_outbufs(n_out, ob, out_wire, cap);
    if (n == 0u) {
        *out_wire_len = 0u;
        return ENUMA_FRPC_AEE_ENOMEMORY;
    }
    *out_wire_len = n;
    return ENUMA_FRPC_AEE_SUCCESS;
}

/* Dispatch one reverse-RPC request (handle, sc, in_wire) into out_wire.
 * Returns AEE error code to return to DSP via next2's ret_res; sets *out_wire_len. */
static inline uint32_t enuma_frpc_dispatch_reverse(const EnumaAppsStdOps *ops,
                                                   uint32_t handle, uint32_t sc,
                                                   const uint8_t *in_wire, uint32_t in_wire_len,
                                                   uint8_t *out_wire, uint32_t out_wire_cap,
                                                   uint32_t *out_wire_len) {
    if (!out_wire_len || !out_wire) return ENUMA_FRPC_AEE_EBADPARM;
    *out_wire_len = 0u;

    uint32_t method = enuma_frpc_sc_method(sc);
    const uint32_t n_in   = enuma_frpc_sc_inbufs(sc);
    const uint32_t n_out  = enuma_frpc_sc_outbufs(sc);
    EnumaFrpcInBuf ib[ENUMA_FRPC_MAX_ARGS];
    memset(ib, 0, sizeof(ib));
    if (n_in > ENUMA_FRPC_MAX_ARGS ||
        enuma_frpc_decode_inbufs(n_in, in_wire, in_wire_len, ib, ENUMA_FRPC_MAX_ARGS) != 0) {
        return ENUMA_FRPC_AEE_EBADPARM;
    }

    /* FastRPC scalars method is 5 bits (0..31); method == 31 carries u32 ext_method at ib[0][0..3] */
    if (handle == ENUMA_FRPC_LOCAL_HANDLE_APPS_STD && method == 31u) {
        if (n_in < 1u || ib[0].len < 4u) return ENUMA_FRPC_AEE_EBADPARM;
        method = enuma_fr_rd32(ib[0].ptr);
        ib[0].ptr += 4u;
        ib[0].len -= 4u;
    }

    /* ---- Handle 0: remotectl (open/close local interfaces) ---- */
    if (handle == ENUMA_FRPC_HANDLE_REMOTECTL) {
        if (method == 0u && n_in >= 2u && ib[0].len >= 8u && enuma_fr_cstr_valid(&ib[1])) {
            const char *name = (const char *)ib[1].ptr;
            const uint32_t dlerr_cap = enuma_fr_rd32(ib[0].ptr + 4u);
            uint32_t out_handle = 0u;
            uint32_t dl_ret = 0u;
            uint32_t rc = ENUMA_FRPC_AEE_SUCCESS;
            if (strcmp(name, "apps_std") == 0) {
                out_handle = ENUMA_FRPC_LOCAL_HANDLE_APPS_STD;
                dl_ret = 0u;
            } else {
                out_handle = 0u;
                dl_ret = (uint32_t)(-5);
                rc = (uint32_t)(-5);
            }
            if (ops && ops->log_call) ops->log_call(ops->ctx, handle, method, dlerr_cap, name, rc);
            if (n_out >= 2u) {
                const uint32_t hdr = (dlerr_cap > 0u) ? 24u : 20u;
                if (dlerr_cap > out_wire_cap || hdr > out_wire_cap - dlerr_cap) {
                    return ENUMA_FRPC_AEE_ENOMEMORY;
                }
                enuma_fr_wr32(out_wire + 0u,  8u);
                enuma_fr_wr32(out_wire + 4u,  0u);
                enuma_fr_wr32(out_wire + 8u,  out_handle);
                enuma_fr_wr32(out_wire + 12u, dl_ret);
                enuma_fr_wr32(out_wire + 16u, dlerr_cap);
                if (dlerr_cap > 0u) {
                    enuma_fr_wr32(out_wire + 20u, 0u);
                    memset(out_wire + 24u, 0, dlerr_cap);
                }
                *out_wire_len = hdr + dlerr_cap;
            }
            return rc;
        }
        if (method == 1u) {
            const uint32_t dlerr_cap = (n_in >= 1u && ib[0].len >= 8u)
                                           ? enuma_fr_rd32(ib[0].ptr + 4u)
                                           : ((n_in >= 1u && ib[0].len >= 4u) ? enuma_fr_rd32(ib[0].ptr) : 0u);
            if (n_out >= 2u) {
                if (dlerr_cap > out_wire_cap || 16u > out_wire_cap - dlerr_cap) {
                    return ENUMA_FRPC_AEE_ENOMEMORY;
                }
                enuma_fr_wr32(out_wire + 0u,  4u);
                enuma_fr_wr32(out_wire + 4u,  0u);
                enuma_fr_wr32(out_wire + 8u,  0u);
                enuma_fr_wr32(out_wire + 12u, dlerr_cap);
                if (dlerr_cap > 0u) memset(out_wire + 16u, 0, dlerr_cap);
                *out_wire_len = 16u + dlerr_cap;
            }
            return ENUMA_FRPC_AEE_SUCCESS;
        }
        return ENUMA_FRPC_AEE_EUNSUPPORTED;
    }

    /* ---- Handle 1: apps_std ---- */
    if (handle != ENUMA_FRPC_LOCAL_HANDLE_APPS_STD || !ops) {
        const char *tag = (n_in >= 2u && enuma_fr_cstr_valid(&ib[1])) ? (const char *)ib[1].ptr : "unknown_handle";
        if (ops && ops->log_call) ops->log_call(ops->ctx, handle, method, sc, tag, ENUMA_FRPC_AEE_EUNSUPPORTED);
        return ENUMA_FRPC_AEE_EUNSUPPORTED;
    }

    switch (method) {
    case 0u: { /* apps_std_fopen(path, mode -> fd) */
        if (n_in < 3u || !enuma_fr_cstr_valid(&ib[1]) || !enuma_fr_cstr_valid(&ib[2]) || !ops->open_file) {
            return ENUMA_FRPC_AEE_EBADPARM;
        }
        const char *path = (const char *)ib[1].ptr;
        const char *mode = (const char *)ib[2].ptr;
        const int fd = ops->open_file(ops->ctx, path, mode);
        const uint32_t rc = (fd >= 0) ? ENUMA_FRPC_AEE_SUCCESS : ENUMA_FRPC_AEE_EFAILED;
        if (ops->log_call) ops->log_call(ops->ctx, handle, method, sc, path, rc);
        if (rc != 0u) return rc;
        uint8_t out0[4];
        enuma_fr_wr32(out0, (uint32_t)fd);
        EnumaFrpcOutBuf ob[1] = { {out0, 4u} };
        return enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
    }
    case 19u: { /* apps_std_fopen_with_env(env, delim, name, mode -> fd) */
        if (n_in < 5u || !enuma_fr_cstr_valid(&ib[3]) || !enuma_fr_cstr_valid(&ib[4]) || !ops->open_file) {
            return ENUMA_FRPC_AEE_EBADPARM;
        }
        const char *name = (const char *)ib[3].ptr;
        const char *mode = (const char *)ib[4].ptr;
        const int fd = ops->open_file(ops->ctx, name, mode);
        const uint32_t rc = (fd >= 0) ? ENUMA_FRPC_AEE_SUCCESS : ENUMA_FRPC_AEE_EFAILED;
        if (ops->log_call) ops->log_call(ops->ctx, handle, method, sc, name, rc);
        if (rc != 0u) return rc;
        uint8_t out0[4];
        enuma_fr_wr32(out0, (uint32_t)fd);
        EnumaFrpcOutBuf ob[1] = { {out0, 4u} };
        return enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
    }
    case 2u: /* apps_std_fflush(fd) */
    case 23u: { /* apps_std_fsync(fd) */
        if (n_out > 0u) {
            uint8_t z[4] = {0};
            EnumaFrpcOutBuf ob[1] = { {z, 0u} };
            (void)enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
        }
        return ENUMA_FRPC_AEE_SUCCESS;
    }
    case 3u: { /* apps_std_fclose(fd) */
        if (n_in < 1u || ib[0].len < 4u || !ops->close_file) return ENUMA_FRPC_AEE_EBADPARM;
        const int fd = (int)enuma_fr_rd32(ib[0].ptr);
        return ops->close_file(ops->ctx, fd) == 0 ? ENUMA_FRPC_AEE_SUCCESS : ENUMA_FRPC_AEE_EFAILED;
    }
    case 4u: { /* apps_std_fread(fd, buf_size -> {written, is_eof}, data[buf_size]) */
        if (n_in < 1u || ib[0].len < 8u || !ops->read_file) return ENUMA_FRPC_AEE_EBADPARM;
        const int fd = (int)enuma_fr_rd32(ib[0].ptr + 0u);
        const uint32_t want = enuma_fr_rd32(ib[0].ptr + 4u);
        const uint32_t data_off = (want > 0u) ? 24u : 20u;
        if (want > out_wire_cap || data_off > out_wire_cap - want) return ENUMA_FRPC_AEE_ENOMEMORY;
        uint32_t got = 0u;
        int eof = 0;
        if (want > 0u) {
            if (ops->read_file(ops->ctx, fd, out_wire + data_off, want, &got, &eof) != 0) {
                return ENUMA_FRPC_AEE_EFAILED;
            }
            if (got < want) memset(out_wire + data_off + got, 0, want - got);
        } else {
            eof = 0;
        }
        enuma_fr_wr32(out_wire + 0u,  8u);
        enuma_fr_wr32(out_wire + 4u,  0u);
        enuma_fr_wr32(out_wire + 8u,  got);
        enuma_fr_wr32(out_wire + 12u, eof ? 1u : 0u);
        enuma_fr_wr32(out_wire + 16u, want);
        if (want > 0u) {
            enuma_fr_wr32(out_wire + 20u, 0u);
        }
        *out_wire_len = data_off + want;
        return ENUMA_FRPC_AEE_SUCCESS;
    }
    case 5u: { /* apps_std_fwrite(fd, data -> {written, is_eof}) */
        if (n_in < 2u || ib[0].len < 4u || !ops->write_file) return ENUMA_FRPC_AEE_EBADPARM;
        const int fd = (int)enuma_fr_rd32(ib[0].ptr + 0u);
        uint32_t wr = 0u;
        if (ops->write_file(ops->ctx, fd, ib[1].ptr, ib[1].len, &wr) != 0) {
            return ENUMA_FRPC_AEE_EFAILED;
        }
        uint8_t out0[8];
        enuma_fr_wr32(out0 + 0u, wr);
        enuma_fr_wr32(out0 + 4u, 0u);
        EnumaFrpcOutBuf ob[1] = { {out0, 8u} };
        return enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
    }
    case 8u: { /* apps_std_ftell(fd -> pos) */
        if (n_in < 1u || ib[0].len < 4u || !ops->tell_file) return ENUMA_FRPC_AEE_EBADPARM;
        const int fd = (int)enuma_fr_rd32(ib[0].ptr + 0u);
        int32_t pos = 0;
        if (ops->tell_file(ops->ctx, fd, &pos) != 0) return ENUMA_FRPC_AEE_EFAILED;
        uint8_t out0[4];
        enuma_fr_wr32(out0, (uint32_t)pos);
        EnumaFrpcOutBuf ob[1] = { {out0, 4u} };
        return enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
    }
    case 9u: { /* apps_std_fseek(fd, offset, whence) */
        if (n_in < 1u || ib[0].len < 12u || !ops->seek_file) return ENUMA_FRPC_AEE_EBADPARM;
        const int fd = (int)enuma_fr_rd32(ib[0].ptr + 0u);
        const int32_t off = (int32_t)enuma_fr_rd32(ib[0].ptr + 4u);
        const uint32_t whence = enuma_fr_rd32(ib[0].ptr + 8u);
        return ops->seek_file(ops->ctx, fd, off, whence) == 0
                   ? ENUMA_FRPC_AEE_SUCCESS
                   : ENUMA_FRPC_AEE_EFAILED;
    }
    case 12u: { /* apps_std_flen(fd -> u64 len) */
        if (n_in < 1u || ib[0].len < 4u || !ops->len_file) return ENUMA_FRPC_AEE_EBADPARM;
        const int fd = (int)enuma_fr_rd32(ib[0].ptr + 0u);
        uint64_t flen = 0ULL;
        if (ops->len_file(ops->ctx, fd, &flen) != 0) return ENUMA_FRPC_AEE_EFAILED;
        uint8_t out0[8];
        enuma_fr_wr64(out0, flen);
        EnumaFrpcOutBuf ob[1] = { {out0, 8u} };
        return enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
    }
    case 22u: { /* apps_std_fileExists(path -> u32 exists) */
        if (n_in < 2u || !enuma_fr_cstr_valid(&ib[1]) || !ops->stat_path) return ENUMA_FRPC_AEE_EBADPARM;
        const char *path = (const char *)ib[1].ptr;
        EnumaFrpcStat st = {0, 0, 0};
        const uint8_t exists = (ops->stat_path(ops->ctx, path, &st) == 0) ? 1u : 0u;
        if (ops->log_call) ops->log_call(ops->ctx, handle, method, sc, path, ENUMA_FRPC_AEE_SUCCESS);
        if (n_out > 0u) {
            uint8_t out0[4] = {exists, 0u, 0u, 0u};
            EnumaFrpcOutBuf ob[1] = { {out0, 4u} };
            return enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
        }
        return ENUMA_FRPC_AEE_SUCCESS;
    }
    case 24u: /* hexagonrpcd apps_std_fremove */
    case 25u: {
        if (n_in < 2u || !enuma_fr_cstr_valid(&ib[1])) return ENUMA_FRPC_AEE_EBADPARM;
        const char *path = (const char *)ib[1].ptr;
        if (ops->log_call) ops->log_call(ops->ctx, handle, method, sc, path, 0u);
        if (ops->remove_path) (void)ops->remove_path(ops->ctx, path);
        return ENUMA_FRPC_AEE_SUCCESS;
    }
    case 26u: { /* apps_std_opendir(path -> u64 dir) */
        if (n_in < 2u || !enuma_fr_cstr_valid(&ib[1]) || !ops->open_dir) return ENUMA_FRPC_AEE_EBADPARM;
        const char *path = (const char *)ib[1].ptr;
        const int dd = ops->open_dir(ops->ctx, path);
        const uint32_t rc = (dd >= 0) ? ENUMA_FRPC_AEE_SUCCESS : ENUMA_FRPC_AEE_EFAILED;
        if (ops->log_call) ops->log_call(ops->ctx, handle, method, sc, path, rc);
        if (rc != 0u) return rc;
        uint8_t out0[8];
        enuma_fr_wr64(out0, (uint64_t)(uint32_t)dd);
        EnumaFrpcOutBuf ob[1] = { {out0, 8u} };
        return enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
    }
    case 27u: { /* apps_std_closedir(u64 dir) */
        if (n_in < 1u || ib[0].len < 8u || !ops->close_dir) return ENUMA_FRPC_AEE_EBADPARM;
        const int dd = (int)(uint32_t)enuma_fr_rd64(ib[0].ptr);
        return ops->close_dir(ops->ctx, dd) == 0 ? ENUMA_FRPC_AEE_SUCCESS : ENUMA_FRPC_AEE_EFAILED;
    }
    case 28u: { /* apps_std_readdir(u64 dir -> {u32 ino, char name[255], u32 is_eof}) = 264 B */
        if (n_in < 1u || ib[0].len < 8u || !ops->read_dir) return ENUMA_FRPC_AEE_EBADPARM;
        const int dd = (int)(uint32_t)enuma_fr_rd64(ib[0].ptr);
        uint8_t out0[264];
        memset(out0, 0, sizeof(out0));
        uint32_t ino = 0u;
        int eof = 1;
        if (ops->read_dir(ops->ctx, dd, (char *)(out0 + 4u), 255u, &ino, &eof) != 0) {
            return ENUMA_FRPC_AEE_EFAILED;
        }
        enuma_fr_wr32(out0 + 0u, ino);
        enuma_fr_wr32(out0 + 260u, eof ? 1u : 0u);
        EnumaFrpcOutBuf ob[1] = { {out0, 264u} };
        return enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
    }
    case 29u: { /* apps_std_mkdir(path, mode) */
        if (n_in < 2u || !enuma_fr_cstr_valid(&ib[1])) return ENUMA_FRPC_AEE_EBADPARM;
        const char *path = (const char *)ib[1].ptr;
        if (ops->log_call) ops->log_call(ops->ctx, handle, method, sc, path, ENUMA_FRPC_AEE_SUCCESS);
        return ENUMA_FRPC_AEE_SUCCESS;
    }
    case 31u: { /* apps_std_stat(path -> 96-byte apps_std_STAT) */
        if (n_in < 2u || !enuma_fr_cstr_valid(&ib[1]) || !ops->stat_path) return ENUMA_FRPC_AEE_EBADPARM;
        const char *path = (const char *)ib[1].ptr;
        EnumaFrpcStat st = {0, 0, 0};
        const int r = ops->stat_path(ops->ctx, path, &st);
        const uint32_t rc = (r == 0) ? ENUMA_FRPC_AEE_SUCCESS : ENUMA_FRPC_AEE_EFAILED;
        if (ops->log_call) ops->log_call(ops->ctx, handle, method, sc, path, rc);
        if (rc != 0u) return rc;
        uint8_t out0[96];
        memset(out0, 0, sizeof(out0));
        enuma_fr_wr64(out0 + 0u,  0ULL);    /* tsz */
        enuma_fr_wr64(out0 + 8u,  1ULL);    /* dev */
        enuma_fr_wr64(out0 + 16u, st.ino);  /* ino */
        enuma_fr_wr32(out0 + 24u, st.mode); /* mode */
        enuma_fr_wr32(out0 + 28u, 1u);      /* nlink */
        enuma_fr_wr64(out0 + 32u, 0ULL);    /* rdev */
        enuma_fr_wr64(out0 + 40u, st.size); /* size */
        EnumaFrpcOutBuf ob[1] = { {out0, 96u} };
        return enuma_fr_pack_reply(out_wire, out_wire_cap, 1u, ob, out_wire_len);
    }
    case 32u: { /* apps_std_ftrunc(fd, length) */
        if (n_in < 1u || ib[0].len < 8u || !ops->trunc_file) return ENUMA_FRPC_AEE_EBADPARM;
        const int fd = (int)enuma_fr_rd32(ib[0].ptr + 0u);
        const uint32_t len = enuma_fr_rd32(ib[0].ptr + 4u);
        const int trc = ops->trunc_file(ops->ctx, fd, len);
        return (trc == 0) ? ENUMA_FRPC_AEE_SUCCESS : ENUMA_FRPC_AEE_EFAILED;
    }
    case 33u: { /* apps_std_frename(old, new) */
        if (n_in < 3u || !enuma_fr_cstr_valid(&ib[1]) || !enuma_fr_cstr_valid(&ib[2])) {
            return ENUMA_FRPC_AEE_EBADPARM;
        }
        if (ops->log_call) ops->log_call(ops->ctx, handle, method, sc, (const char *)ib[1].ptr, 0u);
        if (ops->rename_path) {
            (void)ops->rename_path(ops->ctx, (const char *)ib[1].ptr, (const char *)ib[2].ptr);
        }
        return ENUMA_FRPC_AEE_SUCCESS;
    }
    default:
        if (ops->log_call) {
            ops->log_call(ops->ctx, handle, method, sc, "unhandled_method", ENUMA_FRPC_AEE_EUNSUPPORTED);
        }
        return ENUMA_FRPC_AEE_EUNSUPPORTED;
    }
}

#define ENUMA_FRPC_DMA_SLOTS            4u
#define ENUMA_FRPC_DMA_SLOT_BYTES       (32u * 1024u)
#define ENUMA_FRPC_QUARANTINE_MS        5000u

/* 4 x 32 KiB FastRPC DMA slot pool with timeout quarantine to prevent late remote writes
 * from corrupting a reused invoke buffer after -110 timeout. */
typedef struct {
    uint64_t ctx[ENUMA_FRPC_DMA_SLOTS];
    uint32_t quarantine_until_ms[ENUMA_FRPC_DMA_SLOTS];
    uint8_t  state[ENUMA_FRPC_DMA_SLOTS]; /* 0=free, 1=in_flight, 2=quarantined */
} EnumaFrpcSlotPool;

static inline int enuma_frpc_slot_acquire(EnumaFrpcSlotPool *pool, uint32_t now_ms, uint64_t ctx) {
    if (!pool) return -22;
    /* First reclaim any quarantined slot whose cooldown has expired. */
    for (uint32_t i = 0u; i < ENUMA_FRPC_DMA_SLOTS; ++i) {
        if (pool->state[i] == 2u && (int32_t)(now_ms - pool->quarantine_until_ms[i]) >= 0) {
            pool->state[i] = 0u;
            pool->ctx[i] = 0ULL;
        }
    }
    for (uint32_t i = 0u; i < ENUMA_FRPC_DMA_SLOTS; ++i) {
        if (pool->state[i] == 0u) {
            pool->state[i] = 1u;
            pool->ctx[i] = ctx;
            pool->quarantine_until_ms[i] = 0u;
            return (int)i;
        }
    }
    return -16; /* EBUSY: all slots in-flight or quarantined */
}

static inline void enuma_frpc_slot_release(EnumaFrpcSlotPool *pool, int slot) {
    if (!pool || slot < 0 || (uint32_t)slot >= ENUMA_FRPC_DMA_SLOTS) return;
    pool->state[slot] = 0u;
    pool->ctx[slot] = 0ULL;
    pool->quarantine_until_ms[slot] = 0u;
}

static inline void enuma_frpc_slot_quarantine(EnumaFrpcSlotPool *pool, int slot, uint32_t now_ms) {
    if (!pool || slot < 0 || (uint32_t)slot >= ENUMA_FRPC_DMA_SLOTS) return;
    pool->state[slot] = 2u;
    pool->quarantine_until_ms[slot] = now_ms + ENUMA_FRPC_QUARANTINE_MS;
}

static inline int enuma_frpc_slot_reclaim_ctx(EnumaFrpcSlotPool *pool, uint64_t ctx) {
    if (!pool) return 0;
    for (uint32_t i = 0u; i < ENUMA_FRPC_DMA_SLOTS; ++i) {
        if (pool->state[i] == 2u && pool->ctx[i] == ctx) {
            pool->state[i] = 0u;
            pool->ctx[i] = 0ULL;
            pool->quarantine_until_ms[i] = 0u;
            return 1;
        }
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_FASTRPC_CORE_H */
