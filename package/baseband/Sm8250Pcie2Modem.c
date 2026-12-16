// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8250 (kona) PCIe2 Root Complex, cmd-db/RSC VRM, GCC/GDSC, TLMM, QMP PHY, SMMU, DWC iATU/ECAM & SDX55M mdm0 sideband HAL for enuma.
#include "Sm8250Pcie2Modem.h"
#include <string.h>

#define PCIE2_PHY_POLL_LIMIT    1000u
#define PCIE2_LINK_POLL_LIMIT   5000u
#define GCC_POLL_LIMIT          500u
#define RSC_POLL_LIMIT          500u
#define PCI_CAP_ID_MSI          0x05u

struct pcie2_phy_reg_val {
    uint16_t off;
    uint8_t val;
    uint8_t delay_us;
};

// Complete 136-entry qcom,phy-sequence verified from .cache/firmware/fdt-live.dts (qcom,pcie@1c10000).
static const struct pcie2_phy_reg_val k_sm8250_pcie2_phy_seq[PCIE2_PHY_SEQ_LEN] = {
    { 0xA40u, 0x03u, 0u }, { 0x010u, 0x01u, 0u }, { 0x01Cu, 0x31u, 0u }, { 0x020u, 0x01u, 0u },
    { 0x024u, 0xDEu, 0u }, { 0x028u, 0x07u, 0u }, { 0x030u, 0x4Cu, 0u }, { 0x034u, 0x06u, 0u },
    { 0x048u, 0x90u, 0u }, { 0x058u, 0x0Fu, 0u }, { 0x074u, 0x06u, 0u }, { 0x078u, 0x06u, 0u },
    { 0x07Cu, 0x16u, 0u }, { 0x080u, 0x16u, 0u }, { 0x084u, 0x36u, 0u }, { 0x088u, 0x36u, 0u },
    { 0x094u, 0x08u, 0u }, { 0x0A4u, 0x42u, 0u }, { 0x0ACu, 0x0Au, 0u }, { 0x0B0u, 0x1Au, 0u },
    { 0x0B4u, 0x14u, 0u }, { 0x0B8u, 0x34u, 0u }, { 0x0BCu, 0x82u, 0u }, { 0x0C4u, 0x68u, 0u },
    { 0x0CCu, 0x55u, 0u }, { 0x0D0u, 0x55u, 0u }, { 0x0D4u, 0x03u, 0u }, { 0x0D8u, 0xABu, 0u },
    { 0x0DCu, 0xAAu, 0u }, { 0x0E0u, 0x02u, 0u }, { 0x10Cu, 0x02u, 0u }, { 0x110u, 0x24u, 0u },
    { 0x118u, 0xB4u, 0u }, { 0x11Cu, 0x03u, 0u }, { 0x154u, 0x34u, 0u }, { 0x158u, 0x01u, 0u },
    { 0x16Cu, 0x08u, 0u }, { 0x1ACu, 0xCAu, 0u }, { 0x1B0u, 0x1Eu, 0u }, { 0x1B4u, 0xA2u, 0u },
    { 0x1B8u, 0x18u, 0u }, { 0x1BCu, 0x11u, 0u }, { 0x23Cu, 0x11u, 0u }, { 0x284u, 0x75u, 0u },
    { 0x29Cu, 0x12u, 0u }, { 0x304u, 0x02u, 0u }, { 0x408u, 0x0Cu, 0u }, { 0x414u, 0x03u, 0u },
    { 0x434u, 0x7Fu, 0u }, { 0x444u, 0x70u, 0u }, { 0x460u, 0x30u, 0u }, { 0x4D4u, 0x04u, 0u },
    { 0x4D8u, 0x07u, 0u }, { 0x4DCu, 0x1Bu, 0u }, { 0x4E8u, 0x04u, 0u }, { 0x4ECu, 0x0Eu, 0u },
    { 0x4F0u, 0x4Au, 0u }, { 0x4F4u, 0x0Fu, 0u }, { 0x4F8u, 0xC0u, 0u }, { 0x4FCu, 0x00u, 0u },
    { 0x510u, 0x17u, 0u }, { 0x518u, 0x1Cu, 0u }, { 0x51Cu, 0x03u, 0u }, { 0x524u, 0x1Eu, 0u },
    { 0x570u, 0xBFu, 0u }, { 0x574u, 0x3Fu, 0u }, { 0x578u, 0xFFu, 0u }, { 0x57Cu, 0x7Fu, 0u },
    { 0x580u, 0x15u, 0u }, { 0x584u, 0x24u, 0u }, { 0x588u, 0xE4u, 0u }, { 0x58Cu, 0xECu, 0u },
    { 0x590u, 0x3Bu, 0u }, { 0x594u, 0x36u, 0u }, { 0x598u, 0xD4u, 0u }, { 0x59Cu, 0x54u, 0u },
    { 0x5A0u, 0xDBu, 0u }, { 0x5A4u, 0x3Bu, 0u }, { 0x5A8u, 0x31u, 0u }, { 0x5BCu, 0x0Cu, 0u },
    { 0x5B8u, 0x38u, 0u }, { 0x63Cu, 0x11u, 0u }, { 0x684u, 0x75u, 0u }, { 0x69Cu, 0x12u, 0u },
    { 0x704u, 0x20u, 0u }, { 0x808u, 0x0Cu, 0u }, { 0x814u, 0x03u, 0u }, { 0x834u, 0x7Fu, 0u },
    { 0x844u, 0x70u, 0u }, { 0x860u, 0x30u, 0u }, { 0x8D4u, 0x04u, 0u }, { 0x8D8u, 0x07u, 0u },
    { 0x8DCu, 0x1Bu, 0u }, { 0x8E8u, 0x04u, 0u }, { 0x8ECu, 0x0Eu, 0u }, { 0x8F0u, 0x4Au, 0u },
    { 0x8F4u, 0x0Fu, 0u }, { 0x8F8u, 0xC0u, 0u }, { 0x8FCu, 0x00u, 0u }, { 0x910u, 0x17u, 0u },
    { 0x918u, 0x1Cu, 0u }, { 0x91Cu, 0x03u, 0u }, { 0x924u, 0x1Eu, 0u }, { 0x970u, 0xBFu, 0u },
    { 0x974u, 0x3Fu, 0u }, { 0x978u, 0xFFu, 0u }, { 0x97Cu, 0x7Fu, 0u }, { 0x980u, 0x15u, 0u },
    { 0x984u, 0x24u, 0u }, { 0x988u, 0xE4u, 0u }, { 0x98Cu, 0xECu, 0u }, { 0x990u, 0x3Bu, 0u },
    { 0x994u, 0x36u, 0u }, { 0x998u, 0xD4u, 0u }, { 0x99Cu, 0x54u, 0u }, { 0x9A0u, 0xDBu, 0u },
    { 0x9A4u, 0x3Bu, 0u }, { 0x9A8u, 0x31u, 0u }, { 0x9BCu, 0x0Cu, 0u }, { 0x9B8u, 0x38u, 0u },
    { 0xADCu, 0x05u, 0u }, { 0xB88u, 0x77u, 0u }, { 0xB98u, 0x0Bu, 0u }, { 0xBA4u, 0x01u, 0u },
    { 0xBE0u, 0x0Fu, 0u }, { 0xE0Cu, 0x0Du, 0u }, { 0xE14u, 0x07u, 0u }, { 0xE1Cu, 0xC1u, 0u },
    { 0xE40u, 0x01u, 0u }, { 0xE48u, 0x01u, 0u }, { 0xE90u, 0x00u, 0u }, { 0xEB4u, 0x33u, 0u },
    { 0xEBCu, 0x00u, 0u }, { 0xEE0u, 0x58u, 0u }, { 0xA00u, 0x00u, 0u }, { 0xA44u, 0x03u, 0u },
};

