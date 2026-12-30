/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Copyright (c) 2026, UniXNU contributors. All rights reserved.
 *
 * Host ASan/UBSan unit tests for enuma Stage 3 pure-C sensor headers:
 *   - EnumaSlpiBoard.h
 *   - EnumaSensorsPack.h (synthetic + real .cache/firmware/slpi/sensors.pack)
 *   - EnumaFastRpcCore.h (SMQ v2 128B framing + adsp_listener_next2 roundtrip)
 *   - EnumaQrtrCore.h    (QRTR v1 + QMI + SEE Protobuf + EnumaOrientFilter)
 */
#include "EnumaFastRpcCore.h"
#include "EnumaQrtrCore.h"
#include "EnumaSensorsPack.h"
#include "EnumaSlpiBoard.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* ==================== 1. Board constants sanity ==================== */

static void test_board_constants(void) {
    assert(ENUMA_SLPI_PIL_PHYS == 0x88C00000ULL);
    assert(ENUMA_SLPI_PIL_SIZE == 0x02F00000ULL);
    assert(ENUMA_SLPI_PAS_ID == 12u);
    assert(ENUMA_SLPI_REMOTE_PID == 3u);
    assert(ENUMA_SLPI_SMEM_ITEM_CRASH == 424u);
    assert(ENUMA_SLPI_SMEM_ITEM_SMP2P_OUT == 430u);
    assert(ENUMA_SLPI_SMEM_ITEM_SMP2P_IN == 481u);
    assert(ENUMA_SLPI_SMMU_SID_CB13 == 0x0541u);
    assert(ENUMA_SLPI_SMMU_SID_CB14 == 0x0542u);
    assert(ENUMA_SLPI_SMMU_SID_CB15 == 0x0543u);
    assert(ENUMA_QMI_SVC_SNS_CLIENT == 400u);
}

/* ==================== 2. SNSPACK1 pack reader tests ==================== */

static size_t build_synthetic_pack(uint8_t *buf, size_t cap) {
    static const char p0[] = "/sys/devices/soc0/soc_id";
    static const char d0[] = "356\n";
    static const char p1[] = "/vendor/etc/sensors/sns_reg_config";
    static const char d1[] = "version=4\n";
    const size_t need = 12u
                      + 6u + (sizeof(p0) - 1u) + (sizeof(d0) - 1u)
                      + 6u + (sizeof(p1) - 1u) + (sizeof(d1) - 1u);
    assert(cap >= need);

    memcpy(buf, "SNSPACK1", 8u);
    wr32(buf + 8u, 2u);
    size_t at = 12u;

    wr16(buf + at, (uint16_t)(sizeof(p0) - 1u));
    wr32(buf + at + 2u, (uint32_t)(sizeof(d0) - 1u));
    at += 6u;
    memcpy(buf + at, p0, sizeof(p0) - 1u); at += sizeof(p0) - 1u;
    memcpy(buf + at, d0, sizeof(d0) - 1u); at += sizeof(d0) - 1u;

    wr16(buf + at, (uint16_t)(sizeof(p1) - 1u));
    wr32(buf + at + 2u, (uint32_t)(sizeof(d1) - 1u));
    at += 6u;
    memcpy(buf + at, p1, sizeof(p1) - 1u); at += sizeof(p1) - 1u;
    memcpy(buf + at, d1, sizeof(d1) - 1u); at += sizeof(d1) - 1u;
    return at;
}

static void test_snspack_synthetic_and_bounds(void) {
    uint8_t raw[256];
    const size_t len = build_synthetic_pack(raw, sizeof(raw));

    EnumaSnsPack pack;
    assert(enuma_snspack_init(&pack, raw, len) == 0);
    assert(pack.count == 2u);

    const uint8_t *data = NULL;
    uint32_t sz = 0u;
    assert(enuma_snspack_find(&pack, "/sys/devices/soc0/soc_id", &data, &sz) == 0);
    assert(sz == 4u && memcmp(data, "356\n", 4u) == 0);
    assert(enuma_snspack_find(&pack, "/vendor/etc/sensors/sns_reg_config", &data, &sz) == 0);
    assert(sz == 10u && memcmp(data, "version=4\n", 10u) == 0);
    assert(enuma_snspack_find(&pack, "/vendor/etc/sensors/missing", &data, &sz) == -2);

    assert(enuma_snspack_is_dir(&pack, "/") == 1);
    assert(enuma_snspack_is_dir(&pack, "/vendor/etc/sensors") == 1);
    assert(enuma_snspack_is_dir(&pack, "/vendor/etc/sensors/sns_reg_config") == 0);
    assert(enuma_snspack_is_dir(&pack, "/nonexistent") == 0);

    EnumaSnsPackEntry ent;
    assert(enuma_snspack_entry_at(&pack, 1u, &ent) == 0);
    assert(ent.path_len == 34u && ent.size == 10u);
    assert(enuma_snspack_entry_at(&pack, 2u, &ent) < 0);

    /* Canonicalization + Android -> SNSPACK1 path aliases */
    char cpath[256];
    assert(enuma_snspack_canonicalize("/vendor/etc/sensors", "../sensors//./sns_reg_config",
                                      cpath, sizeof(cpath)) > 0u);
    assert(strcmp(cpath, "/vendor/etc/sensors/sns_reg_config") == 0);
    assert(enuma_snspack_canonicalize("/", "/system/vendor/etc/sensors/config/tcs3701.json",
                                      cpath, sizeof(cpath)) > 0u);
    assert(strcmp(cpath, "/vendor/etc/sensors/config/tcs3701.json") == 0);
    assert(enuma_snspack_canonicalize("/", "/mnt/vendor/persist/sensors/registry/sns_reg_version",
                                      cpath, sizeof(cpath)) > 0u);
    assert(strcmp(cpath, "/persist/sensors/registry/sns_reg_version") == 0);

    /* Negative bounds & corruption checks */
    uint8_t bad[256];
    memcpy(bad, raw, len);
    bad[0] = 'X'; /* bad magic */
    assert(enuma_snspack_init(&pack, bad, len) < 0);

    memcpy(bad, raw, len);
    wr32(bad + 8u, 0u); /* zero count */
    assert(enuma_snspack_init(&pack, bad, len) < 0);

    memcpy(bad, raw, len);
    wr32(bad + 8u, 9999u); /* count > max */
    assert(enuma_snspack_init(&pack, bad, len) < 0);

    assert(enuma_snspack_init(&pack, raw, len - 1u) < 0); /* truncated */
    assert(enuma_snspack_init(&pack, raw, 8u) < 0);       /* short header */

    memcpy(bad, raw, len);
    wr32(bad + 14u, 0xFFFFFF00u); /* huge data_len overflow check */
    assert(enuma_snspack_init(&pack, bad, len) < 0);

    memcpy(bad, raw, len);
    bad[18] = 'x'; /* path does not start with '/' */
    assert(enuma_snspack_init(&pack, bad, len) < 0);
}

