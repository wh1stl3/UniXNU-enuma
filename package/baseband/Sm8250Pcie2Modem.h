// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250 (kona) PCIe2 Root Complex, cmd-db/RSC VRM, GCC/GDSC, TLMM, QMP PHY, SMMU, DWC iATU/ECAM & SDX55M mdm0 sideband HAL for enuma.
#ifndef ENUMA_SM8250_PCIE2_MODEM_H
#define ENUMA_SM8250_PCIE2_MODEM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Verified against .cache/firmware/fdt-live.dts (qcom,pcie@1c10000).
#define SM8250_PCIE2_PARF_PHYS          0x01C10000ULL
#define SM8250_PCIE2_PARF_SIZE          0x00003000ULL
#define SM8250_PCIE2_PHY_PHYS           0x01C16000ULL
#define SM8250_PCIE2_PHY_SIZE           0x00002000ULL
#define SM8250_PCIE2_DM_CORE_PHYS       0x64000000ULL
#define SM8250_PCIE2_DM_CORE_SIZE       0x00001000ULL
#define SM8250_PCIE2_ELBI_PHYS          0x64000F20ULL
#define SM8250_PCIE2_ELBI_SIZE          0x000000A8ULL
#define SM8250_PCIE2_IATU_PHYS          0x64001000ULL
#define SM8250_PCIE2_IATU_SIZE          0x00001000ULL
#define SM8250_PCIE2_CONF_PHYS          0x64100000ULL
#define SM8250_PCIE2_CONF_SIZE          0x00100000ULL
#define SM8250_PCIE2_IO_PHYS            0x64200000ULL
#define SM8250_PCIE2_IO_SIZE            0x00100000ULL
#define SM8250_PCIE2_MEM_PHYS           0x64300000ULL
#define SM8250_PCIE2_MEM_SIZE           0x03D00000ULL

// MSI & GICv3 SPIs (qcom,pcie2_msi@17a10040, interrupts 0x340..0x35f).
#define SM8250_PCIE2_MSI_DOORBELL_PHYS  0x17A10040ULL
#define SM8250_PCIE2_MSI_SPI_BASE       0x0340u
#define SM8250_PCIE2_MSI_COUNT          32u
#define SM8250_PCIE2_GLOBAL_SPI         0x00ECu
#define SM8250_PCIE2_INTA_SPI           0x0122u
#define SM8250_PCIE2_INTB_SPI           0x019Fu
#define SM8250_PCIE2_INTC_SPI           0x01A0u
#define SM8250_PCIE2_INTD_SPI           0x01A1u

// SMMU-500 (apps-smmu@15000000) & PCIe2 StreamIDs (iommu-map = <0x00 .. 0x1d00 1 0x100 .. 0x1d01 1>).
#define SM8250_APPS_SMMU_PHYS           0x15000000ULL
#define SM8250_APPS_SMMU_GR0_SIZE       0x00010000ULL
#define SM8250_SMMU_ID0_OFF             0x0020u
#define SM8250_SMMU_MAX_SMR             128u
#define SM8250_SMMU_SMR(n)              (0x0800u + ((uint32_t)(n) * 4u))
#define SM8250_SMMU_S2CR(n)             (0x0C00u + ((uint32_t)(n) * 4u))
#define SM8250_SMMU_SMR_VALID           (1u << 31)
#define SM8250_SMMU_S2CR_EXIDVALID      (1u << 10)
#define SM8250_SMMU_S2CR_TYPE_TRANS     (0u << 16)
#define SM8250_SMMU_S2CR_TYPE_BYPASS    (1u << 16)
#define SM8250_SMMU_S2CR_TYPE_FAULT     (2u << 16)
#define SM8250_SMMU_S2CR_IDLE_CLEAN     0x00020000u
#define SM8250_PCIE2_SMMU_SID_RC        0x1D00u
#define SM8250_PCIE2_SMMU_SID_EP        0x1D01u
#define SM8250_PCIE2_SMMU_CB_DEFAULT    7u

