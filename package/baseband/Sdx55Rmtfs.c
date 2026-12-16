// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only / RAM-backed Qualcomm QMI RMTFS (service 0x0E) server for SDX55M on enuma.
// HARD SAFETY INVARIANT: NEVER writes to real UFS modemst1/modemst2/fsg/fsc partitions.
#include "Sdx55Rmtfs.h"
#include <string.h>

#define QMI_SDU_HDR_LEN     7u
#define QMI_TYPE_REQ        0x00u
#define QMI_TYPE_RESP       0x02u

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr_le64(uint8_t *p, uint64_t v) {
    wr_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr_le32(p + 4u, (uint32_t)(v >> 32));
}

static int find_tlv(const uint8_t *tlvs, size_t tlvs_len, uint8_t tag,
                    const uint8_t **out_val, uint16_t *out_len) {
    size_t pos = 0u;
    while (pos + 3u <= tlvs_len) {
        uint8_t t = tlvs[pos];
        uint16_t l = rd_le16(tlvs + pos + 1u);
        pos += 3u;
        if ((size_t)l > tlvs_len - pos) return 0;
        if (t == tag) {
            *out_val = tlvs + pos;
            *out_len = l;
            return 1;
        }
        pos += (size_t)l;
    }
    return 0;
}

static int append_tlv(uint8_t *buf, size_t cap, size_t *pos, uint8_t tag, const void *val, uint16_t len) {
    if (*pos + 3u + (size_t)len > cap) return -1;
    buf[*pos] = tag;
    wr_le16(buf + *pos + 1u, len);
    if (len > 0u && val) {
        memcpy(buf + *pos + 3u, val, len);
    }
    *pos += 3u + (size_t)len;
    return 0;
}

static int append_result_tlv(uint8_t *buf, size_t cap, size_t *pos, uint16_t result, uint16_t error) {
    uint8_t v[4];
    wr_le16(v, result);
    wr_le16(v + 2u, error);
    return append_tlv(buf, cap, pos, 0x02u, v, 4u);
}

static int finalize_qmi_resp(uint8_t *resp_out, size_t resp_cap, uint16_t txn_id, uint16_t msg_id,
                             size_t end_pos, size_t *resp_len) {
    if (end_pos < QMI_SDU_HDR_LEN || end_pos > resp_cap) return -1;
    resp_out[0] = QMI_TYPE_RESP;
    wr_le16(resp_out + 1u, txn_id);
    wr_le16(resp_out + 3u, msg_id);
    wr_le16(resp_out + 5u, (uint16_t)(end_pos - QMI_SDU_HDR_LEN));
    *resp_len = end_pos;
    return 0;
}

static int str_eq_n(const char *a, size_t a_len, const char *b) {
    size_t b_len = strlen(b);
    return (a_len == b_len && memcmp(a, b, b_len) == 0);
}

static int match_part_path(const uint8_t *path_val, uint16_t path_len, enum sdx55_rmtfs_part_id *out_id) {
    // Strip trailing NUL bytes if present.
    size_t len = (size_t)path_len;
    while (len > 0u && path_val[len - 1u] == 0u) {
        len--;
    }
    const char *s = (const char *)path_val;
    if (str_eq_n(s, len, "/boot/modem_fs1") || str_eq_n(s, len, "fs1")) {
        *out_id = SDX55_RMTFS_PART_FS1;
        return 1;
    }
    if (str_eq_n(s, len, "/boot/modem_fs2") || str_eq_n(s, len, "fs2")) {
        *out_id = SDX55_RMTFS_PART_FS2;
        return 1;
    }
    if (str_eq_n(s, len, "/boot/modem_fsg") || str_eq_n(s, len, "fsg")) {
        *out_id = SDX55_RMTFS_PART_FSG;
        return 1;
    }
    if (str_eq_n(s, len, "/boot/modem_fsc") || str_eq_n(s, len, "fsc")) {
        *out_id = SDX55_RMTFS_PART_FSC;
        return 1;
    }
    return 0;
}

static struct sdx55_rmtfs_part *find_open_part(struct sdx55_rmtfs *rmtfs, uint32_t caller_id) {
    if (caller_id == 0u || caller_id > (uint32_t)SDX55_RMTFS_PART_COUNT) return NULL;
    struct sdx55_rmtfs_part *p = &rmtfs->parts[caller_id - 1u];
    return p->open ? p : NULL;
}

int sdx55_rmtfs_init(struct sdx55_rmtfs *rmtfs, uint8_t *shared_buf, uint64_t shared_iova, size_t shared_size) {
    if (!rmtfs) return -1;
    memset(rmtfs, 0, sizeof(*rmtfs));
    rmtfs->shared_buf = shared_buf;
    rmtfs->shared_iova = shared_iova;
    rmtfs->shared_size = shared_size;
    for (unsigned i = 0u; i < (unsigned)SDX55_RMTFS_PART_COUNT; ++i) {
        rmtfs->parts[i].caller_id = i + 1u;
        rmtfs->parts[i].read_only = (i == (unsigned)SDX55_RMTFS_PART_FSG) ? 1 : 0;
    }
    return 0;
}

