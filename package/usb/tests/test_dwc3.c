// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan unit tests for Sm8250Dwc3.c (SMMU SID-0 safety, UEFI halt, EP0 CDC-ACM, Bulk, CMDACT timeout).
#include "../Sm8250Dwc3.h"
#include "../EnumaDwc3RecoveryCore.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct FakeHw {
    uint32_t dwc3_regs[0x10000 / 4];
    uint32_t smmu_regs[0x100000 / 4];
    uint8_t *dma_mem[16];
    uint64_t dma_addr[16];
    size_t dma_size[16];
    unsigned dma_count;
    int stuck_cmdact;
    uint8_t rx_seen[256];
    size_t rx_seen_len;
};

static uint32_t fake_rd32(void *ctx, enum sm8250_dwc3_space sp, uint32_t off)
{
    struct FakeHw *hw = (struct FakeHw *)ctx;
    if (sp == SM8250_DWC3_SPACE_DWC3)
        return hw->dwc3_regs[off / 4u];
    if (sp == SM8250_DWC3_SPACE_SMMU)
        return hw->smmu_regs[off / 4u];
    return 0u;
}

static void fake_wr32(void *ctx, enum sm8250_dwc3_space sp, uint32_t off, uint32_t val)
{
    struct FakeHw *hw = (struct FakeHw *)ctx;
    if (sp == SM8250_DWC3_SPACE_DWC3) {
        if (off == DWC3_DCTL) {
            // Simulate CSFTRST self-clear and RUN_STOP -> DEVCTRLHLT
            if (val & DWC3_DCTL_CSFTRST)
                val &= ~DWC3_DCTL_CSFTRST;
            if (val & DWC3_DCTL_RUN_STOP)
                hw->dwc3_regs[DWC3_DSTS / 4u] &= ~DWC3_DSTS_DEVCTRLHLT;
            else
                hw->dwc3_regs[DWC3_DSTS / 4u] |= DWC3_DSTS_DEVCTRLHLT;
        } else if (off == DWC3_GEVNTCOUNT0) {
            uint32_t cur = hw->dwc3_regs[off / 4u];
            hw->dwc3_regs[off / 4u] = (cur >= val) ? (cur - val) : 0u;
            return;
        } else if (off >= 0xC80Cu && off < 0xCA00u && ((off - 0xC80Cu) % 0x10u) == 0u) {
            // DEPCMD: auto-clear CMDACT unless stuck_cmdact is set, return rsc_idx=1 for STARTTRANSFER
            if (!hw->stuck_cmdact) {
                val &= ~DWC3_DEPCMD_CMDACT;
                if ((val & 0xFu) == DWC3_DEPCMD_STARTTRANSFER)
                    val |= (1u << DWC3_DEPCMD_PARAM_SHIFT);
            }
        }
        hw->dwc3_regs[off / 4u] = val;
    } else if (sp == SM8250_DWC3_SPACE_SMMU) {
        hw->smmu_regs[off / 4u] = val;
    }
}

static void fake_delay(void *ctx, unsigned us) { (void)ctx; (void)us; }
static void fake_mb(void *ctx) { (void)ctx; }

static int fake_dma_alloc(void *ctx, size_t size, struct sm8250_dwc3_dma_buf *out)
{
    struct FakeHw *hw = (struct FakeHw *)ctx;
    assert(hw->dma_count < 16u);
    uint8_t *p = (uint8_t *)calloc(1u, size);
    assert(p != NULL);
    unsigned idx = hw->dma_count++;
    hw->dma_mem[idx] = p;
    hw->dma_addr[idx] = 0x80000000ULL + (uint64_t)idx * 0x10000ULL;
    hw->dma_size[idx] = size;
    out->cpu = p;
    out->dma = hw->dma_addr[idx];
    out->size = size;
    out->handle = p;
    out->map_handle = NULL;
    return 0;
}

static void fake_dma_free(void *ctx, struct sm8250_dwc3_dma_buf *buf)
{
    (void)ctx;
    free(buf->handle);
}

static void fake_rx_cb(void *ctx, const uint8_t *data, size_t len)
{
    struct FakeHw *hw = (struct FakeHw *)ctx;
    if (hw->rx_seen_len + len <= sizeof(hw->rx_seen)) {
        memcpy(hw->rx_seen + hw->rx_seen_len, data, len);
        hw->rx_seen_len += len;
    }
}

