// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for SM8250 PCIe0 (cmd-db/RSC/GCC/TLMM/PHY/SMMU/RC) and QCA6390 (BHI/BHIe/MHI/QRTR/QMI/CE/HTC/WMI).
#include "Sm8250Pcie.h"
#include "Qca6390Wifi.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Lock critical MHI v1.0, RSC, GCC, CE, BAR0, WMI offsets & struct sizes (Linux drivers/bus/mhi/common.h).
_Static_assert(sizeof(struct mhi_chan_ctxt) == 44u, "mhi_chan_ctxt must be 44 bytes");
_Static_assert(sizeof(struct mhi_event_ctxt) == 44u, "mhi_event_ctxt must be 44 bytes");
_Static_assert(sizeof(struct mhi_cmd_ctxt) == 44u, "mhi_cmd_ctxt must be 44 bytes");
_Static_assert(offsetof(struct mhi_chan_ctxt, rbase) == 12u, "mhi_chan_ctxt.rbase must be at +0x0C");
_Static_assert(offsetof(struct mhi_event_ctxt, rbase) == 12u, "mhi_event_ctxt.rbase must be at +0x0C");
_Static_assert(offsetof(struct mhi_cmd_ctxt, rbase) == 12u, "mhi_cmd_ctxt.rbase must be at +0x0C");
_Static_assert(MHI_EV_CC_EOT == 2u, "MHI_EV_CC_EOT must be 2");
_Static_assert(MHI_EV_CC_EOB == 4u, "MHI_EV_CC_EOB must be 4");
_Static_assert(sizeof(struct mhi_ring_elem) == 16u, "mhi_ring_elem must be 16 bytes");
_Static_assert(QCA6390_DEFAULT_MHI_BASE == 0x0000u, "QCA6390 BAR0 MHI base must be 0x0000");
_Static_assert(MHI_CHDBOFF_OFF == 0x0018u, "MHI_CHDBOFF_OFF must be 0x18");
_Static_assert(MHI_ERDBOFF_OFF == 0x0020u, "MHI_ERDBOFF_OFF must be 0x20");
_Static_assert(MHI_BHI_OFFSET_REG == 0x0028u, "MHI_BHI_OFFSET_REG must be 0x28");
_Static_assert(MHI_BHIE_OFFSET_REG == 0x002Cu, "MHI_BHIE_OFFSET_REG must be 0x2C");
_Static_assert(MHI_ECABAP_LOWER_OFF == 0x0060u, "MHI_ECABAP_LOWER_OFF must be 0x60");
_Static_assert(MHI_CRCBAP_LOWER_OFF == 0x0068u, "MHI_CRCBAP_LOWER_OFF must be 0x68");
_Static_assert(MHI_CRDB_LOWER_OFF == 0x0070u, "MHI_CRDB_LOWER_OFF must be 0x70");
_Static_assert(MHI_CTRLBASE_LOWER_OFF == 0x0080u, "MHI_CTRLBASE_LOWER_OFF must be 0x80");
_Static_assert(MHI_CTRLLIMIT_HIGHER_OFF == 0x008Cu, "MHI_CTRLLIMIT_HIGHER_OFF must be 0x8C");
_Static_assert(MHI_DATABASE_LOWER_OFF == 0x0098u, "MHI_DATABASE_LOWER_OFF must be 0x98");
_Static_assert(MHI_DATALIMIT_HIGHER_OFF == 0x00A4u, "MHI_DATALIMIT_HIGHER_OFF must be 0xA4");
_Static_assert(MHI_STATUS_READY_MASK == (1u << 0), "MHISTATUS READY must be BIT(0)");
_Static_assert(MHI_STATUS_SYSERR_MASK == (1u << 2), "MHISTATUS SYSERR must be BIT(2)");
_Static_assert(MHI_CMD_START_CHAN == 18u, "MHI_CMD_START_CHAN must be 18");
_Static_assert(MHI_TRE_TYPE_TRANSFER == 2u, "MHI_TRE_TYPE_TRANSFER must be 2");
_Static_assert(MHI_TRE_IEOT == (1u << 9), "MHI_TRE_IEOT must be BIT(9)");
_Static_assert(MHI_EV_TYPE_MHI_STATE == 0x20u, "MHI_EV_TYPE_MHI_STATE must be 0x20");
_Static_assert(MHI_EV_TYPE_CMD == 0x21u, "MHI_EV_TYPE_CMD must be 0x21");
_Static_assert(MHI_EV_TYPE_TX == 0x22u, "MHI_EV_TYPE_TX must be 0x22");
_Static_assert(MHI_DEV_WAKE_DB_INDEX == 127u, "MHI_DEV_WAKE_DB_INDEX must be 127");
_Static_assert(QCA6390_PCIE_REMAP_ENABLE == 0x40000000u, "BAR0 remap enable must be BIT(30)");
_Static_assert(QCA6390_CE_SOC_BASE == 0x00A00000u, "QCA6390 CE SoC base must be 0x00A00000");
_Static_assert(HAL_SRNG_REG_HP_ADDR_LSB == 0x00000014u, "HAL_SRNG_REG_HP_ADDR_LSB must be 0x14");
_Static_assert(HAL_SRNG_REG_HP_ADDR_MSB == 0x00000018u, "HAL_SRNG_REG_HP_ADDR_MSB must be 0x18");
_Static_assert(HAL_SRNG_REG_TP_ADDR_LSB == 0x0000001Cu, "HAL_SRNG_REG_TP_ADDR_LSB must be 0x1C");
_Static_assert(HAL_SRNG_REG_TP_ADDR_MSB == 0x00000020u, "HAL_SRNG_REG_TP_ADDR_MSB must be 0x20");
_Static_assert(HAL_CE_DST_RING_CTRL_OFF == 0x000000B0u, "HAL_CE_DST_RING_CTRL_OFF must be 0xB0");
_Static_assert(HAL_SRNG_MISC_LOOPCNT_DISABLE == (1u << 1), "HAL_SRNG_MISC_LOOPCNT_DISABLE must be BIT(1)");
_Static_assert(WMI_INIT_CMDID == 0x0001u, "WMI_INIT_CMDID must be 0x0001");
_Static_assert(WMI_START_SCAN_CMDID == 0x3000u, "WMI_START_SCAN_CMDID must be 0x3000");
_Static_assert(WMI_MGMT_RX_EVENTID == 0x4001u, "WMI_MGMT_RX_EVENTID must be 0x4001");
_Static_assert(WMI_VDEV_CREATE_CMDID == 0x5001u, "WMI_VDEV_CREATE_CMDID must be 0x5001");
_Static_assert(WMI_VDEV_START_REQUEST_CMDID == 0x5003u, "WMI_VDEV_START_REQUEST_CMDID must be 0x5003");
_Static_assert(WMI_VDEV_UP_CMDID == 0x5005u, "WMI_VDEV_UP_CMDID must be 0x5005");
_Static_assert(WMI_VDEV_DOWN_CMDID == 0x5007u, "WMI_VDEV_DOWN_CMDID must be 0x5007");
_Static_assert(WMI_VDEV_INSTALL_KEY_CMDID == 0x5008u, "WMI_VDEV_INSTALL_KEY_CMDID must be 0x5008");
_Static_assert(WMI_PEER_CREATE_CMDID == 0x6001u, "WMI_PEER_CREATE_CMDID must be 0x6001");
_Static_assert(WMI_PEER_DELETE_CMDID == 0x6002u, "WMI_PEER_DELETE_CMDID must be 0x6002");
_Static_assert(WMI_PEER_ASSOC_CMDID == 0x600Cu, "WMI_PEER_ASSOC_CMDID must be 0x600C");
_Static_assert(QCA6390_SCAN_CACHE_MAX == 32u, "QCA6390_SCAN_CACHE_MAX must be 32");
_Static_assert(QCA6390_DP_TX_RING_SIZE == 64u, "QCA6390_DP_TX_RING_SIZE must be 64");
_Static_assert(QCA6390_DP_RX_RING_SIZE == 64u, "QCA6390_DP_RX_RING_SIZE must be 64");
_Static_assert(QCA6390_DP_BUF_SIZE == 2048u, "QCA6390_DP_BUF_SIZE must be 2048");
_Static_assert(SM8250_RSC_TCS_IRQ_CLR == 0x0008u, "RSC_TCS_IRQ_CLR must be 0x08");
_Static_assert(SM8250_RSC_TCS_STATUS == 0x0018u, "RSC_TCS_STATUS must be 0x18");
_Static_assert(SM8250_RSC_TCS_CMD_EN == 0x001Cu, "RSC_TCS_CMD_EN must be 0x1C");
_Static_assert(SM8250_GCC_PCIE0_MSTR_AXI_CBCR == 0x0006B01Cu, "PCIE0_MSTR_AXI_CBCR must be 0x6B01C");
_Static_assert(SM8250_GCC_PCIE_PHY_REFGEN_CBCR == 0x0006F034u, "PCIE_PHY_REFGEN_CBCR must be 0x6F034");
_Static_assert(SM8250_PCIE0_GLOBAL_SPI == 0x008Cu, "PCIE0_GLOBAL_SPI must be 0x8C");
_Static_assert(SM8250_PCIE0_INTA_SPI == 0x0095u, "PCIE0_INTA_SPI must be 0x95");
_Static_assert(SM8250_PCIE0_INTD_SPI == 0x0098u, "PCIE0_INTD_SPI must be 0x98");

struct mock_pcie_hw {
    uint32_t parf[0x3000 / 4];
    uint32_t phy[0x1000 / 4];
    uint32_t dm_core[0x1000 / 4];
    uint32_t elbi[0x100 / 4];
    uint32_t iatu[0x1000 / 4];
    uint32_t ep_cfg[0x1000 / 4];
    uint32_t gcc[0xA0000 / 4];
    uint32_t smmu[0x10000 / 4];
    uint32_t tlmm_west[0x100000 / 4];
    uint32_t tlmm_south[0x100000 / 4];
    uint32_t tlmm_north[0x100000 / 4];
    uint32_t rsc[0x10000 / 4];
    uint32_t bar0_probe_mode;
    uint32_t ep_bar0_mask;
    int perst_level;
    int wlan_en_level;
    int wake_configured;
    int clk_enabled;
    int reg_enabled;
    int force_phy_timeout;
    int force_link_timeout;
    int force_gdsc_timeout;
    int force_rsc_busy;
    int rsc_votes;
    int rsc_irq_clears;
    uint32_t last_rsc_cmd0_addr;
    uint32_t last_rsc_cmd1_addr;
    uint32_t last_rsc_cmd_en;
};

static uint32_t mock_pcie_rd32(void *ctx, enum sm8250_pcie_space space, uint32_t off) {
    struct mock_pcie_hw *hw = (struct mock_pcie_hw *)ctx;
    switch (space) {
    case SM8250_PCIE_SPACE_PARF:
        assert(off < sizeof(hw->parf));
        return hw->parf[off / 4u];
    case SM8250_PCIE_SPACE_PHY:
        assert(off < sizeof(hw->phy));
        if (off == PCIE_PHY_STATUS_OFF && hw->force_phy_timeout) return PCIE_PHY_STATUS_READY_BIT;
        return hw->phy[off / 4u];
    case SM8250_PCIE_SPACE_DM_CORE:
        assert(off < sizeof(hw->dm_core));
        return hw->dm_core[off / 4u];
    case SM8250_PCIE_SPACE_ELBI:
        assert(off < sizeof(hw->elbi));
        return hw->elbi[off / 4u];
    case SM8250_PCIE_SPACE_IATU:
        assert(off < sizeof(hw->iatu));
        return hw->iatu[off / 4u];
    case SM8250_PCIE_SPACE_CONF:
        assert(off < sizeof(hw->ep_cfg));
        if (off == PCI_BAR0_OFF && hw->bar0_probe_mode) return hw->ep_bar0_mask;
        return hw->ep_cfg[off / 4u];
    case SM8250_PCIE_SPACE_GCC:
        assert(off < sizeof(hw->gcc));
        return hw->gcc[off / 4u];
    case SM8250_PCIE_SPACE_SMMU:
        assert(off < sizeof(hw->smmu));
        return hw->smmu[off / 4u];
    case SM8250_PCIE_SPACE_TLMM_WEST:
        assert(off < sizeof(hw->tlmm_west));
        return hw->tlmm_west[off / 4u];
    case SM8250_PCIE_SPACE_TLMM_SOUTH:
        assert(off < sizeof(hw->tlmm_south));
        return hw->tlmm_south[off / 4u];
    case SM8250_PCIE_SPACE_TLMM_NORTH:
        assert(off < sizeof(hw->tlmm_north));
        return hw->tlmm_north[off / 4u];
    case SM8250_PCIE_SPACE_RSC:
        assert(off < sizeof(hw->rsc));
        if (off == SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_STATUS && hw->force_rsc_busy) return 0u;
        return hw->rsc[off / 4u];
    default:
        return 0xFFFFFFFFu;
    }
}

static void mock_pcie_wr32(void *ctx, enum sm8250_pcie_space space, uint32_t off, uint32_t val) {
    struct mock_pcie_hw *hw = (struct mock_pcie_hw *)ctx;
    switch (space) {
    case SM8250_PCIE_SPACE_PARF:
        assert(off < sizeof(hw->parf));
        hw->parf[off / 4u] = val;
        break;
    case SM8250_PCIE_SPACE_PHY:
        assert(off < sizeof(hw->phy));
        hw->phy[off / 4u] = val;
        break;
    case SM8250_PCIE_SPACE_DM_CORE:
        assert(off < sizeof(hw->dm_core));
        hw->dm_core[off / 4u] = val;
        break;
    case SM8250_PCIE_SPACE_ELBI:
        assert(off < sizeof(hw->elbi));
        hw->elbi[off / 4u] = val;
        if (off == PCIE_ELBI_SYS_CTRL && (val & PCIE_ELBI_SYS_CTRL_LTSSM_EN) && !hw->force_link_timeout) {
            hw->elbi[PCIE_ELBI_SYS_STTS / 4u] |= (PCIE_ELBI_XMLH_LINK_UP | PCIE_ELBI_RDLH_LINK_UP);
        }
        break;
    case SM8250_PCIE_SPACE_IATU:
        assert(off < sizeof(hw->iatu));
        hw->iatu[off / 4u] = val;
        break;
    case SM8250_PCIE_SPACE_CONF:
        assert(off < sizeof(hw->ep_cfg));
        if (off == PCI_BAR0_OFF && val == 0xFFFFFFFFu) {
            hw->bar0_probe_mode = 1u;
        } else {
            if (off == PCI_BAR0_OFF) hw->bar0_probe_mode = 0u;
            hw->ep_cfg[off / 4u] = val;
        }
        break;
    case SM8250_PCIE_SPACE_GCC:
        assert(off < sizeof(hw->gcc));
        if (off == SM8250_GCC_PCIE0_GDSC_OFF) {
            if (!(val & SM8250_GCC_GDSC_SW_COLLAPSE) && !hw->force_gdsc_timeout) {
                val |= SM8250_GCC_GDSC_PWR_ON;
            } else if (val & SM8250_GCC_GDSC_SW_COLLAPSE) {
                val &= ~SM8250_GCC_GDSC_PWR_ON;
            }
        }
        if ((off == SM8250_GCC_PCIE0_CFG_AHB_CBCR || off == SM8250_GCC_PCIE0_MSTR_AXI_CBCR ||
             off == SM8250_GCC_PCIE0_SLV_AXI_CBCR || off == SM8250_GCC_PCIE0_SLV_Q2A_CBCR ||
             off == SM8250_GCC_PCIE0_AUX_CBCR || off == SM8250_GCC_PCIE0_PIPE_CBCR ||
             off == SM8250_GCC_PCIE_PHY_REFGEN_CBCR || off == SM8250_GCC_DDRSS_PCIE_TBU_CBCR ||
             off == SM8250_GCC_AGGRE_PCIE_TBU_CBCR) && (val & SM8250_GCC_CBCR_CLK_ENABLE)) {
            val &= ~SM8250_GCC_CBCR_CLK_OFF;
        }
        hw->gcc[off / 4u] = val;
        break;
    case SM8250_PCIE_SPACE_SMMU:
        assert(off < sizeof(hw->smmu));
        hw->smmu[off / 4u] = val;
        break;
    case SM8250_PCIE_SPACE_TLMM_WEST:
        assert(off < sizeof(hw->tlmm_west));
        hw->tlmm_west[off / 4u] = val;
        break;
    case SM8250_PCIE_SPACE_TLMM_SOUTH:
        assert(off < sizeof(hw->tlmm_south));
        hw->tlmm_south[off / 4u] = val;
        break;
    case SM8250_PCIE_SPACE_TLMM_NORTH:
        assert(off < sizeof(hw->tlmm_north));
        hw->tlmm_north[off / 4u] = val;
        break;
    case SM8250_PCIE_SPACE_RSC:
        assert(off < sizeof(hw->rsc));
        // RSC_DRV_STATUS (+0x18) is read-only in hardware; assert driver never writes to it.
        assert(off != SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_STATUS);
        if (off == SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_IRQ_CLR) {
            hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_IRQ_STS) / 4u] &= ~val;
            hw->rsc_irq_clears++;
        } else {
            hw->rsc[off / 4u] = val;
        }
        if (off == SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CMD_EN && val != 0u) {
            hw->last_rsc_cmd_en = val;
        }
        if (off == SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CTRL && (val & (1u << 24))) {
            assert((hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_IRQ_EN) / 4u] & 1u) != 0u);
            hw->last_rsc_cmd0_addr = hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CMD0_ADDR) / 4u];
            hw->last_rsc_cmd1_addr = hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CMD0_ADDR + SM8250_RSC_TCS_CMD_STRIDE) / 4u];
            hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_IRQ_STS) / 4u] = 1u;
            hw->rsc_votes++;
        }
        break;
    default:
        break;
    }
}

static int mock_gpio_set(void *ctx, unsigned gpio, int level) {
    struct mock_pcie_hw *hw = (struct mock_pcie_hw *)ctx;
    if (gpio == SM8250_PCIE0_GPIO_PERST) hw->perst_level = level;
    if (gpio == SM8250_CNSS_GPIO_WLAN_EN) hw->wlan_en_level = level;
    if (gpio == SM8250_PCIE0_GPIO_WAKE) hw->wake_configured = 1;
    return 0;
}

static int mock_clk_en(void *ctx, int enable) {
    ((struct mock_pcie_hw *)ctx)->clk_enabled = enable;
    return 0;
}

static int mock_reg_en(void *ctx, int enable) {
    ((struct mock_pcie_hw *)ctx)->reg_enabled = enable;
    return 0;
}

