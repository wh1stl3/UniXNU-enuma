// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Sm8250Pcie2Modem + Sdx55Mhi + Sdx55Rmtfs (pure-data + SMS SDX55M baseband).
#include "Sm8250Pcie2Modem.h"
#include "Sdx55Mhi.h"
#include "Sdx55Rmtfs.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Compile-time ABI & register checks.
_Static_assert(sizeof(struct sdx55_mhi_chan_ctxt) == 44, "mhi_chan_ctxt must be 44 bytes");
_Static_assert(sizeof(struct sdx55_mhi_ev_ctxt) == 44, "mhi_ev_ctxt must be 44 bytes");
_Static_assert(sizeof(struct sdx55_mhi_cmd_ctxt) == 44, "mhi_cmd_ctxt must be 44 bytes");
_Static_assert(offsetof(struct sdx55_mhi_chan_ctxt, rbase) == 0x0Cu, "mhi_chan_ctxt.rbase must be at +0x0C");
_Static_assert(offsetof(struct sdx55_mhi_ev_ctxt, rbase) == 0x0Cu, "mhi_ev_ctxt.rbase must be at +0x0C");
_Static_assert(offsetof(struct sdx55_mhi_cmd_ctxt, rbase) == 0x0Cu, "mhi_cmd_ctxt.rbase must be at +0x0C");
_Static_assert(SDX55_MHI_EV_CC_SUCCESS == 1u, "MHI_EV_CC_SUCCESS must be 1");
_Static_assert(SDX55_MHI_EV_CC_EOT == 2u, "MHI_EV_CC_EOT must be 2");
_Static_assert(SDX55_MHI_EV_CC_OVERFLOW == 3u, "MHI_EV_CC_OVERFLOW must be 3");
_Static_assert(SDX55_MHI_EV_CC_EOB == 4u, "MHI_EV_CC_EOB must be 4");
_Static_assert(SDX55_DEFAULT_MHI_BASE == 0x0000u, "SDX55 BAR0 MHI base must be 0x0000");
_Static_assert(SDX55_MHI_BHI_OFFSET_REG == 0x0028u, "BHIOFF must be 0x28");
_Static_assert(SDX55_MHI_BHIE_OFFSET_REG == 0x002Cu, "BHIEOFF must be 0x2C");
_Static_assert(SDX55_MHI_STATUS_READY_MASK == (1u << 0), "MHISTATUS READY must be bit 0");
_Static_assert(SDX55_MHI_STATUS_SYSERR_MASK == (1u << 2), "MHISTATUS SYSERR must be bit 2");
_Static_assert(SDX55_MHI_DEV_WAKE_DB_INDEX == 127u, "MHI DEV_WAKE doorbell index must be 127");
_Static_assert(PCIE_PARF_SID_OFFSET == 0x0234u, "PARF_SID_OFFSET must be 0x234");
_Static_assert(PCIE_PARF_BDF_TRANSLATE_CFG == 0x024Cu, "PARF_BDF_TRANSLATE_CFG must be 0x24C");
_Static_assert(PCIE_PARF_LTSSM == 0x01B0u, "PARF_LTSSM must be 0x1B0");
_Static_assert(PCIE_ELBI_SYS_CTRL == 0x0004u, "ELBI_SYS_CTRL must be 0x04");
_Static_assert(PCIE_ELBI_RDLH_LINK_UP == (1u << 15), "ELBI_RDLH_LINK_UP must be bit 15");
_Static_assert(SM8250_TLMM_WEST_PHYS == 0x0F100000ULL, "TLMM_WEST must be 0x0F100000");
_Static_assert(SM8250_TLMM_GPIO_ID_STATUS_OFF == 0x0010u, "TLMM GPIO_ID_STATUS must be +0x10");
_Static_assert(SM8250_GCC_PCIE_PHY_REFGEN_CBCR == 0x0006F034u, "PCIe2 REFGEN CBCR must be 0x6F034");
_Static_assert(SM8250_GCC_PCIE_MDM_CLKREF_EN == 0x0008C00Cu, "PCIe2 MDM CLKREF must be 0x8C00C");
_Static_assert(SM8250_PCIE2_SMMU_CB_DEFAULT == 7u, "PCIe2 SMMU default CB must be CB7");
_Static_assert(SDX55_QRTR_TYPE_DEL_CLIENT == 6u, "QRTR DEL_CLIENT must be 6");
_Static_assert(SDX55_QRTR_TYPE_RESUME_TX == 7u, "QRTR RESUME_TX must be 7");
_Static_assert(SDX55_QRTR_TYPE_PING == 9u, "QRTR PING must be 9");
_Static_assert(SDX55_QRTR_TYPE_NEW_LOOKUP == 10u, "QRTR NEW_LOOKUP must be 10");
_Static_assert(SDX55_QMI_SVC_WMS == 0x05u, "QMI WMS (SMS) service must be 0x05");
_Static_assert(SDX55_QMI_SVC_RMTFS == 0x0Eu, "QMI RMTFS service must be 0x0E");
_Static_assert(SDX55_RMTFS_SECTOR_SIZE == 512u, "RMTFS sector size must be 512");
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
    int pipe_enabled_before_phy;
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
            if ((val & SM8250_GCC_PCIE2_PIPE_VOTE) && hw->phy_writes == 0u) {
                hw->pipe_enabled_before_phy = 1;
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
        if (off == SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_IRQ_CLR && (val & 1u)) {
            hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_IRQ_STS) / 4u] &= ~1u;
        }
        if (off == SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_CTRL && (val & (1u << 24))) {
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
    hw->rsc[(SM8250_RSC_TCS_OFFSET + SM8250_RSC_TCS_STATUS) / 4u] = 1u; // TCS0 idle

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
        NULL,
    };
    struct sm8250_pcie2_ops init_ops = {
        &rctx, NULL, NULL, NULL, NULL, mock_clock_enable, mock_regulator_enable, NULL, NULL,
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
    // Verify ldoa5 & ldoa9 use VRM (2 cmds, VOLTAGE CMD0 before ENABLE CMD1), while cx.lvl uses ARC (1 cmd, single addr).
    assert(hw->vote_cmd_en[0] == 3u && hw->vote_cmd0_addr[0] == (0x41000u + SM8250_VRM_VOLTAGE_OFF) && hw->vote_cmd0_data[0] == 880u);
    assert(hw->vote_cmd_en[1] == 3u && hw->vote_cmd0_addr[1] == (0x42000u + SM8250_VRM_VOLTAGE_OFF) && hw->vote_cmd0_data[1] == 1200u);
    assert(hw->vote_cmd_en[2] == 1u && hw->vote_cmd0_addr[2] == 0x43000u && hw->vote_cmd0_data[2] == 4u);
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
    assert(hw->pipe_enabled_before_phy == 1);
    assert((hw->gcc[SM8250_GCC_APCS_CLK_ENA_VOTE_2 / 4u] & SM8250_GCC_PCIE2_PIPE_VOTE) != 0u);
    assert((hw->gcc[SM8250_GCC_PCIE_MDM_CLKREF_EN / 4u] & SM8250_GCC_CBCR_CLK_ENABLE) != 0u);
    // SM8250 qcom_pcie 2.7.0 PARF checks: PARF_SID_OFFSET == 0, V2 DBI/ATU, NO_SNOOP_OVERRIDE, DBI bridge class, PARF_LTSSM.
    assert(hw->parf[PCIE_PARF_SID_OFFSET / 4u] == 0u);
    assert(hw->parf[PCIE_PARF_DBI_BASE_ADDR_V2 / 4u] == (uint32_t)SM8250_PCIE2_DM_CORE_PHYS);
    assert(hw->parf[PCIE_PARF_ATU_BASE_ADDR / 4u] == (uint32_t)SM8250_PCIE2_IATU_PHYS);
    assert(hw->parf[PCIE_PARF_NO_SNOOP_OVERRIDE / 4u] == ((1u << 1) | (1u << 3)));
    assert((hw->parf[PCIE_PARF_BDF_TO_SID_CFG / 4u] & 1u) == 0u);
    assert((hw->parf[PCIE_PARF_LTSSM / 4u] & (1u << 8)) != 0u);
    assert(hw->dm_core[0x0008u / 4u] == 0x06040000u);
    assert(hw->dm_core[0x0010u / 4u] == 0x00000004u);
    assert((hw->dm_core[PCIE_CAP_LNKCTL2_OFF / 4u] & 0xFu) == 1u);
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

static void test_smmu_uefi_cb7_reuse(void) {
    struct mock_pcie2_hw *hw = alloc_mock_pcie2();
    // Simulate UEFI ArmSmmuDetachLib pre-binding PCIe2 SID 0x1D00/0x1D01 to CB7 in TRANS mode.
    hw->smmu[SM8250_SMMU_SMR(12u) / 4u] = SM8250_SMMU_SMR_VALID | SM8250_PCIE2_SMMU_SID_RC;
    hw->smmu[SM8250_SMMU_S2CR(12u) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | 7u;
    hw->smmu[SM8250_SMMU_SMR(13u) / 4u] = SM8250_SMMU_SMR_VALID | SM8250_PCIE2_SMMU_SID_EP;
    hw->smmu[SM8250_SMMU_S2CR(13u) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | 7u;

    struct sm8250_pcie2_modem pcie2;
    memset(&pcie2, 0, sizeof(pcie2));
    struct sm8250_pcie2_ops ops = {
        hw, mock_pcie2_rd32, mock_pcie2_wr32, NULL, NULL, NULL, NULL, mock_delay_us, NULL,
    };
    pcie2.ops = &ops;
    assert(sm8250_pcie2_smmu_attach_rc_and_ep(&pcie2, SM8250_PCIE2_SMMU_SID_RC,
                                              SM8250_PCIE2_SMMU_SID_EP, 7u, 0) == SM8250_PCIE2_OK);
    assert(pcie2.smmu_rc_slot == 12u && pcie2.smmu_ep_slot == 13u);
    assert(pcie2.smmu_cb_idx == 7u);
    assert(hw->smmu[SM8250_SMMU_S2CR(12u) / 4u] == (SM8250_SMMU_S2CR_TYPE_TRANS | 7u));
    assert(hw->smmu[SM8250_SMMU_S2CR(13u) / 4u] == (SM8250_SMMU_S2CR_TYPE_TRANS | 7u));
    free(hw);
}

// --- Mock SDX55M MHI / BHI / Sahara / QRTR / IP_HW0 ---

struct mock_mhi_hw {
    uint32_t bar0[MOCK_BAR0_SIZE / 4u];
    struct sdx55_mhi_modem *dev;
    unsigned reset_writes;
    unsigned dev_wake_writes;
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
    if (off == 0x0300u + SDX55_MHI_DEV_WAKE_DB_INDEX * 8u && val == 1u) {
        hw->dev_wake_writes++;
    }
    if (off >= 0x0300u && off < 0x0900u) {
        hw->last_db_order[hw->db_write_idx & 1u] = off;
        hw->db_write_idx++;
    }
    if (hw->dev && off == SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CRDB_LOWER_OFF) {
        struct sdx55_mhi_ring *er0 = &hw->dev->ev_rings[0];
        struct sdx55_mhi_tre *ev = (struct sdx55_mhi_tre *)er0->ring_buf.cpu;
        size_t slot = er0->rp_idx;
        // Skip ahead if test pre-injected an unsolicited event (e.g. MHI_STATE_M1) at rp_idx.
        while (((ev[slot].dword1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu) != 0u) {
            slot = (slot + 1u) % er0->nelem;
        }
        ev[slot].dword0 = (SDX55_MHI_EV_CC_SUCCESS << 24);
        ev[slot].dword1 = (SDX55_MHI_TRE_TYPE_CMD_COMP << SDX55_MHI_TRE_TYPE_SHIFT);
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
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_BHIE_OFFSET_REG) / 4u] = 0x0280u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CHDBOFF_OFF) / 4u] = 0x0300u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_ERDBOFF_OFF) / 4u] = 0x0700u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] =
        (SDX55_MHI_STATE_READY << SDX55_MHI_STATUS_STATE_SHIFT) | SDX55_MHI_STATUS_READY_MASK;
    hw->bar0[(0x0200u + SDX55_BHI_EXECENV_OFF) / 4u] = SDX55_MHI_EE_PBL;

    struct sdx55_mhi_modem dev;
    hw->dev = &dev;
    struct sdx55_bus_ops bus = {
        hw, mock_bar0_rd32, mock_bar0_wr32, mock_dma_alloc, mock_dma_free, mock_delay_ms, NULL,
    };

    assert(sdx55_mhi_init(&dev, &bus, SDX55_DEFAULT_MHI_BASE) == SDX55_OK);
    assert(dev.mhi_base == 0x0000u);
    assert(dev.bhi_base == 0x0200u);
    assert(dev.bhie_base == 0x0280u);
    assert(dev.chdb_base == 0x0300u);
    assert(dev.erdb_base == 0x0700u);
    assert(dev.mhi_ver == 0x01000000u);
    assert(dev.exec_env == SDX55_MHI_EE_PBL);
    assert(dev.mhi_state == SDX55_MHI_STATE_READY);

    // Normal READY state -> power_up must NOT issue MHICTRL.RESET and MUST assert DEV_WAKE on M0.
    assert(sdx55_mhi_power_up(&dev) == SDX55_OK);
    assert(hw->reset_writes == 0u);
    assert(dev.mhi_state == SDX55_MHI_STATE_M0);
    assert(hw->dev_wake_writes == 1u);

    // Verify MHICFG cleared NHWER to 0, preserved NHWCH/NCH, and wrote NER=9.
    uint32_t mhicfg = hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CFG_OFF) / 4u];
    assert((mhicfg >> 24) == 2u); /* NHWER = 2 (ER7..ER8 are IPA HW event rings) */
    assert((mhicfg & 0x0000FF00u) == 0x00001000u);
    assert(((mhicfg >> 16) & 0xFFu) == SDX55_MHI_NUM_EVENT_RINGS);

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
    // Verify OUTBOUND ch 2 gets 32 KiB TX buffers (TRE dword0[15:0] safe) and INBOUND ch 3 gets 4 KiB RX buffers.
    assert(dev.chan_rings[SDX55_MHI_CHAN_SAHARA_OUT].pkt_bufs[0].size == 32768u);
    assert(dev.chan_rings[SDX55_MHI_CHAN_SAHARA_IN].pkt_bufs[0].size == 4096u);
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
    dev.sahara.mode = SDX55_SAHARA_MODE_COMMAND;
    assert(sdx55_sahara_handle_rx(&dev, sahara_rx, 8u, test_get_sahara_image, NULL,
                                  sahara_tx, sizeof(sahara_tx), &tx_len) == SDX55_OK);
    assert(dev.sahara.cmd_ready == 1 && tx_len == 12u);
    assert(sahara_tx[0] == SDX55_SAHARA_CMD_SWITCH_MODE && sahara_tx[1] == 0u);
    assert(sahara_tx[8] == SDX55_SAHARA_MODE_IMAGE_TX_PEND && sahara_tx[9] == 0u);

    wr_le32_test(sahara_rx + 0u, SDX55_SAHARA_CMD_RESET);
    wr_le32_test(sahara_rx + 4u, 8u);
    assert(sdx55_sahara_handle_rx(&dev, sahara_rx, 8u, test_get_sahara_image, NULL,
                                  sahara_tx, sizeof(sahara_tx), &tx_len) == SDX55_OK);
    assert(tx_len == 8u && dev.sahara.reset_done == 1);

    // IPCR chan 20/21 + unsolicited MHI_STATE(M1) on ER0 before START_CHAN + QRTR service discovery (WDS/DMS/NAS/UIM/WMS/RMTFS).
    assert(sdx55_mhi_setup_ipcr_rings(&dev) == SDX55_OK);
    {
        unsigned wakes_before = hw->dev_wake_writes;
        struct sdx55_mhi_ring *er0 = &dev.ev_rings[0];
        struct sdx55_mhi_tre *ev0 = (struct sdx55_mhi_tre *)er0->ring_buf.cpu;
        ev0[er0->rp_idx].dword0 = ((uint32_t)SDX55_MHI_STATE_M1 << 24);
        ev0[er0->rp_idx].dword1 = (SDX55_MHI_TRE_TYPE_STATE_CHG << SDX55_MHI_TRE_TYPE_SHIFT);
        assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IPCR_OUT) == SDX55_OK);
        assert(hw->dev_wake_writes == wakes_before + 1u);
        assert(dev.last_cmd_chan == SDX55_MHI_CHAN_IPCR_OUT && dev.last_cmd_cc == SDX55_MHI_EV_CC_SUCCESS);
    }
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

    const uint32_t svcs[6] = {
        SDX55_QMI_SVC_WDS, SDX55_QMI_SVC_DMS, SDX55_QMI_SVC_NAS,
        SDX55_QMI_SVC_UIM, SDX55_QMI_SVC_WMS, SDX55_QMI_SVC_RMTFS
    };
    for (unsigned i = 0u; i < 6u; ++i) {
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
    assert((dev.discovered_svc_mask & SDX55_SVC_SMS_READY_MASK) == SDX55_SVC_SMS_READY_MASK);
    assert((dev.discovered_svc_mask & SDX55_SVC_BIT_RMTFS) != 0u);

    // IP_HW0 chan 100/101 + QMAPv4 checksum trailer test.
    assert(sdx55_mhi_setup_ip_hw0_rings(&dev) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IP_HW0_OUT) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IP_HW0_IN) == SDX55_OK);

    // EFS chan 10/11 (OUT=ER5, IN=ER6).
    assert(sdx55_mhi_setup_efs_rings(&dev) == SDX55_OK);
    assert(dev.chan_rings[SDX55_MHI_CHAN_EFS_OUT].configured == 1);
    assert(dev.chan_rings[SDX55_MHI_CHAN_EFS_OUT].er_index == 5u);
    assert(dev.chan_rings[SDX55_MHI_CHAN_EFS_IN].configured == 1);
    assert(dev.chan_rings[SDX55_MHI_CHAN_EFS_IN].er_index == 6u);

    // DUN chan 32/33 (OUT=ER3, IN=ER1).
    assert(sdx55_mhi_setup_dun_rings(&dev) == SDX55_OK);
    assert(dev.chan_rings[SDX55_MHI_CHAN_DUN_OUT].configured == 1);
    assert(dev.chan_rings[SDX55_MHI_CHAN_DUN_OUT].er_index == 3u);
    assert(dev.chan_rings[SDX55_MHI_CHAN_DUN_IN].configured == 1);
    assert(dev.chan_rings[SDX55_MHI_CHAN_DUN_IN].er_index == 1u);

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