// Kona TLMM west, south & north tiles (sm8250.dtsi: west=0x0f100000, south=0x0f500000, north=0x0f900000).
#define SM8250_TLMM_WEST_PHYS           0x0F100000ULL
#define SM8250_TLMM_SOUTH_PHYS          0x0F500000ULL
#define SM8250_TLMM_NORTH_PHYS          0x0F900000ULL
#define SM8250_TLMM_TILE_SIZE           0x00300000ULL
#define SM8250_TLMM_GPIO_STRIDE         0x1000u
#define SM8250_TLMM_GPIO_CFG_OFF        0x0000u
#define SM8250_TLMM_GPIO_IN_OUT_OFF     0x0004u
#define SM8250_TLMM_GPIO_ID_STATUS_OFF  0x0010u
#define SM8250_TLMM_CFG_OE              (1u << 9)
#define SM8250_TLMM_CFG_DRV_SHIFT       6u
#define SM8250_TLMM_CFG_DRV_MASK        (0x7u << SM8250_TLMM_CFG_DRV_SHIFT)
#define SM8250_TLMM_CFG_DRV_2MA         0u
#define SM8250_TLMM_CFG_DRV_16MA        7u
#define SM8250_TLMM_CFG_FUNC_MASK       (0xFu << 2)
#define SM8250_TLMM_CFG_PULL_NONE       0u
#define SM8250_TLMM_CFG_PULL_DOWN       1u
#define SM8250_TLMM_CFG_PULL_UP         3u
#define SM8250_TLMM_GPIO_IN_BIT         (1u << 0)
#define SM8250_TLMM_GPIO_OUT_BIT        (1u << 1)

// PCIe2 & SDX55M mdm0 GPIOs verified against .cache/firmware/fdt-live.dts.
#define SM8250_PCIE2_GPIO_PERST         85u   // NORTH, func=0 (gpio), pull-down
#define SM8250_PCIE2_GPIO_CLKREQ        86u   // NORTH, func=1 (pci_e2), pull-up
#define SM8250_PCIE2_GPIO_WAKE          87u   // NORTH, func=0 (gpio), pull-up
#define SM8250_MDM_GPIO_MDM2AP_ERRFATAL 1u    // mdm2ap_errfatal (input, bias-disable)
#define SM8250_MDM_GPIO_MDM2AP_STATUS   3u    // mdm2ap_status (input, bias-disable)
#define SM8250_MDM_GPIO_AP2MDM_STATUS   56u   // ap2mdm_status (output, bias-disable)
#define SM8250_MDM_GPIO_AP2MDM_ERRFATAL 57u   // ap2mdm_errfatal (output, bias-disable)

// cmd-db (0x80860000) & apps_rsc@18200000 (DRV2 = 0x18220000, tcs_offset = 0xd00) for PCIe2 VRM rails.
#define SM8250_CMD_DB_PHYS              0x80860000ULL
#define SM8250_CMD_DB_SIZE              0x00020000ULL
#define SM8250_CMD_DB_MAGIC             0x0C0330DBu
#define SM8250_APPS_RSC_DRV2_PHYS       0x18220000ULL
#define SM8250_APPS_RSC_DRV2_SIZE       0x00010000ULL
#define SM8250_RSC_TCS_OFFSET           0x0D00u
#define SM8250_RSC_TCS_IRQ_EN           0x0000u
#define SM8250_RSC_TCS_IRQ_STS          0x0004u
#define SM8250_RSC_TCS_IRQ_CLR          0x0008u
#define SM8250_RSC_TCS_CTRL             0x0014u
#define SM8250_RSC_TCS_STATUS           0x0018u
#define SM8250_RSC_TCS_CMD_EN           0x001Cu
#define SM8250_RSC_TCS_CMD0_MSGID       0x0030u
#define SM8250_RSC_TCS_CMD0_ADDR        0x0034u
#define SM8250_RSC_TCS_CMD0_DATA        0x0038u
#define SM8250_RSC_TCS_CMD_STRIDE       0x0014u
#define SM8250_VRM_VOLTAGE_OFF          0x0000u
#define SM8250_VRM_ENABLE_OFF           0x0004u

