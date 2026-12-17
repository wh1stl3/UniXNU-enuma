// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250 (kona) PCIe0 Root Complex, GCC/GDSC, TLMM, QMP PHY, SMMU, cmd-db/RPMh & DWC iATU/ECAM HAL for enuma.
#include "Sm8250Pcie.h"
#include <string.h>

#define PCIE_PHY_POLL_LIMIT   1000u
#define PCIE_LINK_POLL_LIMIT  2000u
#define GCC_POLL_LIMIT        500u
#define RSC_POLL_LIMIT        500u
#define PCI_CAP_ID_MSI        0x05u
#define PCI_CAP_ID_EXP        0x10u
#define PCI_EXT_CAP_ID_L1SS   0x001Eu
#define PCI_EXP_DEVCTL_OFF    0x08u
#define PCI_EXP_LNKCTL_OFF    0x10u
#define PCI_EXP_LNKCTL_ASPM_CLKREQ_MASK (0x3u | (1u << 8))
#define PCI_EXP_DEVCTL_READRQ_MASK      (0x7u << 12)
#define PCI_L1SS_CTL1_OFF     0x08u
#define PCI_L1SS_CTL1_EN_MASK 0x0000000Fu

struct pcie_phy_reg_val {
    uint16_t off;
    uint8_t val;
    uint8_t delay_us;
};

// Complete 99-entry qcom,phy-sequence verified from .cache/firmware/dtb/sm8250-xiaomi-enuma.dts:11770.
static const struct pcie_phy_reg_val k_sm8250_pcie0_phy_seq[SM8250_PCIE0_PHY_SEQ_LEN] = {
    { 0x840u, 0x03u, 0u }, { 0x094u, 0x08u, 0u }, { 0x154u, 0x34u, 0u }, { 0x16Cu, 0x08u, 0u },
    { 0x058u, 0x0Fu, 0u }, { 0x0A4u, 0x42u, 0u }, { 0x110u, 0x24u, 0u }, { 0x11Cu, 0x03u, 0u },
    { 0x118u, 0xB4u, 0u }, { 0x10Cu, 0x02u, 0u }, { 0x1BCu, 0x11u, 0u }, { 0x0BCu, 0x82u, 0u },
    { 0x0D4u, 0x03u, 0u }, { 0x0D0u, 0x55u, 0u }, { 0x0CCu, 0x55u, 0u }, { 0x0B0u, 0x1Au, 0u },
    { 0x0ACu, 0x0Au, 0u }, { 0x0C4u, 0x68u, 0u }, { 0x0E0u, 0x02u, 0u }, { 0x0DCu, 0xAAu, 0u },
    { 0x0D8u, 0xABu, 0u }, { 0x0B8u, 0x34u, 0u }, { 0x0B4u, 0x14u, 0u }, { 0x158u, 0x01u, 0u },
    { 0x074u, 0x06u, 0u }, { 0x07Cu, 0x16u, 0u }, { 0x084u, 0x36u, 0u }, { 0x078u, 0x06u, 0u },
    { 0x080u, 0x16u, 0u }, { 0x088u, 0x36u, 0u }, { 0x1B0u, 0x1Eu, 0u }, { 0x1ACu, 0xCAu, 0u },
    { 0x1B8u, 0x18u, 0u }, { 0x1B4u, 0xA2u, 0u }, { 0x050u, 0x07u, 0u }, { 0x010u, 0x01u, 0u },
    { 0x01Cu, 0x31u, 0u }, { 0x020u, 0x01u, 0u }, { 0x024u, 0xDEu, 0u }, { 0x028u, 0x07u, 0u },
    { 0x030u, 0x4Cu, 0u }, { 0x034u, 0x06u, 0u }, { 0x29Cu, 0x12u, 0u }, { 0x284u, 0x35u, 0u },
    { 0x23Cu, 0x11u, 0u }, { 0x51Cu, 0x03u, 0u }, { 0x518u, 0x1Cu, 0u }, { 0x524u, 0x1Eu, 0u },
    { 0x4E8u, 0x00u, 0u }, { 0x4ECu, 0x0Eu, 0u }, { 0x4F0u, 0x4Au, 0u }, { 0x4F4u, 0x0Fu, 0u },
    { 0x5B4u, 0x04u, 0u }, { 0x434u, 0x7Fu, 0u }, { 0x444u, 0x70u, 0u }, { 0x510u, 0x17u, 0u },
    { 0x4D4u, 0x04u, 0u }, { 0x4D8u, 0x07u, 0u }, { 0x598u, 0xD4u, 0u }, { 0x59Cu, 0x54u, 0u },
    { 0x5A0u, 0xDBu, 0u }, { 0x5A4u, 0x3Bu, 0u }, { 0x5A8u, 0x31u, 0u }, { 0x584u, 0x24u, 0u },
    { 0x588u, 0xE4u, 0u }, { 0x58Cu, 0xECu, 0u }, { 0x590u, 0x3Bu, 0u }, { 0x594u, 0x36u, 0u },
    { 0x570u, 0x3Fu, 0u }, { 0x574u, 0x3Fu, 0u }, { 0x578u, 0xFFu, 0u }, { 0x57Cu, 0x7Fu, 0u },
    { 0x580u, 0x14u, 0u }, { 0x4FCu, 0x00u, 0u }, { 0x4F8u, 0xC0u, 0u }, { 0x460u, 0x30u, 0u },
    { 0x464u, 0x00u, 0u }, { 0x5BCu, 0x0Cu, 0u }, { 0x4DCu, 0x1Bu, 0u }, { 0x408u, 0x0Cu, 0u },
    { 0x414u, 0x03u, 0u }, { 0x5B8u, 0x30u, 0u }, { 0x9A4u, 0x01u, 0u }, { 0xC90u, 0x00u, 0u },
    { 0xC40u, 0x01u, 0u }, { 0xC48u, 0x01u, 0u }, { 0xC50u, 0x00u, 0u }, { 0xCB4u, 0x33u, 0u },
    { 0xCBCu, 0x00u, 0u }, { 0xCE0u, 0x58u, 0u }, { 0xCA4u, 0x0Fu, 0u }, { 0x048u, 0x90u, 0u },
    { 0xC1Cu, 0xC1u, 0u }, { 0x988u, 0x77u, 0u }, { 0x998u, 0x0Bu, 0u }, { 0x8DCu, 0x0Du, 0u },
    { 0x9ECu, 0x12u, 0u }, { 0x800u, 0x00u, 0u }, { 0x844u, 0x03u, 0u },
};

static uint32_t rd32(const struct sm8250_pcie *pcie, enum sm8250_pcie_space space, uint32_t off) {
    return pcie->ops->mmio_read32(pcie->ops->ctx, space, off);
}

static void wr32(const struct sm8250_pcie *pcie, enum sm8250_pcie_space space, uint32_t off, uint32_t val) {
    pcie->ops->mmio_write32(pcie->ops->ctx, space, off, val);
}