// --- RAM-backed Read-Only-Safe RMTFS Tests ---

static uint16_t rd_le16_test(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32_test(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static size_t build_qmi_req(uint8_t *buf, uint16_t txn, uint16_t msg, const uint8_t *tlvs, uint16_t tlv_len) {
    buf[0] = 0x00u; // REQ
    wr_le16_test(buf + 1u, txn);
    wr_le16_test(buf + 3u, msg);
    wr_le16_test(buf + 5u, tlv_len);
    if (tlv_len > 0u && tlvs) memcpy(buf + 7u, tlvs, tlv_len);
    return 7u + (size_t)tlv_len;
}

static void test_rmtfs_ram_backed_and_fsg_readonly(void) {
    uint8_t shared[4096];
    uint8_t fs1_ram[2048], fsg_ram[2048];
    uint8_t fsg_seed[512];
    memset(shared, 0, sizeof(shared));
    memset(fsg_seed, 0xA5, sizeof(fsg_seed));

    struct sdx55_rmtfs rmtfs;
    assert(sdx55_rmtfs_init(&rmtfs, shared, 0xA1050000ULL, sizeof(shared)) == 0);
    assert(sdx55_rmtfs_attach_part(&rmtfs, SDX55_RMTFS_PART_FS1, fs1_ram, sizeof(fs1_ram), NULL, 0u, 0) == 0);
    // Pass read_only=0 for FSG to prove FSG is ALWAYS forced read_only=1.
    assert(sdx55_rmtfs_attach_part(&rmtfs, SDX55_RMTFS_PART_FSG, fsg_ram, sizeof(fsg_ram), fsg_seed, sizeof(fsg_seed), 0) == 0);
    assert(rmtfs.parts[SDX55_RMTFS_PART_FSG].read_only == 1);

    uint8_t req[256], resp[256], tlvs[128];
    size_t req_len = 0, resp_len = 0;

    // 1. OPEN /boot/modem_fs1
    const char *p_fs1 = "/boot/modem_fs1";
    tlvs[0] = 0x01u; wr_le16_test(tlvs + 1u, (uint16_t)strlen(p_fs1));
    memcpy(tlvs + 3u, p_fs1, strlen(p_fs1));
    req_len = build_qmi_req(req, 1u, SDX55_RMTFS_MSG_OPEN, tlvs, (uint16_t)(3u + strlen(p_fs1)));
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    assert(resp[0] == 0x02u && rd_le16_test(resp + 3u) == SDX55_RMTFS_MSG_OPEN);
    assert(rd_le16_test(resp + 10u) == SDX55_QMI_RESULT_SUCCESS);
    uint32_t fs1_cid = rd_le32_test(resp + 17u);
    assert(fs1_cid == 1u);

    // 2. OPEN /boot/modem_fsg
    const char *p_fsg = "/boot/modem_fsg";
    tlvs[0] = 0x01u; wr_le16_test(tlvs + 1u, (uint16_t)strlen(p_fsg));
    memcpy(tlvs + 3u, p_fsg, strlen(p_fsg));
    req_len = build_qmi_req(req, 2u, SDX55_RMTFS_MSG_OPEN, tlvs, (uint16_t)(3u + strlen(p_fsg)));
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    uint32_t fsg_cid = rd_le32_test(resp + 17u);
    assert(fsg_cid == 3u);

    // 3. ALLOC_BUFF
    size_t tp = 0;
    tlvs[tp++] = 0x01u; wr_le16_test(tlvs + tp, 4u); tp += 2u; wr_le32_test(tlvs + tp, fs1_cid); tp += 4u;
    tlvs[tp++] = 0x02u; wr_le16_test(tlvs + tp, 4u); tp += 2u; wr_le32_test(tlvs + tp, 2048u); tp += 4u;
    req_len = build_qmi_req(req, 3u, SDX55_RMTFS_MSG_ALLOC_BUFF, tlvs, (uint16_t)tp);
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    assert(rd_le16_test(resp + 10u) == SDX55_QMI_RESULT_SUCCESS);
    uint64_t alloc_iova = (uint64_t)rd_le32_test(resp + 17u) | ((uint64_t)rd_le32_test(resp + 21u) << 32);
    assert(alloc_iova == 0xA1050000ULL);

    // 4. RW_IOVEC READ sector 0 of FSG -> shared[0..511] must become 0xA5.
    tp = 0;
    tlvs[tp++] = 0x01u; wr_le16_test(tlvs + tp, 4u); tp += 2u; wr_le32_test(tlvs + tp, fsg_cid); tp += 4u;
    tlvs[tp++] = 0x02u; wr_le16_test(tlvs + tp, 1u); tp += 2u; tlvs[tp++] = SDX55_RMTFS_DIR_READ;
    tlvs[tp++] = 0x03u; wr_le16_test(tlvs + tp, 13u); tp += 2u;
    tlvs[tp++] = 1u; // count
    wr_le32_test(tlvs + tp, 0u); tp += 4u; // sector 0
    wr_le32_test(tlvs + tp, 0u); tp += 4u; // buf_off 0
    wr_le32_test(tlvs + tp, 1u); tp += 4u; // 1 sector
    req_len = build_qmi_req(req, 4u, SDX55_RMTFS_MSG_RW_IOVEC, tlvs, (uint16_t)tp);
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    assert(rd_le16_test(resp + 10u) == SDX55_QMI_RESULT_SUCCESS);
    assert(shared[0] == 0xA5u && shared[511] == 0xA5u);

    // 5. RW_IOVEC WRITE to FSG -> MUST fail with ACCESS_DENIED and leave fsg_ram untouched!
    memset(shared, 0x5Au, 512u);
    tlvs[10] = SDX55_RMTFS_DIR_WRITE;
    req_len = build_qmi_req(req, 5u, SDX55_RMTFS_MSG_RW_IOVEC, tlvs, (uint16_t)tp);
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    assert(rd_le16_test(resp + 10u) == SDX55_QMI_RESULT_FAILURE);
    assert(rd_le16_test(resp + 12u) == SDX55_QMI_ERR_ACCESS_DENIED);
    assert(fsg_ram[0] == 0xA5u && rmtfs.parts[SDX55_RMTFS_PART_FSG].denied_writes == 1u);

    // 6. RW_IOVEC WRITE to FS1 (RAM-only overlay) + readback verification.
    wr_le32_test(tlvs + 3u, fs1_cid);
    req_len = build_qmi_req(req, 6u, SDX55_RMTFS_MSG_RW_IOVEC, tlvs, (uint16_t)tp);
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    assert(rd_le16_test(resp + 10u) == SDX55_QMI_RESULT_SUCCESS);
    assert(fs1_ram[0] == 0x5Au && fs1_ram[511] == 0x5Au);

    // 7. Out-of-bounds sector rejection (sector 99 > 4 sectors).
    wr_le32_test(tlvs + 15u, 99u);
    req_len = build_qmi_req(req, 7u, SDX55_RMTFS_MSG_RW_IOVEC, tlvs, (uint16_t)tp);
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    assert(rd_le16_test(resp + 10u) == SDX55_QMI_RESULT_FAILURE);

    // 8. GET_DEV_ERROR, FORCE_SYNC (in-RAM no-op), CLOSE.
    tp = 0;
    tlvs[tp++] = 0x01u; wr_le16_test(tlvs + tp, 4u); tp += 2u; wr_le32_test(tlvs + tp, fs1_cid); tp += 4u;
    req_len = build_qmi_req(req, 8u, SDX55_RMTFS_MSG_GET_DEV_ERROR, tlvs, (uint16_t)tp);
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    assert(rd_le16_test(resp + 10u) == SDX55_QMI_RESULT_SUCCESS && resp[17] == 0u);

    req_len = build_qmi_req(req, 9u, SDX55_RMTFS_MSG_FORCE_SYNC, NULL, 0u);
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    assert(rd_le16_test(resp + 10u) == SDX55_QMI_RESULT_SUCCESS && rmtfs.sync_count == 1u);

    req_len = build_qmi_req(req, 10u, SDX55_RMTFS_MSG_CLOSE, tlvs, (uint16_t)tp);
    assert(sdx55_rmtfs_handle_qmi(&rmtfs, req, req_len, resp, sizeof(resp), &resp_len) == 0);
    assert(rd_le16_test(resp + 10u) == SDX55_QMI_RESULT_SUCCESS && rmtfs.parts[SDX55_RMTFS_PART_FS1].open == 0);
    assert(rmtfs.open_cnt == 2u && rmtfs.alloc_cnt == 1u &&
           rmtfs.rw_read_cnt == 1u && rmtfs.rw_write_cnt == 1u &&
           rmtfs.dev_err_cnt == 1u && rmtfs.last_err == SDX55_QMI_ERR_ACCESS_DENIED);

    // 9. In-place seed (seed_data == ram_buf) must preserve seeded bytes and zero only tail.
    uint8_t inplace[1024];
    memset(inplace, 0x3Cu, 512u);
    memset(inplace + 512u, 0xEEu, 512u);
    assert(sdx55_rmtfs_attach_part(&rmtfs, SDX55_RMTFS_PART_FS2, inplace, sizeof(inplace), inplace, 512u, 0) == 0);
    assert(inplace[0] == 0x3Cu && inplace[511] == 0x3Cu && inplace[512] == 0x00u && inplace[1023] == 0x00u);
}

// --- Phase 2B Tests: BHI status/sync/EE poll, Chunked Sahara READ_DATA_64, SBL->AMSS re-entry, QRTR confirm_rx->RESUME_TX ---

struct mock_bhi_phase2b_hw {
    uint32_t bar0[MOCK_BAR0_SIZE / 4u];
    struct sdx55_mhi_modem *dev;
    unsigned dma_sync_calls;
    int synced_before_txdb;
    int status_cleared_before_txdb;
    int fail_bhi;
    unsigned ee_polls_left;
    uint32_t target_ee;
    unsigned reset_writes;
};

static uint32_t p2b_bar0_rd32(void *ctx, uint32_t off) {
    struct mock_bhi_phase2b_hw *hw = (struct mock_bhi_phase2b_hw *)ctx;
    if (off >= MOCK_BAR0_SIZE) return 0xFFFFFFFFu;
    if (off == 0x0200u + SDX55_BHI_EXECENV_OFF && hw->ee_polls_left > 0u) {
        hw->ee_polls_left--;
        if (hw->ee_polls_left == 0u) {
            hw->bar0[off / 4u] = hw->target_ee;
        }
    }
    return hw->bar0[off / 4u];
}

static void p2b_bar0_wr32(void *ctx, uint32_t off, uint32_t val) {
    struct mock_bhi_phase2b_hw *hw = (struct mock_bhi_phase2b_hw *)ctx;
    if (off >= MOCK_BAR0_SIZE) return;
    hw->bar0[off / 4u] = val;

    if (off == 0x0200u + SDX55_BHI_STATUS_OFF && val == 0u) {
        hw->status_cleared_before_txdb = 1;
    }
    if (off == 0x0200u + SDX55_BHI_IMGTXDB_OFF && val == 1u) {
        if (hw->dma_sync_calls > 0u) hw->synced_before_txdb = 1;
        if (hw->fail_bhi) {
            hw->bar0[(0x0200u + SDX55_BHI_ERRCODE_OFF) / 4u] = 0xDEADC0DEu;
            hw->bar0[(0x0200u + SDX55_BHI_STATUS_OFF) / 4u] = SDX55_BHI_STATUS_ERROR;
        } else {
            hw->bar0[(0x0200u + SDX55_BHI_STATUS_OFF) / 4u] = SDX55_BHI_STATUS_SUCCESS;
        }
    }
    if (off == SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CTRL_OFF) {
        if (val & SDX55_MHI_CTRL_RESET_MASK) {
            hw->reset_writes++;
            hw->bar0[off / 4u] &= ~SDX55_MHI_CTRL_RESET_MASK;
            hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] = SDX55_MHI_STATUS_READY_MASK;
        } else if (((val & SDX55_MHI_CTRL_STATE_MASK) >> SDX55_MHI_CTRL_STATE_SHIFT) == SDX55_MHI_STATE_M0) {
            hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] =
                (SDX55_MHI_STATE_M0 << SDX55_MHI_STATUS_STATE_SHIFT) | SDX55_MHI_STATUS_READY_MASK;
        }
    }
    if (hw->dev && off == SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CRDB_LOWER_OFF) {
        struct sdx55_mhi_ring *er0 = &hw->dev->ev_rings[0];
        struct sdx55_mhi_tre *ev = (struct sdx55_mhi_tre *)er0->ring_buf.cpu;
        size_t slot = er0->rp_idx;
        ev[slot].dword0 = (SDX55_MHI_EV_CC_SUCCESS << 24);
        ev[slot].dword1 = (SDX55_MHI_TRE_TYPE_CMD_COMP << SDX55_MHI_TRE_TYPE_SHIFT);
    }
}

