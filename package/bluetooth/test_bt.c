// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan unit tests for EnumaBtBoard.h:
//   1. QCA6390 ROM version event parser (CMD_COMPLETE + legacy VENDOR + truncation).
//   2. enuma_qca_patch_nvm (Tags 17 & 27) and enuma_qca_patch_nvm_bdaddr (Tag 2)
//      on synthetic NVM + edge/malformed bounds.
//   3. H4 framing (CMD/ACL/SCO/EVT/ISO, partial headers, oversized/invalid packets,
//      QCA 0x2EDC debug ACL filtering).
//   4. QCA IBS wake/sleep state transitions (ASLEEP -> WAKING -> AWAKE -> ASLEEP,
//      wake retries + fallback, peer WAKE_IND -> WAKE_ACK & SLEEP_IND).
//   5. SM8250 UART6 clock table invariants (115200 / 3M / 3.2M / 4M).
#include "EnumaBtBoard.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_qca_ver_parser(void) {
    static const uint8_t kLive[21] = {
        0x04, 0x0E, 0x12, 0x01, 0x00, 0xFC, 0x00, 0x19, 0x0C,
        0x10, 0x00, 0x00, 0x00, /* product_id = 0x10 (Hastings) */
        0x2B, 0x0D,             /* patch_ver  = 0x0D2B */
        0x00, 0x02,             /* rom_ver    = 0x0200 (v2.0) */
        0x00, 0x02, 0x0A, 0x40, /* soc_id     = 0x400A0200 */
    };
    EnumaQcaBtVersion v = {0};
    assert(enuma_qca_parse_ver_evt(kLive, sizeof(kLive), &v));
    assert(v.valid && v.event_code == 0x0Eu);
    assert(v.product_id == 0x10u && v.patch_ver == 0x0D2Bu);
    assert(v.rom_ver == 0x0200u && v.soc_id == 0x400A0200u);

    assert(!enuma_qca_parse_ver_evt(kLive, 20u, &v));
    assert(!v.valid);
    assert(!enuma_qca_parse_ver_evt(NULL, sizeof(kLive), &v));

    static const uint8_t kVendor[19] = {
        0xFF, 0x00,
        0x04, 0xFF, 0x0E, 0x00, 0x02,
        0x21, 0x00, 0x00, 0x00,
        0x34, 0x12,
        0x00, 0x02,
        0x00, 0x02, 0x0C, 0x40,
    };
    assert(enuma_qca_parse_ver_evt(kVendor, sizeof(kVendor), &v));
    assert(v.valid && v.event_code == 0xFFu && v.soc_id == 0x400C0200u);
}

