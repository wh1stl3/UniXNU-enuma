import re
from pathlib import Path

W = Path('/mnt/d/Code/PortingiOS/enuma/.bk-cache/nativemetal-work/work/cpp/pm4-a650')

# 1. Patch ib_writer.hpp:
#    - #include "pm4_a650/a650_reg_guard.hpp"
#    - Default chip_id = NM_ADRENO650_CHIP_ID
#    - emit_pkt4 / emit_reg32 / emit_reg64 filter out any A7XX-only register offset
#    - emit_pkt7 elides CP_THREAD_CONTROL / CP_BV_BR_COUNT_OPS / CP_CCHE_INVALIDATE /
#      CP_WAIT_TIMESTAMP / CP_MODIFY_TIMESTAMP, filters A7XX-only pairs in CP_CONTEXT_REG_BUNCH,
#      and translates CP_EVENT_WRITE7 -> exact Gen6 CP_EVENT_WRITE with A650 vgt_event_type remap!
ibh_p = W / 'include/pm4_a650/ib_writer.hpp'
ibh = ibh_p.read_text()

if 'a650_reg_guard.hpp' not in ibh:
    ibh = ibh.replace(
        '#include "pm4_a650/mesa_a740_regs.hpp"',
        '#include "pm4_a650/mesa_a740_regs.hpp"\n#include "pm4_a650/a650_reg_guard.hpp"',
        1
    )

# Replace emit_pkt4, emit_reg32, emit_reg64
old_reg_block = '''    inline NmEmitStatus emit_pkt4(uint32_t reg, const uint32_t *values, uint32_t count) {
        // pm4_pkt4_hdr takes uint16_t reg offset; reject reg > 0xFFFFu instead of silently truncating.
        if (__builtin_expect(reg == 0 || reg > 0xFFFFu || count == 0 || count >= 0x7Fu || !values, 0)) {
            return NM_EMIT_ERR_INVALID_ARGUMENT;
        }
        break_sds_coalesce();
        const NmEmitStatus st = claim_ib1_words(1u + count);
        if (__builtin_expect(st != NM_EMIT_OK, 0)) return st;
        batch_.words.push_back(pm4_pkt4_hdr(static_cast<uint16_t>(reg), static_cast<uint16_t>(count)));
        append_claimed_words(values, count);
        return NM_EMIT_OK;
    }
    inline NmEmitStatus emit_reg32(struct fd_reg_pair reg) {
        if (__builtin_expect(reg.reg == 0 || reg.reg > 0xFFFFu, 0)) {
            return NM_EMIT_ERR_INVALID_ARGUMENT;
        }
        break_sds_coalesce();
        const NmEmitStatus st = claim_ib1_words(2u);
        if (__builtin_expect(st != NM_EMIT_OK, 0)) return st;
        batch_.words.push_back(pm4_pkt4_hdr(static_cast<uint16_t>(reg.reg), 1u));
        batch_.words.push_back(static_cast<uint32_t>(reg.value & 0xFFFFFFFFu));
        return NM_EMIT_OK;
    }
    inline NmEmitStatus emit_reg64(struct fd_reg_pair reg_lo, uint64_t value) {
        if (__builtin_expect(reg_lo.reg == 0 || reg_lo.reg > 0xFFFFu, 0)) {
            return NM_EMIT_ERR_INVALID_ARGUMENT;
        }
        break_sds_coalesce();
        const uint64_t combined = value | reg_lo.value;
        const NmEmitStatus st = claim_ib1_words(3u);
        if (__builtin_expect(st != NM_EMIT_OK, 0)) return st;
        batch_.words.push_back(pm4_pkt4_hdr(static_cast<uint16_t>(reg_lo.reg), 2u));
        batch_.words.push_back(static_cast<uint32_t>(combined & 0xFFFFFFFFu));
        batch_.words.push_back(static_cast<uint32_t>((combined >> 32) & 0xFFFFFFFFu));
        return NM_EMIT_OK;
    }'''