static void delay_us(const struct sm8250_pcie *pcie, unsigned us) {
    if (pcie->ops->delay_us) {
        pcie->ops->delay_us(pcie->ops->ctx, us);
    }
}

static uint16_t le16_at(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32_at(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int validate_pcie(const struct sm8250_pcie *pcie) {
    if (!pcie || !pcie->ops || !pcie->ops->mmio_read32 || !pcie->ops->mmio_write32) {
        return SM8250_PCIE_ERR_PARAM;
    }
    return SM8250_PCIE_OK;
}

static int is_valid_tlmm_tile(enum sm8250_pcie_space tile) {
    return tile == SM8250_PCIE_SPACE_TLMM_WEST ||
           tile == SM8250_PCIE_SPACE_TLMM_SOUTH ||
           tile == SM8250_PCIE_SPACE_TLMM_NORTH;
}

// --- cmd-db (0x80860000) & apps_rsc@18200000 VRM voting ---

static int cmd_db_id_eq(const uint8_t *id, const char *name) {
    for (unsigned i = 0; i < 8u; ++i) {
        if (id[i] != (uint8_t)name[i]) return 0;
        if (!name[i]) return 1;
    }
    return 1;
}

int sm8250_cmd_db_lookup_addr(const uint8_t *db, size_t db_bytes, const char *name, uint32_t *out_addr) {
    if (!db || !name || !out_addr || db_bytes < 144u) return SM8250_PCIE_ERR_PARAM;
    if (le32_at(db + 4u) != SM8250_CMD_DB_MAGIC) return SM8250_PCIE_ERR_IO;

    for (unsigned s = 0; s < 8u; ++s) {
        const uint8_t *rec = db + 8u + s * 16u;
        uint16_t slv_id = le16_at(rec + 0u);
        uint16_t hdr_off = le16_at(rec + 2u);
        uint16_t cnt = le16_at(rec + 6u);
        if (slv_id == 0u) break;

        size_t entries_at = 144u + (size_t)hdr_off;
        if (entries_at > db_bytes || (size_t)cnt * 24u > db_bytes - entries_at) {
            return SM8250_PCIE_ERR_IO;
        }
        for (uint16_t i = 0; i < cnt; ++i) {
            const uint8_t *ent = db + entries_at + (size_t)i * 24u;
            if (cmd_db_id_eq(ent, name)) {
                *out_addr = le32_at(ent + 16u);
                return SM8250_PCIE_OK;
            }
        }
    }
    return SM8250_PCIE_ERR_NODEV;
}

int sm8250_rsc_vrm_vote(struct sm8250_pcie *pcie, uint32_t vrm_addr, uint32_t millivolts, int enable) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK || vrm_addr == 0u) return SM8250_PCIE_ERR_PARAM;

    const uint32_t tcs = SM8250_RSC_TCS_OFFSET;
    uint32_t ncmds = (millivolts > 0u && enable) ? 2u : 1u;

    // Poll RSC_DRV_STATUS (+0x18) bit 0 (CONTROLLER_IDLE) before programming AMC commands.
    int idle = 0;
    for (unsigned i = 0; i < RSC_POLL_LIMIT; ++i) {
        if ((rd32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_STATUS) & 1u) != 0u) {
            idle = 1;
            break;
        }
        delay_us(pcie, 10u);
    }
    if (!idle) return SM8250_PCIE_ERR_TIMEOUT;

    // Match EnumaGpuStage1.cpp (verified on SM8250): disable CMD_EN, enable TCS0 IRQ,
    // program AMC commands (write=1, resp=1, len=8 -> 0x00010108), then toggle AMC_EN + AMC_TRIG (bit 24).
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD_EN, 0u);
    uint32_t irq_en = rd32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN);
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN, irq_en | 1u);
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_CLR, 1u);
    if (ncmds == 2u) {
        wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_MSGID, 0x00010108u);
        wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_ADDR, vrm_addr + SM8250_VRM_VOLTAGE_OFF);
        wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_DATA, millivolts);

        wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_MSGID + SM8250_RSC_TCS_CMD_STRIDE, 0x00010108u);
        wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_ADDR + SM8250_RSC_TCS_CMD_STRIDE,
             vrm_addr + SM8250_VRM_ENABLE_OFF);
        wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_DATA + SM8250_RSC_TCS_CMD_STRIDE, 1u);
    } else {
        wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_MSGID, 0x00010108u);
        wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_ADDR, vrm_addr + SM8250_VRM_ENABLE_OFF);
        wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_DATA, enable ? 1u : 0u);
    }

    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD_EN, (1u << ncmds) - 1u);
    uint32_t ctrl = rd32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL);
    ctrl &= ~(1u << 24);
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, ctrl);
    ctrl &= ~(1u << 16);
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, ctrl);
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, (1u << 16));
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, (1u << 16) | (1u << 24)); // AMC trigger

    int done = 0;
    for (unsigned i = 0; i < RSC_POLL_LIMIT; ++i) {
        if (rd32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_STS) & 1u) {
            done = 1;
            break;
        }
        delay_us(pcie, 10u);
    }
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_CLR, 1u);
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD_EN, 0u);
    wr32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN,
         rd32(pcie, SM8250_PCIE_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN) & ~1u);
    return done ? SM8250_PCIE_OK : SM8250_PCIE_ERR_TIMEOUT;
}

int sm8250_wlan_power_rails_enable(struct sm8250_pcie *pcie, const uint8_t *cmd_db, size_t cmd_db_bytes, int enable) {
    struct wlan_rail {
        const char *name;
        uint32_t mv;
        int optional;
    };
    // Verified against fdt-live.dts (qcom,cnss-qca6390@b0000000 & qcom,pcie@1c00000).
    // smpf2 (pm8009_s2) is not populated on Xiaomi Pad 5 Pro (enuma) -> optional.
    static const struct wlan_rail k_rails[] = {
        { "ldoa5", 880u,  0 }, // PCIe0 PHY vreg-0p9 (pm8150_l5)
        { "ldoa9", 1200u, 0 }, // PCIe0 PHY vreg-1p8/1p2 (pm8150_l9)
        { "smpa6", 950u,  0 }, // vdd-wlan-aon / vdd-wlan-dig
        { "smpa4", 1800u, 0 }, // vdd-wlan-io
        { "smpa5", 1900u, 0 }, // vdd-wlan-rfa1
        { "smpc8", 1350u, 0 }, // vdd-wlan-rfa2
        { "smpf2", 0u,    1 }, // optional pm8009_s2
    };
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK) return rc;

    for (size_t i = 0; i < sizeof(k_rails) / sizeof(k_rails[0]); ++i) {
        pcie->init_substep = 0x10000000u | (uint32_t)i;
        uint32_t addr = 0u;
        rc = sm8250_cmd_db_lookup_addr(cmd_db, cmd_db_bytes, k_rails[i].name, &addr);
        if (rc == SM8250_PCIE_ERR_NODEV && k_rails[i].optional) {
            continue;
        }
        if (rc != SM8250_PCIE_OK) return rc;
        rc = sm8250_rsc_vrm_vote(pcie, addr, k_rails[i].mv, enable);
        if (rc != SM8250_PCIE_OK) return rc;
    }
    return SM8250_PCIE_OK;
}