static struct mock_pcie_hw *alloc_mock_pcie_hw(void) {
    struct mock_pcie_hw *hw = (struct mock_pcie_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    hw->ep_bar0_mask = 0xFFF00004u;
    hw->ep_cfg[PCI_VENDOR_ID_OFF / 4u] = ((uint32_t)QCA6390_PCI_DEVICE_ID << 16) | QCA6390_PCI_VENDOR_ID;
    hw->ep_cfg[PCI_CAP_PTR_OFF / 4u] = 0x50u;
    hw->ep_cfg[0x50u / 4u] = ((0x0080u | (5u << 1)) << 16) | 0x0005u; // 64-bit MSI, MMC=5 (32 vectors)
    hw->gcc[SM8250_GCC_PCIE0_GDSC_OFF / 4u] = SM8250_GCC_GDSC_SW_COLLAPSE;
    hw->gcc[SM8250_GCC_PCIE0_CFG_AHB_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE0_MSTR_AXI_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE0_SLV_AXI_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE0_SLV_Q2A_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE0_AUX_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE0_PIPE_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE_PHY_REFGEN_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_DDRSS_PCIE_TBU_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_AGGRE_PCIE_TBU_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_STATUS) / 4u] = 1u; // CONTROLLER_IDLE
    // Populate TLMM GPIO_ID_STATUS (+0x10) bit0 across tiles for dynamic tile detection.
    hw->tlmm_north[(SM8250_CNSS_GPIO_WLAN_EN * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;
    hw->tlmm_north[(SM8250_PCIE0_GPIO_PERST * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;
    hw->tlmm_north[(SM8250_PCIE0_GPIO_CLKREQ * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;
    hw->tlmm_north[(SM8250_PCIE0_GPIO_WAKE * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;
    hw->tlmm_west[(5u * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;
    hw->tlmm_south[(12u * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;

    // SMMU-500: 16 SMRs, EXIDS=0; slots 0..3 occupied by UFS/other, slot 4 dirty fault (0x000203ff), slots 5..15 fault.
    hw->smmu[SM8250_SMMU_ID0_OFF / 4u] = 16u;
    for (unsigned i = 0; i < 4u; ++i) {
        hw->smmu[SM8250_SMMU_SMR(i) / 4u] = SM8250_SMMU_SMR_VALID | (0x0100u + i);
        hw->smmu[SM8250_SMMU_S2CR(i) / 4u] = 0u;
    }
    hw->smmu[SM8250_SMMU_S2CR(4) / 4u] = 0x000203FFu;
    for (unsigned i = 5; i < 16u; ++i) {
        hw->smmu[SM8250_SMMU_S2CR(i) / 4u] = SM8250_SMMU_S2CR_IDLE_CLEAN;
    }
    return hw;
}

static void test_gcc_tlmm_smmu_and_iova(void) {
    struct mock_pcie_hw *hw = alloc_mock_pcie_hw();
    struct sm8250_pcie_ops ops = {
        hw, mock_pcie_rd32, mock_pcie_wr32,
        mock_gpio_set, mock_clk_en, mock_reg_en, NULL
    };
    struct sm8250_pcie pcie;
    memset(&pcie, 0, sizeof(pcie));
    pcie.ops = &ops;

    // GCC power & clock branches (PIPE clock must remain disabled until after QMP PHY lock).
    assert(sm8250_pcie_gcc_power_and_clocks(&pcie, 1) == SM8250_PCIE_OK);
    assert(hw->gcc[SM8250_GCC_PCIE0_GDSC_OFF / 4u] & SM8250_GCC_GDSC_PWR_ON);
    assert((hw->gcc[SM8250_GCC_AGGRE_PCIE_TBU_CBCR / 4u] & SM8250_GCC_CBCR_CLK_OFF) == 0u);
    assert((hw->gcc[SM8250_GCC_DDRSS_PCIE_TBU_CBCR / 4u] & SM8250_GCC_CBCR_CLK_OFF) == 0u);
    assert((hw->gcc[SM8250_GCC_PCIE_PHY_REFGEN_CBCR / 4u] & SM8250_GCC_CBCR_CLK_OFF) == 0u);
    assert((hw->gcc[SM8250_GCC_PCIE0_MSTR_AXI_CBCR / 4u] & SM8250_GCC_CBCR_CLK_OFF) == 0u);
    assert((hw->gcc[SM8250_GCC_PCIE0_AUX_CBCR / 4u] & SM8250_GCC_CBCR_CLK_OFF) == 0u);
    assert((hw->gcc[SM8250_GCC_APCS_CLK_ENA_VOTE_1 / 4u] & SM8250_GCC_PCIE0_PIPE_VOTE_BIT) == 0u);

    assert(sm8250_pcie_gcc_power_and_clocks(&pcie, 0) == SM8250_PCIE_OK);
    hw->force_gdsc_timeout = 1;
    assert(sm8250_pcie_gcc_power_and_clocks(&pcie, 1) == SM8250_PCIE_ERR_TIMEOUT);

    // TLMM dynamic GPIO_ID_STATUS (+0x10) tile probe & drive-strength config (WLAN_EN=16mA+PU, WAKE#=PU).
    assert(sm8250_pcie_tlmm_find_tile(&pcie, 5u) == SM8250_PCIE_SPACE_TLMM_WEST);
    assert(sm8250_pcie_tlmm_find_tile(&pcie, 12u) == SM8250_PCIE_SPACE_TLMM_SOUTH);
    assert(sm8250_pcie_tlmm_find_tile(&pcie, SM8250_CNSS_GPIO_WLAN_EN) == SM8250_PCIE_SPACE_TLMM_NORTH);
    assert(sm8250_pcie_tlmm_find_tile(&pcie, SM8250_PCIE0_GPIO_WAKE) == SM8250_PCIE_SPACE_TLMM_NORTH);

    assert(sm8250_pcie_tlmm_config_gpio_drv(&pcie, SM8250_PCIE_SPACE_TLMM_NORTH,
                                            SM8250_CNSS_GPIO_WLAN_EN, 0u, SM8250_TLMM_CFG_PULL_UP,
                                            SM8250_TLMM_CFG_DRV_16MA, 1, 1) == SM8250_PCIE_OK);
    uint32_t wlan_en_cfg = hw->tlmm_north[(SM8250_CNSS_GPIO_WLAN_EN * SM8250_TLMM_GPIO_STRIDE) / 4u];
    assert((wlan_en_cfg & 0x3u) == SM8250_TLMM_CFG_PULL_UP);
    assert(((wlan_en_cfg & SM8250_TLMM_CFG_DRV_MASK) >> SM8250_TLMM_CFG_DRV_SHIFT) == SM8250_TLMM_CFG_DRV_16MA);
    assert((wlan_en_cfg & SM8250_TLMM_CFG_OE) != 0u);

    assert(sm8250_pcie_tlmm_config_gpio(&pcie, SM8250_PCIE_SPACE_TLMM_NORTH,
                                        SM8250_PCIE0_GPIO_CLKREQ, 1u, SM8250_TLMM_CFG_PULL_UP, 0, 0) == SM8250_PCIE_OK);
    assert((hw->tlmm_north[(SM8250_PCIE0_GPIO_CLKREQ * SM8250_TLMM_GPIO_STRIDE) / 4u] & 0x3Fu) == ((1u << 2) | 3u));
    assert(sm8250_pcie_tlmm_config_gpio(&pcie, SM8250_PCIE_SPACE_TLMM_NORTH,
                                        SM8250_PCIE0_GPIO_WAKE, 0u, SM8250_TLMM_CFG_PULL_UP, 0, 0) == SM8250_PCIE_OK);
    assert((hw->tlmm_north[(SM8250_PCIE0_GPIO_WAKE * SM8250_TLMM_GPIO_STRIDE) / 4u] & 0x3Fu) == 3u);

    // SMMU dynamic slot scan: must NOT touch slots 0..3 (UFS), must pre-clear slot 4 and bind slots 4 & 5!
    assert(sm8250_pcie_smmu_attach_rc_and_ep(&pcie, SM8250_PCIE0_SMMU_SID_RC,
                                             SM8250_PCIE0_SMMU_SID_EP, 0u, 1) == SM8250_PCIE_OK);
    assert(pcie.smmu_rc_slot == 4u && pcie.smmu_ep_slot == 5u);
    assert(hw->smmu[SM8250_SMMU_SMR(0) / 4u] == (SM8250_SMMU_SMR_VALID | 0x0100u)); // UFS untouched
    assert(hw->smmu[SM8250_SMMU_SMR(4) / 4u] == (SM8250_SMMU_SMR_VALID | SM8250_PCIE0_SMMU_SID_RC));
    assert(hw->smmu[SM8250_SMMU_SMR(5) / 4u] == (SM8250_SMMU_SMR_VALID | SM8250_PCIE0_SMMU_SID_EP));

    // Also test EXIDS=1 mode
    hw->smmu[SM8250_SMMU_ID0_OFF / 4u] = (1u << 8) | 16u;
    hw->smmu[SM8250_SMMU_S2CR(6) / 4u] = SM8250_SMMU_S2CR_IDLE_CLEAN;
    hw->smmu[SM8250_SMMU_S2CR(7) / 4u] = SM8250_SMMU_S2CR_IDLE_CLEAN;
    assert(sm8250_pcie_smmu_attach_rc_and_ep(&pcie, SM8250_PCIE0_SMMU_SID_RC,
                                             SM8250_PCIE0_SMMU_SID_EP, 0u, 1) == SM8250_PCIE_OK);
    assert(pcie.smmu_rc_slot == 6u && pcie.smmu_ep_slot == 7u);
    assert((hw->smmu[SM8250_SMMU_S2CR(7) / 4u] & SM8250_SMMU_S2CR_EXIDVALID) != 0u);

    uint64_t iova1 = 0;
    assert(sm8250_pcie_iova_alloc(&pcie, 0x1200u, &iova1) == SM8250_PCIE_OK);
    assert(iova1 == SM8250_PCIE0_IOVA_BASE);

    free(hw);
    printf("PASS: test_gcc_tlmm_smmu_and_iova\n");
}

static void test_cmd_db_and_vrm_rails(void) {
    struct mock_pcie_hw *hw = alloc_mock_pcie_hw();
    struct sm8250_pcie_ops ops = {
        hw, mock_pcie_rd32, mock_pcie_wr32,
        mock_gpio_set, mock_clk_en, mock_reg_en, NULL
    };
    struct sm8250_pcie pcie;
    memset(&pcie, 0, sizeof(pcie));
    pcie.ops = &ops;

    // Construct a minimal cmd-db with 1 VRM slave containing ldoa5, ldoa9, smpa6, smpa4, smpa5, smpc8 (smpf2 absent -> optional).
    uint8_t db[512];
    memset(db, 0, sizeof(db));
    db[4] = 0xDB; db[5] = 0x30; db[6] = 0x03; db[7] = 0x0C; // magic 0x0c0330db
    db[8] = 3; // slv_id = 3 (VRM)
    db[14] = 6; // cnt = 6
    const char *names[6] = { "ldoa5", "ldoa9", "smpa6", "smpa4", "smpa5", "smpc8" };
    for (unsigned i = 0; i < 6u; ++i) {
        uint8_t *ent = db + 144u + i * 24u;
        memcpy(ent, names[i], strlen(names[i]));
        uint32_t addr = 0x00030000u + i * 0x100u;
        ent[16] = (uint8_t)(addr & 0xFFu);
        ent[17] = (uint8_t)((addr >> 8) & 0xFFu);
        ent[18] = (uint8_t)((addr >> 16) & 0xFFu);
    }

    // Verify VRM_VOLTAGE (CMD0) is programmed before VRM_ENABLE (CMD1), and IRQ_CLR (+0x08) / CMD_EN (+0x1C) used.
    assert(sm8250_rsc_vrm_vote(&pcie, 0x00030000u, 950u, 1) == SM8250_PCIE_OK);
    assert(hw->last_rsc_cmd0_addr == 0x00030000u + SM8250_VRM_VOLTAGE_OFF);
    assert(hw->last_rsc_cmd1_addr == 0x00030000u + SM8250_VRM_ENABLE_OFF);
    assert(hw->last_rsc_cmd_en == 0x3u);
    assert(hw->rsc_irq_clears >= 2);

    hw->force_rsc_busy = 1;
    assert(sm8250_rsc_vrm_vote(&pcie, 0x00030000u, 950u, 1) == SM8250_PCIE_ERR_TIMEOUT);
    hw->force_rsc_busy = 0;

    hw->rsc_votes = 0;
    assert(sm8250_wlan_power_rails_enable(&pcie, db, sizeof(db), 1) == SM8250_PCIE_OK);
    assert(hw->rsc_votes == 6);
    assert(sm8250_wlan_power_rails_enable(&pcie, db, 10u, 1) == SM8250_PCIE_ERR_PARAM);

    free(hw);
    printf("PASS: test_cmd_db_and_vrm_rails\n");
}

static void test_pcie_init_and_ep_config(void) {
    struct mock_pcie_hw *hw = alloc_mock_pcie_hw();
    struct sm8250_pcie_ops ops = {
        hw, mock_pcie_rd32, mock_pcie_wr32,
        mock_gpio_set, mock_clk_en, mock_reg_en, NULL
    };
    struct sm8250_pcie pcie;
    memset(&pcie, 0, sizeof(pcie));
    pcie.ops = &ops;
    // Attach SMMU first and verify sm8250_pcie_init() preserves smmu_configured/slots!
    assert(sm8250_pcie_smmu_attach_rc_and_ep(&pcie, SM8250_PCIE0_SMMU_SID_RC,
                                             SM8250_PCIE0_SMMU_SID_EP, 0u, 1) == SM8250_PCIE_OK);
    assert(sm8250_pcie_init(&pcie, &ops) == SM8250_PCIE_OK);
    assert(pcie.initialized == 1 && pcie.link_up == 1);
    assert(pcie.smmu_configured == 1 && pcie.smmu_rc_slot == 4u && pcie.smmu_ep_slot == 5u);
    assert(hw->wake_configured == 1);
    assert((hw->gcc[SM8250_GCC_APCS_CLK_ENA_VOTE_1 / 4u] & SM8250_GCC_PCIE0_PIPE_VOTE_BIT) != 0u);
    assert(hw->parf[PCIE_PARF_BDF_TRANSLATE_CFG / 4u] == (((uint32_t)SM8250_PCIE0_SMMU_SID_EP << 16) | 0x0100u));
    assert(hw->phy[0x840u / 4u] == 0x03u && hw->phy[0x844u / 4u] == 0x03u);

    assert(sm8250_pcie_enumerate_ep(&pcie, QCA6390_DEFAULT_BDF,
                                    QCA6390_PCI_VENDOR_ID, QCA6390_PCI_DEVICE_ID) == SM8250_PCIE_OK);
    assert(sm8250_pcie_enable_ep_bar0_and_msi(&pcie, QCA6390_DEFAULT_BDF,
                                              SM8250_PCIE0_MEM_PHYS,
                                              SM8250_PCIE0_MSI_DOORBELL_PHYS,
                                              SM8250_PCIE0_MSI_SPI_BASE) == SM8250_PCIE_OK);
    assert(pcie.ep_bar0_size == 0x00100000u && pcie.ep_msi_cap_off == 0x50u);
    assert(((hw->ep_cfg[0x50u / 4u] >> 20) & 0x7u) == 5u); // MME == MMC == 5 (32 MSI vectors)

    sm8250_pcie_deinit(&pcie);
    free(hw);
    printf("PASS: test_pcie_init_and_ep_config\n");
}

static void test_pcie_error_paths(void) {
    struct mock_pcie_hw *hw = alloc_mock_pcie_hw();
    struct sm8250_pcie_ops ops = {
        hw, mock_pcie_rd32, mock_pcie_wr32,
        mock_gpio_set, mock_clk_en, mock_reg_en, NULL
    };
    struct sm8250_pcie pcie;
    memset(&pcie, 0, sizeof(pcie));

    assert(sm8250_pcie_init(NULL, &ops) == SM8250_PCIE_ERR_PARAM);
    hw->force_phy_timeout = 1;
    assert(sm8250_pcie_init(&pcie, &ops) == SM8250_PCIE_ERR_TIMEOUT);
    hw->force_phy_timeout = 0;
    hw->force_link_timeout = 1;
    assert(sm8250_pcie_init(&pcie, &ops) == SM8250_PCIE_ERR_TIMEOUT);
    hw->force_link_timeout = 0;
    assert(sm8250_pcie_init(&pcie, &ops) == SM8250_PCIE_OK);
    assert(sm8250_pcie_enumerate_ep(&pcie, QCA6390_DEFAULT_BDF, 0x1234u, 0x5678u) == SM8250_PCIE_ERR_NODEV);

    free(hw);
    printf("PASS: test_pcie_error_paths\n");
}

struct mock_qca_hw {
    uint32_t bar0[0x100000 / 4];
    uint64_t next_iova;
    int active_dma_allocs;
    int force_bhi_err;
    int force_bhie_err;
    int force_syserr;
    int force_dead_bar0;
    int force_mhi_stuck;
    uint32_t soc_wake_writes;
    uint32_t force_cmd_cc;
    uint32_t ce_hp_writes;
    uint32_t remap_ctrl;
    uint32_t ipcr_chdb_writes;
    uint32_t ipcr_in_chdb_writes;
    uint64_t last_ipcr_in_chdb_val;
    uint32_t erdb0_writes;
    uint32_t erdb1_writes;
    uint64_t last_erdb0_val;
    uint32_t dev_wake_writes;
    uint64_t last_dev_wake_val;
    uint32_t crdb_writes;
    uint64_t last_crdb_val;
    struct qca6390_wifi *dev_ref;
};

static uint32_t mock_bar0_rd32(void *ctx, uint32_t off) {
    struct mock_qca_hw *hw = (struct mock_qca_hw *)ctx;
    assert(off < sizeof(hw->bar0));
    if (hw->force_dead_bar0) return 0xFFFFFFFFu;
    return hw->bar0[off / 4u];
}

static void mock_bar0_wr32(void *ctx, uint32_t off, uint32_t val) {
    struct mock_qca_hw *hw = (struct mock_qca_hw *)ctx;
    assert(off < sizeof(hw->bar0));
    hw->bar0[off / 4u] = val;

    if (off == QCA6390_PCIE_SOC_WAKE_REG && val == 1u) {
        hw->soc_wake_writes++;
        return;
    }
    if (off == QCA6390_PCIE_REMAP_CTRL_OFF) {
        hw->remap_ctrl = val;
        return;
    }
    if (off >= QCA6390_PCIE_WINDOW_START) {
        hw->ce_hp_writes++;
        return;
    }

    const uint32_t mhi = QCA6390_DEFAULT_MHI_BASE;
    const uint32_t bhi = 0x0300u;
    const uint32_t bhie = 0x0400u;
    const uint32_t chdb = 0x0800u;
    const uint32_t erdb = 0x0C00u;

    if (off == bhi + BHI_IMGTXDB_OFF) {
        hw->bar0[(bhi + BHI_STATUS_OFF) / 4u] = hw->force_bhi_err ? BHI_STATUS_ERROR : BHI_STATUS_SUCCESS;
        if (!hw->force_bhi_err) hw->bar0[(bhi + BHI_EXECENV_OFF) / 4u] = MHI_EE_SBL;
    } else if (off == bhie + BHIE_TXVECDB_OFF) {
        hw->bar0[(bhie + BHIE_TXVECSTATUS_OFF) / 4u] =
            (hw->force_bhie_err ? 2u : BHIE_TXVECSTATUS_COMPLETE) << BHIE_TXVECSTATUS_STATUS_SHIFT;
        if (!hw->force_bhie_err) hw->bar0[(bhi + BHI_EXECENV_OFF) / 4u] = MHI_EE_AMSS;
    } else if (off == mhi + MHI_CTRL_OFF) {
        if (hw->force_syserr) {
            hw->bar0[(mhi + MHI_STATUS_OFF) / 4u] = MHI_STATUS_SYSERR_MASK;
        } else if (val & MHI_CTRL_RESET_MASK) {
            hw->bar0[(mhi + MHI_CTRL_OFF) / 4u] = 0u;
            hw->bar0[(mhi + MHI_STATUS_OFF) / 4u] = MHI_STATUS_READY_MASK;
        } else if (!hw->force_mhi_stuck) {
            uint32_t target_state = (val & MHI_CTRL_STATE_MASK) >> MHI_CTRL_STATE_SHIFT;
            hw->bar0[(mhi + MHI_STATUS_OFF) / 4u] =
                (target_state << MHI_STATUS_STATE_SHIFT) | MHI_STATUS_READY_MASK;
        }
    } else if (off == mhi + MHI_CRDB_LOWER_OFF && hw->dev_ref && hw->dev_ref->ctrl_seg.cpu) {
        hw->crdb_writes++;
        uint64_t crdb_val = (uint64_t)val | ((uint64_t)hw->bar0[(mhi + MHI_CRDB_HIGHER_OFF) / 4u] << 32);
        hw->last_crdb_val = crdb_val;
        struct mhi_cmd_ctxt *cmd_c =
            (struct mhi_cmd_ctxt *)((uint8_t *)hw->dev_ref->ctrl_seg.cpu + QCA6390_CTRL_SEG_CMD_CTXT_OFF);
        // Only emit a command completion event when CRDB advances past cmd_c->rp (initial M0 sync has wp == rp).
        if (crdb_val != cmd_c->rp) {
            cmd_c->rp = crdb_val;
            // Simulate MHI Command completion in Event Ring 0: device advances ectxt[0].rp!
            struct mhi_event_ctxt *ectxt =
                &((struct mhi_event_ctxt *)((uint8_t *)hw->dev_ref->ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT_OFF))[0];
            struct mhi_ring_elem *ev0 =
                (struct mhi_ring_elem *)((uint8_t *)hw->dev_ref->ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT0_RING_OFF);
            uint32_t cur_idx = (uint32_t)((ectxt->rp - ectxt->rbase) / sizeof(struct mhi_ring_elem));
            uint32_t cc = (hw->force_cmd_cc != 0u) ? hw->force_cmd_cc : MHI_EV_CC_SUCCESS;
            ev0[cur_idx].ptr = 0u;
            ev0[cur_idx].dword[0] = (cc << 24);
            ev0[cur_idx].dword[1] = ((uint32_t)MHI_EV_TYPE_CMD << 16);
            uint32_t next_idx = (cur_idx + 1u) % QCA6390_MHI_RING_ELEMENTS;
            ectxt->rp = ectxt->rbase + (uint64_t)next_idx * sizeof(struct mhi_ring_elem);
        }
    } else if (off == erdb) {
        hw->erdb0_writes++;
        hw->last_erdb0_val = (uint64_t)val | ((uint64_t)hw->bar0[(erdb + 4u) / 4u] << 32);
    } else if (off == erdb + 8u) {
        hw->erdb1_writes++;
    } else if (off == chdb + MHI_DEV_WAKE_DB_INDEX * 8u) {
        hw->dev_wake_writes++;
        hw->last_dev_wake_val = (uint64_t)val | ((uint64_t)hw->bar0[(off + 4u) / 4u] << 32);
        // MHI spec: asserting DEV_WAKE (val != 0) wakes device from M2 -> M0.
        if (val != 0u) {
            uint32_t st_idx = (mhi + MHI_STATUS_OFF) / 4u;
            uint32_t cur_st = (hw->bar0[st_idx] & MHI_STATUS_STATE_MASK) >> MHI_STATUS_STATE_SHIFT;
            if (cur_st == MHI_STATE_M2) {
                hw->bar0[st_idx] = (hw->bar0[st_idx] & ~MHI_STATUS_STATE_MASK) |
                                   ((uint32_t)MHI_STATE_M0 << MHI_STATUS_STATE_SHIFT);
            }
        }
    } else if (off == chdb + MHI_CHAN_IPCR_OUT * 8u) {
        hw->ipcr_chdb_writes++;
    } else if (off == chdb + MHI_CHAN_IPCR_IN * 8u) {
        hw->ipcr_in_chdb_writes++;
        hw->last_ipcr_in_chdb_val = (uint64_t)val | ((uint64_t)hw->bar0[(off + 4u) / 4u] << 32);
    }
}

static int mock_dma_alloc(void *ctx, size_t size, struct qca6390_dma_buf *out) {
    struct mock_qca_hw *hw = (struct mock_qca_hw *)ctx;
    void *p = calloc(1, size);
    if (!p) return -1;
    out->cpu = p;
    out->iova = hw->next_iova;
    out->size = size;
    out->handle = p;
    out->map_handle = NULL;
    hw->next_iova += ((size + 0xFFFu) & ~(size_t)0xFFFu);
    hw->active_dma_allocs++;
    return 0;
}

static void mock_dma_free(void *ctx, struct qca6390_dma_buf *buf) {
    struct mock_qca_hw *hw = (struct mock_qca_hw *)ctx;
    if (buf && buf->cpu) {
        free(buf->cpu);
        hw->active_dma_allocs--;
    }
    if (buf) memset(buf, 0, sizeof(*buf));
}

static struct mock_qca_hw *alloc_mock_qca_hw(void) {
    struct mock_qca_hw *hw = (struct mock_qca_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    hw->next_iova = SM8250_PCIE0_IOVA_BASE;
    const uint32_t mhi = QCA6390_DEFAULT_MHI_BASE;
    hw->bar0[(mhi + MHI_REGLEN_OFF) / 4u] = 0x0100u;
    hw->bar0[(mhi + MHI_VER_OFF) / 4u] = 0x01000000u;
    hw->bar0[(mhi + MHI_CFG_OFF) / 4u] = 0x04000880u; // hardware NHWER=4, NHWCH=8, NCH=128
    hw->bar0[(mhi + MHI_CHDBOFF_OFF) / 4u] = 0x0800u;
    hw->bar0[(mhi + MHI_ERDBOFF_OFF) / 4u] = 0x0C00u;
    hw->bar0[(mhi + MHI_BHI_OFFSET_REG) / 4u] = 0x0300u;
    hw->bar0[(mhi + MHI_BHIE_OFFSET_REG) / 4u] = 0x0400u;
    hw->bar0[(0x0300u + BHI_EXECENV_OFF) / 4u] = MHI_EE_PBL;
    return hw;
}

static void test_bhie_segmented_load(void) {
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);

    size_t fw_sz = 700u * 1024u;
    uint8_t *fw = (uint8_t *)calloc(1, fw_sz);
    assert(fw != NULL);
    assert(qca6390_bhie_load_segments(&dev, fw, fw_sz) == QCA6390_OK);
    assert(dev.exec_env == MHI_EE_AMSS);

    hw->force_bhie_err = 1;
    assert(qca6390_bhie_load_segments(&dev, fw, 4096u) == QCA6390_ERR_IO);

    free(fw);
    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_bhie_segmented_load\n");
}

static void build_qmi_ok_resp(uint8_t *resp, uint16_t txn_id, uint16_t msg_id, uint16_t result) {
    resp[0] = QMI_CTL_RESPONSE;
    resp[1] = (uint8_t)(txn_id & 0xFFu);
    resp[2] = (uint8_t)(txn_id >> 8);
    resp[3] = (uint8_t)(msg_id & 0xFFu);
    resp[4] = (uint8_t)(msg_id >> 8);
    resp[5] = 7u; resp[6] = 0u;
    resp[7] = 0x02u; resp[8] = 4u; resp[9] = 0u;
    resp[10] = (uint8_t)(result & 0xFFu);
    resp[11] = (uint8_t)(result >> 8);
    resp[12] = 0u; resp[13] = 0u;
}

static size_t build_qmi_ind(uint8_t *buf, uint16_t txn_id, uint16_t msg_id,
                            const uint8_t *tlv, size_t tlv_len) {
    buf[0] = QMI_CTL_INDICATION;
    buf[1] = (uint8_t)(txn_id & 0xFFu);
    buf[2] = (uint8_t)(txn_id >> 8);
    buf[3] = (uint8_t)(msg_id & 0xFFu);
    buf[4] = (uint8_t)(msg_id >> 8);
    buf[5] = (uint8_t)(tlv_len & 0xFFu);
    buf[6] = (uint8_t)(tlv_len >> 8);
    if (tlv_len > 0u && tlv) memcpy(buf + QMI_HDR_SIZE, tlv, tlv_len);
    return QMI_HDR_SIZE + tlv_len;
}

static size_t build_request_mem_ind(uint8_t *buf, uint16_t txn_id,
                                    uint8_t count, const uint32_t *sizes, const uint32_t *types) {
    uint8_t tlv[256];
    size_t pos = 0u;
    tlv[pos++] = 0x01u;
    uint16_t val_len = (uint16_t)(1u + (size_t)count * 9u);
    tlv[pos++] = (uint8_t)(val_len & 0xFFu);
    tlv[pos++] = (uint8_t)(val_len >> 8);
    tlv[pos++] = count;
    for (uint8_t i = 0u; i < count; ++i) {
        tlv[pos++] = (uint8_t)(sizes[i] & 0xFFu);
        tlv[pos++] = (uint8_t)((sizes[i] >> 8) & 0xFFu);
        tlv[pos++] = (uint8_t)((sizes[i] >> 16) & 0xFFu);
        tlv[pos++] = (uint8_t)((sizes[i] >> 24) & 0xFFu);
        tlv[pos++] = (uint8_t)(types[i] & 0xFFu);
        tlv[pos++] = (uint8_t)((types[i] >> 8) & 0xFFu);
        tlv[pos++] = (uint8_t)((types[i] >> 16) & 0xFFu);
        tlv[pos++] = (uint8_t)((types[i] >> 24) & 0xFFu);
        tlv[pos++] = 0u; // mem_cfg_len = 0
    }
    return build_qmi_ind(buf, txn_id, QMI_WLFW_REQUEST_MEM_IND_MSG_ID, tlv, pos);
}

static void test_qmi_wlfw_handshake(void) {
    struct qca6390_qmi_wlfw qmi;
    qca6390_qmi_wlfw_init(&qmi, 1u, 1u, 0xA0100000ULL, 0x00100000u);

    uint8_t bdf[3000];
    memset(bdf, 0xA5, sizeof(bdf));
    bdf[0] = 0x7Fu; bdf[1] = 'E'; bdf[2] = 'L'; bdf[3] = 'F';
    uint8_t req[2560];
    uint8_t resp[64];
    uint8_t ind[128];
    size_t req_len = 0;

    // 1. IND_REG (0x0020)
    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    assert(((uint16_t)req[3] | ((uint16_t)req[4] << 8)) == QMI_WLFW_IND_REG_MSG_ID);
    build_qmi_ok_resp(resp, 1u, QMI_WLFW_IND_REG_MSG_ID, QMI_RESULT_SUCCESS);
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_HOST_CAP);

    // 2. HOST_CAP (0x0034): verify TLV 0x10 (num_clients) is 4 bytes (QMI_UNSIGNED_4_BYTE)!
    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    assert(((uint16_t)req[3] | ((uint16_t)req[4] << 8)) == QMI_WLFW_HOST_CAP_MSG_ID);
    assert(req[7] == 0x10u && req[8] == 4u && req[9] == 0u);
    build_qmi_ok_resp(resp, 2u, QMI_WLFW_HOST_CAP_MSG_ID, QMI_RESULT_SUCCESS);
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_WAIT_MEM_REQ);

    // 3. Delayed REQUEST_MEM_IND (0x0035) -> RESPOND_MEM (0x0036) with mem_delayed=1 -> FAILURE/err=0 -> WAIT_MEM_REQ
    uint32_t big_sz[1] = { 0x400000u };
    uint32_t big_ty[1] = { 1u };
    size_t ind_len = build_request_mem_ind(ind, 1u, 1u, big_sz, big_ty);
    assert(qca6390_qmi_wlfw_handle_rx(&qmi, ind, ind_len) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_RESPOND_MEM && qmi.mem_seg_count == 1u);
    qmi.mem_delayed = 1u;
    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    assert(((uint16_t)req[3] | ((uint16_t)req[4] << 8)) == QMI_WLFW_RESPOND_MEM_MSG_ID);
    assert(req[7] == 0x01u && req[8] == 1u && req[9] == 0u && req[10] == 0u); // mem_seg_len = 0
    build_qmi_ok_resp(resp, 3u, QMI_WLFW_RESPOND_MEM_MSG_ID, QMI_RESULT_FAILURE);
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_WAIT_MEM_REQ && qmi.mem_delayed == 0u);

    // 4. Chunked REQUEST_MEM_IND (0x0035) -> RESPOND_MEM (0x0036) -> FW_MEM_READY_IND (0x0037)
    uint32_t seg_sz[2] = { 0x20000u, 0x10000u };
    uint32_t seg_ty[2] = { 1u, 4u };
    ind_len = build_request_mem_ind(ind, 2u, 2u, seg_sz, seg_ty);
    assert(qca6390_qmi_wlfw_handle_rx(&qmi, ind, ind_len) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_RESPOND_MEM && qmi.mem_seg_count == 2u);
    qmi.mem_segs[0].addr = 0xA0500000ULL;
    qmi.mem_segs[1].addr = 0xA0580000ULL;
    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    assert(req[7] == 0x01u && req[10] == 2u);
    build_qmi_ok_resp(resp, 4u, QMI_WLFW_RESPOND_MEM_MSG_ID, QMI_RESULT_SUCCESS);
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_WAIT_MEM_RDY);

    ind_len = build_qmi_ind(ind, 3u, QMI_WLFW_FW_MEM_READY_IND_MSG_ID, NULL, 0u);
    assert(qca6390_qmi_wlfw_handle_rx(&qmi, ind, ind_len) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_CAP);

    // 5. CAP_REQ (0x0024, 0 TLVs) -> CAP_RESP with board_id=0x0123 in TLV 0x11
    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    assert(((uint16_t)req[3] | ((uint16_t)req[4] << 8)) == QMI_WLFW_CAP_MSG_ID);
    assert(req_len == QMI_HDR_SIZE);
    build_qmi_ok_resp(resp, 5u, QMI_WLFW_CAP_MSG_ID, QMI_RESULT_SUCCESS);
    resp[5] = 14u; resp[6] = 0u;
    resp[14] = 0x11u; resp[15] = 4u; resp[16] = 0u;
    resp[17] = 0x23u; resp[18] = 0x01u; resp[19] = 0u; resp[20] = 0u;
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 21u) == QCA6390_OK);
    assert(qmi.board_id == 0x0123u && qmi.state == QMI_WLFW_STATE_BDF_DOWNLOAD);

    // 6. BDF_DOWNLOAD (0x0025): 2 chunks (2048 + 952), ELF bdf_type=1
    for (int chunk = 0; chunk < 2; ++chunk) {
        assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
        assert(((uint16_t)req[3] | ((uint16_t)req[4] << 8)) == QMI_WLFW_BDF_DOWNLOAD_MSG_ID);
        build_qmi_ok_resp(resp, (uint16_t)(6 + chunk), QMI_WLFW_BDF_DOWNLOAD_MSG_ID, QMI_RESULT_SUCCESS);
        assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_OK);
    }
    assert(qmi.state == QMI_WLFW_STATE_M3_INFO && qmi.bdf_offset == sizeof(bdf));

    // 7. M3_INFO (0x003C) -> FW_INIT_DONE_IND (0x0038) -> WLAN_CFG (0x0023) -> WLAN_MODE (0x0022) -> READY
    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    assert(((uint16_t)req[3] | ((uint16_t)req[4] << 8)) == QMI_WLFW_M3_INFO_MSG_ID);
    build_qmi_ok_resp(resp, 8u, QMI_WLFW_M3_INFO_MSG_ID, QMI_RESULT_SUCCESS);
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_WAIT_INIT);

    ind_len = build_qmi_ind(ind, 4u, QMI_WLFW_FW_INIT_DONE_IND_MSG_ID, NULL, 0u);
    assert(qca6390_qmi_wlfw_handle_rx(&qmi, ind, ind_len) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_WLAN_CFG);

    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    assert(((uint16_t)req[3] | ((uint16_t)req[4] << 8)) == QMI_WLFW_WLAN_CFG_MSG_ID);
    // Verify TLV 0x12 (svc_to_pipe_map) routes RSVD_CTRL (0x0001) RX (dir=1) -> CE1 (matching ath11k).
    {
        int found_rsvd_rx_ce1 = 0;
        size_t pos = QMI_HDR_SIZE;
        while (pos + 3u <= req_len) {
            uint8_t t = req[pos];
            uint16_t l = (uint16_t)req[pos + 1u] | ((uint16_t)req[pos + 2u] << 8);
            assert(pos + 3u + l <= req_len);
            if (t == 0x12u && l >= 1u) {
                uint8_t cnt = req[pos + 3u];
                assert((size_t)l == 1u + (size_t)cnt * 12u);
                for (uint8_t i = 0u; i < cnt; ++i) {
                    size_t off = pos + 4u + (size_t)i * 12u;
                    uint32_t svc = (uint32_t)req[off] | ((uint32_t)req[off + 1u] << 8) |
                                   ((uint32_t)req[off + 2u] << 16) | ((uint32_t)req[off + 3u] << 24);
                    uint32_t dir = (uint32_t)req[off + 4u] | ((uint32_t)req[off + 5u] << 8) |
                                   ((uint32_t)req[off + 6u] << 16) | ((uint32_t)req[off + 7u] << 24);
                    uint32_t pipe = (uint32_t)req[off + 8u] | ((uint32_t)req[off + 9u] << 8) |
                                    ((uint32_t)req[off + 10u] << 16) | ((uint32_t)req[off + 11u] << 24);
                    if (svc == 0x0001u && dir == 1u) {
                        assert(pipe == 1u);
                        found_rsvd_rx_ce1 = 1;
                    }
                }
            }
            pos += 3u + l;
        }
        assert(found_rsvd_rx_ce1 == 1);
    }
    build_qmi_ok_resp(resp, 9u, QMI_WLFW_WLAN_CFG_MSG_ID, QMI_RESULT_SUCCESS);
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_WLAN_MODE);

    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    assert(((uint16_t)req[3] | ((uint16_t)req[4] << 8)) == QMI_WLFW_WLAN_MODE_MSG_ID);
    build_qmi_ok_resp(resp, 10u, QMI_WLFW_WLAN_MODE_MSG_ID, QMI_RESULT_SUCCESS);
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_OK);
    assert(qmi.state == QMI_WLFW_STATE_READY);

    // 8. Error path: IND_REG failure -> QMI_WLFW_STATE_ERROR with fail_state recorded.
    qca6390_qmi_wlfw_init(&qmi, 1u, 1u, 0xA0100000ULL, 0x00100000u);
    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    build_qmi_ok_resp(resp, 1u, QMI_WLFW_IND_REG_MSG_ID, QMI_RESULT_FAILURE);
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_ERR_IO);
    assert(qmi.state == QMI_WLFW_STATE_ERROR && qmi.fail_state == QMI_WLFW_STATE_IND_REG);
    printf("PASS: test_qmi_wlfw_handshake\n");
}

static void test_mhi_remap_ce_htc_wmi(void) {
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);
    hw->dev_ref = &dev;

