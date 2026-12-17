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
        hw, mock_pcie2_rd32, mock_pcie2_wr32, NULL, NULL, NULL, NULL, mock_delay_us,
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

    // Verify MHICFG cleared NHWER to 0, preserved NHWCH, and wrote NER=9, NCH=112.
    uint32_t mhicfg = hw->bar0[(SDX55_DEFAULT_MHI_BASE + SDX55_MHI_CFG_OFF) / 4u];
    assert((mhicfg & 0xFF000000u) == 0u);
    assert((mhicfg & 0x0000FF00u) == 0x00001000u);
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
    // Verify OUTBOUND ch 2 gets 64 KiB TX buffers and INBOUND ch 3 gets 4 KiB RX buffers.
    assert(dev.chan_rings[SDX55_MHI_CHAN_SAHARA_OUT].pkt_bufs[0].size == 65536u);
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
    assert(sdx55_sahara_handle_rx(&dev, sahara_rx, 8u, test_get_sahara_image, NULL,
                                  sahara_tx, sizeof(sahara_tx), &tx_len) == SDX55_OK);
    assert(dev.sahara.cmd_ready == 1);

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

    // DONE_RESP(more_pending=1) keeps image_done=0; DONE_RESP(more_pending=0) sets image_done=1.
    uint8_t done_resp[12];
    wr_le32_test(done_resp + 0u, SDX55_SAHARA_CMD_DONE_RESP);
    wr_le32_test(done_resp + 4u, 12u);
    wr_le32_test(done_resp + 8u, 1u);
    assert(sdx55_sahara_handle_rx_stream(&dev, done_resp, sizeof(done_resp),
                                         test_sahara_stream_read, NULL,
                                         test_sahara_stream_send, &cap,
                                         scratch, 65536u) == SDX55_OK);
    assert(dev.sahara.image_done == 0 && dev.sahara.images_completed == 1u);

    wr_le32_test(done_resp + 8u, 0u);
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
}

int main(void) {
    test_smmu_and_pcie2_bringup();
    test_smmu_uefi_cb7_reuse();
    test_mhi_sahara_qrtr_and_qmap();
    test_rmtfs_ram_backed_and_fsg_readonly();
    test_bhi_status_clear_sync_and_ee_poll();
    test_sahara_chunked_read64_and_amss_reentry();
    test_qrtr_confirm_rx_and_resume_tx();
    printf("test_baseband: all 7 test suites passed\n");
    return 0;
}