static uint32_t rd32(const struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space space, uint32_t off) {
    return pcie->ops->mmio_read32(pcie->ops->ctx, space, off);
}

static void wr32(const struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space space, uint32_t off, uint32_t val) {
    pcie->ops->mmio_write32(pcie->ops->ctx, space, off, val);
}

static void delay_us(const struct sm8250_pcie2_modem *pcie, unsigned us) {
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

static int validate_pcie(const struct sm8250_pcie2_modem *pcie) {
    if (!pcie || !pcie->ops || !pcie->ops->mmio_read32 || !pcie->ops->mmio_write32) {
        return SM8250_PCIE2_ERR_PARAM;
    }
    return SM8250_PCIE2_OK;
}

static int is_valid_tlmm_tile(enum sm8250_pcie2_space tile) {
    return tile == SM8250_PCIE2_SPACE_TLMM_WEST ||
           tile == SM8250_PCIE2_SPACE_TLMM_SOUTH ||
           tile == SM8250_PCIE2_SPACE_TLMM_NORTH;
}

// --- cmd-db (0x80860000) & apps_rsc@18200000 VRM voting ---

static int cmd_db_id_eq(const uint8_t *id, const char *name) {
    for (unsigned i = 0; i < 8u; ++i) {
        if (id[i] != (uint8_t)name[i]) return 0;
        if (!name[i]) return 1;
    }
    return 1;
}

int sm8250_pcie2_cmd_db_lookup_addr(const uint8_t *db, size_t db_bytes, const char *name, uint32_t *out_addr) {
    if (!db || !name || !out_addr || db_bytes < 144u) return SM8250_PCIE2_ERR_PARAM;
    if (le32_at(db + 4u) != SM8250_CMD_DB_MAGIC) return SM8250_PCIE2_ERR_IO;

    for (unsigned s = 0; s < 8u; ++s) {
        const uint8_t *rec = db + 8u + s * 16u;
        uint16_t slv_id = le16_at(rec + 0u);
        uint16_t hdr_off = le16_at(rec + 2u);
        uint16_t cnt = le16_at(rec + 6u);
        if (slv_id == 0u) break;

        size_t entries_at = 144u + (size_t)hdr_off;
        if (entries_at > db_bytes || (size_t)cnt * 24u > db_bytes - entries_at) {
            return SM8250_PCIE2_ERR_IO;
        }
        for (uint16_t i = 0; i < cnt; ++i) {
            const uint8_t *ent = db + entries_at + (size_t)i * 24u;
            if (cmd_db_id_eq(ent, name)) {
                *out_addr = le32_at(ent + 16u);
                return SM8250_PCIE2_OK;
            }
        }
    }
    return SM8250_PCIE2_ERR_NODEV;
}

int sm8250_pcie2_rsc_vrm_vote(struct sm8250_pcie2_modem *pcie, uint32_t vrm_addr, uint32_t millivolts, int enable) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK || vrm_addr == 0u) return SM8250_PCIE2_ERR_PARAM;

    const uint32_t tcs = SM8250_RSC_TCS_OFFSET;
    uint32_t ncmds = (millivolts > 0u && enable) ? 2u : 1u;

    int idle = 0;
    for (unsigned i = 0; i < RSC_POLL_LIMIT; ++i) {
        if ((rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_STATUS) & 1u) != 0u) {
            idle = 1;
            break;
        }
        delay_us(pcie, 10u);
    }
    if (!idle) return SM8250_PCIE2_ERR_TIMEOUT;

    // Match verified SM8250 AMC sequence (package/wifi/Sm8250Pcie.c): disable CMD_EN,
    // enable TCS0 IRQ, clear IRQ_CLR, program VRM_VOLTAGE before VRM_ENABLE, toggle AMC_EN + AMC_TRIG (BIT(24)).
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD_EN, 0u);
    uint32_t irq_en = rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN, irq_en | 1u);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_CLR, 1u);

    if (ncmds == 2u) {
        wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_MSGID, 0x00010108u);
        wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_ADDR, vrm_addr + SM8250_VRM_VOLTAGE_OFF);
        wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_DATA, millivolts);
        wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_MSGID + SM8250_RSC_TCS_CMD_STRIDE, 0x00010108u);
        wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_ADDR + SM8250_RSC_TCS_CMD_STRIDE,
             vrm_addr + SM8250_VRM_ENABLE_OFF);
        wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_DATA + SM8250_RSC_TCS_CMD_STRIDE, 1u);
    } else {
        wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_MSGID, 0x00010108u);
        wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_ADDR, vrm_addr + SM8250_VRM_ENABLE_OFF);
        wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_DATA, enable ? 1u : 0u);
    }

    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD_EN, (1u << ncmds) - 1u);
    uint32_t ctrl = rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL);
    ctrl &= ~(1u << 24);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, ctrl);
    ctrl &= ~(1u << 16);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, ctrl);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, (1u << 16));
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, (1u << 16) | (1u << 24));

    int done = 0;
    for (unsigned i = 0; i < RSC_POLL_LIMIT; ++i) {
        if (rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_STS) & 1u) {
            done = 1;
            break;
        }
        delay_us(pcie, 10u);
    }
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_CLR, 1u);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD_EN, 0u);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN,
         rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN) & ~1u);
    return done ? SM8250_PCIE2_OK : SM8250_PCIE2_ERR_TIMEOUT;
}

int sm8250_pcie2_rsc_arc_vote(struct sm8250_pcie2_modem *pcie, uint32_t arc_addr, uint32_t corner_level) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK || arc_addr == 0u) return SM8250_PCIE2_ERR_PARAM;

    const uint32_t tcs = SM8250_RSC_TCS_OFFSET;
    int idle = 0;
    for (unsigned i = 0; i < RSC_POLL_LIMIT; ++i) {
        if ((rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_STATUS) & 1u) != 0u) {
            idle = 1;
            break;
        }
        delay_us(pcie, 10u);
    }
    if (!idle) return SM8250_PCIE2_ERR_TIMEOUT;

    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD_EN, 0u);
    uint32_t irq_en = rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN, irq_en | 1u);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_CLR, 1u);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_MSGID, 0x00010108u);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_ADDR, arc_addr);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD0_DATA, corner_level);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD_EN, 1u);

    uint32_t ctrl = rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL);
    ctrl &= ~(1u << 24);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, ctrl);
    ctrl &= ~(1u << 16);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, ctrl);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, (1u << 16));
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CTRL, (1u << 16) | (1u << 24));

    int done = 0;
    for (unsigned i = 0; i < RSC_POLL_LIMIT; ++i) {
        if (rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_STS) & 1u) {
            done = 1;
            break;
        }
        delay_us(pcie, 10u);
    }
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_CLR, 1u);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_CMD_EN, 0u);
    wr32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN,
         rd32(pcie, SM8250_PCIE2_SPACE_RSC, tcs + SM8250_RSC_TCS_IRQ_EN) & ~1u);
    return done ? SM8250_PCIE2_OK : SM8250_PCIE2_ERR_TIMEOUT;
}