    assert(qca6390_mhi_power_up(&dev) == QCA6390_OK);
    // Verify MHICFG RMW cleared NHWER=0 (all SW ERs), set NER=2, and preserved device NHWCH/NCH.
    assert(hw->bar0[MHI_CFG_OFF / 4u] == ((QCA6390_MHI_NUM_EVENT_RINGS << 16) | 0x0880u));
    // Verify CRCBAP points to 64B mhi_cmd_ctxt at +0x2100 and MHICTRLBASE/MHIDATABASE are disjoint.
    uint64_t crcbap = (uint64_t)hw->bar0[MHI_CRCBAP_LOWER_OFF / 4u] |
                      ((uint64_t)hw->bar0[MHI_CRCBAP_HIGHER_OFF / 4u] << 32);
    assert(crcbap == dev.ctrl_seg.iova + QCA6390_CTRL_SEG_CMD_CTXT_OFF);
    uint64_t ctrl_base = (uint64_t)hw->bar0[MHI_CTRLBASE_LOWER_OFF / 4u] |
                         ((uint64_t)hw->bar0[MHI_CTRLBASE_HIGHER_OFF / 4u] << 32);
    uint64_t ctrl_limit = (uint64_t)hw->bar0[MHI_CTRLLIMIT_LOWER_OFF / 4u] |
                          ((uint64_t)hw->bar0[MHI_CTRLLIMIT_HIGHER_OFF / 4u] << 32);
    uint64_t data_base = (uint64_t)hw->bar0[MHI_DATABASE_LOWER_OFF / 4u] |
                         ((uint64_t)hw->bar0[MHI_DATABASE_HIGHER_OFF / 4u] << 32);
    uint64_t data_limit = (uint64_t)hw->bar0[MHI_DATALIMIT_LOWER_OFF / 4u] |
                          ((uint64_t)hw->bar0[MHI_DATALIMIT_HIGHER_OFF / 4u] << 32);
    assert(ctrl_base <= ctrl_limit && data_base <= data_limit);
    assert(data_limit < ctrl_base || data_base > ctrl_limit);
    assert(data_base == ctrl_limit + 1ULL && data_limit == 0xFFFFFFFFULL);
    assert(hw->erdb0_writes == 1u && hw->erdb1_writes == 1u);
    assert(hw->dev_wake_writes == 1u && hw->last_dev_wake_val == 1ULL);
    assert(hw->crdb_writes == 0u);

    // Verify chans[20/21] are initialized BEFORE M0 matching Linux mhi_init_dev_ctxt() (DISABLED, rbase=0).
    const struct mhi_chan_ctxt *chans =
        (const struct mhi_chan_ctxt *)((const uint8_t *)dev.ctrl_seg.cpu + QCA6390_CTRL_SEG_CHAN_OFF);
    assert(chans[MHI_CHAN_IPCR_OUT].chcfg == MHI_CHCFG_DISABLED_NO_BRST);
    assert(chans[MHI_CHAN_IPCR_OUT].chtype == 1u && chans[MHI_CHAN_IPCR_OUT].erindex == 1u);
    assert(chans[MHI_CHAN_IPCR_OUT].rbase == 0u && chans[MHI_CHAN_IPCR_OUT].rlen == 0u);
    assert(chans[MHI_CHAN_IPCR_IN].chcfg == MHI_CHCFG_DISABLED_NO_BRST);
    assert(chans[MHI_CHAN_IPCR_IN].chtype == 2u && chans[MHI_CHAN_IPCR_IN].erindex == 1u);
    assert(chans[MHI_CHAN_IPCR_IN].rbase == 0u && chans[MHI_CHAN_IPCR_IN].rlen == 0u);

    // Verify qca6390_mhi_wait_ee() returns TIMEOUT when no EE event is queued, and OK on MHI_STATE + EE(AMSS).
    assert(qca6390_mhi_wait_ee(&dev, MHI_EE_AMSS, 2u) == QCA6390_ERR_TIMEOUT);
    {
        struct mhi_event_ctxt *ectxt0 =
            &((struct mhi_event_ctxt *)((uint8_t *)dev.ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT_OFF))[0];
        struct mhi_ring_elem *ev0 =
            (struct mhi_ring_elem *)((uint8_t *)dev.ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT0_RING_OFF);
        uint32_t idx0 = (uint32_t)((ectxt0->rp - ectxt0->rbase) / sizeof(struct mhi_ring_elem));
        ev0[idx0].ptr = 0u;
        ev0[idx0].dword[0] = ((uint32_t)MHI_STATE_M0 << 24);
        ev0[idx0].dword[1] = ((uint32_t)MHI_EV_TYPE_MHI_STATE << 16);
        uint32_t idx1 = (idx0 + 1u) % QCA6390_MHI_RING_ELEMENTS;
        ev0[idx1].ptr = 0u;
        ev0[idx1].dword[0] = ((uint32_t)MHI_EE_AMSS << 24);
        ev0[idx1].dword[1] = ((uint32_t)MHI_EV_TYPE_EE << 16);
        ectxt0->rp = ectxt0->rbase + (uint64_t)((idx1 + 1u) % QCA6390_MHI_RING_ELEMENTS) * sizeof(struct mhi_ring_elem);
    }
    assert(qca6390_mhi_wait_ee(&dev, MHI_EE_AMSS, 5u) == QCA6390_OK);
    assert(dev.m0_ev_seen == 1u && dev.ee_ev_seen == 1u && dev.exec_env == MHI_EE_AMSS);
    assert(hw->erdb0_writes == 3u);

    assert(qca6390_mhi_setup_ipcr_rings(&dev) == QCA6390_OK);
    // Verify IPCR rings reside inside [MHICTRLBASE, MHICTRLLIMIT], are 4 KiB-aligned, and CHCFG is ENABLED.
    assert(dev.ipcr_tx_ring.iova >= ctrl_base && dev.ipcr_tx_ring.iova + dev.ipcr_tx_ring.size - 1u <= ctrl_limit);
    assert(dev.ipcr_rx_ring.iova >= ctrl_base && dev.ipcr_rx_ring.iova + dev.ipcr_rx_ring.size - 1u <= ctrl_limit);
    assert((dev.ipcr_tx_ring.iova & 0xFFFu) == 0u && (dev.ipcr_rx_ring.iova & 0xFFFu) == 0u);
    assert(chans[MHI_CHAN_IPCR_OUT].chcfg == MHI_CHCFG_ENABLED_NO_BRST);
    assert(chans[MHI_CHAN_IPCR_IN].chcfg == MHI_CHCFG_ENABLED_NO_BRST);

    // Inject an unsolicited MHI_STATE(M1) event on ER0 before START_CHAN to prove start_channel
    // re-asserts DEV_WAKE on M1, updates dev->mhi_state, and skips non-CMD events.
    uint32_t wakes_before_start = hw->dev_wake_writes;
    {
        struct mhi_event_ctxt *ectxt0 =
            &((struct mhi_event_ctxt *)((uint8_t *)dev.ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT_OFF))[0];
        struct mhi_ring_elem *ev0 =
            (struct mhi_ring_elem *)((uint8_t *)dev.ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT0_RING_OFF);
        uint32_t idx0 = (uint32_t)((ectxt0->rp - ectxt0->rbase) / sizeof(struct mhi_ring_elem));
        ev0[idx0].ptr = 0u;
        ev0[idx0].dword[0] = ((uint32_t)MHI_STATE_M1 << 24);
        ev0[idx0].dword[1] = ((uint32_t)MHI_EV_TYPE_MHI_STATE << 16);
        ectxt0->rp = ectxt0->rbase + (uint64_t)((idx0 + 1u) % QCA6390_MHI_RING_ELEMENTS) * sizeof(struct mhi_ring_elem);
    }

    assert(qca6390_mhi_start_channel(&dev, MHI_CHAN_IPCR_OUT) == QCA6390_OK);
    // DEV_WAKE is asserted ONLY upon receiving MHI_STATE_M1 on ER0 (not unconditionally before CRDB).
    assert(hw->dev_wake_writes == wakes_before_start + 1u && hw->last_dev_wake_val == 1ULL);
    assert(dev.mhi_state == MHI_STATE_M1);
    assert((dev.pre_cmd_mhi_st & MHI_STATUS_READY_MASK) != 0u);
    assert(dev.last_cmd_chan == MHI_CHAN_IPCR_OUT && dev.last_cmd_cc == MHI_EV_CC_SUCCESS);
    assert(dev.last_er0_dw0 == ((uint32_t)MHI_EV_CC_SUCCESS << 24));
    assert(dev.last_er0_dw1 == ((uint32_t)MHI_EV_TYPE_CMD << 16));
    // Verify START_CHAN command code == 18 and ERDB was rung for M0+EE + MHI_STATE + CMD completion.
    const struct mhi_ring_elem *cmd_ring =
        (const struct mhi_ring_elem *)((const uint8_t *)dev.ctrl_seg.cpu + QCA6390_CTRL_SEG_CMD_RING_OFF);
    assert(((cmd_ring[0].dword[1] >> MHI_TRE_TYPE_SHIFT) & 0xFFu) == MHI_CMD_START_CHAN);
    assert(hw->erdb0_writes == 5u);
    assert(hw->last_erdb0_val == dev.ctrl_seg.iova + QCA6390_CTRL_SEG_EVT0_RING_OFF + 3u * sizeof(struct mhi_ring_elem));

    // Verify non-SUCCESS completion code (0x10 = UNDEFINED_ERR) returns QCA6390_ERR_IO & records exact chan/cc.
    hw->force_cmd_cc = 0x10u;
    assert(qca6390_mhi_start_channel(&dev, MHI_CHAN_IPCR_IN) == QCA6390_ERR_IO);
    assert(dev.last_cmd_chan == MHI_CHAN_IPCR_IN && dev.last_cmd_cc == 0x10u);
    assert(dev.last_cmd_ev_dw1 == ((uint32_t)MHI_EV_TYPE_CMD << 16));
    hw->force_cmd_cc = 0u;

    // Verify qca6390_mhi_reset_channel() emits MHI_CMD_RESET_CHAN (16) and completes on ER0.
    assert(qca6390_mhi_reset_channel(&dev, MHI_CHAN_IPCR_IN) == QCA6390_OK);
    assert(((cmd_ring[2].dword[1] >> MHI_TRE_TYPE_SHIFT) & 0xFFu) == MHI_CMD_RESET_CHAN);
    assert(dev.er_rp_idx[0] == 6u);

    uint8_t hello[64];
    size_t hello_len = 0;
    assert(qca6390_qrtr_encode_hello(hello, sizeof(hello), &hello_len, 1u) == QCA6390_OK);
    assert(qca6390_mhi_send_ipcr(&dev, hello, hello_len) == QCA6390_OK);
    assert(dev.ipcr_tx_pkt.iova >= data_base && dev.ipcr_tx_pkt.iova + dev.ipcr_tx_pkt.size - 1u <= data_limit);
    assert(hw->ipcr_chdb_writes == 1u);

    // Verify QRTR v2 packet parsing as well.
    {
        uint8_t v2_pkt[16 + 20];
        memset(v2_pkt, 0, sizeof(v2_pkt));
        v2_pkt[0] = QRTR_VERSION_2;
        v2_pkt[1] = QRTR_TYPE_NEW_SERVER;
        v2_pkt[2] = 0u;
        v2_pkt[3] = 0u;
        v2_pkt[4] = 20u;
        v2_pkt[8] = 7u;   // src_node=7
        v2_pkt[10] = 0xFEu; v2_pkt[11] = 0xFFu; // QRTR_PORT_CTRL
        v2_pkt[12] = 0xFFu; v2_pkt[13] = 0xFFu;
        v2_pkt[14] = 0xFEu; v2_pkt[15] = 0xFFu;
        uint32_t ctrl[5] = { QRTR_TYPE_NEW_SERVER, QCA6390_WLFW_SERVICE_ID, 0u, 7u, 0x2222u };
        memcpy(v2_pkt + 16u, ctrl, sizeof(ctrl));
        struct qca6390_qrtr_msg v2_msg;
        assert(qca6390_qrtr_parse_packet(v2_pkt, sizeof(v2_pkt), &v2_msg) == QCA6390_OK);
        assert(v2_msg.version == QRTR_VERSION_2 && v2_msg.type == QRTR_TYPE_NEW_SERVER);
        assert(v2_msg.src_node == 7u && v2_msg.src_port == QRTR_PORT_CTRL);
        assert(v2_msg.ctrl_service == QCA6390_WLFW_SERVICE_ID && v2_msg.ctrl_port == 0x2222u);
    }
    // Verify IPCR TX TRE has TRE_TYPE=2 (TRANSFER) in bits[23:16] and IEOT in BIT(9).
    const struct mhi_ring_elem *tx_ring = (const struct mhi_ring_elem *)dev.ipcr_tx_ring.cpu;
    assert(tx_ring[0].dword[1] == ((MHI_TRE_TYPE_TRANSFER << MHI_TRE_TYPE_SHIFT) | MHI_TRE_IEOT));

    // CE pipes at 0x00A00000 -> must trigger PCIE_REMAP_CTRL_OFF (0x310C) with BIT(30).
    uint32_t tx_hp = QCA6390_CE_SOC_BASE + QCA6390_CE_WMI_TX_PIPE * QCA6390_CE_PIPE_STRIDE + QCA6390_CE_SRNG_SRC_HP_OFF;
    uint32_t rx_hp = QCA6390_CE_SOC_BASE + QCA6390_CE_WMI_RX_PIPE * QCA6390_CE_PIPE_STRIDE + QCA6390_CE_SRNG_DST_HP_OFF;
    assert(qca6390_ce_init_pipe(&dev, &dev.ce_wmi_tx, QCA6390_CE_WMI_TX_PIPE, 4u, tx_hp, tx_hp + 8u) == QCA6390_OK);
    assert(qca6390_ce_init_pipe(&dev, &dev.ce_wmi_rx, QCA6390_CE_WMI_RX_PIPE, 4u, rx_hp, rx_hp + 8u) == QCA6390_OK);

    assert(qca6390_ce_send(&dev, &dev.ce_wmi_tx, 0xA0001000ULL, 64u, 0x11u) == QCA6390_OK);
    assert(hw->remap_ctrl == (QCA6390_PCIE_REMAP_ENABLE | ((QCA6390_CE_SOC_BASE >> 19) & 0x3FFu)));
    assert(qca6390_ce_recv_submit(&dev, &dev.ce_wmi_rx, 0xA0005000ULL, 2048u) == QCA6390_OK);
    assert(hw->ce_hp_writes == 2u);

    uint8_t pkt[32];
    size_t len = 0;
    assert(qca6390_htc_encode_connect_svc(HTC_SVC_WMI_CONTROL, pkt, sizeof(pkt), &len) == QCA6390_OK);
    assert(qca6390_wmi_encode_init(pkt, sizeof(pkt), &len, 1u) == QCA6390_OK);
    assert(((uint32_t)pkt[0] | ((uint32_t)pkt[1] << 8)) == WMI_INIT_CMDID);
    assert(qca6390_wmi_encode_start_scan(pkt, sizeof(pkt), &len, 42u, 0u, 2412u) == QCA6390_OK);
    assert(((uint32_t)pkt[0] | ((uint32_t)pkt[1] << 8)) == WMI_START_SCAN_CMDID);

    // Verify MHI_STATE_SYS_ERR (0xFF) on ER0 causes early QCA6390_ERR_IO return and updates dev.mhi_state.
    {
        struct mhi_event_ctxt *ectxt0 =
            &((struct mhi_event_ctxt *)((uint8_t *)dev.ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT_OFF))[0];
        struct mhi_ring_elem *ev0 =
            (struct mhi_ring_elem *)((uint8_t *)dev.ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT0_RING_OFF);
        uint32_t idx0 = (uint32_t)((ectxt0->rp - ectxt0->rbase) / sizeof(struct mhi_ring_elem));
        ev0[idx0].ptr = 0u;
        ev0[idx0].dword[0] = ((uint32_t)MHI_STATE_SYS_ERR << 24);
        ev0[idx0].dword[1] = ((uint32_t)MHI_EV_TYPE_MHI_STATE << 16);
        ectxt0->rp = ectxt0->rbase + (uint64_t)((idx0 + 1u) % QCA6390_MHI_RING_ELEMENTS) * sizeof(struct mhi_ring_elem);
    }
    assert(qca6390_mhi_wait_ee(&dev, MHI_EE_AMSS, 5u) == QCA6390_ERR_IO);
    assert(dev.mhi_state == MHI_STATE_SYS_ERR);

    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_mhi_remap_ce_htc_wmi\n");
}

static void mock_inject_er1_event(struct qca6390_wifi *dev, uint32_t chid, uint64_t tre_iova, uint16_t len) {
    struct mhi_event_ctxt *ectxt =
        &((struct mhi_event_ctxt *)((uint8_t *)dev->ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT_OFF))[1];
    struct mhi_ring_elem *ev1 =
        (struct mhi_ring_elem *)((uint8_t *)dev->ctrl_seg.cpu + QCA6390_CTRL_SEG_EVT1_RING_OFF);
    uint32_t cur_idx = (uint32_t)((ectxt->rp - ectxt->rbase) / sizeof(struct mhi_ring_elem));
    ev1[cur_idx].ptr = tre_iova;
    ev1[cur_idx].dword[0] = ((uint32_t)MHI_EV_CC_EOT << 24) | (uint32_t)len;
    ev1[cur_idx].dword[1] = (chid << 24) | ((uint32_t)MHI_EV_TYPE_TX << 16);
    uint32_t next_idx = (cur_idx + 1u) % QCA6390_MHI_ER1_ELEMENTS;
    ectxt->rp = ectxt->rbase + (uint64_t)next_idx * sizeof(struct mhi_ring_elem);
}