static void test_snspack_real_blob(const char *pack_path) {
    FILE *fp = fopen(pack_path, "rb");
    if (!fp) {
        printf("  [skip real pack: %s not found]\n", pack_path);
        return;
    }
    assert(fseek(fp, 0, SEEK_END) == 0);
    long fsz = ftell(fp);
    assert(fsz > 12 && fsz < 16 * 1024 * 1024);
    rewind(fp);
    uint8_t *blob = (uint8_t *)malloc((size_t)fsz);
    assert(blob != NULL);
    assert(fread(blob, 1u, (size_t)fsz, fp) == (size_t)fsz);
    fclose(fp);

    EnumaSnsPack pack;
    assert(enuma_snspack_init(&pack, blob, (size_t)fsz) == 0);
    assert(pack.count == 49u);

    const uint8_t *data = NULL;
    uint32_t sz = 0u;
    assert(enuma_snspack_find(&pack, "/sys/devices/soc0/soc_id", &data, &sz) == 0);
    assert(sz == 4u && memcmp(data, "356\n", 4u) == 0);

    assert(enuma_snspack_find(&pack, "/vendor/etc/sensors/sns_reg_config", &data, &sz) == 0);
    assert(sz > 100u);

    assert(enuma_snspack_find(&pack, "/vendor/etc/sensors/config/sm8250_lsm6dso_0.json", &data, &sz) == 0);
    assert(sz > 1000u);

    assert(enuma_snspack_find(&pack, "/vendor/etc/sensors/config/sm8250_tcs3701.json", &data, &sz) == 0);
    assert(sz > 1000u);

    assert(enuma_snspack_find(&pack, "/persist/sensors/registry/sns_reg_version", &data, &sz) == 0);
    assert(sz == 11u);

    assert(enuma_snspack_find(&pack, "/vendor/etc/sensors/config/nonexistent.json", &data, &sz) == -2);
    printf("  [verified real sensors.pack: %u entries, %ld bytes]\n", pack.count, fsz);
    free(blob);
}

/* ==================== 3. FastRPC SMQ v2 + reverse listener ==================== */

typedef struct {
    EnumaSnsPack pack;
    int open_fd;
    uint32_t pos;
    const uint8_t *file_ptr;
    uint32_t file_len;
    int opened;
    int closed;
    uint32_t dir_idx;
    int dir_open;
    int truncated_fd;
    uint32_t truncated_len;
    char renamed_old[64];
    char renamed_new[64];
} PackVfs;

static int vfs_open(void *ctx, const char *path, const char *mode) {
    PackVfs *v = (PackVfs *)ctx;
    (void)mode;
    char canon[256];
    if (!enuma_snspack_canonicalize("/vendor/etc/sensors", path, canon, sizeof(canon))) return -2;
    const uint8_t *data = NULL;
    uint32_t sz = 0u;
    if (enuma_snspack_find(&v->pack, canon, &data, &sz) != 0) return -2;
    v->open_fd = 3;
    v->pos = 0u;
    v->file_ptr = data;
    v->file_len = sz;
    v->opened++;
    return 3;
}

static int vfs_close(void *ctx, int fd) {
    PackVfs *v = (PackVfs *)ctx;
    if (fd != 3 || v->open_fd != 3) return -9;
    v->open_fd = 0;
    v->closed++;
    return 0;
}

static int vfs_read(void *ctx, int fd, uint8_t *dst, uint32_t cap, uint32_t *out_read, int *out_eof) {
    PackVfs *v = (PackVfs *)ctx;
    if (fd != 3 || v->open_fd != 3) return -9;
    const uint32_t rem = (v->pos < v->file_len) ? (v->file_len - v->pos) : 0u;
    const uint32_t take = (rem < cap) ? rem : cap;
    if (take > 0u) memcpy(dst, v->file_ptr + v->pos, take);
    v->pos += take;
    *out_read = take;
    *out_eof = (v->pos >= v->file_len) ? 1 : 0;
    return 0;
}

static int vfs_seek(void *ctx, int fd, int32_t offset, uint32_t whence) {
    PackVfs *v = (PackVfs *)ctx;
    if (fd != 3 || v->open_fd != 3) return -9;
    int64_t base = (whence == 0u) ? 0 : (whence == 1u) ? (int64_t)v->pos : (int64_t)v->file_len;
    int64_t np = base + offset;
    if (np < 0) return -22;
    v->pos = (uint32_t)np;
    return 0;
}