static void test_nvm_patch_tags_17_27_and_bdaddr(void) {
    /* Synthetic QCA6390 NVM TLV: Tag 2 (BD_ADDR), Tag 17 (HCI), Tag 27 (Deep Sleep). */
    uint8_t nvm[4 + (12 + 6) + (12 + 6) + (12 + 9)] = {
        0x02, 57, 0x00, 0x00,
        /* Tag 2 (BD_ADDR), len 6 */
        0x02, 0x00, 0x06, 0x00, 0, 0, 0, 0, 0, 0, 0, 0,
        0xAD, 0x5A, 0x00, 0x00, 0x00, 0x00,
        /* Tag 17 (HCI), len 6: data[0]=0x95 (IBS on), data[1]=0x0E (3M) */
        0x11, 0x00, 0x06, 0x00, 0, 0, 0, 0, 0, 0, 0, 0,
        0x95, 0x0E, 0x22, 0x00, 0x2E, 0x00,
        /* Tag 27 (Deep Sleep), len 9: data[0]=0x01 */
        0x1B, 0x00, 0x09, 0x00, 0, 0, 0, 0, 0, 0, 0, 0,
        0x01, 0x01, 0x0A, 0x28, 0x00, 0x00, 0x00, 0xFF, 0xFF,
    };

    /* Disable IBS & Deep Sleep, switch to 3.2 Mbps. */
    assert(enuma_qca_patch_nvm(nvm, sizeof(nvm), ENUMA_QCA_BAUD_3200000, false, false) == 2u);
    assert(nvm[4 + 18 + 12] == 0x15u);
    assert(nvm[4 + 18 + 13] == ENUMA_QCA_BAUD_3200000);
    assert(nvm[4 + 18 + 18 + 12] == 0x00u);

    /* Enable IBS, disable Deep Sleep (runtime config), keep 3.2 Mbps. */
    assert(enuma_qca_patch_nvm(nvm, sizeof(nvm), ENUMA_QCA_BAUD_3200000, true, false) == 2u);
    assert(nvm[4 + 18 + 12] == 0x95u);
    assert(nvm[4 + 18 + 13] == ENUMA_QCA_BAUD_3200000);
    assert(nvm[4 + 18 + 18 + 12] == 0x00u);

    /* Enable both IBS and Deep Sleep at 3.0 Mbps. */
    assert(enuma_qca_patch_nvm(nvm, sizeof(nvm), ENUMA_QCA_BAUD_3000000, true, true) == 2u);
    assert(nvm[4 + 18 + 12] == 0x95u);
    assert(nvm[4 + 18 + 13] == ENUMA_QCA_BAUD_3000000);
    assert(nvm[4 + 18 + 18 + 12] == 0x01u);

    /* Patch Tag 2 BD_ADDR in LE order and confirm other tags are untouched. */
    static const uint8_t kBdLe[6] = {0x60, 0xF2, 0xD6, 0x77, 0x14, 0x2E};
    assert(enuma_qca_patch_nvm_bdaddr(nvm, sizeof(nvm), kBdLe));
    assert(memcmp(nvm + 4 + 12, kBdLe, 6u) == 0);
    assert(nvm[4 + 18 + 13] == ENUMA_QCA_BAUD_3000000);

    /* Reject malformed headers / truncated buffers without OOB access. */
    uint8_t badType[20] = {0x01, 16, 0, 0};
    assert(enuma_qca_patch_nvm(badType, sizeof(badType), ENUMA_QCA_BAUD_3200000, true, false) == 0u);
    assert(!enuma_qca_patch_nvm_bdaddr(badType, sizeof(badType), kBdLe));
    assert(enuma_qca_patch_nvm(nvm, 15u, ENUMA_QCA_BAUD_3200000, true, false) == 0u);
    assert(!enuma_qca_patch_nvm_bdaddr(nvm, 15u, kBdLe));

    /* Malicious tag length overflowing buffer must stop cleanly under ASan. */
    uint8_t badTag[20] = {
        0x02, 16, 0, 0,
        0x11, 0x00, 0xFF, 0x00, 0, 0, 0, 0, 0, 0, 0, 0,
        0x95, 0x0E, 0x00, 0x00,
    };
    assert(enuma_qca_patch_nvm(badTag, sizeof(badTag), ENUMA_QCA_BAUD_3200000, false, false) == 0u);
    assert(!enuma_qca_patch_nvm_bdaddr(badTag, sizeof(badTag), kBdLe));
}