static void mock_deliver_ipcr_rx(struct qca6390_wifi *dev, uint32_t *rx_tre_cursor,
                                 const uint8_t *pkt, size_t pkt_len) {
    struct mhi_ring_elem *rx_ring = (struct mhi_ring_elem *)dev->ipcr_rx_ring.cpu;
    uint32_t tre_idx = (*rx_tre_cursor) % QCA6390_MHI_IPCR_ELEMENTS;
    uint64_t buf_iova = rx_ring[tre_idx].ptr;
    void *buf_cpu = NULL;
    for (uint32_t i = 0u; i < QCA6390_IPCR_RX_BUF_COUNT; ++i) {
        if (dev->ipcr_rx_bufs[i].iova == buf_iova) {
            buf_cpu = dev->ipcr_rx_bufs[i].cpu;
            break;
        }
    }
    assert(buf_cpu != NULL);
    memcpy(buf_cpu, pkt, pkt_len);
    uint64_t tre_iova = dev->ipcr_rx_ring.iova + (uint64_t)tre_idx * sizeof(struct mhi_ring_elem);
    mock_inject_er1_event(dev, MHI_CHAN_IPCR_IN, tre_iova, (uint16_t)pkt_len);
    *rx_tre_cursor = (tre_idx + 1u) % QCA6390_MHI_IPCR_ELEMENTS;
}

static void build_qrtr_new_server(uint8_t *buf, uint32_t src_node, uint32_t svc,
                                  uint32_t inst, uint32_t node, uint32_t port) {
    memset(buf, 0, 52u);
    uint32_t hdr[8] = {
        QRTR_VERSION_1, QRTR_TYPE_NEW_SERVER, src_node, QRTR_PORT_CTRL,
        0u, 20u, 0xFFFFFFFFu, QRTR_PORT_CTRL
    };
    uint32_t ctrl[5] = { QRTR_TYPE_NEW_SERVER, svc, inst, node, port };
    memcpy(buf, hdr, sizeof(hdr));
    memcpy(buf + 32u, ctrl, sizeof(ctrl));
}