// --- GCC GDSC, BCR resets & all 10 PCIe0 clock branches ---

static int enable_cbcr(const struct sm8250_pcie *pcie, uint32_t cbcr_off, int wait_halt) {
    uint32_t val = rd32(pcie, SM8250_PCIE_SPACE_GCC, cbcr_off);
    val |= SM8250_GCC_CBCR_CLK_ENABLE;
    wr32(pcie, SM8250_PCIE_SPACE_GCC, cbcr_off, val);
    if (!wait_halt) return SM8250_PCIE_OK;

    for (unsigned i = 0; i < GCC_POLL_LIMIT; ++i) {
        if ((rd32(pcie, SM8250_PCIE_SPACE_GCC, cbcr_off) & SM8250_GCC_CBCR_CLK_OFF) == 0u) {
            return SM8250_PCIE_OK;
        }
        delay_us(pcie, 10u);
    }
    return SM8250_PCIE_ERR_TIMEOUT;
}

int sm8250_pcie_gcc_power_and_clocks(struct sm8250_pcie *pcie, int enable) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK) return rc;

    if (!enable) {
        uint32_t vote = rd32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_1);
        wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_1,
             vote & ~(SM8250_GCC_PCIE0_PIPE_VOTE_BIT | 0x2Fu));
        wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_BCR_OFF, SM8250_GCC_BCR_BLK_ARES);
        wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_PHY_BCR_OFF, SM8250_GCC_BCR_BLK_ARES);
        uint32_t gdsc = rd32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_GDSC_OFF);
        wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_GDSC_OFF, gdsc | SM8250_GCC_GDSC_SW_COLLAPSE);
        return SM8250_PCIE_OK;
    }

    pcie->init_substep = 0x20000000u;
    uint32_t gdsc = rd32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_GDSC_OFF);
    wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_GDSC_OFF, gdsc & ~SM8250_GCC_GDSC_SW_COLLAPSE);
    int gdsc_on = 0;
    for (unsigned i = 0; i < GCC_POLL_LIMIT; ++i) {
        if (rd32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_GDSC_OFF) & SM8250_GCC_GDSC_PWR_ON) {
            gdsc_on = 1;
            break;
        }
        delay_us(pcie, 10u);
    }
    if (!gdsc_on) {
        pcie->init_substep = 0x20000000u | (rd32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_GDSC_OFF) & 0x0FFFFFFFu);
        return SM8250_PCIE_ERR_TIMEOUT;
    }

    wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_BCR_OFF, SM8250_GCC_BCR_BLK_ARES);
    wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_PHY_BCR_OFF, SM8250_GCC_BCR_BLK_ARES);
    delay_us(pcie, 20u);
    wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_PHY_BCR_OFF, 0u);
    wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_PCIE0_BCR_OFF, 0u);

    // Per Linux gcc-sm8250.c, all 5 pre-PHY PCIe0 clocks are BRANCH_HALT_VOTED in GCC_APCS_CLK_ENA_VOTE_1 (0x52008):
    // BIT(0)=slv_axi, BIT(1)=mstr_axi, BIT(2)=cfg_ahb, BIT(3)=aux, BIT(5)=slv_q2a_axi (BIT(4)=pipe enabled before PHY poll).
    uint32_t vote = rd32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_1);
    wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_1, vote | 0x2Fu);

    // Enable QMP PCIe0 Wi-Fi reference clock (gcc_pcie_wifi_clkref_en @ 0x8C004 BIT(0)).
    (void)enable_cbcr(pcie, SM8250_GCC_PCIE_WIFI_CLKREF_EN, 0);

    // Enable GCC TBU + PHY REFGEN direct CBCRs and verify halt clear on voted PCIe0 branches.
    static const uint32_t cbcr_regs[] = {
        SM8250_GCC_AGGRE_PCIE_TBU_CBCR,
        SM8250_GCC_DDRSS_PCIE_TBU_CBCR,
        SM8250_GCC_PCIE_PHY_REFGEN_CBCR,
        SM8250_GCC_PCIE0_SLV_AXI_CBCR,
        SM8250_GCC_PCIE0_MSTR_AXI_CBCR,
        SM8250_GCC_PCIE0_CFG_AHB_CBCR,
        SM8250_GCC_PCIE0_AUX_CBCR,
        SM8250_GCC_PCIE0_SLV_Q2A_CBCR,
    };
    for (size_t i = 0; i < sizeof(cbcr_regs) / sizeof(cbcr_regs[0]); ++i) {
        pcie->init_substep = 0x21000000u | ((uint32_t)i << 16) | (cbcr_regs[i] & 0xFFFFu);
        rc = enable_cbcr(pcie, cbcr_regs[i], 1);
        if (rc != SM8250_PCIE_OK) return rc;
    }

    return SM8250_PCIE_OK;
}

// --- TLMM ---

enum sm8250_pcie_space sm8250_pcie_tlmm_find_tile(struct sm8250_pcie *pcie, unsigned pin) {
    if (validate_pcie(pcie) == SM8250_PCIE_OK && pin < 181u) {
        static const enum sm8250_pcie_space k_tiles[3] = {
            SM8250_PCIE_SPACE_TLMM_WEST,
            SM8250_PCIE_SPACE_TLMM_SOUTH,
            SM8250_PCIE_SPACE_TLMM_NORTH,
        };
        uint32_t id_off = (uint32_t)pin * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF;
        for (unsigned i = 0u; i < 3u; ++i) {
            uint32_t st = rd32(pcie, k_tiles[i], id_off);
            if (st != 0xFFFFFFFFu && (st & 1u) != 0u) {
                return k_tiles[i];
            }
        }
    }
    if (pin == SM8250_PCIE0_GPIO_PERST || pin == SM8250_PCIE0_GPIO_CLKREQ ||
        pin == SM8250_PCIE0_GPIO_WAKE || pin == SM8250_CNSS_GPIO_WLAN_EN) {
        return SM8250_PCIE_SPACE_TLMM_NORTH;
    }
    return SM8250_PCIE_SPACE_TLMM_SOUTH;
}