new_reg_block = '''    inline NmEmitStatus emit_pkt4(uint32_t reg, const uint32_t *values, uint32_t count) {
        // pm4_pkt4_hdr takes uint16_t reg offset; reject reg > 0xFFFFu instead of silently truncating.
        if (__builtin_expect(reg == 0 || reg > 0xFFFFu || count == 0 || count >= 0x7Fu || !values, 0)) {
            return NM_EMIT_ERR_INVALID_ARGUMENT;
        }
        // A650 Gen6 guard: split around any A7XX-only register offset so only valid Gen6 regs are emitted.
        uint32_t i = 0;
        while (i < count) {
            if (is_a7xx_only_reg_offset(reg + i)) {
                ++i;
                continue;
            }
            uint32_t run = 1;
            while (i + run < count && !is_a7xx_only_reg_offset(reg + i + run)) {
                ++run;
            }
            break_sds_coalesce();
            const NmEmitStatus st = claim_ib1_words(1u + run);
            if (__builtin_expect(st != NM_EMIT_OK, 0)) return st;
            batch_.words.push_back(pm4_pkt4_hdr(static_cast<uint16_t>(reg + i), static_cast<uint16_t>(run)));
            append_claimed_words(values + i, run);
            i += run;
        }
        return NM_EMIT_OK;
    }
    inline NmEmitStatus emit_reg32(struct fd_reg_pair reg) {
        if (__builtin_expect(reg.reg == 0 || reg.reg > 0xFFFFu, 0)) {
            return NM_EMIT_ERR_INVALID_ARGUMENT;
        }
        if (is_a7xx_only_reg_offset(reg.reg)) {
            return NM_EMIT_OK;
        }
        break_sds_coalesce();
        const NmEmitStatus st = claim_ib1_words(2u);
        if (__builtin_expect(st != NM_EMIT_OK, 0)) return st;
        batch_.words.push_back(pm4_pkt4_hdr(static_cast<uint16_t>(reg.reg), 1u));
        batch_.words.push_back(static_cast<uint32_t>(reg.value & 0xFFFFFFFFu));
        return NM_EMIT_OK;
    }
    inline NmEmitStatus emit_reg64(struct fd_reg_pair reg_lo, uint64_t value) {
        if (__builtin_expect(reg_lo.reg == 0 || reg_lo.reg > 0xFFFFu, 0)) {
            return NM_EMIT_ERR_INVALID_ARGUMENT;
        }
        if (is_a7xx_only_reg_offset(reg_lo.reg) || is_a7xx_only_reg_offset(reg_lo.reg + 1u)) {
            return NM_EMIT_OK;
        }
        break_sds_coalesce();
        const uint64_t combined = value | reg_lo.value;
        const NmEmitStatus st = claim_ib1_words(3u);
        if (__builtin_expect(st != NM_EMIT_OK, 0)) return st;
        batch_.words.push_back(pm4_pkt4_hdr(static_cast<uint16_t>(reg_lo.reg), 2u));
        batch_.words.push_back(static_cast<uint32_t>(combined & 0xFFFFFFFFu));
        batch_.words.push_back(static_cast<uint32_t>((combined >> 32) & 0xFFFFFFFFu));
        return NM_EMIT_OK;
    }'''

assert old_reg_block in ibh, 'old_reg_block not found'
ibh = ibh.replace(old_reg_block, new_reg_block, 1)

# Insert A650 Gen6 BR-only CP packet gate at the top of emit_pkt7
old_pkt7_head = '''    inline NmEmitStatus emit_pkt7(enum adreno_pm4_type3_packets opcode, const uint32_t *payload, uint32_t count) {
        if (__builtin_expect(count > 0x3FFFu || (count > 0u && !payload), 0)) {
            return NM_EMIT_ERR_INVALID_ARGUMENT;
        }'''