// GCC (0x00100000) registers for PCIe2 GDSC (qcom,gdsc@106004), BCR resets & voted clock branches.
#define SM8250_GCC_PHYS                 0x00100000ULL
#define SM8250_GCC_SIZE                 0x000A0000ULL
#define SM8250_GCC_PCIE2_BCR_OFF        0x00006000u
#define SM8250_GCC_PCIE2_GDSC_OFF       0x00006004u
#define SM8250_GCC_PCIE2_SLV_Q2A_CBCR   0x00006010u
#define SM8250_GCC_PCIE2_SLV_AXI_CBCR   0x00006014u
#define SM8250_GCC_PCIE2_MSTR_AXI_CBCR  0x0000601Cu
#define SM8250_GCC_PCIE2_CFG_AHB_CBCR   0x00006024u
#define SM8250_GCC_PCIE2_AUX_CBCR       0x00006028u
#define SM8250_GCC_PCIE2_PIPE_CBCR      0x0000602Cu
#define SM8250_GCC_PCIE2_AUX_CMD_RCGR   0x00006038u
#define SM8250_GCC_PCIE2_PHY_BCR_OFF    0x0001F01Cu
#define SM8250_GCC_APCS_CLK_ENA_VOTE_2  0x00052010u
#define SM8250_GCC_PCIE_PHY_REFGEN_CBCR 0x0006F034u
// GCC CLKREF_EN layout on SM8250 (gcc-sm8250.c): 0x8C000=UFS, 0x8C004=PCIe0 Wi-Fi, 0x8C008=PCIe1 WiGig, 0x8C00C=PCIe2 Modem.
#define SM8250_GCC_PCIE_MDM_CLKREF_EN   0x0008C00Cu
#define SM8250_GCC_DDRSS_PCIE_TBU_CBCR  0x0008D058u
#define SM8250_GCC_AGGRE_PCIE_TBU_CBCR  0x0009000Cu

#define SM8250_GCC_BCR_BLK_ARES         (1u << 0)
#define SM8250_GCC_GDSC_SW_COLLAPSE     (1u << 0)
#define SM8250_GCC_GDSC_PWR_ON          (1u << 31)
#define SM8250_GCC_CBCR_CLK_ENABLE      (1u << 0)
#define SM8250_GCC_CBCR_CLK_OFF         (1u << 31)

// APCS_CLK_ENA_VOTE_2 (0x52010) bits for PCIe2 branches.
#define SM8250_GCC_PCIE2_SLV_Q2A_VOTE   (1u << 10)
#define SM8250_GCC_PCIE2_SLV_AXI_VOTE   (1u << 11)
#define SM8250_GCC_PCIE2_MSTR_AXI_VOTE  (1u << 12)
#define SM8250_GCC_PCIE2_CFG_AHB_VOTE   (1u << 13)
#define SM8250_GCC_PCIE2_AUX_VOTE       (1u << 14)
#define SM8250_GCC_PCIE2_PIPE_VOTE      (1u << 15)

// PARF, PHY, ELBI & DWC RC/iATU register offsets (aligned with package/wifi/Sm8250Pcie.h).
#define PCIE_PARF_SYS_CTRL              0x0000u
#define PCIE_PARF_SYS_CTRL_CORE_CLK_CGC (1u << 6)
#define PCIE_PARF_PM_CTRL               0x0020u
#define PCIE_PARF_PHY_CTRL              0x0040u
#define PCIE_PARF_PHY_CTRL_PWR_DWN      (1u << 0)
#define PCIE_PARF_PHY_REFCLK            0x004Cu
#define PCIE_PARF_PHY_REFCLK_SSP_EN     (1u << 16)
#define PCIE_PARF_DBI_BASE_ADDR         0x0168u
#define PCIE_PARF_SLV_ADDR_SPACE_SIZE   0x016Cu
#define PCIE_PARF_SLV_ADDR_SPACE_64M    0x04000000u
#define PCIE_PARF_MHI_CLK_RST_CTRL      0x0174u
#define PCIE_PARF_AXI_MSTR_WR_HALT_V2   0x01A8u
#define PCIE_PARF_LTSSM                 0x01B0u
#define PCIE_PARF_SID_OFFSET            0x0234u
#define PCIE_PARF_BDF_TRANSLATE_CFG     0x024Cu
#define PCIE_PARF_DBI_BASE_ADDR_V2      0x0350u
#define PCIE_PARF_DBI_BASE_ADDR_V2_HI   0x0354u
#define PCIE_PARF_SLV_ADDR_SPACE_V2     0x0358u
#define PCIE_PARF_SLV_ADDR_SPACE_V2_HI  0x035Cu
#define PCIE_PARF_NO_SNOOP_OVERRIDE     0x03D4u
#define PCIE_PARF_ATU_BASE_ADDR         0x0634u
#define PCIE_PARF_ATU_BASE_ADDR_HI      0x0638u
#define PCIE_PARF_DEVICE_TYPE           0x1000u
#define PCIE_PARF_DEVICE_TYPE_RC        0x4u
#define PCIE_PARF_BDF_TO_SID_TABLE      0x2000u
#define PCIE_PARF_BDF_TO_SID_CFG        0x2C00u

