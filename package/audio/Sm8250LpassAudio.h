// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250-AC LPASS / ADSP / SMEM / GLINK / IPCC / PIL / APR / Q6AFE / Q6ASM layer for enuma.
// Hardware evidence from enuma fdt-live.dts:
//   - qcom,lpass@17300000 (PAS id=1, firmware="adsp", smem-id=0x1a7)
//   - pil_adsp_region@8bb00000 (size=0x02500000)
//   - smem_region@80900000 (size=0x00200000)
//   - qcom,ipcc@408000 (APPS->ADSP mbox client=3, signal=0, remote-pid=2)
//   - qcom,glink adsp ("lpass" / "apr_audio_svc")
//   - qcom,msm-dai-tdm-tert-rx (group=0x9120, ports=0x9020/0x9022) & tert-tx (0x9021/0x9023)
//   - LPI TLMM tert_tdm: GPIO 133 (mi2s2_sck), 135 (mi2s2_ws), 134 (mi2s2_data0), 137 (mi2s2_data1)
#ifndef ENUMA_SM8250_LPASS_AUDIO_H
#define ENUMA_SM8250_LPASS_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// SM8250 LPASS / SMEM / PIL / IPCC physical addresses (from fdt-live.dts)
#define SM8250_LPASS_PIL_PHYS           0x17300000ULL
#define SM8250_LPASS_PIL_SIZE           0x00000100ULL
#define SM8250_LPASS_PAS_ID             1u
#define SM8250_LPASS_SMEM_ID            0x1A7u
#define SM8250_LPASS_REMOTE_PID         2u

#define SM8250_SMEM_PHYS                0x80900000ULL
#define SM8250_SMEM_SIZE                0x00200000ULL
#define SM8250_PIL_ADSP_PHYS            0x8BB00000ULL
#define SM8250_PIL_ADSP_SIZE            0x02500000ULL

#define SM8250_IPCC_PHYS                0x00408000ULL
#define SM8250_IPCC_SIZE                0x00001000ULL
#define SM8250_IPCC_CLIENT_AOP          0u
#define SM8250_IPCC_SIGNAL_QMP          0u
#define SM8250_IPCC_CLIENT_LPASS        3u
#define SM8250_IPCC_SIGNAL_GLINK        0u
#define SM8250_IPCC_SIGNAL_SMP2P        2u
#define SM8250_IPCC_GIC_INTID           261u
#define SM8250_IPCC_REG_SEND_ID         0x000Cu
#define SM8250_IPCC_REG_RECV_ID         0x0010u
#define SM8250_IPCC_REG_RECV_ENABLE     0x0014u
#define SM8250_IPCC_REG_RECV_CLEAR      0x001Cu

// AOSS QMP mailbox (from fdt-live.dts aoss_qmp@c300000, Linux qcom_aoss.c)
#define SM8250_AOSS_QMP_PHYS            0x0C300000ULL
#define SM8250_AOSS_QMP_SIZE            0x00001000ULL
#define SM8250_AOSS_QMP_MBOX_LIMIT      0x00000400u
#define QMP_DESC_MAGIC                  0x4D41494Cu  // "MAIL"
#define QMP_DESC_VERSION                1u
#define QMP_DESC_MAGIC_OFF              0x00u
#define QMP_DESC_VERSION_OFF            0x04u
#define QMP_DESC_FEATURES_OFF           0x08u
#define QMP_DESC_UCORE_LINK_STATE_OFF   0x0Cu
#define QMP_DESC_UCORE_LINK_ACK_OFF     0x10u
#define QMP_DESC_UCORE_CH_STATE_OFF     0x14u
#define QMP_DESC_UCORE_CH_ACK_OFF       0x18u
#define QMP_DESC_UCORE_MBOX_SIZE_OFF    0x1Cu
#define QMP_DESC_UCORE_MBOX_OFF         0x20u
#define QMP_DESC_MCORE_LINK_STATE_OFF   0x24u
#define QMP_DESC_MCORE_LINK_ACK_OFF     0x28u
#define QMP_DESC_MCORE_CH_STATE_OFF     0x2Cu
#define QMP_DESC_MCORE_CH_ACK_OFF       0x30u
#define QMP_DESC_MCORE_MBOX_SIZE_OFF    0x34u
#define QMP_DESC_MCORE_MBOX_OFF         0x38u
#define QMP_STATE_UP                    0x0000FFFFu
#define QMP_STATE_DOWN                  0xFFFF0000u
#define QMP_MSG_MAX_LEN                 96u

// SM8250 TLMM tile physical addresses (from pinctrl@f000000 & pinctrl-sm8250)
#define SM8250_TLMM_WEST_PHYS           0x0F100000ULL
#define SM8250_TLMM_SOUTH_PHYS          0x0F500000ULL
#define SM8250_TLMM_NORTH_PHYS          0x0F900000ULL
#define SM8250_TLMM_TILE_SIZE           0x00100000ULL
#define SM8250_TLMM_GPIO_STRIDE         0x00001000u
#define SM8250_TLMM_GPIO_CFG_OFF        0x0000u
#define SM8250_TLMM_GPIO_IN_OUT_OFF     0x0004u
#define SM8250_TLMM_GPIO_ID_STATUS_OFF  0x0010u