int sm8250_pcie_tlmm_config_gpio_drv(struct sm8250_pcie *pcie, enum sm8250_pcie_space tile,
                                     unsigned pin, uint32_t func, uint32_t pull, uint32_t drv,
                                     int output, int level) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK || pin >= 181u || !is_valid_tlmm_tile(tile)) {
        return SM8250_PCIE_ERR_PARAM;
    }

    uint32_t base = (uint32_t)pin * SM8250_TLMM_GPIO_STRIDE;
    if (output) {
        wr32(pcie, tile, base + SM8250_TLMM_GPIO_IN_OUT_OFF,
             level ? SM8250_TLMM_GPIO_OUT_BIT : 0u);
    }
    uint32_t cfg = ((func & 0xFu) << 2) | (pull & 0x3u) |
                   ((drv & 0x7u) << SM8250_TLMM_CFG_DRV_SHIFT) |
                   (output ? SM8250_TLMM_CFG_OE : 0u);
    wr32(pcie, tile, base + SM8250_TLMM_GPIO_CFG_OFF, cfg);
    return SM8250_PCIE_OK;
}

int sm8250_pcie_tlmm_config_gpio(struct sm8250_pcie *pcie, enum sm8250_pcie_space tile,
                                 unsigned pin, uint32_t func, uint32_t pull, int output, int level) {
    return sm8250_pcie_tlmm_config_gpio_drv(pcie, tile, pin, func, pull,
                                            SM8250_TLMM_CFG_DRV_2MA, output, level);
}

int sm8250_pcie_tlmm_set_gpio(struct sm8250_pcie *pcie, enum sm8250_pcie_space tile,
                              unsigned pin, int level) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK || pin >= 181u || !is_valid_tlmm_tile(tile)) {
        return SM8250_PCIE_ERR_PARAM;
    }
    uint32_t base = (uint32_t)pin * SM8250_TLMM_GPIO_STRIDE;
    wr32(pcie, tile, base + SM8250_TLMM_GPIO_IN_OUT_OFF,
         level ? SM8250_TLMM_GPIO_OUT_BIT : 0u);
    return SM8250_PCIE_OK;
}

// --- SMMU-500 dynamic free-slot allocation (never overwrites UFS or other active slots) ---

static int smmu_slot_is_valid(uint32_t id0, uint32_t smr, uint32_t s2cr) {
    int exids = (int)((id0 >> 8) & 1u);
    return exids ? ((s2cr & SM8250_SMMU_S2CR_EXIDVALID) != 0u)
                 : ((smr & SM8250_SMMU_SMR_VALID) != 0u);
}

int sm8250_pcie_smmu_attach_rc_and_ep(struct sm8250_pcie *pcie, uint16_t rc_sid, uint16_t ep_sid,
                                      uint8_t cb_idx, int bypass) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK) return rc;

    uint32_t id0 = rd32(pcie, SM8250_PCIE_SPACE_SMMU, SM8250_SMMU_ID0_OFF);
    unsigned nsmr = id0 & 0xFFu;
    if (nsmr == 0u || nsmr > SM8250_SMMU_MAX_SMR) nsmr = SM8250_SMMU_MAX_SMR;
    int exids = (int)((id0 >> 8) & 1u);

    // 1. Pre-clear idle S2CR(n) slots (0x000203FF -> 0x00020000), matching EnumaGpuStage1.cpp.
    for (unsigned n = 0u; n < nsmr; ++n) {
        uint32_t s2cr = rd32(pcie, SM8250_PCIE_SPACE_SMMU, SM8250_SMMU_S2CR(n));
        if (((s2cr >> 16) & 3u) == 2u && s2cr != SM8250_SMMU_S2CR_IDLE_CLEAN) {
            wr32(pcie, SM8250_PCIE_SPACE_SMMU, SM8250_SMMU_S2CR(n), SM8250_SMMU_S2CR_IDLE_CLEAN);
        }
    }

    // 2. Scan for 2 free faulted slots (never touch valid/active slots such as UFS).
    unsigned slots[2] = { 0u, 0u };
    unsigned found = 0u;
    for (unsigned n = 0u; n < nsmr && found < 2u; ++n) {
        uint32_t smr = rd32(pcie, SM8250_PCIE_SPACE_SMMU, SM8250_SMMU_SMR(n));
        uint32_t s2cr = rd32(pcie, SM8250_PCIE_SPACE_SMMU, SM8250_SMMU_S2CR(n));
        if (!smmu_slot_is_valid(id0, smr, s2cr) && ((s2cr >> 16) & 3u) == 2u) {
            slots[found++] = n;
        }
    }
    if (found < 2u) return SM8250_PCIE_ERR_NOMEM;

    const uint16_t sids[2] = { rc_sid, ep_sid };
    for (unsigned i = 0u; i < 2u; ++i) {
        uint32_t smr_val = (exids ? 0u : SM8250_SMMU_SMR_VALID) | (uint32_t)sids[i];
        uint32_t s2cr_val = (bypass ? SM8250_SMMU_S2CR_TYPE_BYPASS
                                    : (SM8250_SMMU_S2CR_TYPE_TRANS | (uint32_t)cb_idx)) |
                            (exids ? SM8250_SMMU_S2CR_EXIDVALID : 0u);
        wr32(pcie, SM8250_PCIE_SPACE_SMMU, SM8250_SMMU_SMR(slots[i]), smr_val);
        wr32(pcie, SM8250_PCIE_SPACE_SMMU, SM8250_SMMU_S2CR(slots[i]), s2cr_val);
    }

    pcie->smmu_rc_slot = slots[0];
    pcie->smmu_ep_slot = slots[1];
    pcie->smmu_configured = 1;
    return SM8250_PCIE_OK;
}

int sm8250_pcie_iova_alloc(struct sm8250_pcie *pcie, size_t size, uint64_t *out_iova) {
    if (!pcie || size == 0u || !out_iova) return SM8250_PCIE_ERR_PARAM;
    if (pcie->iova_cursor == 0u) {
        pcie->iova_cursor = SM8250_PCIE0_IOVA_BASE;
    }
    uint64_t aligned = ((uint64_t)size + 0xFFFull) & ~0xFFFull;
    if (pcie->iova_cursor + aligned > SM8250_PCIE0_IOVA_BASE + SM8250_PCIE0_IOVA_SIZE) {
        return SM8250_PCIE_ERR_NOMEM;
    }
    *out_iova = pcie->iova_cursor;
    pcie->iova_cursor += aligned;
    return SM8250_PCIE_OK;
}

