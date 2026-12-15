// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for SM8250 PCIe0 (cmd-db/RSC/GCC/TLMM/PHY/SMMU/RC) and QCA6390 (BHI/BHIe/MHI/QRTR/QMI/CE/HTC/WMI).
#include "Sm8250Pcie.h"
#include "Qca6390Wifi.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Lock critical MHI v1.0, RSC, GCC, CE, BAR0, WMI offsets & struct sizes.
_Static_assert(sizeof(struct mhi_chan_ctxt) == 64u, "mhi_chan_ctxt must be 64 bytes");
_Static_assert(sizeof(struct mhi_event_ctxt) == 64u, "mhi_event_ctxt must be 64 bytes");
_Static_assert(sizeof(struct mhi_cmd_ctxt) == 64u, "mhi_cmd_ctxt must be 64 bytes");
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
_Static_assert(QCA6390_PCIE_REMAP_ENABLE == 0x40000000u, "BAR0 remap enable must be BIT(30)");
_Static_assert(QCA6390_CE_SOC_BASE == 0x01B80000u, "QCA6390 CE SoC base must be 0x01B80000");
_Static_assert(WMI_INIT_CMDID == 0x0001u, "WMI_INIT_CMDID must be 0x0001");
_Static_assert(WMI_START_SCAN_CMDID == 0x3000u, "WMI_START_SCAN_CMDID must be 0x3000");
_Static_assert(SM8250_RSC_TCS_IRQ_CLR == 0x0008u, "RSC_TCS_IRQ_CLR must be 0x08");
_Static_assert(SM8250_RSC_TCS_STATUS == 0x0018u, "RSC_TCS_STATUS must be 0x18");
_Static_assert(SM8250_RSC_TCS_CMD_EN == 0x001Cu, "RSC_TCS_CMD_EN must be 0x1C");
_Static_assert(SM8250_GCC_PCIE0_MSTR_AXI_CBCR == 0x0006B01Cu, "PCIE0_MSTR_AXI_CBCR must be 0x6B01C");
_Static_assert(SM8250_GCC_PCIE_PHY_REFGEN_CBCR == 0x0006F034u, "PCIE_PHY_REFGEN_CBCR must be 0x6F034");
_Static_assert(SM8250_PCIE0_GLOBAL_SPI == 0x008Cu, "PCIE0_GLOBAL_SPI must be 0x8C");
_Static_assert(SM8250_PCIE0_INTA_SPI == 0x0095u, "PCIE0_INTA_SPI must be 0x95");
_Static_assert(SM8250_PCIE0_INTD_SPI == 0x0098u, "PCIE0_INTD_SPI must be 0x98");