// Tertiary TDM TLMM WEST pins (from fdt-live.dts tert_tdm)
#define ENUMA_TERT_TDM_GPIO_SCK         133u
#define ENUMA_TERT_TDM_GPIO_DIN         134u
#define ENUMA_TERT_TDM_GPIO_WS          135u
#define ENUMA_TERT_TDM_GPIO_DOUT        137u

// TZ PAS (Peripheral Authentication Service) SMC64 STD SIP IDs & arginfo
#define TZ_PIL_INIT_ID                  0x42000201u
#define TZ_PIL_MEM_ID                   0x42000202u
#define TZ_PIL_AUTH_RESET_ID            0x42000205u
#define TZ_PIL_SHUTDOWN_ID              0x42000206u
#define TZ_PIL_INIT_ARGINFO             0x82u // 2 args: (VAL, RW_PTR)
#define TZ_PIL_MEM_ARGINFO              0x03u // 3 args: (VAL, VAL, VAL)
#define TZ_PIL_AUTH_ARGINFO             0x01u // 1 arg:  (VAL)
#define TZ_PIL_SHUTDOWN_ARGINFO         0x01u // 1 arg:  (VAL)

// SMEM TOC / Partition constants (Qualcomm SMEM v12)
#define SMEM_TOC_OFFSET                 (SM8250_SMEM_SIZE - 0x1000u)
#define SMEM_TOC_MAGIC                  0x434F5424u  // "$TOC"
#define SMEM_TOC_MAX_ENTRIES            32u
#define SMEM_PTABLE_MAGIC               0x4D454D24u  // "$MEM" (legacy) / 0x54525024 "$PRT"
#define SMEM_PART_MAGIC                 0x54525024u  // "$PRT"
#define SMEM_ENTRY_CANARY               0xA5A5u
#define SMEM_HOST_APPS                  0u
#define SMEM_HOST_ADSP                  2u
// SM8250 cmd-db & apps_rsc DRV2 for LPASS proxy ARC rails (lcx.lvl, lmx.lvl)
#define SM8250_LPASS_CMD_DB_PHYS        0x80860000ULL
#define SM8250_LPASS_CMD_DB_SIZE        0x00020000ULL
#define SM8250_LPASS_RSC_DRV2_PHYS      0x18220000ULL
#define SM8250_LPASS_RSC_DRV2_SIZE      0x00010000ULL
#define SM8250_LPASS_ARC_CORNER_TURBO   0x0180u

// SMP2P SMEM items between APPS and ADSP (verified fdt-live.dts:18418: qcom,smem = <443 429>)
#define SMEM_HOST_GLOBAL                0xFFFEu
#define SMEM_ADSP_CRASH_REASON          0x1A7u  // 423 (SM8250_LPASS_SMEM_ID)
#define SMEM_ITEM_SMP2P_ADSP_OUT        443u
#define SMEM_ITEM_SMP2P_ADSP_IN         429u
#define SMEM_ITEM_GLINK_XPRT_DESC       478u
#define SMEM_ITEM_GLINK_TX_FIFO         479u
#define SMEM_ITEM_GLINK_RX_FIFO         480u

// SMP2P SMEM item header & ADSP status bits
#define SM8250_SMP2P_MAGIC              0x504D5324u  // "$SMP"
#define SM8250_SMP2P_MAX_ENTRIES        16u
#define SM8250_SMP2P_ITEM_SIZE          (20u + SM8250_SMP2P_MAX_ENTRIES * 20u) // 340 bytes
#define SM8250_SMP2P_BIT_FATAL          (1u << 0)
#define SM8250_SMP2P_BIT_READY          (1u << 1)
#define SM8250_SMP2P_BIT_HANDOVER       (1u << 2)
#define SM8250_SMP2P_BIT_STOP_ACK       (1u << 3)

// GLINK native SMEM transport protocol (8-byte struct glink_msg wire header)
#define SM8250_GLINK_LABEL_LPASS        "lpass"
#define SM8250_APR_GLINK_CHANNEL        "apr_audio_svc"
#define GLINK_HDR_SIZE                  8u
#define GLINK_CMD_VERSION               0u
#define GLINK_CMD_VERSION_ACK           1u
#define GLINK_CMD_OPEN                  2u
#define GLINK_CMD_CLOSE                 3u
#define GLINK_CMD_OPEN_ACK              4u
#define GLINK_CMD_RX_INTENT             5u
#define GLINK_CMD_RX_DONE               6u
#define GLINK_CMD_RX_INTENT_REQ         7u
#define GLINK_CMD_RX_INTENT_REQ_ACK     8u
#define GLINK_CMD_TX_DATA               9u
#define GLINK_CMD_TX_DATA_CONT          10u
#define GLINK_CMD_CLOSE_ACK             11u
#define GLINK_CMD_RX_DONE_W_REUSE       14u
#define GLINK_MAX_REMOTE_INTENTS        32u