#define PCIE2_PHY_STATUS_OFF            0x0A14u
#define PCIE2_PHY_STATUS_READY_BIT      (1u << 6)
#define PCIE2_PHY_SEQ_LEN               136u

#define PCIE_ELBI_SYS_CTRL              0x0004u
#define PCIE_ELBI_SYS_CTRL_LTSSM_EN     (1u << 0)
#define PCIE_ELBI_SYS_STTS              0x0008u
#define PCIE_ELBI_XMLH_LINK_UP          (1u << 10)
#define PCIE_ELBI_RDLH_LINK_UP          (1u << 15)

#define PCIE_CAP_LNKCTL2_OFF            0x00A0u
#define PCIE_MISC_CONTROL_1_OFF         0x08BCu
#define PCIE_DBI_RO_WR_EN               (1u << 0)

#define PCIE_IATU_REGION_STRIDE         0x0200u
#define PCIE_IATU_OUTBOUND_CTRL1        0x0000u
#define PCIE_IATU_OUTBOUND_CTRL2        0x0004u
#define PCIE_IATU_OUTBOUND_LWR_BASE     0x0008u
#define PCIE_IATU_OUTBOUND_UPR_BASE     0x000Cu
#define PCIE_IATU_OUTBOUND_LIMIT        0x0010u
#define PCIE_IATU_OUTBOUND_LWR_TARGET   0x0014u
#define PCIE_IATU_OUTBOUND_UPR_TARGET   0x0018u
#define PCIE_IATU_TYPE_MEM              0x00u
#define PCIE_IATU_TYPE_CFG0             0x04u
#define PCIE_IATU_TYPE_CFG1             0x05u
#define PCIE_IATU_CTRL2_ENABLE          (1u << 31)

// Standard PCI config offsets.
#define PCI_VENDOR_ID_OFF               0x00u
#define PCI_COMMAND_OFF                 0x04u
#define PCI_BAR0_OFF                    0x10u
#define PCI_PRIMARY_BUS_OFF             0x18u
#define PCI_MEMORY_BASE_OFF             0x20u
#define PCI_CAP_PTR_OFF                 0x34u
#define PCI_COMMAND_IO                  (1u << 0)
#define PCI_COMMAND_MEMORY              (1u << 1)
#define PCI_COMMAND_MASTER              (1u << 2)
#define PCI_COMMAND_INTX_DISABLE        (1u << 10)

// Error codes.
#define SM8250_PCIE2_OK                 0
#define SM8250_PCIE2_ERR_PARAM          (-1)
#define SM8250_PCIE2_ERR_TIMEOUT        (-2)
#define SM8250_PCIE2_ERR_NODEV          (-3)
#define SM8250_PCIE2_ERR_IO             (-4)
#define SM8250_PCIE2_ERR_NOMEM          (-5)
#define SM8250_PCIE2_ERR_MODEM_FATAL    (-6)

enum sm8250_pcie2_space {
    SM8250_PCIE2_SPACE_PARF = 0,
    SM8250_PCIE2_SPACE_PHY,
    SM8250_PCIE2_SPACE_DM_CORE,
    SM8250_PCIE2_SPACE_ELBI,
    SM8250_PCIE2_SPACE_IATU,
    SM8250_PCIE2_SPACE_CONF,
    SM8250_PCIE2_SPACE_GCC,
    SM8250_PCIE2_SPACE_SMMU,
    SM8250_PCIE2_SPACE_TLMM_WEST,
    SM8250_PCIE2_SPACE_TLMM_SOUTH,
    SM8250_PCIE2_SPACE_TLMM_NORTH,
    SM8250_PCIE2_SPACE_RSC,
};

