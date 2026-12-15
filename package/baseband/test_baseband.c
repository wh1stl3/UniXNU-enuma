// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Sm8250Pcie2Modem + Sdx55Mhi (pure-data SDX55M baseband).
#include "Sm8250Pcie2Modem.h"
#include "Sdx55Mhi.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Compile-time ABI & register checks.
_Static_assert(sizeof(struct sdx55_mhi_chan_ctxt) == 48, "mhi_chan_ctxt must be 48 bytes");
_Static_assert(sizeof(struct sdx55_mhi_ev_ctxt) == 48, "mhi_ev_ctxt must be 48 bytes");
_Static_assert(sizeof(struct sdx55_mhi_cmd_ctxt) == 48, "mhi_cmd_ctxt must be 48 bytes");
_Static_assert(SDX55_MHI_BHI_OFFSET_REG == 0x0028u, "BHIOFF must be 0x28");
_Static_assert(SDX55_MHI_BHIE_OFFSET_REG == 0x002Cu, "BHIEOFF must be 0x2C");
_Static_assert(SDX55_MHI_STATUS_READY_MASK == (1u << 0), "MHISTATUS READY must be bit 0");
_Static_assert(SDX55_MHI_STATUS_SYSERR_MASK == (1u << 2), "MHISTATUS SYSERR must be bit 2");
_Static_assert(PCIE_PARF_SID_OFFSET == 0x0234u, "PARF_SID_OFFSET must be 0x234");
_Static_assert(PCIE_PARF_BDF_TRANSLATE_CFG == 0x024Cu, "PARF_BDF_TRANSLATE_CFG must be 0x24C");
_Static_assert(PCIE_ELBI_SYS_CTRL == 0x0004u, "ELBI_SYS_CTRL must be 0x04");
_Static_assert(PCIE_ELBI_RDLH_LINK_UP == (1u << 15), "ELBI_RDLH_LINK_UP must be bit 15");
_Static_assert(SM8250_TLMM_WEST_PHYS == 0x0F100000ULL, "TLMM_WEST must be 0x0F100000");
_Static_assert(SM8250_TLMM_GPIO_ID_STATUS_OFF == 0x0010u, "TLMM GPIO_ID_STATUS must be +0x10");
_Static_assert(SM8250_GCC_PCIE_PHY_REFGEN_CBCR == 0x0006F034u, "PCIe2 REFGEN CBCR must be 0x6F034");
_Static_assert(SDX55_QRTR_TYPE_DEL_CLIENT == 6u, "QRTR DEL_CLIENT must be 6");
_Static_assert(SDX55_QRTR_TYPE_RESUME_TX == 7u, "QRTR RESUME_TX must be 7");
_Static_assert(SDX55_QRTR_TYPE_PING == 9u, "QRTR PING must be 9");
_Static_assert(SDX55_QRTR_TYPE_NEW_LOOKUP == 10u, "QRTR NEW_LOOKUP must be 10");
_Static_assert(SDX55_QMAP_CSUM_TRAILER_LEN == 8u, "QMAPv4 DL csum trailer must be 8 bytes");

#define MOCK_SMMU_SIZE  0x4000u
#define MOCK_BAR0_SIZE  0x10000u

struct mock_pcie2_hw {
    uint32_t parf[0x3000u / 4u];
    uint32_t phy[0x2000u / 4u];
    uint32_t dm_core[0x1000u / 4u];
    uint32_t elbi[0x100u / 4u];
    uint32_t iatu[0x1000u / 4u];
    uint32_t conf[0x1000u / 4u];
    uint32_t gcc[0xA0000u / 4u];
    uint32_t smmu[MOCK_SMMU_SIZE / 4u];
    uint32_t tlmm_west[0x200000u / 4u];
    uint32_t tlmm_south[0x200000u / 4u];
    uint32_t tlmm_north[0x200000u / 4u];
    uint32_t rsc[0x2000u / 4u];
    uint8_t cmd_db[512];
    int gpio_levels[181];
    unsigned phy_writes;
    unsigned vrm_votes;
    uint32_t vote_cmd_en[8];
    uint32_t vote_cmd0_addr[8];
    uint32_t vote_cmd0_data[8];
    int pipe_enabled_after_phy;
    int perst_asserted_before_power;
    int regulators_enabled;
    int regulator_disable_calls;
    int clocks_enabled;
};