static void test_h4_framing(void) {
    size_t flen = 0u;

    /* 1. HCI Command (0x01): HCI_Reset = 01 03 0C 00 (4 bytes). */
    const uint8_t cmdReset[4] = {0x01, 0x03, 0x0C, 0x00};
    assert(enuma_h4_frame_len(cmdReset, 3u, 1040u, &flen) == ENUMA_H4_INCOMPLETE);
    assert(enuma_h4_frame_len(cmdReset, 4u, 1040u, &flen) == ENUMA_H4_COMPLETE && flen == 4u);

    /* Command with 3-byte param: partial payload must report INCOMPLETE with expected total=7. */
    const uint8_t cmdParam[7] = {0x01, 0x14, 0xFC, 0x03, 0xAA, 0xBB, 0xCC};
    assert(enuma_h4_frame_len(cmdParam, 5u, 1040u, &flen) == ENUMA_H4_INCOMPLETE && flen == 7u);
    assert(enuma_h4_frame_len(cmdParam, 7u, 1040u, &flen) == ENUMA_H4_COMPLETE && flen == 7u);

    /* 2. HCI Event (0x04): Command Complete (7 bytes). */
    const uint8_t evtCc[7] = {0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00};
    assert(enuma_h4_frame_len(evtCc, 2u, 1040u, &flen) == ENUMA_H4_INCOMPLETE);
    assert(enuma_h4_frame_len(evtCc, 6u, 1040u, &flen) == ENUMA_H4_INCOMPLETE && flen == 7u);
    assert(enuma_h4_frame_len(evtCc, 7u, 1040u, &flen) == ENUMA_H4_COMPLETE && flen == 7u);

    /* 3. HCI ACL (0x02): normal handle vs QCA debug handle 0x2EDC. */
    const uint8_t aclData[9] = {0x02, 0x40, 0x20, 0x04, 0x00, 1, 2, 3, 4};
    assert(enuma_h4_frame_len(aclData, 4u, 1040u, &flen) == ENUMA_H4_INCOMPLETE);
    assert(enuma_h4_frame_len(aclData, 9u, 1040u, &flen) == ENUMA_H4_COMPLETE && flen == 9u);
    assert(!enuma_h4_is_qca_debug_acl(aclData, sizeof(aclData)));

    const uint8_t aclDbg[7] = {0x02, 0xDC, 0x2E, 0x02, 0x00, 0xFE, 0xED};
    assert(enuma_h4_frame_len(aclDbg, 7u, 1040u, &flen) == ENUMA_H4_COMPLETE && flen == 7u);
    assert(enuma_h4_is_qca_debug_acl(aclDbg, sizeof(aclDbg)));

    /* 4. HCI SCO (0x03). */
    const uint8_t sco[6] = {0x03, 0x01, 0x00, 0x02, 0x55, 0xAA};
    assert(enuma_h4_frame_len(sco, 3u, 1040u, &flen) == ENUMA_H4_INCOMPLETE);
    assert(enuma_h4_frame_len(sco, 6u, 1040u, &flen) == ENUMA_H4_COMPLETE && flen == 6u);

    /* 5. HCI ISO (0x05): top 2 bits of length word are RFU and masked by 0x3FFF. */
    const uint8_t iso[8] = {0x05, 0x10, 0x00, 0x03, 0xC0, 0x11, 0x22, 0x33};
    assert(enuma_h4_frame_len(iso, 8u, 1040u, &flen) == ENUMA_H4_COMPLETE && flen == 8u);

    /* 6. Invalid type & oversized payload rejection. */
    const uint8_t badType[4] = {0x99, 0x00, 0x00, 0x00};
    assert(enuma_h4_frame_len(badType, sizeof(badType), 1040u, &flen) == ENUMA_H4_INVALID);

    const uint8_t hugeAcl[5] = {0x02, 0x01, 0x00, 0xFF, 0x0F}; /* 4095 + 5 > 1040 */
    assert(enuma_h4_frame_len(hugeAcl, sizeof(hugeAcl), 1040u, &flen) == ENUMA_H4_INVALID);
}