// PIL ELF constants
#define PIL_MAX_SEGMENTS                32u

// APR v2 constants
#define APR_PKT_VER                     0x0u
#define APR_HDR_SIZE                    20u
#define APR_HDR_LEN_WORDS               (APR_HDR_SIZE / 4u)
// Linux include/linux/soc/qcom/apr.h exact message types
#define APR_MSG_TYPE_EVENT              0x0u
#define APR_MSG_TYPE_CMD_RSP            0x1u
#define APR_MSG_TYPE_SEQ_CMD            0x2u
#define APR_MSG_TYPE_NSEQ_CMD           0x3u

#define APR_DOMAIN_ADSP                 0x04u
#define APR_DOMAIN_APPS                 0x05u
#define APR_SVC_ADSP_CORE               0x03u
#define APR_SVC_ADSP_AFE                0x04u
#define APR_SVC_ADSP_ASM                0x07u
#define APR_SVC_ADSP_ADM                0x08u

// AVCS / Q6Core opcodes (APR_SVC_ADSP_CORE) & universal APR basic response
#define AVCS_CMD_GET_FWK_VERSION        0x0001292Cu
#define AVCS_CMDRSP_GET_FWK_VERSION     0x0001292Du
#define APR_BASIC_RSP_RESULT            0x000110E8u

// Linux 6.18.54 sm8250.dtsi:6058 & q6asm-dai.c:35,435,1308:
// q6asmdai iommus = <&apps_smmu 0x1801 0x0>, SID_MASK_DEFAULT = 0xF -> sid = 1.
// ADSP encodes bits[35:32] of 64-bit DMA phys_addr as SID low nibble (0x1800 | sid).
#define SM8250_ADSP_AUDIO_SMMU_SID_HI   (1ULL << 32)

// Q6AFE Tertiary TDM Port IDs (from fdt-live.dts qcom,msm-dai-tdm-tert-rx/tx)
#define AFE_PORT_ID_TERTIARY_TDM_RX_0   0x9020u
#define AFE_PORT_ID_TERTIARY_TDM_TX_0   0x9021u
#define AFE_PORT_ID_TERTIARY_TDM_RX_1   0x9022u
#define AFE_PORT_ID_TERTIARY_TDM_TX_1   0x9023u
#define AFE_TDM_GROUP_ID_TERT_RX        0x9120u
#define AFE_TDM_GROUP_ID_TERT_TX        0x9121u
#define AFE_PORT_ID_TX_CODEC_DMA_TX_3   0xB037u

// Q6AFE opcodes & param IDs
#define AFE_PORT_CMD_DEVICE_START       0x000100E5u
#define AFE_PORT_CMD_DEVICE_STOP        0x000100E6u
#define AFE_PORT_CMD_SET_PARAM_V2       0x000100EFu
#define AFE_SVC_CMD_SET_PARAM           0x000100F3u
#define AFE_SVC_CMD_HW_VOTE             0x000100F4u
#define AFE_SVC_CMDRSP_HW_VOTE          0x000100F5u
#define AFE_HW_VOTE_BLOCK_MACRO         3u
#define AFE_HW_VOTE_BLOCK_DCODEC        4u
#define AFE_MODULE_AUDIO_DEV_INTERFACE  0x0001020Cu
#define AFE_MODULE_TDM                  0x0001028Au
#define AFE_MODULE_CLOCK_SET            0x0001028Fu
#define AFE_PARAM_ID_CLOCK_SET          0x00010290u
#define AFE_PARAM_ID_PORT_SLOT_MAPPING_CONFIG 0x00010297u
#define AFE_PARAM_ID_TDM_CONFIG         0x0001029Du
#define AFE_PARAM_ID_CDC_DMA_CONFIG     0x000102B8u
#define AFE_API_VERSION_SLOT_MAPPING_CONFIG 0x1u
#define AFE_API_VERSION_TDM_CONFIG      0x1u
#define AFE_API_VERSION_CDC_DMA_CONFIG  0x1u
#define Q6AFE_LPASS_CLK_ID_TER_TDM_IBIT 0x00000204u
#define Q6AFE_LPASS_CLK_ID_VA_CORE_MCLK     0x0000030Bu
#define Q6AFE_LPASS_CLK_ID_TX_CORE_MCLK     0x0000030Cu
#define Q6AFE_LPASS_CLK_ID_TX_CORE_NPL_MCLK 0x0000030Du
#define Q6AFE_LPASS_CLK_ID_VA_CORE_NPL_MCLK 0x00000310u
#define Q6AFE_LPASS_CLK_ATTR_COUPLE_NO  0x1u

// TCSR hardware spinlock 3 for SMEM allocation (from fdt-live.dts: syscon 0x1f40000, stride 0x1000)
#define SM8250_TCSR_HWLOCK_SMEM_PHYS    0x01F43000ULL
#define SM8250_TCSR_HWLOCK_SIZE         0x00001000ULL