static void p2b_dma_sync(void *ctx, void *addr, size_t len) {
    struct mock_bhi_phase2b_hw *hw = (struct mock_bhi_phase2b_hw *)ctx;
    if (addr && len > 0u) hw->dma_sync_calls++;
}

static void test_bhi_status_clear_sync_and_ee_poll(void) {
    struct mock_bhi_phase2b_hw *hw = (struct mock_bhi_phase2b_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_VER_OFF) / 4u] = 0x01000000u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_BHI_OFFSET_REG) / 4u] = 0x0200u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CHDBOFF_OFF) / 4u] = 0x0300u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_ERDBOFF_OFF) / 4u] = 0x0700u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] =
        (SDX55_MHI_STATE_READY << SDX55_MHI_STATUS_STATE_SHIFT) | SDX55_MHI_STATUS_READY_MASK;
    hw->bar0[(0x0200u + SDX55_BHI_EXECENV_OFF) / 4u] = SDX55_MHI_EE_PBL;
    // Pre-populate stale BHI_STATUS_SUCCESS to verify host clears it to 0 before IMGTXDB.
    hw->bar0[(0x0200u + SDX55_BHI_STATUS_OFF) / 4u] = SDX55_BHI_STATUS_SUCCESS;
    hw->ee_polls_left = 4u;
    hw->target_ee = SDX55_MHI_EE_SBL;

    struct sdx55_mhi_modem dev;
    hw->dev = &dev;
    struct sdx55_bus_ops bus = {
        hw, p2b_bar0_rd32, p2b_bar0_wr32, mock_dma_alloc, mock_dma_free, mock_delay_ms, p2b_dma_sync,
    };
    assert(sdx55_mhi_init(&dev, &bus, SDX55_DEFAULT_MHI_BASE) == SDX55_OK);
    assert(dev.exec_env == SDX55_MHI_EE_PBL);

    assert(sdx55_bhi_load_image(&dev, k_fake_sbl_img, sizeof(k_fake_sbl_img)) == SDX55_OK);
    assert(hw->synced_before_txdb == 1);
    assert(hw->status_cleared_before_txdb == 1);
    assert(dev.exec_env == SDX55_MHI_EE_SBL);
    assert(hw->ee_polls_left == 0u);

    // Verify BHI_STATUS_ERROR captures BHI_ERRCODE and returns SDX55_ERR_IO.
    hw->fail_bhi = 1;
    assert(sdx55_bhi_load_image(&dev, k_fake_sbl_img, sizeof(k_fake_sbl_img)) == SDX55_ERR_IO);
    assert(dev.last_bhi_errcode == 0xDEADC0DEu);

    sdx55_mhi_deinit(&dev);
    free(hw);
}