static void wr_le32_test(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr_le16_test(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static uint32_t mock_pcie2_rd32(void *ctx, enum sm8250_pcie2_space space, uint32_t off) {
    struct mock_pcie2_hw *hw = (struct mock_pcie2_hw *)ctx;
    switch (space) {
    case SM8250_PCIE2_SPACE_PARF:       return hw->parf[off / 4u];
    case SM8250_PCIE2_SPACE_PHY:        return hw->phy[off / 4u];
    case SM8250_PCIE2_SPACE_DM_CORE:    return hw->dm_core[off / 4u];
    case SM8250_PCIE2_SPACE_ELBI:       return hw->elbi[off / 4u];
    case SM8250_PCIE2_SPACE_IATU:       return hw->iatu[off / 4u];
    case SM8250_PCIE2_SPACE_CONF:       return hw->conf[off / 4u];
    case SM8250_PCIE2_SPACE_GCC:        return hw->gcc[off / 4u];
    case SM8250_PCIE2_SPACE_SMMU:       return hw->smmu[off / 4u];
    case SM8250_PCIE2_SPACE_TLMM_WEST:  return hw->tlmm_west[off / 4u];
    case SM8250_PCIE2_SPACE_TLMM_SOUTH: return hw->tlmm_south[off / 4u];
    case SM8250_PCIE2_SPACE_TLMM_NORTH: return hw->tlmm_north[off / 4u];
    case SM8250_PCIE2_SPACE_RSC:        return hw->rsc[off / 4u];
    default:                            return 0xFFFFFFFFu;
    }
}

static void mock_pcie2_wr32(void *ctx, enum sm8250_pcie2_space space, uint32_t off, uint32_t val) {
    struct mock_pcie2_hw *hw = (struct mock_pcie2_hw *)ctx;
    switch (space) {
    case SM8250_PCIE2_SPACE_PARF:
        hw->parf[off / 4u] = val;
        break;
    case SM8250_PCIE2_SPACE_PHY:
        hw->phy[off / 4u] = val;
        hw->phy_writes++;
        if (off == 0xA44u) {
            hw->phy[PCIE2_PHY_STATUS_OFF / 4u] &= ~PCIE2_PHY_STATUS_READY_BIT;
        }
        break;
    case SM8250_PCIE2_SPACE_DM_CORE:
        hw->dm_core[off / 4u] = val;
        break;
    case SM8250_PCIE2_SPACE_ELBI:
        hw->elbi[off / 4u] = val;
        if (off == PCIE_ELBI_SYS_CTRL && (val & PCIE_ELBI_SYS_CTRL_LTSSM_EN)) {
            hw->elbi[PCIE_ELBI_SYS_STTS / 4u] |= (PCIE_ELBI_XMLH_LINK_UP | PCIE_ELBI_RDLH_LINK_UP);
        }
        break;
    case SM8250_PCIE2_SPACE_IATU:
        hw->iatu[off / 4u] = val;
        break;
    case SM8250_PCIE2_SPACE_CONF:
        if (off == PCI_BAR0_OFF && val == 0xFFFFFFFFu) {
            hw->conf[PCI_BAR0_OFF / 4u] = 0xFFF00004u;
        } else {
            hw->conf[off / 4u] = val;
        }
        break;
    case SM8250_PCIE2_SPACE_GCC:
        hw->gcc[off / 4u] = val;
        if (off == SM8250_GCC_PCIE2_GDSC_OFF) {
            if ((val & SM8250_GCC_GDSC_SW_COLLAPSE) == 0u) {
                hw->gcc[off / 4u] |= SM8250_GCC_GDSC_PWR_ON;
            } else {
                hw->gcc[off / 4u] &= ~SM8250_GCC_GDSC_PWR_ON;
            }
        }
        if (off == SM8250_GCC_APCS_CLK_ENA_VOTE_2) {
            if (val & SM8250_GCC_PCIE2_SLV_Q2A_VOTE)  hw->gcc[SM8250_GCC_PCIE2_SLV_Q2A_CBCR / 4u] &= ~SM8250_GCC_CBCR_CLK_OFF;
            if (val & SM8250_GCC_PCIE2_SLV_AXI_VOTE)  hw->gcc[SM8250_GCC_PCIE2_SLV_AXI_CBCR / 4u] &= ~SM8250_GCC_CBCR_CLK_OFF;
            if (val & SM8250_GCC_PCIE2_MSTR_AXI_VOTE) hw->gcc[SM8250_GCC_PCIE2_MSTR_AXI_CBCR / 4u] &= ~SM8250_GCC_CBCR_CLK_OFF;
            if (val & SM8250_GCC_PCIE2_CFG_AHB_VOTE)  hw->gcc[SM8250_GCC_PCIE2_CFG_AHB_CBCR / 4u] &= ~SM8250_GCC_CBCR_CLK_OFF;
            if (val & SM8250_GCC_PCIE2_AUX_VOTE)      hw->gcc[SM8250_GCC_PCIE2_AUX_CBCR / 4u] &= ~SM8250_GCC_CBCR_CLK_OFF;
            if ((val & SM8250_GCC_PCIE2_PIPE_VOTE) && hw->phy_writes == PCIE2_PHY_SEQ_LEN) {
                hw->pipe_enabled_after_phy = 1;
            }
        }
        if (off == SM8250_GCC_AGGRE_PCIE_TBU_CBCR || off == SM8250_GCC_DDRSS_PCIE_TBU_CBCR ||
            off == SM8250_GCC_PCIE_PHY_REFGEN_CBCR) {
            if (val & SM8250_GCC_CBCR_CLK_ENABLE) {
                hw->gcc[off / 4u] &= ~SM8250_GCC_CBCR_CLK_OFF;
            }
        }
        break;
    case SM8250_PCIE2_SPACE_SMMU:
        hw->smmu[off / 4u] = val;
        break;
    case SM8250_PCIE2_SPACE_TLMM_WEST:
        hw->tlmm_west[off / 4u] = val;
        break;
    case SM8250_PCIE2_SPACE_TLMM_SOUTH:
        hw->tlmm_south[off / 4u] = val;
        break;
    case SM8250_PCIE2_SPACE_TLMM_NORTH:
        hw->tlmm_north[off / 4u] = val;
        break;
    case SM8250_PCIE2_SPACE_RSC:
        hw->rsc[off / 4u] = val;
        if (off == SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CTRL && (val & 1u)) {
            hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_IRQ_STS) / 4u] = 1u;
            if (hw->vrm_votes < 8u) {
                hw->vote_cmd_en[hw->vrm_votes] = hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CMD_EN) / 4u];
                hw->vote_cmd0_addr[hw->vrm_votes] = hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CMD0_ADDR) / 4u];
                hw->vote_cmd0_data[hw->vrm_votes] = hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CMD0_DATA) / 4u];
            }
            hw->vrm_votes++;
        }
        break;
    }
}

static int mock_gpio_set(void *ctx, unsigned gpio, int level) {
    struct mock_pcie2_hw *hw = (struct mock_pcie2_hw *)ctx;
    if (gpio >= 181u) return -1;
    if (gpio == SM8250_PCIE2_GPIO_PERST && level == 0 && !hw->regulators_enabled && !hw->clocks_enabled) {
        hw->perst_asserted_before_power = 1;
    }
    hw->gpio_levels[gpio] = level;
    return 0;
}