static int vfs_tell(void *ctx, int fd, int32_t *out_pos) {
    PackVfs *v = (PackVfs *)ctx;
    if (fd != 3 || v->open_fd != 3) return -9;
    *out_pos = (int32_t)v->pos;
    return 0;
}

static int vfs_len(void *ctx, int fd, uint64_t *out_len) {
    PackVfs *v = (PackVfs *)ctx;
    if (fd != 3 || v->open_fd != 3) return -9;
    *out_len = v->file_len;
    return 0;
}

static int vfs_stat(void *ctx, const char *path, EnumaFrpcStat *out_st) {
    PackVfs *v = (PackVfs *)ctx;
    char canon[256];
    if (!enuma_snspack_canonicalize("/vendor/etc/sensors", path, canon, sizeof(canon))) return -2;
    const uint8_t *data = NULL;
    uint32_t sz = 0u;
    if (enuma_snspack_find(&v->pack, canon, &data, &sz) == 0) {
        out_st->size = sz;
        out_st->mode = 0100644u;
        out_st->ino = 10u;
        return 0;
    }
    if (enuma_snspack_is_dir(&v->pack, canon)) {
        out_st->size = 0u;
        out_st->mode = 0040755u;
        out_st->ino = 2u;
        return 0;
    }
    return -2;
}

static int vfs_trunc(void *ctx, int fd, uint32_t length) {
    PackVfs *v = (PackVfs *)ctx;
    if (fd != 3 || v->open_fd != 3) return -9;
    v->truncated_fd = fd;
    v->truncated_len = length;
    return 0;
}

static int vfs_rename(void *ctx, const char *old_path, const char *new_path) {
    PackVfs *v = (PackVfs *)ctx;
    snprintf(v->renamed_old, sizeof(v->renamed_old), "%s", old_path);
    snprintf(v->renamed_new, sizeof(v->renamed_new), "%s", new_path);
    return 0;
}

static int vfs_opendir(void *ctx, const char *path) {
    PackVfs *v = (PackVfs *)ctx;
    if (!enuma_snspack_is_dir(&v->pack, path)) return -2;
    v->dir_open = 1;
    v->dir_idx = 0u;
    return 7;
}

static int vfs_closedir(void *ctx, int dd) {
    PackVfs *v = (PackVfs *)ctx;
    if (dd != 7 || !v->dir_open) return -9;
    v->dir_open = 0;
    return 0;
}

static int vfs_readdir(void *ctx, int dd, char *out_name, uint32_t name_cap, uint32_t *out_ino, int *out_eof) {
    PackVfs *v = (PackVfs *)ctx;
    if (dd != 7 || !v->dir_open) return -9;
    if (v->dir_idx >= v->pack.count) {
        out_name[0] = '\0';
        *out_ino = 0u;
        *out_eof = 1;
        return 0;
    }
    EnumaSnsPackEntry ent;
    assert(enuma_snspack_entry_at(&v->pack, v->dir_idx++, &ent) == 0);
    const size_t n = (ent.path_len < name_cap - 1u) ? ent.path_len : (name_cap - 1u);
    memcpy(out_name, ent.path, n);
    out_name[n] = '\0';
    *out_ino = v->dir_idx;
    *out_eof = 0;
    return 0;
}