static void test_ipcr_rx_pool_and_wlfw_step(void) {
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);
    hw->dev_ref = &dev;

    assert(qca6390_mhi_power_up(&dev) == QCA6390_OK);
    assert(qca6390_mhi_setup_ipcr_rings(&dev) == QCA6390_OK);
    assert(qca6390_mhi_start_channel(&dev, MHI_CHAN_IPCR_OUT) == QCA6390_OK);
    assert(qca6390_mhi_start_channel(&dev, MHI_CHAN_IPCR_IN) == QCA6390_OK);

    // 1. Post IPCR RX buffer pool (8 x 4 KiB) & verify CHDB[21] and TREs.
    assert(qca6390_mhi_post_ipcr_rx_bufs(&dev) == QCA6390_OK);
    assert(dev.ipcr_rx_posted == 1u);
    assert(dev.ipcr_rx_wp == QCA6390_IPCR_RX_BUF_COUNT);
    assert(hw->ipcr_in_chdb_writes == 1u);
    assert(hw->last_ipcr_in_chdb_val ==
           dev.ipcr_rx_ring.iova + (uint64_t)QCA6390_IPCR_RX_BUF_COUNT * sizeof(struct mhi_ring_elem));
    const struct mhi_ring_elem *rx_ring = (const struct mhi_ring_elem *)dev.ipcr_rx_ring.cpu;
    for (uint32_t i = 0u; i < QCA6390_IPCR_RX_BUF_COUNT; ++i) {
        assert(rx_ring[i].ptr == dev.ipcr_rx_bufs[i].iova);
        assert(rx_ring[i].dword[0] == QCA6390_IPCR_RX_BUF_SIZE);
        assert(rx_ring[i].dword[1] == ((MHI_TRE_TYPE_TRANSFER << MHI_TRE_TYPE_SHIFT) | MHI_TRE_IEOT));
    }
    // Second call must be idempotent.
    assert(qca6390_mhi_post_ipcr_rx_bufs(&dev) == QCA6390_OK);
    assert(hw->ipcr_in_chdb_writes == 1u);

    // Initialize QMI WLFW waiting for QRTR NEW_SERVER(0x45).
    qca6390_qmi_wlfw_init(&dev.qmi, 0u, 0u, 0xA0200000ULL, 0x00040000u);
    assert(dev.qmi.state == QMI_WLFW_STATE_INIT);
    assert(dev.qmi.wlfw_discovered == 0u);

    uint8_t rx_buf[QCA6390_IPCR_RX_BUF_SIZE];
    size_t rx_len = 0u;
    assert(qca6390_mhi_poll_ipcr_rx(&dev, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_ERR_TIMEOUT);

    // 2. Inject a ch20 TX completion (must be skipped) + QRTR HELLO from node 7 on ch21.
    uint32_t rx_tre_cursor = 0u;
    mock_inject_er1_event(&dev, MHI_CHAN_IPCR_OUT, dev.ipcr_tx_ring.iova, 52u);
    uint8_t hello_pkt[64];
    size_t hello_len = 0u;
    assert(qca6390_qrtr_encode_hello(hello_pkt, sizeof(hello_pkt), &hello_len, 7u) == QCA6390_OK);
    mock_deliver_ipcr_rx(&dev, &rx_tre_cursor, hello_pkt, hello_len);

    assert(qca6390_mhi_poll_ipcr_rx(&dev, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
    assert(rx_len == hello_len);
    assert(hw->ipcr_in_chdb_writes == 2u); // Buffer re-posted to CHDB[21]
    assert(dev.ipcr_rx_wp == QCA6390_IPCR_RX_BUF_COUNT + 1u);
    assert(rx_ring[QCA6390_IPCR_RX_BUF_COUNT].ptr == dev.ipcr_rx_bufs[0].iova);
    assert(qca6390_wlfw_step_rx(&dev, rx_buf, rx_len, NULL, 0u) == QCA6390_OK);
    assert(dev.qrtr_hello_rx == 1u && dev.qrtr_remote_node == 7u);
    assert(dev.qmi.state == QMI_WLFW_STATE_INIT);

    // 3. Deliver unrelated NEW_SERVER (0x99) -> ignored.
    uint8_t ns_pkt[52];
    build_qrtr_new_server(ns_pkt, 7u, 0x99u, 0u, 7u, 0x0042u);
    mock_deliver_ipcr_rx(&dev, &rx_tre_cursor, ns_pkt, sizeof(ns_pkt));
    assert(qca6390_mhi_poll_ipcr_rx(&dev, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
    assert(qca6390_wlfw_step_rx(&dev, rx_buf, rx_len, NULL, 0u) == QCA6390_OK);
    assert(dev.qmi.wlfw_discovered == 0u && dev.qmi.state == QMI_WLFW_STATE_INIT);

    // 4. Deliver NEW_SERVER for WLFW (0x45) -> discovers node 7 / port 0x1234 and auto-sends IND_REG!
    uint8_t bdf[3000];
    memset(bdf, 0x5Au, sizeof(bdf));
    build_qrtr_new_server(ns_pkt, 7u, QCA6390_WLFW_SERVICE_ID, 0u, 7u, 0x1234u);
    mock_deliver_ipcr_rx(&dev, &rx_tre_cursor, ns_pkt, sizeof(ns_pkt));
    assert(qca6390_mhi_poll_ipcr_rx(&dev, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
    assert(qca6390_wlfw_step_rx(&dev, rx_buf, rx_len, bdf, sizeof(bdf)) == QCA6390_OK);
    assert(dev.qmi.wlfw_discovered == 1u);
    assert(dev.qmi.wlfw_node == 7u && dev.qmi.wlfw_port == 0x1234u);
    assert(dev.qmi.state == QMI_WLFW_STATE_IND_REG);
    assert(hw->ipcr_chdb_writes == 1u);

    // 5. Drive full QCA6390 ath11k QMI WLFW handshake (9 host requests + 3 FW indications + 1 unsolicited ind).
    bdf[0] = 0x7Fu; bdf[1] = 'E'; bdf[2] = 'L'; bdf[3] = 'F';
    const uint16_t expected_msgs[9] = {
        QMI_WLFW_IND_REG_MSG_ID,
        QMI_WLFW_HOST_CAP_MSG_ID,
        QMI_WLFW_RESPOND_MEM_MSG_ID,
        QMI_WLFW_CAP_MSG_ID,
        QMI_WLFW_BDF_DOWNLOAD_MSG_ID,
        QMI_WLFW_BDF_DOWNLOAD_MSG_ID,
        QMI_WLFW_M3_INFO_MSG_ID,
        QMI_WLFW_WLAN_CFG_MSG_ID,
        QMI_WLFW_WLAN_MODE_MSG_ID,
    };
    for (unsigned step = 0u; step < 9u; ++step) {
        // Inspect the QRTR DATA request that qca6390_wlfw_step_rx just sent into dev.ipcr_tx_pkt.
        const struct mhi_ring_elem *tx_ring = (const struct mhi_ring_elem *)dev.ipcr_tx_ring.cpu;
        uint32_t last_tx_idx = (dev.ipcr_tx_wp + QCA6390_MHI_IPCR_ELEMENTS - 1u) % QCA6390_MHI_IPCR_ELEMENTS;
        size_t tx_len = tx_ring[last_tx_idx].dword[0];
        struct qca6390_qrtr_msg tx_msg;
        const uint8_t *last_tx_buf = (const uint8_t *)dev.ipcr_tx_pkt.cpu + (size_t)(last_tx_idx & 3u) * 4096u;
        assert(qca6390_qrtr_parse_packet(last_tx_buf, tx_len, &tx_msg) == QCA6390_OK);
        assert(tx_msg.type == QRTR_TYPE_DATA);
        assert(tx_msg.dst_node == 7u && tx_msg.dst_port == 0x1234u);
        assert(tx_msg.size >= QMI_HDR_SIZE);

        uint16_t txn_id = (uint16_t)tx_msg.payload[1] | ((uint16_t)tx_msg.payload[2] << 8);
        uint16_t msg_id = (uint16_t)tx_msg.payload[3] | ((uint16_t)tx_msg.payload[4] << 8);
        assert(msg_id == expected_msgs[step]);
        // CE pipes must NOT be touched during QMI WLFW (doing so before QMI_WLFW_STATE_READY
        // causes QCA6390 MHI SYS_ERR 0xFF05 on live hardware).
        assert(dev.ce_hw_ready == 0u);

        // Interleave an unsolicited QMI INDICATION (0x003E cold_boot_cal_done) before CAP_RESP to verify no state corruption.
        if (step == 3u) {
            uint8_t ind_qmi[QMI_HDR_SIZE];
            size_t ind_qmi_len = build_qmi_ind(ind_qmi, 99u, 0x003Eu, NULL, 0u);
            uint8_t ind_qrtr[64];
            size_t ind_qrtr_len = 0u;
            assert(qca6390_qrtr_encode_data(ind_qrtr, sizeof(ind_qrtr), &ind_qrtr_len,
                                            7u, 0x1234u, 1u, 1u, ind_qmi, ind_qmi_len) == QCA6390_OK);
            mock_deliver_ipcr_rx(&dev, &rx_tre_cursor, ind_qrtr, ind_qrtr_len);
            assert(qca6390_mhi_poll_ipcr_rx(&dev, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
            assert(qca6390_wlfw_step_rx(&dev, rx_buf, rx_len, bdf, sizeof(bdf)) == QCA6390_OK);
            assert(dev.qmi.last_ind_msg_id == 0x003Eu);
            assert(dev.qmi.state == QMI_WLFW_STATE_CAP);
        }

        uint8_t qmi_resp[14];
        build_qmi_ok_resp(qmi_resp, txn_id, msg_id, QMI_RESULT_SUCCESS);
        uint8_t qrtr_resp[64];
        size_t qrtr_resp_len = 0u;
        assert(qca6390_qrtr_encode_data(qrtr_resp, sizeof(qrtr_resp), &qrtr_resp_len,
                                        7u, 0x1234u, 1u, 1u, qmi_resp, sizeof(qmi_resp)) == QCA6390_OK);
        mock_deliver_ipcr_rx(&dev, &rx_tre_cursor, qrtr_resp, qrtr_resp_len);
        assert(qca6390_mhi_poll_ipcr_rx(&dev, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
        assert(qca6390_wlfw_step_rx(&dev, rx_buf, rx_len, bdf, sizeof(bdf)) == QCA6390_OK);

        // Deliver firmware indications when state machine enters WAIT_* states.
        if (step == 1u) {
            assert(dev.qmi.state == QMI_WLFW_STATE_WAIT_MEM_REQ);
            uint32_t seg_sz[2] = { 0x4000u, 0x2000u };
            uint32_t seg_ty[2] = { 1u, 4u };
            uint8_t mem_ind[128];
            size_t mem_ind_len = build_request_mem_ind(mem_ind, 10u, 2u, seg_sz, seg_ty);
            uint8_t mem_qrtr[192];
            size_t mem_qrtr_len = 0u;
            assert(qca6390_qrtr_encode_data(mem_qrtr, sizeof(mem_qrtr), &mem_qrtr_len,
                                            7u, 0x1234u, 1u, 1u, mem_ind, mem_ind_len) == QCA6390_OK);
            mock_deliver_ipcr_rx(&dev, &rx_tre_cursor, mem_qrtr, mem_qrtr_len);
            assert(qca6390_mhi_poll_ipcr_rx(&dev, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
            assert(qca6390_wlfw_step_rx(&dev, rx_buf, rx_len, bdf, sizeof(bdf)) == QCA6390_OK);
            assert(dev.qmi.state == QMI_WLFW_STATE_RESPOND_MEM && dev.qmi.mem_seg_count == 2u);
            assert(dev.qmi_mem_bufs[0].cpu != NULL && dev.qmi_mem_bufs[1].cpu != NULL);
        } else if (step == 2u) {
            assert(dev.qmi.state == QMI_WLFW_STATE_WAIT_MEM_RDY);
            uint8_t rdy_ind[QMI_HDR_SIZE];
            size_t rdy_ind_len = build_qmi_ind(rdy_ind, 11u, QMI_WLFW_FW_MEM_READY_IND_MSG_ID, NULL, 0u);
            uint8_t rdy_qrtr[64];
            size_t rdy_qrtr_len = 0u;
            assert(qca6390_qrtr_encode_data(rdy_qrtr, sizeof(rdy_qrtr), &rdy_qrtr_len,
                                            7u, 0x1234u, 1u, 1u, rdy_ind, rdy_ind_len) == QCA6390_OK);
            mock_deliver_ipcr_rx(&dev, &rx_tre_cursor, rdy_qrtr, rdy_qrtr_len);
            assert(qca6390_mhi_poll_ipcr_rx(&dev, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
            assert(qca6390_wlfw_step_rx(&dev, rx_buf, rx_len, bdf, sizeof(bdf)) == QCA6390_OK);
            assert(dev.qmi.state == QMI_WLFW_STATE_CAP);
        } else if (step == 6u) {
            assert(dev.qmi.state == QMI_WLFW_STATE_WAIT_INIT);
            uint8_t init_ind[QMI_HDR_SIZE];
            size_t init_ind_len = build_qmi_ind(init_ind, 12u, QMI_WLFW_FW_INIT_DONE_IND_MSG_ID, NULL, 0u);
            uint8_t init_qrtr[64];
            size_t init_qrtr_len = 0u;
            assert(qca6390_qrtr_encode_data(init_qrtr, sizeof(init_qrtr), &init_qrtr_len,
                                            7u, 0x1234u, 1u, 1u, init_ind, init_ind_len) == QCA6390_OK);
            mock_deliver_ipcr_rx(&dev, &rx_tre_cursor, init_qrtr, init_qrtr_len);
            assert(qca6390_mhi_poll_ipcr_rx(&dev, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
            assert(qca6390_wlfw_step_rx(&dev, rx_buf, rx_len, bdf, sizeof(bdf)) == QCA6390_OK);
            assert(dev.qmi.state == QMI_WLFW_STATE_WLAN_CFG);
        }
    }

    assert(dev.qmi.state == QMI_WLFW_STATE_READY);
    assert(dev.qmi.bdf_offset == sizeof(bdf));
    assert(dev.qmi.ind_count == 4u);
    assert(hw->ipcr_chdb_writes == 9u);

    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_ipcr_rx_pool_and_wlfw_step\n");
}

static size_t build_mgmt_frame(uint8_t *buf, uint8_t subtype, const uint8_t bssid[6],
                               uint16_t beacon_int, uint16_t cap_info,
                               const char *ssid, int include_ds_chan, uint8_t ds_chan,
                               int include_rsn) {
    memset(buf, 0, 256u);
    uint16_t fc = (uint16_t)((uint16_t)(subtype & 0x0Fu) << 4); // type=0 (Mgmt)
    buf[0] = (uint8_t)(fc & 0xFFu);
    buf[1] = (uint8_t)(fc >> 8);
    memset(buf + 4u, 0xFF, 6u);      // DA = broadcast
    memcpy(buf + 10u, bssid, 6u);    // SA = BSSID
    memcpy(buf + 16u, bssid, 6u);    // BSSID
    buf[32] = (uint8_t)(beacon_int & 0xFFu);
    buf[33] = (uint8_t)(beacon_int >> 8);
    buf[34] = (uint8_t)(cap_info & 0xFFu);
    buf[35] = (uint8_t)(cap_info >> 8);

    size_t pos = 36u;
    // Tag 0: SSID
    size_t ssid_len = ssid ? strlen(ssid) : 0u;
    buf[pos++] = 0u;
    buf[pos++] = (uint8_t)ssid_len;
    if (ssid_len > 0u) {
        memcpy(buf + pos, ssid, ssid_len);
        pos += ssid_len;
    }
    // Tag 3: DS Parameter Set
    if (include_ds_chan) {
        buf[pos++] = 3u;
        buf[pos++] = 1u;
        buf[pos++] = ds_chan;
    }
    // Tag 48: RSN IE (WPA2-PSK CCMP, 20-byte body)
    if (include_rsn) {
        static const uint8_t kRsnBody[20] = {
            0x01, 0x00,                   // Version 1
            0x00, 0x0F, 0xAC, 0x04,       // Group cipher: CCMP
            0x01, 0x00,                   // Pairwise count: 1
            0x00, 0x0F, 0xAC, 0x04,       // Pairwise: CCMP
            0x01, 0x00,                   // AKM count: 1
            0x00, 0x0F, 0xAC, 0x02,       // AKM: PSK
            0x0C, 0x00                    // RSN capabilities
        };
        buf[pos++] = 48u;
        buf[pos++] = (uint8_t)sizeof(kRsnBody);
        memcpy(buf + pos, kRsnBody, sizeof(kRsnBody));
        pos += sizeof(kRsnBody);
    }
    return pos;
}

static void put_u32_le_test(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void test_beacon_parser_and_wmi_scan_cache(void) {
    // 1. Frequency-to-channel mapping (2.4 GHz & 5 GHz).
    assert(qca6390_freq_to_chan(2412u) == 1u);
    assert(qca6390_freq_to_chan(2437u) == 6u);
    assert(qca6390_freq_to_chan(2472u) == 13u);
    assert(qca6390_freq_to_chan(2484u) == 14u);
    assert(qca6390_freq_to_chan(5180u) == 36u);
    assert(qca6390_freq_to_chan(5240u) == 48u);
    assert(qca6390_freq_to_chan(5745u) == 149u);
    assert(qca6390_freq_to_chan(5825u) == 165u);
    assert(qca6390_freq_to_chan(2400u) == 0u);
    assert(qca6390_freq_to_chan(5181u) == 0u);

    uint8_t frame[256];
    struct qca6390_bss_entry bss;

    // 2. Open AP Beacon (subtype 8) with DS Param IE.
    const uint8_t bssid_open[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x01 };
    size_t flen = build_mgmt_frame(frame, 8u, bssid_open, 100u, 0x0401u, "EnumaOpen", 1, 6u, 0);
    assert(qca6390_parse_mgmt_beacon(frame, flen, 2437u, -52, &bss) == QCA6390_OK);
    assert(memcmp(bss.bssid, bssid_open, 6u) == 0);
    assert(bss.ssid_len == 9u && memcmp(bss.ssid, "EnumaOpen", 9u) == 0);
    assert(bss.channel == 6u && bss.freq_mhz == 2437u);
    assert(bss.beacon_interval == 100u && bss.cap_info == 0x0401u);
    assert(bss.rssi_dbm == -52);
    assert(bss.is_wpa2 == 0u && bss.rsn_ie_len == 0u);
    assert(bss.ie_len == (uint8_t)(flen - 36u));

    // 3. WPA2-PSK Probe Response (subtype 5) on 5 GHz (channel derived from freq, no DS Param IE).
    const uint8_t bssid_wpa2[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x02 };
    flen = build_mgmt_frame(frame, 5u, bssid_wpa2, 100u, 0x0411u, "EnumaWPA2_5G", 0, 0u, 1);
    assert(qca6390_parse_mgmt_beacon(frame, flen, 5180u, -47, &bss) == QCA6390_OK);
    assert(memcmp(bss.bssid, bssid_wpa2, 6u) == 0);
    assert(bss.ssid_len == 12u && memcmp(bss.ssid, "EnumaWPA2_5G", 12u) == 0);
    assert(bss.channel == 36u && bss.freq_mhz == 5180u);
    assert(bss.rssi_dbm == -47);
    assert(bss.is_wpa2 == 1u && bss.rsn_ie_len == 22u);
    assert(bss.rsn_ie[0] == 48u && bss.rsn_ie[1] == 20u);

    // 4. Hidden SSID Beacon where DS Param IE (ch 11) overrides mismatched freq (2412).
    const uint8_t bssid_hidden[6] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x03 };
    flen = build_mgmt_frame(frame, 8u, bssid_hidden, 200u, 0x0411u, "", 1, 11u, 1);
    assert(qca6390_parse_mgmt_beacon(frame, flen, 2412u, -68, &bss) == QCA6390_OK);
    assert(bss.ssid_len == 0u);
    assert(bss.channel == 11u);
    assert(bss.is_wpa2 == 1u);

    // Negative parser checks: too short, non-mgmt type, wrong subtype.
    assert(qca6390_parse_mgmt_beacon(frame, 35u, 2412u, -60, &bss) == QCA6390_ERR_PARAM);
    frame[0] = 0x08u; // type=2 (Data)
    assert(qca6390_parse_mgmt_beacon(frame, flen, 2412u, -60, &bss) == QCA6390_ERR_PROTO);
    frame[0] = 0x00u; // type=0 (Mgmt), subtype=0 (Assoc Req)
    assert(qca6390_parse_mgmt_beacon(frame, flen, 2412u, -60, &bss) == QCA6390_ERR_PROTO);

    // 5. BSS scan cache: BSSID dedup, RSSI update, hidden-SSID preservation & 32-entry eviction.
    struct qca6390_scan_cache cache;
    memset(&cache, 0, sizeof(cache));

    flen = build_mgmt_frame(frame, 8u, bssid_open, 100u, 0x0401u, "EnumaOpen", 1, 1u, 0);
    assert(qca6390_parse_mgmt_beacon(frame, flen, 2412u, -75, &bss) == QCA6390_OK);
    assert(qca6390_scan_cache_upsert(&cache, &bss) == QCA6390_OK);
    assert(cache.count == 1u && cache.scan_gen == 1u && cache.entries[0].rssi_dbm == -75);

    // Same BSSID with stronger RSSI & updated channel -> deduped, not duplicated.
    flen = build_mgmt_frame(frame, 8u, bssid_open, 100u, 0x0401u, "", 1, 6u, 0);
    assert(qca6390_parse_mgmt_beacon(frame, flen, 2437u, -49, &bss) == QCA6390_OK);
    assert(qca6390_scan_cache_upsert(&cache, &bss) == QCA6390_OK);
    assert(cache.count == 1u && cache.scan_gen == 2u);
    assert(cache.entries[0].rssi_dbm == -49 && cache.entries[0].channel == 6u);
    assert(cache.entries[0].ssid_len == 9u && memcmp(cache.entries[0].ssid, "EnumaOpen", 9u) == 0);

    // Fill cache to 32 entries (entry 10 is weakest at -94 dBm).
    memset(&cache, 0, sizeof(cache));
    for (uint32_t i = 0u; i < QCA6390_SCAN_CACHE_MAX; ++i) {
        struct qca6390_bss_entry e;
        memset(&e, 0, sizeof(e));
        e.bssid[0] = 0x02u;
        e.bssid[5] = (uint8_t)i;
        e.channel = 1u;
        e.freq_mhz = 2412u;
        e.rssi_dbm = (i == 10u) ? (int16_t)-94 : (int16_t)(-55 - (int16_t)(i % 20u));
        assert(qca6390_scan_cache_upsert(&cache, &e) == QCA6390_OK);
    }
    assert(cache.count == QCA6390_SCAN_CACHE_MAX);

    // Insert 33rd AP at -42 dBm -> must evict slot 10 (-94 dBm).
    struct qca6390_bss_entry strong;
    memset(&strong, 0, sizeof(strong));
    strong.bssid[0] = 0x02u;
    strong.bssid[5] = 0xFEu;
    strong.channel = 36u;
    strong.freq_mhz = 5180u;
    strong.rssi_dbm = -42;
    assert(qca6390_scan_cache_upsert(&cache, &strong) == QCA6390_OK);
    assert(cache.count == QCA6390_SCAN_CACHE_MAX);
    assert(cache.entries[10].bssid[5] == 0xFEu && cache.entries[10].rssi_dbm == -42);

    // 6. WMI_MGMT_RX_EVENTID end-to-end into scan cache.
    memset(&cache, 0, sizeof(cache));
    flen = build_mgmt_frame(frame, 8u, bssid_wpa2, 100u, 0x0411u, "WmiRxAP", 0, 0u, 1);
    uint8_t wmi_evt[QCA6390_WMI_MGMT_RX_HDR_SIZE + 256u];
    put_u32_le_test(wmi_evt + 0u, WMI_MGMT_RX_EVENTID);
    put_u32_le_test(wmi_evt + 4u, 5745u); // ch 149
    put_u32_le_test(wmi_evt + 8u, (uint32_t)(int32_t)-58);
    put_u32_le_test(wmi_evt + 12u, (uint32_t)flen);
    memcpy(wmi_evt + QCA6390_WMI_MGMT_RX_HDR_SIZE, frame, flen);
    assert(qca6390_wmi_parse_mgmt_rx(wmi_evt, QCA6390_WMI_MGMT_RX_HDR_SIZE + flen, &cache) == QCA6390_OK);
    assert(cache.count == 1u);
    assert(memcmp(cache.entries[0].bssid, bssid_wpa2, 6u) == 0);
    assert(cache.entries[0].ssid_len == 7u && memcmp(cache.entries[0].ssid, "WmiRxAP", 7u) == 0);
    assert(cache.entries[0].channel == 149u && cache.entries[0].rssi_dbm == -58);
    assert(cache.entries[0].is_wpa2 == 1u && cache.entries[0].rsn_ie_len == 22u);

    // Reject wrong WMI event ID and truncated payload.
    put_u32_le_test(wmi_evt + 0u, 0x9999u);
    assert(qca6390_wmi_parse_mgmt_rx(wmi_evt, QCA6390_WMI_MGMT_RX_HDR_SIZE + flen, &cache) == QCA6390_ERR_PROTO);
    put_u32_le_test(wmi_evt + 0u, WMI_MGMT_RX_EVENTID);
    assert(qca6390_wmi_parse_mgmt_rx(wmi_evt, QCA6390_WMI_MGMT_RX_HDR_SIZE + flen - 1u, &cache) == QCA6390_ERR_PROTO);

    // 7. WMI_VDEV_CREATE_CMDID encoding validation.
    const uint8_t sta_mac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
    uint8_t vdev_cmd[64];
    size_t vdev_len = 0u;
    assert(qca6390_wmi_encode_vdev_create(vdev_cmd, sizeof(vdev_cmd), &vdev_len, 0u, sta_mac) == QCA6390_OK);
    assert(vdev_len == 28u);
    assert(((uint32_t)vdev_cmd[0] | ((uint32_t)vdev_cmd[1] << 8) |
            ((uint32_t)vdev_cmd[2] << 16) | ((uint32_t)vdev_cmd[3] << 24)) == WMI_VDEV_CREATE_CMDID);
    assert(vdev_cmd[8] == WMI_VDEV_TYPE_STA); // 2 = WMI_VDEV_TYPE_STA
    assert(memcmp(vdev_cmd + 16u, sta_mac, 6u) == 0);
    assert(qca6390_wmi_encode_vdev_create(vdev_cmd, 16u, &vdev_len, 0u, sta_mac) == QCA6390_ERR_PARAM);

    // 8. qca6390_wmi_trigger_scan over CE WMI TX pipe gated on htc.ready.
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);
    uint32_t tx_hp = QCA6390_CE_SOC_BASE + QCA6390_CE_WMI_TX_PIPE * QCA6390_CE_PIPE_STRIDE + QCA6390_CE_SRNG_SRC_HP_OFF;
    assert(qca6390_ce_init_pipe(&dev, &dev.ce_wmi_tx, QCA6390_CE_WMI_TX_PIPE, 4u, tx_hp, tx_hp + 8u) == QCA6390_OK);
    assert(qca6390_wmi_trigger_scan(&dev, 7u, 0u) == QCA6390_ERR_IO); // htc.ready == 0

    dev.htc.wmi_eid = 2u;
    dev.htc.ready = 1;
    assert(qca6390_wmi_trigger_scan(&dev, 7u, 0u) == QCA6390_OK);
    assert(hw->ce_hp_writes == 1u);
    const uint8_t *tx_pkt = (const uint8_t *)dev.wmi_tx_buf.cpu;
    assert(tx_pkt[0] == 2u); // HTC WMI endpoint ID
    assert(((uint32_t)tx_pkt[8] | ((uint32_t)tx_pkt[9] << 8)) == WMI_START_SCAN_CMDID);
    assert(tx_pkt[12] == 7u); // scan_id

    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_beacon_parser_and_wmi_scan_cache\n");
}

static uint32_t get_u32_le_test(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void test_wmi_assoc_and_wpa2_handshake(void) {
    // 1. IEEE 802.11i official PBKDF2-HMAC-SHA1 test vector:
    //    passphrase="password", ssid="IEEE" -> f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e
    static const uint8_t expected_pmk[32] = {
        0xf4, 0x2c, 0x6f, 0xc5, 0x2d, 0xf0, 0xeb, 0xef,
        0x9e, 0xbb, 0x4b, 0x90, 0xb3, 0x8a, 0x5f, 0x90,
        0x2e, 0x83, 0xfe, 0x1b, 0x13, 0x5a, 0x70, 0xe2,
        0x3a, 0xed, 0x76, 0x2e, 0x97, 0x10, 0xa1, 0x2e,
    };
    uint8_t pmk[32];
    qca6390_wpa2_derive_pmk("password", 8u, (const uint8_t *)"IEEE", 4u, pmk);
    assert(memcmp(pmk, expected_pmk, sizeof(expected_pmk)) == 0);

    // 2. PRF-384 PTK derivation: determinism + min/max MAC and Nonce symmetry.
    const uint8_t aa[6]  = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01 };
    const uint8_t spa[6] = { 0x02, 0x82, 0x50, 0x63, 0x90, 0x01 };
    uint8_t anonce[32], snonce[32];
    for (unsigned i = 0u; i < 32u; ++i) {
        anonce[i] = (uint8_t)(0x10u + i);
        snonce[i] = (uint8_t)(0x80u + i);
    }
    uint8_t ptk1[48], ptk2[48], ptk_swap[48];
    qca6390_wpa2_derive_ptk(pmk, aa, spa, anonce, snonce, ptk1);
    qca6390_wpa2_derive_ptk(pmk, aa, spa, anonce, snonce, ptk2);
    qca6390_wpa2_derive_ptk(pmk, spa, aa, snonce, anonce, ptk_swap);
    assert(memcmp(ptk1, ptk2, sizeof(ptk1)) == 0);
    assert(memcmp(ptk1, ptk_swap, sizeof(ptk1)) == 0);

    // 3. Full EAPOL-Key 4-way handshake: M1 -> M2 (with valid HMAC-SHA1-128 MIC), M3 -> M4 (ptk_installed == 1).
    struct qca6390_wpa2_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    memcpy(ctx.pmk, pmk, 32u);
    memcpy(ctx.aa, aa, 6u);
    memcpy(ctx.spa, spa, 6u);
    memcpy(ctx.snonce, snonce, 32u);

    // Build Message 1: Pairwise (0x0008) | Ack (0x0080) | DescVer 2 (0x0002) = 0x008A
    uint8_t m1[99];
    memset(m1, 0, sizeof(m1));
    m1[0] = 0x01u; // EAPOL v1
    m1[1] = 0x03u; // EAPOL-Key
    m1[2] = 0x00u; m1[3] = 95u;
    m1[4] = 0x02u; // RSN
    m1[5] = 0x00u; m1[6] = 0x8Au;
    m1[7] = 0x00u; m1[8] = 16u; // CCMP-128 key length
    m1[16] = 0x01u; // Replay Counter = 1
    memcpy(m1 + 17u, anonce, 32u);

    uint8_t m2[160];
    size_t m2_len = 0u;
    assert(qca6390_wpa2_handle_eapol_rx(&ctx, m1, sizeof(m1), m2, sizeof(m2), &m2_len) == QCA6390_OK);
    assert(ctx.ptk_derived == 1u && ctx.ptk_installed == 0u);
    assert(memcmp(ctx.ptk, ptk1, 48u) == 0);
    assert(m2_len == 99u + 22u);
    assert(m2[1] == 0x03u && m2[4] == 0x02u);
    assert(m2[5] == 0x01u && m2[6] == 0x0Au); // Pairwise | MIC | ver 2
    assert(m2[16] == 0x01u); // Replay Counter echoed
    assert(memcmp(m2 + 17u, snonce, 32u) == 0);
    assert(m2[97] == 0x00u && m2[98] == 22u && m2[99] == 0x30u); // RSN IE attached

    uint8_t verify_mic[16];
    qca6390_wpa2_compute_mic(ctx.ptk, m2, m2_len, verify_mic);
    assert(memcmp(m2 + 81u, verify_mic, 16u) == 0);

    // Build Message 3: Pairwise (0x0008) | Install (0x0040) | Ack (0x0080) | MIC (0x0100) | Secure (0x0200) | ver 2 = 0x03CA
    uint8_t m3[99];
    memset(m3, 0, sizeof(m3));
    m3[0] = 0x01u;
    m3[1] = 0x03u;
    m3[2] = 0x00u; m3[3] = 95u;
    m3[4] = 0x02u;
    m3[5] = 0x03u; m3[6] = 0xCAu;
    m3[7] = 0x00u; m3[8] = 16u;
    m3[16] = 0x02u; // Replay Counter = 2
    memcpy(m3 + 17u, anonce, 32u);
    qca6390_wpa2_compute_mic(ctx.ptk, m3, sizeof(m3), m3 + 81u);

    // Audit regressions: QRTR type > 0xFF rejected, BDF NULL with non-zero size rejected,
    // and M3 with insufficient reply_cap must not mutate ptk_installed.
    {
        uint8_t bad_qrtr[32];
        memset(bad_qrtr, 0, sizeof(bad_qrtr));
        put_u32_le_test(bad_qrtr + 0u, QRTR_VERSION_1);
        put_u32_le_test(bad_qrtr + 4u, 0x101u); // would truncate to QRTR_TYPE_DATA (1)
        struct qca6390_qrtr_msg qm;
        assert(qca6390_qrtr_parse_packet(bad_qrtr, sizeof(bad_qrtr), &qm) == QCA6390_ERR_PROTO);

        struct qca6390_qmi_wlfw qmi_chk;
        qca6390_qmi_wlfw_init(&qmi_chk, 1u, 1u, 0xA0100000ULL, 0x00100000u);
        qmi_chk.state = QMI_WLFW_STATE_BDF_DOWNLOAD;
        uint8_t qreq[256];
        size_t qreq_len = 0u;
        assert(qca6390_qmi_wlfw_build_next_req(&qmi_chk, NULL, 128u, qreq, sizeof(qreq), &qreq_len) == QCA6390_ERR_PARAM);
        assert(qmi_chk.bdf_offset == 0u);
    }

    // Tampered M3 MIC must be rejected; small reply_cap must not mutate ptk_installed.
    uint8_t m4[128];
    size_t m4_len = 0u;
    assert(qca6390_wpa2_handle_eapol_rx(&ctx, m3, sizeof(m3), m4, 64u, &m4_len) == QCA6390_ERR_NOMEM);
    assert(ctx.ptk_installed == 0u);
    m3[81] ^= 0xFFu;
    assert(qca6390_wpa2_handle_eapol_rx(&ctx, m3, sizeof(m3), m4, sizeof(m4), &m4_len) == QCA6390_ERR_PROTO);
    assert(ctx.ptk_installed == 0u);
    m3[81] ^= 0xFFu;

    // Valid M3 -> M4 with ptk_installed == 1 and valid MIC.
    assert(qca6390_wpa2_handle_eapol_rx(&ctx, m3, sizeof(m3), m4, sizeof(m4), &m4_len) == QCA6390_OK);
    assert(ctx.ptk_installed == 1u);
    assert(m4_len == 99u);
    assert(m4[5] == 0x03u && m4[6] == 0x0Au); // Pairwise | MIC | Secure | ver 2
    assert(m4[16] == 0x02u);
    qca6390_wpa2_compute_mic(ctx.ptk, m4, m4_len, verify_mic);
    assert(memcmp(m4 + 81u, verify_mic, 16u) == 0);

    // 4. All 6 WMI association & key encoders.
    uint8_t buf[96];
    size_t len = 0u;

    assert(qca6390_wmi_encode_peer_create(buf, sizeof(buf), &len, 0u, aa) == QCA6390_OK);
    assert(len == 20u && get_u32_le_test(buf) == WMI_PEER_CREATE_CMDID);
    assert(memcmp(buf + 8u, aa, 6u) == 0);
    assert(qca6390_wmi_encode_peer_create(buf, 8u, &len, 0u, aa) == QCA6390_ERR_PARAM);

    assert(qca6390_wmi_encode_vdev_start(buf, sizeof(buf), &len, 0u, 5180u, (const uint8_t *)"Enuma5G", 7u) == QCA6390_OK);
    assert(len == 56u && get_u32_le_test(buf) == WMI_VDEV_START_REQUEST_CMDID);
    assert(get_u32_le_test(buf + 8u) == 5180u && get_u32_le_test(buf + 20u) == 7u);
    assert(memcmp(buf + 24u, "Enuma5G", 7u) == 0);
    assert(qca6390_wmi_encode_vdev_start(buf, sizeof(buf), &len, 0u, 5180u, (const uint8_t *)"X", 33u) == QCA6390_ERR_PARAM);

    assert(qca6390_wmi_encode_peer_assoc(buf, sizeof(buf), &len, 0u, aa, 5u, 5180u, 1) == QCA6390_OK);
    assert(len == 36u && get_u32_le_test(buf) == WMI_PEER_ASSOC_CMDID);
    assert(memcmp(buf + 8u, aa, 6u) == 0 && get_u32_le_test(buf + 16u) == 5u);
    assert(get_u32_le_test(buf + 20u) == 5180u && get_u32_le_test(buf + 24u) == 0x00000003u);

    assert(qca6390_wmi_encode_vdev_up(buf, sizeof(buf), &len, 0u, 5u, aa) == QCA6390_OK);
    assert(len == 20u && get_u32_le_test(buf) == WMI_VDEV_UP_CMDID);
    assert(get_u32_le_test(buf + 8u) == 5u && memcmp(buf + 12u, aa, 6u) == 0);

    assert(qca6390_wmi_encode_vdev_down(buf, sizeof(buf), &len, 0u) == QCA6390_OK);
    assert(len == 8u && get_u32_le_test(buf) == WMI_VDEV_DOWN_CMDID && get_u32_le_test(buf + 4u) == 0u);
    assert(qca6390_wmi_encode_vdev_down(buf, 4u, &len, 0u) == QCA6390_ERR_PARAM);

    // Install TK (ptk[32..47]) with CCMP_128 (cipher=4) and NONE (cipher=0).
    assert(qca6390_wmi_encode_install_key(buf, sizeof(buf), &len, 0u, aa, 0u,
                                          QCA6390_WMI_CIPHER_CCMP_128, ctx.ptk + 32u, 16u) == QCA6390_OK);
    assert(len == 64u && get_u32_le_test(buf) == WMI_VDEV_INSTALL_KEY_CMDID);
    assert(get_u32_le_test(buf + 24u) == 4u && get_u32_le_test(buf + 28u) == 16u);
    assert(memcmp(buf + 32u, ctx.ptk + 32u, 16u) == 0);

    assert(qca6390_wmi_encode_install_key(buf, sizeof(buf), &len, 0u, aa, 0u,
                                          QCA6390_WMI_CIPHER_NONE, NULL, 0u) == QCA6390_OK);
    assert(len == 64u && get_u32_le_test(buf + 24u) == 0u && get_u32_le_test(buf + 28u) == 0u);
    assert(qca6390_wmi_encode_install_key(buf, 32u, &len, 0u, aa, 0u, 4u, ctx.ptk + 32u, 16u) == QCA6390_ERR_PARAM);

    printf("PASS: test_wmi_assoc_and_wpa2_handshake\n");
}

static void mock_inject_dp_rx(struct qca6390_wifi *dev, const uint8_t *frame, size_t len) {
    uint32_t hw_hp_idx = (*dev->dp.rx_ring.hp_shadow_cpu / dev->dp.rx_ring.entry_words) &
                         (dev->dp.rx_ring.nentries - 1u);
    struct qca6390_dp_reo_desc *descs = (struct qca6390_dp_reo_desc *)dev->dp.rx_ring.ring.cpu;
    uint32_t buf_id = hw_hp_idx;
    memset(dev->dp.rx_bufs[buf_id].cpu, 0, QCA6390_HAL_RX_DESC_SIZE);
    memcpy((uint8_t *)dev->dp.rx_bufs[buf_id].cpu + QCA6390_HAL_RX_DESC_SIZE, frame, len);
    memset(&descs[hw_hp_idx], 0, sizeof(descs[hw_hp_idx]));
    descs[hw_hp_idx].buf_addr_info.info0 = (uint32_t)(dev->dp.rx_bufs[buf_id].iova & 0xFFFFFFFFu);
    descs[hw_hp_idx].buf_addr_info.info1 = ((uint32_t)(dev->dp.rx_bufs[buf_id].iova >> 32) & 0xFFu) |
                                           ((uint32_t)QCA6390_HAL_RBM_SW1_BM << 8) |
                                           (buf_id << 11);
    descs[hw_hp_idx].rx_msdu_info0 = ((uint32_t)len << 3); // HAL_RX_MSDU_PKT_LENGTH
    uint32_t next_hp_idx = (hw_hp_idx + 1u) & (dev->dp.rx_ring.nentries - 1u);
    *dev->dp.rx_ring.hp_shadow_cpu = next_hp_idx * dev->dp.rx_ring.entry_words;
    dev->dp.rx_ring.hp = next_hp_idx;
}

static void test_dp_tcl_tx_and_reo_rx(void) {
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);

    // 1. DP init (and idempotency): verifies all QCA6390 HAL SRNG rings + 32B TCL + 64B REO.
    assert(sizeof(struct qca6390_dp_tcl_desc) == 32u);
    assert(sizeof(struct qca6390_hal_wbm_release_ring) == 32u);
    assert(sizeof(struct qca6390_dp_reo_desc) == 64u);
    assert(sizeof(struct qca6390_buffer_addr) == 8u);
    assert(qca6390_dp_init(&dev) == QCA6390_OK);
    assert(dev.dp.initialized == 1);
    assert(dev.dp.tx_ring.nentries == QCA6390_DP_TX_RING_SIZE);
    assert(dev.dp.tx_ring.entry_words == 8u);
    assert(dev.dp.tx_ring.hp_reg_off == QCA6390_DP_TCL1_DATA_RING_HP_OFF);
    assert(dev.dp.rx_ring.nentries == QCA6390_DP_RX_RING_SIZE);
    assert(dev.dp.rx_ring.entry_words == 16u);
    assert(dev.dp.rx_ring.hp_reg_off == QCA6390_DP_REO1_DST_RING_HP_OFF);
    assert(dev.dp.rx_ring.tp_reg_off == QCA6390_DP_REO1_DST_RING_TP_OFF);
    assert(dev.dp.rxdma_refill_ring.entry_words == 2u);
    int allocs_after_init = hw->active_dma_allocs;
    assert(allocs_after_init == 12);
    assert(qca6390_dp_init(&dev) == QCA6390_OK);
    assert(hw->active_dma_allocs == allocs_after_init);

    // 2. TCL TX bounds checks (<14 and >1518 rejected).
    uint8_t frame[1600];
    memset(frame, 0x42, sizeof(frame));
    assert(qca6390_dp_tx_submit(&dev, frame, 13u, 0u) == QCA6390_ERR_PARAM);
    assert(qca6390_dp_tx_submit(&dev, frame, 1519u, 0u) == QCA6390_ERR_PARAM);

    // 3. TCL TX submit: verify 32B hal_tlv_hdr+hal_tcl_data_cmd, ENCAP_TYPE=2, tcl_metadata, scaled HP doorbell.
    const uint8_t dst_mac[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01 };
    const uint8_t src_mac[6] = { 0x02, 0x82, 0x50, 0x63, 0x90, 0x01 };
    memcpy(frame + 0u, dst_mac, 6u);
    memcpy(frame + 6u, src_mac, 6u);
    frame[12] = 0x08u; frame[13] = 0x00u; // IPv4

    uint32_t db_before = hw->ce_hp_writes;
    assert(qca6390_dp_tx_submit(&dev, frame, 64u, 2u) == QCA6390_OK);
    assert(hw->ce_hp_writes == db_before + 1u);
    assert(dev.dp.tx_ring.hp == 1u);
    assert(dev.dp.tx_packets == 1u);
    const struct qca6390_dp_tcl_desc *tx_descs =
        (const struct qca6390_dp_tcl_desc *)dev.dp.tx_ring.ring.cpu;
    assert(tx_descs[0].tlv_hdr == (((uint32_t)QCA6390_HAL_TCL_DATA_CMD_TAG << 1) | (28u << 10)));
    uint64_t desc_iova = (uint64_t)tx_descs[0].buf_addr_info.info0 |
                         ((uint64_t)(tx_descs[0].buf_addr_info.info1 & 0xFFu) << 32);
    assert(desc_iova == dev.dp.tx_bufs[0].iova);
    assert(((tx_descs[0].buf_addr_info.info1 >> 8) & 0x7u) == QCA6390_HAL_RBM_SW0_BM);
    assert(((tx_descs[0].info0 >> 2) & 0x3u) == QCA6390_DP_ENCAP_ETHERNET); // 2 = ETHERNET
    assert(((tx_descs[0].info0 >> 16) & 0xFFFFu) == ((1u << 1) | (2u << 2))); // VALID_HTT | vdev_id=2
    assert((tx_descs[0].info1 & 0xFFFFu) == 64u);
    assert(memcmp(dev.dp.tx_bufs[0].cpu, frame, 64u) == 0);
    // Verify HP doorbell was scaled by entry_words (1 * 8 = 8).
    uint32_t tcl_hp_win = QCA6390_PCIE_WINDOW_START + (QCA6390_DP_TCL1_DATA_RING_HP_OFF & QCA6390_PCIE_WINDOW_MASK);
    assert(hw->bar0[tcl_hp_win / 4u] == 8u);

    // Fill remaining 62 slots (ring holds nentries - 1 = 63 frames before full).
    for (uint32_t i = 1u; i < QCA6390_DP_TX_RING_SIZE - 1u; ++i) {
        assert(qca6390_dp_tx_submit(&dev, frame, 64u, 0u) == QCA6390_OK);
    }
    assert(dev.dp.tx_ring.hp == 63u);
    assert(qca6390_dp_tx_submit(&dev, frame, 64u, 0u) == QCA6390_ERR_NOMEM);

    // Simulate WBM2SW0_RELEASE completion of 4 TX packets -> reclaim advances tx_ring.tp and allows wrap!
    *dev.dp.tx_comp_ring.hp_shadow_cpu = 4u * dev.dp.tx_comp_ring.entry_words;
    assert(qca6390_dp_tx_reclaim(&dev) == 4u);
    assert(dev.dp.tx_ring.tp == 4u && dev.dp.tx_completions == 4u);
    assert(qca6390_dp_tx_submit(&dev, frame, 64u, 0u) == QCA6390_OK);
    assert(dev.dp.tx_ring.hp == 0u);
    assert(qca6390_dp_tx_submit(&dev, frame, 64u, 0u) == QCA6390_OK);
    assert(dev.dp.tx_ring.hp == 1u);
    // Reset TX TP to HP so subsequent EAPOL TX tests have full ring headroom.
    dev.dp.tx_ring.tp = dev.dp.tx_ring.hp;

    // 4. REO RX poll: empty timeout, valid frame copy (skipping 384B hal_rx_desc_ipq8074) & rxdma refill.
    uint8_t rx_out[1600];
    size_t rx_len = 0u;
    assert(qca6390_dp_rx_poll(&dev, rx_out, sizeof(rx_out), &rx_len) == QCA6390_ERR_TIMEOUT);

    mock_inject_dp_rx(&dev, frame, 64u);
    db_before = hw->ce_hp_writes;
    uint32_t refill_hp_before = dev.dp.rxdma_refill_ring.hp;
    assert(qca6390_dp_rx_poll(&dev, rx_out, sizeof(rx_out), &rx_len) == QCA6390_OK);
    assert(rx_len == 64u && memcmp(rx_out, frame, 64u) == 0);
    assert(dev.dp.rx_ring.tp == 1u && dev.dp.rx_packets == 1u);
    assert(hw->ce_hp_writes == db_before + 1u); // REO2SW1 TP doorbell rung (1 * 16 = 16)
    assert(dev.dp.rxdma_refill_ring.hp == ((refill_hp_before + 1u) & (QCA6390_DP_RX_RING_SIZE - 1u)));

    // Invalid short frame (<14 bytes) rejected & recycled.
    mock_inject_dp_rx(&dev, frame, 10u);
    assert(qca6390_dp_rx_poll(&dev, rx_out, sizeof(rx_out), &rx_len) == QCA6390_ERR_PROTO);
    assert(dev.dp.rx_ring.tp == 2u);

    // Undersized caller buffer rejected with ERR_NOMEM & recycled.
    mock_inject_dp_rx(&dev, frame, 64u);
    assert(qca6390_dp_rx_poll(&dev, rx_out, 32u, &rx_len) == QCA6390_ERR_NOMEM);
    assert(dev.dp.rx_ring.tp == 3u);

    // 5. qca6390_dp_dispatch_rx: normal IPv4 frame returns 1 (pass up to en0).
    struct qca6390_wpa2_ctx wpa2;
    memset(&wpa2, 0, sizeof(wpa2));
    qca6390_wpa2_derive_pmk("password", 8u, (const uint8_t *)"IEEE", 4u, wpa2.pmk);
    memcpy(wpa2.aa, dst_mac, 6u);
    memcpy(wpa2.spa, src_mac, 6u);
    for (unsigned i = 0u; i < 32u; ++i) wpa2.snonce[i] = (uint8_t)(0x80u + i);

    assert(qca6390_dp_dispatch_rx(&dev, frame, 64u, &wpa2) == 1);

    // 6. qca6390_dp_dispatch_rx: EAPOL (0x888E) M1 -> auto-reply M2 submitted to TCL TX.
    uint8_t eapol_m1[14u + 99u];
    memset(eapol_m1, 0, sizeof(eapol_m1));
    memcpy(eapol_m1 + 0u, src_mac, 6u); // DA = STA
    memcpy(eapol_m1 + 6u, dst_mac, 6u); // SA = AP
    eapol_m1[12] = 0x88u; eapol_m1[13] = 0x8Eu; // EAPOL
    uint8_t *m1 = eapol_m1 + 14u;
    m1[0] = 0x01u; m1[1] = 0x03u; m1[2] = 0x00u; m1[3] = 95u;
    m1[4] = 0x02u; m1[5] = 0x00u; m1[6] = 0x8Au; // Pairwise | Ack | ver 2
    m1[7] = 0x00u; m1[8] = 16u;
    m1[16] = 0x01u; // Replay Counter = 1
    for (unsigned i = 0u; i < 32u; ++i) m1[17u + i] = (uint8_t)(0x10u + i);

    uint32_t tx_slot_m2 = dev.dp.tx_ring.hp;
    assert(qca6390_dp_dispatch_rx(&dev, eapol_m1, sizeof(eapol_m1), &wpa2) == QCA6390_OK);
    assert(wpa2.ptk_derived == 1u && wpa2.ptk_installed == 0u);
    assert(dev.dp.tx_ring.hp == ((tx_slot_m2 + 1u) & (QCA6390_DP_TX_RING_SIZE - 1u)));
    const uint8_t *m2_eth = (const uint8_t *)dev.dp.tx_bufs[tx_slot_m2].cpu;
    assert(memcmp(m2_eth + 0u, dst_mac, 6u) == 0); // DA = AP
    assert(memcmp(m2_eth + 6u, src_mac, 6u) == 0); // SA = STA
    assert(m2_eth[12] == 0x88u && m2_eth[13] == 0x8Eu);
    assert((tx_descs[tx_slot_m2].info1 & 0xFFFFu) == 14u + 99u + 22u);
    uint8_t mic_chk[16];
    qca6390_wpa2_compute_mic(wpa2.ptk, m2_eth + 14u, 99u + 22u, mic_chk);
    assert(memcmp(m2_eth + 14u + 81u, mic_chk, 16u) == 0);

    // 7. Wire CE WMI TX pipe + HTC ready, deliver EAPOL M3 -> M4 TX + WMI_VDEV_INSTALL_KEY_CMDID!
    uint32_t wmi_tx_hp = QCA6390_CE_SOC_BASE + QCA6390_CE_WMI_TX_PIPE * QCA6390_CE_PIPE_STRIDE + QCA6390_CE_SRNG_SRC_HP_OFF;
    assert(qca6390_ce_init_pipe(&dev, &dev.ce_wmi_tx, QCA6390_CE_WMI_TX_PIPE, 4u, wmi_tx_hp, wmi_tx_hp + 8u) == QCA6390_OK);
    dev.htc.wmi_eid = 1u;
    dev.htc.ready = 1;

    uint8_t eapol_m3[14u + 99u];
    memset(eapol_m3, 0, sizeof(eapol_m3));
    memcpy(eapol_m3 + 0u, src_mac, 6u);
    memcpy(eapol_m3 + 6u, dst_mac, 6u);
    eapol_m3[12] = 0x88u; eapol_m3[13] = 0x8Eu;
    uint8_t *m3 = eapol_m3 + 14u;
    m3[0] = 0x01u; m3[1] = 0x03u; m3[2] = 0x00u; m3[3] = 95u;
    m3[4] = 0x02u; m3[5] = 0x03u; m3[6] = 0xCAu; // Pairwise | Install | Ack | MIC | Secure | ver 2
    m3[7] = 0x00u; m3[8] = 16u;
    m3[16] = 0x02u;
    for (unsigned i = 0u; i < 32u; ++i) m3[17u + i] = (uint8_t)(0x10u + i);
    qca6390_wpa2_compute_mic(wpa2.ptk, m3, 99u, m3 + 81u);

    uint32_t tx_slot_m4 = dev.dp.tx_ring.hp;
    assert(qca6390_dp_dispatch_rx(&dev, eapol_m3, sizeof(eapol_m3), &wpa2) == QCA6390_OK);
    assert(wpa2.ptk_installed == 1u);
    assert((tx_descs[tx_slot_m4].info1 & 0xFFFFu) == 14u + 99u);
    assert(dev.ce_wmi_tx.hp == 1u);
    const uint8_t *key_htc = (const uint8_t *)dev.wmi_tx_buf.cpu;
    assert(key_htc[0] == 1u);
    assert(get_u32_le_test(key_htc + 8u) == WMI_VDEV_INSTALL_KEY_CMDID);
    assert(get_u32_le_test(key_htc + 8u + 24u) == QCA6390_WMI_CIPHER_CCMP_128);
    assert(memcmp(key_htc + 8u + 32u, wpa2.ptk + 32u, 16u) == 0);

    // 8. Clean deinit -> zero DMA leaks!
    qca6390_wifi_deinit(&dev);
    assert(dev.dp.initialized == 0);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_dp_tcl_tx_and_reo_rx\n");
}

static void mock_ce_inject_rx(struct qca6390_ce_pipe *pipe, const uint8_t *payload, size_t len) {
    assert(pipe && pipe->rx_pool.cpu && pipe->status_ring.cpu && pipe->status_hp_shadow_cpu);
    assert(len <= pipe->rx_buf_size);
    uint32_t hw_hp_idx = (*pipe->status_hp_shadow_cpu / pipe->status_entry_words) & (pipe->nentries - 1u);
    uint32_t buf_idx = (pipe->rx_rp + ((hw_hp_idx - pipe->status_tp) & (pipe->nentries - 1u))) % pipe->rx_buf_count;
    uint8_t *dst = (uint8_t *)pipe->rx_pool.cpu + (size_t)buf_idx * pipe->rx_buf_size;
    memcpy(dst, payload, len);

    struct hal_ce_srng_dst_status_desc *st =
        &((struct hal_ce_srng_dst_status_desc *)pipe->status_ring.cpu)[hw_hp_idx];
    st->info0 = ((uint32_t)len & 0xFFFFu) << 16;
    st->info1 = 0u;
    uint32_t next_hp_idx = (hw_hp_idx + 1u) & (pipe->nentries - 1u);
    *pipe->status_hp_shadow_cpu = next_hp_idx * pipe->status_entry_words;
}

static void test_phase_b_ce_srng_htc_wmi_tlv(void) {
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);

    // 1. Program real CE0/CE1/CE2/CE3 SRNG hardware registers via BAR0 remap (0x310C).
    assert(qca6390_ce_setup_pipes(&dev) == QCA6390_OK);
    assert(dev.ce_hw_ready == 1u);
    assert(dev.htc.stage == 1u);
    assert(dev.htc.ready == 0);
    assert(hw->remap_ctrl == (QCA6390_PCIE_REMAP_ENABLE | ((QCA6390_CE_SOC_BASE >> 19) & 0x3FFu)));

    // Verify CE0 SRC, CE1 DST+STATUS, CE2 DST+STATUS, CE3 SRC registers programmed in BAR0 window.
    uint32_t ce0_r0_win = QCA6390_PCIE_WINDOW_START + ((QCA6390_CE_SOC_BASE + 0u * QCA6390_CE_SRC_STRIDE) & QCA6390_PCIE_WINDOW_MASK);
    uint32_t ce1_dst_win = QCA6390_PCIE_WINDOW_START + ((QCA6390_CE_SOC_BASE + 1u * QCA6390_CE_SRC_STRIDE + QCA6390_CE_DST_OFFSET) & QCA6390_PCIE_WINDOW_MASK);
    uint32_t ce2_dst_win = QCA6390_PCIE_WINDOW_START + ((QCA6390_CE_SOC_BASE + 2u * QCA6390_CE_SRC_STRIDE + QCA6390_CE_DST_OFFSET) & QCA6390_PCIE_WINDOW_MASK);
    uint32_t ce2_st_win = QCA6390_PCIE_WINDOW_START + ((QCA6390_CE_SOC_BASE + 2u * QCA6390_CE_SRC_STRIDE + QCA6390_CE_DST_OFFSET + QCA6390_CE_DST_STATUS_R0_OFF) & QCA6390_PCIE_WINDOW_MASK);
    uint32_t ce3_r0_win = QCA6390_PCIE_WINDOW_START + ((QCA6390_CE_SOC_BASE + 3u * QCA6390_CE_SRC_STRIDE) & QCA6390_PCIE_WINDOW_MASK);
    assert(hw->bar0[(ce0_r0_win + HAL_SRNG_REG_BASE_LSB) / 4u] == (uint32_t)(dev.ce_htc_tx.ring.iova & 0xFFFFFFFFu));
    assert(hw->bar0[(ce0_r0_win + HAL_SRNG_REG_TP_ADDR_LSB) / 4u] == (uint32_t)(dev.ce_htc_tx.tp_shadow_iova & 0xFFFFFFFFu));
    assert(hw->bar0[(ce0_r0_win + HAL_SRNG_REG_TP_ADDR_MSB) / 4u] == (uint32_t)(dev.ce_htc_tx.tp_shadow_iova >> 32));
    assert(hw->bar0[(ce0_r0_win + HAL_SRNG_REG_MISC) / 4u] == (HAL_SRNG_MISC_SRNG_ENABLE | HAL_SRNG_MISC_LOOPCNT_DISABLE));
    assert(hw->bar0[(ce1_dst_win + HAL_SRNG_REG_BASE_LSB) / 4u] == (uint32_t)(dev.ce_htc_rx.ring.iova & 0xFFFFFFFFu));
    assert((hw->bar0[(ce1_dst_win + HAL_CE_DST_RING_CTRL_OFF) / 4u] & 0xFFFFu) == QCA6390_CE_RX_BUF_SIZE);
    assert((hw->bar0[(ce2_dst_win + HAL_CE_DST_RING_CTRL_OFF) / 4u] & 0xFFFFu) == QCA6390_CE_RX_BUF_SIZE);
    assert(hw->bar0[(ce2_st_win + HAL_SRNG_REG_BASE_LSB) / 4u] == (uint32_t)(dev.ce_wmi_rx.status_ring.iova & 0xFFFFFFFFu));
    assert(hw->bar0[(ce2_st_win + HAL_SRNG_REG_ID) / 4u] == (dev.ce_wmi_rx.status_entry_words | ((80u + 2u) << 8)));
    assert(hw->bar0[(ce2_st_win + HAL_SRNG_REG_HP_ADDR_LSB) / 4u] == (uint32_t)(dev.ce_wmi_rx.status_hp_shadow_iova & 0xFFFFFFFFu));
    assert(hw->bar0[(ce2_st_win + HAL_SRNG_REG_HP_ADDR_MSB) / 4u] == (uint32_t)(dev.ce_wmi_rx.status_hp_shadow_iova >> 32));
    assert(hw->bar0[(ce2_st_win + HAL_SRNG_REG_MISC) / 4u] == HAL_SRNG_MISC_SRNG_ENABLE);
    assert(hw->bar0[(ce3_r0_win + HAL_SRNG_REG_BASE_LSB) / 4u] == (uint32_t)(dev.ce_wmi_tx.ring.iova & 0xFFFFFFFFu));
    // Verify 64-byte cache-line spacing across all 6 SRNG shadow slots (no cache-line sharing!).
    assert(dev.ce_htc_tx.tp_shadow_iova == dev.ce_shadow_mem.iova + 0u * 64u);
    assert(dev.ce_htc_rx.tp_shadow_iova == dev.ce_shadow_mem.iova + 1u * 64u);
    assert(dev.ce_htc_rx.status_hp_shadow_iova == dev.ce_shadow_mem.iova + 2u * 64u);
    assert(dev.ce_wmi_rx.tp_shadow_iova == dev.ce_shadow_mem.iova + 3u * 64u);
    assert(dev.ce_wmi_rx.status_hp_shadow_iova == dev.ce_shadow_mem.iova + 4u * 64u);
    assert(dev.ce_wmi_tx.tp_shadow_iova == dev.ce_shadow_mem.iova + 5u * 64u);
    assert((uintptr_t)dev.ce_wmi_tx.tp_shadow_cpu - (uintptr_t)dev.ce_htc_tx.tp_shadow_cpu == 5u * 64u);
    // Verify 16 RX buffers were posted to CE1 and CE2 DST rings.
    assert(dev.ce_htc_rx.hp == QCA6390_CE_RX_BUF_COUNT);
    assert(dev.ce_wmi_rx.hp == QCA6390_CE_RX_BUF_COUNT);

    // 2. Real HTC handshake: must NOT hardcode htc.ready=1 when CE1 has no HTC_MSG_READY_ID.
    assert(qca6390_htc_handshake(&dev, 3u) == QCA6390_ERR_TIMEOUT);
    assert(dev.htc.ready == 0);

    // Inject HTC_MSG_READY_ID on CE1 -> host must send HTC_MSG_CONNECT_SERVICE_ID(WMI) on CE0.
    uint8_t htc_ready[16];
    memset(htc_ready, 0, sizeof(htc_ready));
    htc_ready[2] = 8u;
    htc_ready[8] = (uint8_t)(HTC_MSG_READY_ID & 0xFFu);
    htc_ready[9] = (uint8_t)(HTC_MSG_READY_ID >> 8);
    htc_ready[10] = 32u; // target_credits = 32
    htc_ready[12] = 0x00u; htc_ready[13] = 0x08u; // credit_size = 2048
    mock_ce_inject_rx(&dev.ce_htc_rx, htc_ready, sizeof(htc_ready));

    // Inject HTC_MSG_CONNECT_SERVICE_RESP_ID (status=0, wmi_eid=3) AND HTT_DATA_MSG (htt_eid=4) on CE1.
    uint8_t htc_resp[16];
    memset(htc_resp, 0, sizeof(htc_resp));
    htc_resp[2] = 8u;
    htc_resp[8] = (uint8_t)(HTC_MSG_CONNECT_SERVICE_RESP_ID & 0xFFu);
    htc_resp[9] = (uint8_t)(HTC_MSG_CONNECT_SERVICE_RESP_ID >> 8);
    htc_resp[10] = (uint8_t)(HTC_SVC_WMI_CONTROL & 0xFFu);
    htc_resp[11] = (uint8_t)(HTC_SVC_WMI_CONTROL >> 8);
    htc_resp[12] = 0u; // status OK
    htc_resp[13] = 3u; // assigned wmi_eid = 3
    htc_resp[14] = 0x00u; htc_resp[15] = 0x06u; // max_msg_size = 1536
    mock_ce_inject_rx(&dev.ce_htc_rx, htc_resp, sizeof(htc_resp));

    uint8_t htt_resp[16];
    memset(htt_resp, 0, sizeof(htt_resp));
    htt_resp[2] = 8u;
    htt_resp[8] = (uint8_t)(HTC_MSG_CONNECT_SERVICE_RESP_ID & 0xFFu);
    htt_resp[9] = (uint8_t)(HTC_MSG_CONNECT_SERVICE_RESP_ID >> 8);
    htt_resp[10] = (uint8_t)(HTC_SVC_HTT_DATA_MSG & 0xFFu);
    htt_resp[11] = (uint8_t)(HTC_SVC_HTT_DATA_MSG >> 8);
    htt_resp[12] = 0u; // status OK
    htt_resp[13] = 4u; // assigned htt_eid = 4
    htt_resp[14] = 0x00u; htt_resp[15] = 0x08u; // max_msg_size = 2048
    mock_ce_inject_rx(&dev.ce_htc_rx, htt_resp, sizeof(htt_resp));

    assert(qca6390_htc_handshake(&dev, 10u) == QCA6390_OK);
    assert(dev.htc.ready == 1 && dev.htc.stage == 4u);
    assert(dev.htc.wmi_eid == 3u && dev.htc.htt_eid == 4u);
    assert(dev.htc.wmi_tx_credits == 2u && dev.htc.target_credits == 32u && dev.htc.credit_size == 2048u);
    // CE0 sent 3 HTC control frames (CONNECT WMI tx_alloc=1, CONNECT HTT DISABLE_CREDIT=8, SETUP_COMPLETE_EX) -> hp == 3 (12 words).
    assert(dev.ce_htc_tx.hp == 3u);
    assert(hw->bar0[(ce0_r0_win + QCA6390_CE_SRNG_R2_OFF) / 4u] == 12u);
    const struct ath11k_ce_srng_src_desc *ce0_descs =
        (const struct ath11k_ce_srng_src_desc *)dev.ce_htc_tx.ring.cpu;
    assert(((ce0_descs[0].buffer_addr_high >> 16) & 0xFFFFu) == 16u);
    assert((ce0_descs[0].buffer_addr_high & 0xFFu) == ((uint32_t)(dev.htc_tx_buf.iova >> 32) & 0xFFu));
    assert(((ce0_descs[1].buffer_addr_high >> 16) & 0xFFFFu) == 16u);
    assert(((ce0_descs[2].buffer_addr_high >> 16) & 0xFFFFu) == 20u);
    const uint8_t *htc_tx = (const uint8_t *)dev.htc_tx_buf.cpu;
    // Slot 0: WMI_CONTROL with tx_alloc=2 (conn_flags = 0x0200)
    assert(htc_tx[12] == 0x00u && htc_tx[13] == 0x02u);
    // Slot 1: HTT_DATA_MSG with DISABLE_CREDIT_FLOW_CTRL (0x08), tx_alloc=0
    assert(htc_tx[128u + 12u] == HTC_CONN_FLAG_DISABLE_CREDIT && htc_tx[128u + 13u] == 0x00u);
    // Slot 2: SETUP_COMPLETE_EX with flags=0, max_msgs_per_bundled_recv=0
    assert(htc_tx[256u + 12u] == 0u && htc_tx[256u + 16u] == 0u);

    // 3. ath11k WMI-TLV command encoding validation (A4-A8, B3-B4).
    uint8_t tlv_cmd[512];
    size_t tlv_len = 0u;
    assert(qca6390_wmi_tlv_encode_init(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 1u) == QCA6390_OK);
    assert(tlv_len == 332u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_INIT_CMDID);
    assert(WMITLV_TAG_STRUCT_READY_EVENT == 0x0023u);
    assert(WMITLV_TAG_STRUCT_SCAN_EVENT == 0x0024u);
    assert(WMITLV_TAG_STRUCT_INIT_CMD == 0x004Au);
    assert(WMITLV_TAG_STRUCT_RESOURCE_CONFIG == 0x004Bu);
    assert(WMITLV_TAG_STRUCT_START_SCAN_CMD == 0x004Du);
    assert(WMITLV_TAG_STRUCT_VDEV_CREATE_CMD == 0x0056u);
    assert(WMITLV_TAG_ARRAY_STRUC == 0x0012u);
    assert(WMITLV_TAG_ARRAY_FIXED_STRUCT == 0x0013u);
    assert(get_u32_le_test(tlv_cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_INIT_CMD << 16) | 28u));
    for (size_t z = 8u; z < 36u; ++z) {
        assert(tlv_cmd[z] == 0u);
    }
    assert(get_u32_le_test(tlv_cmd + 36u) == (((uint32_t)WMITLV_TAG_STRUCT_RESOURCE_CONFIG << 16) | 288u));
    assert(get_u32_le_test(tlv_cmd + 40u + 0u) == 3u);       // num_vdevs (A4)
    assert(get_u32_le_test(tlv_cmd + 40u + 4u) == 16u);      // num_peers
    assert(get_u32_le_test(tlv_cmd + 40u + 48u) == 100u);    // rx_timeout_pri[3]
    assert(get_u32_le_test(tlv_cmd + 40u + 52u) == 2u);      // rx_decap_mode = ETH (A5)
    assert(get_u32_le_test(tlv_cmd + 40u + 84u) == 1024u);   // tx_dbg_log_size
    assert(get_u32_le_test(tlv_cmd + 40u + 112u) == 0x400u); // num_msdu_desc
    assert(get_u32_le_test(tlv_cmd + 40u + 168u) == 0u);     // num_ocb_schedules
    assert(get_u32_le_test(tlv_cmd + 40u + 172u) == 0x20u);  // flag1 = BIT(5)
    assert(get_u32_le_test(tlv_cmd + 40u + 208u) == 0u);     // max_bssid_rx_filters
    assert(get_u32_le_test(tlv_cmd + 40u + 212u) == 1u);     // use_pdev_id
    assert(get_u32_le_test(tlv_cmd + 40u + 268u) == WMI_RSRC_CFG_FLAG2_CALC_NEXT_DTIM_COUNT_SET);
    assert(get_u32_le_test(tlv_cmd + 328u) == (((uint32_t)WMITLV_TAG_ARRAY_STRUC << 16) | 0u));

    const uint8_t mac[6] = { 0x02, 0x82, 0x50, 0x63, 0x90, 0x01 };
    assert(qca6390_wmi_tlv_encode_vdev_create(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 0u, mac) == QCA6390_OK);
    assert(tlv_len == 80u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_VDEV_CREATE_CMDID);
    assert(get_u32_le_test(tlv_cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_VDEV_CREATE_CMD << 16) | 36u));
    assert(get_u32_le_test(tlv_cmd + 12u) == WMI_VDEV_TYPE_STA);
    assert(get_u32_le_test(tlv_cmd + 28u) == 2u); // num_cfg_txrx_streams = 2 (A7)
    assert(get_u32_le_test(tlv_cmd + 32u) == 1u); // WMI_PDEV_ID_1ST
    assert(memcmp(tlv_cmd + 20u, mac, 6u) == 0);
    assert(get_u32_le_test(tlv_cmd + 44u) == (((uint32_t)WMITLV_TAG_ARRAY_STRUC << 16) | 32u));
    assert(get_u32_le_test(tlv_cmd + 48u) == (((uint32_t)WMITLV_TAG_STRUCT_VDEV_TXRX_STREAMS << 16) | 12u));
    assert(get_u32_le_test(tlv_cmd + 52u) == 0u && get_u32_le_test(tlv_cmd + 56u) == 2u && get_u32_le_test(tlv_cmd + 60u) == 2u);
    assert(get_u32_le_test(tlv_cmd + 64u) == (((uint32_t)WMITLV_TAG_STRUCT_VDEV_TXRX_STREAMS << 16) | 12u));
    assert(get_u32_le_test(tlv_cmd + 68u) == 1u && get_u32_le_test(tlv_cmd + 72u) == 2u && get_u32_le_test(tlv_cmd + 76u) == 2u);

    // Association WMI-TLV encoders matching ath11k.
    const uint8_t ap_bssid[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
    const uint8_t test_ssid[7] = { 'E', 'n', 'u', 'm', 'a', '5', 'G' };
    const uint8_t test_tk[16] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16 };

    assert(qca6390_wmi_tlv_encode_peer_create(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 0u, ap_bssid) == QCA6390_OK);
    assert(tlv_len == 24u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_PEER_CREATE_CMDID);
    assert(get_u32_le_test(tlv_cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_PEER_CREATE_CMD << 16) | 16u));
    assert(memcmp(tlv_cmd + 12u, ap_bssid, 6u) == 0);
    assert(qca6390_wmi_tlv_encode_peer_create(tlv_cmd, 16u, &tlv_len, 0u, ap_bssid) == QCA6390_ERR_PARAM);

    assert(qca6390_wmi_tlv_encode_vdev_start(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 0u, 5180u, test_ssid, sizeof(test_ssid)) == QCA6390_OK);
    assert(tlv_len == 144u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_VDEV_START_REQUEST_CMDID);
    assert(get_u32_le_test(tlv_cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_VDEV_START_REQUEST_CMD << 16) | 104u));
    assert(get_u32_le_test(tlv_cmd + 8u + 20u) == sizeof(test_ssid));
    assert(memcmp(tlv_cmd + 8u + 24u, test_ssid, sizeof(test_ssid)) == 0);
    assert(get_u32_le_test(tlv_cmd + 112u) == (((uint32_t)WMITLV_TAG_STRUCT_CHANNEL << 16) | 24u));
    assert(get_u32_le_test(tlv_cmd + 116u) == 5180u);
    assert(get_u32_le_test(tlv_cmd + 140u) == (((uint32_t)WMITLV_TAG_ARRAY_STRUC << 16) | 0u));

    assert(qca6390_wmi_tlv_encode_peer_assoc(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 0u, ap_bssid, 1u, 5180u, 1) == QCA6390_OK);
    assert(tlv_len == 220u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_TLV_PEER_ASSOC_CMDID);
    assert(get_u32_le_test(tlv_cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_PEER_ASSOC_COMPLETE_CMD << 16) | 160u));
    assert(memcmp(tlv_cmd + 8u, ap_bssid, 6u) == 0);
    assert(get_u32_le_test(tlv_cmd + 8u + 20u) == 0x7u); // AUTH | QOS | NEED_PTK_4_WAY (B3)
    assert(get_u32_le_test(tlv_cmd + 8u + 56u) == 10u);  // 5GHz 11AC_VHT20
    assert(get_u32_le_test(tlv_cmd + 8u + 68u) == 8u);   // num_peer_legacy_rates
    assert(get_u32_le_test(tlv_cmd + 8u + 72u) == 8u);   // num_peer_ht_rates
    assert(get_u32_le_test(tlv_cmd + 168u) == (((uint32_t)WMITLV_TAG_ARRAY_BYTE << 16) | 8u));
    assert(get_u32_le_test(tlv_cmd + 180u) == (((uint32_t)WMITLV_TAG_ARRAY_BYTE << 16) | 8u));
    assert(get_u32_le_test(tlv_cmd + 192u) == (((uint32_t)WMITLV_TAG_STRUCT_VHT_RATE_SET << 16) | 20u));

    assert(qca6390_wmi_tlv_encode_vdev_up(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 0u, 1u, ap_bssid) == QCA6390_OK);
    assert(tlv_len == 40u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_VDEV_UP_CMDID);
    assert(get_u32_le_test(tlv_cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_VDEV_UP_CMD << 16) | 32u));
    assert(memcmp(tlv_cmd + 16u, ap_bssid, 6u) == 0);

    assert(qca6390_wmi_tlv_encode_vdev_down(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 0u) == QCA6390_OK);
    assert(tlv_len == 12u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_VDEV_DOWN_CMDID);
    assert(get_u32_le_test(tlv_cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_VDEV_DOWN_CMD << 16) | 4u));

    assert(qca6390_wmi_tlv_encode_install_key(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 0u, ap_bssid, 0u,
                                              QCA6390_WMI_CIPHER_CCMP_128, test_tk, sizeof(test_tk)) == QCA6390_OK);
    assert(tlv_len == 128u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_TLV_VDEV_INSTALL_KEY_CMDID);
    assert(get_u32_le_test(tlv_cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_VDEV_INSTALL_KEY_CMD << 16) | 100u));
    assert(get_u32_le_test(tlv_cmd + 8u + 16u) == WMI_KEY_PAIRWISE); // 0x00 (B4)
    assert(get_u32_le_test(tlv_cmd + 8u + 80u) == 16u);
    assert(get_u32_le_test(tlv_cmd + 108u) == (((uint32_t)WMITLV_TAG_ARRAY_BYTE << 16) | 16u));
    assert(memcmp(tlv_cmd + 112u, test_tk, 16u) == 0);

    // Group key (GTK, key_idx=1) must use WMI_KEY_GROUP = 0x01.
    assert(qca6390_wmi_tlv_encode_install_key(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 0u, ap_bssid, 1u,
                                              QCA6390_WMI_CIPHER_CCMP_128, test_tk, sizeof(test_tk)) == QCA6390_OK);
    assert(get_u32_le_test(tlv_cmd + 8u + 16u) == WMI_KEY_GROUP);

    // WMI_SCAN_EVENTID: COMPLETED -> scan_updated==2, STARTED -> scan_updated==0.
    uint8_t scan_evt[16];
    memset(scan_evt, 0, sizeof(scan_evt));
    put_u32_le_test(scan_evt + 0u, WMI_SCAN_EVENTID);
    put_u32_le_test(scan_evt + 4u, ((uint32_t)WMITLV_TAG_STRUCT_SCAN_EVENT << 16) | 8u);
    put_u32_le_test(scan_evt + 8u, 1u); // WMI_SCAN_EVENT_STARTED
    struct qca6390_wifi scan_ev_dev;
    memset(&scan_ev_dev, 0, sizeof(scan_ev_dev));
    struct qca6390_scan_cache scan_ev_cache;
    memset(&scan_ev_cache, 0, sizeof(scan_ev_cache));
    int scan_ev_upd = -1;
    assert(qca6390_wmi_handle_event(&scan_ev_dev, scan_evt, sizeof(scan_evt), &scan_ev_cache, &scan_ev_upd) == QCA6390_OK);
    assert(scan_ev_upd == 0);
    put_u32_le_test(scan_evt + 8u, WMI_SCAN_EVENT_COMPLETED);
    assert(qca6390_wmi_handle_event(&scan_ev_dev, scan_evt, sizeof(scan_evt), &scan_ev_cache, &scan_ev_upd) == QCA6390_OK);
    assert(scan_ev_upd == 2);

    assert(qca6390_wmi_tlv_encode_start_scan(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 9u, 0u, 5180u) == QCA6390_OK);
    assert(tlv_len == 192u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_TLV_START_SCAN_CMDID);
    assert(get_u32_le_test(tlv_cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_START_SCAN_CMD << 16) | 156u));
    assert(get_u32_le_test(tlv_cmd + 8u) == 9u);
    assert(get_u32_le_test(tlv_cmd + 8u + 52u) == 5u);     // probe_delay = 5 (A8)
    assert(get_u32_le_test(tlv_cmd + 8u + 56u) == 0x3Eu);  // scan_ctrl_flags = 0x3E (A8)
    assert(get_u32_le_test(tlv_cmd + 8u + 68u) == 1u);     // num_bssid = 1 (A8)
    assert(get_u32_le_test(tlv_cmd + 8u + 140u) == 25u);   // dwell_time_active_2g = 25 (fast 2.4GHz scan)
    assert(get_u32_le_test(tlv_cmd + 172u) == (((uint32_t)WMITLV_TAG_ARRAY_FIXED_STRUCT << 16) | 0u));
    assert(get_u32_le_test(tlv_cmd + 176u) == (((uint32_t)WMITLV_TAG_ARRAY_FIXED_STRUCT << 16) | 8u));
    assert(tlv_cmd[180] == 0xFFu && tlv_cmd[185] == 0xFFu && tlv_cmd[186] == 0u);

    assert(qca6390_wmi_tlv_encode_scan_chan_list(tlv_cmd, sizeof(tlv_cmd), &tlv_len, 0u) == QCA6390_OK);
    assert(tlv_len == 388u);
    assert(get_u32_le_test(tlv_cmd + 0u) == WMI_TLV_SCAN_CHAN_LIST_CMDID);
    // Verify Linux wmi.c:2602 ARRAY_STRUCT len - 4 quirk (13 * 28 - 4 = 360).
    assert(get_u32_le_test(tlv_cmd + 20u) == (((uint32_t)WMITLV_TAG_ARRAY_STRUC << 16) | 360u));

    // Real HW mode qca6390_wmi_trigger_scan emits WMI-TLV START_SCAN (13 default 2.4GHz channels = 240B) on CE3.
    assert(dev.htc.wmi_tx_credits == 2u);
    assert(qca6390_wmi_trigger_scan(&dev, 11u, 0u) == QCA6390_OK);
    assert(dev.ce_wmi_tx.hp == 1u && dev.htc.wmi_tx_credits == 1u);
    const struct ath11k_ce_srng_src_desc *ce3_descs =
        (const struct ath11k_ce_srng_src_desc *)dev.ce_wmi_tx.ring.cpu;
    assert(((ce3_descs[0].buffer_addr_high >> 16) & 0xFFFFu) == (8u + 240u));
    const uint8_t *wmi_tx = (const uint8_t *)dev.wmi_tx_buf.cpu;
    assert(wmi_tx[0] == 3u && wmi_tx[1] == 0x01u);
    assert(get_u32_le_test(wmi_tx + 8u) == WMI_TLV_START_SCAN_CMDID);

    // 4. CE2 RX poll for WMI_SERVICE_READY -> EXT (0x4009) -> EXT2 (0x4022) -> WMI_READY + WMI-TLV MGMT_RX beacon.
    uint8_t wmi_svc_ready_pkt[16];
    memset(wmi_svc_ready_pkt, 0, sizeof(wmi_svc_ready_pkt));
    wmi_svc_ready_pkt[0] = 3u;
    wmi_svc_ready_pkt[2] = 8u;
    put_u32_le_test(wmi_svc_ready_pkt + 8u, 0x01000000u | WMI_TLV_SERVICE_READY_EVENTID);
    mock_ce_inject_rx(&dev.ce_wmi_rx, wmi_svc_ready_pkt, sizeof(wmi_svc_ready_pkt));

    uint8_t wmi_ext_pkt[16];
    memset(wmi_ext_pkt, 0, sizeof(wmi_ext_pkt));
    wmi_ext_pkt[0] = 3u;
    wmi_ext_pkt[2] = 8u;
    put_u32_le_test(wmi_ext_pkt + 8u, WMI_TLV_SERVICE_READY_EXT_EVENTID);
    mock_ce_inject_rx(&dev.ce_wmi_rx, wmi_ext_pkt, sizeof(wmi_ext_pkt));

    uint8_t wmi_ext2_pkt[16];
    memset(wmi_ext2_pkt, 0, sizeof(wmi_ext2_pkt));
    wmi_ext2_pkt[0] = 3u;
    wmi_ext2_pkt[2] = 8u;
    put_u32_le_test(wmi_ext2_pkt + 8u, WMI_TLV_SERVICE_READY_EXT2_EVENTID);
    mock_ce_inject_rx(&dev.ce_wmi_rx, wmi_ext2_pkt, sizeof(wmi_ext2_pkt));

    uint8_t wmi_ready_pkt[16];
    memset(wmi_ready_pkt, 0, sizeof(wmi_ready_pkt));
    wmi_ready_pkt[0] = 3u;
    wmi_ready_pkt[2] = 8u;
    put_u32_le_test(wmi_ready_pkt + 8u, 0x02000000u | WMI_TLV_READY_EVENTID);
    mock_ce_inject_rx(&dev.ce_wmi_rx, wmi_ready_pkt, sizeof(wmi_ready_pkt));

    struct qca6390_scan_cache cache;
    memset(&cache, 0, sizeof(cache));
    uint8_t rx_buf[512];
    size_t rx_len = 0u;
    int scan_updated = 0;
    assert(qca6390_ce_poll_rx(&dev, &dev.ce_wmi_rx, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
    assert(rx_len == sizeof(wmi_svc_ready_pkt));
    assert(qca6390_wmi_handle_event(&dev, rx_buf + 8u, rx_len - 8u, &cache, &scan_updated) == QCA6390_OK);
    assert(dev.wmi_ready == 1u && dev.wmi_svc_ext_rx == 0u && dev.wmi_evt_count == 1u &&
           dev.last_wmi_evt_id == WMI_TLV_SERVICE_READY_EVENTID && scan_updated == 0);

    assert(qca6390_ce_poll_rx(&dev, &dev.ce_wmi_rx, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
    assert(qca6390_wmi_handle_event(&dev, rx_buf + 8u, rx_len - 8u, &cache, &scan_updated) == QCA6390_OK);
    assert(dev.wmi_ready == 1u && dev.wmi_svc_ext_rx == 1u && dev.wmi_evt_count == 2u &&
           dev.last_wmi_evt_id == WMI_TLV_SERVICE_READY_EXT_EVENTID && scan_updated == 0);

    assert(qca6390_ce_poll_rx(&dev, &dev.ce_wmi_rx, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
    assert(qca6390_wmi_handle_event(&dev, rx_buf + 8u, rx_len - 8u, &cache, &scan_updated) == QCA6390_OK);
    assert(dev.wmi_ready == 1u && dev.wmi_svc_ext_rx == 3u && dev.wmi_evt_count == 3u &&
           dev.last_wmi_evt_id == WMI_TLV_SERVICE_READY_EXT2_EVENTID && scan_updated == 0);

    assert(qca6390_ce_poll_rx(&dev, &dev.ce_wmi_rx, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
    assert(rx_len == sizeof(wmi_ready_pkt));
    assert(qca6390_wmi_handle_event(&dev, rx_buf + 8u, rx_len - 8u, &cache, &scan_updated) == QCA6390_OK);
    assert(dev.wmi_ready == 2u && dev.wmi_evt_count == 4u &&
           dev.last_wmi_evt_id == WMI_TLV_READY_EVENTID && scan_updated == 0);

    // Build real WMI-TLV WMI_TLV_MGMT_RX_EVENTID containing a WPA2 5GHz Beacon (A9: rssi +44, chan_freq +64).
    uint8_t bcn[256];
    const uint8_t bssid_tlv[6] = { 0x60, 0x38, 0xE0, 0x11, 0x22, 0x33 };
    size_t bcn_len = build_mgmt_frame(bcn, 8u, bssid_tlv, 100u, 0x0411u, "EnumaPhaseB_5G", 0, 0u, 1);
    uint8_t mgmt_pkt[512];
    memset(mgmt_pkt, 0, sizeof(mgmt_pkt));
    size_t wpos = 8u;
    put_u32_le_test(mgmt_pkt + wpos, WMI_TLV_MGMT_RX_EVENTID); wpos += 4u;
    put_u32_le_test(mgmt_pkt + wpos, ((uint32_t)WMITLV_TAG_STRUCT_MGMT_RX_HDR << 16) | 68u); wpos += 4u;
    put_u32_le_test(mgmt_pkt + wpos + 0u, 36u);                     // channel 36
    put_u32_le_test(mgmt_pkt + wpos + 4u, 45u);                     // snr = 45 (fallback -50 dBm)
    put_u32_le_test(mgmt_pkt + wpos + 16u, (uint32_t)bcn_len);      // buf_len
    put_u32_le_test(mgmt_pkt + wpos + 44u, (uint32_t)(int32_t)-48); // rssi = -48 dBm (+44, A9)
    put_u32_le_test(mgmt_pkt + wpos + 64u, 5180u);                  // chan_freq = 5180 MHz (+64, A9)
    wpos += 68u;
    put_u32_le_test(mgmt_pkt + wpos, ((uint32_t)WMITLV_TAG_ARRAY_BYTE << 16) | (uint32_t)bcn_len); wpos += 4u;
    memcpy(mgmt_pkt + wpos, bcn, bcn_len);
    wpos += (bcn_len + 3u) & ~(size_t)3u;
    mgmt_pkt[0] = 3u;
    mgmt_pkt[2] = (uint8_t)((wpos - 8u) & 0xFFu);
    mgmt_pkt[3] = (uint8_t)(((wpos - 8u) >> 8) & 0xFFu);
    mock_ce_inject_rx(&dev.ce_wmi_rx, mgmt_pkt, wpos);

    assert(qca6390_ce_poll_rx(&dev, &dev.ce_wmi_rx, rx_buf, sizeof(rx_buf), &rx_len) == QCA6390_OK);
    assert(qca6390_wmi_handle_event(&dev, rx_buf + 8u, rx_len - 8u, &cache, &scan_updated) == QCA6390_OK);
    assert(scan_updated == 1 && cache.count == 1u);
    assert(memcmp(cache.entries[0].bssid, bssid_tlv, 6u) == 0);
    assert(cache.entries[0].ssid_len == 14u && memcmp(cache.entries[0].ssid, "EnumaPhaseB_5G", 14u) == 0);
    assert(cache.entries[0].channel == 36u && cache.entries[0].freq_mhz == 5180u);
    assert(cache.entries[0].rssi_dbm == -48 && cache.entries[0].is_wpa2 == 1u && cache.entries[0].rsn_ie_len == 22u);

    // Clean deinit -> zero DMA leaks.
    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_phase_b_ce_srng_htc_wmi_tlv\n");
}

static void test_phase_abc_full_stack_equivalence(void) {
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);
    assert(qca6390_ce_setup_pipes(&dev) == QCA6390_OK);
    // Verify CE4 HTT TX pipe was initialized in qca6390_ce_setup_pipes (C1).
    assert(dev.ce_htt_tx.ring.cpu != NULL && dev.ce_htt_tx.pipe_id == QCA6390_CE_HTT_TX_PIPE);

    // 1. HTC credit flow gating (A1 + A2):
    dev.htc.wmi_eid = 2u;
    dev.htc.htt_eid = 3u;
    dev.htc.wmi_tx_credits = 1u;
    dev.htc.ready = 1;

    uint8_t cmd1[64], cmd2[64];
    size_t len1 = 0u, len2 = 0u;
    assert(qca6390_wmi_tlv_encode_vdev_down(cmd1, sizeof(cmd1), &len1, 0u) == QCA6390_OK);
    assert(qca6390_wmi_tlv_encode_vdev_down(cmd2, sizeof(cmd2), &len2, 0u) == QCA6390_OK);

    // First WMI TX consumes the 1 credit and transmits immediately on CE3.
    assert(qca6390_htc_send_wmi(&dev, cmd1, len1) == QCA6390_OK);
    assert(dev.ce_wmi_tx.hp == 1u && dev.htc.wmi_tx_credits == 0u && dev.wmi_tx_q_count == 0u);

    // Second WMI TX queues because wmi_tx_credits == 0 (never exhausts CE3!).
    assert(qca6390_htc_send_wmi(&dev, cmd2, len2) == QCA6390_OK);
    assert(dev.ce_wmi_tx.hp == 1u && dev.wmi_tx_q_count == 1u);

    // Credit-only HTC RX packet (flags=0x02 TRAILER_PRESENT, trailer_len=6, record id=1 len=4 {eid=2, credits=1, 0, 0}).
    uint8_t credit_pkt[14];
    memset(credit_pkt, 0, sizeof(credit_pkt));
    credit_pkt[0] = 0u; // EID 0 control
    credit_pkt[1] = HTC_FLAG_TRAILER_PRESENT;
    credit_pkt[2] = 6u; credit_pkt[3] = 0u; // payload_len = 6 (all trailer)
    credit_pkt[4] = 6u;                     // trailer_len = 6
    credit_pkt[8] = HTC_RECORD_CREDITS;
    credit_pkt[9] = 4u;
    credit_pkt[10] = 2u; // wmi_eid
    credit_pkt[11] = 1u; // +1 credit
    uint8_t rx_eid = 0xFFu;
    const uint8_t *rx_payload = (const uint8_t *)1;
    size_t rx_payload_len = 99u;
    assert(qca6390_htc_process_rx(&dev, credit_pkt, sizeof(credit_pkt),
                                  &rx_eid, &rx_payload, &rx_payload_len) == QCA6390_OK);
    assert(rx_payload == NULL && rx_payload_len == 0u); // credit-only early return
    // Auto-drained queued cmd2 on CE3!
    assert(dev.wmi_tx_q_count == 0u && dev.ce_wmi_tx.hp == 2u && dev.htc.wmi_tx_credits == 0u);

    // Return +2 credits piggybacked on a WMI event packet (4B payload + 6B trailer).
    uint8_t piggy_pkt[18];
    memset(piggy_pkt, 0, sizeof(piggy_pkt));
    piggy_pkt[0] = 2u;
    piggy_pkt[1] = HTC_FLAG_TRAILER_PRESENT;
    piggy_pkt[2] = 10u; // 4B WMI + 6B trailer
    piggy_pkt[4] = 6u;
    put_u32_le_test(piggy_pkt + 8u, WMI_VDEV_START_RESP_EVENTID);
    piggy_pkt[12] = HTC_RECORD_CREDITS;
    piggy_pkt[13] = 4u;
    piggy_pkt[14] = 2u;
    piggy_pkt[15] = 2u; // +2 credits
    assert(qca6390_htc_process_rx(&dev, piggy_pkt, sizeof(piggy_pkt),
                                  &rx_eid, &rx_payload, &rx_payload_len) == QCA6390_OK);
    assert(rx_eid == 2u && rx_payload_len == 4u && dev.htc.wmi_tx_credits == 2u);

    // 2. MLME encoders & event handling (B1 & B2).
    const uint8_t bssid[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x11 };
    const uint8_t sta[6]   = { 0x02, 0x82, 0x50, 0x63, 0x90, 0x01 };
    uint8_t mgmt[128], wmi_out[256];
    size_t mlen = 0u, wlen = 0u;

    assert(qca6390_build_auth_req(mgmt, sizeof(mgmt), &mlen, bssid, sta, 1u) == QCA6390_OK);
    assert(mlen == 30u && mgmt[0] == 0xB0u && mgmt[26] == 1u);
    assert(qca6390_wmi_tlv_encode_mgmt_tx_send(wmi_out, sizeof(wmi_out), &wlen, 0u, 7u, 2412u,
                                               0xA0123000ULL, mgmt, mlen) == QCA6390_OK);
    assert(get_u32_le_test(wmi_out + 0u) == WMI_MGMT_TX_SEND_CMDID);
    assert(get_u32_le_test(wmi_out + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_MGMT_TX_SEND_CMD << 16) | 32u));
    assert(get_u32_le_test(wmi_out + 8u + 4u) == 7u && get_u32_le_test(wmi_out + 8u + 20u) == 30u);

    assert(qca6390_build_assoc_req(mgmt, sizeof(mgmt), &mlen, bssid, sta,
                                   (const uint8_t *)"TestAP", 6u, NULL, 0u, 2u) == QCA6390_OK);
    assert(mlen > 40u && mgmt[0] == 0x00u);

    assert(qca6390_wmi_tlv_encode_peer_set_param(wmi_out, sizeof(wmi_out), &wlen, 0u, bssid,
                                                 WMI_PEER_AUTHORIZE, 1u) == QCA6390_OK);
    assert(wlen == 28u && get_u32_le_test(wmi_out + 0u) == WMI_PEER_SET_PARAM_CMDID);
    assert(get_u32_le_test(wmi_out + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_PEER_SET_PARAM_CMD << 16) | 20u));
    assert(get_u32_le_test(wmi_out + 8u + 12u) == WMI_PEER_AUTHORIZE && get_u32_le_test(wmi_out + 8u + 16u) == 1u);

    // Feed WMI_VDEV_START_RESP_EVENTID, WMI_PEER_ASSOC_CONF_EVENTID, Auth Resp & Assoc Resp (AID=42).
    struct qca6390_scan_cache sc;
    memset(&sc, 0, sizeof(sc));
    int upd = 0;
    assert(qca6390_wmi_handle_event(&dev, rx_payload, rx_payload_len, &sc, &upd) == QCA6390_OK);
    assert(dev.mlme.vdev_start_resp_rx == 1u);
    uint8_t conf_ev[4];
    put_u32_le_test(conf_ev, WMI_PEER_ASSOC_CONF_EVENTID);
    assert(qca6390_wmi_handle_event(&dev, conf_ev, sizeof(conf_ev), &sc, &upd) == QCA6390_OK);
    assert(dev.mlme.peer_assoc_conf_rx == 1u);

    uint8_t assoc_resp[30];
    memset(assoc_resp, 0, sizeof(assoc_resp));
    assoc_resp[0] = 0x10u; // subtype 0x1 (Assoc Resp)
    assoc_resp[28] = (uint8_t)((0xC000u | 42u) & 0xFFu);
    assoc_resp[29] = (uint8_t)((0xC000u | 42u) >> 8);
    uint8_t mgmt_ev[16u + 30u];
    put_u32_le_test(mgmt_ev + 0u, WMI_MGMT_RX_EVENTID);
    put_u32_le_test(mgmt_ev + 4u, 2412u);
    put_u32_le_test(mgmt_ev + 8u, (uint32_t)(int32_t)-50);
    put_u32_le_test(mgmt_ev + 12u, 30u);
    memcpy(mgmt_ev + 16u, assoc_resp, 30u);
    assert(qca6390_wmi_handle_event(&dev, mgmt_ev, sizeof(mgmt_ev), &sc, &upd) == QCA6390_OK);
    assert(dev.mlme.assoc_resp_rx == 1u && dev.mlme.assoc_status == 0u && dev.mlme.assoc_id == 42u);

    // 2b. Verify WMI_TLV_MGMT_RX_EVENTID (0x7001) keeps the FIRST WMI_TAG_ARRAY_BYTE
    // even when trailing WMI_TAG_ARRAY_BYTE TLVs follow (matching Linux ath11k/wmi.c:5893).
    {
        uint8_t tlv_ev[256];
        memset(tlv_ev, 0, sizeof(tlv_ev));
        size_t p = 0u;
        put_u32_le_test(tlv_ev + p, WMI_TLV_MGMT_RX_EVENTID); p += 4u;
        put_u32_le_test(tlv_ev + p, ((uint32_t)WMITLV_TAG_STRUCT_MGMT_RX_HDR << 16) | 68u); p += 4u;
        put_u32_le_test(tlv_ev + p + 0u, 6u);           // channel
        put_u32_le_test(tlv_ev + p + 4u, 35u);          // snr
        put_u32_le_test(tlv_ev + p + 16u, 48u);         // buf_len
        put_u32_le_test(tlv_ev + p + 44u, (uint32_t)(int32_t)-58); // rssi
        put_u32_le_test(tlv_ev + p + 64u, 2437u);       // chan_freq
        p += 68u;
        // First ARRAY_BYTE: 48-byte Beacon frame for SSID "EnumaLab5G"
        put_u32_le_test(tlv_ev + p, ((uint32_t)WMITLV_TAG_ARRAY_BYTE << 16) | 48u); p += 4u;
        tlv_ev[p + 0u] = 0x80u; tlv_ev[p + 1u] = 0x00u; // Beacon
        memcpy(tlv_ev + p + 16u, bssid, 6u);
        tlv_ev[p + 36u] = 0u; tlv_ev[p + 37u] = 10u;
        memcpy(tlv_ev + p + 38u, "EnumaLab5G", 10u);
        p += 48u;
        // Second (trailing) ARRAY_BYTE: non-beacon vendor/ext metadata that must NOT overwrite frame_ptr!
        put_u32_le_test(tlv_ev + p, ((uint32_t)WMITLV_TAG_ARRAY_BYTE << 16) | 16u); p += 4u;
        memset(tlv_ev + p, 0xEE, 16u);
        p += 16u;
        upd = 0;
        assert(qca6390_wmi_handle_event(&dev, tlv_ev, p, &sc, &upd) == QCA6390_OK);
        assert(upd == 1 && sc.count == 1u);
        assert(sc.entries[0].freq_mhz == 2437u && sc.entries[0].rssi_dbm == -58);
        assert(sc.entries[0].ssid_len == 10u && memcmp(sc.entries[0].ssid, "EnumaLab5G", 10u) == 0);
    }

    // 3. RFC 3394 Section 4.1 official AES-128 Key Unwrap test vector (B5)!
    static const uint8_t rfc_kek[16] = {
        0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F
    };
    static const uint8_t rfc_cipher[24] = {
        0x1F,0xA6,0x8B,0x0A,0x81,0x12,0xB4,0x47,0xAE,0xF3,0x4B,0xD8,
        0xFB,0x5A,0x7B,0x82,0x9D,0x3E,0x86,0x23,0x71,0xD2,0xCF,0xE5
    };
    static const uint8_t rfc_expected[16] = {
        0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xAA,0xBB,0xCC,0xDD,0xEE,0xFF
    };
    uint8_t unwrapped[32];
    size_t unwrapped_len = 0u;
    assert(qca6390_aes_unwrap(rfc_kek, rfc_cipher, sizeof(rfc_cipher),
                              unwrapped, sizeof(unwrapped), &unwrapped_len) == QCA6390_OK);
    assert(unwrapped_len == 16u && memcmp(unwrapped, rfc_expected, 16u) == 0);
    // Corrupted ciphertext must fail integrity check!
    uint8_t bad_cipher[24];
    memcpy(bad_cipher, rfc_cipher, sizeof(bad_cipher));
    bad_cipher[0] ^= 0x01u;
    assert(qca6390_aes_unwrap(rfc_kek, bad_cipher, sizeof(bad_cipher),
                              unwrapped, sizeof(unwrapped), &unwrapped_len) == QCA6390_ERR_PROTO);

    // 4. Phase C: DP init sends HTT_H2T_MSG_TYPE_VERSION_REQ + HTT_H2T_MSG_TYPE_SRING_SETUP on CE4!
    assert(qca6390_dp_init(&dev) == QCA6390_OK);
    assert(dev.dp.htt_setup_sent == 1u && dev.ce_htt_tx.hp == 2u);
    const uint8_t *htt_tx = (const uint8_t *)dev.htt_tx_buf.cpu;
    assert(htt_tx[0] == 3u && get_u32_le_test(htt_tx + 8u) == HTT_H2T_MSG_TYPE_VERSION_REQ);
    assert(htt_tx[128u + 0u] == 3u && (get_u32_le_test(htt_tx + 128u + 8u) & 0xFFu) == HTT_H2T_MSG_TYPE_SRING_SETUP);

    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_phase_abc_full_stack_equivalence\n");
}

static void test_pcie_aspm_l1ss_disable(void) {
    struct mock_pcie_hw *hw = alloc_mock_pcie_hw();
    struct sm8250_pcie_ops ops = {
        hw, mock_pcie_rd32, mock_pcie_wr32,
        mock_gpio_set, mock_clk_en, mock_reg_en, NULL
    };

    // Populate RC (DM_CORE) PCIe Express cap at 0x70 and L1SS ext cap at 0x150.
    hw->dm_core[PCI_CAP_PTR_OFF / 4u] = 0x70u;
    hw->dm_core[0x70u / 4u] = 0x00000010u; // PCI_CAP_ID_EXP, next=0
    hw->dm_core[(0x70u + 0x10u) / 4u] = 0x00400103u; // LNKCTL: ASPM L0s|L1 + CLKREQ_EN + unrelated bit
    hw->dm_core[0x100u / 4u] = (0x150u << 20) | (1u << 16) | 0x0001u; // AER -> next=0x150
    hw->dm_core[0x150u / 4u] = (0x000u << 20) | (1u << 16) | 0x001Eu; // L1SS ext cap
    hw->dm_core[(0x150u + 0x08u) / 4u] = 0x0028000Fu; // L1SS_CTL1: bits [3:0] enabled

    // Populate EP config space: MSI at 0x50 -> PCIe Exp at 0x70, ext cap AER(0x100) -> L1SS(0x200).
    hw->ep_cfg[0x50u / 4u] = ((0x0080u | (5u << 1)) << 16) | (0x70u << 8) | 0x0005u;
    hw->ep_cfg[0x70u / 4u] = 0x00000010u; // PCI_CAP_ID_EXP, next=0
    hw->ep_cfg[(0x70u + 0x08u) / 4u] = 0x00002810u; // DEVCTL: MaxReadReq=512B (2<<12) | RelaxedOrdering
    hw->ep_cfg[(0x70u + 0x10u) / 4u] = 0x00400103u; // LNKCTL: ASPM L0s|L1 + CLKREQ_EN
    hw->ep_cfg[0x100u / 4u] = (0x200u << 20) | (1u << 16) | 0x0001u; // AER -> next=0x200
    hw->ep_cfg[0x200u / 4u] = (0x000u << 20) | (1u << 16) | 0x001Eu; // L1SS ext cap
    hw->ep_cfg[(0x200u + 0x08u) / 4u] = 0x0028000Fu; // L1SS_CTL1: bits [3:0] enabled

    struct sm8250_pcie pcie;
    memset(&pcie, 0, sizeof(pcie));
    assert(sm8250_pcie_init(&pcie, &ops) == SM8250_PCIE_OK);

    // RC ASPM/CLKREQ and L1SS bits must be cleared while preserving unrelated bits.
    assert((hw->dm_core[(0x70u + 0x10u) / 4u] & (0x3u | (1u << 8))) == 0u);
    assert(hw->dm_core[(0x70u + 0x10u) / 4u] == 0x00400000u);
    assert((hw->dm_core[(0x150u + 0x08u) / 4u] & 0xFu) == 0u);
    assert(hw->dm_core[(0x150u + 0x08u) / 4u] == 0x00280000u);

    assert(sm8250_pcie_enable_ep_bar0_and_msi(&pcie, QCA6390_DEFAULT_BDF,
                                              SM8250_PCIE0_MEM_PHYS,
                                              SM8250_PCIE0_MSI_DOORBELL_PHYS,
                                              SM8250_PCIE0_MSI_SPI_BASE) == SM8250_PCIE_OK);

    // EP ASPM/CLKREQ, MaxReadReq (128B = 0), and L1SS bits must be cleared.
    assert((hw->ep_cfg[(0x70u + 0x08u) / 4u] & (0x7u << 12)) == 0u);
    assert(hw->ep_cfg[(0x70u + 0x08u) / 4u] == 0x00000810u);
    assert((hw->ep_cfg[(0x70u + 0x10u) / 4u] & (0x3u | (1u << 8))) == 0u);
    assert(hw->ep_cfg[(0x70u + 0x10u) / 4u] == 0x00400000u);
    assert((hw->ep_cfg[(0x200u + 0x08u) / 4u] & 0xFu) == 0u);
    assert(hw->ep_cfg[(0x200u + 0x08u) / 4u] == 0x00280000u);

    free(hw);
    printf("PASS: test_pcie_aspm_l1ss_disable\n");
}

static void test_link_alive_and_bar0_credit_guard(void) {
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    hw->dev_ref = &dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);
    assert(qca6390_mhi_power_up(&dev) == QCA6390_OK);
    assert(qca6390_ce_setup_pipes(&dev) == QCA6390_OK);

    // 1. M0 state: link alive, no spurious wake.
    hw->bar0[(dev.mhi_base + MHI_STATUS_OFF) / 4u] =
        ((uint32_t)MHI_STATE_M0 << MHI_STATUS_STATE_SHIFT) | MHI_STATUS_READY_MASK;
    uint32_t wake_before = hw->dev_wake_writes;
    uint32_t soc_wake_before = hw->soc_wake_writes;
    dev.remap_window_base = QCA6390_CE_SOC_BASE;
    assert(qca6390_pci_check_link_alive(&dev) == 1);
    assert(hw->dev_wake_writes == wake_before && hw->soc_wake_writes == soc_wake_before);
    assert(dev.remap_window_base == QCA6390_CE_SOC_BASE);

    // 2. M1 state: link alive, asserts dev_wake + writes 0x3004=1 + invalidates remap_window_base.
    hw->bar0[(dev.mhi_base + MHI_STATUS_OFF) / 4u] =
        ((uint32_t)MHI_STATE_M1 << MHI_STATUS_STATE_SHIFT) | MHI_STATUS_READY_MASK;
    assert(qca6390_pci_check_link_alive(&dev) == 1);
    assert(hw->dev_wake_writes == wake_before + 1u);
    assert(hw->soc_wake_writes == soc_wake_before + 1u);
    assert(dev.remap_window_base == 0u);

    // 3. M2 state: same wake recovery.
    dev.remap_window_base = QCA6390_CE_SOC_BASE;
    hw->bar0[(dev.mhi_base + MHI_STATUS_OFF) / 4u] =
        ((uint32_t)MHI_STATE_M2 << MHI_STATUS_STATE_SHIFT) | MHI_STATUS_READY_MASK;
    assert(qca6390_pci_check_link_alive(&dev) == 1);
    assert(hw->dev_wake_writes == wake_before + 2u);
    assert(hw->soc_wake_writes == soc_wake_before + 2u);
    assert(dev.remap_window_base == 0u);

    // 4. SYSERR state: returns 0 and marks MHI_STATE_SYS_ERR.
    hw->bar0[(dev.mhi_base + MHI_STATUS_OFF) / 4u] = MHI_STATUS_SYSERR_MASK;
    assert(qca6390_pci_check_link_alive(&dev) == 0);
    assert(dev.mhi_state == MHI_STATE_SYS_ERR);

    // 5. Dead BAR0 (0xFFFFFFFF): check_link_alive == 0 AND ce_wmi_tx_is_idle == 0 (never fabricates credits!).
    dev.mhi_state = MHI_STATE_M0;
    hw->bar0[(dev.mhi_base + MHI_STATUS_OFF) / 4u] =
        ((uint32_t)MHI_STATE_M0 << MHI_STATUS_STATE_SHIFT) | MHI_STATUS_READY_MASK;
    hw->force_dead_bar0 = 1;
    assert(qca6390_pci_check_link_alive(&dev) == 0);
    assert(qca6390_ce_wmi_tx_is_idle(&dev) == 0);

    // Restore live BAR0: equal HP/TP (non-0xFFFFFFFF) -> idle == 1; unequal -> idle == 0.
    hw->force_dead_bar0 = 0;
    uint32_t hp_win = QCA6390_PCIE_WINDOW_START + (dev.ce_wmi_tx.hp_reg_off & QCA6390_PCIE_WINDOW_MASK);
    uint32_t tp_win = QCA6390_PCIE_WINDOW_START + (dev.ce_wmi_tx.tp_reg_off & QCA6390_PCIE_WINDOW_MASK);
    hw->bar0[hp_win / 4u] = 12u;
    hw->bar0[tp_win / 4u] = 12u;
    assert(qca6390_ce_wmi_tx_is_idle(&dev) == 1);
    hw->bar0[tp_win / 4u] = 8u;
    assert(qca6390_ce_wmi_tx_is_idle(&dev) == 0);
    // Even if MHISTATUS is alive, 0xFFFFFFFF in CE3 HP/TP must still return 0.
    hw->bar0[hp_win / 4u] = 0xFFFFFFFFu;
    hw->bar0[tp_win / 4u] = 0xFFFFFFFFu;
    assert(qca6390_ce_wmi_tx_is_idle(&dev) == 0);

    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_link_alive_and_bar0_credit_guard\n");
}

static void test_wmi_stop_scan_and_serialization(void) {
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    hw->dev_ref = &dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);
    assert(qca6390_mhi_power_up(&dev) == QCA6390_OK);
    assert(qca6390_ce_setup_pipes(&dev) == QCA6390_OK);
    dev.htc.wmi_eid = 2u;
    dev.htc.wmi_tx_credits = 4u;
    dev.htc.ready = 1;

    // 1. WMI_TLV_STOP_SCAN_CMDID (0x3002) encoding for single scan_id and vdev_all (scan_id == 0).
    uint8_t cmd[64];
    size_t len = 0u;
    assert(qca6390_wmi_tlv_encode_stop_scan(cmd, sizeof(cmd), &len, 7u, 0u) == QCA6390_OK);
    assert(len == 28u);
    assert(get_u32_le_test(cmd + 0u) == WMI_TLV_STOP_SCAN_CMDID);
    assert(get_u32_le_test(cmd + 4u) == (((uint32_t)WMITLV_TAG_STRUCT_STOP_SCAN_CMD << 16) | 20u));
    assert(get_u32_le_test(cmd + 8u) == 7u);                 // requestor
    assert(get_u32_le_test(cmd + 12u) == 7u);                // scan_id
    assert(get_u32_le_test(cmd + 16u) == WMI_SCAN_STOP_ONE); // req_type
    assert(get_u32_le_test(cmd + 20u) == 0u);                // vdev_id
    assert(get_u32_le_test(cmd + 24u) == 0u);                // pdev_id

    assert(qca6390_wmi_tlv_encode_stop_scan(cmd, sizeof(cmd), &len, 0u, 1u) == QCA6390_OK);
    assert(get_u32_le_test(cmd + 16u) == WMI_SCAN_STOP_VDEV_ALL);
    assert(get_u32_le_test(cmd + 20u) == 1u);
    assert(qca6390_wmi_tlv_encode_stop_scan(cmd, 16u, &len, 1u, 0u) == QCA6390_ERR_PARAM);

    // 2. Serialized scan lifecycle & cache preservation across 12 consecutive scans (including timeouts).
    struct qca6390_scan_cache cache;
    memset(&cache, 0, sizeof(cache));
    struct qca6390_bss_entry bss;
    memset(&bss, 0, sizeof(bss));
    bss.bssid[0] = 0xAAu; bss.bssid[5] = 0x01u;
    memcpy(bss.ssid, "StableAP", 8u);
    bss.ssid_len = 8u;
    bss.channel = 6u;
    bss.freq_mhz = 2437u;
    bss.rssi_dbm = -52;
    assert(qca6390_scan_cache_upsert(&cache, &bss) == QCA6390_OK);
    assert(cache.count == 1u);

    uint8_t scan_done_evt[20];
    memset(scan_done_evt, 0, sizeof(scan_done_evt));
    put_u32_le_test(scan_done_evt + 0u, WMI_SCAN_EVENTID);
    put_u32_le_test(scan_done_evt + 4u, ((uint32_t)WMITLV_TAG_STRUCT_SCAN_EVENT << 16) | 12u);
    put_u32_le_test(scan_done_evt + 8u, WMI_SCAN_EVENT_COMPLETED);

    int scan_in_progress = 0;
    uint32_t active_scan_id = 0u;
    for (uint32_t s = 1u; s <= 12u; ++s) {
        dev.htc.wmi_tx_credits = 2u;
        assert(!scan_in_progress);
        assert(qca6390_wmi_trigger_scan(&dev, s, 0u) == QCA6390_OK);
        scan_in_progress = 1;
        active_scan_id = s;

        if ((s % 4u) == 0u) {
            // Simulate 8s timeout -> STOP_SCAN sent and existing cache preserved (count stays >= 1).
            uint32_t hp_before = dev.ce_wmi_tx.hp;
            assert(qca6390_wmi_stop_scan(&dev, active_scan_id, 0u) == QCA6390_OK);
            assert(dev.ce_wmi_tx.hp == ((hp_before + 1u) % QCA6390_CE_SRC_RING_NELEM));
            scan_in_progress = 0;
        } else {
            int updated = 0;
            assert(qca6390_wmi_handle_event(&dev, scan_done_evt, sizeof(scan_done_evt), &cache, &updated) == QCA6390_OK);
            assert(updated == 2);
            scan_in_progress = 0;
        }
        assert(cache.count == 1u);
    }

    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_wmi_stop_scan_and_serialization\n");
}

static void test_wmi_assoc_tlv_alignment_and_peer_delete(void) {
    uint8_t buf[256];
    size_t len = 0u;
    const uint8_t bssid[6] = {0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu, 0xFFu};

    // 1. WMI_MGMT_TX_SEND_CMDID: 30-byte Auth Req must emit 4-byte aligned TLV length (32), not 30.
    uint8_t auth_frame[30];
    memset(auth_frame, 0x5Au, sizeof(auth_frame));
    assert(qca6390_wmi_tlv_encode_mgmt_tx_send(buf, sizeof(buf), &len, 0u, 1u, 2412u,
                                               0x12345000ULL, auth_frame, sizeof(auth_frame)) == QCA6390_OK);
    assert(len == 4u + 36u + 4u + 32u);
    // ARRAY_BYTE TLV header at offset 40: bits [15:0] = length (must be 32, 4-byte aligned).
    uint32_t arr_hdr = (uint32_t)buf[40] | ((uint32_t)buf[41] << 8) |
                       ((uint32_t)buf[42] << 16) | ((uint32_t)buf[43] << 24);
    assert((arr_hdr & 0xFFFFu) == 32u);

    // 2. WMI_VDEV_START_REQUEST_CMDID: reg_info_1 (max/min/max_reg power) and reg_info_2 (max_tx_power) non-zero.
    assert(qca6390_wmi_tlv_encode_vdev_start(buf, sizeof(buf), &len, 0u, 2412u,
                                             (const uint8_t *)"TestAP", 6u) == QCA6390_OK);
    size_t chan_off = 4u + 4u + 104u + 4u; // past cmd_id + vdev_start_tlv + chan_tlv_hdr
    uint32_t reg1 = (uint32_t)buf[chan_off + 16u] | ((uint32_t)buf[chan_off + 17u] << 8) |
                    ((uint32_t)buf[chan_off + 18u] << 16) | ((uint32_t)buf[chan_off + 19u] << 24);
    uint32_t reg2 = (uint32_t)buf[chan_off + 20u] | ((uint32_t)buf[chan_off + 21u] << 8) |
                    ((uint32_t)buf[chan_off + 22u] << 16) | ((uint32_t)buf[chan_off + 23u] << 24);
    uint32_t chan_mode = (uint32_t)buf[chan_off + 12u] | ((uint32_t)buf[chan_off + 13u] << 8) |
                         ((uint32_t)buf[chan_off + 14u] << 16) | ((uint32_t)buf[chan_off + 15u] << 24);
    assert(chan_mode == 5u); // MODE_11NG_HT20 = 5 (2.4GHz)
    assert((reg1 & 0xFFu) == 0u && ((reg1 >> 8) & 0xFFu) == 20u && ((reg1 >> 16) & 0xFFu) == 20u);
    assert(((reg2 >> 8) & 0xFFu) == 20u);

    // 3. WMI_PEER_DELETE_CMDID TLV encoding.
    assert(qca6390_wmi_tlv_encode_peer_delete(buf, sizeof(buf), &len, 0u, bssid) == QCA6390_OK);
    assert(len == 20u);
    uint32_t cmd_id = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
                      ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
    assert(cmd_id == WMI_PEER_DELETE_CMDID);
    assert(memcmp(buf + 12u, bssid, 6u) == 0);
    printf("PASS: test_wmi_assoc_tlv_alignment_and_peer_delete\n");
}

static void test_mhi_keep_awake_and_idle_shadow_poll(void) {
    struct mock_qca_hw *hw = alloc_mock_qca_hw();
    struct qca6390_bus_ops ops = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, NULL
    };
    struct qca6390_wifi dev;
    hw->dev_ref = &dev;
    assert(qca6390_wifi_init(&dev, &ops, 0u) == QCA6390_OK);
    assert(qca6390_mhi_power_up(&dev) == QCA6390_OK);

    // 1. qca6390_mhi_keep_awake asserts SOC_WAKE (0x3004) + CHDB[127].
    qca6390_mhi_keep_awake(&dev);
    assert(hw->bar0[QCA6390_PCIE_SOC_WAKE_REG / 4u] == 1u);

    // 2. When MHISTATUS reports M1 and stays stuck in M1 (doesn't return to M0), link_alive returns 0.
    hw->force_mhi_stuck = 1;
    hw->bar0[(dev.mhi_base + MHI_STATUS_OFF) / 4u] =
        ((uint32_t)MHI_STATE_M1 << MHI_STATUS_STATE_SHIFT) | MHI_STATUS_READY_MASK;
    assert(qca6390_pci_check_link_alive(&dev) == 0);
    assert(dev.mhi_state == MHI_STATE_M1);
    hw->force_mhi_stuck = 0;

    // 3. When MHISTATUS returns to M0, link_alive returns 1 and updates dev.mhi_state = M0.
    hw->bar0[(dev.mhi_base + MHI_STATUS_OFF) / 4u] =
        ((uint32_t)MHI_STATE_M0 << MHI_STATUS_STATE_SHIFT) | MHI_STATUS_READY_MASK;
    assert(qca6390_pci_check_link_alive(&dev) == 1);
    assert(dev.mhi_state == MHI_STATE_M0);

    // 4. Verify fast 2.4GHz scan dwell & tightened max_rest_time.
    uint8_t scan_buf[256];
    size_t scan_len = 0u;
    assert(qca6390_wmi_tlv_encode_start_scan(scan_buf, sizeof(scan_buf), &scan_len, 1u, 0u, 0u) == QCA6390_OK);
    assert(get_u32_le_test(scan_buf + 8u + 32u) == 40u);
    assert(get_u32_le_test(scan_buf + 8u + 140u) == 25u);

    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_mhi_keep_awake_and_idle_shadow_poll\n");
}

int main(void) {
    test_gcc_tlmm_smmu_and_iova();
    test_cmd_db_and_vrm_rails();
    test_pcie_init_and_ep_config();
    test_pcie_error_paths();
    test_pcie_aspm_l1ss_disable();
    test_bhie_segmented_load();
    test_qmi_wlfw_handshake();
    test_mhi_remap_ce_htc_wmi();
    test_ipcr_rx_pool_and_wlfw_step();
    test_beacon_parser_and_wmi_scan_cache();
    test_wmi_assoc_and_wpa2_handshake();
    test_dp_tcl_tx_and_reo_rx();
    test_phase_b_ce_srng_htc_wmi_tlv();
    test_phase_abc_full_stack_equivalence();
    test_link_alive_and_bar0_credit_guard();
    test_wmi_stop_scan_and_serialization();
    test_wmi_assoc_tlv_alignment_and_peer_delete();
    test_mhi_keep_awake_and_idle_shadow_poll();
    printf("ALL WIFI UNIT TESTS PASSED\n");
    return 0;
}