static void test_ibs_wake_sleep_transitions(void) {
    EnumaBtIbsState ibs;
    memset(&ibs, 0, sizeof(ibs));
    enuma_bt_ibs_reset(&ibs, true);
    assert(ibs.enabled && ibs.tx_state == ENUMA_BT_IBS_ASLEEP && !ibs.rx_awake);

    /* 1. Host wants to TX while ASLEEP -> transitions to WAKING and emits WAKE_IND (0xFD). */
    EnumaBtIbsAction act = ENUMA_BT_IBS_ACT_NONE;
    uint64_t t = 1000000ULL;
    assert(!enuma_bt_ibs_prepare_tx(&ibs, t, &act));
    assert(act == ENUMA_BT_IBS_ACT_SEND_WAKE);
    assert(ibs.tx_state == ENUMA_BT_IBS_WAKING && ibs.wake_attempts == 1u && ibs.wake_tx_cnt == 1u);

    /* Calling prepare_tx again before 50 ms retry deadline sends nothing. */
    assert(!enuma_bt_ibs_prepare_tx(&ibs, t + 10000000ULL, &act));
    assert(act == ENUMA_BT_IBS_ACT_NONE && ibs.wake_attempts == 1u);

    /* Peer replies WAKE_ACK (0xFC) -> transitions to AWAKE and sets 1 s idle deadline. */
    assert(enuma_bt_ibs_on_rx_byte(&ibs, ENUMA_QCA_IBS_WAKE_ACK, t + 15000000ULL, &act));
    assert(act == ENUMA_BT_IBS_ACT_NONE);
    assert(ibs.tx_state == ENUMA_BT_IBS_AWAKE && ibs.ack_rx_cnt == 1u && ibs.wake_attempts == 0u);
    assert(enuma_bt_ibs_prepare_tx(&ibs, t + 16000000ULL, &act));
    assert(act == ENUMA_BT_IBS_ACT_NONE);

    /* Sending a frame refreshes idle timer; before timeout no SLEEP_IND is emitted. */
    enuma_bt_ibs_on_tx_frame(&ibs, t + 20000000ULL);
    assert(enuma_bt_ibs_check_idle(&ibs, true, t + 2000000000ULL) == ENUMA_BT_IBS_ACT_NONE);
    assert(enuma_bt_ibs_check_idle(&ibs, false, t + 500000000ULL) == ENUMA_BT_IBS_ACT_NONE);

    /* After 1 s idle with empty TX queue -> emits SLEEP_IND (0xFE).
     * Stay AWAKE if UART TX fails; commit ASLEEP only when txOk == true (#76 Wave C P2). */
    assert(enuma_bt_ibs_check_idle(&ibs, false, t + 20000000ULL + ENUMA_BT_IBS_TX_IDLE_NS) ==
           ENUMA_BT_IBS_ACT_SEND_SLEEP);
    enuma_bt_ibs_commit_sleep(&ibs, false);
    assert(ibs.tx_state == ENUMA_BT_IBS_AWAKE && ibs.sleep_tx_cnt == 0u);
    assert(enuma_bt_ibs_check_idle(&ibs, false, t + 20000000ULL + ENUMA_BT_IBS_TX_IDLE_NS) ==
           ENUMA_BT_IBS_ACT_SEND_SLEEP);
    enuma_bt_ibs_commit_sleep(&ibs, true);
    assert(ibs.tx_state == ENUMA_BT_IBS_ASLEEP && ibs.sleep_tx_cnt == 1u);

    /* 2. Peer-initiated wake (0xFD) -> replies WAKE_ACK (0xFC), marks rx_awake; SLEEP_IND clears. */
    assert(enuma_bt_ibs_on_rx_byte(&ibs, ENUMA_QCA_IBS_WAKE_IND, t + 3000000000ULL, &act));
    assert(act == ENUMA_BT_IBS_ACT_SEND_ACK && ibs.rx_awake && ibs.wake_rx_cnt == 1u);
    assert(!enuma_bt_ibs_on_rx_byte(&ibs, 0x04u, t + 3000000000ULL, &act));
    assert(act == ENUMA_BT_IBS_ACT_NONE);
    assert(enuma_bt_ibs_on_rx_byte(&ibs, ENUMA_QCA_IBS_SLEEP_IND, t + 3100000000ULL, &act));
    assert(act == ENUMA_BT_IBS_ACT_NONE && !ibs.rx_awake && ibs.sleep_rx_cnt == 1u);

    /* 3. Wake retry exhaustion falls back cleanly to AWAKE so TX never deadlocks. */
    uint64_t rt = 5000000000ULL;
    assert(!enuma_bt_ibs_prepare_tx(&ibs, rt, &act) && act == ENUMA_BT_IBS_ACT_SEND_WAKE);
    for (unsigned attempt = 2u; attempt <= ENUMA_BT_IBS_MAX_WAKE_ATTEMPTS; ++attempt) {
        rt += ENUMA_BT_IBS_WAKE_RETRY_NS;
        assert(!enuma_bt_ibs_prepare_tx(&ibs, rt, &act));
        assert(act == ENUMA_BT_IBS_ACT_SEND_WAKE && ibs.wake_attempts == attempt);
    }
    rt += ENUMA_BT_IBS_WAKE_RETRY_NS;
    assert(enuma_bt_ibs_prepare_tx(&ibs, rt, &act));
    assert(act == ENUMA_BT_IBS_ACT_NONE && ibs.tx_state == ENUMA_BT_IBS_AWAKE);
}

static void test_uart6_clock_table(void) {
    EnumaBtUartClkSpec s = {0};
    assert(enuma_bt_uart6_clk_spec(115200u, &s) && s.freq_hz == 7372800u);
    assert(enuma_bt_uart6_clk_spec(3000000u, &s) && s.freq_hz == 48000000u);
    assert(enuma_bt_uart6_clk_spec(3200000u, &s) && s.freq_hz == 51200000u);
    assert(enuma_bt_uart6_clk_spec(4000000u, &s) && s.freq_hz == 64000000u);
    assert(!enuma_bt_uart6_clk_spec(921600u, &s));
}