// Q6ASM / Q6ADM opcodes & memory map commands
#define ADSP_MEMORY_MAP_SHMEM8_4K_POOL  3u
#define ASM_STREAM_CMD_CLOSE            0x00010BCDu
#define ASM_STREAM_CMD_PAUSE            0x00010BD3u
#define ASM_STREAM_CMD_SET_ENCDEC_PARAM 0x00010C10u
#define ASM_NULL_POPP_TOPOLOGY          0x00010C68u
#define ASM_CMD_SHARED_MEM_MAP_REGIONS  0x00010D92u
#define ASM_CMDRSP_SHARED_MEM_MAP_REGIONS 0x00010D93u
#define ASM_CMD_SHARED_MEM_UNMAP_REGIONS 0x00010D94u
#define ASM_DATA_CMD_MEDIA_FMT_UPDATE_V2 0x00010D98u
#define ASM_DATA_EVENT_WRITE_DONE_V2    0x00010D99u
#define ASM_PARAM_ID_ENCDEC_ENC_CFG_BLK_V2 0x00010DA3u
#define ASM_MEDIA_FMT_MULTI_CHANNEL_PCM_V2 0x00010DA5u
#define ASM_SESSION_CMD_RUN_V2          0x00010DAAu
#define ASM_DATA_CMD_WRITE_V2           0x00010DABu
#define ASM_DATA_CMD_READ_V2            0x00010DACu
#define ASM_DATA_EVENT_READ_DONE_V2     0x00010D9Au
#define ASM_STREAM_CMD_OPEN_WRITE_V3    0x00010DB3u
#define ASM_STREAM_CMD_OPEN_READ_V3     0x00010DB4u
#define ASM_BASIC_RSP_RESULT            0x000110E8u
#define ADM_CMD_MATRIX_MAP_ROUTINGS_V5  0x00010325u
#define ADM_CMD_DEVICE_OPEN_V5          0x00010326u
#define ADM_CMD_DEVICE_CLOSE_V5         0x00010327u
#define ADM_CMDRSP_DEVICE_OPEN_V5       0x00010329u
#define ADM_BASIC_RSP_RESULT            0x000110E8u
#define ADM_CMD_DEVICE_OPEN_MODE_RX     1u
#define ADM_CMD_DEVICE_OPEN_MODE_TX     2u
#define ADM_MATRIX_ID_AUDIO_RX          0u
#define ADM_MATRIX_ID_AUDIO_TX          1u

// TDM sync/format constants (matching fdt-live.dts qcom,msm-dai-tdm-tert-rx)
#define AFE_TDM_SYNC_SHORT              0u
#define AFE_TDM_SYNC_LONG               1u
#define AFE_TDM_SYNC_SRC_INTERNAL       1u
#define AFE_TDM_DATA_FORMAT_LINEAR      0u

// Error codes
#define LPASS_OK                        0
#define LPASS_ERR_PARAM                 (-22)
#define LPASS_ERR_STATE                 (-16)
#define LPASS_ERR_IO                    (-5)
#define LPASS_ERR_NOMEM                 (-12)
#define LPASS_ERR_PROTO                 (-71)
#define LPASS_ERR_NOENT                 (-2)

enum sm8250_lpass_state {
    LPASS_STATE_UNINIT = 0,
    LPASS_STATE_PIL_READY,
    LPASS_STATE_GLINK_OPEN,
    LPASS_STATE_APR_READY,
    LPASS_STATE_AFE_STARTED,
    LPASS_STATE_ASM_RUNNING,
};

struct apr_pkt_hdr {
    uint16_t hdr_field;   // [3:0]=ver, [7:4]=hdr_size(words), [9:8]=msg_type
    uint16_t pkt_size;    // total bytes including 20-byte header
    uint8_t src_svc;
    uint8_t src_domain;
    uint16_t src_port;
    uint8_t dest_svc;
    uint8_t dest_domain;
    uint16_t dest_port;
    uint32_t token;
    uint32_t opcode;
};

struct q6afe_tdm_cfg {
    uint16_t port_id;
    uint32_t sample_rate;       // 48000
    uint16_t bit_width;         // 16 or 24
    uint16_t num_channels;      // 8 for 8x CS35L41
    uint16_t nslots_per_frame;  // 8
    uint16_t slot_width;        // 32
    uint32_t slot_mask;         // 0xFF for 8 slots
    uint16_t sync_mode;         // 0 = short sync
    uint16_t sync_src;          // 1 = internal
    uint16_t invert_sync;       // 1 from fdt-live.dts
    uint16_t data_delay;        // 1 from fdt-live.dts
};