int sm8250_pcie_program_iatu_outbound(struct sm8250_pcie *pcie, unsigned idx,
                                      uint8_t type, uint64_t cpu_addr,
                                      uint64_t pci_addr, uint32_t size) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK || idx >= 8u || size == 0u) {
        return SM8250_PCIE_ERR_PARAM;
    }

    uint32_t base = idx * PCIE_IATU_REGION_STRIDE;
    uint64_t limit = cpu_addr + (uint64_t)(size - 1u);

    wr32(pcie, SM8250_PCIE_SPACE_IATU, base + PCIE_IATU_OUTBOUND_LWR_BASE, (uint32_t)(cpu_addr & 0xFFFFFFFFu));
    wr32(pcie, SM8250_PCIE_SPACE_IATU, base + PCIE_IATU_OUTBOUND_UPR_BASE, (uint32_t)(cpu_addr >> 32));
    wr32(pcie, SM8250_PCIE_SPACE_IATU, base + PCIE_IATU_OUTBOUND_LIMIT, (uint32_t)(limit & 0xFFFFFFFFu));
    wr32(pcie, SM8250_PCIE_SPACE_IATU, base + PCIE_IATU_OUTBOUND_LWR_TARGET, (uint32_t)(pci_addr & 0xFFFFFFFFu));
    wr32(pcie, SM8250_PCIE_SPACE_IATU, base + PCIE_IATU_OUTBOUND_UPR_TARGET, (uint32_t)(pci_addr >> 32));
    wr32(pcie, SM8250_PCIE_SPACE_IATU, base + PCIE_IATU_OUTBOUND_CTRL1, (uint32_t)type & 0x1Fu);
    wr32(pcie, SM8250_PCIE_SPACE_IATU, base + PCIE_IATU_OUTBOUND_CTRL2, PCIE_IATU_CTRL2_ENABLE);

    (void)rd32(pcie, SM8250_PCIE_SPACE_IATU, base + PCIE_IATU_OUTBOUND_CTRL2);
    return SM8250_PCIE_OK;
}