struct mock_pcie_hw {
    uint32_t parf[0x1100 / 4];
    uint32_t phy[0x1000 / 4];
    uint32_t dm_core[0x1000 / 4];
    uint32_t elbi[0x100 / 4];
    uint32_t iatu[0x1000 / 4];
    uint32_t ep_cfg[0x100 / 4];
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
        if (off == SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CMD_EN) {
            hw->last_rsc_cmd_en = val;
        }
        if (off == SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CTRL && (val & 1u)) {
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
    hw->ep_cfg[0x50u / 4u] = (0x0080u << 16) | 0x0005u;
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

    // Construct a minimal cmd-db with 1 VRM slave containing smpa6, smpa4, smpa5, smpc8, smpf2.
    uint8_t db[512];
    memset(db, 0, sizeof(db));
    db[4] = 0xDB; db[5] = 0x30; db[6] = 0x03; db[7] = 0x0C; // magic 0x0c0330db
    db[8] = 3; // slv_id = 3 (VRM)
    db[14] = 5; // cnt = 5
    const char *names[5] = { "smpa6", "smpa4", "smpa5", "smpc8", "smpf2" };
    for (unsigned i = 0; i < 5u; ++i) {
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
    assert(hw->rsc_votes == 5);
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
    uint32_t ce_hp_writes;
    uint32_t remap_ctrl;
    uint32_t ipcr_chdb_writes;
    uint32_t erdb0_writes;
    uint64_t last_erdb0_val;
    struct qca6390_wifi *dev_ref;
};

static uint32_t mock_bar0_rd32(void *ctx, uint32_t off) {
    struct mock_qca_hw *hw = (struct mock_qca_hw *)ctx;
    assert(off < sizeof(hw->bar0));
    return hw->bar0[off / 4u];
}

static void mock_bar0_wr32(void *ctx, uint32_t off, uint32_t val) {
    struct mock_qca_hw *hw = (struct mock_qca_hw *)ctx;
    assert(off < sizeof(hw->bar0));
    hw->bar0[off / 4u] = val;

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
        } else {
            uint32_t target_state = (val & MHI_CTRL_STATE_MASK) >> MHI_CTRL_STATE_SHIFT;
            hw->bar0[(mhi + MHI_STATUS_OFF) / 4u] =
                (target_state << MHI_STATUS_STATE_SHIFT) | MHI_STATUS_READY_MASK;
        }
    } else if (off == mhi + MHI_CRDB_LOWER_OFF && hw->dev_ref && hw->dev_ref->ctrl_seg.cpu) {
        // Simulate MHI Command completion in Event Ring 0: device advances ectxt[0].rp!
        struct mhi_event_ctxt *ectxt =
            &((struct mhi_event_ctxt *)((uint8_t *)hw->dev_ref->ctrl_seg.cpu + 0x0800u))[0];
        struct mhi_ring_elem *ev0 =
            (struct mhi_ring_elem *)((uint8_t *)hw->dev_ref->ctrl_seg.cpu + 0x0C00u);
        ev0[0].ptr = 0u;
        ev0[0].dword[0] = 0u;
        ev0[0].dword[1] = (1u << 24);
        ectxt->rp = ectxt->rbase + sizeof(struct mhi_ring_elem);
    } else if (off == erdb) {
        hw->erdb0_writes++;
        hw->last_erdb0_val = (uint64_t)val | ((uint64_t)hw->bar0[(erdb + 4u) / 4u] << 32);
    } else if (off == chdb + MHI_CHAN_IPCR_OUT * 8u) {
        hw->ipcr_chdb_writes++;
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
    hw->bar0[(mhi + MHI_CFG_OFF) / 4u] = 0x04000800u; // hardware NHWER=4, NHWCH=8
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

static void test_qmi_wlfw_handshake(void) {
    struct qca6390_qmi_wlfw qmi;
    qca6390_qmi_wlfw_init(&qmi, 1u, 1u, 0xA0100000ULL, 0x00100000u);

    uint8_t bdf[3000];
    memset(bdf, 0xA5, sizeof(bdf));
    uint8_t req[2560];
    uint8_t resp[32];
    size_t req_len = 0;

    for (int step = 0; step < 9; ++step) {
        assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
        uint16_t txn_id = (uint16_t)req[1] | ((uint16_t)req[2] << 8);
        uint16_t msg_id = (uint16_t)req[3] | ((uint16_t)req[4] << 8);
        build_qmi_ok_resp(resp, txn_id, msg_id, QMI_RESULT_SUCCESS);
        assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_OK);
    }
    assert(qmi.state == QMI_WLFW_STATE_READY);

    qca6390_qmi_wlfw_init(&qmi, 1u, 1u, 0xA0100000ULL, 0x00100000u);
    assert(qca6390_qmi_wlfw_build_next_req(&qmi, bdf, sizeof(bdf), req, sizeof(req), &req_len) == QCA6390_OK);
    build_qmi_ok_resp(resp, 1u, QMI_WLFW_IND_REG_MSG_ID, QMI_RESULT_FAILURE);
    assert(qca6390_qmi_wlfw_handle_resp(&qmi, resp, 14u) == QCA6390_ERR_IO);
    assert(qmi.state == QMI_WLFW_STATE_ERROR);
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
    // Verify MHICFG RMW preserved hardware NHWER/NHWCH bits and set NER/NCH.
    assert(hw->bar0[MHI_CFG_OFF / 4u] == (0x04000800u | (QCA6390_MHI_NUM_EVENT_RINGS << 16) | QCA6390_MHI_MAX_CHANNELS));
    // Verify CRCBAP points to 64B mhi_cmd_ctxt at +0x880 and MHICTRLBASE/MHIDATABASE are disjoint.
    uint64_t crcbap = (uint64_t)hw->bar0[MHI_CRCBAP_LOWER_OFF / 4u] |
                      ((uint64_t)hw->bar0[MHI_CRCBAP_HIGHER_OFF / 4u] << 32);
    assert(crcbap == dev.ctrl_seg.iova + 0x0880u);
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
    assert(hw->erdb0_writes == 1u);

    assert(qca6390_mhi_setup_ipcr_rings(&dev) == QCA6390_OK);
    assert(qca6390_mhi_start_channel(&dev, MHI_CHAN_IPCR_OUT) == QCA6390_OK);
    // Verify START_CHAN command code == 18 and ERDB was rung with updated host WP (rbase + 0 after wrapping).
    const struct mhi_ring_elem *cmd_ring =
        (const struct mhi_ring_elem *)((const uint8_t *)dev.ctrl_seg.cpu + 0x0900u);
    assert(((cmd_ring[0].dword[1] >> MHI_TRE_TYPE_SHIFT) & 0xFFu) == MHI_CMD_START_CHAN);
    assert(hw->erdb0_writes == 2u);
    assert(hw->last_erdb0_val == dev.ctrl_seg.iova + 0x0C00u); // wrapped WP = index 0

    uint8_t hello[64];
    size_t hello_len = 0;
    assert(qca6390_qrtr_encode_hello(hello, sizeof(hello), &hello_len, 1u) == QCA6390_OK);
    assert(qca6390_mhi_send_ipcr(&dev, hello, hello_len) == QCA6390_OK);
    assert(hw->ipcr_chdb_writes == 1u);
    // Verify IPCR TX TRE has TRE_TYPE=2 (TRANSFER) in bits[23:16] and IEOT in BIT(9).
    const struct mhi_ring_elem *tx_ring = (const struct mhi_ring_elem *)dev.ipcr_tx_ring.cpu;
    assert(tx_ring[0].dword[1] == ((MHI_TRE_TYPE_TRANSFER << MHI_TRE_TYPE_SHIFT) | MHI_TRE_IEOT));

    // CE pipes at 0x01B80000 -> must trigger PCIE_REMAP_CTRL_OFF (0x310C) with BIT(30).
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

    qca6390_wifi_deinit(&dev);
    assert(hw->active_dma_allocs == 0);
    free(hw);
    printf("PASS: test_mhi_remap_ce_htc_wmi\n");
}

int main(void) {
    test_gcc_tlmm_smmu_and_iova();
    test_cmd_db_and_vrm_rails();
    test_pcie_init_and_ep_config();
    test_pcie_error_paths();
    test_bhie_segmented_load();
    test_qmi_wlfw_handshake();
    test_mhi_remap_ce_htc_wmi();
    printf("ALL WIFI UNIT TESTS PASSED\n");
    return 0;
}