static uint32_t sm8250_pcie2_cmd_db_arc_hlvl(const uint8_t *db, size_t db_bytes, const char *name, uint16_t target_vlvl) {
    if (!db || !name || db_bytes < 144u) return 4u;
    if (le32_at(db + 4u) != SM8250_CMD_DB_MAGIC) return 4u;
    for (unsigned s = 0; s < 8u; ++s) {
        const uint8_t *rec = db + 8u + s * 16u;
        uint16_t slv_id = le16_at(rec + 0u);
        uint16_t hdr_off = le16_at(rec + 2u);
        uint16_t data_off = le16_at(rec + 4u);
        uint16_t cnt = le16_at(rec + 6u);
        if (slv_id == 0u) break;
        size_t entries_at = 144u + (size_t)hdr_off;
        if (entries_at > db_bytes || (size_t)cnt * 24u > db_bytes - entries_at) break;
        for (uint16_t i = 0; i < cnt; ++i) {
            const uint8_t *ent = db + entries_at + (size_t)i * 24u;
            if (!cmd_db_id_eq(ent, name)) continue;
            uint16_t aux_len = le16_at(ent + 20u);
            uint16_t aux_off = le16_at(ent + 22u);
            size_t aux_at = 144u + (size_t)data_off + (size_t)aux_off;
            if (aux_len >= 2u && aux_at <= db_bytes && aux_len <= db_bytes - aux_at) {
                uint32_t n = aux_len / 2u;
                uint32_t best = 0u;
                for (uint32_t k = 0; k < n; ++k) {
                    uint16_t v = le16_at(db + aux_at + (size_t)k * 2u);
                    if (v != 0u) best = k;
                    if (v >= target_vlvl) return k;
                }
                if (best > 0u) return best;
            }
            return 4u;
        }
    }
    return 4u;
}

int sm8250_pcie2_power_rails_enable(struct sm8250_pcie2_modem *pcie, const uint8_t *cmd_db, size_t cmd_db_bytes, int enable) {
    struct pcie2_rail {
        const char *name;
        uint32_t mv_or_lvl;
        int is_arc;
    };
    // Verified against .cache/firmware/fdt-live.dts (qcom,pcie@1c10000: vreg-0p9=pm8150_l5, vreg-1p8=pm8150_l9, vreg-cx=pm8150_s3_level).
    static const struct pcie2_rail k_rails[] = {
        { "ldoa5",  880u,   0 }, // pm8150_l5: 0.88V VRM (0xd6d80 uV)
        { "ldoa9",  1200u,  0 }, // pm8150_l9: 1.2V VRM (0x124f80 uV)
        { "cx.lvl", 0x100u, 1 }, // pm8150_s3_level: ARC corner vlvl=0x100 (NOM) -> translated to 4-bit hlvl
    };
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK) return rc;
    // ldoa5, ldoa9 and cx.lvl are shared rails; never disable them on teardown.
    if (!enable) return SM8250_PCIE2_OK;

    for (size_t i = 0; i < sizeof(k_rails) / sizeof(k_rails[0]); ++i) {
        pcie->init_substep = 0x10000000u | (uint32_t)i;
        uint32_t addr = 0u;
        rc = sm8250_pcie2_cmd_db_lookup_addr(cmd_db, cmd_db_bytes, k_rails[i].name, &addr);
        if (rc != SM8250_PCIE2_OK) return rc;
        if (k_rails[i].is_arc) {
            uint32_t hlvl = sm8250_pcie2_cmd_db_arc_hlvl(cmd_db, cmd_db_bytes, k_rails[i].name,
                                                         (uint16_t)k_rails[i].mv_or_lvl);
            rc = sm8250_pcie2_rsc_arc_vote(pcie, addr, hlvl);
        } else {
            rc = sm8250_pcie2_rsc_vrm_vote(pcie, addr, k_rails[i].mv_or_lvl, 1);
        }
        if (rc != SM8250_PCIE2_OK) return rc;
    }
    return SM8250_PCIE2_OK;
}

// --- GCC GDSC, BCR resets & PCIe2 clock branches ---

static int enable_cbcr(const struct sm8250_pcie2_modem *pcie, uint32_t cbcr_off, int wait_halt) {
    uint32_t val = rd32(pcie, SM8250_PCIE2_SPACE_GCC, cbcr_off);
    val |= SM8250_GCC_CBCR_CLK_ENABLE;
    wr32(pcie, SM8250_PCIE2_SPACE_GCC, cbcr_off, val);
    if (!wait_halt) return SM8250_PCIE2_OK;

    for (unsigned i = 0; i < GCC_POLL_LIMIT; ++i) {
        if ((rd32(pcie, SM8250_PCIE2_SPACE_GCC, cbcr_off) & SM8250_GCC_CBCR_CLK_OFF) == 0u) {
            return SM8250_PCIE2_OK;
        }
        delay_us(pcie, 10u);
    }
    return SM8250_PCIE2_ERR_TIMEOUT;
}

static int wait_cbcr_unhalted(const struct sm8250_pcie2_modem *pcie, uint32_t cbcr_off) {
    for (unsigned i = 0; i < GCC_POLL_LIMIT; ++i) {
        if ((rd32(pcie, SM8250_PCIE2_SPACE_GCC, cbcr_off) & SM8250_GCC_CBCR_CLK_OFF) == 0u) {
            return SM8250_PCIE2_OK;
        }
        delay_us(pcie, 10u);
    }
    return SM8250_PCIE2_ERR_TIMEOUT;
}