new_pkt7_head = '''    inline NmEmitStatus emit_pkt7(enum adreno_pm4_type3_packets opcode, const uint32_t *payload, uint32_t count) {
        if (__builtin_expect(count > 0x3FFFu || (count > 0u && !payload), 0)) {
            return NM_EMIT_ERR_INVALID_ARGUMENT;
        }
        // A650 Gen6 BR-only enforcement: strictly elide A7XX dual-thread / CCHE / onchip-TS packets.
        if (opcode == CP_THREAD_CONTROL || opcode == CP_BV_BR_COUNT_OPS ||
            opcode == CP_CCHE_INVALIDATE || opcode == CP_WAIT_TIMESTAMP ||
            opcode == CP_MODIFY_TIMESTAMP) {
            return NM_EMIT_OK;
        }
        // A650 Gen6: translate CP_EVENT_WRITE7 (0x46) -> Gen6 CP_EVENT_WRITE (0x46) with exact A6xx event map.
        uint32_t a6_ev_buf[4]{};
        if (opcode == CP_EVENT_WRITE7 && count >= 1u) {
            if (count == 2u) {
                // A7XX EV_DST_ONCHIP BV/BR timestamp sync -> elide on BR-only A650.
                return NM_EMIT_OK;
            }
            uint32_t ev = payload[0] & 0xFFu;
            switch (ev) {
                case 50u: ev = (count >= 4u) ? static_cast<uint32_t>(CACHE_FLUSH_TS) : static_cast<uint32_t>(CACHE_FLUSH); break; // CACHE_FLUSH7
                case 51u: ev = static_cast<uint32_t>(CACHE_INVALIDATE); break;        // CACHE_INVALIDATE7 -> CACHE_INVALIDATE (49)
                case 49u: ev = static_cast<uint32_t>(CACHE_FLUSH); break;             // CACHE_CLEAN -> CACHE_FLUSH (6)
                case 40u: ev = static_cast<uint32_t>(LRZ_FLUSH_INVALIDATE); break;    // LRZ_CACHE_INVALIDATE (A7xx 40 == A6xx BLIT_OP_COPY_2D!) -> 38
                case 32u: ev = static_cast<uint32_t>(PC_CCU_FLUSH_DEPTH_TS); break;   // CCU_CLEAN_DEPTH -> 28
                case 33u: ev = static_cast<uint32_t>(PC_CCU_FLUSH_COLOR_TS); break;   // CCU_CLEAN_COLOR -> 29
                case 31u: return NM_EMIT_OK;                                          // CCU_END_RESOLVE_GROUP (A7xx-only)
                default: break;
            }
            if (count == 1u) {
                a6_ev_buf[0] = ev;
                payload = a6_ev_buf;
            } else if (count == 4u) {
                const bool is_ts = (ev == static_cast<uint32_t>(CACHE_FLUSH_TS) ||
                                    ev == static_cast<uint32_t>(RB_DONE_TS) ||
                                    ev == static_cast<uint32_t>(WT_DONE_TS) ||
                                    ev == static_cast<uint32_t>(PC_CCU_FLUSH_COLOR_TS) ||
                                    ev == static_cast<uint32_t>(PC_CCU_FLUSH_DEPTH_TS) ||
                                    ev == static_cast<uint32_t>(PC_CCU_RESOLVE_TS));
                a6_ev_buf[0] = ev | (is_ts ? (1u << 30) : 0u); // CP_EVENT_WRITE_0_TIMESTAMP
                a6_ev_buf[1] = payload[1];
                a6_ev_buf[2] = payload[2];
                a6_ev_buf[3] = payload[3];
                payload = a6_ev_buf;
            }
        }
        // A650 Gen6: strip any A7XX-only (reg, val) pairs from CP_CONTEXT_REG_BUNCH.
        uint32_t bunch_buf[128];
        if (opcode == CP_CONTEXT_REG_BUNCH && count >= 2u && (count & 1u) == 0u && count <= 128u) {
            uint32_t out_n = 0;
            for (uint32_t k = 0; k < count; k += 2u) {
                if (!is_a7xx_only_reg_offset(payload[k])) {
                    bunch_buf[out_n++] = payload[k];
                    bunch_buf[out_n++] = payload[k + 1u];
                }
            }
            if (out_n == 0u) return NM_EMIT_OK;
            payload = bunch_buf;
            count = out_n;
        }'''

assert old_pkt7_head in ibh, 'old_pkt7_head not found'
ibh = ibh.replace(old_pkt7_head, new_pkt7_head, 1)
ibh_p.write_text(ibh)