static int mock_gpio_get(void *ctx, unsigned gpio) {
    struct mock_pcie2_hw *hw = (struct mock_pcie2_hw *)ctx;
    if (gpio >= 181u) return 0;
    return hw->gpio_levels[gpio];
}

struct pcie2_reg_ctx {
    struct mock_pcie2_hw *hw;
    struct sm8250_pcie2_modem *pcie;
};

static int mock_regulator_enable(void *ctx, int enable) {
    struct pcie2_reg_ctx *rc = (struct pcie2_reg_ctx *)ctx;
    rc->hw->regulators_enabled = enable;
    return sm8250_pcie2_power_rails_enable(rc->pcie, rc->hw->cmd_db, sizeof(rc->hw->cmd_db), enable);
}

static int mock_clock_enable(void *ctx, int enable) {
    struct pcie2_reg_ctx *rc = (struct pcie2_reg_ctx *)ctx;
    rc->hw->clocks_enabled = enable;
    return sm8250_pcie2_gcc_power_and_clocks(rc->pcie, enable);
}

static void mock_delay_us(void *ctx, unsigned us) {
    (void)ctx;
    (void)us;
}

static void populate_mock_cmd_db(uint8_t *db) {
    memset(db, 0, 512);
    wr_le32_test(db + 4u, SM8250_CMD_DB_MAGIC);
    wr_le16_test(db + 8u, 3u);   // slv_id = VRM
    wr_le16_test(db + 10u, 0u);  // hdr_off = 0
    wr_le16_test(db + 14u, 3u);  // cnt = 3

    const char *names[3] = { "ldoa5", "ldoa9", "cx.lvl" };
    const uint32_t addrs[3] = { 0x41000u, 0x42000u, 0x43000u };
    for (unsigned i = 0; i < 3u; ++i) {
        uint8_t *ent = db + 144u + i * 24u;
        memcpy(ent, names[i], strlen(names[i]));
        wr_le32_test(ent + 16u, addrs[i]);
    }
}