struct glink_smem_ring {
    uint8_t *tx_fifo;
    uint32_t tx_size;
    volatile uint32_t *tx_head_ptr; // points into SMEM desc or shadow tx_head
    volatile uint32_t *tx_tail_ptr; // points into SMEM desc or shadow tx_tail
    uint32_t tx_head;
    uint32_t tx_tail;
    const uint8_t *rx_fifo;
    uint32_t rx_size;
    volatile uint32_t *rx_head_ptr; // points into SMEM desc or shadow rx_head
    volatile uint32_t *rx_tail_ptr; // points into SMEM desc or shadow rx_tail
    uint32_t rx_head;
    uint32_t rx_tail;
    uint32_t local_cid;
    uint32_t remote_cid;
    uint32_t local_intent_id;
    uint32_t remote_intent_id;
    uint32_t remote_intent_size;
    uint32_t remote_iids[GLINK_MAX_REMOTE_INTENTS];
    uint32_t remote_isizes[GLINK_MAX_REMOTE_INTENTS];
    uint8_t remote_iid_head;
    uint8_t remote_iid_tail;
    uint8_t version_acked;
    uint8_t channel_open;
    uint8_t remote_intent_ready;
    uint8_t q6core_ready;
    uint32_t rx_done_reuse_cnt;
    uint32_t rx_tx_data_cnt;
    uint32_t rx_tx_data_other_cnt;
    uint32_t rx_proto_err_cnt;
    uint32_t apr_decode_err_cnt;
    char target_chan[32];
    void (*poll_delay_us)(void *ctx, uint32_t us);
    void *poll_delay_ctx;
};

struct sm8250_pas_ops {
    void *ctx;
    int (*smc_call)(void *ctx, uint32_t func_id, uint32_t arginfo,
                    uint64_t a0, uint64_t a1, uint64_t a2,
                    int64_t *out_r0, uint64_t *out_r1);
    void (*delay_us)(void *ctx, uint32_t us);
};

struct pil_elf_seg {
    uint32_t seg_index;
    uint64_t file_offset;
    uint64_t paddr;
    uint64_t region_offset;
    uint64_t filesz;
    uint64_t memsz;
    uint32_t flags;
};

struct pil_elf_plan {
    uint8_t elf_class;          // 1 = ELF32, 2 = ELF64
    uint32_t relocate;          // non-zero if QCOM_PBT_RELOC_BIT (0x08000000) set
    uint32_t has_hash;
    uint64_t entry_addr;
    uint64_t ehdr_bytes;
    uint64_t hash_offset;
    uint64_t hash_bytes;
    uint64_t meta_bytes;
    uint64_t min_paddr;
    uint64_t max_paddr;
    uint64_t span_size;
    uint32_t seg_count;
    struct pil_elf_seg segs[PIL_MAX_SEGMENTS];
};

struct sm8250_lpass_transport_ops {
    void *ctx;
    int (*pil_boot_adsp)(void *ctx);
    int (*glink_open)(void *ctx, const char *edge, const char *chan);
    int (*send_apr)(void *ctx, const uint8_t *pkt, size_t len);
    int (*recv_apr)(void *ctx, uint8_t *buf, size_t cap, size_t *out_len);
    void (*ring_ipcc)(void *ctx, uint32_t client_id, uint32_t signal_id);
    void (*delay_us)(void *ctx, unsigned us);
};

// PIL boot diagnostic substep codes
enum sm8250_pil_substep {
    PIL_SUBSTEP_NONE = 0,
    PIL_SUBSTEP_VFS_LOAD = 1,
    PIL_SUBSTEP_ELF_PLAN = 2,
    PIL_SUBSTEP_ELF_BOUNDS = 3,
    PIL_SUBSTEP_META_ALLOC = 4,
    PIL_SUBSTEP_PAS_INIT = 5,
    PIL_SUBSTEP_PAS_MEM_SETUP = 6,
    PIL_SUBSTEP_SEG_COPY = 7,
    PIL_SUBSTEP_PAS_AUTH_RESET = 8,
    PIL_SUBSTEP_SMP2P_WAIT = 9,
    PIL_SUBSTEP_GLINK_DISCOVER = 10,
    PIL_SUBSTEP_GLINK_HANDSHAKE = 11,
    PIL_SUBSTEP_READY = 12,
};

struct sm8250_lpass_audio {
    const struct sm8250_lpass_transport_ops *ops;
    enum sm8250_lpass_state state;
    struct q6afe_tdm_cfg tdm;
    uint32_t next_token;
    uint16_t asm_session_id;
    uint16_t asm_stream_id;
    uint16_t adm_copp_id;
    uint16_t active_channels;
    uint32_t mem_map_handle;
    uint32_t frames_submitted;
    uint32_t frames_completed;
    uint32_t last_rsp_status;
    uint32_t last_rx_opcode;
    uint32_t apr_tx_count;
    uint32_t apr_rx_count;
    uint32_t apr_decode_err_cnt;
    uint8_t q6core_ready;
    uint8_t *pcm_dma_va;
    uint64_t pcm_dma_phys;
    uint32_t pcm_dma_size;
    uint32_t pcm_periods_sent;
    // PIL / PAS diagnostics
    uint32_t pil_substep;
    int32_t pas_last_r0;
    uint32_t pas_last_r1;
    uint32_t smp2p_last_bits;
    int32_t rail_last_rc;
    int32_t qmp_last_rc;
    uint32_t qmp_diag_flags;
    // TX capture stream state (Bolero DMIC / TX_CDC_DMA_TX_3)
    uint8_t tx_active;
    uint8_t tx_in_flight;
    uint8_t tx_clocks_on;
    uint8_t tx_substep;
    uint16_t tx_afe_port_id;
    uint16_t tx_asm_session_id;
    uint16_t tx_asm_stream_id;
    uint16_t tx_adm_copp_id;
    uint32_t tx_mem_map_handle;
    uint32_t tx_frames_submitted;
    uint32_t tx_frames_completed;
    uint32_t tx_last_read_bytes;
    uint32_t tx_last_read_frames;
};