int sm8250_pcie2_gcc_power_and_clocks(struct sm8250_pcie2_modem *pcie, int enable) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK) return rc;

    const uint32_t pcie2_vote_mask =
        SM8250_GCC_PCIE2_SLV_Q2A_VOTE |
        SM8250_GCC_PCIE2_SLV_AXI_VOTE |
        SM8250_GCC_PCIE2_MSTR_AXI_VOTE |
        SM8250_GCC_PCIE2_CFG_AHB_VOTE |
        SM8250_GCC_PCIE2_AUX_VOTE;

    if (!enable) {
        // Only disable PCIe2-private branches/resets/GDSC; keep shared TBU & REFGEN clocks active.
        uint32_t vote = rd32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_2);
        wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_2,
             vote & ~(pcie2_vote_mask | SM8250_GCC_PCIE2_PIPE_VOTE));
        wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_BCR_OFF, SM8250_GCC_BCR_BLK_ARES);
        wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_PHY_BCR_OFF, SM8250_GCC_BCR_BLK_ARES);
        uint32_t gdsc = rd32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_GDSC_OFF);
        wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_GDSC_OFF, gdsc | SM8250_GCC_GDSC_SW_COLLAPSE);
        return SM8250_PCIE2_OK;
    }

    uint32_t gdsc = rd32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_GDSC_OFF);
    wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_GDSC_OFF, gdsc & ~SM8250_GCC_GDSC_SW_COLLAPSE);
    int gdsc_on = 0;
    for (unsigned i = 0; i < GCC_POLL_LIMIT; ++i) {
        if (rd32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_GDSC_OFF) & SM8250_GCC_GDSC_PWR_ON) {
            gdsc_on = 1;
            break;
        }
        delay_us(pcie, 10u);
    }
    if (!gdsc_on) return SM8250_PCIE2_ERR_TIMEOUT;

    wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_BCR_OFF, SM8250_GCC_BCR_BLK_ARES);
    wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_PHY_BCR_OFF, SM8250_GCC_BCR_BLK_ARES);
    delay_us(pcie, 20u);
    wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_PHY_BCR_OFF, 0u);
    wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_PCIE2_BCR_OFF, 0u);

    // Enable QMP PCIe2 modem reference clock (gcc_pcie_mdm_clkref_en @ 0x8C00C BIT(0)).
    (void)enable_cbcr(pcie, SM8250_GCC_PCIE_MDM_CLKREF_EN, 0);

    static const uint32_t shared_cbcrs[] = {
        SM8250_GCC_AGGRE_PCIE_TBU_CBCR,
        SM8250_GCC_DDRSS_PCIE_TBU_CBCR,
        SM8250_GCC_PCIE_PHY_REFGEN_CBCR,
    };
    for (size_t i = 0; i < sizeof(shared_cbcrs) / sizeof(shared_cbcrs[0]); ++i) {
        pcie->init_substep = 0x21000000u | ((uint32_t)i << 16) | (shared_cbcrs[i] & 0xFFFFu);
        rc = enable_cbcr(pcie, shared_cbcrs[i], 1);
        if (rc != SM8250_PCIE2_OK) return rc;
    }

    uint32_t vote = rd32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_2);
    wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_2, vote | pcie2_vote_mask);

    static const uint32_t pcie2_cbcrs[] = {
        SM8250_GCC_PCIE2_SLV_Q2A_CBCR,
        SM8250_GCC_PCIE2_SLV_AXI_CBCR,
        SM8250_GCC_PCIE2_MSTR_AXI_CBCR,
        SM8250_GCC_PCIE2_CFG_AHB_CBCR,
        SM8250_GCC_PCIE2_AUX_CBCR,
    };
    for (size_t i = 0; i < sizeof(pcie2_cbcrs) / sizeof(pcie2_cbcrs[0]); ++i) {
        rc = wait_cbcr_unhalted(pcie, pcie2_cbcrs[i]);
        if (rc != SM8250_PCIE2_OK) return rc;
    }

    // Note: PCIE2_PIPE_CLK is enabled after QMP PHY initialization & lock in sm8250_pcie2_init().
    return SM8250_PCIE2_OK;
}

// --- TLMM ---

enum sm8250_pcie2_space sm8250_pcie2_tlmm_find_tile(struct sm8250_pcie2_modem *pcie, unsigned pin) {
    if (validate_pcie(pcie) == SM8250_PCIE2_OK && pin < 181u) {
        static const enum sm8250_pcie2_space k_tiles[3] = {
            SM8250_PCIE2_SPACE_TLMM_WEST,
            SM8250_PCIE2_SPACE_TLMM_SOUTH,
            SM8250_PCIE2_SPACE_TLMM_NORTH,
        };
        uint32_t id_off = (uint32_t)pin * SM8250_TLMM_GPIO_STRIDE + SM8250_TLMM_GPIO_ID_STATUS_OFF;
        for (unsigned i = 0u; i < 3u; ++i) {
            uint32_t st = rd32(pcie, k_tiles[i], id_off);
            if (st != 0xFFFFFFFFu && (st & 1u) != 0u) {
                return k_tiles[i];
            }
        }
    }
    if (pin == SM8250_PCIE2_GPIO_PERST || pin == SM8250_PCIE2_GPIO_CLKREQ || pin == SM8250_PCIE2_GPIO_WAKE) {
        return SM8250_PCIE2_SPACE_TLMM_NORTH;
    }
    return SM8250_PCIE2_SPACE_TLMM_SOUTH;
}

int sm8250_pcie2_tlmm_config_gpio_drv(struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space tile,
                                      unsigned pin, uint32_t func, uint32_t pull, uint32_t drv,
                                      int output, int level) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK || pin >= 181u || !is_valid_tlmm_tile(tile)) {
        return SM8250_PCIE2_ERR_PARAM;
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
    return SM8250_PCIE2_OK;
}

int sm8250_pcie2_tlmm_config_gpio(struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space tile,
                                  unsigned pin, uint32_t func, uint32_t pull, int output, int level) {
    return sm8250_pcie2_tlmm_config_gpio_drv(pcie, tile, pin, func, pull,
                                             SM8250_TLMM_CFG_DRV_2MA, output, level);
}

int sm8250_pcie2_tlmm_set_gpio(struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space tile,
                               unsigned pin, int level) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK || pin >= 181u || !is_valid_tlmm_tile(tile)) {
        return SM8250_PCIE2_ERR_PARAM;
    }
    uint32_t base = (uint32_t)pin * SM8250_TLMM_GPIO_STRIDE;
    wr32(pcie, tile, base + SM8250_TLMM_GPIO_IN_OUT_OFF,
         level ? SM8250_TLMM_GPIO_OUT_BIT : 0u);
    return SM8250_PCIE2_OK;
}

int sm8250_pcie2_tlmm_get_gpio(struct sm8250_pcie2_modem *pcie, enum sm8250_pcie2_space tile,
                               unsigned pin, int *out_level) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK || pin >= 181u || !out_level || !is_valid_tlmm_tile(tile)) {
        return SM8250_PCIE2_ERR_PARAM;
    }
    uint32_t base = (uint32_t)pin * SM8250_TLMM_GPIO_STRIDE;
    uint32_t v = rd32(pcie, tile, base + SM8250_TLMM_GPIO_IN_OUT_OFF);
    *out_level = (v & SM8250_TLMM_GPIO_IN_BIT) ? 1 : 0;
    return SM8250_PCIE2_OK;
}

// --- SMMU-500 dynamic free-slot allocation ---

static int smmu_slot_is_valid(uint32_t id0, uint32_t smr, uint32_t s2cr) {
    int exids = (int)((id0 >> 8) & 1u);
    return exids ? ((s2cr & SM8250_SMMU_S2CR_EXIDVALID) != 0u)
                 : ((smr & SM8250_SMMU_SMR_VALID) != 0u);
}