static struct mock_pcie2_hw *alloc_mock_pcie2(void) {
    struct mock_pcie2_hw *hw = (struct mock_pcie2_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    populate_mock_cmd_db(hw->cmd_db);

    hw->phy[PCIE2_PHY_STATUS_OFF / 4u] = PCIE2_PHY_STATUS_READY_BIT;
    hw->gcc[SM8250_GCC_PCIE2_GDSC_OFF / 4u] = SM8250_GCC_GDSC_SW_COLLAPSE;
    hw->gcc[SM8250_GCC_PCIE2_SLV_Q2A_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE2_SLV_AXI_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE2_MSTR_AXI_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE2_CFG_AHB_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE2_AUX_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_AGGRE_PCIE_TBU_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_DDRSS_PCIE_TBU_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;
    hw->gcc[SM8250_GCC_PCIE_PHY_REFGEN_CBCR / 4u] = SM8250_GCC_CBCR_CLK_OFF;

    hw->smmu[SM8250_SMMU_ID0_OFF / 4u] = 16u;
    for (unsigned n = 0u; n < 16u; ++n) {
        hw->smmu[SM8250_SMMU_S2CR(n) / 4u] = SM8250_SMMU_S2CR_TYPE_FAULT;
    }

    // SDX55M EP config space (0x17CB:0x0306) + 64-bit MSI cap with MMC=3 (8 vectors) at 0x50.
    hw->conf[PCI_VENDOR_ID_OFF / 4u] = ((uint32_t)SDX55_PCI_DEVICE_ID << 16) | SDX55_PCI_VENDOR_ID;
    hw->conf[PCI_CAP_PTR_OFF / 4u] = 0x50u;
    hw->conf[0x50u / 4u] = ((0x0080u | (3u << 1)) << 16) | 0x0005u;
    return hw;
}

static void test_smmu_and_pcie2_bringup(void) {
    struct mock_pcie2_hw *hw = alloc_mock_pcie2();
    for (unsigned n = 0u; n < 4u; ++n) {
        hw->smmu[SM8250_SMMU_SMR(n) / 4u] = SM8250_SMMU_SMR_VALID | (0x100u + n);
        hw->smmu[SM8250_SMMU_S2CR(n) / 4u] = SM8250_SMMU_S2CR_TYPE_BYPASS;
    }
    hw->smmu[SM8250_SMMU_S2CR(4u) / 4u] = 0x000203FFu;

    struct sm8250_pcie2_modem pcie2;
    memset(&pcie2, 0, sizeof(pcie2));
    struct pcie2_reg_ctx rctx = { hw, &pcie2 };

    struct sm8250_pcie2_ops ops = {
        hw, mock_pcie2_rd32, mock_pcie2_wr32,
        mock_gpio_set, mock_gpio_get, mock_clock_enable, mock_regulator_enable, mock_delay_us,
    };
    struct sm8250_pcie2_ops init_ops = {
        &rctx, NULL, NULL, NULL, NULL, mock_clock_enable, mock_regulator_enable, NULL,
    };
    (void)init_ops;
    // Use separate ctx? Keep ops.ctx = hw and test power_rails_enable directly + via pcie2_init!
    pcie2.ops = &ops;
    ops.regulator_enable = NULL;
    ops.clock_enable = NULL;

    assert(sm8250_pcie2_smmu_attach_rc_and_ep(&pcie2, SM8250_PCIE2_SMMU_SID_RC,
                                              SM8250_PCIE2_SMMU_SID_EP, 0u, 1) == SM8250_PCIE2_OK);
    assert(pcie2.smmu_rc_slot == 4u);
    assert(pcie2.smmu_ep_slot == 5u);
    assert(hw->smmu[SM8250_SMMU_SMR(0) / 4u] == (SM8250_SMMU_SMR_VALID | 0x100u));

    assert(sm8250_pcie2_power_rails_enable(&pcie2, hw->cmd_db, sizeof(hw->cmd_db), 1) == SM8250_PCIE2_OK);
    assert(hw->vrm_votes == 3u);
    // Verify ldoa5 & ldoa9 use VRM (2 cmds, +0x4 enable), while cx.lvl uses ARC (1 cmd, single addr, no +0x4).
    assert(hw->vote_cmd_en[0] == 3u && hw->vote_cmd0_addr[0] == (0x41000u + SM8250_VRM_ENABLE_OFF));
    assert(hw->vote_cmd_en[1] == 3u && hw->vote_cmd0_addr[1] == (0x42000u + SM8250_VRM_ENABLE_OFF));
    assert(hw->vote_cmd_en[2] == 1u && hw->vote_cmd0_addr[2] == 0x43000u && hw->vote_cmd0_data[2] == 0x100u);
    // Shared rails must not be voted off when enable == 0.
    assert(sm8250_pcie2_power_rails_enable(&pcie2, hw->cmd_db, sizeof(hw->cmd_db), 0) == SM8250_PCIE2_OK);
    assert(hw->vrm_votes == 3u);

    // Dynamic TLMM tile probe via GPIO_ID_STATUS (+0x10) bit0 across WEST/SOUTH/NORTH + 16mA drive strength.
    hw->tlmm_west[(56u * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;
    hw->tlmm_south[(3u * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;
    hw->tlmm_north[(85u * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF) / 4u] = 1u;
    assert(sm8250_pcie2_tlmm_find_tile(&pcie2, 56u) == SM8250_PCIE2_SPACE_TLMM_WEST);
    assert(sm8250_pcie2_tlmm_find_tile(&pcie2, 3u) == SM8250_PCIE2_SPACE_TLMM_SOUTH);
    assert(sm8250_pcie2_tlmm_find_tile(&pcie2, 85u) == SM8250_PCIE2_SPACE_TLMM_NORTH);
    assert(sm8250_pcie2_tlmm_find_tile(&pcie2, 87u) == SM8250_PCIE2_SPACE_TLMM_NORTH); // static fallback
    assert(sm8250_pcie2_tlmm_config_gpio_drv(&pcie2, SM8250_PCIE2_SPACE_TLMM_WEST, 56u, 0u,
                                             SM8250_TLMM_CFG_PULL_NONE, SM8250_TLMM_CFG_DRV_16MA, 1, 1) == SM8250_PCIE2_OK);
    uint32_t cfg56 = hw->tlmm_west[(56u * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_CFG_OFF) / 4u];
    assert(((cfg56 & SM8250_TLMM_CFG_DRV_MASK) >> SM8250_TLMM_CFG_DRV_SHIFT) == SM8250_TLMM_CFG_DRV_16MA);
    assert((cfg56 & SM8250_TLMM_CFG_OE) != 0u);

    // GCC clocks: PIPE_CLK must NOT be enabled yet (deferred until after QMP PHY lock).
    assert(sm8250_pcie2_gcc_power_and_clocks(&pcie2, 1) == SM8250_PCIE2_OK);
    assert((hw->gcc[SM8250_GCC_PCIE2_GDSC_OFF / 4u] & SM8250_GCC_GDSC_PWR_ON) != 0u);
    assert((hw->gcc[SM8250_GCC_APCS_CLK_ENA_VOTE_2 / 4u] & SM8250_GCC_PCIE2_PIPE_VOTE) == 0u);

    // mdm0 errfatal & normal handshake BEFORE sm8250_pcie2_init().
    hw->gpio_levels[SM8250_MDM_GPIO_MDM2AP_ERRFATAL] = 1;
    assert(sm8250_pcie2_mdm_power_on(&pcie2, 10u) == SM8250_PCIE2_ERR_MODEM_FATAL);
    assert(sm8250_pcie2_mdm_is_errfatal(&pcie2) == 1);

    hw->gpio_levels[SM8250_MDM_GPIO_MDM2AP_ERRFATAL] = 0;
    hw->gpio_levels[SM8250_MDM_GPIO_MDM2AP_STATUS] = 1;
    assert(sm8250_pcie2_mdm_power_on(&pcie2, 10u) == SM8250_PCIE2_OK);
    assert(pcie2.mdm_ready == 1);

    assert(sm8250_pcie2_init(&pcie2, &ops) == SM8250_PCIE2_OK);
    assert(pcie2.mdm_ready == 1); // preserved across pcie2_init
    assert(hw->perst_asserted_before_power == 1);
    assert(pcie2.link_up == 1);
    assert(hw->phy_writes == PCIE2_PHY_SEQ_LEN);
    assert(hw->pipe_enabled_after_phy == 1);
    assert((hw->gcc[SM8250_GCC_APCS_CLK_ENA_VOTE_2 / 4u] & SM8250_GCC_PCIE2_PIPE_VOTE) != 0u);
    assert(hw->parf[PCIE_PARF_SID_OFFSET / 4u] == SM8250_PCIE2_SMMU_SID_RC);
    assert(hw->parf[PCIE_PARF_BDF_TRANSLATE_CFG / 4u] == (((uint32_t)SM8250_PCIE2_SMMU_SID_EP << 16) | 0x0100u));
    assert(hw->gpio_levels[SM8250_PCIE2_GPIO_PERST] == 1);

    assert(sm8250_pcie2_enumerate_ep(&pcie2, SDX55_DEFAULT_BDF, SDX55_PCI_VENDOR_ID, SDX55_PCI_DEVICE_ID) == SM8250_PCIE2_OK);
    assert(sm8250_pcie2_enable_ep_bar0_and_msi(&pcie2, SDX55_DEFAULT_BDF,
                                               SM8250_PCIE2_MEM_PHYS,
                                               SM8250_PCIE2_MSI_DOORBELL_PHYS,
                                               SM8250_PCIE2_MSI_SPI_BASE) == SM8250_PCIE2_OK);
    assert(pcie2.ep_bar0_size == 0x100000u);
    assert(hw->conf[PCI_BAR0_OFF / 4u] == (uint32_t)SM8250_PCIE2_MEM_PHYS);
    assert(hw->conf[0x54u / 4u] == (uint32_t)SM8250_PCIE2_MSI_DOORBELL_PHYS);
    assert(hw->conf[0x5Cu / 4u] == SM8250_PCIE2_MSI_SPI_BASE);
    uint32_t msi_msg_ctrl = (hw->conf[0x50u / 4u] >> 16) & 0xFFFFu;
    assert((msi_msg_ctrl & 1u) == 1u);
    assert(((msi_msg_ctrl >> 4) & 0x7u) == 3u); // MME == MMC == 3

    // Verify deinit does not disable shared TBU/REFGEN clocks or shared regulators.
    sm8250_pcie2_deinit(&pcie2);
    assert((hw->gcc[SM8250_GCC_AGGRE_PCIE_TBU_CBCR / 4u] & SM8250_GCC_CBCR_CLK_ENABLE) != 0u);
    assert((hw->gcc[SM8250_GCC_DDRSS_PCIE_TBU_CBCR / 4u] & SM8250_GCC_CBCR_CLK_ENABLE) != 0u);
    assert((hw->gcc[SM8250_GCC_PCIE_PHY_REFGEN_CBCR / 4u] & SM8250_GCC_CBCR_CLK_ENABLE) != 0u);
    assert(hw->vrm_votes == 3u);

    free(hw);
}

// --- Mock SDX55M MHI / BHI / Sahara / QRTR / IP_HW0 ---

struct mock_mhi_hw {
    uint32_t bar0[MOCK_BAR0_SIZE / 4u];
    struct sdx55_mhi_modem *dev;
    unsigned reset_writes;
    uint32_t last_db_order[2]; // [0]=first_off, [1]=second_off
    unsigned db_write_idx;
};

static uint32_t mock_bar0_rd32(void *ctx, uint32_t off) {
    struct mock_mhi_hw *hw = (struct mock_mhi_hw *)ctx;
    if (off >= MOCK_BAR0_SIZE) return 0xFFFFFFFFu;
    return hw->bar0[off / 4u];
}

static void mock_bar0_wr32(void *ctx, uint32_t off, uint32_t val) {
    struct mock_mhi_hw *hw = (struct mock_mhi_hw *)ctx;
    if (off >= MOCK_BAR0_SIZE) return;
    hw->bar0[off / 4u] = val;

    if (off == SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CTRL_OFF) {
        if (val & SDX55_MHI_CTRL_RESET_MASK) {
            hw->reset_writes++;
            hw->bar0[off / 4u] &= ~SDX55_MHI_CTRL_RESET_MASK;
            hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] = SDX55_MHI_STATUS_READY_MASK;
        } else if (((val & SDX55_MHI_CTRL_STATE_MASK) >> SDX55_MHI_CTRL_STATE_SHIFT) == SDX55_MHI_STATE_M0) {
            // Verify host does not set fake bit 0 in MHICTRL.
            assert((val & 1u) == 0u);
            hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] =
                (SDX55_MHI_STATE_M0 << SDX55_MHI_STATUS_STATE_SHIFT) | SDX55_MHI_STATUS_READY_MASK;
        }
    }
    if (off == 0x0200u + SDX55_BHI_IMGTXDB_OFF) {
        hw->bar0[(0x0200u + SDX55_BHI_STATUS_OFF) / 4u] = SDX55_BHI_STATUS_SUCCESS;
        hw->bar0[(0x0200u + SDX55_BHI_EXECENV_OFF) / 4u] = SDX55_MHI_EE_SBL;
    }
    if (off >= 0x0300u && off < 0x0900u) {
        hw->last_db_order[hw->db_write_idx & 1u] = off;
        hw->db_write_idx++;
    }
    if (hw->dev && off == SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CRDB_LOWER_OFF) {
        struct sdx55_mhi_ring *er0 = &hw->dev->ev_rings[0];
        struct sdx55_mhi_tre *ev = (struct sdx55_mhi_tre *)er0->ring_buf.cpu;
        ev[er0->rp_idx].dword1 = (SDX55_MHI_TRE_TYPE_CMD_COMP << SDX55_MHI_TRE_TYPE_SHIFT);
    }
}

static int mock_dma_alloc(void *ctx, size_t size, struct sdx55_dma_buf *out) {
    (void)ctx;
    void *p = calloc(1, size);
    if (!p) return SDX55_ERR_NOMEM;
    out->cpu = p;
    out->iova = (uint64_t)(uintptr_t)p;
    out->size = size;
    out->handle = p;
    out->map_handle = NULL;
    return SDX55_OK;
}

static void mock_dma_free(void *ctx, struct sdx55_dma_buf *buf) {
    (void)ctx;
    if (!buf) return;
    free(buf->handle);
    memset(buf, 0, sizeof(*buf));
}

static void mock_delay_ms(void *ctx, unsigned ms) {
    (void)ctx;
    (void)ms;
}

static void inject_inbound_rx(struct sdx55_mhi_modem *dev, uint32_t chan, uint32_t er_idx,
                              const void *data, size_t len) {
    struct sdx55_mhi_ring *in_ring = &dev->chan_rings[chan];
    struct sdx55_mhi_ring *er = &dev->ev_rings[er_idx];
    size_t idx = in_ring->rp_idx;
    memcpy(in_ring->pkt_bufs[idx].cpu, data, len);

    struct sdx55_mhi_tre *ev = (struct sdx55_mhi_tre *)er->ring_buf.cpu;
    ev[er->rp_idx].ptr = in_ring->ring_buf.iova + idx * sizeof(struct sdx55_mhi_tre);
    ev[er->rp_idx].dword0 = (uint32_t)len;
    ev[er->rp_idx].dword1 = (chan << 24) | (SDX55_MHI_TRE_TYPE_TX_COMP << SDX55_MHI_TRE_TYPE_SHIFT);
}

static const uint8_t k_fake_sbl_img[16] = {
    0x7F, 'E', 'L', 'F', 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12
};

static int test_get_sahara_image(void *ctx, uint32_t image_id, const uint8_t **out_data, size_t *out_size) {
    (void)ctx;
    if (image_id == 0x15u) {
        *out_data = k_fake_sbl_img;
        *out_size = sizeof(k_fake_sbl_img);
        return SDX55_OK;
    }
    return SDX55_ERR_IO;
}

struct qmap_rx_capture {
    int count;
    uint32_t mux[4];
    uint32_t ver[4];
    uint32_t len[4];
};

static int capture_qmap_ip(void *ctx, uint32_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len, uint32_t ip_version) {
    struct qmap_rx_capture *cap = (struct qmap_rx_capture *)ctx;
    assert(cap->count < 4);
    assert(ip_pkt != NULL);
    cap->mux[cap->count] = mux_id;
    cap->ver[cap->count] = ip_version;
    cap->len[cap->count] = ip_len;
    cap->count++;
    return SDX55_OK;
}

static void test_mhi_sahara_qrtr_and_qmap(void) {
    struct mock_mhi_hw *hw = (struct mock_mhi_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_VER_OFF) / 4u] = 0x01000000u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CFG_OFF) / 4u] = 0x04001000u; // NHWER=4, NHWCH=16
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_BHI_OFFSET_REG) / 4u] = 0x0200u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CHDBOFF_OFF) / 4u] = 0x0300u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_ERDBOFF_OFF) / 4u] = 0x0700u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] = SDX55_MHI_STATUS_READY_MASK;
    hw->bar0[(0x0200u + SDX55_BHI_EXECENV_OFF) / 4u] = SDX55_MHI_EE_PBL;

    struct sdx55_mhi_modem dev;
    hw->dev = &dev;
    struct sdx55_bus_ops bus = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, mock_delay_ms,
    };

    assert(sdx55_mhi_init(&dev, &bus, SDX55_DEFAULT_MHI_BASE) == SDX55_OK);
    assert(dev.mhi_ver == 0x01000000u);
    assert(dev.exec_env == SDX55_MHI_EE_PBL);

    // Normal READY state -> power_up must NOT issue MHICTRL.RESET.
    assert(sdx55_mhi_power_up(&dev) == SDX55_OK);
    assert(hw->reset_writes == 0u);
    assert(dev.mhi_state == SDX55_MHI_STATE_M0);

    // Verify MHICFG preserved NHWER/NHWCH and wrote NER=9, NCH=112.
    uint32_t mhicfg = hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CFG_OFF) / 4u];
    assert((mhicfg & 0xFF00FF00u) == 0x04001000u);
    assert(((mhicfg >> 16) & 0xFFu) == SDX55_MHI_NUM_EVENT_RINGS);
    assert((mhicfg & 0xFFu) == SDX55_MHI_MAX_CHANNELS);

    // Verify MHICTRLBASE/LIMIT covers all control contexts + cmd/ev rings, and MHIDATA is disjoint.
    uint64_t ctrl_base = (uint64_t)hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CTRLBASE_LOWER_OFF) / 4u] |
                         ((uint64_t)hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CTRLBASE_HIGHER_OFF) / 4u] << 32);
    uint64_t ctrl_limit = (uint64_t)hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CTRLLIMIT_LOWER_OFF) / 4u] |
                          ((uint64_t)hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CTRLLIMIT_HIGHER_OFF) / 4u] << 32);
    uint64_t data_base = (uint64_t)hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_DATABASE_LOWER_OFF) / 4u] |
                         ((uint64_t)hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_DATABASE_HIGHER_OFF) / 4u] << 32);
    uint64_t data_limit = (uint64_t)hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_DATALIMIT_LOWER_OFF) / 4u] |
                          ((uint64_t)hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_DATALIMIT_HIGHER_OFF) / 4u] << 32);
    assert(ctrl_base <= dev.chan_ctxt_buf.iova && ctrl_limit >= dev.chan_ctxt_buf.iova + dev.chan_ctxt_buf.size - 1u);
    assert(ctrl_base <= dev.ev_ctxt_buf.iova && ctrl_limit >= dev.ev_ctxt_buf.iova + dev.ev_ctxt_buf.size - 1u);
    assert(ctrl_base <= dev.cmd_ctxt_buf.iova && ctrl_limit >= dev.cmd_ctxt_buf.iova + dev.cmd_ctxt_buf.size - 1u);
    assert(ctrl_base <= dev.cmd_ring.ring_buf.iova && ctrl_limit >= dev.cmd_ring.ring_buf.iova + dev.cmd_ring.ring_buf.size - 1u);
    for (uint32_t i = 0u; i < SDX55_MHI_NUM_EVENT_RINGS; ++i) {
        assert(ctrl_base <= dev.ev_rings[i].ring_buf.iova);
        assert(ctrl_limit >= dev.ev_rings[i].ring_buf.iova + dev.ev_rings[i].ring_buf.size - 1u);
    }
    assert(data_base <= data_limit);
    assert(data_limit < ctrl_base || data_base > ctrl_limit);

    // PCIe link loss (0xFFFFFFFF) must NOT be misclassified as SYS_ERR.
    uint32_t saved_st = hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u];
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] = 0xFFFFFFFFu;
    assert(sdx55_mhi_is_syserr(&dev) == 0);
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] = saved_st;

    // SYS_ERR -> is_syserr == 1 and power_up DOES issue MHICTRL.RESET.
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] |= SDX55_MHI_STATUS_SYSERR_MASK;
    assert(sdx55_mhi_is_syserr(&dev) == 1);
    assert(sdx55_mhi_power_up(&dev) == SDX55_OK);
    assert(hw->reset_writes == 1u);

    // BHI load -> transitions mock EE to SBL.
    assert(sdx55_bhi_load_image(&dev, k_fake_sbl_img, sizeof(k_fake_sbl_img)) == SDX55_OK);
    assert(dev.exec_env == SDX55_MHI_EE_SBL);

    // Sahara chan 2/3 + extended commands.
    assert(sdx55_mhi_setup_sahara_rings(&dev) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_SAHARA_OUT) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_SAHARA_IN) == SDX55_OK);

    uint8_t sahara_rx[64], sahara_tx[64];
    size_t tx_len = 0;
    memset(sahara_rx, 0, sizeof(sahara_rx));
    wr_le32_test(sahara_rx + 0u, SDX55_SAHARA_CMD_HELLO);
    wr_le32_test(sahara_rx + 4u, 48u);
    assert(sdx55_sahara_handle_rx(&dev, sahara_rx, 48u, test_get_sahara_image, NULL,
                                  sahara_tx, sizeof(sahara_tx), &tx_len) == SDX55_OK);
    assert(tx_len == 48u && dev.sahara.hello_done == 1);

    wr_le32_test(sahara_rx + 0u, SDX55_SAHARA_CMD_CMD_READY);
    wr_le32_test(sahara_rx + 4u, 8u);
    assert(sdx55_sahara_handle_rx(&dev, sahara_rx, 8u, test_get_sahara_image, NULL,
                                  sahara_tx, sizeof(sahara_tx), &tx_len) == SDX55_OK);
    assert(dev.sahara.cmd_ready == 1);

    wr_le32_test(sahara_rx + 0u, SDX55_SAHARA_CMD_RESET);
    wr_le32_test(sahara_rx + 4u, 8u);
    assert(sdx55_sahara_handle_rx(&dev, sahara_rx, 8u, test_get_sahara_image, NULL,
                                  sahara_tx, sizeof(sahara_tx), &tx_len) == SDX55_OK);
    assert(tx_len == 8u && dev.sahara.reset_done == 1);

    // IPCR chan 20/21 + QRTR service discovery + DEL_CLIENT + NEW_LOOKUP.
    assert(sdx55_mhi_setup_ipcr_rings(&dev) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IPCR_OUT) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IPCR_IN) == SDX55_OK);

    uint8_t ctrl_pkt[64];
    size_t ctrl_len = 0;
    assert(sdx55_qrtr_encode_hello(ctrl_pkt, sizeof(ctrl_pkt), &ctrl_len, 1u) == SDX55_OK);
    assert(sdx55_mhi_send_chan(&dev, SDX55_MHI_CHAN_IPCR_OUT, ctrl_pkt, ctrl_len) == SDX55_OK);
    // Verify high doorbell was written before low doorbell.
    assert(hw->last_db_order[0] == hw->last_db_order[1] + 4u);

    assert(sdx55_qrtr_encode_del_client(ctrl_pkt, sizeof(ctrl_pkt), &ctrl_len, 1u, 0x4100u) == SDX55_OK);
    struct sdx55_qrtr_pkt qp;
    assert(sdx55_qrtr_decode(ctrl_pkt, ctrl_len, &qp) == SDX55_OK && qp.type == SDX55_QRTR_TYPE_DEL_CLIENT);
    assert(sdx55_qrtr_encode_new_lookup(ctrl_pkt, sizeof(ctrl_pkt), &ctrl_len, 1u, SDX55_QMI_SVC_DMS, 1u) == SDX55_OK);
    assert(sdx55_qrtr_decode(ctrl_pkt, ctrl_len, &qp) == SDX55_OK && qp.type == SDX55_QRTR_TYPE_NEW_LOOKUP);

    const uint32_t svcs[4] = { SDX55_QMI_SVC_WDS, SDX55_QMI_SVC_DMS, SDX55_QMI_SVC_NAS, SDX55_QMI_SVC_UIM };
    for (unsigned i = 0u; i < 4u; ++i) {
        uint8_t ctrl[20], pkt[64], rx[128];
        size_t pkt_len = 0, rx_len = 0;
        wr_le32_test(ctrl + 0u, SDX55_QRTR_TYPE_NEW_SERVER);
        wr_le32_test(ctrl + 4u, svcs[i]);
        wr_le32_test(ctrl + 8u, 1u);
        wr_le32_test(ctrl + 12u, 0u);
        wr_le32_test(ctrl + 16u, 100u + i);
        assert(sdx55_qrtr_encode(pkt, sizeof(pkt), &pkt_len, SDX55_QRTR_TYPE_NEW_SERVER,
                                 0u, SDX55_QRTR_PORT_CTRL, 1u, SDX55_QRTR_PORT_CTRL,
                                 ctrl, sizeof(ctrl)) == SDX55_OK);
        inject_inbound_rx(&dev, SDX55_MHI_CHAN_IPCR_IN, 2u, pkt, pkt_len);
        assert(sdx55_mhi_poll_chan_rx(&dev, SDX55_MHI_CHAN_IPCR_IN, 2u, rx, sizeof(rx), &rx_len) == SDX55_OK);
        assert(sdx55_qrtr_decode(rx, rx_len, &qp) == SDX55_OK);
        uint32_t ev = 0;
        struct sdx55_qrtr_server srv;
        assert(sdx55_qrtr_ctrl_process(&dev, &qp, &ev, &srv) == SDX55_OK);
    }
    assert(sdx55_qrtr_core_services_ready(&dev) == 1);

    // IP_HW0 chan 100/101 + QMAPv4 checksum trailer test.
    assert(sdx55_mhi_setup_ip_hw0_rings(&dev) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IP_HW0_OUT) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IP_HW0_IN) == SDX55_OK);

    // Test outbound ring-full + TX completion reclaim on IP_HW0_OUT.
    uint8_t ipv4_pkt[21];
    memset(ipv4_pkt, 0, sizeof(ipv4_pkt));
    ipv4_pkt[0] = 0x45u;
    uint8_t qmap1[64];
    size_t qlen1 = 0;
    assert(sdx55_qmap_encode(qmap1, sizeof(qmap1), &qlen1, 1u, ipv4_pkt, sizeof(ipv4_pkt)) == SDX55_OK);
    for (size_t i = 0; i < SDX55_MHI_DATA_RING_ELEMENTS - 1u; ++i) {
        assert(sdx55_mhi_send_chan(&dev, SDX55_MHI_CHAN_IP_HW0_OUT, qmap1, qlen1) == SDX55_OK);
    }
    // Ring is now full; without TX_COMP it returns NOMEM.
    assert(sdx55_mhi_send_chan(&dev, SDX55_MHI_CHAN_IP_HW0_OUT, qmap1, qlen1) == SDX55_ERR_NOMEM);
    // Inject two consecutive TX_COMPs on ER7 -> verify both are reclaimed without skipping and ev_c[7].rp is untouched!
    struct sdx55_mhi_ring *er7 = &dev.ev_rings[7];
    struct sdx55_mhi_ev_ctxt *ev_c = (struct sdx55_mhi_ev_ctxt *)dev.ev_ctxt_buf.cpu;
    uint64_t initial_er7_rp = ev_c[7].rp;
    struct sdx55_mhi_tre *ev7 = (struct sdx55_mhi_tre *)er7->ring_buf.cpu;
    size_t s0 = er7->rp_idx;
    size_t s1 = (er7->rp_idx + 1u) % er7->nelem;
    ev7[s0].dword1 = (SDX55_MHI_CHAN_IP_HW0_OUT << 24) |
                     (SDX55_MHI_TRE_TYPE_TX_COMP << SDX55_MHI_TRE_TYPE_SHIFT);
    ev7[s1].dword1 = (SDX55_MHI_CHAN_IP_HW0_OUT << 24) |
                     (SDX55_MHI_TRE_TYPE_TX_COMP << SDX55_MHI_TRE_TYPE_SHIFT);
    assert(sdx55_mhi_send_chan(&dev, SDX55_MHI_CHAN_IP_HW0_OUT, qmap1, qlen1) == SDX55_OK);
    assert(sdx55_mhi_send_chan(&dev, SDX55_MHI_CHAN_IP_HW0_OUT, qmap1, qlen1) == SDX55_OK);
    assert(ev_c[7].rp == initial_er7_rp); // host must never overwrite ev_c[er].rp
    assert(er7->rp_idx == (s1 + 1u) % er7->nelem);

    // Test SYS_ERR recovery clears configured/started/rp_idx/wp_idx on channel rings.
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] |= SDX55_MHI_STATUS_SYSERR_MASK;
    assert(sdx55_mhi_power_up(&dev) == SDX55_OK);
    assert(dev.chan_rings[SDX55_MHI_CHAN_IP_HW0_OUT].configured == 0);
    assert(dev.chan_rings[SDX55_MHI_CHAN_IP_HW0_OUT].started == 0);
    assert(dev.chan_rings[SDX55_MHI_CHAN_IP_HW0_OUT].rp_idx == 0u);
    assert(dev.chan_rings[SDX55_MHI_CHAN_IP_HW0_OUT].wp_idx == 0u);
    assert(sdx55_mhi_setup_ip_hw0_rings(&dev) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IP_HW0_OUT) == SDX55_OK);

    // QMAPv4 RX: bit 0x40 (QMAPv5 NEXT_HDR) must NOT be treated as QMAPv4 DL csum flag.
    uint8_t plain_rx[28];
    memset(plain_rx, 0, sizeof(plain_rx));
    plain_rx[0] = SDX55_QMAP_NEXT_HDR_FLAG | 3u;
    plain_rx[1] = 2u;
    plain_rx[2] = 0u;
    plain_rx[3] = 24u; // 21B IP + 3B pad (no DL csum trailer)
    plain_rx[4] = 0x45u;
    struct qmap_rx_capture cap;
    memset(&cap, 0, sizeof(cap));
    assert(sdx55_qmap_decode_iter(plain_rx, 28u, capture_qmap_ip, &cap) == 1);
    assert(cap.count == 1 && cap.mux[0] == 2u && cap.ver[0] == 4u && cap.len[0] == 21u);

    // QMAPv4 RX with 8-byte DL checksum trailer (explicit has_dl_csum=1).
    uint8_t csum_rx[36];
    memset(csum_rx, 0, sizeof(csum_rx));
    csum_rx[0] = 3u;
    csum_rx[1] = 2u;
    csum_rx[2] = 0u;
    csum_rx[3] = 32u; // 21B IP + 3B pad + 8B QMAPv4 DL csum trailer
    csum_rx[4] = 0x45u;
    memset(&cap, 0, sizeof(cap));
    assert(sdx55_qmap_decode_iter_ex(csum_rx, 36u, 1, capture_qmap_ip, &cap) == 1);
    assert(cap.count == 1 && cap.mux[0] == 2u && cap.ver[0] == 4u && cap.len[0] == 21u);

    sdx55_mhi_deinit(&dev);
    free(hw);
}

int main(void) {
    test_smmu_and_pcie2_bringup();
    test_mhi_sahara_qrtr_and_qmap();
    printf("test_baseband: all tests passed\n");
    return 0;
}