static void test_bt_telemetry_and_sleep_policy(void) {
    EnumaBtTelemetry t = {0};
    const uint8_t acl_tx[15] = {0x02, 0x01, 0x00, 0x0A, 0x00};
    const uint8_t sco_tx[5] = {0x03, 0x02, 0x00, 0x01, 0x00};
    const uint8_t inq_ev[4] = {0x04, 0x2F, 0x01, 0x00};
    const uint8_t le_ev[4] = {0x04, 0x3E, 0x01, 0x02};
    const uint8_t le_ext_ev[4] = {0x04, 0x3E, 0x01, 0x0D};
    enuma_bt_telemetry_on_tx(&t, acl_tx, sizeof(acl_tx));
    enuma_bt_telemetry_on_tx(&t, sco_tx, sizeof(sco_tx));
    enuma_bt_telemetry_on_rx(&t, acl_tx, sizeof(acl_tx));
    enuma_bt_telemetry_on_rx(&t, sco_tx, sizeof(sco_tx));
    enuma_bt_telemetry_on_rx(&t, inq_ev, sizeof(inq_ev));
    enuma_bt_telemetry_on_rx(&t, le_ev, sizeof(le_ev));
    enuma_bt_telemetry_on_rx(&t, le_ext_ev, sizeof(le_ext_ev));
    assert(t.acl_tx_pkts == 1u && t.acl_tx_bytes == 10u);
    assert(t.acl_rx_pkts == 1u && t.sco_tx_pkts == 1u && t.sco_rx_pkts == 1u);
    assert(t.inq_events == 1u && t.le_adv_events == 1u && t.le_ext_adv_events == 1u);

    /* #11 sleep backoff vs screen-off A2DP immediate wake */
    assert(enuma_bt_idle_sleep_ms(true, true, false, false, false, 1000000000ULL, 500000000ULL) == 50u);
    assert(enuma_bt_idle_sleep_ms(true, true, true, false, false, 1000000000ULL, 500000000ULL) == 1u);
    assert(enuma_bt_idle_sleep_ms(true, true, false, true, false, 1000000000ULL, 500000000ULL) == 1u);
    assert(enuma_bt_idle_sleep_ms(true, true, false, false, false, 600000000ULL, 500000000ULL) == 1u);
    assert(enuma_bt_idle_sleep_ms(true, false, false, false, false, 1000000000ULL, 500000000ULL) == 1u);
    assert(enuma_bt_idle_sleep_ms(false, false, false, false, false, 1000000000ULL, 500000000ULL) == 10u);
}

static void test_tx_failure_retention_and_recovery(void) {
    uint32_t streak = 0u, errs = 0u, drops = 0u;
    /* Transient failures retain frame and do not drop. */
    assert(enuma_bt_tx_handle_result(false, &streak, &errs, &drops) == 0);
    assert(enuma_bt_tx_handle_result(false, &streak, &errs, &drops) == 0);
    assert(streak == 2u && errs == 2u && drops == 0u);
    /* Success consumes frame and resets streak. */
    assert(enuma_bt_tx_handle_result(true, &streak, &errs, &drops) == 1);
    assert(streak == 0u && errs == 2u && drops == 0u);
    /* Bounded retries: 5 consecutive failures trigger recovery drop (-1) and reset streak. */
    for (unsigned i = 0u; i + 1u < ENUMA_BT_TX_MAX_RETRIES; ++i) {
        assert(enuma_bt_tx_handle_result(false, &streak, &errs, &drops) == 0);
    }
    assert(enuma_bt_tx_handle_result(false, &streak, &errs, &drops) == -1);
    assert(streak == 0u && drops == 1u && errs == 2u + ENUMA_BT_TX_MAX_RETRIES);
}

int main(void) {
    test_qca_ver_parser();
    test_nvm_patch_tags_17_27_and_bdaddr();
    test_h4_framing();
    test_ibs_wake_sleep_transitions();
    test_uart6_clock_table();
    test_bt_telemetry_and_sleep_policy();
    test_tx_failure_retention_and_recovery();
    puts("enuma test_bt: PASS (7 suites)");
    return 0;
}