int sm8250_pcie2_smmu_attach_rc_and_ep(struct sm8250_pcie2_modem *pcie, uint16_t rc_sid, uint16_t ep_sid,
                                       uint8_t cb_idx, int bypass) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK) return rc;

    uint32_t id0 = rd32(pcie, SM8250_PCIE2_SPACE_SMMU, SM8250_SMMU_ID0_OFF);
    unsigned nsmr = id0 & 0xFFu;
    if (nsmr == 0u || nsmr > SM8250_SMMU_MAX_SMR) nsmr = SM8250_SMMU_MAX_SMR;
    int exids = (int)((id0 >> 8) & 1u);

    // If UEFI ArmSmmuDetachLib already bound rc_sid & ep_sid (e.g. to CB7 in TRANS mode),
    // reuse those SMR/S2CR slots directly without touching GR0 (QCOM SM8250 forbids S2CR BYPASS).
    int rc_existing = -1;
    int ep_existing = -1;
    uint8_t existing_cb = cb_idx;
    for (unsigned n = 0u; n < nsmr; ++n) {
        uint32_t smr = rd32(pcie, SM8250_PCIE2_SPACE_SMMU, SM8250_SMMU_SMR(n));
        uint32_t s2cr = rd32(pcie, SM8250_PCIE2_SPACE_SMMU, SM8250_SMMU_S2CR(n));
        if (smmu_slot_is_valid(id0, smr, s2cr) && (((s2cr >> 16) & 3u) == 0u || ((s2cr >> 16) & 3u) == 1u)) {
            uint16_t sid = (uint16_t)(smr & 0x7FFFu);
            if (sid == rc_sid && rc_existing < 0) {
                rc_existing = (int)n;
                if (((s2cr >> 16) & 3u) == 0u) existing_cb = (uint8_t)(s2cr & 0xFFu);
            } else if (sid == ep_sid && ep_existing < 0) {
                ep_existing = (int)n;
                if (((s2cr >> 16) & 3u) == 0u) existing_cb = (uint8_t)(s2cr & 0xFFu);
            }
        }
    }
    if (rc_existing >= 0 && ep_existing >= 0) {
        pcie->smmu_rc_slot = (uint32_t)rc_existing;
        pcie->smmu_ep_slot = (uint32_t)ep_existing;
        pcie->smmu_cb_idx = existing_cb;
        pcie->smmu_configured = 1;
        return SM8250_PCIE2_OK;
    }

    for (unsigned n = 0u; n < nsmr; ++n) {
        uint32_t s2cr = rd32(pcie, SM8250_PCIE2_SPACE_SMMU, SM8250_SMMU_S2CR(n));
        if (((s2cr >> 16) & 3u) == 2u && s2cr != SM8250_SMMU_S2CR_IDLE_CLEAN) {
            wr32(pcie, SM8250_PCIE2_SPACE_SMMU, SM8250_SMMU_S2CR(n), SM8250_SMMU_S2CR_IDLE_CLEAN);
        }
    }

    unsigned slots[2] = { 0u, 0u };
    unsigned found = 0u;
    for (unsigned n = 0u; n < nsmr && found < 2u; ++n) {
        uint32_t smr = rd32(pcie, SM8250_PCIE2_SPACE_SMMU, SM8250_SMMU_SMR(n));
        uint32_t s2cr = rd32(pcie, SM8250_PCIE2_SPACE_SMMU, SM8250_SMMU_S2CR(n));
        if (!smmu_slot_is_valid(id0, smr, s2cr) && ((s2cr >> 16) & 3u) == 2u) {
            slots[found++] = n;
        }
    }
    if (found < 2u) return SM8250_PCIE2_ERR_NOMEM;

    const uint16_t sids[2] = { rc_sid, ep_sid };
    for (unsigned i = 0u; i < 2u; ++i) {
        uint32_t smr_val = (exids ? 0u : SM8250_SMMU_SMR_VALID) | (uint32_t)sids[i];
        uint32_t s2cr_val = (bypass ? SM8250_SMMU_S2CR_TYPE_BYPASS
                                    : (SM8250_SMMU_S2CR_TYPE_TRANS | (uint32_t)cb_idx)) |
                            (exids ? SM8250_SMMU_S2CR_EXIDVALID : 0u);
        wr32(pcie, SM8250_PCIE2_SPACE_SMMU, SM8250_SMMU_SMR(slots[i]), smr_val);
        wr32(pcie, SM8250_PCIE2_SPACE_SMMU, SM8250_SMMU_S2CR(slots[i]), s2cr_val);
    }

    pcie->smmu_rc_slot = slots[0];
    pcie->smmu_ep_slot = slots[1];
    pcie->smmu_cb_idx = cb_idx;
    pcie->smmu_configured = 1;
    return SM8250_PCIE2_OK;
}

int sm8250_pcie2_program_iatu_outbound(struct sm8250_pcie2_modem *pcie, unsigned idx,
                                       uint8_t type, uint64_t cpu_addr,
                                       uint64_t pci_addr, uint32_t size) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK || idx >= 8u || size == 0u) {
        return SM8250_PCIE2_ERR_PARAM;
    }

    uint32_t base = idx * PCIE_IATU_REGION_STRIDE;
    uint64_t limit = cpu_addr + (uint64_t)(size - 1u);

    wr32(pcie, SM8250_PCIE2_SPACE_IATU, base + PCIE_IATU_OUTBOUND_LWR_BASE, (uint32_t)(cpu_addr & 0xFFFFFFFFu));
    wr32(pcie, SM8250_PCIE2_SPACE_IATU, base + PCIE_IATU_OUTBOUND_UPR_BASE, (uint32_t)(cpu_addr >> 32));
    wr32(pcie, SM8250_PCIE2_SPACE_IATU, base + PCIE_IATU_OUTBOUND_LIMIT, (uint32_t)(limit & 0xFFFFFFFFu));
    wr32(pcie, SM8250_PCIE2_SPACE_IATU, base + PCIE_IATU_OUTBOUND_LWR_TARGET, (uint32_t)(pci_addr & 0xFFFFFFFFu));
    wr32(pcie, SM8250_PCIE2_SPACE_IATU, base + PCIE_IATU_OUTBOUND_UPR_TARGET, (uint32_t)(pci_addr >> 32));
    wr32(pcie, SM8250_PCIE2_SPACE_IATU, base + PCIE_IATU_OUTBOUND_CTRL1, (uint32_t)type & 0x1Fu);
    wr32(pcie, SM8250_PCIE2_SPACE_IATU, base + PCIE_IATU_OUTBOUND_CTRL2, PCIE_IATU_CTRL2_ENABLE);

    (void)rd32(pcie, SM8250_PCIE2_SPACE_IATU, base + PCIE_IATU_OUTBOUND_CTRL2);
    return SM8250_PCIE2_OK;
}

// --- SDX55M mdm0 sideband handshake ---

int sm8250_pcie2_mdm_is_errfatal(const struct sm8250_pcie2_modem *pcie) {
    if (!pcie || !pcie->ops || !pcie->ops->gpio_get) return 0;
    return pcie->ops->gpio_get(pcie->ops->ctx, SM8250_MDM_GPIO_MDM2AP_ERRFATAL) != 0;
}

int sm8250_pcie2_mdm_power_on(struct sm8250_pcie2_modem *pcie, unsigned status_poll_limit) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK) return rc;
    if (status_poll_limit == 0u) status_poll_limit = 3000u; // >= 3s

    if (pcie->ops->gpio_set) {
        (void)pcie->ops->gpio_set(pcie->ops->ctx, SM8250_MDM_GPIO_AP2MDM_ERRFATAL, 0);
        (void)pcie->ops->gpio_set(pcie->ops->ctx, SM8250_MDM_GPIO_AP2MDM_STATUS, 1);
    }

    if (pcie->ops->gpio_get) {
        for (unsigned i = 0u; i < status_poll_limit; ++i) {
            if (pcie->ops->gpio_get(pcie->ops->ctx, SM8250_MDM_GPIO_MDM2AP_ERRFATAL) != 0) {
                return SM8250_PCIE2_ERR_MODEM_FATAL;
            }
            if (pcie->ops->gpio_get(pcie->ops->ctx, SM8250_MDM_GPIO_MDM2AP_STATUS) != 0) {
                pcie->mdm_ready = 1;
                return SM8250_PCIE2_OK;
            }
            delay_us(pcie, 1000u);
        }
        return SM8250_PCIE2_ERR_TIMEOUT;
    }

    pcie->mdm_ready = 1;
    return SM8250_PCIE2_OK;
}

