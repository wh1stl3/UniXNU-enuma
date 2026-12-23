// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit & PM4 packet-stream invariant test for Adreno 650 (Gen6 BR-only) emitter.
#include "pm4_a650/ib_writer.hpp"
#include "pm4_a650/pm4_a740_cabi.h"
#include "pm4_a650/descriptors_a740.h"
#include "pm4_a650/ubwc_a740.h"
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
    uint32_t forbidden_cache_flush_06 = 0;
    uint32_t cache_flush_ts_count = 0;
    uint32_t ccu_flush_color_ts_count = 0;
    uint32_t ccu_flush_depth_ts_count = 0;
    uint32_t ts_with_bit30_count = 0;
    uint32_t ts_without_bit30_count = 0;
    std::vector<uint64_t> ts_vas;
    bool saw_a650_sp_update_cntl = false; // 0xbb08
    uint32_t saw_sp_update_cntl_9f = 0;   // 0xbb08 == 0x9f
    uint32_t saw_sp_update_cntl_8f = 0;   // 0xbb08 == 0x8f
    uint32_t sp_update_cntl_cs_bindless_mask = 0;
    bool saw_a650_ndrange0 = false;       // 0xb990
    bool saw_sp_chicken_1400 = false;
    bool saw_sp_dbg_eco = false;
    bool saw_tpl1_dbg_eco = false;
    bool saw_pc_power_2 = false;
    bool saw_vfd_power_2 = false;
    bool saw_vpc_gs_param_ff = false;     // 0x9100 == 0xff
    bool saw_pc_prim_cntl6_0 = false;     // 0x9b06 == 0
    uint32_t load_state6_geom_shader = 0; // CP_LOAD_STATE6_GEOM ST6_SHADER SS6_INDIRECT SB6_VS_SHADER
    uint32_t load_state6_frag_shader = 0; // CP_LOAD_STATE6_FRAG ST6_SHADER SS6_INDIRECT SB6_FS_SHADER
    uint32_t sp_cs_bindless_slots = 0;    // bitmask of 0xa9e8 + 2*s
    uint32_t hlsq_cs_bindless_slots = 0;  // bitmask of 0xb9c0 + 2*s
    uint32_t forbidden_uav_base_writes = 0; // 0xab1a (SP_GFX_UAV_BASE) or 0xa9f2 (SP_CS_UAV_BASE)
    uint32_t a2d_blit_count = 0;
    uint32_t cp_mem_to_mem_count = 0;
    uint32_t wait_for_me_count = 0;
    uint64_t first_m2m_dst_va = 0;
    uint64_t last_m2m_dst_va = 0;
    uint32_t a6xx_gras_a2d_blt_cntl = 0;    // 0x8400
    uint32_t a6xx_sp_a2d_output_info = 0;   // 0xacc0
    uint32_t a6xx_tpl1_a2d_src_info = 0;    // 0xb4c0
    uint32_t a6xx_tpl1_a2d_src_pitch = 0;   // 0xb4c4
    uint32_t a6xx_tpl1_a2d_flag_base = 0;   // 0xb4ca
    uint32_t forbidden_a7_a2d_regs = 0;     // 0xa9bf, 0xb2c0..0xb2d2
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
                if (r == 0xa9bfu || (r >= 0xb2c0u && r <= 0xb2d2u)) {
                    std::fprintf(stderr, "FAIL: forbidden A7XX A2D reg 0x%04x = 0x%08x\n", r, v);
                    ++a.forbidden_a7_a2d_regs;
                }
                if (r == 0x8400u) ++a.a6xx_gras_a2d_blt_cntl;
                if (r == 0xacc0u) ++a.a6xx_sp_a2d_output_info;
                if (r == 0xb4c0u) ++a.a6xx_tpl1_a2d_src_info;
                if (r == 0xb4c4u) ++a.a6xx_tpl1_a2d_src_pitch;
                if (r == 0xb4cau) ++a.a6xx_tpl1_a2d_flag_base;
                if (r == 0xab1au || r == 0xa9f2u) {
                    std::fprintf(stderr, "FAIL: forbidden UAV_BASE clobber reg 0x%04x = 0x%08x\n", r, v);
                    ++a.forbidden_uav_base_writes;
                }
                if (r == 0xbb08u) {
                    a.saw_a650_sp_update_cntl = true;
                    if (v == 0x9fu) ++a.saw_sp_update_cntl_9f;
                    if (v == 0x8fu) ++a.saw_sp_update_cntl_8f;
                    const uint32_t cs_bl = (v >> 9u) & 0x1Fu;
                    if (cs_bl != 0u) a.sp_update_cntl_cs_bindless_mask = cs_bl;
                }
                if (r == 0xb990u) a.saw_a650_ndrange0 = true;
                if (r == REG_A6XX_SP_CHICKEN_BITS && v == 0x00001400u) a.saw_sp_chicken_1400 = true;
                if (r == REG_A6XX_SP_DBG_ECO_CNTL && v == 0x01000000u) a.saw_sp_dbg_eco = true;
                if (r == REG_A6XX_TPL1_DBG_ECO_CNTL && v == 0x00108000u) a.saw_tpl1_dbg_eco = true;
                if (r == REG_A6XX_PC_POWER_CNTL && v == 2u) a.saw_pc_power_2 = true;
                if (r == REG_A6XX_VFD_POWER_CNTL && v == 2u) a.saw_vfd_power_2 = true;
                if (r == 0x9100u && v == 0xffu) a.saw_vpc_gs_param_ff = true;
                if (r == 0x9b06u && v == 0u) a.saw_pc_prim_cntl6_0 = true;
                if (r >= 0xa9e8u && r < 0xa9e8u + 10u && ((r - 0xa9e8u) % 2u) == 0u) {
                    a.sp_cs_bindless_slots |= (1u << ((r - 0xa9e8u) / 2u));
                }
                if (r >= 0xb9c0u && r < 0xb9c0u + 10u && ((r - 0xb9c0u) % 2u) == 0u) {
                    a.hlsq_cs_bindless_slots |= (1u << ((r - 0xb9c0u) / 2u));
                }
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
            if (op == CP_BLIT) ++a.a2d_blit_count;
            if (op == CP_MEM_TO_MEM || op == CP_MEMCPY) ++a.cp_mem_to_mem_count;
            if (op == CP_MEM_TO_MEM && cnt >= 5u) {
                const uint64_t dva = static_cast<uint64_t>(words[i + 2u]) |
                                     (static_cast<uint64_t>(words[i + 3u]) << 32u);
                if (a.first_m2m_dst_va == 0ULL) a.first_m2m_dst_va = dva;
                a.last_m2m_dst_va = dva;
            }
            if (op == CP_WAIT_FOR_ME) ++a.wait_for_me_count;
            if (op == CP_LOAD_STATE6_GEOM && cnt >= 3u) {
                const uint32_t w0 = words[i + 1u];
                const uint32_t stype = (w0 & CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> CP_LOAD_STATE6_0_STATE_TYPE__SHIFT;
                const uint32_t ssrc = (w0 & CP_LOAD_STATE6_0_STATE_SRC__MASK) >> CP_LOAD_STATE6_0_STATE_SRC__SHIFT;
                const uint32_t sblk = (w0 & CP_LOAD_STATE6_0_STATE_BLOCK__MASK) >> CP_LOAD_STATE6_0_STATE_BLOCK__SHIFT;
                if (stype == ST6_SHADER && ssrc == SS6_INDIRECT && sblk == SB6_VS_SHADER) {
                    ++a.load_state6_geom_shader;
                }
            }
            if (op == CP_LOAD_STATE6_FRAG && cnt >= 3u) {
                const uint32_t w0 = words[i + 1u];
                const uint32_t stype = (w0 & CP_LOAD_STATE6_0_STATE_TYPE__MASK) >> CP_LOAD_STATE6_0_STATE_TYPE__SHIFT;
                const uint32_t ssrc = (w0 & CP_LOAD_STATE6_0_STATE_SRC__MASK) >> CP_LOAD_STATE6_0_STATE_SRC__SHIFT;
                const uint32_t sblk = (w0 & CP_LOAD_STATE6_0_STATE_BLOCK__MASK) >> CP_LOAD_STATE6_0_STATE_BLOCK__SHIFT;
                if (stype == ST6_SHADER && ssrc == SS6_INDIRECT && sblk == SB6_FS_SHADER) {
                    ++a.load_state6_frag_shader;
                }
            }
            if (op == CP_EVENT_WRITE && cnt >= 1u) {
                const uint32_t w0 = words[i + 1u];
                const uint32_t ev = w0 & 0xFFu;
                if (ev == 50u || ev == 51u || ev == 40u || ev == 32u || ev == 33u || ev == 31u) {
                    std::fprintf(stderr, "FAIL: forbidden A7XX event %u in CP_EVENT_WRITE\n", ev);
                    ++a.forbidden_a7_events;
                }
                if (ev == static_cast<uint32_t>(CACHE_FLUSH)) {
                    std::fprintf(stderr, "FAIL: forbidden A2XX-A4XX CACHE_FLUSH (0x06) in CP_EVENT_WRITE\n");
                    ++a.forbidden_cache_flush_06;
                }
                if (ev == static_cast<uint32_t>(CACHE_FLUSH_TS) ||
                    ev == static_cast<uint32_t>(PC_CCU_FLUSH_COLOR_TS) ||
                    ev == static_cast<uint32_t>(PC_CCU_FLUSH_DEPTH_TS)) {
                    assert(cnt == 4u);
                    const uint64_t va = static_cast<uint64_t>(words[i + 2u]) |
                                        (static_cast<uint64_t>(words[i + 3u]) << 32u);
                    assert(va != 0ULL);
                    a.ts_vas.push_back(va);
                    if (ev == static_cast<uint32_t>(CACHE_FLUSH_TS)) ++a.cache_flush_ts_count;
                    if (ev == static_cast<uint32_t>(PC_CCU_FLUSH_COLOR_TS)) ++a.ccu_flush_color_ts_count;
                    if (ev == static_cast<uint32_t>(PC_CCU_FLUSH_DEPTH_TS)) ++a.ccu_flush_depth_ts_count;
                    if ((w0 & CP_EVENT_WRITE_0_TIMESTAMP) != 0u) ++a.ts_with_bit30_count;
                    else ++a.ts_without_bit30_count;
                }
            }
            if (op == CP_CONTEXT_REG_BUNCH) {
                for (uint32_t k = 0; k + 1u < cnt; k += 2u) {
                    const uint32_t r = words[i + 1u + k];
                    const uint32_t v = words[i + 2u + k];
                    if (is_a7xx_only_reg_offset(r)) {
                        std::fprintf(stderr, "FAIL: forbidden A7XX reg 0x%04x in CP_CONTEXT_REG_BUNCH\n", r);
                        ++a.forbidden_a7_regs;
                    }
                    if (r == 0xa9bfu || (r >= 0xb2c0u && r <= 0xb2d2u)) {
                        std::fprintf(stderr, "FAIL: forbidden A7XX A2D reg 0x%04x in CRB\n", r);
                        ++a.forbidden_a7_a2d_regs;
                    }
                    if (r == 0xab1au || r == 0xa9f2u) {
                        std::fprintf(stderr, "FAIL: forbidden UAV_BASE clobber reg 0x%04x in CRB\n", r);
                        ++a.forbidden_uav_base_writes;
                    }
                    if (r == 0xbb08u) {
                        a.saw_a650_sp_update_cntl = true;
                        if (v == 0x9fu) ++a.saw_sp_update_cntl_9f;
                        if (v == 0x8fu) ++a.saw_sp_update_cntl_8f;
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
    // 0. Default IbLimits chip_id must be NM_ADRENO650_CHIP_ID (Patch 0010 P1).
    {
        IbLimits def{};
        assert(def.chip_id == NM_ADRENO650_CHIP_ID);
    }

    // 1. Direct IbWriter A650 static-init + BR-only CP packet + event translation + register guard test
    IbLimits lim{};
    lim.max_dwords_per_ib = 8192;
    lim.max_bo_refs_per_ib = 64;
    lim.max_relocs_per_ib = 64;
    lim.max_segments = 4;
    lim.chip_id = NM_ADRENO650_CHIP_ID;
    lim.emit_ib1_preamble = true;
    // 2D UI / color-only batch: 4 KiB scratch page with LRZ disabled (lrz_scratch_bytes == 0).
    lim.lrz_scratch_va = 0x10000000ULL;
    lim.lrz_scratch_bytes = 0u;

    IbWriter w(lim);
    assert(w.begin_pass(1u, false) == NM_EMIT_OK);
    assert(w.ensure_budget(512u, 0u, 0u, NM_IB_SEG_CONTAINS_COMPUTE, false) == NM_EMIT_OK);
    assert(w.ensure_a740_3d_static_init() == NM_EMIT_OK);

    // Emit A650 compute NDRANGE_0 + SP_UPDATE_CNTL
    assert(w.emit_reg32(SP_CS_NDRANGE_0(A6XX, .kerneldim = 1, .localsizex = 63)) == NM_EMIT_OK);
    assert(w.emit_reg32(SP_UPDATE_CNTL(A6XX, .cs_bindless = 0x1Fu)) == NM_EMIT_OK);

    // Emit translated A7XX events (1-dword and 4-dword) + elided A7XX reg
    const uint32_t ev50 = 50u; // CACHE_FLUSH7 -> CACHE_FLUSH_TS (0x04) with 4-dword ts_va
    assert(w.emit_pkt7(CP_EVENT_WRITE7, &ev50, 1) == NM_EMIT_OK);
    const uint32_t ev49 = 49u; // CACHE_CLEAN -> CACHE_FLUSH_TS (0x04) with 4-dword ts_va
    assert(w.emit_pkt7(CP_EVENT_WRITE7, &ev49, 1) == NM_EMIT_OK);
    const uint32_t ev33 = 33u; // CCU_CLEAN_COLOR -> PC_CCU_FLUSH_COLOR_TS (0x1d) with 4-dword ts_va
    assert(w.emit_pkt7(CP_EVENT_WRITE7, &ev33, 1) == NM_EMIT_OK);
    const uint32_t ev32 = 32u; // CCU_CLEAN_DEPTH -> PC_CCU_FLUSH_DEPTH_TS (0x1c) with 4-dword ts_va
    assert(w.emit_pkt7(CP_EVENT_WRITE7, &ev32, 1) == NM_EMIT_OK);
    const uint32_t ev4_user[4] = {
        50u | CP_EVENT_WRITE7_0_WRITE_SRC(EV_WRITE_USER_32B),
        0x10000100u, 0u, 0xCAFEBABEu,
    };
    assert(w.emit_pkt7(CP_EVENT_WRITE7, ev4_user, 4) == NM_EMIT_OK);
    const uint32_t ev4_ts[4] = {
        50u | CP_EVENT_WRITE7_0_WRITE_SRC(EV_WRITE_TIMESTAMP_SUM),
        0x10000200u, 0u, 0u,
    };
    assert(w.emit_pkt7(CP_EVENT_WRITE7, ev4_ts, 4) == NM_EMIT_OK);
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
    assert(a.forbidden_cache_flush_06 == 0u);
    assert(a.forbidden_uav_base_writes == 0u);
    assert(a.cache_flush_ts_count >= 4u);
    assert(a.ccu_flush_color_ts_count >= 1u);
    assert(a.ccu_flush_depth_ts_count >= 1u);
    assert(a.ts_with_bit30_count == 1u);
    assert(a.ts_without_bit30_count >= 5u);
    assert(a.saw_a650_sp_update_cntl);
    assert(a.saw_a650_ndrange0);
    assert(a.saw_sp_chicken_1400);
    assert(a.saw_sp_dbg_eco);
    assert(a.saw_tpl1_dbg_eco);
    assert(a.saw_pc_power_2);
    assert(a.saw_vfd_power_2);
    // Patch 0010 P4: A650 static init emits VPC_GS_PARAM (0x9100=0xff) and PC_PRIMITIVE_CNTL_6 (0x9b06=0).
    assert(a.saw_vpc_gs_param_ff);
    assert(a.saw_pc_prim_cntl6_0);

    // 2. Depth batch: tail 4 KiB page is at lrz_scratch_va + lrz_scratch_bytes (disjoint from LRZ).
    IbLimits lim3d = lim;
    lim3d.lrz_scratch_va = 0x20000000ULL;
    lim3d.lrz_scratch_bytes = 6u * 1024u * 1024u;
    IbWriter w3d(lim3d);
    assert(w3d.begin_pass(2u, false) == NM_EMIT_OK);
    assert(w3d.ensure_budget(128u, 0u, 0u, NM_IB_SEG_CONTAINS_COMPUTE, false) == NM_EMIT_OK);
    assert(w3d.emit_pkt7(CP_EVENT_WRITE7, &ev50, 1) == NM_EMIT_OK);
    assert(w3d.end_pass(2u) == NM_EMIT_OK);
    SegmentedBatch batch3d;
    assert(w3d.finish(batch3d) == NM_EMIT_OK);
    const StreamAudit a3d = audit_a650_pm4(batch3d.words.data(), static_cast<uint32_t>(batch3d.words.size()));
    assert(a3d.forbidden_cache_flush_06 == 0u);
    assert(!a3d.ts_vas.empty());
    for (uint64_t va : a3d.ts_vas) {
        assert(va == 0x20600000ULL);
    }

    // 3. Missing scratch VA must fail with NM_EMIT_ERR_INVALID_ARGUMENT (never fall back to 0x06).
    IbLimits lim0 = lim;
    lim0.lrz_scratch_va = 0ULL;
    lim0.lrz_scratch_bytes = 0u;
    lim0.oq_scratch_va = 0ULL;
    lim0.vsc_bo_va = 0ULL;
    IbWriter w0(lim0);
    assert(w0.begin_pass(3u, false) == NM_EMIT_OK);
    assert(w0.ensure_budget(128u, 0u, 0u, NM_IB_SEG_CONTAINS_COMPUTE, false) == NM_EMIT_OK);
    assert(w0.emit_pkt7(CP_EVENT_WRITE7, &ev50, 1) == NM_EMIT_ERR_INVALID_ARGUMENT);

    // 4. Patch 0010 P1: Precompiled PSO SDS Group 0 (full + binning) must emit ST6_SHADER + 0xbb08!
    {
        NmRenderPipelinePayload pl{};
        pl.vs_va = 0x30001000ULL;
        pl.vs_constlen_vec4s = 8u;
        pl.vs_instrlen = 4u;
        pl.vs_full_regs = 4u;
        pl.fs_va = 0x30002000ULL;
        pl.fs_constlen_vec4s = 8u;
        pl.fs_instrlen = 4u;
        pl.fs_full_regs = 4u;
        pl.vpc_stride = 4u;
        pl.pos_loc = 0u;
        pl.psize_loc = 255u;
        pl.vfd_vertex_regid = 0xFCu;
        pl.vfd_instance_regid = 0xFCu;
        pl.ps_ij_persp_pixel_regid = 0xFCu;

        uint32_t sds_words[1024]{};
        uint32_t sds_cnt = 0u;
        assert(nm_pm4_a740_compile_pso_draw_state(&pl, nullptr, nullptr, nullptr,
                                                  sds_words, 1024u, &sds_cnt) == NM_EMIT_OK);
        assert(sds_cnt > 0u);
        const StreamAudit asds = audit_a650_pm4(sds_words, sds_cnt);
        assert(asds.forbidden_a7_regs == 0u);
        assert(asds.forbidden_pkt7 == 0u);
        assert(asds.forbidden_a7_events == 0u);
        assert(asds.forbidden_uav_base_writes == 0u);
        assert(!asds.saw_a650_sp_update_cntl);
        assert(asds.load_state6_geom_shader == 1u);
        assert(asds.load_state6_frag_shader == 1u);

        uint32_t bin_words[1024]{};
        uint32_t bin_cnt = 0u;
        assert(nm_pm4_a740_compile_pso_draw_state_binning(&pl, nullptr, nullptr, nullptr,
                                                          bin_words, 1024u, &bin_cnt) == NM_EMIT_OK);
        assert(bin_cnt > 0u);
        const StreamAudit abin = audit_a650_pm4(bin_words, bin_cnt);
        assert(abin.forbidden_a7_regs == 0u);
        assert(abin.forbidden_pkt7 == 0u);
        assert(abin.forbidden_a7_events == 0u);
        assert(abin.forbidden_uav_base_writes == 0u);
        assert(!abin.saw_a650_sp_update_cntl);
        assert(abin.load_state6_geom_shader == 1u);
        assert(abin.load_state6_frag_shader == 0u);

        // Dynamic inline paths MUST emit SP_UPDATE_CNTL (0xbb08 = 0x9f full / 0x8f binning) inline.
        IbLimits lim_dyn{};
        lim_dyn.max_segments = 1;
        lim_dyn.emit_ib1_preamble = false;
        lim_dyn.max_dwords_per_ib = 1024u;
        lim_dyn.chip_id = NM_ADRENO650_CHIP_ID;
        IbWriter wd(lim_dyn);
        assert(wd.ensure_budget(512u, 0, 0, NM_IB_SEG_CONTAINS_RENDER_PASS) == NM_EMIT_OK);
        assert(emit_render_pipeline_state_dynamic(wd, pl, nullptr, nullptr, nullptr) == NM_EMIT_OK);
        SegmentedBatch bd;
        assert(wd.finish(bd) == NM_EMIT_OK);
        const StreamAudit adyn = audit_a650_pm4(bd.words.data(), static_cast<uint32_t>(bd.words.size()));
        assert(adyn.forbidden_a7_regs == 0u);
        assert(adyn.forbidden_pkt7 == 0u);
        assert(adyn.saw_sp_update_cntl_9f >= 1u);

        IbWriter wdb(lim_dyn);
        assert(wdb.ensure_budget(512u, 0, 0, NM_IB_SEG_CONTAINS_RENDER_PASS) == NM_EMIT_OK);
        assert(emit_render_pipeline_state_binning_dynamic(wdb, pl, nullptr, nullptr, nullptr) == NM_EMIT_OK);
        SegmentedBatch bdb;
        assert(wdb.finish(bdb) == NM_EMIT_OK);
        const StreamAudit adynb = audit_a650_pm4(bdb.words.data(), static_cast<uint32_t>(bdb.words.size()));
        assert(adynb.forbidden_a7_regs == 0u);
        assert(adynb.forbidden_pkt7 == 0u);
        assert(adynb.saw_sp_update_cntl_8f >= 1u);
    }

    // 5. Patch 0010 P2: A650 unaligned linear B2T forces disable_unaligned_a2d=true -> CP_MEM_TO_MEM (no CP_BLIT).
    {
        NmBufferTextureCopyPayload cp{};
        cp.buf_va = 0x40000004ULL; // 4B-aligned, NOT 64B-aligned!
        cp.tex_va = 0x41000000ULL;
        cp.tex_size_bytes = 32u * 128u;
        cp.buf_bytes_per_row = 128u;
        cp.tex_bytes_per_row = 128u;
        cp.tex_width = 32u;
        cp.tex_height = 32u;
        cp.origin_x = 0u;
        cp.origin_y = 0u;
        cp.copy_width = 32u;
        cp.copy_height = 32u;
        cp.pixel_format = NM_FMT_BGRA8_UNORM;
        cp.tex_layout = NM_LAYOUT_LINEAR;

        NmCommandRecord rec{};
        rec.opcode = NM_CMD_BLIT_COPY_BUFFER_TO_TEXTURE;
        rec.payload_offset = 0u;
        rec.payload_bytes = sizeof(cp);

        const uint32_t hdr_sz = sizeof(NmCommandBatchHeader);
        const uint32_t cmd_off = hdr_sz;
        const uint32_t pay_off = cmd_off + sizeof(rec);
        const uint32_t tot_sz = pay_off + sizeof(cp);
        std::vector<uint8_t> blob(tot_sz, 0u);

        NmCommandBatchHeader hdr{};
        hdr.magic = NM_COMMAND_BATCH_MAGIC;
        hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
        hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
        hdr.total_bytes = tot_sz;
        hdr.header_bytes = hdr_sz;
        hdr.backend_kind = NM_BACKEND_XNU_ADRENO;
        hdr.address_space_generation = 1ULL;
        hdr.batch_id = 1ULL;
        hdr.command_count = 1u;
        hdr.commands_offset = cmd_off;
        hdr.commands_bytes = sizeof(rec);
        hdr.resources_offset = pay_off;
        hdr.resources_bytes = 0u;
        hdr.relocs_offset = pay_off;
        hdr.relocs_bytes = 0u;
        hdr.fences_offset = pay_off;
        hdr.fences_bytes = 0u;
        hdr.payload_offset = pay_off;
        hdr.payload_bytes = sizeof(cp);
        std::memcpy(blob.data(), &hdr, sizeof(hdr));
        std::memcpy(blob.data() + cmd_off, &rec, sizeof(rec));
        std::memcpy(blob.data() + pay_off, &cp, sizeof(cp));

        NmPm4EmitConfig cfg{};
        cfg.max_dwords_per_ib = 8192u;
        cfg.max_bo_refs_per_ib = 64u;
        cfg.max_relocs_per_ib = 64u;
        cfg.max_segments = 4u;
        cfg.chip_id = NM_ADRENO650_CHIP_ID;
        cfg.lrz_scratch_va = 0x10000000ULL;
        cfg.lrz_scratch_bytes = 0u;

        NmPm4SegmentedResult res{};
        assert(nm_pm4_a740_emit_batch_inprocess(blob.data(), blob.size(), 1ULL, &cfg, &res) == NM_EMIT_OK);
        assert(res.word_count > 0u);
        const StreamAudit ab2t = audit_a650_pm4(res.words, res.word_count);
        assert(ab2t.forbidden_a7_regs == 0u);
        assert(ab2t.forbidden_pkt7 == 0u);
        assert(ab2t.forbidden_a7_events == 0u);
        assert(ab2t.forbidden_uav_base_writes == 0u);
        assert(ab2t.a2d_blit_count == 0u);
        assert(ab2t.cp_mem_to_mem_count > 0u);
        nm_pm4_a740_result_free(&res);
    }

    // 6. Patch 0010 P3: Multi-segment IB1 continuation open_segment(true) must restore ONLY
    //    bindless slots 0..4, emit HLSQ_CS_BINDLESS_BASE + SP_UPDATE_CNTL(0xbb08), and
    //    NEVER clobber SP_CS_UAV_BASE (0xa9f2) or SP_GFX_UAV_BASE (0xab1a)!
    {
        IbLimits lim_seg = lim;
        lim_seg.max_dwords_per_ib = 2048u;
        lim_seg.max_segments = 4u;
        IbWriter ws(lim_seg);
        assert(ws.ensure_budget(64u, 0u, 0u, NM_IB_SEG_CONTAINS_COMPUTE, false) == NM_EMIT_OK);

        PersistentComputeState pcs{};
        pcs.valid = true;
        pcs.shader_va = 0x50000000ULL;
        pcs.constlen_vec4s = 4u;
        pcs.full_regs = 4u;
        pcs.instrlen = 2u;
        pcs.shader_token.id = 1ULL;
        pcs.shader_token.generation = 1u;
        ws.set_compute_state(pcs);
        NmResourceToken dummy_tok{};
        dummy_tok.id = 2ULL;
        dummy_tok.generation = 1u;
        // Valid A650 slots: 0, 1, 4
        ws.set_compute_bindless(0u, 0x51000000ULL, dummy_tok);
        ws.set_compute_bindless(1u, 0x51001000ULL, dummy_tok);
        ws.set_compute_bindless(4u, 0x51004000ULL, dummy_tok);
        // Out-of-range A7XX slots 5..7: slot 5 would alias SP_CS_UAV_BASE (0xa9f2) on A650!
        ws.set_compute_bindless(5u, 0x51005000ULL, dummy_tok);
        ws.set_compute_bindless(6u, 0x51006000ULL, dummy_tok);
        ws.set_compute_bindless(7u, 0x51007000ULL, dummy_tok);

        // Consume budget in segment 0, then force continuation segment split (open_segment(true)).
        std::vector<uint32_t> nops(1400u, 0u);
        assert(ws.emit_pkt7(CP_NOP, nops.data(), static_cast<uint32_t>(nops.size())) == NM_EMIT_OK);
        assert(ws.ensure_budget(400u, 0u, 0u, NM_IB_SEG_CONTAINS_COMPUTE, false) == NM_EMIT_OK);
        assert(ws.segment_count() >= 2u);

        SegmentedBatch bseg;
        assert(ws.finish(bseg) == NM_EMIT_OK);
        assert(bseg.segments.size() >= 2u);
        const auto &seg1 = bseg.segments[1];
        const StreamAudit aseg1 = audit_a650_pm4(bseg.words.data() + seg1.word_offset, seg1.word_count);
        assert(aseg1.forbidden_a7_regs == 0u);
        assert(aseg1.forbidden_pkt7 == 0u);
        assert(aseg1.forbidden_a7_events == 0u);
        assert(aseg1.forbidden_uav_base_writes == 0u);
        const uint32_t expected_slots = (1u << 0u) | (1u << 1u) | (1u << 4u);
        assert(aseg1.sp_cs_bindless_slots == expected_slots);
        assert(aseg1.hlsq_cs_bindless_slots == expected_slots);
        assert(aseg1.sp_update_cntl_cs_bindless_mask == expected_slots);
    }

    // 7. Patch 0011 P2: A650 64B-aligned linear T2B and B2T must use CP_MEMCPY (zero A2D BLIT_OP_SCALE) + CP_WAIT_FOR_ME.
    for (uint32_t op : {static_cast<uint32_t>(NM_CMD_BLIT_COPY_TEXTURE_TO_BUFFER),
                        static_cast<uint32_t>(NM_CMD_BLIT_COPY_BUFFER_TO_TEXTURE)}) {
        NmBufferTextureCopyPayload cp{};
        cp.buf_va = 0x42000000ULL; // 64B-aligned!
        cp.tex_va = 0x43000000ULL; // 64B-aligned!
        cp.tex_size_bytes = 64u * 256u;
        cp.buf_bytes_per_row = 256u;
        cp.tex_bytes_per_row = 256u;
        cp.tex_width = 64u;
        cp.tex_height = 64u;
        cp.origin_x = 0u;
        cp.origin_y = 0u;
        cp.copy_width = 64u;
        cp.copy_height = 32u;
        cp.pixel_format = NM_FMT_BGRA8_UNORM;
        cp.tex_layout = NM_LAYOUT_LINEAR;

        NmCommandRecord rec{};
        rec.opcode = op;
        rec.payload_offset = 0u;
        rec.payload_bytes = sizeof(cp);

        const uint32_t hdr_sz = sizeof(NmCommandBatchHeader);
        const uint32_t cmd_off = hdr_sz;
        const uint32_t pay_off = cmd_off + sizeof(rec);
        const uint32_t tot_sz = pay_off + sizeof(cp);
        std::vector<uint8_t> blob(tot_sz, 0u);

        NmCommandBatchHeader hdr{};
        hdr.magic = NM_COMMAND_BATCH_MAGIC;
        hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
        hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
        hdr.total_bytes = tot_sz;
        hdr.header_bytes = hdr_sz;
        hdr.backend_kind = NM_BACKEND_XNU_ADRENO;
        hdr.address_space_generation = 1ULL;
        hdr.batch_id = 2ULL;
        hdr.command_count = 1u;
        hdr.commands_offset = cmd_off;
        hdr.commands_bytes = sizeof(rec);
        hdr.resources_offset = pay_off;
        hdr.resources_bytes = 0u;
        hdr.relocs_offset = pay_off;
        hdr.relocs_bytes = 0u;
        hdr.fences_offset = pay_off;
        hdr.fences_bytes = 0u;
        hdr.payload_offset = pay_off;
        hdr.payload_bytes = sizeof(cp);
        std::memcpy(blob.data(), &hdr, sizeof(hdr));
        std::memcpy(blob.data() + cmd_off, &rec, sizeof(rec));
        std::memcpy(blob.data() + pay_off, &cp, sizeof(cp));

        NmPm4EmitConfig cfg{};
        cfg.max_dwords_per_ib = 8192u;
        cfg.max_bo_refs_per_ib = 64u;
        cfg.max_relocs_per_ib = 64u;
        cfg.max_segments = 4u;
        cfg.chip_id = NM_ADRENO650_CHIP_ID;
        cfg.lrz_scratch_va = 0x10000000ULL;

        NmPm4SegmentedResult res{};
        assert(nm_pm4_a740_emit_batch_inprocess(blob.data(), blob.size(), 1ULL, &cfg, &res) == NM_EMIT_OK);
        const StreamAudit au = audit_a650_pm4(res.words, res.word_count);
        assert(au.forbidden_a7_regs == 0u);
        assert(au.forbidden_pkt7 == 0u);
        assert(au.forbidden_a7_events == 0u);
        assert(au.a2d_blit_count == 0u);
        assert(au.cp_mem_to_mem_count > 0u);
        assert(au.wait_for_me_count >= 2u);
        nm_pm4_a740_result_free(&res);
    }

    // 8. Patch 0011 P2: A650 linear same-format T2T (contiguous + strided) must use CP_MEMCPY (zero A2D BLIT_OP_SCALE) + CP_WAIT_FOR_ME.
    for (int mode = 0; mode < 2; ++mode) {
        const uint32_t w = (mode == 0) ? 64u : 32u;
        const uint32_t h = (mode == 0) ? 32u : 16u;
        const uint32_t s_stride = (mode == 0) ? 256u : 256u; // mode 1: row_bytes=128 < stride=256 (strided!)
        const uint32_t d_stride = (mode == 0) ? 256u : 320u;
        NmCommandRecord rec{};
        rec.opcode = NM_CMD_BLIT_COPY_TEXTURE;
        rec.inline_args[0] = 0x44000000ULL;
        rec.inline_args[1] = 0x45000000ULL;
        rec.inline_args[2] = static_cast<uint64_t>(w) | (static_cast<uint64_t>(h) << 32u);
        rec.inline_args[3] = static_cast<uint64_t>(s_stride) | (static_cast<uint64_t>(d_stride) << 32u);
        rec.inline_args[4] = static_cast<uint64_t>(NM_FMT_BGRA8_UNORM) |
                             (static_cast<uint64_t>(NM_FMT_BGRA8_UNORM) << 16u) |
                             (static_cast<uint64_t>(NM_LAYOUT_LINEAR) << 32u) |
                             (static_cast<uint64_t>(NM_LAYOUT_LINEAR) << 48u);

        const uint32_t hdr_sz = sizeof(NmCommandBatchHeader);
        const uint32_t cmd_off = hdr_sz;
        const uint32_t tot_sz = cmd_off + sizeof(rec);
        std::vector<uint8_t> blob(tot_sz, 0u);

        NmCommandBatchHeader hdr{};
        hdr.magic = NM_COMMAND_BATCH_MAGIC;
        hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
        hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
        hdr.total_bytes = tot_sz;
        hdr.header_bytes = hdr_sz;
        hdr.backend_kind = NM_BACKEND_XNU_ADRENO;
        hdr.address_space_generation = 1ULL;
        hdr.batch_id = 3ULL + static_cast<uint64_t>(mode);
        hdr.command_count = 1u;
        hdr.commands_offset = cmd_off;
        hdr.commands_bytes = sizeof(rec);
        hdr.resources_offset = tot_sz;
        hdr.relocs_offset = tot_sz;
        hdr.fences_offset = tot_sz;
        hdr.payload_offset = tot_sz;
        std::memcpy(blob.data(), &hdr, sizeof(hdr));
        std::memcpy(blob.data() + cmd_off, &rec, sizeof(rec));

        NmPm4EmitConfig cfg{};
        cfg.max_dwords_per_ib = 8192u;
        cfg.max_bo_refs_per_ib = 64u;
        cfg.max_relocs_per_ib = 64u;
        cfg.max_segments = 4u;
        cfg.chip_id = NM_ADRENO650_CHIP_ID;
        cfg.lrz_scratch_va = 0x10000000ULL;

        NmPm4SegmentedResult res{};
        assert(nm_pm4_a740_emit_batch_inprocess(blob.data(), blob.size(), 1ULL, &cfg, &res) == NM_EMIT_OK);
        const StreamAudit au = audit_a650_pm4(res.words, res.word_count);
        assert(au.forbidden_a7_regs == 0u);
        assert(au.forbidden_pkt7 == 0u);
        assert(au.forbidden_a7_events == 0u);
        assert(au.a2d_blit_count == 0u);
        assert(au.cp_mem_to_mem_count == (mode == 0 ? 1u : h));
        assert(au.wait_for_me_count >= 2u);
        nm_pm4_a740_result_free(&res);
    }

    // 9. Patch 0011 Review P0: Overlapping B2T (dst > src) iterates backward + pre/post CP_WAIT_FOR_ME; exact self-copy is a no-op.
    for (int sub = 0; sub < 2; ++sub) {
        NmBufferTextureCopyPayload cp{};
        cp.buf_va = 0x46000000ULL;
        cp.tex_va = (sub == 0) ? 0x46000040ULL : 0x46000000ULL; // sub 0: overlapping dst > src; sub 1: exact self-copy
        cp.tex_size_bytes = 4u * 128u;
        cp.buf_bytes_per_row = 128u;
        cp.tex_bytes_per_row = 128u;
        cp.tex_width = 32u;
        cp.tex_height = 4u;
        cp.origin_x = 0u;
        cp.origin_y = 0u;
        cp.copy_width = 32u;
        cp.copy_height = 4u;
        cp.pixel_format = NM_FMT_BGRA8_UNORM;
        cp.tex_layout = NM_LAYOUT_LINEAR;

        NmCommandRecord rec{};
        rec.opcode = NM_CMD_BLIT_COPY_BUFFER_TO_TEXTURE;
        rec.payload_offset = 0u;
        rec.payload_bytes = sizeof(cp);

        const uint32_t hdr_sz = sizeof(NmCommandBatchHeader);
        const uint32_t cmd_off = hdr_sz;
        const uint32_t pay_off = cmd_off + sizeof(rec);
        const uint32_t tot_sz = pay_off + sizeof(cp);
        std::vector<uint8_t> blob(tot_sz, 0u);

        NmCommandBatchHeader hdr{};
        hdr.magic = NM_COMMAND_BATCH_MAGIC;
        hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
        hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
        hdr.total_bytes = tot_sz;
        hdr.header_bytes = hdr_sz;
        hdr.backend_kind = NM_BACKEND_XNU_ADRENO;
        hdr.address_space_generation = 1ULL;
        hdr.batch_id = 10ULL + static_cast<uint64_t>(sub);
        hdr.command_count = 1u;
        hdr.commands_offset = cmd_off;
        hdr.commands_bytes = sizeof(rec);
        hdr.resources_offset = pay_off;
        hdr.relocs_offset = pay_off;
        hdr.fences_offset = pay_off;
        hdr.payload_offset = pay_off;
        hdr.payload_bytes = sizeof(cp);
        std::memcpy(blob.data(), &hdr, sizeof(hdr));
        std::memcpy(blob.data() + cmd_off, &rec, sizeof(rec));
        std::memcpy(blob.data() + pay_off, &cp, sizeof(cp));

        NmPm4EmitConfig cfg{};
        cfg.max_dwords_per_ib = 8192u;
        cfg.max_bo_refs_per_ib = 64u;
        cfg.max_relocs_per_ib = 64u;
        cfg.max_segments = 4u;
        cfg.chip_id = NM_ADRENO650_CHIP_ID;
        cfg.lrz_scratch_va = 0x10000000ULL;

        NmPm4SegmentedResult res{};
        assert(nm_pm4_a740_emit_batch_inprocess(blob.data(), blob.size(), 1ULL, &cfg, &res) == NM_EMIT_OK);
        const StreamAudit au = audit_a650_pm4(res.words, res.word_count);
        assert(au.forbidden_a7_regs == 0u);
        assert(au.forbidden_pkt7 == 0u);
        assert(au.forbidden_a7_events == 0u);
        assert(au.a2d_blit_count == 0u);
        if (sub == 0) {
            assert(au.cp_mem_to_mem_count > 0u);
            assert(au.wait_for_me_count >= 2u);
            assert(au.first_m2m_dst_va > au.last_m2m_dst_va); // strictly backward!
        } else {
            assert(au.cp_mem_to_mem_count == 0u); // exact self-copy no-op!
        }
        nm_pm4_a740_result_free(&res);
    }

    // 10. Patch 0011 Review P1: Mixed COPY_BUFFER -> T2T -> COPY_BUFFER coalesced run preserves CP_WAIT_FOR_ME on A650.
    {
        NmCommandRecord recs[3]{};
        // rec[0]: COPY_BUFFER (256B -> CP_MEMCPY)
        recs[0].opcode = NM_CMD_BLIT_COPY_BUFFER;
        recs[0].inline_args[0] = 0x47000000ULL;
        recs[0].inline_args[1] = 0x47100000ULL;
        recs[0].inline_args[2] = 256ULL;
        // rec[1]: linear same-format T2T (CP_MEMCPY, prev_is_cp == true!)
        recs[1].opcode = NM_CMD_BLIT_COPY_TEXTURE;
        recs[1].inline_args[0] = 0x48000000ULL;
        recs[1].inline_args[1] = 0x48100000ULL;
        recs[1].inline_args[2] = 32ULL | (8ULL << 32u);
        recs[1].inline_args[3] = 128ULL | (128ULL << 32u);
        recs[1].inline_args[4] = static_cast<uint64_t>(NM_FMT_BGRA8_UNORM) |
                                 (static_cast<uint64_t>(NM_FMT_BGRA8_UNORM) << 16u) |
                                 (static_cast<uint64_t>(NM_LAYOUT_LINEAR) << 32u) |
                                 (static_cast<uint64_t>(NM_LAYOUT_LINEAR) << 48u);
        // rec[2]: trailing COPY_BUFFER (ends the coalesced run!)
        recs[2].opcode = NM_CMD_BLIT_COPY_BUFFER;
        recs[2].inline_args[0] = 0x49000000ULL;
        recs[2].inline_args[1] = 0x49100000ULL;
        recs[2].inline_args[2] = 256ULL;

        const uint32_t hdr_sz = sizeof(NmCommandBatchHeader);
        const uint32_t cmd_off = hdr_sz;
        const uint32_t tot_sz = cmd_off + sizeof(recs);
        std::vector<uint8_t> blob(tot_sz, 0u);

        NmCommandBatchHeader hdr{};
        hdr.magic = NM_COMMAND_BATCH_MAGIC;
        hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
        hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
        hdr.total_bytes = tot_sz;
        hdr.header_bytes = hdr_sz;
        hdr.backend_kind = NM_BACKEND_XNU_ADRENO;
        hdr.address_space_generation = 1ULL;
        hdr.batch_id = 12ULL;
        hdr.command_count = 3u;
        hdr.commands_offset = cmd_off;
        hdr.commands_bytes = sizeof(recs);
        hdr.resources_offset = tot_sz;
        hdr.relocs_offset = tot_sz;
        hdr.fences_offset = tot_sz;
        hdr.payload_offset = tot_sz;
        std::memcpy(blob.data(), &hdr, sizeof(hdr));
        std::memcpy(blob.data() + cmd_off, recs, sizeof(recs));

        NmPm4EmitConfig cfg{};
        cfg.max_dwords_per_ib = 8192u;
        cfg.max_bo_refs_per_ib = 64u;
        cfg.max_relocs_per_ib = 64u;
        cfg.max_segments = 4u;
        cfg.chip_id = NM_ADRENO650_CHIP_ID;
        cfg.lrz_scratch_va = 0x10000000ULL;

        NmPm4SegmentedResult res{};
        assert(nm_pm4_a740_emit_batch_inprocess(blob.data(), blob.size(), 1ULL, &cfg, &res) == NM_EMIT_OK);
        const StreamAudit au = audit_a650_pm4(res.words, res.word_count);
        assert(au.forbidden_a7_regs == 0u);
        assert(au.forbidden_pkt7 == 0u);
        assert(au.forbidden_a7_events == 0u);
        assert(au.a2d_blit_count == 0u);
        assert(au.cp_mem_to_mem_count >= 3u);
        assert(au.wait_for_me_count >= 2u); // prev_is_cp before T2T + post-sync after trailing COPY_BUFFER
        nm_pm4_a740_result_free(&res);
    }

    // 11. Patch 0011 Review P1: emit_a740_safe_uche_invalidate() cleans dirty UCHE (CACHE_FLUSH_TS) on A650.
    {
        IbLimits lim_u = lim;
        lim_u.emit_ib1_preamble = false;
        IbWriter wu(lim_u);
        assert(wu.ensure_budget(64u, 0u, 0u, NM_IB_SEG_CONTAINS_COMPUTE) == NM_EMIT_OK);
        const uint32_t cs_w[4] = {0u, 1u, 1u, 1u};
        assert(wu.emit_pkt7(CP_EXEC_CS, cs_w, 4u) == NM_EMIT_OK);
        assert(wu.has_dirty_uche());
        assert(wu.emit_a740_safe_uche_invalidate() == NM_EMIT_OK);
        assert(!wu.has_dirty_uche());
        SegmentedBatch bu;
        assert(wu.finish(bu) == NM_EMIT_OK);
        const StreamAudit au = audit_a650_pm4(bu.words.data(), static_cast<uint32_t>(bu.words.size()));
        assert(au.forbidden_a7_regs == 0u);
        assert(au.forbidden_pkt7 == 0u);
        assert(au.forbidden_a7_events == 0u);
        assert(au.cache_flush_ts_count >= 1u);
    }

    // 12. Patch 0012: nm_a740_pack_buffer_descriptor on A650 must keep dwords[7..8,11..12] == 0
    // (no A7XX ssbo_emulation metadata clobbering A6XX FLAG_LO/HI).
    {
        uint32_t dwords[16];
        std::memset(dwords, 0xA5, sizeof(dwords));
        const uint64_t va = 0x10023480ULL;
        const uint64_t sz = 4096ULL;
        assert(nm_a740_pack_buffer_descriptor(va, sz, dwords) == NM_EMIT_OK);
        assert(dwords[0] != 0u);
        assert(dwords[1] != 0u);
        assert(dwords[2] != 0u);
        assert(dwords[4] == static_cast<uint32_t>((va & ~0x3FULL) & 0xFFFFFFFFULL));
        assert(dwords[5] == static_cast<uint32_t>(((va & ~0x3FULL) >> 32u) & 0x1FFFFULL));
        assert(dwords[7] == 0u);
        assert(dwords[8] == 0u);
        assert(dwords[11] == 0u);
        assert(dwords[12] == 0u);
    }

    // 13. Patch 0013 Rank 1: All 3 A2D CP_BLIT paths (B2T/T2B, T2T, Mipgen) on NM_LAYOUT_TILED_6_3
    //     must emit exact A6XX A2D registers (0x8400, 0xacc0, 0xb4c0..0xb4c4, 0xb4ca) and ZERO
    //     A7XX-only A2D registers (0xa9bf, 0xb2c0..0xb2d2)!
    {
        NmA740Tiled63Layout t63{};
        assert(nm_a740_compute_tiled63_layout(64u, 64u, NM_FMT_BGRA8_UNORM, 1u, 1u, &t63) == NM_EMIT_OK);

        // 13a: B2T and T2B with NM_LAYOUT_TILED_6_3
        for (uint32_t op : {static_cast<uint32_t>(NM_CMD_BLIT_COPY_BUFFER_TO_TEXTURE),
                            static_cast<uint32_t>(NM_CMD_BLIT_COPY_TEXTURE_TO_BUFFER)}) {
            NmBufferTextureCopyPayload cp{};
            cp.buf_va = 0x52000000ULL;
            cp.tex_va = 0x53000000ULL;
            cp.tex_size_bytes = t63.total_bo_bytes;
            cp.buf_bytes_per_row = 256u;
            cp.tex_bytes_per_row = t63.pixel_pitch;
            cp.tex_width = 64u;
            cp.tex_height = 64u;
            cp.origin_x = 0u;
            cp.origin_y = 0u;
            cp.copy_width = 64u;
            cp.copy_height = 64u;
            cp.pixel_format = NM_FMT_BGRA8_UNORM;
            cp.tex_layout = NM_LAYOUT_TILED_6_3;

            NmCommandRecord rec{};
            rec.opcode = op;
            rec.payload_offset = 0u;
            rec.payload_bytes = sizeof(cp);

            const uint32_t hdr_sz = sizeof(NmCommandBatchHeader);
            const uint32_t cmd_off = hdr_sz;
            const uint32_t pay_off = cmd_off + sizeof(rec);
            const uint32_t tot_sz = pay_off + sizeof(cp);
            std::vector<uint8_t> blob(tot_sz, 0u);

            NmCommandBatchHeader hdr{};
            hdr.magic = NM_COMMAND_BATCH_MAGIC;
            hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
            hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
            hdr.total_bytes = tot_sz;
            hdr.header_bytes = hdr_sz;
            hdr.backend_kind = NM_BACKEND_XNU_ADRENO;
            hdr.address_space_generation = 1ULL;
            hdr.batch_id = 30ULL + op;
            hdr.command_count = 1u;
            hdr.commands_offset = cmd_off;
            hdr.commands_bytes = sizeof(rec);
            hdr.resources_offset = pay_off;
            hdr.relocs_offset = pay_off;
            hdr.fences_offset = pay_off;
            hdr.payload_offset = pay_off;
            hdr.payload_bytes = sizeof(cp);
            std::memcpy(blob.data(), &hdr, sizeof(hdr));
            std::memcpy(blob.data() + cmd_off, &rec, sizeof(rec));
            std::memcpy(blob.data() + pay_off, &cp, sizeof(cp));

            NmPm4EmitConfig cfg{};
            cfg.max_dwords_per_ib = 8192u;
            cfg.max_bo_refs_per_ib = 64u;
            cfg.max_relocs_per_ib = 64u;
            cfg.max_segments = 4u;
            cfg.chip_id = NM_ADRENO650_CHIP_ID;
            cfg.lrz_scratch_va = 0x10000000ULL;

            NmPm4SegmentedResult res{};
            assert(nm_pm4_a740_emit_batch_inprocess(blob.data(), blob.size(), 1ULL, &cfg, &res) == NM_EMIT_OK);
            const StreamAudit au = audit_a650_pm4(res.words, res.word_count);
            assert(au.forbidden_a7_regs == 0u);
            assert(au.forbidden_a7_a2d_regs == 0u);
            assert(au.forbidden_pkt7 == 0u);
            assert(au.forbidden_a7_events == 0u);
            assert(au.a2d_blit_count == 1u);
            assert(au.a6xx_gras_a2d_blt_cntl == 1u);
            assert(au.a6xx_sp_a2d_output_info == 1u);
            assert(au.a6xx_tpl1_a2d_src_info == 1u);
            assert(au.a6xx_tpl1_a2d_src_pitch == 1u);
            assert(au.a6xx_tpl1_a2d_flag_base == 1u);
            nm_pm4_a740_result_free(&res);
        }

        // 13b: T2T (LINEAR -> TILED_6_3, TILED_6_3 -> TILED_6_3, TILED_6_3 -> LINEAR)
        const std::pair<uint16_t, uint16_t> t2t_layouts[3] = {
            {NM_LAYOUT_LINEAR, NM_LAYOUT_TILED_6_3},
            {NM_LAYOUT_TILED_6_3, NM_LAYOUT_TILED_6_3},
            {NM_LAYOUT_TILED_6_3, NM_LAYOUT_LINEAR},
        };
        for (int lm = 0; lm < 3; ++lm) {
            NmCommandRecord rec{};
            rec.opcode = NM_CMD_BLIT_COPY_TEXTURE;
            rec.inline_args[0] = 0x54000000ULL;
            rec.inline_args[1] = 0x55000000ULL;
            rec.inline_args[2] = 64ULL | (64ULL << 32u);
            rec.inline_args[3] = static_cast<uint64_t>(t63.pixel_pitch) |
                                 (static_cast<uint64_t>(t63.pixel_pitch) << 32u);
            rec.inline_args[4] = static_cast<uint64_t>(NM_FMT_BGRA8_UNORM) |
                                 (static_cast<uint64_t>(NM_FMT_BGRA8_UNORM) << 16u) |
                                 (static_cast<uint64_t>(t2t_layouts[lm].first) << 32u) |
                                 (static_cast<uint64_t>(t2t_layouts[lm].second) << 48u);

            const uint32_t hdr_sz = sizeof(NmCommandBatchHeader);
            const uint32_t cmd_off = hdr_sz;
            const uint32_t tot_sz = cmd_off + sizeof(rec);
            std::vector<uint8_t> blob(tot_sz, 0u);

            NmCommandBatchHeader hdr{};
            hdr.magic = NM_COMMAND_BATCH_MAGIC;
            hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
            hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
            hdr.total_bytes = tot_sz;
            hdr.header_bytes = hdr_sz;
            hdr.backend_kind = NM_BACKEND_XNU_ADRENO;
            hdr.address_space_generation = 1ULL;
            hdr.batch_id = 40ULL + static_cast<uint64_t>(lm);
            hdr.command_count = 1u;
            hdr.commands_offset = cmd_off;
            hdr.commands_bytes = sizeof(rec);
            hdr.resources_offset = tot_sz;
            hdr.relocs_offset = tot_sz;
            hdr.fences_offset = tot_sz;
            hdr.payload_offset = tot_sz;
            std::memcpy(blob.data(), &hdr, sizeof(hdr));
            std::memcpy(blob.data() + cmd_off, &rec, sizeof(rec));

            NmPm4EmitConfig cfg{};
            cfg.max_dwords_per_ib = 8192u;
            cfg.max_bo_refs_per_ib = 64u;
            cfg.max_relocs_per_ib = 64u;
            cfg.max_segments = 4u;
            cfg.chip_id = NM_ADRENO650_CHIP_ID;
            cfg.lrz_scratch_va = 0x10000000ULL;

            NmPm4SegmentedResult res{};
            assert(nm_pm4_a740_emit_batch_inprocess(blob.data(), blob.size(), 1ULL, &cfg, &res) == NM_EMIT_OK);
            const StreamAudit au = audit_a650_pm4(res.words, res.word_count);
            assert(au.forbidden_a7_regs == 0u);
            assert(au.forbidden_a7_a2d_regs == 0u);
            assert(au.forbidden_pkt7 == 0u);
            assert(au.forbidden_a7_events == 0u);
            assert(au.a2d_blit_count == 1u);
            assert(au.a6xx_gras_a2d_blt_cntl == 1u);
            assert(au.a6xx_sp_a2d_output_info == 1u);
            assert(au.a6xx_tpl1_a2d_src_info == 1u);
            assert(au.a6xx_tpl1_a2d_src_pitch == 1u);
            assert(au.a6xx_tpl1_a2d_flag_base == 1u);
            nm_pm4_a740_result_free(&res);
        }

        // 13c: Mipgen (NM_CMD_BLIT_GENERATE_MIPMAPS) on NM_LAYOUT_TILED_6_3 (128x128, 4 mips, 2 layers -> 6 blits)
        {
            NmA740LinearMipLayout tml{};
            assert(nm_a740_compute_tiled63_mip_layout_ex(128u, 128u, NM_FMT_BGRA8_UNORM, 4u, 2u, 0u, &tml) == NM_EMIT_OK);

            NmMipmapGenPayload mp{};
            mp.base_va = 0x56000000ULL;
            mp.total_size_bytes = tml.total_bo_bytes;
            mp.width0 = 128u;
            mp.height0 = 128u;
            mp.pitch0 = tml.level_pitch[0];
            mp.layer_size_bytes = tml.layer_size_bytes;
            mp.pixel_format = NM_FMT_BGRA8_UNORM;
            mp.layout = NM_LAYOUT_TILED_6_3;
            mp.mip_levels = 4u;
            mp.array_layers = 2u;

            NmCommandRecord rec{};
            rec.opcode = NM_CMD_BLIT_GENERATE_MIPMAPS;
            rec.payload_offset = 0u;
            rec.payload_bytes = sizeof(mp);

            const uint32_t hdr_sz = sizeof(NmCommandBatchHeader);
            const uint32_t cmd_off = hdr_sz;
            const uint32_t pay_off = cmd_off + sizeof(rec);
            const uint32_t tot_sz = pay_off + sizeof(mp);
            std::vector<uint8_t> blob(tot_sz, 0u);

            NmCommandBatchHeader hdr{};
            hdr.magic = NM_COMMAND_BATCH_MAGIC;
            hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
            hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
            hdr.total_bytes = tot_sz;
            hdr.header_bytes = hdr_sz;
            hdr.backend_kind = NM_BACKEND_XNU_ADRENO;
            hdr.address_space_generation = 1ULL;
            hdr.batch_id = 50ULL;
            hdr.command_count = 1u;
            hdr.commands_offset = cmd_off;
            hdr.commands_bytes = sizeof(rec);
            hdr.resources_offset = pay_off;
            hdr.relocs_offset = pay_off;
            hdr.fences_offset = pay_off;
            hdr.payload_offset = pay_off;
            hdr.payload_bytes = sizeof(mp);
            std::memcpy(blob.data(), &hdr, sizeof(hdr));
            std::memcpy(blob.data() + cmd_off, &rec, sizeof(rec));
            std::memcpy(blob.data() + pay_off, &mp, sizeof(mp));

            NmPm4EmitConfig cfg{};
            cfg.max_dwords_per_ib = 8192u;
            cfg.max_bo_refs_per_ib = 64u;
            cfg.max_relocs_per_ib = 64u;
            cfg.max_segments = 4u;
            cfg.chip_id = NM_ADRENO650_CHIP_ID;
            cfg.lrz_scratch_va = 0x10000000ULL;

            NmPm4SegmentedResult res{};
            assert(nm_pm4_a740_emit_batch_inprocess(blob.data(), blob.size(), 1ULL, &cfg, &res) == NM_EMIT_OK);
            const StreamAudit au = audit_a650_pm4(res.words, res.word_count);
            assert(au.forbidden_a7_regs == 0u);
            assert(au.forbidden_a7_a2d_regs == 0u);
            assert(au.forbidden_pkt7 == 0u);
            assert(au.forbidden_a7_events == 0u);
            assert(au.a2d_blit_count == 6u);
            assert(au.a6xx_gras_a2d_blt_cntl == 6u);
            assert(au.a6xx_sp_a2d_output_info == 6u);
            assert(au.a6xx_tpl1_a2d_src_info == 6u);
            assert(au.a6xx_tpl1_a2d_src_pitch == 6u);
            assert(au.a6xx_tpl1_a2d_flag_base == 6u);
            nm_pm4_a740_result_free(&res);
        }
    }

    // 14. Patch 0013 Rank 4: True CP_MEMCPY run coalescing across CopyBuf -> B2T -> T2T -> T2B
    //     emits pre-sync ONCE (!prev_is_cp) and post-sync ONCE (!next_is_cp) -> wait_for_me_count == 2
    //     and ccu_flush_color_ts_count == 0 when CCU Color is clean!
    {
        NmBufferTextureCopyPayload b2t{};
        b2t.buf_va = 0x60000000ULL;
        b2t.tex_va = 0x60100000ULL;
        b2t.tex_size_bytes = 32u * 128u;
        b2t.buf_bytes_per_row = 128u;
        b2t.tex_bytes_per_row = 128u;
        b2t.tex_width = 32u;
        b2t.tex_height = 32u;
        b2t.copy_width = 32u;
        b2t.copy_height = 32u;
        b2t.pixel_format = NM_FMT_BGRA8_UNORM;
        b2t.tex_layout = NM_LAYOUT_LINEAR;

        NmBufferTextureCopyPayload t2b = b2t;
        t2b.buf_va = 0x60400000ULL;
        t2b.tex_va = 0x60500000ULL;

        NmCommandRecord recs[4]{};
        recs[0].opcode = NM_CMD_BLIT_COPY_BUFFER;
        recs[0].inline_args[0] = 0x60600000ULL;
        recs[0].inline_args[1] = 0x60700000ULL;
        recs[0].inline_args[2] = 256ULL;

        recs[1].opcode = NM_CMD_BLIT_COPY_BUFFER_TO_TEXTURE;
        recs[1].payload_offset = 0u;
        recs[1].payload_bytes = sizeof(b2t);

        recs[2].opcode = NM_CMD_BLIT_COPY_TEXTURE;
        recs[2].inline_args[0] = 0x60200000ULL;
        recs[2].inline_args[1] = 0x60300000ULL;
        recs[2].inline_args[2] = 32ULL | (8ULL << 32u);
        recs[2].inline_args[3] = 128ULL | (128ULL << 32u);
        recs[2].inline_args[4] = static_cast<uint64_t>(NM_FMT_BGRA8_UNORM) |
                                 (static_cast<uint64_t>(NM_FMT_BGRA8_UNORM) << 16u) |
                                 (static_cast<uint64_t>(NM_LAYOUT_LINEAR) << 32u) |
                                 (static_cast<uint64_t>(NM_LAYOUT_LINEAR) << 48u);

        recs[3].opcode = NM_CMD_BLIT_COPY_TEXTURE_TO_BUFFER;
        recs[3].payload_offset = sizeof(b2t);
        recs[3].payload_bytes = sizeof(t2b);

        const uint32_t hdr_sz = sizeof(NmCommandBatchHeader);
        const uint32_t cmd_off = hdr_sz;
        const uint32_t pay_off = cmd_off + sizeof(recs);
        const uint32_t pay_bytes = sizeof(b2t) + sizeof(t2b);
        const uint32_t tot_sz = pay_off + pay_bytes;
        std::vector<uint8_t> blob(tot_sz, 0u);

        NmCommandBatchHeader hdr{};
        hdr.magic = NM_COMMAND_BATCH_MAGIC;
        hdr.abi_major = NM_COMMAND_BATCH_ABI_MAJOR;
        hdr.abi_minor = NM_COMMAND_BATCH_ABI_MINOR;
        hdr.total_bytes = tot_sz;
        hdr.header_bytes = hdr_sz;
        hdr.backend_kind = NM_BACKEND_XNU_ADRENO;
        hdr.address_space_generation = 1ULL;
        hdr.batch_id = 60ULL;
        hdr.command_count = 4u;
        hdr.commands_offset = cmd_off;
        hdr.commands_bytes = sizeof(recs);
        hdr.resources_offset = pay_off;
        hdr.relocs_offset = pay_off;
        hdr.fences_offset = pay_off;
        hdr.payload_offset = pay_off;
        hdr.payload_bytes = pay_bytes;
        std::memcpy(blob.data(), &hdr, sizeof(hdr));
        std::memcpy(blob.data() + cmd_off, recs, sizeof(recs));
        std::memcpy(blob.data() + pay_off, &b2t, sizeof(b2t));
        std::memcpy(blob.data() + pay_off + sizeof(b2t), &t2b, sizeof(t2b));

        NmPm4EmitConfig cfg{};
        cfg.max_dwords_per_ib = 8192u;
        cfg.max_bo_refs_per_ib = 64u;
        cfg.max_relocs_per_ib = 64u;
        cfg.max_segments = 4u;
        cfg.chip_id = NM_ADRENO650_CHIP_ID;
        cfg.lrz_scratch_va = 0x10000000ULL;

        NmPm4SegmentedResult res{};
        assert(nm_pm4_a740_emit_batch_inprocess(blob.data(), blob.size(), 1ULL, &cfg, &res) == NM_EMIT_OK);
        const StreamAudit au = audit_a650_pm4(res.words, res.word_count);
        assert(au.forbidden_a7_regs == 0u);
        assert(au.forbidden_a7_a2d_regs == 0u);
        assert(au.forbidden_pkt7 == 0u);
        assert(au.forbidden_a7_events == 0u);
        assert(au.a2d_blit_count == 0u);
        assert(au.cp_mem_to_mem_count == 4u);
        assert(au.ccu_flush_color_ts_count == 0u);
        assert(au.wait_for_me_count == 2u); // strictly 1 pre-sync + 1 post-sync across all 4 commands!
        nm_pm4_a740_result_free(&res);
    }

    std::printf("[PASS] pm4_a650_test: words=%zu pkt4=%u pkt7=%u cache_flush_06=0 cache_flush_ts=%u ccu_color_ts=%u ccu_depth_ts=%u bit30=%u nobit30=%u 3d_tail_va=0x%llx P1(SDS+ST6+0xbb08)=OK P2(B2T_M2M)=OK P3(ContBindless5+NoUAVClobber)=OK P4(0x9100+0x9b06)=OK 0011(T2B+B2T+T2T+Overlap+Coalesce+DirtyUCHE)=OK 0012(SSBO_NoFlagClobber)=OK 0013(A6xxA2D_B2T_T2B_T2T_Mipgen+TrueCpCoalesce)=OK\n",
                batch.words.size(), a.pkt4_count, a.pkt7_count,
                a.cache_flush_ts_count, a.ccu_flush_color_ts_count, a.ccu_flush_depth_ts_count,
                a.ts_with_bit30_count, a.ts_without_bit30_count,
                static_cast<unsigned long long>(a3d.ts_vas[0]));
    return 0;
}