struct sahara_stream_capture {
    uint8_t *assembled;
    size_t cap;
    size_t total_len;
    unsigned chunk_count;
    size_t chunk_lens[8];
};

static int test_sahara_stream_read(void *ctx, uint32_t image_id, uint64_t offset, void *buf, size_t len) {
    (void)ctx;
    if (image_id != 31u) return SDX55_ERR_IO;
    uint8_t *dst = (uint8_t *)buf;
    for (size_t i = 0u; i < len; ++i) {
        dst[i] = (uint8_t)(((offset + i) * 131u + 17u) & 0xFFu);
    }
    return SDX55_OK;
}

static int test_sahara_stream_send(void *ctx, const void *buf, size_t len) {
    struct sahara_stream_capture *cap = (struct sahara_stream_capture *)ctx;
    assert(cap->total_len + len <= cap->cap);
    memcpy(cap->assembled + cap->total_len, buf, len);
    cap->total_len += len;
    if (cap->chunk_count < 8u) {
        cap->chunk_lens[cap->chunk_count] = len;
    }
    cap->chunk_count++;
    return SDX55_OK;
}

static void wr_le64_test(uint8_t *p, uint64_t v) {
    wr_le32_test(p + 0u, (uint32_t)(v & 0xFFFFFFFFu));
    wr_le32_test(p + 4u, (uint32_t)(v >> 32));
}

static void test_sahara_chunked_read64_and_amss_reentry(void) {
    struct mock_bhi_phase2b_hw *hw = (struct mock_bhi_phase2b_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_VER_OFF) / 4u] = 0x01000000u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_BHI_OFFSET_REG) / 4u] = 0x0200u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CHDBOFF_OFF) / 4u] = 0x0300u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_ERDBOFF_OFF) / 4u] = 0x0700u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] =
        (SDX55_MHI_STATE_READY << SDX55_MHI_STATUS_STATE_SHIFT) | SDX55_MHI_STATUS_READY_MASK;
    hw->bar0[(0x0200u + SDX55_BHI_EXECENV_OFF) / 4u] = SDX55_MHI_EE_SBL;

    struct sdx55_mhi_modem dev;
    hw->dev = &dev;
    struct sdx55_bus_ops bus = {
        hw, p2b_bar0_rd32, p2b_bar0_wr32, mock_dma_alloc, mock_dma_free, mock_delay_ms, p2b_dma_sync,
    };
    assert(sdx55_mhi_init(&dev, &bus, SDX55_DEFAULT_MHI_BASE) == SDX55_OK);
    assert(sdx55_mhi_power_up(&dev) == SDX55_OK);
    assert(sdx55_mhi_setup_sahara_rings(&dev) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_SAHARA_OUT) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_SAHARA_IN) == SDX55_OK);

    // Stream READ_DATA_64 of 150,000 bytes (offset 1024) with tx_cap = 65536u -> 3 chunks (65536, 65536, 18928).
    const uint64_t req_off = 1024u;
    const uint64_t req_len = 150000u;
    uint8_t rx_pkt[32];
    wr_le32_test(rx_pkt + 0u, SDX55_SAHARA_CMD_READ_DATA_64);
    wr_le32_test(rx_pkt + 4u, 32u);
    wr_le64_test(rx_pkt + 8u, 31u); // qdsp6sw.mbn
    wr_le64_test(rx_pkt + 16u, req_off);
    wr_le64_test(rx_pkt + 24u, req_len);

    uint8_t *scratch = (uint8_t *)malloc(65536u);
    uint8_t *assembled = (uint8_t *)malloc((size_t)req_len);
    assert(scratch != NULL && assembled != NULL);
    struct sahara_stream_capture cap;
    memset(&cap, 0, sizeof(cap));
    cap.assembled = assembled;
    cap.cap = (size_t)req_len;

    assert(sdx55_sahara_handle_rx_stream(&dev, rx_pkt, sizeof(rx_pkt),
                                         test_sahara_stream_read, NULL,
                                         test_sahara_stream_send, &cap,
                                         scratch, 65536u) == SDX55_OK);
    assert(cap.chunk_count == 3u);
    assert(cap.chunk_lens[0] == 65536u && cap.chunk_lens[1] == 65536u && cap.chunk_lens[2] == 18928u);
    assert(cap.total_len == (size_t)req_len);
    assert(dev.sahara.bytes_sent == req_len);
    assert(dev.sahara.req_image_count == 1u && dev.sahara.req_image_ids[0] == 31u);
    for (size_t i = 0u; i < (size_t)req_len; ++i) {
        uint8_t expect = (uint8_t)(((req_off + i) * 131u + 17u) & 0xFFu);
        assert(assembled[i] == expect);
    }

    // SAHARA_MODE_IMAGE_TX_PENDING = 0 keeps image_done=0; COMPLETE = 1 sets image_done=1.
    uint8_t done_resp[12];
    wr_le32_test(done_resp + 0u, SDX55_SAHARA_CMD_DONE_RESP);
    wr_le32_test(done_resp + 4u, 12u);
    wr_le32_test(done_resp + 8u, 0u);
    assert(sdx55_sahara_handle_rx_stream(&dev, done_resp, sizeof(done_resp),
                                         test_sahara_stream_read, NULL,
                                         test_sahara_stream_send, &cap,
                                         scratch, 65536u) == SDX55_OK);
    assert(dev.sahara.image_done == 0 && dev.sahara.images_completed == 1u);

    wr_le32_test(done_resp + 8u, 1u);
    assert(sdx55_sahara_handle_rx_stream(&dev, done_resp, sizeof(done_resp),
                                         test_sahara_stream_read, NULL,
                                         test_sahara_stream_send, &cap,
                                         scratch, 65536u) == SDX55_OK);
    assert(dev.sahara.image_done == 1 && dev.sahara.images_completed == 2u);

    free(assembled);
    free(scratch);

    // SBL -> AMSS MHI re-entry: simulate AMSS boot with fresh READY state & updated doorbell offsets.
    hw->ee_polls_left = 3u;
    hw->target_ee = SDX55_MHI_EE_AMSS;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CHDBOFF_OFF) / 4u] = 0x0400u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_ERDBOFF_OFF) / 4u] = 0x0800u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] =
        (SDX55_MHI_STATE_READY << SDX55_MHI_STATUS_STATE_SHIFT) | SDX55_MHI_STATUS_READY_MASK;

    assert(sdx55_mhi_reenter_amss(&dev, 50u) == SDX55_OK);
    assert(dev.exec_env == SDX55_MHI_EE_AMSS);
    assert(dev.mhi_state == SDX55_MHI_STATE_M0);
    assert(hw->reset_writes == 0u);
    assert(dev.chdb_base == 0x0400u && dev.erdb_base == 0x0800u);
    // Sahara rings were cleanly torn down during AMSS re-entry; IPCR rings start cleanly.
    assert(dev.chan_rings[SDX55_MHI_CHAN_SAHARA_OUT].configured == 0);
    assert(dev.chan_rings[SDX55_MHI_CHAN_SAHARA_IN].configured == 0);
    assert(sdx55_mhi_setup_ipcr_rings(&dev) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IPCR_OUT) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_IPCR_IN) == SDX55_OK);

    sdx55_mhi_deinit(&dev);
    free(hw);
}

static void test_qrtr_confirm_rx_and_resume_tx(void) {
    uint8_t raw[64];
    size_t raw_len = 0u;
    const uint8_t body[4] = { 0x11u, 0x22u, 0x33u, 0x44u };
    assert(sdx55_qrtr_encode(raw, sizeof(raw), &raw_len, SDX55_QRTR_TYPE_DATA,
                             0u, 0x100u, 1u, 0x4001u, body, sizeof(body)) == SDX55_OK);
    // Set confirm_rx = 1 at QRTR header offset +16.
    wr_le32_test(raw + 16u, 1u);

    struct sdx55_qrtr_pkt pkt;
    assert(sdx55_qrtr_decode(raw, raw_len, &pkt) == SDX55_OK);
    assert(pkt.type == SDX55_QRTR_TYPE_DATA);
    assert(pkt.src_node == 0u && pkt.src_port == 0x100u);
    assert(pkt.dst_node == 1u && pkt.dst_port == 0x4001u);
    assert(pkt.confirm_rx == 1u);

    // Encode RESUME_TX (7) response targeting pkt.src_node for flow (pkt.dst_node, pkt.dst_port).
    uint8_t rtx[64];
    size_t rtx_len = 0u;
    assert(sdx55_qrtr_encode_resume_tx(rtx, sizeof(rtx), &rtx_len,
                                       1u, pkt.src_node, pkt.dst_node, pkt.dst_port) == SDX55_OK);
    struct sdx55_qrtr_pkt rtx_pkt;
    assert(sdx55_qrtr_decode(rtx, rtx_len, &rtx_pkt) == SDX55_OK);
    assert(rtx_pkt.type == SDX55_QRTR_TYPE_RESUME_TX);
    assert(rtx_pkt.src_node == 1u && rtx_pkt.src_port == SDX55_QRTR_PORT_CTRL);
    assert(rtx_pkt.dst_node == 0u && rtx_pkt.dst_port == SDX55_QRTR_PORT_CTRL);
    assert(rtx_pkt.confirm_rx == 0u);
    assert(rtx_pkt.payload_len == SDX55_QRTR_CTRL_PKT_SIZE);
    assert(rd_le32_test(rtx_pkt.payload + 0u) == SDX55_QRTR_TYPE_RESUME_TX);
    assert(rd_le32_test(rtx_pkt.payload + 4u) == 1u);
    assert(rd_le32_test(rtx_pkt.payload + 8u) == 0x4001u);

    // QRTR v2 (version=3, 16-byte header) round-trip matching real SDX55M AMSS IPCR wire header 0x02030014.
    uint8_t v2_buf[64];
    size_t v2_len = 0u;
    uint8_t v2_ctrl[SDX55_QRTR_CTRL_PKT_SIZE];
    memset(v2_ctrl, 0, sizeof(v2_ctrl));
    wr_le32_test(v2_ctrl + 0u, SDX55_QRTR_TYPE_HELLO);
    assert(sdx55_qrtr_encode_v2(v2_buf, sizeof(v2_buf), &v2_len,
                                SDX55_QRTR_TYPE_HELLO,
                                1u, SDX55_QRTR_PORT_CTRL,
                                0xFFFFFFFFu, SDX55_QRTR_PORT_CTRL,
                                v2_ctrl, SDX55_QRTR_CTRL_PKT_SIZE) == SDX55_OK);
    assert(v2_len == 36u);
    assert(v2_buf[0] == 3u && v2_buf[1] == SDX55_QRTR_TYPE_HELLO);
    assert(rd_le32_test(v2_buf + 4u) == SDX55_QRTR_CTRL_PKT_SIZE);
    struct sdx55_qrtr_pkt v2_pkt;
    assert(sdx55_qrtr_decode(v2_buf, v2_len, &v2_pkt) == SDX55_OK);
    assert(v2_pkt.type == SDX55_QRTR_TYPE_HELLO);
    assert(v2_pkt.src_node == 1u && v2_pkt.src_port == SDX55_QRTR_PORT_CTRL);
    assert(v2_pkt.dst_node == 0xFFFFFFFFu && v2_pkt.dst_port == SDX55_QRTR_PORT_CTRL);
    assert(v2_pkt.payload_len == SDX55_QRTR_CTRL_PKT_SIZE);
}