static void push_evt(struct FakeHw *hw, struct sm8250_dwc3 *dev, uint32_t evt)
{
    uint32_t cnt = hw->dwc3_regs[DWC3_GEVNTCOUNT0 / 4u];
    uint32_t pos = (dev->evt_lpos + cnt) % SM8250_DWC3_EVTBUF_SIZE;
    ((uint32_t *)dev->evt_buf.cpu)[pos / 4u] = evt;
    hw->dwc3_regs[DWC3_GEVNTCOUNT0 / 4u] = cnt + 4u;
}

static uint32_t make_devt(uint32_t type) { return 1u | (type << 8); }
static uint32_t make_depevt(uint8_t dep, uint32_t type, uint32_t status)
{
    return ((uint32_t)dep << 1) | (type << 6) | (status << 12);
}

static void init_fake_hw(struct FakeHw *hw)
{
    memset(hw, 0, sizeof(*hw));
    hw->dwc3_regs[DWC3_GSNPSID / 4u] = 0x5533310Au;
    // Simulate active UEFI DWC3
    hw->dwc3_regs[DWC3_DCTL / 4u] = DWC3_DCTL_RUN_STOP;
    hw->dwc3_regs[DWC3_DSTS / 4u] = 0u;
    // SMMU IDR0: 16 SMRs, EXIDS=1 (matches SM8250 apps_smmu@15000000!); IDR1: 4KB pages, 16 global pages
    hw->smmu_regs[SM8250_SMMU_GR0_IDR0 / 4u] = 16u | (1u << 8);
    hw->smmu_regs[SM8250_SMMU_GR0_IDR1 / 4u] = (3u << 28);
    // UFS active SMRs at slots 0 and 1 (EXIDS=1: bit 31 is 0, validity is S2CR.EXIDVALID!)
    hw->smmu_regs[SM8250_SMMU_GR0_SMR(0) / 4u] = 0x00E0u;
    hw->smmu_regs[SM8250_SMMU_GR0_S2CR(0) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | SM8250_SMMU_S2CR_EXIDVALID | 3u;
    hw->smmu_regs[SM8250_SMMU_GR0_SMR(1) / 4u] = 0x04E0u;
    hw->smmu_regs[SM8250_SMMU_GR0_S2CR(1) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | SM8250_SMMU_S2CR_EXIDVALID | 2u;
}

static void test_smmu_and_init(void)
{
    struct FakeHw *hw = (struct FakeHw *)calloc(1u, sizeof(*hw));
    assert(hw != NULL);
    init_fake_hw(hw);

    // Put an existing SID 0 slot at slot 2 pointing to CB5 with SCTLR.M=0 (UEFI leftover, EXIDS=1)
    hw->smmu_regs[SM8250_SMMU_GR0_SMR(2) / 4u] = 0x0000u;
    hw->smmu_regs[SM8250_SMMU_GR0_S2CR(2) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | SM8250_SMMU_S2CR_EXIDVALID | 5u;

    struct sm8250_dwc3_ops ops = {
        hw, fake_rd32, fake_wr32, fake_delay, fake_mb, fake_dma_alloc, fake_dma_free, fake_rx_cb,
        NULL, NULL, NULL
    };
    struct sm8250_dwc3 dev;
    assert(sm8250_dwc3_init(&dev, &ops) == SM8250_DWC3_OK);

    // Verify UFS slots 0 & 1 were NEVER touched (even though SMR bit 31 is 0 in EXIDS mode!)
    assert(hw->smmu_regs[SM8250_SMMU_GR0_SMR(0) / 4u] == 0x00E0u);
    assert(hw->smmu_regs[SM8250_SMMU_GR0_S2CR(0) / 4u] == (SM8250_SMMU_S2CR_TYPE_TRANS | SM8250_SMMU_S2CR_EXIDVALID | 3u));
    assert(hw->smmu_regs[SM8250_SMMU_GR0_SMR(1) / 4u] == 0x04E0u);
    assert(hw->smmu_regs[SM8250_SMMU_GR0_S2CR(1) / 4u] == (SM8250_SMMU_S2CR_TYPE_TRANS | SM8250_SMMU_S2CR_EXIDVALID | 2u));

    // Verify SID 0 at slot 2 was kept untouched (zero GR0 writes when CB5 already has SCTLR.M=0)
    assert(dev.smmu_slot == 2u);
    assert(hw->smmu_regs[SM8250_SMMU_GR0_S2CR(2) / 4u] == (SM8250_SMMU_S2CR_TYPE_TRANS | SM8250_SMMU_S2CR_EXIDVALID | 5u));

    // Verify GCTL Device mode + DCFG HS + RUN_STOP
    assert((hw->dwc3_regs[DWC3_GCTL / 4u] & DWC3_GCTL_PRTCAPDIR_MASK) == DWC3_GCTL_PRTCAP_DEVICE);
    assert((hw->dwc3_regs[DWC3_DCFG / 4u] & DWC3_DCFG_DEVSPD_MASK) == DWC3_DCFG_DEVSPD_HS);
    assert((hw->dwc3_regs[DWC3_DCTL / 4u] & DWC3_DCTL_RUN_STOP) != 0u);

    sm8250_dwc3_deinit(&dev);
    free(hw);
}

static void test_ep0_and_bulk(void)
{
    struct FakeHw *hw = (struct FakeHw *)calloc(1u, sizeof(*hw));
    assert(hw != NULL);
    init_fake_hw(hw);
    // Simulate SM8250-AC firmware SID 0 -> CB5 (SCTLR.M=0) so zero GR0 writes occur
    hw->smmu_regs[SM8250_SMMU_GR0_SMR(2) / 4u] = 0x0000u;
    hw->smmu_regs[SM8250_SMMU_GR0_S2CR(2) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | SM8250_SMMU_S2CR_EXIDVALID | 5u;

    struct sm8250_dwc3_ops ops = {
        hw, fake_rd32, fake_wr32, fake_delay, fake_mb, fake_dma_alloc, fake_dma_free, fake_rx_cb,
        NULL, NULL, NULL
    };
    struct sm8250_dwc3 dev;
    assert(sm8250_dwc3_init(&dev, &ops) == SM8250_DWC3_OK);
    assert(dev.smmu_slot == 2u);
    assert(hw->smmu_regs[SM8250_SMMU_GR0_SMR(2) / 4u] == 0x0000u);
    assert(hw->smmu_regs[SM8250_SMMU_GR0_S2CR(2) / 4u] == (SM8250_SMMU_S2CR_TYPE_TRANS | SM8250_SMMU_S2CR_EXIDVALID | 5u));

    // 1. Bus Reset + Connect Done (HS)
    push_evt(hw, &dev, make_devt(DWC3_DEVT_USBRST));
    push_evt(hw, &dev, make_devt(DWC3_DEVT_CONNECTDONE));
    assert(sm8250_dwc3_poll(&dev) == 2);
    assert(dev.connected == 1u && dev.bulk_mps == 512u);

    // 2. GET_DESCRIPTOR (Device, 18 bytes)
    const uint8_t get_dev[8] = {0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 18, 0};
    memcpy(dev.ep0_setup_buf.cpu, get_dev, 8);
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_OUT, DWC3_DEPEVT_XFERCOMPLETE, 0));
    assert(sm8250_dwc3_poll(&dev) == 1);
    assert(dev.ep0_state == SM8250_EP0_DATA_IN);
    const uint8_t *d = (const uint8_t *)dev.ep0_data_buf.cpu;
    assert(d[0] == 18 && d[1] == 1 && d[8] == 0x09 && d[9] == 0x12 && d[10] == 0x6D && d[11] == 0x31);
    // Complete DATA IN (started immediately in handle_setup!) -> Status OUT (with TransferActive bit 3 set)
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_IN, DWC3_DEPEVT_XFERCOMPLETE, 0));
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_OUT, DWC3_DEPEVT_XFERNOTREADY, DWC3_DEPEVT_STATUS_CTRL_STATUS | 0x8u));
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_OUT, DWC3_DEPEVT_XFERCOMPLETE, 0));
    assert(sm8250_dwc3_poll(&dev) == 3);
    assert(dev.ep0_state == SM8250_EP0_SETUP);
    assert(dev.ep0_out_armed == 1u);

    // 3. SET_ADDRESS (7)
    const uint8_t set_addr[8] = {0x00, 0x05, 7, 0, 0, 0, 0, 0};
    memcpy(dev.ep0_setup_buf.cpu, set_addr, 8);
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_OUT, DWC3_DEPEVT_XFERCOMPLETE, 0));
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_IN, DWC3_DEPEVT_XFERNOTREADY, DWC3_DEPEVT_STATUS_CTRL_STATUS));
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_IN, DWC3_DEPEVT_XFERCOMPLETE, 0));
    assert(sm8250_dwc3_poll(&dev) == 3);
    assert(dev.dev_addr == 7u);
    assert(((hw->dwc3_regs[DWC3_DCFG / 4u] & DWC3_DCFG_DEVADDR_MASK) >> DWC3_DCFG_DEVADDR_SHIFT) == 7u);

    // 4. SET_CONFIGURATION (1) + SET_CONTROL_LINE_STATE (DTR=1)
    const uint8_t set_cfg[8] = {0x00, 0x09, 1, 0, 0, 0, 0, 0};
    memcpy(dev.ep0_setup_buf.cpu, set_cfg, 8);
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_OUT, DWC3_DEPEVT_XFERCOMPLETE, 0));
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_IN, DWC3_DEPEVT_XFERNOTREADY, DWC3_DEPEVT_STATUS_CTRL_STATUS));
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_IN, DWC3_DEPEVT_XFERCOMPLETE, 0));
    assert(sm8250_dwc3_poll(&dev) == 3);
    assert(dev.configuration == 1u && dev.bulk_out_active == 1u);

    const uint8_t set_dtr[8] = {0x21, 0x22, 0x03, 0x00, 0, 0, 0, 0};
    memcpy(dev.ep0_setup_buf.cpu, set_dtr, 8);
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_OUT, DWC3_DEPEVT_XFERCOMPLETE, 0));
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_IN, DWC3_DEPEVT_XFERNOTREADY, DWC3_DEPEVT_STATUS_CTRL_STATUS));
    push_evt(hw, &dev, make_depevt(DWC3_DEP_EP0_IN, DWC3_DEPEVT_XFERCOMPLETE, 0));
    assert(sm8250_dwc3_poll(&dev) == 3);
    assert(dev.dtr == 1u && dev.rts == 1u);

    // 5. Bulk IN TX
    const char *msg = "hello enuma\r\n";
    assert(sm8250_dwc3_bulk_tx(&dev, (const uint8_t *)msg, strlen(msg)) == SM8250_DWC3_OK);
    assert(dev.bulk_in_active == 1u);
    assert(sm8250_dwc3_bulk_tx(&dev, (const uint8_t *)msg, strlen(msg)) == SM8250_DWC3_ERR_BUSY);
    push_evt(hw, &dev, make_depevt(DWC3_DEP_BULK_IN, DWC3_DEPEVT_XFERCOMPLETE, 0));
    assert(sm8250_dwc3_poll(&dev) == 1);
    assert(dev.bulk_in_active == 0u && dev.tx_bytes == strlen(msg));

    // 6. Bulk OUT RX ("fastboot\n")
    const char *rx_cmd = "fastboot\n";
    memcpy(dev.bulk_rx_buf.cpu, rx_cmd, strlen(rx_cmd));
    struct sm8250_dwc3_trb *btrbs = (struct sm8250_dwc3_trb *)dev.bulk_trb_buf.cpu;
    btrbs[0].size = 512u - (uint32_t)strlen(rx_cmd);
    push_evt(hw, &dev, make_depevt(DWC3_DEP_BULK_OUT, DWC3_DEPEVT_XFERCOMPLETE, 0));
    assert(sm8250_dwc3_poll(&dev) == 1);
    assert(dev.rx_bytes == strlen(rx_cmd));
    assert(hw->rx_seen_len == strlen(rx_cmd));
    assert(memcmp(hw->rx_seen, rx_cmd, strlen(rx_cmd)) == 0);
    uint8_t rb[32];
    assert(sm8250_dwc3_bulk_rx_read(&dev, rb, sizeof(rb)) == strlen(rx_cmd));
    assert(memcmp(rb, rx_cmd, strlen(rx_cmd)) == 0);

    sm8250_dwc3_deinit(&dev);
    free(hw);
}

