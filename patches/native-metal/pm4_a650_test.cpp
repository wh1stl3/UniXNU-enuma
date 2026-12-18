// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit & PM4 packet-stream invariant test for Adreno 650 (Gen6 BR-only) emitter.
#include "pm4_a650/ib_writer.hpp"
#include "pm4_a650/pm4_a740_cabi.h"
#include "pm4_a650/a650_reg_guard.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>

using namespace nm::pm4;

struct StreamAudit {
    uint32_t pkt4_count = 0;
    uint32_t pkt7_count = 0;
    uint32_t forbidden_pkt7 = 0;
    uint32_t forbidden_a7_regs = 0;
    uint32_t forbidden_a7_events = 0;
    bool saw_a650_sp_update_cntl = false; // 0xbb08
    bool saw_a650_ndrange0 = false;       // 0xb990
    bool saw_sp_chicken_1400 = false;
    bool saw_sp_dbg_eco = false;
    bool saw_tpl1_dbg_eco = false;
    bool saw_pc_power_2 = false;
    bool saw_vfd_power_2 = false;
};

static StreamAudit audit_a650_pm4(const uint32_t *words, uint32_t count) {
    StreamAudit a{};
    uint32_t i = 0;
    while (i < count) {
        const uint32_t hdr = words[i];
        const uint32_t type = hdr >> 28;
        if (type == 4u) {
            const uint32_t reg = (hdr >> 8) & 0x7FFFFu;
            const uint32_t cnt = hdr & 0x7Fu;
            assert(i + 1u + cnt <= count);
            ++a.pkt4_count;
            for (uint32_t k = 0; k < cnt; ++k) {
                const uint32_t r = reg + k;
                const uint32_t v = words[i + 1u + k];
                if (is_a7xx_only_reg_offset(r)) {
                    std::fprintf(stderr, "FAIL: forbidden A7XX-only reg 0x%04x = 0x%08x\n", r, v);
                    ++a.forbidden_a7_regs;
                }
                if (r == 0xbb08u) a.saw_a650_sp_update_cntl = true;
                if (r == 0xb990u) a.saw_a650_ndrange0 = true;
                if (r == REG_A6XX_SP_CHICKEN_BITS && v == 0x00001400u) a.saw_sp_chicken_1400 = true;
                if (r == REG_A6XX_SP_DBG_ECO_CNTL && v == 0x01000000u) a.saw_sp_dbg_eco = true;
                if (r == REG_A6XX_TPL1_DBG_ECO_CNTL && v == 0x00108000u) a.saw_tpl1_dbg_eco = true;
                if (r == REG_A6XX_PC_POWER_CNTL && v == 2u) a.saw_pc_power_2 = true;
                if (r == REG_A6XX_VFD_POWER_CNTL && v == 2u) a.saw_vfd_power_2 = true;
            }
            i += 1u + cnt;
        } else if (type == 7u) {
            const uint32_t op = (hdr >> 16) & 0x7Fu;
            const uint32_t cnt = hdr & 0x7FFFu;
            assert(i + 1u + cnt <= count);
            ++a.pkt7_count;
            if (op == CP_THREAD_CONTROL || op == CP_BV_BR_COUNT_OPS ||
                op == CP_CCHE_INVALIDATE || op == CP_WAIT_TIMESTAMP ||
                op == CP_MODIFY_TIMESTAMP) {
                std::fprintf(stderr, "FAIL: forbidden A7XX CP packet opcode 0x%02x\n", op);
                ++a.forbidden_pkt7;
            }
            if (op == CP_EVENT_WRITE && cnt >= 1u) {
                const uint32_t ev = words[i + 1u] & 0xFFu;
                if (ev == 50u || ev == 51u || ev == 40u || ev == 32u || ev == 33u || ev == 31u) {
                    std::fprintf(stderr, "FAIL: forbidden A7XX event %u in CP_EVENT_WRITE\n", ev);
                    ++a.forbidden_a7_events;
                }
            }
            if (op == CP_CONTEXT_REG_BUNCH) {
                for (uint32_t k = 0; k + 1u < cnt; k += 2u) {
                    const uint32_t r = words[i + 1u + k];
                    if (is_a7xx_only_reg_offset(r)) {
                        std::fprintf(stderr, "FAIL: forbidden A7XX reg 0x%04x in CP_CONTEXT_REG_BUNCH\n", r);
                        ++a.forbidden_a7_regs;
                    }
                }
            }
            i += 1u + cnt;
        } else {
            std::fprintf(stderr, "FAIL: unexpected PM4 packet type %u (hdr=0x%08x)\n", type, hdr);
            std::abort();
        }
    }
    return a;
}