static void test_fastrpc_smq_and_reverse_listener(void) {
    /* SMQ v2 128B alignment & IOVA (session 1 in bits [35:32]) */
    uint8_t dma[8192];
    int32_t cid = 100;
    uint8_t in_extra[7] = {1, 2, 3, 4, 5, 6, 7};
    uint32_t out_val = 0u;
    EnumaFrpcArg args[3] = {
        { &cid, sizeof(cid) },
        { in_extra, sizeof(in_extra) },
        { &out_val, sizeof(out_val) },
    };
    EnumaFrpcLayout lay;
    EnumaFrpcMsg msg;
    const uint32_t sc = enuma_frpc_scalars(ENUMA_FRPC_RMID_INIT_ATTACH, 2u, 1u);
    const uint64_t iova = ((uint64_t)ENUMA_SLPI_SMMU_SID_IDX << 32) | 0x86900000ULL;
    assert(enuma_frpc_pack_invoke(dma, iova, sizeof(dma), 0, 1, 0x10102ULL,
                                  ENUMA_FRPC_HANDLE_INIT, sc, args, &lay, &msg) == 0);
    assert(msg.addr == iova);
    assert(msg.size == 4096u);
    assert((lay.arg_off[0] & 127u) == 0u);
    assert((lay.arg_off[1] & 127u) == 0u);
    assert((lay.arg_off[2] & 127u) == 0u);
    assert(rd32(dma + lay.arg_off[0]) == 100u);
    assert(memcmp(dma + lay.arg_off[1], in_extra, sizeof(in_extra)) == 0);

    wr32(dma + lay.arg_off[2], 0xDEADBEEFu);
    enuma_frpc_unpack_outputs(dma, &lay, args);
    assert(out_val == 0xDEADBEEFu);

    uint8_t rsp_raw[16];
    wr64(rsp_raw + 0, 0x10102ULL);
    wr32(rsp_raw + 8, 0u);
    wr32(rsp_raw + 12, 0u);
    EnumaFrpcRsp rsp;
    assert(enuma_frpc_parse_rsp(rsp_raw, sizeof(rsp_raw), &rsp) == 0);
    assert(rsp.ctx == 0x10102ULL && rsp.retval == 0);

    /* Reverse listener roundtrip backed by SNSPACK1 */
    uint8_t pack_buf[256];
    const size_t pack_len = build_synthetic_pack(pack_buf, sizeof(pack_buf));
    PackVfs vfs;
    memset(&vfs, 0, sizeof(vfs));
    assert(enuma_snspack_init(&vfs.pack, pack_buf, pack_len) == 0);

    EnumaAppsStdOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = &vfs;
    ops.open_file = vfs_open;
    ops.close_file = vfs_close;
    ops.read_file = vfs_read;
    ops.seek_file = vfs_seek;
    ops.tell_file = vfs_tell;
    ops.len_file = vfs_len;
    ops.stat_path = vfs_stat;
    ops.trunc_file = vfs_trunc;
    ops.rename_path = vfs_rename;
    ops.open_dir = vfs_opendir;
    ops.close_dir = vfs_closedir;
    ops.read_dir = vfs_readdir;

    uint8_t in0[12], in_wire[256], out_wire[1024];
    uint32_t out_len = 0u;
    EnumaFrpcInBuf dec[4];

    /* 1. remotectl_open("apps_std") */
    wr32(in0 + 0, 9u); wr32(in0 + 4, 32u);
    const char mod[] = "apps_std";
    EnumaFrpcOutBuf ob_open_ctl[2] = { {in0, 8u}, {(uint8_t *)mod, sizeof(mod)} };
    uint32_t in_len = enuma_frpc_encode_outbufs(2u, ob_open_ctl, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 0u, enuma_frpc_scalars(0u, 2u, 2u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(enuma_frpc_decode_inbufs(2u, out_wire, out_len, dec, 4u) == 0);
    assert(rd32(dec[0].ptr) == 1u && rd32(dec[0].ptr + 4) == 0u);

    /* 2. apps_std_fopen("/vendor/etc/sensors/sns_reg_config", "r") */
    const char fpath[] = "/vendor/etc/sensors/sns_reg_config";
    const char fmode[] = "r";
    wr32(in0 + 0, sizeof(fpath)); wr32(in0 + 4, sizeof(fmode));
    EnumaFrpcOutBuf ob_fopen[3] = { {in0, 8u}, {(uint8_t *)fpath, sizeof(fpath)}, {(uint8_t *)fmode, sizeof(fmode)} };
    in_len = enuma_frpc_encode_outbufs(3u, ob_fopen, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(0u, 3u, 1u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(vfs.opened == 1);
    assert(enuma_frpc_decode_inbufs(1u, out_wire, out_len, dec, 4u) == 0);
    assert(rd32(dec[0].ptr) == 3u);

    /* 3. apps_std_flen(3) -> 10 */
    wr32(in0 + 0, 3u);
    EnumaFrpcOutBuf ob_fd[1] = { {in0, 4u} };
    in_len = enuma_frpc_encode_outbufs(1u, ob_fd, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(12u, 1u, 1u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(enuma_frpc_decode_inbufs(1u, out_wire, out_len, dec, 4u) == 0);
    assert(enuma_fr_rd64(dec[0].ptr) == 10ULL);

    /* 4. apps_std_fseek(3, 8, SEEK_SET=0) + ftell -> 8 + fread(3, 8) -> "4\n" */
    wr32(in0 + 0, 3u); wr32(in0 + 4, 8u); wr32(in0 + 8, 0u);
    EnumaFrpcOutBuf ob_seek[1] = { {in0, 12u} };
    in_len = enuma_frpc_encode_outbufs(1u, ob_seek, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(9u, 1u, 0u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);

    wr32(in0 + 0, 3u);
    in_len = enuma_frpc_encode_outbufs(1u, ob_fd, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(8u, 1u, 1u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(enuma_frpc_decode_inbufs(1u, out_wire, out_len, dec, 4u) == 0);
    assert(rd32(dec[0].ptr) == 8u);

    wr32(in0 + 0, 3u); wr32(in0 + 4, 8u);
    EnumaFrpcOutBuf ob_rd[1] = { {in0, 8u} };
    in_len = enuma_frpc_encode_outbufs(1u, ob_rd, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(4u, 1u, 2u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(enuma_frpc_decode_inbufs(2u, out_wire, out_len, dec, 4u) == 0);
    assert(rd32(dec[0].ptr) == 2u && rd32(dec[0].ptr + 4) == 1u);
    assert(memcmp(dec[1].ptr, "4\n", 2u) == 0);

    /* 4b. P1-4: apps_std_fread(3, want == 0) -> exact 20-byte header, zero payload */
    wr32(in0 + 0, 3u); wr32(in0 + 4, 0u);
    in_len = enuma_frpc_encode_outbufs(1u, ob_rd, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(4u, 1u, 2u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(out_len == 20u);
    assert(enuma_frpc_decode_inbufs(2u, out_wire, out_len, dec, 4u) == 0);
    assert(rd32(dec[0].ptr) == 0u && rd32(dec[0].ptr + 4) == 0u && dec[1].len == 0u);

    /* 4c. P0-5: method == 31 extended dispatch (31=stat, 32=ftrunc, 33=frename) + bounds */
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(31u, 0u, 0u),
                                       in_wire, 0u, out_wire, sizeof(out_wire), &out_len) == ENUMA_FRPC_AEE_EBADPARM);
    wr32(in0 + 0, 31u);
    EnumaFrpcOutBuf ob_short[1] = { {in0, 2u} };
    in_len = enuma_frpc_encode_outbufs(1u, ob_short, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(31u, 1u, 1u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == ENUMA_FRPC_AEE_EBADPARM);

    wr32(in0 + 0, 31u); /* ext_method = stat */
    wr32(in0 + 4, (uint32_t)sizeof(fpath));
    EnumaFrpcOutBuf ob_ext_stat[2] = { {in0, 8u}, {(uint8_t *)fpath, sizeof(fpath)} };
    in_len = enuma_frpc_encode_outbufs(2u, ob_ext_stat, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(31u, 2u, 1u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(enuma_frpc_decode_inbufs(1u, out_wire, out_len, dec, 4u) == 0);
    assert(dec[0].len == 96u && enuma_fr_rd64(dec[0].ptr + 40u) == 10ULL);

    wr32(in0 + 0, 32u); /* ext_method = ftrunc */
    wr32(in0 + 4, 3u);
    wr32(in0 + 8, 4u);
    EnumaFrpcOutBuf ob_ext_trunc[1] = { {in0, 12u} };
    in_len = enuma_frpc_encode_outbufs(1u, ob_ext_trunc, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(31u, 1u, 0u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(vfs.truncated_fd == 3 && vfs.truncated_len == 4u);

    const char r_old[] = "a.tmp";
    const char r_new[] = "b.cfg";
    wr32(in0 + 0, 33u); /* ext_method = frename */
    wr32(in0 + 4, (uint32_t)sizeof(r_old));
    wr32(in0 + 8, (uint32_t)sizeof(r_new));
    EnumaFrpcOutBuf ob_ext_ren[3] = { {in0, 12u}, {(uint8_t *)r_old, sizeof(r_old)}, {(uint8_t *)r_new, sizeof(r_new)} };
    in_len = enuma_frpc_encode_outbufs(3u, ob_ext_ren, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(31u, 3u, 0u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(strcmp(vfs.renamed_old, "a.tmp") == 0 && strcmp(vfs.renamed_new, "b.cfg") == 0);

    /* 5. apps_std_opendir / readdir / closedir */
    const char dpath[] = "/vendor/etc/sensors";
    wr32(in0 + 0, sizeof(dpath));
    EnumaFrpcOutBuf ob_dir[2] = { {in0, 4u}, {(uint8_t *)dpath, sizeof(dpath)} };
    in_len = enuma_frpc_encode_outbufs(2u, ob_dir, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(26u, 2u, 1u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(enuma_frpc_decode_inbufs(1u, out_wire, out_len, dec, 4u) == 0);
    const uint64_t dd = enuma_fr_rd64(dec[0].ptr);
    assert(dd == 7ULL);

    wr64(in0, dd);
    EnumaFrpcOutBuf ob_dd[1] = { {in0, 8u} };
    in_len = enuma_frpc_encode_outbufs(1u, ob_dd, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(28u, 1u, 1u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(enuma_frpc_decode_inbufs(1u, out_wire, out_len, dec, 4u) == 0);
    assert(dec[0].len == 264u && rd32(dec[0].ptr + 260u) == 0u);

    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(27u, 1u, 0u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);

    /* 6. apps_std_fclose(3) */
    wr32(in0 + 0, 3u);
    in_len = enuma_frpc_encode_outbufs(1u, ob_fd, in_wire, sizeof(in_wire));
    assert(enuma_frpc_dispatch_reverse(&ops, 1u, enuma_frpc_scalars(3u, 1u, 0u),
                                       in_wire, in_len, out_wire, sizeof(out_wire), &out_len) == 0u);
    assert(vfs.closed == 1);
}

/* ==================== 4. QRTR v1 + QMI + SEE Protobuf ==================== */

typedef struct {
    int count;
    EnumaSnsSuid suid;
    uint32_t msg_id;
    uint64_t ts;
    EnumaSnsSuidEvent suid_ev;
    EnumaSnsSensorSample sample;
    uint32_t orient_state;
} EvSink;

static void on_sns_ev(void *ctx, EnumaSnsSuid suid, uint32_t msg_id,
                      uint64_t ts, const uint8_t *pl, uint32_t plen) {
    EvSink *s = (EvSink *)ctx;
    ++s->count;
    s->suid = suid;
    s->msg_id = msg_id;
    s->ts = ts;
    if (msg_id == ENUMA_SNS_MSGID_SUID_EVENT) {
        assert(enuma_sns_decode_suid_event(pl, plen, &s->suid_ev) == 0);
    } else if (msg_id == ENUMA_SNS_MSGID_STD_SENSOR_EV) {
        assert(enuma_sns_decode_sensor_event(pl, plen, &s->sample) == 0);
    } else if (msg_id == 1026u) {
        assert(enuma_sns_decode_device_orient_event(pl, plen, &s->orient_state) == 0);
    }
}

static uint32_t wrap_qmi_ind(uint8_t *qmi, uint64_t client_id, EnumaSnsSuid suid,
                             uint32_t msg_id, uint64_t ts, const uint8_t *inner, uint32_t inner_len) {
    uint8_t ev[64];
    size_t ep = 0u;
    ev[ep++] = 0x0Du; wr32(ev + ep, msg_id); ep += 4u;
    ev[ep++] = 0x11u; wr64(ev + ep, ts); ep += 8u;
    ev[ep++] = 0x1Au; ev[ep++] = (uint8_t)inner_len;
    memcpy(ev + ep, inner, inner_len); ep += inner_len;

    uint8_t suid_pb[18];
    suid_pb[0] = 0x09u; wr64(suid_pb + 1, suid.low);
    suid_pb[9] = 0x11u; wr64(suid_pb + 10, suid.high);

    uint8_t msg_pb[160];
    size_t mp = 0u;
    msg_pb[mp++] = 0x0Au; msg_pb[mp++] = 18u;
    memcpy(msg_pb + mp, suid_pb, 18u); mp += 18u;
    msg_pb[mp++] = 0x12u; msg_pb[mp++] = (uint8_t)ep;
    memcpy(msg_pb + mp, ev, ep); mp += ep;

    const uint16_t qlen = (uint16_t)(11u + 3u + 2u + mp);
    qmi[0] = ENUMA_QMI_FLAG_IND;
    qmi[1] = 1u; qmi[2] = 0u;
    qmi[3] = 0x21u; qmi[4] = 0x00u;
    wr16(qmi + 5, qlen);
    qmi[7] = 0x01u; wr16(qmi + 8, 8u); wr64(qmi + 10, client_id);
    qmi[18] = 0x02u; wr16(qmi + 19, (uint16_t)(2u + mp));
    wr16(qmi + 21, (uint16_t)mp);
    memcpy(qmi + 23, msg_pb, mp);
    return (uint32_t)(7u + qlen);
}

static void test_qrtr_qmi_and_see_protobuf(void) {
    EnumaQrtrState st;
    enuma_qrtr_init(&st, ENUMA_QRTR_NODE_LOCAL);

    uint8_t buf[128];
    uint32_t n = enuma_qrtr_build_hello(buf, sizeof(buf), 9u);
    assert(n == 52u);

    EnumaQrtrRx rx;
    assert(enuma_qrtr_ingest(&st, buf, n, &rx) == 0);
    assert(st.hello_rx == 1u && st.remote_node == 9u && rx.need_hello_reply == 1u);

    n = enuma_qrtr_build_new_server(buf, sizeof(buf), 9u, 1u,
                                    ENUMA_QMI_SVC_SNS_CLIENT, 1u, 9u, 12u);
    assert(enuma_qrtr_ingest(&st, buf, n, &rx) == 0);
    const EnumaQrtrService *svc = enuma_qrtr_find_server(&st, ENUMA_QMI_SVC_SNS_CLIENT);
    assert(svc && svc->node == 9u && svc->port == 12u);

    /* SUID lookup requests (512) for accel, gyro, ambient_light, device_orient */
    uint8_t pb[128], qmi[256];
    const char *types[4] = {
        ENUMA_SNS_DATA_TYPE_ACCEL,
        ENUMA_SNS_DATA_TYPE_GYRO,
        ENUMA_SNS_DATA_TYPE_ALS,
        ENUMA_SNS_DATA_TYPE_ORIENT,
    };
    for (int i = 0; i < 4; ++i) {
        const uint32_t pblen = enuma_sns_build_suid_lookup_pb(pb, sizeof(pb), types[i]);
        assert(pblen > 20u);
        const uint32_t qlen = enuma_qmi_sns_build_req(qmi, sizeof(qmi), (uint16_t)(i + 1), pb, (uint16_t)pblen);
        assert(qlen == 7u + 3u + 2u + pblen);
    }

    /* Stream cfg (513) & on-change cfg (514) */
    const EnumaSnsSuid accel_suid = {0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL};
    const EnumaSnsSuid als_suid   = {0xAAAA111122223333ULL, 0xBBBB444455556666ULL};
    const EnumaSnsSuid orient_suid = {0xCCCC111122223333ULL, 0xDDDD444455556666ULL};
    assert(enuma_sns_build_stream_cfg_pb(pb, sizeof(pb), accel_suid, 25u) > 20u);
    assert(enuma_sns_build_onchange_cfg_pb(pb, sizeof(pb), als_suid) > 20u);

    /* Decode SUID event (768) */
    uint8_t suid_ev_pb[32];
    size_t sp = 0u;
    suid_ev_pb[sp++] = 0x0Au; suid_ev_pb[sp++] = 5u;
    memcpy(suid_ev_pb + sp, "accel", 5u); sp += 5u;
    suid_ev_pb[sp++] = 0x12u; suid_ev_pb[sp++] = 18u;
    suid_ev_pb[sp++] = 0x09u; wr64(suid_ev_pb + sp, accel_suid.low); sp += 8u;
    suid_ev_pb[sp++] = 0x11u; wr64(suid_ev_pb + sp, accel_suid.high); sp += 8u;

    const EnumaSnsSuid lookup_suid = {ENUMA_SNS_SUID_LOOKUP_LOW, ENUMA_SNS_SUID_LOOKUP_HIGH};
    uint32_t ind_len = wrap_qmi_ind(qmi, 0x42ULL, lookup_suid, ENUMA_SNS_MSGID_SUID_EVENT,
                                    1000ULL, suid_ev_pb, (uint32_t)sp);
    EnumaQmiMsg qm;
    uint64_t cid = 0u;
    const uint8_t *pb_out = NULL;
    uint32_t pb_len = 0u;
    EvSink sink;

    assert(enuma_qmi_parse(qmi, ind_len, &qm) == 0);
    assert(enuma_qmi_sns_parse_ind(&qm, &cid, &pb_out, &pb_len) == 0);
    memset(&sink, 0, sizeof(sink));
    assert(enuma_sns_decode_client_event_msg(pb_out, pb_len, on_sns_ev, &sink) == 0);
    assert(sink.count == 1 && strcmp(sink.suid_ev.data_type, "accel") == 0);
    assert(sink.suid_ev.count == 1u && sink.suid_ev.suids[0].low == accel_suid.low);

    /* Decode accel event (1025): (0.1, -0.2, 9.81) m/s^2 */
    const uint32_t accel_f32[3] = {0x3DCCCCCDu, 0xBE4CCCCDu, 0x411CF5C3u};
    uint8_t sensor_ev[24];
    size_t p = 0u;
    sensor_ev[p++] = 0x0Au; sensor_ev[p++] = 12u;
    wr32(sensor_ev + p, accel_f32[0]); p += 4u;
    wr32(sensor_ev + p, accel_f32[1]); p += 4u;
    wr32(sensor_ev + p, accel_f32[2]); p += 4u;
    sensor_ev[p++] = 0x10u; sensor_ev[p++] = 3u;
    ind_len = wrap_qmi_ind(qmi, 0x42ULL, accel_suid, ENUMA_SNS_MSGID_STD_SENSOR_EV,
                           2000ULL, sensor_ev, (uint32_t)p);
    assert(enuma_qmi_parse(qmi, ind_len, &qm) == 0);
    assert(enuma_qmi_sns_parse_ind(&qm, &cid, &pb_out, &pb_len) == 0);
    memset(&sink, 0, sizeof(sink));
    assert(enuma_sns_decode_client_event_msg(pb_out, pb_len, on_sns_ev, &sink) == 0);
    assert(sink.sample.count == 3u);
    assert(sink.sample.milli[0] == 100 && sink.sample.milli[1] == -200 && sink.sample.milli[2] == 9810);
    assert(sink.sample.status == 3u);

    /* Decode ambient_light lux event (1025): lux = 450.0f (0x43E10000), ch0 = 1200.0f (0x44960000) */
    p = 0u;
    sensor_ev[p++] = 0x0Au; sensor_ev[p++] = 8u;
    wr32(sensor_ev + p, 0x43E10000u); p += 4u;
    wr32(sensor_ev + p, 0x44960000u); p += 4u;
    sensor_ev[p++] = 0x10u; sensor_ev[p++] = 3u;
    ind_len = wrap_qmi_ind(qmi, 0x43ULL, als_suid, ENUMA_SNS_MSGID_STD_SENSOR_EV,
                           3000ULL, sensor_ev, (uint32_t)p);
    assert(enuma_qmi_parse(qmi, ind_len, &qm) == 0);
    assert(enuma_qmi_sns_parse_ind(&qm, &cid, &pb_out, &pb_len) == 0);
    memset(&sink, 0, sizeof(sink));
    assert(enuma_sns_decode_client_event_msg(pb_out, pb_len, on_sns_ev, &sink) == 0);
    assert(sink.sample.count == 2u);
    assert(sink.sample.milli[0] == 450000);  /* 450.000 lux */
    assert(sink.sample.milli[1] == 1200000); /* 1200.000 raw ch0 */

    /* Decode device_orient event (1026): state = 2 */
    uint8_t dev_ev[2] = {0x08u, 2u};
    ind_len = wrap_qmi_ind(qmi, 0x44ULL, orient_suid, 1026u, 4000ULL, dev_ev, 2u);
    assert(enuma_qmi_parse(qmi, ind_len, &qm) == 0);
    assert(enuma_qmi_sns_parse_ind(&qm, &cid, &pb_out, &pb_len) == 0);
    memset(&sink, 0, sizeof(sink));
    assert(enuma_sns_decode_client_event_msg(pb_out, pb_len, on_sns_ev, &sink) == 0);
    assert(sink.orient_state == 2u);
}

/* ==================== 5. EnumaOrientFilter 4-way rotation ==================== */

static void test_orient_filter(void) {
    assert(enuma_accel_mps2_to_mg(9807) == 1000);
    assert(enuma_accel_mps2_to_mg(-9807) == -1000);

    EnumaOrientFilter f;
    enuma_orient_filter_init(&f, 3u);

    /* 1. Portrait upright: gravity along +Y (~9.8 m/s^2) */
    assert(enuma_orient_filter_update(&f, 100, 9807, 200) == 0);
    assert(enuma_orient_filter_update(&f, 100, 9807, 200) == 0);
    assert(enuma_orient_filter_update(&f, 100, 9807, 200) == 1);
    assert(f.current == ENUMA_ORIENT_PORTRAIT);

    /* Hysteresis deadband (~45 deg tilt): hold PORTRAIT */
    assert(enuma_orient_filter_update(&f, 5000, 5000, 500) == 0);
    assert(f.current == ENUMA_ORIENT_PORTRAIT);

    /* Free-fall / extreme jolt ignored */
    assert(enuma_orient_filter_update(&f, 0, 100, 100) == 0);
    assert(enuma_orient_filter_update(&f, 0, 25000, 0) == 0);
    assert(f.current == ENUMA_ORIENT_PORTRAIT);

    /* 2. Portrait upside-down: gravity along -Y (~-9.8 m/s^2) */
    assert(enuma_orient_filter_update(&f, -150, -9807, 200) == 0);
    assert(enuma_orient_filter_update(&f, -150, -9807, 200) == 0);
    assert(enuma_orient_filter_update(&f, -150, -9807, 200) == 1);
    assert(f.current == ENUMA_ORIENT_PORTRAIT_UPSIDEDOWN);

    /* 3. Landscape left: gravity along +X (~+9.8 m/s^2) */
    assert(enuma_orient_filter_update(&f, 9807, 100, 300) == 0);
    assert(enuma_orient_filter_update(&f, 9807, 100, 300) == 0);
    assert(enuma_orient_filter_update(&f, 9807, 100, 300) == 1);
    assert(f.current == ENUMA_ORIENT_LANDSCAPE_LEFT);

    /* 4. Landscape right: gravity along -X (~-9.8 m/s^2) */
    assert(enuma_orient_filter_update(&f, -9807, 100, 300) == 0);
    assert(enuma_orient_filter_update(&f, -9807, 100, 300) == 0);
    assert(enuma_orient_filter_update(&f, -9807, 100, 300) == 1);
    assert(f.current == ENUMA_ORIENT_LANDSCAPE_RIGHT);

    /* 5. Face-up (+Z) and Face-down (-Z) */
    assert(enuma_orient_filter_update(&f, 50, 50, 9807) == 0);
    assert(enuma_orient_filter_update(&f, 50, 50, 9807) == 0);
    assert(enuma_orient_filter_update(&f, 50, 50, 9807) == 1);
    assert(f.current == ENUMA_ORIENT_FACE_UP);

    assert(enuma_orient_filter_update(&f, 50, 50, -9807) == 0);
    assert(enuma_orient_filter_update(&f, 50, 50, -9807) == 0);
    assert(enuma_orient_filter_update(&f, 50, 50, -9807) == 1);
    assert(f.current == ENUMA_ORIENT_FACE_DOWN);

    /* 6. Tilted ~50 deg stand/handheld portrait -> landscape without FACE_UP trap */
    assert(enuma_orient_filter_update(&f, 500, 5600, 7500) == 0);
    assert(enuma_orient_filter_update(&f, 500, 5600, 7500) == 0);
    assert(enuma_orient_filter_update(&f, 500, 5600, 7500) == 1);
    assert(f.current == ENUMA_ORIENT_PORTRAIT);

    assert(enuma_orient_filter_update(&f, 5600, 500, 7500) == 0);
    assert(enuma_orient_filter_update(&f, 5600, 500, 7500) == 0);
    assert(enuma_orient_filter_update(&f, 5600, 500, 7500) == 1);
    assert(f.current == ENUMA_ORIENT_LANDSCAPE_LEFT);

    /* P1-5: Qualcomm SEE device_orient state (0..3) -> Apple ENUMA_ORIENT_* */
    assert(enuma_see_orient_to_apple(0u) == ENUMA_ORIENT_PORTRAIT);
    assert(enuma_see_orient_to_apple(1u) == ENUMA_ORIENT_LANDSCAPE_LEFT);
    assert(enuma_see_orient_to_apple(2u) == ENUMA_ORIENT_PORTRAIT_UPSIDEDOWN);
    assert(enuma_see_orient_to_apple(3u) == ENUMA_ORIENT_LANDSCAPE_RIGHT);
    assert(enuma_see_orient_to_apple(99u) == ENUMA_ORIENT_AMBIGUOUS);
}

static void test_proximity_event(void) {
    EnumaSnsProxEvent ev;
    /* field 1 (type=1 NEAR), field 2 (raw_adc=850 = 0xD2 0x06), field 3 (status=3) */
    const uint8_t pb_near[] = {0x08, 0x01, 0x10, 0xD2, 0x06, 0x18, 0x03};
    assert(enuma_sns_decode_proximity_event(pb_near, (uint32_t)sizeof(pb_near), &ev) == 0);
    assert(ev.near == 1u && ev.raw_adc == 850u && ev.status == 3u);

    /* field 1 (type=0 FAR), optional raw_adc omitted */
    const uint8_t pb_far[] = {0x08, 0x00};
    assert(enuma_sns_decode_proximity_event(pb_far, (uint32_t)sizeof(pb_far), &ev) == 0);
    assert(ev.near == 0u && ev.raw_adc == 0u);

    /* Missing field 1 or truncated varint rejected */
    const uint8_t pb_no_type[] = {0x10, 0x42};
    const uint8_t pb_trunc[] = {0x08, 0x81};
    assert(enuma_sns_decode_proximity_event(pb_no_type, (uint32_t)sizeof(pb_no_type), &ev) == -71);
    assert(enuma_sns_decode_proximity_event(pb_trunc, (uint32_t)sizeof(pb_trunc), &ev) == -71);
    assert(enuma_sns_decode_proximity_event(NULL, 1u, &ev) == -22);

    /* SUID lookup roundtrip for "proximity" + disable req */
    uint8_t pb[64];
    uint32_t len = enuma_sns_build_suid_lookup_pb(pb, sizeof(pb), ENUMA_SNS_DATA_TYPE_PROX);
    assert(len > 0u);
    EnumaSnsSuid prox_suid = {0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL};
    assert(enuma_sns_build_onchange_cfg_pb(pb, sizeof(pb), prox_suid) > 0u);
    assert(enuma_sns_build_disable_req_pb(pb, sizeof(pb), prox_suid) > 0u);

    /* Mask contract: NEAR=0x0440 satisfies passive (0x400) & active (0x40); FAR=0 */
    assert((0x0440u & 0x0400u) == 0x0400u && (0x0440u & 0x0040u) == 0x0040u);
}

static void test_fastrpc_slot_quarantine(void) {
    EnumaFrpcSlotPool pool;
    memset(&pool, 0, sizeof(pool));
    int s0 = enuma_frpc_slot_acquire(&pool, 100u, 0x101ULL);
    assert(s0 == 0);
    enuma_frpc_slot_quarantine(&pool, s0, 100u);
    /* Next acquire MUST skip quarantined slot 0 and pick slot 1. */
    int s1 = enuma_frpc_slot_acquire(&pool, 200u, 0x202ULL);
    assert(s1 == 1);
    /* Late reply for ctx 0x101 reclaims slot 0 immediately. */
    assert(enuma_frpc_slot_reclaim_ctx(&pool, 0x101ULL) == 1);
    assert(pool.state[0] == 0u);
    /* Fill all 4 slots and quarantine them; 5th acquire fails closed (-16) before cooldown. */
    enuma_frpc_slot_release(&pool, s1);
    for (int i = 0; i < (int)ENUMA_FRPC_DMA_SLOTS; ++i) {
        int s = enuma_frpc_slot_acquire(&pool, 1000u, 0x300ULL + (uint64_t)i);
        assert(s == i);
        enuma_frpc_slot_quarantine(&pool, s, 1000u);
    }
    assert(enuma_frpc_slot_acquire(&pool, 1000u + ENUMA_FRPC_QUARANTINE_MS - 1u, 0x999ULL) == -16);
    /* After cooldown expires, slot 0 is reclaimed cleanly. */
    assert(enuma_frpc_slot_acquire(&pool, 1000u + ENUMA_FRPC_QUARANTINE_MS, 0x999ULL) == 0);
}

int main(int argc, char **argv) {
    const char *pack_path = (argc > 1) ? argv[1] : "../../.cache/firmware/slpi/sensors.pack";
    test_board_constants();
    test_snspack_synthetic_and_bounds();
    test_snspack_real_blob(pack_path);
    test_fastrpc_smq_and_reverse_listener();
    test_qrtr_qmi_and_see_protobuf();
    test_orient_filter();
    test_proximity_event();
    test_fastrpc_slot_quarantine();
    printf("EnumaSensorsTest: PASS\n");
    return 0;
}