// IPCC doorbell & TLMM pinmux helpers
void sm8250_ipcc_ring_doorbell(volatile uint32_t *ipcc_base,
                               uint32_t client_id, uint32_t signal_id);
volatile uint32_t *sm8250_tlmm_find_tile(volatile uint32_t *west,
                                         volatile uint32_t *south,
                                         volatile uint32_t *north,
                                         uint32_t gpio);
void sm8250_tlmm_config_pin(volatile uint32_t *tile_base, uint32_t gpio,
                            uint32_t func, uint32_t pull, uint32_t drv_val,
                            int oe, int out_high);
int sm8250_tlmm_config_tert_tdm(volatile uint32_t *tlmm_west_base, int active);
int sm8250_tlmm_config_tert_tdm_tiles(volatile uint32_t *west,
                                      volatile uint32_t *south,
                                      volatile uint32_t *north,
                                      int active);

// TZ PAS PIL SMC helpers
int sm8250_tz_smc_default(void *ctx, uint32_t func_id, uint32_t arginfo,
                          uint64_t a0, uint64_t a1, uint64_t a2,
                          int64_t *out_r0, uint64_t *out_r1);
int sm8250_pas_call_ex(const struct sm8250_pas_ops *pas, uint32_t func_id,
                       uint32_t arginfo, uint64_t a0, uint64_t a1, uint64_t a2,
                       int64_t *out_r0, uint64_t *out_r1);
int sm8250_pas_init_image(const struct sm8250_pas_ops *pas, uint32_t pas_id,
                          uint64_t mdt_phys);
int sm8250_pas_mem_setup(const struct sm8250_pas_ops *pas, uint32_t pas_id,
                         uint64_t region_phys, uint64_t region_size);
int sm8250_pas_auth_and_reset(const struct sm8250_pas_ops *pas, uint32_t pas_id);
int sm8250_pas_shutdown(const struct sm8250_pas_ops *pas, uint32_t pas_id);

// TCSR hardware spinlock, AOSS QMP mailbox & SMP2P helpers
int sm8250_tcsr_hwlock_try_lock(volatile uint32_t *lock_reg, unsigned tries);
void sm8250_tcsr_hwlock_unlock(volatile uint32_t *lock_reg);
int sm8250_qmp_send(volatile uint32_t *qmp_msgram, volatile uint32_t *ipcc_base,
                    const char *msg, void (*delay_us)(void *, unsigned),
                    void *delay_ctx, unsigned max_polls);
int sm8250_lpass_vote_arc_rails(const uint8_t *cmd_db, size_t cmd_db_bytes,
                                volatile uint32_t *rsc_base, uint16_t target_vlvl,
                                void (*delay_us)(void *ctx, uint32_t us), void *delay_ctx);

int sm8250_qmp_send_adsp_load_state(volatile uint32_t *qmp_msgram,
                                    volatile uint32_t *ipcc_base,
                                    int on, void (*delay_us)(void *, unsigned),
                                    void *delay_ctx, unsigned max_polls);
int sm8250_smp2p_read_bits(const uint8_t *part_base, uint32_t part_size,
                           uint16_t item_id, uint32_t *out_bits);
int sm8250_smp2p_init_outbound(uint8_t *part_base, uint32_t part_size,
                               uint16_t item_id, uint16_t local_pid,
                               uint16_t remote_pid,
                               uint32_t *out_offset, uint32_t *out_size);

// SMEM TOC, partition lookup & allocation
int sm8250_smem_find_partition(const uint8_t *smem_base, size_t smem_size,
                               uint16_t host0, uint16_t host1,
                               uint32_t *out_offset, uint32_t *out_size);
int sm8250_smem_find_item(const uint8_t *part_base, size_t part_size,
                          uint16_t item_id, uint32_t *out_offset,
                          uint32_t *out_size);
int sm8250_smem_alloc_item(uint8_t *part_base, size_t part_size,
                           uint16_t item_id, uint32_t req_size,
                           uint32_t *out_offset, uint32_t *out_size);

// GLINK SMEM ring buffer transport (desc_base = SMEM item 478, or NULL for shadow pointers)
int glink_smem_ring_init(struct glink_smem_ring *ring,
                         volatile uint32_t *desc_base,
                         uint8_t *tx_fifo, uint32_t tx_size,
                         const uint8_t *rx_fifo, uint32_t rx_size);
int glink_smem_send_version(struct glink_smem_ring *ring, uint32_t version,
                            uint32_t features);
int glink_smem_send_open(struct glink_smem_ring *ring, uint32_t local_cid,
                         const char *chan_name);
int glink_smem_send_rx_intent(struct glink_smem_ring *ring, uint32_t intent_id,
                              uint32_t size);
