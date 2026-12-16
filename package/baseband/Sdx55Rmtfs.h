// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only / RAM-backed Qualcomm QMI RMTFS (service 0x0E) server for SDX55M on enuma.
// HARD SAFETY INVARIANT: NEVER writes to real UFS modemst1/modemst2/fsg/fsc partitions.
// Factory EFS images may be seeded read-only into RAM; all modem writes stay in volatile RAM only.
#ifndef ENUMA_SDX55_RMTFS_H
#define ENUMA_SDX55_RMTFS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SDX55_RMTFS_SERVICE_ID          0x0Eu
#define SDX55_RMTFS_SERVICE_VERSION     1u
#define SDX55_RMTFS_SERVICE_INSTANCE    0u
#define SDX55_RMTFS_LOCAL_PORT          0x4010u
#define SDX55_RMTFS_SECTOR_SIZE         512u

// QMI RMTFS message IDs (aligned with qcom/rmtfs).
#define SDX55_RMTFS_MSG_OPEN            0x0001u
#define SDX55_RMTFS_MSG_CLOSE           0x0002u
#define SDX55_RMTFS_MSG_RW_IOVEC        0x0003u
#define SDX55_RMTFS_MSG_ALLOC_BUFF      0x0004u
#define SDX55_RMTFS_MSG_GET_DEV_ERROR   0x0005u
#define SDX55_RMTFS_MSG_FORCE_SYNC      0x0006u

#define SDX55_RMTFS_DIR_READ            0u
#define SDX55_RMTFS_DIR_WRITE           1u

// QMI result/error codes.
#define SDX55_QMI_RESULT_SUCCESS        0u
#define SDX55_QMI_RESULT_FAILURE        1u
#define SDX55_QMI_ERR_NONE              0u
#define SDX55_QMI_ERR_INTERNAL          3u
#define SDX55_QMI_ERR_MISSING_ARG       17u
#define SDX55_QMI_ERR_MALFORMED_MSG     48u
#define SDX55_QMI_ERR_INVALID_ID        71u
#define SDX55_QMI_ERR_ACCESS_DENIED     82u
#define SDX55_QMI_ERR_NOT_SUPPORTED     94u

enum sdx55_rmtfs_part_id {
    SDX55_RMTFS_PART_FS1 = 0,   // /boot/modem_fs1 (RAM-backed overlay, never flushed to UFS)
    SDX55_RMTFS_PART_FS2 = 1,   // /boot/modem_fs2 (RAM-backed overlay, never flushed to UFS)
    SDX55_RMTFS_PART_FSG = 2,   // /boot/modem_fsg (strictly read-only golden factory image)
    SDX55_RMTFS_PART_FSC = 3,   // /boot/modem_fsc (RAM-backed overlay, never flushed to UFS)
    SDX55_RMTFS_PART_COUNT = 4,
};

struct sdx55_rmtfs_part {
    uint8_t *ram_buf;           // Volatile RAM backing store (never UFS)
    size_t ram_size;            // Size in bytes (multiple of 512)
    int read_only;              // 1 for FSG (strictly immutable)
    int open;                   // 1 while opened by modem
    uint32_t caller_id;         // 1..SDX55_RMTFS_PART_COUNT
    uint32_t read_sectors;
    uint32_t write_sectors;
    uint32_t denied_writes;
};

struct sdx55_rmtfs {
    struct sdx55_rmtfs_part parts[SDX55_RMTFS_PART_COUNT];
    uint8_t *shared_buf;        // Shared DMA/IOVA buffer for RW_IOVEC data transfers
    uint64_t shared_iova;       // Physical/IOVA address returned by ALLOC_BUFF
    size_t shared_size;
    uint32_t req_count;
    uint32_t sync_count;
};

// Initialize RMTFS state with a shared DMA/RAM transfer buffer (no UFS access).
int sdx55_rmtfs_init(struct sdx55_rmtfs *rmtfs, uint8_t *shared_buf, uint64_t shared_iova, size_t shared_size);

// Attach a volatile RAM backing buffer for a partition and optionally seed it read-only from initial_data.
// FSG is always forced read_only=1 regardless of the read_only parameter.
int sdx55_rmtfs_attach_part(struct sdx55_rmtfs *rmtfs, enum sdx55_rmtfs_part_id id,
                            uint8_t *ram_buf, size_t ram_size,
                            const uint8_t *seed_data, size_t seed_size, int read_only);

// Handle one incoming QMI RMTFS request SDU (without QRTR header) and produce the QMI response SDU.
// Returns 0 on success (response written to resp_out, length in *resp_len), negative on fatal parameter error.
int sdx55_rmtfs_handle_qmi(struct sdx55_rmtfs *rmtfs, const uint8_t *req, size_t req_len,
                           uint8_t *resp_out, size_t resp_cap, size_t *resp_len);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_SDX55_RMTFS_H