int sm8250_pcie_init(struct sm8250_pcie *pcie, const struct sm8250_pcie_ops *ops) {
    if (!pcie || !ops || !ops->mmio_read32 || !ops->mmio_write32) {
        return SM8250_PCIE_ERR_PARAM;
    }
    int saved_smmu = pcie->smmu_configured;
    unsigned saved_rc_slot = pcie->smmu_rc_slot;
    unsigned saved_ep_slot = pcie->smmu_ep_slot;

    memset(pcie, 0, sizeof(*pcie));
    pcie->ops = ops;
    pcie->smmu_configured = saved_smmu;
    pcie->smmu_rc_slot = saved_rc_slot;
    pcie->smmu_ep_slot = saved_ep_slot;
    pcie->last_bdf = 0xFFFFFFFFu;
    pcie->iova_cursor = SM8250_PCIE0_IOVA_BASE;

    if (ops->regulator_enable) {
        int rc = ops->regulator_enable(ops->ctx, 1);
        if (rc != 0) return rc;
    }
    if (ops->clock_enable) {
        int rc = ops->clock_enable(ops->ctx, 1);
        if (rc != 0) return rc;
    }

    if (ops->gpio_set) {
        (void)ops->gpio_set(ops->ctx, SM8250_PCIE0_GPIO_CLKREQ, 1);
        (void)ops->gpio_set(ops->ctx, SM8250_PCIE0_GPIO_WAKE, 0);
        (void)ops->gpio_set(ops->ctx, SM8250_CNSS_GPIO_WLAN_EN, 1);
        (void)ops->gpio_set(ops->ctx, SM8250_PCIE0_GPIO_PERST, 0);
    }
    delay_us(pcie, 1000u);

    uint32_t val = rd32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_SYS_CTRL);
    val &= ~(1u << 29); // clear MAC_PHY_POWERDOWN_IN_P2_D_MUX_EN (qcom_pcie_init_2_7_0)
    val |= PCIE_PARF_SYS_CTRL_CORE_CLK_CGC;
    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_SYS_CTRL, val);

    // PARF_MHI_CLOCK_RESET_CTRL (0x174) |= BYPASS (BIT(4)), matching qcom_pcie_init_2_7_0.
    val = rd32(pcie, SM8250_PCIE_SPACE_PARF, 0x0174u);
    wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x0174u, val | (1u << 4));

    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_DEVICE_TYPE, PCIE_PARF_DEVICE_TYPE_RC);
    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_DBI_BASE_ADDR, (uint32_t)SM8250_PCIE0_DM_CORE_PHYS);
    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_SLV_ADDR_SPACE_SIZE, PCIE_PARF_SLV_ADDR_SPACE_64M);
    // SM8250 (qcom_pcie 2.7.0) requires V2 64-bit DBI, ATU & SLV_ADDR_SPACE_SIZE registers.
    wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x0350u, (uint32_t)SM8250_PCIE0_DM_CORE_PHYS); // PARF_DBI_BASE_ADDR_V2
    wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x0354u, 0u);                                   // PARF_DBI_BASE_ADDR_V2_HI
    wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x0634u, (uint32_t)SM8250_PCIE0_IATU_PHYS);    // PARF_ATU_BASE_ADDR
    wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x0638u, 0u);                                   // PARF_ATU_BASE_ADDR_HI
    wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x0358u, 0u);                                   // PARF_SLV_ADDR_SPACE_SIZE_V2
    wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x035Cu, 0x80000000u);                          // PARF_SLV_ADDR_SPACE_SIZE_V2_HI
    // PARF_PM_CTRL (0x20) &= ~BIT(5) (REQ_EXIT_L1_EN) & PARF_AXI_MSTR_WR_ADDR_HALT_V2 (0x1A8) |= BIT(31)
    val = rd32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_PM_CTRL);
    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_PM_CTRL, val & ~(1u << 5));
    val = rd32(pcie, SM8250_PCIE_SPACE_PARF, 0x01A8u);
    wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x01A8u, val | (1u << 31));
    // PARF_NO_SNOOP_OVERRIDE (0x3D4): WR_NO_SNOOP_OVERRIDE_EN (BIT(1)) | RD_NO_SNOOP_OVERRIDE_EN (BIT(3))
    wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x03D4u, (1u << 1) | (1u << 3));
    // PARF_SID_OFFSET (0x234) is an additive offset on top of the hardwired PCIe0 base SID (0x1C00).
    // Linux pcie-qcom.c leaves it at 0; writing 0x1C00 shifts DMA SIDs to 0x3801 (unmapped -> BHI fault).
    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_SID_OFFSET, 0u);
    // SM8250 (qcom_pcie_config_sid_1_9_0): disable BDF_TO_SID_BYPASS (0x2C00 BIT(0)), zero the
    // 256-entry CRC8 table at PARF+0x2000, and map EP BDF 0x0100 -> SID offset 1 (0x1C01).
    {
        for (unsigned i = 0u; i < 256u; ++i) {
            wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x2000u + i * 4u, 0u);
        }
        uint32_t bdf_cfg = rd32(pcie, SM8250_PCIE_SPACE_PARF, 0x2C00u);
        wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x2C00u, bdf_cfg & ~1u);
        uint8_t crc = 0u;
        const uint8_t bdf_bytes[2] = { 0x01u, 0x00u };
        for (unsigned bi = 0u; bi < 2u; ++bi) {
            crc ^= bdf_bytes[bi];
            for (unsigned bit = 0u; bit < 8u; ++bit) {
                crc = (crc & 0x80u) ? (uint8_t)((crc << 1) ^ 0x07u) : (uint8_t)(crc << 1);
            }
        }
        wr32(pcie, SM8250_PCIE_SPACE_PARF, 0x2000u + (uint32_t)crc * 4u, (0x0100u << 16) | (1u << 8));
    }
    // Keep legacy PARF_BDF_TRANSLATE_CFG write as well.
    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_BDF_TRANSLATE_CFG,
         ((uint32_t)SM8250_PCIE0_SMMU_SID_EP << 16) | 0x0100u);

    val = rd32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_PHY_CTRL);
    val &= ~PCIE_PARF_PHY_CTRL_PWR_DWN;
    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_PHY_CTRL, val);

    val = rd32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_PHY_REFCLK);
    val |= PCIE_PARF_PHY_REFCLK_SSP_EN;
    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_PHY_REFCLK, val);

    // Enable PCIE0 PIPE clock (BRANCH_HALT_SKIP) before polling QMP PHY PCS_READY, matching Linux phy-qcom-qmp-pcie.c.
    uint32_t pipe_vote = rd32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_1);
    wr32(pcie, SM8250_PCIE_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_1,
         pipe_vote | SM8250_GCC_PCIE0_PIPE_VOTE_BIT);
    (void)enable_cbcr(pcie, SM8250_GCC_PCIE0_PIPE_CBCR, 0);

    // Program complete 99-entry QMP PCIe0 PHY sequence and poll PCS_READY.
    for (size_t i = 0; i < SM8250_PCIE0_PHY_SEQ_LEN; ++i) {
        wr32(pcie, SM8250_PCIE_SPACE_PHY, k_sm8250_pcie0_phy_seq[i].off,
             k_sm8250_pcie0_phy_seq[i].val);
        if (k_sm8250_pcie0_phy_seq[i].delay_us) {
            delay_us(pcie, k_sm8250_pcie0_phy_seq[i].delay_us);
        }
    }

    int phy_ready = 0;
    uint32_t last_phy_st = 0u;
    for (unsigned i = 0; i < PCIE_PHY_POLL_LIMIT; ++i) {
        last_phy_st = rd32(pcie, SM8250_PCIE_SPACE_PHY, PCIE_PHY_STATUS_OFF);
        if ((last_phy_st & PCIE_PHY_STATUS_READY_BIT) == 0u) {
            phy_ready = 1;
            break;
        }
        delay_us(pcie, 100u);
    }
    if (!phy_ready) {
        pcie->init_substep = 0x40000000u | (last_phy_st & 0x0FFFFFFFu);
        return SM8250_PCIE_ERR_TIMEOUT;
    }

    uint32_t misc = rd32(pcie, SM8250_PCIE_SPACE_DM_CORE, PCIE_MISC_CONTROL_1_OFF);
    wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, PCIE_MISC_CONTROL_1_OFF, misc | PCIE_DBI_RO_WR_EN);
    // Clear RC BAR0/BAR1 and set PCI-to-PCI bridge class (matching dw_pcie_setup_rc) so inbound DMA never hits RC BARs.
    wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, 0x0008u, 0x06040000u);
    wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, 0x0010u, 0x00000004u);
    wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, 0x0014u, 0x00000000u);
    wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, PCI_PRIMARY_BUS_OFF, 0x00010100u);
    uint32_t mem_base_lim = ((uint32_t)((SM8250_PCIE0_MEM_PHYS + SM8250_PCIE0_MEM_SIZE - 1u) >> 16) << 16) |
                            ((uint32_t)(SM8250_PCIE0_MEM_PHYS >> 16) & 0xFFF0u);
    wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, PCI_MEMORY_BASE_OFF, mem_base_lim);
    wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, PCI_COMMAND_OFF,
         PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | PCI_COMMAND_IO);
    // Train PCIe0 at Gen1 (2.5 GT/s) via DBI LNKCTL2 (0xA0) for reliable QCA6390 PBL BHI DMA.
    {
        uint32_t lnkctl2 = rd32(pcie, SM8250_PCIE_SPACE_DM_CORE, 0x00A0u);
        wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, 0x00A0u, (lnkctl2 & ~0xFu) | 1u);
    }
    // Disable ASPM (L0s/L1), CLKREQ, and L1SS on RC so QCA6390 never drops into L1/L1SS unexpectedly.
    {
        uint32_t cap_ptr = rd32(pcie, SM8250_PCIE_SPACE_DM_CORE, PCI_CAP_PTR_OFF);
        uint8_t off = (uint8_t)(cap_ptr & 0xFCu);
        for (unsigned step = 0u; step < 48u && off >= 0x40u; ++step) {
            uint32_t hdr = rd32(pcie, SM8250_PCIE_SPACE_DM_CORE, off);
            if (hdr == 0u || hdr == 0xFFFFFFFFu) break;
            if ((uint8_t)(hdr & 0xFFu) == PCI_CAP_ID_EXP) {
                uint32_t lnkctl = rd32(pcie, SM8250_PCIE_SPACE_DM_CORE, (uint32_t)off + PCI_EXP_LNKCTL_OFF);
                wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, (uint32_t)off + PCI_EXP_LNKCTL_OFF,
                     lnkctl & ~PCI_EXP_LNKCTL_ASPM_CLKREQ_MASK);
                break;
            }
            uint8_t next = (uint8_t)((hdr >> 8) & 0xFCu);
            if (next == off) break;
            off = next;
        }
        uint16_t ecap = 0x100u;
        for (unsigned step = 0u; step < 48u && ecap >= 0x100u && ecap <= 0xFF4u; ++step) {
            uint32_t ehdr = rd32(pcie, SM8250_PCIE_SPACE_DM_CORE, ecap);
            if (ehdr == 0u || ehdr == 0xFFFFFFFFu) break;
            if ((uint16_t)(ehdr & 0xFFFFu) == PCI_EXT_CAP_ID_L1SS) {
                uint32_t l1ss_ctl1 = rd32(pcie, SM8250_PCIE_SPACE_DM_CORE, (uint32_t)ecap + PCI_L1SS_CTL1_OFF);
                wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, (uint32_t)ecap + PCI_L1SS_CTL1_OFF,
                     l1ss_ctl1 & ~PCI_L1SS_CTL1_EN_MASK);
                break;
            }
            uint16_t next = (uint16_t)((ehdr >> 20) & 0xFFCu);
            if (next == 0u || next == ecap) break;
            ecap = next;
        }
    }
    wr32(pcie, SM8250_PCIE_SPACE_DM_CORE, PCIE_MISC_CONTROL_1_OFF, misc & ~PCIE_DBI_RO_WR_EN);

    if (ops->gpio_set) {
        (void)ops->gpio_set(ops->ctx, SM8250_PCIE0_GPIO_PERST, 1);
    }
    delay_us(pcie, 20000u);

    // SM8250 (qcom_pcie 2.7.0) starts LTSSM via PARF_LTSSM (0x1B0) |= BIT(8) (LTSSM_EN);
    // keep ELBI_SYS_CTRL |= BIT(0) for mock/legacy compatibility.
    uint32_t elbi_ctrl = rd32(pcie, SM8250_PCIE_SPACE_ELBI, PCIE_ELBI_SYS_CTRL);
    wr32(pcie, SM8250_PCIE_SPACE_ELBI, PCIE_ELBI_SYS_CTRL, elbi_ctrl | PCIE_ELBI_SYS_CTRL_LTSSM_EN);
    uint32_t parf_ltssm = rd32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_LTSSM);
    wr32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_LTSSM, parf_ltssm | (1u << 8));

    uint32_t last_ltssm = 0u;
    for (unsigned i = 0; i < PCIE_LINK_POLL_LIMIT; ++i) {
        uint32_t stts = rd32(pcie, SM8250_PCIE_SPACE_ELBI, PCIE_ELBI_SYS_STTS);
        last_ltssm = rd32(pcie, SM8250_PCIE_SPACE_PARF, PCIE_PARF_LTSSM);
        if (((stts & (PCIE_ELBI_XMLH_LINK_UP | PCIE_ELBI_RDLH_LINK_UP)) ==
             (PCIE_ELBI_XMLH_LINK_UP | PCIE_ELBI_RDLH_LINK_UP)) ||
            ((last_ltssm & 0x3Fu) == 0x11u)) {
            pcie->link_up = 1;
            break;
        }
        delay_us(pcie, 100u);
    }
    if (!pcie->link_up) {
        pcie->init_substep = 0x50000000u | (last_ltssm & 0x0FFFFFFFu);
        return SM8250_PCIE_ERR_TIMEOUT;
    }
    pcie->init_substep = 0x70000000u;

    int rc = sm8250_pcie_program_iatu_outbound(pcie, 0u, PCIE_IATU_TYPE_MEM,
                                               SM8250_PCIE0_MEM_PHYS,
                                               SM8250_PCIE0_MEM_PHYS,
                                               (uint32_t)SM8250_PCIE0_MEM_SIZE);
    if (rc != SM8250_PCIE_OK) return rc;

    pcie->initialized = 1;
    return SM8250_PCIE_OK;
}