int glink_smem_send_rx_intent_req(struct glink_smem_ring *ring, uint32_t size);
int glink_smem_send_rx_done(struct glink_smem_ring *ring, uint32_t local_cid,
                            uint32_t intent_id);
int glink_smem_send_tx_data(struct glink_smem_ring *ring, const uint8_t *apr_pkt,
                            size_t len);
int glink_smem_poll_rx(struct glink_smem_ring *ring, uint8_t *out_apr,
                       size_t cap, size_t *out_apr_len, uint16_t *out_cmd);
int glink_smem_handshake(struct glink_smem_ring *ring, uint32_t local_cid,
                         const char *chan_name,
                         void (*ring_doorbell)(void *), void *doorbell_ctx,
                         unsigned max_polls);

// ADSP PIL ELF32/ELF64 .mdt segment planner & file-bounds validator
int pil_elf_plan_segments(const uint8_t *mdt_buf, size_t mdt_len,
                          uint64_t region_phys, uint64_t region_size,
                          struct pil_elf_plan *out_plan);
int pil_elf_validate_file_bounds(const struct pil_elf_plan *plan, size_t file_len);

// APR packet helpers
uint16_t apr_make_hdr_field(uint8_t msg_type, uint8_t hdr_bytes);
int apr_encode_packet(uint8_t *out, size_t cap, const struct apr_pkt_hdr *hdr,
                      const void *payload, size_t payload_len, size_t *out_len);
int apr_decode_header(const uint8_t *pkt, size_t len, struct apr_pkt_hdr *out_hdr);

// Q6Core / Q6AFE / Q6ADM / Q6ASM payload builders
int q6core_build_get_fwk_version(uint8_t *out, size_t cap, uint32_t token,
                                 size_t *out_len);
int q6afe_build_clock_set(uint8_t *out, size_t cap, uint32_t token,
                          uint16_t port_id, uint32_t clk_id,
                          uint32_t freq_hz, uint32_t enable, size_t *out_len);
int q6afe_build_hw_vote(uint8_t *out, size_t cap, uint32_t token,
                        uint32_t block_id, uint32_t enable, size_t *out_len);
int q6afe_build_tdm_set_param(uint8_t *out, size_t cap, uint32_t token,
                              const struct q6afe_tdm_cfg *cfg, size_t *out_len);
int q6afe_build_tdm_slot_mapping(uint8_t *out, size_t cap, uint32_t token,
                                 const struct q6afe_tdm_cfg *cfg, size_t *out_len);
int q6afe_build_cdc_dma_set_param(uint8_t *out, size_t cap, uint32_t token,
                                  uint16_t port_id, uint32_t sample_rate,
                                  uint16_t channels, uint16_t bit_width,
                                  uint32_t active_ch_mask, size_t *out_len);
int q6afe_build_port_cmd(uint8_t *out, size_t cap, uint32_t token,
                         uint16_t port_id, uint32_t opcode, size_t *out_len);
int q6adm_build_device_open_v5_mode(uint8_t *out, size_t cap, uint32_t token,
                                    uint16_t afe_port_id, uint16_t mode,
                                    uint16_t channels, uint32_t sample_rate,
                                    uint16_t bits_per_sample, size_t *out_len);
int q6adm_build_device_open_v5(uint8_t *out, size_t cap, uint32_t token,
                               uint16_t afe_port_id, uint16_t channels,
                               uint32_t sample_rate, uint16_t bits_per_sample,
                               size_t *out_len);
int q6adm_build_matrix_map_routings_v5_dir(uint8_t *out, size_t cap, uint32_t token,
                                           uint32_t matrix_id, uint16_t session_id,
                                           uint16_t copp_id, size_t *out_len);
int q6adm_build_matrix_map_routings_v5(uint8_t *out, size_t cap, uint32_t token,
                                       uint16_t session_id, uint16_t copp_id,
                                       size_t *out_len);
int q6adm_build_device_close_v5(uint8_t *out, size_t cap, uint32_t token,
                                uint16_t copp_id, size_t *out_len);
int q6asm_build_enc_cfg_pcm_v2(uint8_t *out, size_t cap, uint32_t token,
                               uint16_t session_id, uint16_t stream_id,
                               uint32_t sample_rate, uint16_t channels,
                               uint16_t bits_per_sample, size_t *out_len);
int q6asm_build_pause(uint8_t *out, size_t cap, uint32_t token,
                      uint16_t session_id, uint16_t stream_id, size_t *out_len);
int q6asm_build_mem_map_regions(uint8_t *out, size_t cap, uint32_t token,
                                uint16_t session_id, uint64_t phys_addr,
                                uint32_t size_bytes, size_t *out_len);
int q6asm_build_mem_unmap_regions(uint8_t *out, size_t cap, uint32_t token,
                                  uint16_t session_id, uint32_t mem_map_handle,
                                  size_t *out_len);
int q6asm_build_open_write_v3(uint8_t *out, size_t cap, uint32_t token,
                              uint16_t session_id, uint16_t stream_id,
                              uint32_t sample_rate, uint16_t channels,
                              uint16_t bits_per_sample, size_t *out_len);