static void test_mhi_pbl_deadbeef_sanitization(void) {
    struct mock_bhi_phase2b_hw *hw = (struct mock_bhi_phase2b_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    // Simulate SDX55M PBL returning 0xDEADBEEF for uninitialized MHI header registers.
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_VER_OFF) / 4u] = 0xDEADBEEFu;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_BHI_OFFSET_REG) / 4u] = 0xDEADBEEFu;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_BHIE_OFFSET_REG) / 4u] = 0xDEADBEEFu;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CHDBOFF_OFF) / 4u] = 0xDEADBEEFu;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_ERDBOFF_OFF) / 4u] = 0xDEADBEEFu;

    struct sdx55_mhi_modem dev;
    hw->dev = &dev;
    struct sdx55_bus_ops bus = {
        hw, p2b_bar0_rd32, p2b_bar0_wr32, mock_dma_alloc, mock_dma_free, mock_delay_ms, p2b_dma_sync,
    };
    assert(sdx55_mhi_init(&dev, &bus, SDX55_DEFAULT_MHI_BASE) == SDX55_OK);
    assert(dev.mhi_ver == 0xDEADBEEFu);
    assert(dev.bhi_base == 0u);
    assert(dev.bhie_base == 0u);
    assert(dev.chdb_base == 0x0300u);
    assert(dev.erdb_base == 0x0500u);
    sdx55_mhi_deinit(&dev);
    free(hw);
}

struct mock_spmi_pon {
    uint8_t regs[256];
    uint8_t wr_reg[16];
    uint8_t wr_val[16];
    unsigned wr_cnt;
    unsigned delay_cnt;
};

static int mock_spmi_read8(void *ctx, uint8_t reg, uint8_t *out) {
    struct mock_spmi_pon *p = (struct mock_spmi_pon *)ctx;
    *out = p->regs[reg];
    return 0;
}

static int mock_spmi_write8(void *ctx, uint8_t reg, uint8_t val) {
    struct mock_spmi_pon *p = (struct mock_spmi_pon *)ctx;
    p->regs[reg] = val;
    if (p->wr_cnt < 16u) {
        p->wr_reg[p->wr_cnt] = reg;
        p->wr_val[p->wr_cnt] = val;
    }
    p->wr_cnt++;
    return 0;
}

static void mock_spmi_delay_us(void *ctx, unsigned us) {
    struct mock_spmi_pon *p = (struct mock_spmi_pon *)ctx;
    assert(us >= 350u);
    p->delay_cnt++;
}

static int g_mock_reset_calls = 0;
static int g_mock_reset_hard = -1;
static int mock_modem_reset_cb(void *ctx, int hard_reset) {
    (void)ctx;
    g_mock_reset_calls++;
    g_mock_reset_hard = hard_reset;
    return SM8250_PCIE2_OK;
}

static void test_pmx55_pon_reset_and_safety(void) {
    struct mock_spmi_pon pon;
    memset(&pon, 0, sizeof(pon));
    pon.regs[SM8250_PMX55_PON_PERPH_TYPE_OFF] = SM8250_PMX55_PON_PERPH_TYPE;
    pon.regs[SM8250_PMX55_PON_PERPH_SUBTYPE_OFF] = SM8250_PMX55_PON_GEN2_PRI;
    struct sm8250_spmi_reg_ops sops = { &pon, mock_spmi_read8, mock_spmi_write8, mock_spmi_delay_us };

    // Safety invariant: MUST reject PM8150 (0x008) and any non-0x808 PPID without writing any register!
    assert(sm8250_pcie2_pmx55_pon_reset(0x008u, &sops, 0) == SM8250_PCIE2_ERR_PARAM);
    assert(sm8250_pcie2_pmx55_pon_reset(0x908u, &sops, 0) == SM8250_PCIE2_ERR_PARAM);
    assert(sm8250_pcie2_pmx55_pon_reset(0x800u, &sops, 0) == SM8250_PCIE2_ERR_PARAM);
    assert(pon.wr_cnt == 0u);

    // Must reject non-PON type/subtype without writing.
    pon.regs[SM8250_PMX55_PON_PERPH_TYPE_OFF] = 0x09u;
    assert(sm8250_pcie2_pmx55_pon_reset(SM8250_PMX55_PON_PPID, &sops, 0) == SM8250_PCIE2_ERR_NODEV);
    assert(pon.wr_cnt == 0u);
    pon.regs[SM8250_PMX55_PON_PERPH_TYPE_OFF] = SM8250_PMX55_PON_PERPH_TYPE;
    pon.regs[SM8250_PMX55_PON_PERPH_SUBTYPE_OFF] = 0x01u; // GEN1 rejected
    assert(sm8250_pcie2_pmx55_pon_reset(SM8250_PMX55_PON_PPID, &sops, 0) == SM8250_PCIE2_ERR_NODEV);
    assert(pon.wr_cnt == 0u);

    // Valid PMX55 GEN2 WARM_RESET (0x01): exact sequence 0x63=0 -> 0x62=0x01 -> 0x63=0x80 -> 0x64=0xA5.
    pon.regs[SM8250_PMX55_PON_PERPH_SUBTYPE_OFF] = SM8250_PMX55_PON_GEN2_PRI;
    assert(sm8250_pcie2_pmx55_pon_reset(SM8250_PMX55_PON_PPID, &sops, 0) == SM8250_PCIE2_OK);
    assert(pon.wr_cnt == 4u && pon.delay_cnt == 2u);
    assert(pon.wr_reg[0] == 0x63u && pon.wr_val[0] == 0x00u);
    assert(pon.wr_reg[1] == 0x62u && pon.wr_val[1] == 0x01u);
    assert(pon.wr_reg[2] == 0x63u && pon.wr_val[2] == 0x80u);
    assert(pon.wr_reg[3] == 0x64u && pon.wr_val[3] == 0xA5u);

    // Valid PMX55 GEN2 HARD_RESET (0x07).
    memset(&pon, 0, sizeof(pon));
    pon.regs[SM8250_PMX55_PON_PERPH_TYPE_OFF] = SM8250_PMX55_PON_PERPH_TYPE;
    pon.regs[SM8250_PMX55_PON_PERPH_SUBTYPE_OFF] = SM8250_PMX55_PON_GEN2_SEC;
    assert(sm8250_pcie2_pmx55_pon_reset(SM8250_PMX55_PON_PPID, &sops, 1) == SM8250_PCIE2_OK);
    assert(pon.wr_cnt == 4u);
    assert(pon.wr_reg[1] == 0x62u && pon.wr_val[1] == 0x07u);
    assert(pon.wr_reg[3] == 0x64u && pon.wr_val[3] == 0xA5u);

    // Verify mdm_power_on calls modem_reset(0) and succeeds immediately even when MDM2AP_STATUS == 0 (PBL).
    struct mock_pcie2_hw *hw = alloc_mock_pcie2();
    hw->gpio_levels[SM8250_MDM_GPIO_MDM2AP_STATUS] = 0;
    hw->gpio_levels[SM8250_MDM_GPIO_MDM2AP_ERRFATAL] = 0;
    struct sm8250_pcie2_modem pcie2;
    memset(&pcie2, 0, sizeof(pcie2));
    struct sm8250_pcie2_ops ops = {
        hw, mock_pcie2_rd32, mock_pcie2_wr32,
        mock_gpio_set, mock_gpio_get, NULL, NULL, mock_delay_us,
        mock_modem_reset_cb,
    };
    pcie2.ops = &ops;
    g_mock_reset_calls = 0;
    g_mock_reset_hard = -1;
    assert(sm8250_pcie2_mdm_power_on(&pcie2, 10u) == SM8250_PCIE2_OK);
    assert(g_mock_reset_calls == 1 && g_mock_reset_hard == 1);
    assert(pcie2.mdm_ready == 1);
    assert(hw->gpio_levels[SM8250_MDM_GPIO_AP2MDM_STATUS] == 1);
    assert(hw->gpio_levels[SM8250_PCIE2_GPIO_PERST] == 0);
    free(hw);
}

static void test_xo_lvl_arc_vote(void) {
    struct mock_pcie2_hw *hw = alloc_mock_pcie2();
    // Add 4th entry "xo.lvl" at 0x44000 to mock cmd-db.
    wr_le16_test(hw->cmd_db + 14u, 4u);
    uint8_t *ent = hw->cmd_db + 144u + 3u * 24u;
    memcpy(ent, "xo.lvl", 6u);
    wr_le32_test(ent + 16u, 0x44000u);

    struct sm8250_pcie2_modem pcie2;
    memset(&pcie2, 0, sizeof(pcie2));
    struct sm8250_pcie2_ops ops = {
        hw, mock_pcie2_rd32, mock_pcie2_wr32, NULL, NULL, NULL, NULL, mock_delay_us, NULL,
    };
    pcie2.ops = &ops;
    assert(sm8250_pcie2_power_rails_enable(&pcie2, hw->cmd_db, sizeof(hw->cmd_db), 1) == SM8250_PCIE2_OK);
    assert(hw->vrm_votes == 4u);
    assert(hw->vote_cmd_en[3] == 1u && hw->vote_cmd0_addr[3] == 0x44000u && hw->vote_cmd0_data[3] == 3u);
    free(hw);
}

static void test_mhi_reenter_amss_preserves_m0(void) {
    struct mock_bhi_phase2b_hw *hw = (struct mock_bhi_phase2b_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_VER_OFF) / 4u] = 0x01000000u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_BHI_OFFSET_REG) / 4u] = 0x0200u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CHDBOFF_OFF) / 4u] = 0x0300u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_ERDBOFF_OFF) / 4u] = 0x0700u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] =
        (SDX55_MHI_STATE_READY << SDX55_MHI_STATUS_STATE_SHIFT) | SDX55_MHI_STATUS_READY_MASK;
    hw->bar0[(0x0200u + SDX55_BHI_EXECENV_OFF) / 4u] = SDX55_MHI_EE_SBL;

    struct sdx55_mhi_modem dev;
    hw->dev = &dev;
    struct sdx55_bus_ops bus = {
        hw, p2b_bar0_rd32, p2b_bar0_wr32, mock_dma_alloc, mock_dma_free, mock_delay_ms, p2b_dma_sync,
    };
    assert(sdx55_mhi_init(&dev, &bus, SDX55_DEFAULT_MHI_BASE) == SDX55_OK);
    assert(sdx55_mhi_power_up(&dev) == SDX55_OK);
    assert(sdx55_mhi_setup_sahara_rings(&dev) == SDX55_OK);
    assert(sdx55_mhi_start_channel(&dev, SDX55_MHI_CHAN_SAHARA_OUT) == SDX55_OK);

    // Simulate ER0 EE_CHG(AMSS) while MHI remains in live M0 with SYSERR=0.
    struct sdx55_mhi_ring *er0 = &dev.ev_rings[0];
    struct sdx55_mhi_tre *ev0 = (struct sdx55_mhi_tre *)er0->ring_buf.cpu;
    ev0[er0->rp_idx].dword0 = ((uint32_t)SDX55_MHI_EE_AMSS << 24);
    ev0[er0->rp_idx].dword1 = (SDX55_MHI_TRE_TYPE_EE_CHG << SDX55_MHI_TRE_TYPE_SHIFT);
    hw->bar0[(0x0200u + SDX55_BHI_EXECENV_OFF) / 4u] = SDX55_MHI_EE_AMSS;

    assert(sdx55_mhi_reenter_amss(&dev, 20u) == SDX55_OK);
    assert(dev.exec_env == SDX55_MHI_EE_AMSS);
    assert(dev.mhi_state == SDX55_MHI_STATE_M0);
    assert(hw->reset_writes == 0u);
    // Live M0 rings MUST be preserved (no illegal reset/overwrite of CCABAP/ECABAP/CRCBAP).
    assert(dev.chan_rings[SDX55_MHI_CHAN_SAHARA_OUT].configured == 1);

    // If SYSERR is asserted when entering AMSS, reenter MUST reset cleanly.
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] |= SDX55_MHI_STATUS_SYSERR_MASK;
    assert(sdx55_mhi_reenter_amss(&dev, 20u) == SDX55_OK);
    assert(hw->reset_writes == 1u);
    assert(dev.chan_rings[SDX55_MHI_CHAN_SAHARA_OUT].configured == 0);

    sdx55_mhi_deinit(&dev);
    free(hw);
}