struct sm8250_pcie2_ops {
    void *ctx;
    uint32_t (*mmio_read32)(void *ctx, enum sm8250_pcie2_space space, uint32_t off);
    void (*mmio_write32)(void *ctx, enum sm8250_pcie2_space space, uint32_t off, uint32_t val);
    int (*gpio_set)(void *ctx, unsigned gpio, int level);
    int (*gpio_get)(void *ctx, unsigned gpio);
    int (*clock_enable)(void *ctx, int enable);
    int (*regulator_enable)(void *ctx, int enable);
    void (*delay_us)(void *ctx, unsigned us);
};

struct sm8250_pcie2_modem {
    const struct sm8250_pcie2_ops *ops;
    int initialized;
    int link_up;
    int smmu_configured;
    int mdm_ready;
    uint32_t smmu_rc_slot;
    uint32_t smmu_ep_slot;
    uint8_t smmu_cb_idx;
    uint32_t last_bdf;
    uint32_t ep_vendor_device;
    uint32_t ep_bar0_size;
    uint64_t ep_bar0_phys;
    uint8_t ep_msi_cap_off;
    uint32_t init_substep;
};

int sm8250_pcie2_cmd_db_lookup_addr(const uint8_t *db, size_t db_bytes, const char *name, uint32_t *out_addr);
int sm8250_pcie2_rsc_vrm_vote(struct sm8250_pcie2_modem *pcie, uint32_t vrm_addr, uint32_t millivolts, int enable);
int sm8250_pcie2_rsc_arc_vote(struct sm8250_pcie2_modem *pcie, uint32_t arc_addr, uint32_t corner_level);
int sm8250_pcie2_power_rails_enable(struct sm8250_pcie2_modem *pcie, const uint8_t *cmd_db, size_t cmd_db_bytes, int enable);

int sm8250_pcie2_gcc_power_and_clocks(struct sm8250_pcie2_modem *pcie, int enable);
enum sm8250_pcie2_space sm8250_pcie2_tlmm_find_tile(struct sm8250_pcie2_modem *pcie, unsigned pin);
int sm8250_pcie2_tlmm_config_gpio_drv(struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space tile,
                                      unsigned pin, uint32_t func, uint32_t pull, uint32_t drv,
                                      int output, int level);
int sm8250_pcie2_tlmm_config_gpio(struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space tile,
                                  unsigned pin, uint32_t func, uint32_t pull, int output, int level);
int sm8250_pcie2_tlmm_set_gpio(struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space tile,
                               unsigned pin, int level);
int sm8250_pcie2_tlmm_get_gpio(struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space tile,
                               unsigned pin, int *out_level);
int sm8250_pcie2_smmu_attach_rc_and_ep(struct sm8250_pcie2_modem *pcie, uint16_t rc_sid, uint16_t ep_sid,
                                       uint8_t cb_idx, int bypass);
int sm8250_pcie2_program_iatu_outbound(struct sm8250_pcie2_modem *pcie, unsigned idx,
                                       uint8_t type, uint64_t cpu_addr,
                                       uint64_t pci_addr, uint32_t size);
int sm8250_pcie2_mdm_power_on(struct sm8250_pcie2_modem *pcie, unsigned status_poll_limit);
int sm8250_pcie2_mdm_is_errfatal(const struct sm8250_pcie2_modem *pcie);
int sm8250_pcie2_init(struct sm8250_pcie2_modem *pcie, const struct sm8250_pcie2_ops *ops);
void sm8250_pcie2_deinit(struct sm8250_pcie2_modem *pcie);
int sm8250_pcie2_cfg_read32(struct sm8250_pcie2_modem *pcie, uint16_t bdf, uint16_t reg, uint32_t *out);
int sm8250_pcie2_cfg_write32(struct sm8250_pcie2_modem *pcie, uint16_t bdf, uint16_t reg, uint32_t val);
int sm8250_pcie2_enumerate_ep(struct sm8250_pcie2_modem *pcie, uint16_t bdf,
                              uint16_t expected_vendor, uint16_t expected_device);
int sm8250_pcie2_enable_ep_bar0_and_msi(struct sm8250_pcie2_modem *pcie, uint16_t bdf,
                                        uint64_t bar0_pci_addr,
                                        uint64_t msi_doorbell_addr,
                                        uint16_t msi_data_base);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_SM8250_PCIE2_MODEM_H