static void test_cmdact_timeout(void)
{
    struct FakeHw *hw = (struct FakeHw *)calloc(1u, sizeof(*hw));
    assert(hw != NULL);
    init_fake_hw(hw);
    hw->smmu_regs[SM8250_SMMU_GR0_SMR(2) / 4u] = 0x0000u;
    hw->smmu_regs[SM8250_SMMU_GR0_S2CR(2) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | SM8250_SMMU_S2CR_EXIDVALID | 5u;
    hw->stuck_cmdact = 1;

    struct sm8250_dwc3_ops ops = {
        hw, fake_rd32, fake_wr32, fake_delay, fake_mb, fake_dma_alloc, fake_dma_free, NULL,
        NULL, NULL, NULL
    };
    struct sm8250_dwc3 dev;
    assert(sm8250_dwc3_init(&dev, &ops) == SM8250_DWC3_ERR_TIMEOUT);
    free(hw);
}

static void test_enuma_no_gr0_write(void)
{
    struct FakeHw *hw = (struct FakeHw *)calloc(1u, sizeof(*hw));
    assert(hw != NULL);
    init_fake_hw(hw);
    // Case A: sCR0=0x0406 (USFCFG=1) and no SID 0 -> fails closed with ERR_SMMU and ZERO GR0 writes
    hw->smmu_regs[0] = 0x0406u;
    hw->smmu_regs[SM8250_SMMU_GR0_IDR0 / 4u] = 0x4C017E57u;
    hw->smmu_regs[SM8250_SMMU_GR0_SMR(0) / 4u] = SM8250_SMMU_SMR_VALID | 0x00E0u;
    hw->smmu_regs[SM8250_SMMU_GR0_S2CR(0) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | 3u;
    hw->smmu_regs[SM8250_SMMU_GR0_SMR(86) / 4u] = 0u;
    hw->smmu_regs[SM8250_SMMU_GR0_S2CR(86) / 4u] = SM8250_SMMU_S2CR_TYPE_FAULT;

    struct sm8250_dwc3_ops ops = {
        hw, fake_rd32, fake_wr32, fake_delay, fake_mb, fake_dma_alloc, fake_dma_free, NULL,
        NULL, NULL, NULL
    };
    struct sm8250_dwc3 dev;
    assert(sm8250_dwc3_init(&dev, &ops) == SM8250_DWC3_ERR_SMMU);
    assert(hw->smmu_regs[SM8250_SMMU_GR0_SMR(86) / 4u] == 0u);
    assert(hw->smmu_regs[SM8250_SMMU_GR0_S2CR(86) / 4u] == SM8250_SMMU_S2CR_TYPE_FAULT);

    // Case B: UEFI PlatformSec preserved SID 0 -> CB5 (SCTLR.M=0) -> succeeds with ZERO GR0 writes!
    hw->smmu_regs[SM8250_SMMU_GR0_SMR(5) / 4u] = SM8250_SMMU_SMR_VALID | 0x0000u;
    hw->smmu_regs[SM8250_SMMU_GR0_S2CR(5) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | 5u;
    assert(sm8250_dwc3_init(&dev, &ops) == SM8250_DWC3_OK);
    assert(dev.smmu_slot == 5u);
    sm8250_dwc3_deinit(&dev);
    free(hw);
}

static void test_endtransfer_error_counted_on_reset(void)
{
    struct FakeHw *hw = (struct FakeHw *)calloc(1u, sizeof(*hw));
    assert(hw != NULL);
    init_fake_hw(hw);
    hw->smmu_regs[SM8250_SMMU_GR0_SMR(2) / 4u] = SM8250_SMMU_SMR_VALID | 0x0000u;
    hw->smmu_regs[SM8250_SMMU_GR0_S2CR(2) / 4u] = SM8250_SMMU_S2CR_TYPE_TRANS | 2u;

    struct sm8250_dwc3_ops ops = {
        hw, fake_rd32, fake_wr32, fake_delay, fake_mb, fake_dma_alloc, fake_dma_free, NULL,
        NULL, NULL, NULL
    };
    struct sm8250_dwc3 dev;
    assert(sm8250_dwc3_init(&dev, &ops) == SM8250_DWC3_OK);

    /* Simulate active Bulk OUT & IN endpoints, then stick CMDACT during USB reset */
    dev.bulk_out_active = 1u;
    dev.bulk_out_rsc_idx = 3u;
    dev.bulk_in_active = 1u;
    dev.bulk_in_rsc_idx = 4u;
    hw->stuck_cmdact = 1;

    push_evt(hw, &dev, (1u) | (DWC3_DEVT_USBRST << 8));
    assert(sm8250_dwc3_poll(&dev) == 1);
    assert(dev.bus_resets == 1u);
    assert(dev.end_xfer_errors == 2u);
    assert(dev.bulk_out_active == 0u && dev.bulk_out_rsc_idx == 0u);
    assert(dev.bulk_in_active == 0u && dev.bulk_in_rsc_idx == 0u);
    assert(hw->dwc3_regs[DWC3_DALEPENA / 4u] == ((1u << DWC3_DEP_EP0_OUT) | (1u << DWC3_DEP_EP0_IN)));

    sm8250_dwc3_deinit(&dev);
    free(hw);
}

static void test_dwc3_two_level_recovery(void)
{
    struct enuma_dwc3_recovery_state st;
    const uint64_t t0 = 1000000000ULL;
    enuma_dwc3_recovery_init(&st, t0);

    /* Configured idle or VBUS off or suspended must NEVER trigger recovery. */
    assert(enuma_dwc3_recovery_eval(&st, t0 + 10000000000ULL, false, false, false, 2u, 0u, 3u) == ENUMA_DWC3_REC_NONE);
    assert(enuma_dwc3_recovery_eval(&st, t0 + 20000000000ULL, true, false, true, 2u, 0u, 3u) == ENUMA_DWC3_REC_NONE);
    assert(enuma_dwc3_recovery_eval(&st, t0 + 30000000000ULL, true, true, false, 1u, 10u, 1u) == ENUMA_DWC3_REC_NONE);

    /* Unconfigured stall after bus reset: triggers L1 after 3 s (progress stopped at t0+30s). */
    assert(enuma_dwc3_recovery_eval(&st, t0 + 31000000000ULL, true, false, false, 2u, 11u, 2u) == ENUMA_DWC3_REC_NONE);
    assert(enuma_dwc3_recovery_eval(&st, t0 + 32900000000ULL, true, false, false, 2u, 11u, 2u) == ENUMA_DWC3_REC_NONE);
    assert(enuma_dwc3_recovery_eval(&st, t0 + 33000000000ULL, true, false, false, 2u, 11u, 2u) == ENUMA_DWC3_REC_L1_SOFT_RECONN);

    /* Cooldown blocks immediate second attempt. */
    assert(enuma_dwc3_recovery_eval(&st, t0 + 37000000000ULL, true, false, false, 2u, 11u, 2u) == ENUMA_DWC3_REC_NONE);
    /* After 5 s cooldown: 2nd L1. */
    assert(enuma_dwc3_recovery_eval(&st, t0 + 38000000000ULL, true, false, false, 2u, 11u, 2u) == ENUMA_DWC3_REC_L1_SOFT_RECONN);
    /* Escalate to L2 (2 attempts), then bounded stop. */
    assert(enuma_dwc3_recovery_eval(&st, t0 + 43000000000ULL, true, false, false, 2u, 11u, 2u) == ENUMA_DWC3_REC_L2_REINIT_CTRL);
    assert(enuma_dwc3_recovery_eval(&st, t0 + 48000000000ULL, true, false, false, 2u, 11u, 2u) == ENUMA_DWC3_REC_L2_REINIT_CTRL);
    assert(enuma_dwc3_recovery_eval(&st, t0 + 53000000000ULL, true, false, false, 2u, 11u, 2u) == ENUMA_DWC3_REC_NONE);
    assert(st.exhausted && st.l1_total == 2u && st.l2_total == 2u);

    /* Reaching configured resets retry budget and increments recoveries_ok. */
    assert(enuma_dwc3_recovery_eval(&st, t0 + 55000000000ULL, true, true, false, 1u, 20u, 2u) == ENUMA_DWC3_REC_NONE);
    assert(!st.exhausted && st.l1_attempts == 0u && st.l2_attempts == 0u && st.recoveries_ok == 1u);
}

int main(void)
{
    test_smmu_and_init();
    test_ep0_and_bulk();
    test_cmdact_timeout();
    test_enuma_no_gr0_write();
    test_endtransfer_error_counted_on_reset();
    test_dwc3_two_level_recovery();
    printf("test_dwc3: ALL PASSED\n");
    return 0;
}