static void test_sahara_retry_fsm(void) {
    struct sdx55_sahara_retry_state st;
    sdx55_sahara_retry_init(&st);
    assert(st.attempts == 0u && st.retries == 0u);
    assert(sdx55_sahara_retry_on_fail(&st, SDX55_ERR_TIMEOUT) == 1);
    assert(st.attempts == 1u && st.retries == 1u);
    assert(sdx55_sahara_retry_on_fail(&st, SDX55_ERR_IO) == 1);
    assert(st.attempts == 2u && st.retries == 2u);
    /* Retry cap reached (SDX55_SAHARA_MAX_RETRIES == 2). */
    assert(sdx55_sahara_retry_on_fail(&st, SDX55_ERR_TIMEOUT) == 0);
    assert(st.attempts == 3u && st.retries == 2u);
    /* Fatal param/nomem errors do not retry. */
    sdx55_sahara_retry_init(&st);
    assert(sdx55_sahara_retry_on_fail(&st, SDX55_ERR_NOMEM) == 0);
    assert(st.retries == 0u);
}

struct qmap_cap_ctx {
    uint32_t count;
    uint32_t last_mux;
    uint32_t last_len;
    uint32_t last_ver;
};

static int qmap_cap_cb(void *ctx, uint32_t mux, const uint8_t *ip, uint32_t len, uint32_t ver) {
    struct qmap_cap_ctx *c = (struct qmap_cap_ctx *)ctx;
    assert(ip != NULL && len > 0u);
    c->count++;
    c->last_mux = mux;
    c->last_len = len;
    c->last_ver = ver;
    return SDX55_OK;
}

static void test_qmap_and_ip_hw0_backpressure(void) {
    uint8_t ip4[21];
    memset(ip4, 0, sizeof(ip4));
    ip4[0] = 0x45u;
    uint8_t qbuf[64];
    size_t qlen = 0u;
    assert(sdx55_qmap_encode(qbuf, sizeof(qbuf), &qlen, 3u, ip4, sizeof(ip4)) == SDX55_OK);
    assert(qlen == SDX55_QMAP_HDR_SIZE + 24u); /* padded to 4B */
    struct qmap_cap_ctx cap = {0};
    assert(sdx55_qmap_decode_iter(qbuf, qlen, qmap_cap_cb, &cap) == 1);
    assert(cap.count == 1u && cap.last_mux == 3u && cap.last_len == 21u && cap.last_ver == 4u);

    /* Reject bad IP version, zero length, oversize, and truncated decode. */
    uint8_t bad_ip[20] = {0};
    assert(sdx55_qmap_encode(qbuf, sizeof(qbuf), &qlen, 1u, bad_ip, sizeof(bad_ip)) == SDX55_ERR_PROTO);
    assert(sdx55_qmap_encode(qbuf, sizeof(qbuf), &qlen, 1u, ip4, 0u) == SDX55_ERR_PARAM);
    assert(sdx55_qmap_encode(qbuf, sizeof(qbuf), &qlen, 1u, ip4, SDX55_QMAP_MAX_PKT_SIZE + 1u) == SDX55_ERR_PARAM);
    assert(sdx55_qmap_decode_iter(qbuf, qlen - 2u, qmap_cap_cb, &cap) == SDX55_ERR_PROTO);

    /* IP_HW0 ring-full backpressure. */
    struct mock_bhi_phase2b_hw *hw = (struct mock_bhi_phase2b_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_VER_OFF) / 4u] = 0x01000000u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_BHI_OFFSET_REG) / 4u] = 0x0200u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CHDBOFF_OFF) / 4u] = 0x0300u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_ERDBOFF_OFF) / 4u] = 0x0700u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] =
        (SDX55_MHI_STATE_READY << SDX55_MHI_STATUS_STATE_SHIFT) | SDX55_MHI_STATUS_READY_MASK;
    hw->bar0[(0x0200u + SDX55_BHI_EXECENV_OFF) / 4u] = SDX55_MHI_EE_AMSS;
    struct sdx55_mhi_modem dev;
    hw->dev = &dev;
    struct sdx55_bus_ops ops = {
        hw, p2b_bar0_rd32, p2b_bar0_wr32, mock_dma_alloc, mock_dma_free, mock_delay_ms, p2b_dma_sync,
    };
    assert(sdx55_mhi_init(&dev, &ops, SDX55_DEFAULT_MHI_BASE) == SDX55_OK);
    assert(sdx55_mhi_power_up(&dev) == SDX55_OK);
    assert(sdx55_mhi_setup_ip_hw0_rings(&dev) == SDX55_OK);
    dev.chan_rings[SDX55_MHI_CHAN_IP_HW0_OUT].started = 1;
    int full_hit = 0;
    for (size_t i = 0; i < SDX55_MHI_DATA_RING_ELEMENTS + 2u; ++i) {
        if (sdx55_mhi_send_chan(&dev, SDX55_MHI_CHAN_IP_HW0_OUT, qbuf, qlen) != SDX55_OK) {
            full_hit = 1;
            break;
        }
    }
    assert(full_hit == 1);

    /* When TX ring is full, ER0 M1 state change must be drained (triggering DEV_WAKE)
       without consuming a subsequent CMD_COMP event. */
    struct sdx55_mhi_ring *er0 = &dev.ev_rings[0];
    struct sdx55_mhi_tre *ev0 = (struct sdx55_mhi_tre *)er0->ring_buf.cpu;
    size_t s0 = er0->rp_idx;
    size_t s1 = (s0 + 1u) % er0->nelem;
    ev0[s0].dword0 = ((uint32_t)SDX55_MHI_STATE_M1 << 24);
    ev0[s0].dword1 = (SDX55_MHI_TRE_TYPE_STATE_CHG << SDX55_MHI_TRE_TYPE_SHIFT);
    ev0[s1].dword0 = (SDX55_MHI_EV_CC_SUCCESS << 24);
    ev0[s1].dword1 = (SDX55_MHI_TRE_TYPE_CMD_COMP << SDX55_MHI_TRE_TYPE_SHIFT);
    uint32_t wake_db = dev.chdb_base + SDX55_MHI_DEV_WAKE_DB_INDEX * 8u;
    hw->bar0[wake_db / 4u] = 0u;
    assert(sdx55_mhi_send_chan(&dev, SDX55_MHI_CHAN_IP_HW0_OUT, qbuf, qlen) == SDX55_ERR_NOMEM);
    assert(dev.mhi_state == SDX55_MHI_STATE_M1);
    assert(hw->bar0[wake_db / 4u] == 1u);
    assert(((ev0[s1].dword1 >> SDX55_MHI_TRE_TYPE_SHIFT) & 0xFFu) == SDX55_MHI_TRE_TYPE_CMD_COMP);
    sdx55_mhi_deinit(&dev);
    free(hw);
}

struct efs_tx_rec {
    uint32_t count;
    uint8_t pkts[8][64];
    size_t lens[8];
};

static int efs_mock_send(void *ctx, const void *buf, size_t len) {
    struct efs_tx_rec *r = (struct efs_tx_rec *)ctx;
    assert(r->count < 8u && len <= 64u);
    memcpy(r->pkts[r->count], buf, len);
    r->lens[r->count] = len;
    r->count++;
    return SDX55_OK;
}

struct efs_sink_rec {
    uint32_t calls;
    uint32_t bytes;
    uint64_t last_off;
    char last_fn[24];
};

static void efs_mock_sink(void *ctx, const char *fn, uint64_t off, const uint8_t *data, size_t len) {
    struct efs_sink_rec *s = (struct efs_sink_rec *)ctx;
    (void)data;
    s->calls++;
    s->bytes += (uint32_t)len;
    s->last_off = off;
    if (fn) {
        size_t n = strlen(fn);
        if (n >= sizeof(s->last_fn)) n = sizeof(s->last_fn) - 1u;
        memcpy(s->last_fn, fn, n);
        s->last_fn[n] = '\0';
    }
}