int sm8250_pcie2_init(struct sm8250_pcie2_modem *pcie, const struct sm8250_pcie2_ops *ops) {
    if (!pcie || !ops || !ops->mmio_read32 || !ops->mmio_write32) {
        return SM8250_PCIE2_ERR_PARAM;
    }
    int saved_smmu = pcie->smmu_configured;
    int saved_mdm_ready = pcie->mdm_ready;
    uint32_t saved_rc_slot = pcie->smmu_rc_slot;
    uint32_t saved_ep_slot = pcie->smmu_ep_slot;
    uint8_t saved_cb_idx = pcie->smmu_cb_idx;

    memset(pcie, 0, sizeof(*pcie));
    pcie->ops = ops;
    pcie->smmu_configured = saved_smmu;
    pcie->mdm_ready = saved_mdm_ready;
    pcie->smmu_rc_slot = saved_rc_slot;
    pcie->smmu_ep_slot = saved_ep_slot;
    pcie->smmu_cb_idx = saved_cb_idx;
    pcie->last_bdf = 0xFFFFFFFFu;

    // Assert PERST# low and configure CLKREQ/WAKE before power rails & clocks.
    if (ops->gpio_set) {
        (void)ops->gpio_set(ops->ctx, SM8250_PCIE2_GPIO_PERST, 0);
        (void)ops->gpio_set(ops->ctx, SM8250_PCIE2_GPIO_CLKREQ, 1);
        (void)ops->gpio_set(ops->ctx, SM8250_PCIE2_GPIO_WAKE, 0);
    }

    if (ops->regulator_enable) {
        int rc = ops->regulator_enable(ops->ctx, 1);
        if (rc != 0) return rc;
    }
    if (ops->clock_enable) {
        int rc = ops->clock_enable(ops->ctx, 1);
        if (rc != 0) return rc;
    }
    delay_us(pcie, 1000u);

    uint32_t val = rd32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_SYS_CTRL);
    val &= ~(1u << 29); // clear MAC_PHY_POWERDOWN_IN_P2_D_MUX_EN (qcom_pcie_init_2_7_0)
    val |= PCIE_PARF_SYS_CTRL_CORE_CLK_CGC;
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_SYS_CTRL, val);

    // PARF_MHI_CLOCK_RESET_CTRL (0x174) |= BYPASS (BIT(4)), matching qcom_pcie_init_2_7_0.
    val = rd32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_MHI_CLK_RST_CTRL);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_MHI_CLK_RST_CTRL, val | (1u << 4));

    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_DEVICE_TYPE, PCIE_PARF_DEVICE_TYPE_RC);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_DBI_BASE_ADDR, (uint32_t)SM8250_PCIE2_DM_CORE_PHYS);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_SLV_ADDR_SPACE_SIZE, PCIE_PARF_SLV_ADDR_SPACE_64M);
    // SM8250 (qcom_pcie 2.7.0) requires V2 64-bit DBI, ATU & SLV_ADDR_SPACE_SIZE registers.
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_DBI_BASE_ADDR_V2, (uint32_t)SM8250_PCIE2_DM_CORE_PHYS);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_DBI_BASE_ADDR_V2_HI, 0u);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_ATU_BASE_ADDR, (uint32_t)SM8250_PCIE2_IATU_PHYS);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_ATU_BASE_ADDR_HI, 0u);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_SLV_ADDR_SPACE_V2, 0u);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_SLV_ADDR_SPACE_V2_HI, 0x80000000u);
    // PARF_PM_CTRL (0x20) &= ~BIT(5) (REQ_EXIT_L1_EN) & PARF_AXI_MSTR_WR_ADDR_HALT_V2 (0x1A8) |= BIT(31).
    val = rd32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_PM_CTRL);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_PM_CTRL, val & ~(1u << 5));
    val = rd32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_AXI_MSTR_WR_HALT_V2);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_AXI_MSTR_WR_HALT_V2, val | (1u << 31));
    // PARF_NO_SNOOP_OVERRIDE (0x3D4): force coherent snoop matching SMMU CB7 MAIR0[0]=0xFF.
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_NO_SNOOP_OVERRIDE, (1u << 1) | (1u << 3));
    // PARF_SID_OFFSET (0x234) is an additive offset on top of hardwired PCIe2 base SID (0x1D00).
    // Must be 0 (writing 0x1D00 shifts DMA SIDs to 0x3A01 -> SMMU fault).
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_SID_OFFSET, 0u);
    // SM8250 (qcom_pcie_config_sid_1_9_0): zero 256-entry CRC8 table at PARF+0x2000,
    // clear BDF_TO_SID_BYPASS (0x2C00 BIT(0)), and map EP BDF 0x0100 -> SID offset 1 (0x1D01).
    {
        for (unsigned i = 0u; i < 256u; ++i) {
            wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_BDF_TO_SID_TABLE + i * 4u, 0u);
        }
        uint32_t bdf_cfg = rd32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_BDF_TO_SID_CFG);
        wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_BDF_TO_SID_CFG, bdf_cfg & ~1u);
        uint8_t crc = 0u;
        const uint8_t bdf_bytes[2] = { 0x01u, 0x00u };
        for (unsigned bi = 0u; bi < 2u; ++bi) {
            crc ^= bdf_bytes[bi];
            for (unsigned bit = 0u; bit < 8u; ++bit) {
                crc = (crc & 0x80u) ? (uint8_t)((crc << 1) ^ 0x07u) : (uint8_t)(crc << 1);
            }
        }
        wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_BDF_TO_SID_TABLE + (uint32_t)crc * 4u,
             (0x0100u << 16) | (1u << 8));
    }
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_BDF_TRANSLATE_CFG,
         ((uint32_t)SM8250_PCIE2_SMMU_SID_EP << 16) | 0x0100u);

    val = rd32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_PHY_CTRL);
    val &= ~PCIE_PARF_PHY_CTRL_PWR_DWN;
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_PHY_CTRL, val);

    val = rd32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_PHY_REFCLK);
    val |= PCIE_PARF_PHY_REFCLK_SSP_EN;
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_PHY_REFCLK, val);

    // Enable PCIE2 PIPE clock (BRANCH_HALT_SKIP) before polling QMP PHY PCS_READY, matching phy-qcom-qmp-pcie.c.
    uint32_t pipe_vote = rd32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_2);
    wr32(pcie, SM8250_PCIE2_SPACE_GCC, SM8250_GCC_APCS_CLK_ENA_VOTE_2,
         pipe_vote | SM8250_GCC_PCIE2_PIPE_VOTE);
    (void)enable_cbcr(pcie, SM8250_GCC_PCIE2_PIPE_CBCR, 0);

    for (size_t i = 0; i < PCIE2_PHY_SEQ_LEN; ++i) {
        wr32(pcie, SM8250_PCIE2_SPACE_PHY, k_sm8250_pcie2_phy_seq[i].off,
             k_sm8250_pcie2_phy_seq[i].val);
        if (k_sm8250_pcie2_phy_seq[i].delay_us) {
            delay_us(pcie, k_sm8250_pcie2_phy_seq[i].delay_us);
        }
    }

    int phy_ready = 0;
    uint32_t last_phy_st = 0u;
    for (unsigned i = 0; i < PCIE2_PHY_POLL_LIMIT; ++i) {
        last_phy_st = rd32(pcie, SM8250_PCIE2_SPACE_PHY, PCIE2_PHY_STATUS_OFF);
        if ((last_phy_st & PCIE2_PHY_STATUS_READY_BIT) == 0u) {
            phy_ready = 1;
            break;
        }
        delay_us(pcie, 100u);
    }
    if (!phy_ready) {
        pcie->init_substep = 0x40000000u | (last_phy_st & 0x0FFFFFFFu);
        return SM8250_PCIE2_ERR_TIMEOUT;
    }

    uint32_t misc = rd32(pcie, SM8250_PCIE2_SPACE_DM_CORE, PCIE_MISC_CONTROL_1_OFF);
    wr32(pcie, SM8250_PCIE2_SPACE_DM_CORE, PCIE_MISC_CONTROL_1_OFF, misc | PCIE_DBI_RO_WR_EN);
    // Clear RC BAR0/BAR1 and set PCI-to-PCI bridge class (matching dw_pcie_setup_rc) so inbound DMA never hits RC BARs.
    wr32(pcie, SM8250_PCIE2_SPACE_DM_CORE, 0x0008u, 0x06040000u);
    wr32(pcie, SM8250_PCIE2_SPACE_DM_CORE, 0x0010u, 0x00000004u);
    wr32(pcie, SM8250_PCIE2_SPACE_DM_CORE, 0x0014u, 0x00000000u);
    wr32(pcie, SM8250_PCIE2_SPACE_DM_CORE, PCI_PRIMARY_BUS_OFF, 0x00010100u);
    uint32_t mem_base_lim = ((uint32_t)((SM8250_PCIE2_MEM_PHYS + SM8250_PCIE2_MEM_SIZE - 1u) >> 16) << 16) |
                            ((uint32_t)(SM8250_PCIE2_MEM_PHYS >> 16) & 0xFFF0u);
    wr32(pcie, SM8250_PCIE2_SPACE_DM_CORE, PCI_MEMORY_BASE_OFF, mem_base_lim);
    wr32(pcie, SM8250_PCIE2_SPACE_DM_CORE, PCI_COMMAND_OFF,
         PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | PCI_COMMAND_IO);
    // Train PCIe2 at Gen1 (2.5 GT/s) via DBI LNKCTL2 (0xA0) for reliable SDX55M bring-up (matches Sm8250Pcie.c).
    {
        uint32_t lnkctl2 = rd32(pcie, SM8250_PCIE2_SPACE_DM_CORE, PCIE_CAP_LNKCTL2_OFF);
        wr32(pcie, SM8250_PCIE2_SPACE_DM_CORE, PCIE_CAP_LNKCTL2_OFF, (lnkctl2 & ~0xFu) | 1u);
    }
    wr32(pcie, SM8250_PCIE2_SPACE_DM_CORE, PCIE_MISC_CONTROL_1_OFF, misc & ~PCIE_DBI_RO_WR_EN);

    // Release PERST# and train link (SM8250 qcom_pcie 2.7.0 uses PARF_LTSSM BIT(8) + ELBI_SYS_CTRL BIT(0)).
    if (ops->gpio_set) {
        (void)ops->gpio_set(ops->ctx, SM8250_PCIE2_GPIO_PERST, 1);
    }
    delay_us(pcie, 20000u);

    uint32_t elbi_ctrl = rd32(pcie, SM8250_PCIE2_SPACE_ELBI, PCIE_ELBI_SYS_CTRL);
    wr32(pcie, SM8250_PCIE2_SPACE_ELBI, PCIE_ELBI_SYS_CTRL, elbi_ctrl | PCIE_ELBI_SYS_CTRL_LTSSM_EN);
    uint32_t parf_ltssm = rd32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_LTSSM);
    wr32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_LTSSM, parf_ltssm | (1u << 8));

    uint32_t last_ltssm = 0u;
    for (unsigned i = 0; i < PCIE2_LINK_POLL_LIMIT; ++i) {
        uint32_t stts = rd32(pcie, SM8250_PCIE2_SPACE_ELBI, PCIE_ELBI_SYS_STTS);
        last_ltssm = rd32(pcie, SM8250_PCIE2_SPACE_PARF, PCIE_PARF_LTSSM);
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
        return SM8250_PCIE2_ERR_TIMEOUT;
    }
    pcie->init_substep = 0x70000000u;

    int rc = sm8250_pcie2_program_iatu_outbound(pcie, 0u, PCIE_IATU_TYPE_MEM,
                                                SM8250_PCIE2_MEM_PHYS,
                                                SM8250_PCIE2_MEM_PHYS,
                                                (uint32_t)SM8250_PCIE2_MEM_SIZE);
    if (rc != SM8250_PCIE2_OK) return rc;

    pcie->initialized = 1;
    return SM8250_PCIE2_OK;
}