void sm8250_pcie_deinit(struct sm8250_pcie *pcie) {
    if (!pcie || !pcie->ops) return;
    if (pcie->ops->gpio_set) {
        (void)pcie->ops->gpio_set(pcie->ops->ctx, SM8250_PCIE0_GPIO_PERST, 0);
        (void)pcie->ops->gpio_set(pcie->ops->ctx, SM8250_CNSS_GPIO_WLAN_EN, 0);
    }
    if (pcie->ops->clock_enable) (void)pcie->ops->clock_enable(pcie->ops->ctx, 0);
    if (pcie->ops->regulator_enable) (void)pcie->ops->regulator_enable(pcie->ops->ctx, 0);
    pcie->initialized = 0;
    pcie->link_up = 0;
}

static int prepare_cfg_window(struct sm8250_pcie *pcie, uint16_t bdf, uint16_t reg) {
    if (!pcie->initialized || !pcie->link_up) return SM8250_PCIE_ERR_NODEV;
    if ((reg & 0x3u) != 0u || reg >= 0x1000u) return SM8250_PCIE_ERR_PARAM;

    uint8_t bus = (uint8_t)(bdf >> 8);
    uint8_t devfn = (uint8_t)(bdf & 0xFFu);
    uint8_t type = (bus <= 1u) ? PCIE_IATU_TYPE_CFG0 : PCIE_IATU_TYPE_CFG1;
    uint64_t pci_target = ((uint64_t)bus << 24) | ((uint64_t)devfn << 16);

    if (pcie->last_bdf != (uint32_t)bdf) {
        int rc = sm8250_pcie_program_iatu_outbound(pcie, 1u, type,
                                                   SM8250_PCIE0_CONF_PHYS, pci_target, 0x10000u);
        if (rc != SM8250_PCIE_OK) return rc;
        pcie->last_bdf = (uint32_t)bdf;
    }
    return SM8250_PCIE_OK;
}

int sm8250_pcie_cfg_read32(struct sm8250_pcie *pcie, uint16_t bdf, uint16_t reg, uint32_t *out) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK || !out) return SM8250_PCIE_ERR_PARAM;
    rc = prepare_cfg_window(pcie, bdf, reg);
    if (rc != SM8250_PCIE_OK) return rc;
    *out = rd32(pcie, SM8250_PCIE_SPACE_CONF, reg);
    return SM8250_PCIE_OK;
}

int sm8250_pcie_cfg_write32(struct sm8250_pcie *pcie, uint16_t bdf, uint16_t reg, uint32_t val) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK) return rc;
    rc = prepare_cfg_window(pcie, bdf, reg);
    if (rc != SM8250_PCIE_OK) return rc;
    wr32(pcie, SM8250_PCIE_SPACE_CONF, reg, val);
    return SM8250_PCIE_OK;
}

int sm8250_pcie_enumerate_ep(struct sm8250_pcie *pcie, uint16_t bdf,
                             uint16_t expected_vendor, uint16_t expected_device) {
    uint32_t id = 0;
    int rc = sm8250_pcie_cfg_read32(pcie, bdf, PCI_VENDOR_ID_OFF, &id);
    if (rc != SM8250_PCIE_OK) return rc;

    uint16_t vendor = (uint16_t)(id & 0xFFFFu);
    uint16_t device = (uint16_t)(id >> 16);
    if (vendor == 0xFFFFu || vendor == 0x0000u) return SM8250_PCIE_ERR_NODEV;
    if (expected_vendor != 0u && vendor != expected_vendor) return SM8250_PCIE_ERR_NODEV;
    if (expected_device != 0u && device != expected_device) return SM8250_PCIE_ERR_NODEV;
    pcie->ep_vendor_device = id;
    return SM8250_PCIE_OK;
}

static int find_pci_cap(struct sm8250_pcie *pcie, uint16_t bdf, uint8_t target_cap, uint8_t *out_off) {
    uint32_t cap_ptr_reg = 0;
    int rc = sm8250_pcie_cfg_read32(pcie, bdf, PCI_CAP_PTR_OFF, &cap_ptr_reg);
    if (rc != SM8250_PCIE_OK) return rc;

    uint8_t off = (uint8_t)(cap_ptr_reg & 0xFCu);
    for (unsigned step = 0; step < 48u && off >= 0x40u; ++step) {
        uint32_t hdr = 0;
        rc = sm8250_pcie_cfg_read32(pcie, bdf, off, &hdr);
        if (rc != SM8250_PCIE_OK) return rc;
        if ((uint8_t)(hdr & 0xFFu) == target_cap) {
            *out_off = off;
            return SM8250_PCIE_OK;
        }
        off = (uint8_t)((hdr >> 8) & 0xFCu);
    }
    return SM8250_PCIE_ERR_NODEV;
}