static void test_efs_sync_ram_only_32_and_64(void) {
    struct sdx55_efs_sync_state st;
    struct efs_tx_rec rec;
    struct efs_sink_rec srec;
    sdx55_efs_sync_init(&st);
    memset(&rec, 0, sizeof(rec));
    memset(&srec, 0, sizeof(srec));
    st.sink_fn = efs_mock_sink;
    st.sink_ctx = &srec;

    /* 32-bit flow: HELLO(mode=2) -> MEMORY_DEBUG(52B table) -> table -> region(100B) -> RESET -> RESET_RESP */
    uint8_t hello[48];
    memset(hello, 0, sizeof(hello));
    wr_le32_test(hello + 0u, SDX55_SAHARA_CMD_HELLO);
    wr_le32_test(hello + 4u, 48u);
    wr_le32_test(hello + 20u, SDX55_SAHARA_MODE_MEMORY_DEBUG);
    assert(sdx55_efs_sync_handle_rx(&st, hello, 48u, efs_mock_send, &rec) == SDX55_OK);
    assert(rec.count == 1u && rec.lens[0] == 48u && st.state == SDX55_EFS_SYNC_WAIT_MEM_DBG);
    assert(rec.pkts[0][0] == SDX55_SAHARA_CMD_HELLO_RESP && rec.pkts[0][20] == SDX55_SAHARA_MODE_MEMORY_DEBUG);

    uint8_t mdbg32[16];
    wr_le32_test(mdbg32 + 0u, SDX55_SAHARA_CMD_MEMORY_DEBUG);
    wr_le32_test(mdbg32 + 4u, 16u);
    wr_le32_test(mdbg32 + 8u, 0x1000u);
    wr_le32_test(mdbg32 + 12u, 52u);
    assert(sdx55_efs_sync_handle_rx(&st, mdbg32, 16u, efs_mock_send, &rec) == SDX55_OK);
    assert(rec.count == 2u && rec.lens[1] == 16u && rec.pkts[1][0] == SDX55_SAHARA_CMD_MEMORY_READ);

    uint8_t tbl32[52];
    memset(tbl32, 0, sizeof(tbl32));
    wr_le32_test(tbl32 + 4u, 0x2000u);
    wr_le32_test(tbl32 + 8u, 100u);
    memcpy(tbl32 + 32u, "m9kefs1.bin", 11u);
    assert(sdx55_efs_sync_handle_rx(&st, tbl32, 52u, efs_mock_send, &rec) == SDX55_OK);
    assert(strcmp(st.last_filename, "m9kefs1.bin") == 0);
    assert(rec.count == 3u && st.entry_count == 1u && st.state == SDX55_EFS_SYNC_READ_REGION);

    uint8_t reg[100];
    memset(reg, 0x5Au, sizeof(reg));
    assert(sdx55_efs_sync_handle_rx(&st, reg, 100u, efs_mock_send, &rec) == SDX55_OK);
    assert(rec.count == 4u && rec.lens[3] == 8u && rec.pkts[3][0] == SDX55_SAHARA_CMD_RESET);
    assert(st.state == SDX55_EFS_SYNC_WAIT_RESET_RESP);

    uint8_t rresp[8];
    wr_le32_test(rresp + 0u, SDX55_SAHARA_CMD_RESET_RESP);
    wr_le32_test(rresp + 4u, 8u);
    assert(sdx55_efs_sync_handle_rx(&st, rresp, 8u, efs_mock_send, &rec) == SDX55_OK);
    assert(st.sync_ok_cnt == 1u && st.state == SDX55_EFS_SYNC_IDLE);

    /* 64-bit flow: HELLO(mode=2) -> MEMORY_DEBUG64(64B table) -> table -> region(64B) -> RESET -> RESET_RESP */
    assert(sdx55_efs_sync_handle_rx(&st, hello, 48u, efs_mock_send, &rec) == SDX55_OK);
    uint8_t mdbg64[24];
    wr_le32_test(mdbg64 + 0u, SDX55_SAHARA_CMD_MEMORY_DEBUG64);
    wr_le32_test(mdbg64 + 4u, 24u);
    wr_le64_test(mdbg64 + 8u, 0x80000000ULL);
    wr_le64_test(mdbg64 + 16u, 64u);
    assert(sdx55_efs_sync_handle_rx(&st, mdbg64, 24u, efs_mock_send, &rec) == SDX55_OK);
    assert(rec.count == 6u && rec.lens[5] == 24u && rec.pkts[5][0] == SDX55_SAHARA_CMD_MEMORY_READ64);

    uint8_t tbl64[64];
    memset(tbl64, 0, sizeof(tbl64));
    wr_le64_test(tbl64 + 8u, 0x90000000ULL);
    wr_le64_test(tbl64 + 16u, 64u);
    memcpy(tbl64 + 44u, "m9kefs2.bin", 11u);
    assert(sdx55_efs_sync_handle_rx(&st, tbl64, 64u, efs_mock_send, &rec) == SDX55_OK);
    assert(strcmp(st.last_filename, "m9kefs2.bin") == 0);
    assert(st.entry_count == 1u && st.is64 == 1u && st.state == SDX55_EFS_SYNC_READ_REGION);
    assert(sdx55_efs_sync_handle_rx(&st, reg, 64u, efs_mock_send, &rec) == SDX55_OK);
    assert(st.state == SDX55_EFS_SYNC_WAIT_RESET_RESP);
    assert(sdx55_efs_sync_handle_rx(&st, rresp, 8u, efs_mock_send, &rec) == SDX55_OK);
    assert(st.sync_ok_cnt == 2u && st.err_cnt == 0u && st.total_bytes == (52u + 100u + 64u + 64u));
    assert(srec.calls == 2u && srec.bytes == 164u && srec.last_off == 0u);
    assert(strcmp(srec.last_fn, "m9kefs2.bin") == 0);

    /* HDLC DIAG_NV_READ_F (0x26) round-trip + CRC check */
    uint8_t df[320];
    size_t dlen = 0u;
    assert(sdx55_diag_encode_nv_read(df, sizeof(df), &dlen, 0x0756u /* 1878 */) == SDX55_OK);
    assert(dlen > 10u && df[dlen - 1u] == 0x7Eu);
    uint16_t ditem = 0u, dstatus = 0xFFFFu;
    uint64_t dval = 0x1234ULL;
    assert(sdx55_diag_decode_nv_read(df, dlen, &ditem, &dstatus, &dval) == SDX55_OK);
    assert(ditem == 1878u && dstatus == 0u && dval == 0ULL);
    /* Corrupt CRC must fail */
    df[0] ^= 0x01u;
    assert(sdx55_diag_decode_nv_read(df, dlen, &ditem, &dstatus, &dval) == SDX55_ERR_PROTO);

    /* Non-HDLC Qualcomm framing: 0x7E <ver=1> <len_le16> <payload> 0x7E */
    uint8_t nh[138];
    memset(nh, 0, sizeof(nh));
    nh[0] = 0x7Eu;
    nh[1] = 0x01u;
    nh[2] = 133u; nh[3] = 0u;
    nh[4] = 0x26u;
    nh[5] = 0xC5u; nh[6] = 0x01u; /* item 453 */
    nh[7] = 0x01u;               /* FTM=1 */
    nh[4u + 131u] = 0x00u;       /* status=0 */
    nh[4u + 133u] = 0x7Eu;
    ditem = 0u; dstatus = 0xFFFFu; dval = 0ULL;
    assert(sdx55_diag_decode_nv_read(nh, sizeof(nh), &ditem, &dstatus, &dval) == SDX55_OK);
    assert(ditem == 453u && dstatus == 0u && dval == 1ULL);

    /* Short non-HDLC error response (plen=5) */
    uint8_t nhs[10] = { 0x7Eu, 0x01u, 5u, 0u, 0x26u, 0xC5u, 0x01u, 0x05u, 0x00u, 0x7Eu };
    ditem = 0u; dstatus = 0xFFFFu; dval = 0x1234ULL;
    assert(sdx55_diag_decode_nv_read(nhs, sizeof(nhs), &ditem, &dstatus, &dval) == SDX55_OK);
    assert(ditem == 453u && dstatus == 5u && dval == 0ULL);

    /* DIAG EFS2_STAT (0x4B/0x13/0x000F) encode + non-HDLC decode */
    assert(sdx55_diag_encode_efs2_stat(df, sizeof(df), &dlen, "/nv/item_files/rfnv") == SDX55_OK);
    assert(dlen > 20u && df[dlen - 1u] == 0x7Eu);
    uint8_t efs_nh[21] = { 0x7Eu, 0x01u, 16u, 0u, 0x4Bu, 0x13u, 0x0Fu, 0x00u,
                           0x00u, 0x00u, 0x00u, 0x00u, /* errno=0 */
                           0xEDu, 0x41u, 0x00u, 0x00u, /* mode=040755 */
                           0x00u, 0x10u, 0x00u, 0x00u, /* size=4096 */
                           0x7Eu };
    int32_t eerr = -1; uint32_t emode = 0u, esz = 0u;
    assert(sdx55_diag_decode_efs2_stat(efs_nh, sizeof(efs_nh), &eerr, &emode, &esz) == SDX55_OK);
    assert(eerr == 0 && emode == 0x41EDu && esz == 4096u);
    efs_nh[4] = 0x99u; /* bad cmd */
    assert(sdx55_diag_decode_efs2_stat(efs_nh, sizeof(efs_nh), &eerr, &emode, &esz) == SDX55_ERR_PROTO);

    /* DIAG CM_STATE_INFO (0x4B/0x0F/0x0000) encode + non-HDLC decode */
    assert(sdx55_diag_encode_cm_state(df, sizeof(df), &dlen) == SDX55_OK);
    assert(dlen >= 7u && df[dlen - 1u] == 0x7Eu);
    uint8_t cm_nh[53];
    memset(cm_nh, 0, sizeof(cm_nh));
    cm_nh[0] = 0x7Eu; cm_nh[1] = 0x01u; cm_nh[2] = 48u; cm_nh[3] = 0u;
    cm_nh[4] = 0x4Bu; cm_nh[5] = 0x0Fu; cm_nh[6] = 0x00u; cm_nh[7] = 0x00u;
    cm_nh[4u + 8u] = 3u;  /* oprt_mode=3 (OFFLINE) */
    cm_nh[4u + 12u] = 9u; /* sys_mode=9 (LTE) */
    cm_nh[4u + 44u] = 2u; /* srv_status=2 */
    cm_nh[52] = 0x7Eu;
    uint32_t coprt = 0u, csys = 0u, csrv = 0u;
    assert(sdx55_diag_decode_cm_state(cm_nh, sizeof(cm_nh), &coprt, &csys, &csrv) == SDX55_OK);
    assert(coprt == 3u && csys == 9u && csrv == 2u);

    /* DIAG EFS2_GET (0x4B/0x13/0x0028) encode + non-HDLC decode */
    assert(sdx55_diag_encode_efs2_get(df, sizeof(df), &dlen, 2u, 64u, "/nv/item_files/rfnv/00028874") == SDX55_OK);
    assert(dlen > 30u && df[dlen - 1u] == 0x7Eu);
    uint8_t get_nh[23] = { 0x7Eu, 0x01u, 18u, 0u,
                           0x4Bu, 0x13u, 0x28u, 0x00u,
                           0x04u, 0x00u, 0x00u, 0x00u, /* nbytes=4 */
                           0x00u, 0x00u, 0x00u, 0x00u, /* errno=0 */
                           0x02u, 0x00u,               /* seq=2 */
                           0xEFu, 0xBEu, 0xADu, 0xDEu, /* first_u32=0xDEADBEEF */
                           0x7Eu };
    uint16_t gseq = 0u; int32_t gerr = -1; uint32_t gnb = 0u, gu32 = 0u;
    assert(sdx55_diag_decode_efs2_get(get_nh, sizeof(get_nh), &gseq, &gerr, &gnb, &gu32) == SDX55_OK);
    assert(gseq == 2u && gerr == 0 && gnb == 4u && gu32 == 0xDEADBEEFu);

    /* DIAG EFS2_OPENDIR / READDIR / CLOSEDIR round-trip */
    assert(sdx55_diag_encode_efs2_opendir(df, sizeof(df), &dlen, "/nv/item_files/rfnv") == SDX55_OK);
    assert(sdx55_diag_encode_efs2_readdir(df, sizeof(df), &dlen, 0x1234u, 1u) == SDX55_OK);
    assert(sdx55_diag_encode_efs2_closedir(df, sizeof(df), &dlen, 0x1234u) == SDX55_OK);
    uint8_t od_nh[17] = { 0x7Eu, 0x01u, 12u, 0u,
                          0x4Bu, 0x13u, 0x0Bu, 0x00u,
                          0x34u, 0x12u, 0x00u, 0x00u, /* dirp=0x1234 */
                          0x00u, 0x00u, 0x00u, 0x00u, /* errno=0 */
                          0x7Eu };
    uint32_t dirp = 0u; int32_t oerr = -1;
    assert(sdx55_diag_decode_efs2_opendir(od_nh, sizeof(od_nh), &dirp, &oerr) == SDX55_OK);
    assert(dirp == 0x1234u && oerr == 0);
    uint8_t rd_nh[54];
    memset(rd_nh, 0, sizeof(rd_nh));
    rd_nh[0] = 0x7Eu; rd_nh[1] = 0x01u; rd_nh[2] = 49u; rd_nh[3] = 0u;
    rd_nh[4] = 0x4Bu; rd_nh[5] = 0x13u; rd_nh[6] = 0x0Cu; rd_nh[7] = 0x00u;
    rd_nh[4u + 8u] = 1u;  /* seqno=1 */
    rd_nh[4u + 12u] = 0u; /* errno=0 */
    rd_nh[4u + 16u] = 0u; /* entry_type=0 (file) */
    memcpy(rd_nh + 4u + 40u, "00028874", 8u);
    rd_nh[53] = 0x7Eu;
    uint32_t rseq = 0u, rtype = 9u; int32_t rerr = -1; char rname[32];
    assert(sdx55_diag_decode_efs2_readdir(rd_nh, sizeof(rd_nh), &rseq, &rerr, &rtype, rname, sizeof(rname)) == SDX55_OK);
    assert(rseq == 1u && rerr == 0 && rtype == 0u && strcmp(rname, "00028874") == 0);

    /* DIAG EFS2_OPEN_RO / READ / CLOSE round-trip */
    assert(sdx55_diag_encode_efs2_open_ro(df, sizeof(df), &dlen, "/rfc/rffe_scan/rffe_scan.dat") == SDX55_OK);
    assert(sdx55_diag_encode_efs2_read(df, sizeof(df), &dlen, 7, 64u, 0u) == SDX55_OK);
    assert(sdx55_diag_encode_efs2_close(df, sizeof(df), &dlen, 7) == SDX55_OK);
    uint8_t op_nh[17] = { 0x7Eu, 0x01u, 12u, 0u,
                          0x4Bu, 0x13u, 0x02u, 0x00u,
                          0x07u, 0x00u, 0x00u, 0x00u, /* fd=7 */
                          0x00u, 0x00u, 0x00u, 0x00u, /* errno=0 */
                          0x7Eu };
    int32_t fd = -1, ferr = -1;
    assert(sdx55_diag_decode_efs2_open(op_nh, sizeof(op_nh), &fd, &ferr) == SDX55_OK);
    assert(fd == 7 && ferr == 0);
    uint8_t rdr_nh[29] = { 0x7Eu, 0x01u, 24u, 0u,
                           0x4Bu, 0x13u, 0x03u, 0x00u,
                           0x07u, 0x00u, 0x00u, 0x00u, /* fd=7 */
                           0x00u, 0x00u, 0x00u, 0x00u, /* offset=0 */
                           0x04u, 0x00u, 0x00u, 0x00u, /* bytes_read=4 */
                           0x00u, 0x00u, 0x00u, 0x00u, /* errno=0 */
                           0x11u, 0x22u, 0x33u, 0x44u,
                           0x7Eu };
    uint32_t nb = 0u; uint8_t rbuf[8] = {0};
    fd = -1; ferr = -1;
    assert(sdx55_diag_decode_efs2_read(rdr_nh, sizeof(rdr_nh), &fd, &nb, &ferr, rbuf, sizeof(rbuf)) == SDX55_OK);
    assert(fd == 7 && nb == 4u && ferr == 0 && rbuf[0] == 0x11u && rbuf[3] == 0x44u);

    /* DIAG F3 EXT_MSG_CFG_F (0x7D) + EXT_MSG_F (0x79) + digit redaction */
    assert(sdx55_diag_encode_msg_set_all_masks(df, sizeof(df), &dlen, 0x18u) == SDX55_OK);
    assert(dlen >= 11u && df[dlen - 1u] == 0x7Eu);
    uint8_t f3_nh[56];
    memset(f3_nh, 0, sizeof(f3_nh));
    const char f3_body[] = "err 1234567890 ok\0rf.c";
    size_t blen = sizeof(f3_body);
    f3_nh[0] = 0x7Eu; f3_nh[1] = 0x01u;
    f3_nh[2] = (uint8_t)(20u + blen); f3_nh[3] = 0u;
    f3_nh[4] = 0x79u; f3_nh[6] = 0u; /* num_args=0 */
    f3_nh[4u + 12u] = 42u; f3_nh[4u + 14u] = 7u; /* line=42, ssid=7 */
    memcpy(f3_nh + 4u + 20u, f3_body, blen);
    f3_nh[4u + 20u + blen] = 0x7Eu;
    uint16_t f3_ssid = 0u, f3_line = 0u;
    char f3_txt[64];
    assert(sdx55_diag_decode_ext_msg(f3_nh, 5u + 20u + blen, &f3_ssid, &f3_line, f3_txt, sizeof(f3_txt)) == SDX55_OK);
    assert(f3_ssid == 7u && f3_line == 42u);
    assert(strcmp(f3_txt, "err # ok|rf.c") == 0);

    /* DIAG SET_RT_MASK (0x7D subcmd 4) + QSR/QSR4 header decode (0x98/0x99) */
    assert(sdx55_diag_encode_msg_set_rt_mask(df, sizeof(df), &dlen, 29u, 29u, 0x0000001Fu) == SDX55_OK);
    assert(dlen >= 12u && df[0] == 0x7Du && df[1] == 0x5Du && df[2] == 0x04u && df[dlen - 1u] == 0x7Eu);
    uint8_t qsr_nh[5u + 24u];
    memset(qsr_nh, 0, sizeof(qsr_nh));
    qsr_nh[0] = 0x7Eu; qsr_nh[1] = 0x01u; qsr_nh[2] = 24u; qsr_nh[3] = 0u;
    qsr_nh[4] = 0x98u;
    qsr_nh[4u + 12u] = 0x34u; qsr_nh[4u + 13u] = 0x12u; /* line=0x1234 */
    qsr_nh[4u + 14u] = 29u;   qsr_nh[4u + 15u] = 0u;    /* ssid=29 */
    qsr_nh[4u + 20u] = 0x78u; qsr_nh[4u + 21u] = 0x56u; qsr_nh[4u + 22u] = 0x34u; qsr_nh[4u + 23u] = 0x12u;
    qsr_nh[28] = 0x7Eu;
    uint8_t qop = 0u; uint16_t qssid = 0u, qline = 0u; uint32_t qhash = 0u;
    assert(sdx55_diag_decode_qsr_hdr(qsr_nh, sizeof(qsr_nh), &qop, &qssid, &qline, &qhash) == SDX55_OK);
    assert(qop == 0x98u && qssid == 29u && qline == 0x1234u && qhash == 0x12345678u);
}