void sm8250_pcie2_deinit(struct sm8250_pcie2_modem *pcie) {
    if (!pcie || !pcie->ops) return;
    if (pcie->ops->gpio_set) {
        (void)pcie->ops->gpio_set(pcie->ops->ctx, SM8250_PCIE2_GPIO_PERST, 0);
        (void)pcie->ops->gpio_set(pcie->ops->ctx, SM8250_MDM_GPIO_AP2MDM_STATUS, 0);
    }
    // Disable PCIe2-private clocks/GDSC only; never disable shared ldoa5/ldoa9/cx.lvl rails or TBU/REFGEN.
    if (pcie->ops->clock_enable) (void)pcie->ops->clock_enable(pcie->ops->ctx, 0);
    pcie->initialized = 0;
    pcie->link_up = 0;
    pcie->mdm_ready = 0;
}

static int prepare_cfg_window(struct sm8250_pcie2_modem *pcie, uint16_t bdf, uint16_t reg) {
    if (!pcie->initialized || !pcie->link_up) return SM8250_PCIE2_ERR_NODEV;
    if ((reg & 0x3u) != 0u || reg >= 0x1000u) return SM8250_PCIE2_ERR_PARAM;

    uint8_t bus = (uint8_t)(bdf >> 8);
    uint8_t devfn = (uint8_t)(bdf & 0xFFu);
    uint8_t type = (bus <= 1u) ? PCIE_IATU_TYPE_CFG0 : PCIE_IATU_TYPE_CFG1;
    uint64_t pci_target = ((uint64_t)bus << 24) | ((uint64_t)devfn << 16);

    if (pcie->last_bdf != (uint32_t)bdf) {
        int rc = sm8250_pcie2_program_iatu_outbound(pcie, 1u, type,
                                                    SM8250_PCIE2_CONF_PHYS, pci_target, 0x10000u);
        if (rc != SM8250_PCIE2_OK) return rc;
        pcie->last_bdf = (uint32_t)bdf;
    }
    return SM8250_PCIE2_OK;
}