int sm8250_pcie_enable_ep_bar0_and_msi(struct sm8250_pcie *pcie, uint16_t bdf,
                                       uint64_t bar0_pci_addr,
                                       uint64_t msi_doorbell_addr,
                                       uint16_t msi_data_base) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE_OK) return rc;

    rc = sm8250_pcie_cfg_write32(pcie, bdf, PCI_BAR0_OFF, 0xFFFFFFFFu);
    if (rc != SM8250_PCIE_OK) return rc;
    uint32_t bar_mask = 0;
    rc = sm8250_pcie_cfg_read32(pcie, bdf, PCI_BAR0_OFF, &bar_mask);
    if (rc != SM8250_PCIE_OK) return rc;

    uint32_t is_64bit = ((bar_mask & 0x6u) == 0x4u) ? 1u : 0u;
    uint32_t size_mask = bar_mask & ~0xFu;
    if (size_mask == 0u) return SM8250_PCIE_ERR_IO;
    pcie->ep_bar0_size = (~size_mask) + 1u;

    rc = sm8250_pcie_cfg_write32(pcie, bdf, PCI_BAR0_OFF, (uint32_t)(bar0_pci_addr & 0xFFFFFFFFu));
    if (rc != SM8250_PCIE_OK) return rc;
    if (is_64bit) {
        rc = sm8250_pcie_cfg_write32(pcie, bdf, PCI_BAR0_OFF + 4u, (uint32_t)(bar0_pci_addr >> 32));
        if (rc != SM8250_PCIE_OK) return rc;
    }
    pcie->ep_bar0_phys = bar0_pci_addr;

    uint32_t cmd = 0;
    rc = sm8250_pcie_cfg_read32(pcie, bdf, PCI_COMMAND_OFF, &cmd);
    if (rc != SM8250_PCIE_OK) return rc;
    cmd |= PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | PCI_COMMAND_INTX_DISABLE;
    rc = sm8250_pcie_cfg_write32(pcie, bdf, PCI_COMMAND_OFF, cmd);
    if (rc != SM8250_PCIE_OK) return rc;

    uint8_t msi_off = 0;
    if (find_pci_cap(pcie, bdf, PCI_CAP_ID_MSI, &msi_off) == SM8250_PCIE_OK) {
        uint32_t msi_ctrl = 0;
        rc = sm8250_pcie_cfg_read32(pcie, bdf, msi_off, &msi_ctrl);
        if (rc != SM8250_PCIE_OK) return rc;
        uint32_t msg_ctrl = (msi_ctrl >> 16) & 0xFFFFu;
        int msi_64bit = (msg_ctrl & (1u << 7)) != 0u;

        rc = sm8250_pcie_cfg_write32(pcie, bdf, (uint16_t)(msi_off + 4u),
                                     (uint32_t)(msi_doorbell_addr & 0xFFFFFFFFu));
        if (rc != SM8250_PCIE_OK) return rc;
        if (msi_64bit) {
            rc = sm8250_pcie_cfg_write32(pcie, bdf, (uint16_t)(msi_off + 8u),
                                         (uint32_t)(msi_doorbell_addr >> 32));
            if (rc != SM8250_PCIE_OK) return rc;
            rc = sm8250_pcie_cfg_write32(pcie, bdf, (uint16_t)(msi_off + 12u), msi_data_base);
        } else {
            rc = sm8250_pcie_cfg_write32(pcie, bdf, (uint16_t)(msi_off + 8u), msi_data_base);
        }
        if (rc != SM8250_PCIE_OK) return rc;

        // Enable all advertised MSI vectors (MME = MMC) so QCA6390 ER0 (msivec=1) & ER1 (msivec=2) are in-range.
        uint32_t mmc = (msg_ctrl >> 1) & 0x7u;
        msi_ctrl = (msi_ctrl & ~(0x7u << 20)) | (mmc << 20) | (1u << 16);
        rc = sm8250_pcie_cfg_write32(pcie, bdf, msi_off, msi_ctrl);
        if (rc != SM8250_PCIE_OK) return rc;
        pcie->ep_msi_cap_off = msi_off;
    }

    // Disable ASPM (L0s/L1), CLKREQ, cap MaxReadReq to 128B, and disable L1SS on EP.
    uint8_t exp_off = 0;
    if (find_pci_cap(pcie, bdf, PCI_CAP_ID_EXP, &exp_off) == SM8250_PCIE_OK) {
        uint32_t devctl = 0;
        rc = sm8250_pcie_cfg_read32(pcie, bdf, (uint16_t)(exp_off + PCI_EXP_DEVCTL_OFF), &devctl);
        if (rc != SM8250_PCIE_OK) return rc;
        rc = sm8250_pcie_cfg_write32(pcie, bdf, (uint16_t)(exp_off + PCI_EXP_DEVCTL_OFF),
                                     devctl & ~PCI_EXP_DEVCTL_READRQ_MASK);
        if (rc != SM8250_PCIE_OK) return rc;

        uint32_t lnkctl = 0;
        rc = sm8250_pcie_cfg_read32(pcie, bdf, (uint16_t)(exp_off + PCI_EXP_LNKCTL_OFF), &lnkctl);
        if (rc != SM8250_PCIE_OK) return rc;
        rc = sm8250_pcie_cfg_write32(pcie, bdf, (uint16_t)(exp_off + PCI_EXP_LNKCTL_OFF),
                                     lnkctl & ~PCI_EXP_LNKCTL_ASPM_CLKREQ_MASK);
        if (rc != SM8250_PCIE_OK) return rc;
    }

    {
        uint16_t ecap = 0x100u;
        for (unsigned step = 0u; step < 48u && ecap >= 0x100u && ecap <= 0xFF4u; ++step) {
            uint32_t ehdr = 0;
            rc = sm8250_pcie_cfg_read32(pcie, bdf, ecap, &ehdr);
            if (rc != SM8250_PCIE_OK || ehdr == 0u || ehdr == 0xFFFFFFFFu) break;
            if ((uint16_t)(ehdr & 0xFFFFu) == PCI_EXT_CAP_ID_L1SS) {
                uint32_t l1ss_ctl1 = 0;
                rc = sm8250_pcie_cfg_read32(pcie, bdf, (uint16_t)(ecap + PCI_L1SS_CTL1_OFF), &l1ss_ctl1);
                if (rc != SM8250_PCIE_OK) return rc;
                rc = sm8250_pcie_cfg_write32(pcie, bdf, (uint16_t)(ecap + PCI_L1SS_CTL1_OFF),
                                             l1ss_ctl1 & ~PCI_L1SS_CTL1_EN_MASK);
                if (rc != SM8250_PCIE_OK) return rc;
                break;
            }
            uint16_t next = (uint16_t)((ehdr >> 20) & 0xFFCu);
            if (next == 0u || next == ecap) break;
            ecap = next;
        }
    }

    return SM8250_PCIE_OK;
}