static void test_tx_comp_no_overshoot_wp(void) {
    uint8_t ip4[20];
    memset(ip4, 0, sizeof(ip4));
    ip4[0] = 0x45u;
    uint8_t qbuf[64];
    size_t qlen = 0u;
    assert(sdx55_qmap_encode(qbuf, sizeof(qbuf), &qlen, 1u, ip4, sizeof(ip4)) == SDX55_OK);

    struct mock_bhi_phase2b_hw *hw = (struct mock_bhi_phase2b_hw *)calloc(1, sizeof(*hw));
    assert(hw != NULL);
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_VER_OFF) / 4u] = 0x01000000u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_BHI_OFFSET_REG) / 4u] = 0x0200u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CHDBOFF_OFF) / 4u] = 0x0300u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_ERDBOFF_OFF) / 4u] = 0x0700u;
    hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_STATUS_OFF) / 4u] =
        (SDX55_MHI_STATE_READY << SDX55_MHI_STATUS_STATE_SHIFT) | SDX55_MHI_STATUS_READY_MASK;
    hw->bar0[(0x0200u + SDX55_BHI_EXECENV_OFF) / 4u] = SDX55_MHI_EE_AMSS;

    struct sdx55_mhi_modem dev;
    hw->dev = &dev;
    struct sdx55_bus_ops ops = {
        hw, p2b_bar0_rd32, p2b_bar0_wr32, mock_dma_alloc, mock_dma_free, mock_delay_ms, p2b_dma_sync,
    };
    assert(sdx55_mhi_init(&dev, &ops, SDX55_DEFAULT_MHI_BASE) == SDX55_OK);
    assert(sdx55_mhi_power_up(&dev) == SDX55_OK);
    assert(sdx55_mhi_setup_ip_hw0_rings(&dev) == SDX55_OK);
    struct sdx55_mhi_ring *tx = &dev.chan_rings[SDX55_MHI_CHAN_IP_HW0_OUT];
    struct sdx55_mhi_ring *er7 = &dev.ev_rings[7];
    struct sdx55_mhi_tre *ev = (struct sdx55_mhi_tre *)er7->ring_buf.cpu;
    tx->started = 1;

    /* Send 1 packet (wp becomes 1, rp is 0). */
    assert(sdx55_mhi_send_chan(&dev, SDX55_MHI_CHAN_IP_HW0_OUT, qbuf, qlen) == SDX55_OK);
    assert(tx->rp_idx == 0u && tx->wp_idx == 1u);

    /* Simulate HW channel reporting next-RP directly (ptr == rbase + wp_idx * 16). */
    size_t s0 = er7->rp_idx;
    ev[s0].ptr = tx->ring_buf.iova + tx->wp_idx * sizeof(struct sdx55_mhi_tre);
    ev[s0].dword0 = (SDX55_MHI_EV_CC_SUCCESS << 24);
    ev[s0].dword1 = ((uint32_t)SDX55_MHI_CHAN_IP_HW0_OUT << 24) |
                    (SDX55_MHI_TRE_TYPE_TX_COMP << SDX55_MHI_TRE_TYPE_SHIFT);

    /* Also enqueue a redundant TX_COMP on an empty ring; rp_idx must never overshoot wp_idx. */
    size_t s1 = (s0 + 1u) % er7->nelem;
    ev[s1].ptr = tx->ring_buf.iova + tx->wp_idx * sizeof(struct sdx55_mhi_tre);
    ev[s1].dword0 = (SDX55_MHI_EV_CC_SUCCESS << 24);
    ev[s1].dword1 = ((uint32_t)SDX55_MHI_CHAN_IP_HW0_OUT << 24) |
                    (SDX55_MHI_TRE_TYPE_TX_COMP << SDX55_MHI_TRE_TYPE_SHIFT);

    /* Next 10 sends must all succeed with rp_idx clamped to wp_idx (1) prior to enqueue. */
    for (int i = 0; i < 10; ++i) {
        assert(sdx55_mhi_send_chan(&dev, SDX55_MHI_CHAN_IP_HW0_OUT, qbuf, qlen) == SDX55_OK);
        if (i == 0) {
            assert(tx->rp_idx == 1u && tx->wp_idx == 2u);
        }
    }
    assert(tx->rp_idx == 1u && tx->wp_idx == 11u);

    sdx55_mhi_deinit(&dev);
    free(hw);
}

int main(void) {
    test_smmu_and_pcie2_bringup();
    test_smmu_uefi_cb7_reuse();
    test_pmx55_pon_reset_and_safety();
    test_xo_lvl_arc_vote();
    test_mhi_sahara_qrtr_and_qmap();
    test_rmtfs_ram_backed_and_fsg_readonly();
    test_bhi_status_clear_sync_and_ee_poll();
    test_sahara_chunked_read64_and_amss_reentry();
    test_mhi_reenter_amss_preserves_m0();
    test_qrtr_confirm_rx_and_resume_tx();
    test_mhi_pbl_deadbeef_sanitization();
    test_sahara_retry_fsm();
    test_qmap_and_ip_hw0_backpressure();
    test_efs_sync_ram_only_32_and_64();
    test_tx_comp_no_overshoot_wp();
    printf("test_baseband: all 15 test suites passed\n");
    return 0;
}