# 2. Remap <A7XX> template args to <A6XX> in ib_writer.cpp, emitter.cpp, gmem_a740.cpp
for fname in ('ib_writer.cpp', 'emitter.cpp', 'gmem_a740.cpp'):
    p = W / 'src' / fname
    t = p.read_text()
    t = t.replace('__SP_CS_BINDLESS_BASE_DESCRIPTOR<A7XX>', '__SP_CS_BINDLESS_BASE_DESCRIPTOR<A6XX>')
    t = t.replace('__TPL1_A2D_SRC_TEXTURE_FLAG_BASE<A7XX>', '__TPL1_A2D_SRC_TEXTURE_FLAG_BASE<A6XX>')
    p.write_text(t)

# 3. Patch ib_writer.cpp ensure_a740_3d_static_init() to emit exact A650 GPUId(650) raw_magic_regs & RB_CCU_CNTL
ibc_p = W / 'src/ib_writer.cpp'
ibc = ibc_p.read_text()
# Inject exact A650 magic regs right before "hw_3d_init_emitted_ = true;" in ensure_a740_3d_static_init()
magic_anchor = '    hw_3d_init_emitted_ = true;'
assert magic_anchor in ibc, 'hw_3d_init_emitted_ anchor not found'
a650_magic = '''    // Adreno 650 (SM8250-AC, GPUId(650) + a6xx_gen3) exact Mesa freedreno_devices.py:533-548 magic regs:
    {
        const uint32_t pc_mode = 0x1fu;
        const uint32_t pc_pwr = 2u;
        const uint32_t vfd_pwr = 2u;
        const uint32_t tpl1_eco = 0x00108000u;
        const uint32_t gras_eco = 0u;
        const uint32_t sp_chk = 0x00001400u;
        const uint32_t sp_eco = 0x01000000u;
        const uint32_t hlsq_eco = 0u;
        const uint32_t vpc_eco = 0x02000000u;
        const uint32_t uche_e12 = 0x1u;
        const uint32_t rb_eco = 0x04100000u;
        const uint32_t rb_rbp = 0x0u;
        if ((st = emit_pkt4(REG_A6XX_PC_MODE_CNTL, &pc_mode, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_PC_POWER_CNTL, &pc_pwr, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_VFD_POWER_CNTL, &vfd_pwr, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_TPL1_DBG_ECO_CNTL, &tpl1_eco, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_GRAS_DBG_ECO_CNTL, &gras_eco, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_SP_CHICKEN_BITS, &sp_chk, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_SP_DBG_ECO_CNTL, &sp_eco, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_HLSQ_DBG_ECO_CNTL, &hlsq_eco, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_VPC_DBG_ECO_CNTL, &vpc_eco, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_UCHE_UNKNOWN_0E12, &uche_e12, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_RB_DBG_ECO_CNTL, &rb_eco, 1)) != NM_EMIT_OK) return st;
        if ((st = emit_pkt4(REG_A6XX_RB_RBP_CNTL, &rb_rbp, 1)) != NM_EMIT_OK) return st;
        // A650 1 MiB GMEM, num_ccu=3 sysmem RB_CCU_CNTL (color_offset=0xf8000, depth_offset=0xf0000 -> 192KB/64KB):
        if ((st = emit_reg32(RB_CCU_CNTL(A6XX, .gmem_fast_clear_disable = true, .concurrent_resolve = false))) != NM_EMIT_OK) return st;
    }
''' + magic_anchor
ibc = ibc.replace(magic_anchor, a650_magic, 1)
ibc_p.write_text(ibc)

# 4. Patch emitter.cpp to accept NM_ADRENO650_CHIP_ID
em_p = W / 'src/emitter.cpp'
em = em_p.read_text()
em = em.replace(
    'cfg->chip_id != NM_ADRENO740_CHIP_ID && cfg->chip_id != NM_ADRENO750_CHIP_ID',
    'cfg->chip_id != NM_ADRENO650_CHIP_ID && cfg->chip_id != NM_ADRENO740_CHIP_ID && cfg->chip_id != NM_ADRENO750_CHIP_ID'
)
em_p.write_text(em)

print('Patched cpp/pm4-a650 cleanly!')