int sm8250_pcie2_cfg_read32(struct sm8250_pcie2_modem *pcie, uint16_t bdf, uint16_t reg, uint32_t *out) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK || !out) return SM8250_PCIE2_ERR_PARAM;
    rc = prepare_cfg_window(pcie, bdf, reg);
    if (rc != SM8250_PCIE2_OK) return rc;
    *out = rd32(pcie, SM8250_PCIE2_SPACE_CONF, reg);
    return SM8250_PCIE2_OK;
}

int sm8250_pcie2_cfg_write32(struct sm8250_pcie2_modem *pcie, uint16_t bdf, uint16_t reg, uint32_t val) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK) return rc;
    rc = prepare_cfg_window(pcie, bdf, reg);
    if (rc != SM8250_PCIE2_OK) return rc;
    wr32(pcie, SM8250_PCIE2_SPACE_CONF, reg, val);
    return SM8250_PCIE2_OK;
}

int sm8250_pcie2_enumerate_ep(struct sm8250_pcie2_modem *pcie, uint16_t bdf,
                              uint16_t expected_vendor, uint16_t expected_device) {
    uint32_t id = 0;
    int rc = sm8250_pcie2_cfg_read32(pcie, bdf, PCI_VENDOR_ID_OFF, &id);
    if (rc != SM8250_PCIE2_OK) return rc;

    uint16_t vendor = (uint16_t)(id & 0xFFFFu);
    uint16_t device = (uint16_t)(id >> 16);
    if (vendor == 0xFFFFu || vendor == 0x0000u) return SM8250_PCIE2_ERR_NODEV;
    if (expected_vendor != 0u && vendor != expected_vendor) return SM8250_PCIE2_ERR_NODEV;
    if (expected_device != 0u && device != expected_device) return SM8250_PCIE2_ERR_NODEV;
    pcie->ep_vendor_device = id;
    return SM8250_PCIE2_OK;
}

static int find_pci_cap(struct sm8250_pcie2_modem *pcie, uint16_t bdf, uint8_t target_cap, uint8_t *out_off) {
    uint32_t cap_ptr_reg = 0;
    int rc = sm8250_pcie2_cfg_read32(pcie, bdf, PCI_CAP_PTR_OFF, &cap_ptr_reg);
    if (rc != SM8250_PCIE2_OK) return rc;

    uint8_t off = (uint8_t)(cap_ptr_reg & 0xFCu);
    for (unsigned step = 0; step < 48u && off >= 0x40u; ++step) {
        uint32_t hdr = 0;
        rc = sm8250_pcie2_cfg_read32(pcie, bdf, off, &hdr);
        if (rc != SM8250_PCIE2_OK) return rc;
        if ((uint8_t)(hdr & 0xFFu) == target_cap) {
            *out_off = off;
            return SM8250_PCIE2_OK;
        }
        off = (uint8_t)((hdr >> 8) & 0xFCu);
    }
    return SM8250_PCIE2_ERR_NODEV;
}

int sm8250_pcie2_enable_ep_bar0_and_msi(struct sm8250_pcie2_modem *pcie, uint16_t bdf,
                                        uint64_t bar0_pci_addr,
                                        uint64_t msi_doorbell_addr,
                                        uint16_t msi_data_base) {
    int rc = validate_pcie(pcie);
    if (rc != SM8250_PCIE2_OK) return rc;

    rc = sm8250_pcie2_cfg_write32(pcie, bdf, PCI_BAR0_OFF, 0xFFFFFFFFu);
    if (rc != SM8250_PCIE2_OK) return rc;
    uint32_t bar_mask = 0;
    rc = sm8250_pcie2_cfg_read32(pcie, bdf, PCI_BAR0_OFF, &bar_mask);
    if (rc != SM8250_PCIE2_OK) return rc;

    uint32_t is_64bit = ((bar_mask & 0x6u) == 0x4u) ? 1u : 0u;
    uint32_t size_mask = bar_mask & ~0xFu;
    if (size_mask == 0u) return SM8250_PCIE2_ERR_IO;
    pcie->ep_bar0_size = (~size_mask) + 1u;

    rc = sm8250_pcie2_cfg_write32(pcie, bdf, PCI_BAR0_OFF, (uint32_t)(bar0_pci_addr & 0xFFFFFFFFu));
    if (rc != SM8250_PCIE2_OK) return rc;
    if (is_64bit) {
        rc = sm8250_pcie2_cfg_write32(pcie, bdf, PCI_BAR0_OFF + 4u, (uint32_t)(bar0_pci_addr >> 32));
        if (rc != SM8250_PCIE2_OK) return rc;
    }
    pcie->ep_bar0_phys = bar0_pci_addr;

    uint32_t cmd = 0;
    rc = sm8250_pcie2_cfg_read32(pcie, bdf, PCI_COMMAND_OFF, &cmd);
    if (rc != SM8250_PCIE2_OK) return rc;
    cmd |= PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | PCI_COMMAND_INTX_DISABLE;
    rc = sm8250_pcie2_cfg_write32(pcie, bdf, PCI_COMMAND_OFF, cmd);
    if (rc != SM8250_PCIE2_OK) return rc;

    uint8_t msi_off = 0;
    if (find_pci_cap(pcie, bdf, PCI_CAP_ID_MSI, &msi_off) == SM8250_PCIE2_OK) {
        uint32_t msi_ctrl = 0;
        rc = sm8250_pcie2_cfg_read32(pcie, bdf, msi_off, &msi_ctrl);
        if (rc != SM8250_PCIE2_OK) return rc;
        uint32_t msg_ctrl = (msi_ctrl >> 16) & 0xFFFFu;
        int msi_64bit = (msg_ctrl & (1u << 7)) != 0u;
        uint32_t mmc = (msg_ctrl >> 1) & 0x7u;
        uint32_t mme = (mmc > 5u) ? 5u : mmc; // enable up to 32 MSI vectors per MMC

        rc = sm8250_pcie2_cfg_write32(pcie, bdf, (uint16_t)(msi_off + 4u),
                                      (uint32_t)(msi_doorbell_addr & 0xFFFFFFFFu));
        if (rc != SM8250_PCIE2_OK) return rc;
        if (msi_64bit) {
            rc = sm8250_pcie2_cfg_write32(pcie, bdf, (uint16_t)(msi_off + 8u),
                                          (uint32_t)(msi_doorbell_addr >> 32));
            if (rc != SM8250_PCIE2_OK) return rc;
            rc = sm8250_pcie2_cfg_write32(pcie, bdf, (uint16_t)(msi_off + 12u), msi_data_base);
        } else {
            rc = sm8250_pcie2_cfg_write32(pcie, bdf, (uint16_t)(msi_off + 8u), msi_data_base);
        }
        if (rc != SM8250_PCIE2_OK) return rc;

        msg_ctrl = (msg_ctrl & ~(0x7u << 4)) | (mme << 4) | 1u;
        msi_ctrl = (msi_ctrl & 0xFFFFu) | (msg_ctrl << 16);
        rc = sm8250_pcie2_cfg_write32(pcie, bdf, msi_off, msi_ctrl);
        if (rc != SM8250_PCIE2_OK) return rc;
        pcie->ep_msi_cap_off = msi_off;
    }

    return SM8250_PCIE2_OK;
}