int sdx55_rmtfs_attach_part(struct sdx55_rmtfs *rmtfs, enum sdx55_rmtfs_part_id id,
                            uint8_t *ram_buf, size_t ram_size,
                            const uint8_t *seed_data, size_t seed_size, int read_only) {
    if (!rmtfs || (unsigned)id >= (unsigned)SDX55_RMTFS_PART_COUNT || !ram_buf || ram_size == 0u) {
        return -1;
    }
    if (seed_size > ram_size) return -1;
    memset(ram_buf, 0, ram_size);
    if (seed_data && seed_size > 0u) {
        memcpy(ram_buf, seed_data, seed_size);
    }
    struct sdx55_rmtfs_part *p = &rmtfs->parts[id];
    p->ram_buf = ram_buf;
    p->ram_size = ram_size;
    // FSG is ALWAYS strictly read-only to protect factory calibration/golden image.
    p->read_only = (id == SDX55_RMTFS_PART_FSG) ? 1 : (read_only ? 1 : 0);
    return 0;
}

int sdx55_rmtfs_handle_qmi(struct sdx55_rmtfs *rmtfs, const uint8_t *req, size_t req_len,
                           uint8_t *resp_out, size_t resp_cap, size_t *resp_len) {
    if (!rmtfs || !req || !resp_out || !resp_len || req_len < QMI_SDU_HDR_LEN || resp_cap < QMI_SDU_HDR_LEN + 7u) {
        return -1;
    }
    *resp_len = 0u;
    if (req[0] != QMI_TYPE_REQ) return -1;

    uint16_t txn_id = rd_le16(req + 1u);
    uint16_t msg_id = rd_le16(req + 3u);
    uint16_t tlv_len = rd_le16(req + 5u);
    if ((size_t)tlv_len > req_len - QMI_SDU_HDR_LEN) return -1;

    const uint8_t *tlvs = req + QMI_SDU_HDR_LEN;
    size_t pos = QMI_SDU_HDR_LEN;
    rmtfs->req_count++;

    switch (msg_id) {
    case SDX55_RMTFS_MSG_OPEN: {
        const uint8_t *path_val = NULL;
        uint16_t path_len = 0u;
        if (!find_tlv(tlvs, tlv_len, 0x01u, &path_val, &path_len) || path_len == 0u) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_MISSING_ARG) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        enum sdx55_rmtfs_part_id pid = SDX55_RMTFS_PART_FS1;
        if (!match_part_path(path_val, path_len, &pid) || !rmtfs->parts[pid].ram_buf) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_INVALID_ID) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        rmtfs->parts[pid].open = 1;
        uint8_t cid_le[4];
        wr_le32(cid_le, rmtfs->parts[pid].caller_id);
        if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_SUCCESS, SDX55_QMI_ERR_NONE) != 0 ||
            append_tlv(resp_out, resp_cap, &pos, 0x10u, cid_le, 4u) != 0) {
            return -1;
        }
        return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
    }

    case SDX55_RMTFS_MSG_CLOSE: {
        const uint8_t *cid_val = NULL;
        uint16_t cid_len = 0u;
        if (!find_tlv(tlvs, tlv_len, 0x01u, &cid_val, &cid_len) || cid_len < 4u) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_MISSING_ARG) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        struct sdx55_rmtfs_part *p = find_open_part(rmtfs, rd_le32(cid_val));
        if (!p) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_INVALID_ID) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        p->open = 0;
        if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_SUCCESS, SDX55_QMI_ERR_NONE) != 0) return -1;
        return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
    }

    case SDX55_RMTFS_MSG_ALLOC_BUFF: {
        const uint8_t *cid_val = NULL;
        const uint8_t *sz_val = NULL;
        uint16_t cid_len = 0u, sz_len = 0u;
        if (!find_tlv(tlvs, tlv_len, 0x01u, &cid_val, &cid_len) || cid_len < 4u ||
            !find_tlv(tlvs, tlv_len, 0x02u, &sz_val, &sz_len) || sz_len < 4u) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_MISSING_ARG) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        uint32_t req_sz = rd_le32(sz_val);
        if (!find_open_part(rmtfs, rd_le32(cid_val)) || !rmtfs->shared_buf || (size_t)req_sz > rmtfs->shared_size) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_INTERNAL) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        uint8_t addr_le[8];
        wr_le64(addr_le, rmtfs->shared_iova);
        if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_SUCCESS, SDX55_QMI_ERR_NONE) != 0 ||
            append_tlv(resp_out, resp_cap, &pos, 0x10u, addr_le, 8u) != 0) {
            return -1;
        }
        return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
    }

    case SDX55_RMTFS_MSG_RW_IOVEC: {
        const uint8_t *cid_val = NULL, *dir_val = NULL, *iov_val = NULL;
        uint16_t cid_len = 0u, dir_len = 0u, iov_len = 0u;
        if (!find_tlv(tlvs, tlv_len, 0x01u, &cid_val, &cid_len) || cid_len < 4u ||
            !find_tlv(tlvs, tlv_len, 0x02u, &dir_val, &dir_len) || dir_len < 1u ||
            !find_tlv(tlvs, tlv_len, 0x03u, &iov_val, &iov_len) || iov_len < 1u) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_MISSING_ARG) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        struct sdx55_rmtfs_part *p = find_open_part(rmtfs, rd_le32(cid_val));
        if (!p || !p->ram_buf || !rmtfs->shared_buf) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_INVALID_ID) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        uint8_t direction = dir_val[0];
        if (direction != SDX55_RMTFS_DIR_READ && direction != SDX55_RMTFS_DIR_WRITE) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_MALFORMED_MSG) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        if (direction == SDX55_RMTFS_DIR_WRITE && p->read_only) {
            p->denied_writes++;
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_ACCESS_DENIED) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }

        uint8_t count = iov_val[0];
        if ((size_t)iov_len < 1u + (size_t)count * 12u) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_MALFORMED_MSG) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }

        // Validate all iovec entries before copying so partial writes never occur.
        for (unsigned i = 0u; i < (unsigned)count; ++i) {
            const uint8_t *ent = iov_val + 1u + (size_t)i * 12u;
            uint64_t sector_addr = (uint64_t)rd_le32(ent + 0u);
            uint64_t buf_off     = (uint64_t)rd_le32(ent + 4u);
            uint64_t num_sector  = (uint64_t)rd_le32(ent + 8u);
            uint64_t part_off    = sector_addr * SDX55_RMTFS_SECTOR_SIZE;
            uint64_t byte_len    = num_sector * SDX55_RMTFS_SECTOR_SIZE;
            if (part_off > p->ram_size || byte_len > p->ram_size - part_off ||
                buf_off > rmtfs->shared_size || byte_len > rmtfs->shared_size - buf_off) {
                if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_INTERNAL) != 0) return -1;
                return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
            }
        }

        for (unsigned i = 0u; i < (unsigned)count; ++i) {
            const uint8_t *ent = iov_val + 1u + (size_t)i * 12u;
            size_t part_off = (size_t)rd_le32(ent + 0u) * SDX55_RMTFS_SECTOR_SIZE;
            size_t buf_off  = (size_t)rd_le32(ent + 4u);
            uint32_t nsec   = rd_le32(ent + 8u);
            size_t byte_len = (size_t)nsec * SDX55_RMTFS_SECTOR_SIZE;
            if (direction == SDX55_RMTFS_DIR_READ) {
                memcpy(rmtfs->shared_buf + buf_off, p->ram_buf + part_off, byte_len);
                p->read_sectors += nsec;
            } else {
                // RAM-only write: NEVER touches UFS!
                memcpy(p->ram_buf + part_off, rmtfs->shared_buf + buf_off, byte_len);
                p->write_sectors += nsec;
            }
        }
        if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_SUCCESS, SDX55_QMI_ERR_NONE) != 0) return -1;
        return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
    }

    case SDX55_RMTFS_MSG_GET_DEV_ERROR: {
        const uint8_t *cid_val = NULL;
        uint16_t cid_len = 0u;
        if (!find_tlv(tlvs, tlv_len, 0x01u, &cid_val, &cid_len) || cid_len < 4u ||
            !find_open_part(rmtfs, rd_le32(cid_val))) {
            if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_INVALID_ID) != 0) return -1;
            return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
        }
        uint8_t status_ok = 0u;
        if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_SUCCESS, SDX55_QMI_ERR_NONE) != 0 ||
            append_tlv(resp_out, resp_cap, &pos, 0x10u, &status_ok, 1u) != 0) {
            return -1;
        }
        return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
    }

    case SDX55_RMTFS_MSG_FORCE_SYNC:
        // In-RAM only: acknowledge without ever flushing to UFS.
        rmtfs->sync_count++;
        if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_SUCCESS, SDX55_QMI_ERR_NONE) != 0) return -1;
        return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);

    default:
        if (append_result_tlv(resp_out, resp_cap, &pos, SDX55_QMI_RESULT_FAILURE, SDX55_QMI_ERR_NOT_SUPPORTED) != 0) return -1;
        return finalize_qmi_resp(resp_out, resp_cap, txn_id, msg_id, pos, resp_len);
    }
}