int main() {
    // 1. Direct IbWriter A650 static-init + BR-only CP packet + event translation + register guard test
    IbLimits lim{};
    lim.max_dwords_per_ib = 8192;
    lim.max_bo_refs_per_ib = 64;
    lim.max_relocs_per_ib = 64;
    lim.max_segments = 4;
    lim.chip_id = NM_ADRENO650_CHIP_ID;
    lim.emit_ib1_preamble = true;

    IbWriter w(lim);
    assert(w.begin_pass(1u, false) == NM_EMIT_OK);
    assert(w.ensure_budget(512u, 0u, 0u, NM_IB_SEG_CONTAINS_COMPUTE, false) == NM_EMIT_OK);
    assert(w.ensure_a740_3d_static_init() == NM_EMIT_OK);

    // Emit A650 compute NDRANGE_0 + SP_UPDATE_CNTL
    assert(w.emit_reg32(SP_CS_NDRANGE_0(A6XX, .kerneldim = 1, .localsizex = 63)) == NM_EMIT_OK);
    assert(w.emit_reg32(SP_UPDATE_CNTL(A6XX, .cs_bindless = 0x1Fu)) == NM_EMIT_OK);

    // Attempt forbidden A7XX packets & A7XX events & A7XX registers — all must be elided/translated!
    const uint32_t thr = CP_THREAD_CONTROL_0_THREAD(CP_SET_THREAD_BOTH);
    assert(w.emit_pkt7(CP_THREAD_CONTROL, &thr, 1) == NM_EMIT_OK);
    assert(w.emit_pkt7(CP_CCHE_INVALIDATE, nullptr, 0) == NM_EMIT_OK);
    const uint32_t ev51 = 51u; // CACHE_INVALIDATE7 -> CACHE_INVALIDATE (49)
    assert(w.emit_pkt7(CP_EVENT_WRITE7, &ev51, 1) == NM_EMIT_OK);
    const uint32_t ev40 = 40u; // LRZ_CACHE_INVALIDATE -> LRZ_FLUSH_INVALIDATE (38)
    assert(w.emit_pkt7(CP_EVENT_WRITE7, &ev40, 1) == NM_EMIT_OK);
    const uint32_t dummy = 0x12345678u;
    assert(w.emit_pkt4(0x0ce2u, &dummy, 1) == NM_EMIT_OK); // A7XX-only SP_UNKNOWN_0CE2 -> elided!

    assert(w.end_pass(1u) == NM_EMIT_OK);
    SegmentedBatch batch;
    assert(w.finish(batch) == NM_EMIT_OK);
    const StreamAudit a = audit_a650_pm4(batch.words.data(), static_cast<uint32_t>(batch.words.size()));

    assert(a.pkt4_count > 10u);
    assert(a.pkt7_count > 0u);
    assert(a.forbidden_pkt7 == 0u);
    assert(a.forbidden_a7_regs == 0u);
    assert(a.forbidden_a7_events == 0u);
    assert(a.saw_a650_sp_update_cntl);
    assert(a.saw_a650_ndrange0);
    assert(a.saw_sp_chicken_1400);
    assert(a.saw_sp_dbg_eco);
    assert(a.saw_tpl1_dbg_eco);
    assert(a.saw_pc_power_2);
    assert(a.saw_vfd_power_2);

    std::printf("[PASS] pm4_a650_test: words=%zu pkt4=%u pkt7=%u forbidden_pkt7=0 forbidden_regs=0 forbidden_events=0\n",
                batch.words.size(), a.pkt4_count, a.pkt7_count);
    return 0;
}
