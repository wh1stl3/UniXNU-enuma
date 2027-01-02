// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC (kona) Venus 5.x kernel driver entrypoints & telemetry.
// Strictly gated behind boot-arg enuma-venus=1 (default 0 / disabled).
#ifndef ENUMA_VENUS_H
#define ENUMA_VENUS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Exported diagnostics (read by COM4 "venus" command):
 *   [0] state: 0=off, 1=clk_on, 2=fw_loaded, 3=hfi_ready, 4=pas_done, 0xffffffff=err
 *   [1] last_err (signed int32 cast to uint32)
 *   [2] fw_rc (firmware load rc / bytes indicator)
 *   [3] irq_count (GIC SPI 206 interrupts observed)
 *   [4] hfi_ok (1 if SYS_INIT_DONE received with err_type=0)
 *   [5] smmu_faults (SMMU fault count, 0 if clean)
 *   [6] ctrl_status (last VIDC_CPU_CS_SCIACMDARG0 read)
 *   [7] pas_rc (last PAS SMC rc)
 */
extern volatile uint32_t enuma_venus_diag[8];
extern char enuma_venus_fw_ver[64];
extern char enuma_venus_last_fault_str[160];

void enuma_venus_start(void);
int enuma_venus_run_self_test(char *out_buf, int out_cap);

/* Thin HFI transport hooks for EnumaVenusMedia (IrisMedia.h adapter). */
int enuma_venus_is_ready(void);
void enuma_venus_dcache_sync(const void *va, uint32_t len);
int enuma_venus_dcache_sync_desc(void *iomem_desc, uint64_t offset, uint64_t len);
int enuma_venus_dcache_inv_probe_desc(void *iomem_desc, uint64_t y_bytes, uint64_t total_bytes);
int enuma_venus_fullsync_is_enabled(void);
extern volatile uint64_t enuma_venus_civac_calls;
extern volatile uint64_t enuma_venus_civac_bytes;
extern volatile uint64_t enuma_venus_civac_us;
int enuma_venus_send_cmd(const uint8_t *pkt, uint32_t len);
int enuma_venus_read_msg(uint8_t *out_pkt, uint32_t cap, uint32_t *out_len);
void enuma_venus_ensure_mvs0_on(void);
int enuma_venus_smmu_map_desc(void *iomem_desc, uint32_t size, uint32_t *out_iova);
int enuma_venus_smmu_remap_desc(uint32_t iova, void *iomem_desc, uint32_t size);
int enuma_venus_smmu_unmap(uint32_t iova, uint32_t size);
void enuma_venus_pause_rx(int pause);
int enuma_venus_rx_paused(void);
uint32_t enuma_venus_rx_gen_snapshot(void);
void enuma_venus_wait_rx_since(uint32_t seen_gen, uint32_t timeout_ms);
void enuma_venus_wait_rx(uint32_t timeout_ms);
void enuma_venus_wake_rx(void);
int enuma_venus_set_opp(uint32_t opp);
uint32_t enuma_venus_get_cur_opp(void);

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_VENUS_H */