int q6asm_build_open_read_v3(uint8_t *out, size_t cap, uint32_t token,
                             uint16_t session_id, uint16_t stream_id,
                             uint32_t sample_rate, uint16_t channels,
                             uint16_t bits_per_sample, size_t *out_len);
int q6asm_build_media_fmt_update_v2(uint8_t *out, size_t cap, uint32_t token,
                                    uint16_t session_id, uint16_t stream_id,
                                    uint32_t sample_rate, uint16_t channels,
                                    uint16_t bits_per_sample, size_t *out_len);
int q6asm_build_run_v2(uint8_t *out, size_t cap, uint32_t token,
                       uint16_t session_id, uint16_t stream_id, size_t *out_len);
int q6asm_build_write_v2(uint8_t *out, size_t cap, uint32_t token,
                         uint16_t session_id, uint16_t stream_id,
                         uint32_t mem_map_handle, uint64_t phys_addr,
                         uint32_t size_bytes, uint32_t flags, size_t *out_len);
int q6asm_build_read_v2(uint8_t *out, size_t cap, uint32_t token,
                        uint16_t session_id, uint16_t stream_id,
                        uint32_t mem_map_handle, uint64_t phys_addr,
                        uint32_t size_bytes, uint32_t seq_id, size_t *out_len);
int q6asm_build_close(uint8_t *out, size_t cap, uint32_t token,
                      uint16_t session_id, uint16_t stream_id, size_t *out_len);

// High-level LPASS audio lifecycle & test-tone PCM generator
void sm8250_lpass_audio_init(struct sm8250_lpass_audio *ctx,
                             const struct sm8250_lpass_transport_ops *ops);
int sm8250_lpass_audio_bringup(struct sm8250_lpass_audio *ctx);
int sm8250_lpass_audio_probe_q6core(struct sm8250_lpass_audio *ctx);
int sm8250_lpass_audio_start_tdm(struct sm8250_lpass_audio *ctx,
                                 const struct q6afe_tdm_cfg *cfg);
int sm8250_lpass_audio_map_pcm_buffer(struct sm8250_lpass_audio *ctx,
                                      uint64_t phys_addr, uint32_t size_bytes);
int sm8250_lpass_audio_unmap_pcm_buffer(struct sm8250_lpass_audio *ctx);
int sm8250_lpass_audio_open_and_run_pcm(struct sm8250_lpass_audio *ctx,
                                        uint32_t sample_rate,
                                        uint16_t channels,
                                        uint16_t bits_per_sample);
int sm8250_lpass_audio_submit_pcm(struct sm8250_lpass_audio *ctx,
                                  uint64_t phys_addr, uint32_t size_bytes);
int sm8250_lpass_audio_handle_apr_rx(struct sm8250_lpass_audio *ctx,
                                     const uint8_t *pkt, size_t len);
int sm8250_lpass_audio_stop(struct sm8250_lpass_audio *ctx);

// TX capture lifecycle (Bolero DMIC / TX_CDC_DMA_TX_3 -> Q6AFE/Q6ADM/Q6ASM READ_V2)
int sm8250_lpass_audio_map_tx_buffer(struct sm8250_lpass_audio *ctx,
                                     uint64_t phys_addr, uint32_t size_bytes);
int sm8250_lpass_audio_unmap_tx_buffer(struct sm8250_lpass_audio *ctx);
int sm8250_lpass_audio_enable_bolero_clocks(struct sm8250_lpass_audio *ctx,
                                            uint16_t afe_port_id);
int sm8250_lpass_audio_start_tx_capture(struct sm8250_lpass_audio *ctx,
                                        uint16_t afe_port_id,
                                        uint32_t sample_rate,
                                        uint16_t channels,
                                        uint16_t bits_per_sample,
                                        uint32_t active_ch_mask);
int sm8250_lpass_audio_submit_capture_buf(struct sm8250_lpass_audio *ctx,
                                          uint64_t phys_addr,
                                          uint32_t size_bytes);
int sm8250_lpass_audio_stop_tx_capture(struct sm8250_lpass_audio *ctx);

// Pure-integer 48kHz multi-channel S16LE test tone generator (no libm required).
int enuma_audio_generate_test_tone_s16(int16_t *pcm_out, size_t frames,
                                       uint16_t channels, uint32_t sample_rate,
                                       uint32_t freq_hz, int16_t amplitude);

// Stereo S16LE [L, R] -> 8-channel CS35L41 TDM S16LE [L, L, L, L, R, R, R, R] expansion
// and ping-pong DMA + Q6ASM WRITE_V2 streaming helper.
void sm8250_audio_stereo_to_tdm8(const int16_t *stereo_in, int16_t *tdm8_out,
                                 uint32_t frames, int muted);
int sm8250_lpass_stream_write_tdm8(struct sm8250_lpass_audio *lpass,
                                   const int16_t *tdm8_pcm,
                                   uint32_t frames,
                                   uint32_t period_idx);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_SM8250_LPASS_AUDIO_H
