// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno A650 GPU Stage 1 bring-up for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC):
// cmd-db parse, SMMU-500 S2CR pre-clear, CX/AHB/SMMU/GMU clocks, GMU regions,
// A650GmuColdStart, and A650GmuPowerGx.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "A650Gmu.h"
#include "A650GmuPower.h"
#include "A650GmuRegions.h"
#include "AdrenoFirmware.h"
#include "AdrenoHfi.h"
#include "AdrenoHfiStartup.h"
#include "AdrenoHfiVotes.h"
#include "AdrenoPM4.h"
#include "ArmSmmu4K.h"
#include "ArmSmmu4KContext.h"
#include "ArmSmmu4KMmio.h"
#include "ArmSmmu4KProgram.h"
#include "ArmSmmu4KStreams.h"
}
#include "a650_fw_blobs.h"

#define A650_GPU_BASE_PDC          0x0b290000ULL
#define A650_SMMU_S2CR_IDLE_BAD    0x000203ffu
#define A650_SMMU_S2CR_IDLE_CLEAN  0x00020000u

// A650 CP / RBBM dword register offsets (verified against a6xx.xml / NativeAdrenoA740HwInit.h).
#define A650_RBBM_INT_0_MASK       0x00038u
#define A650_CP_RB_BASE            0x00800u
#define A650_CP_RB_CNTL            0x00802u
#define A650_CP_RB_RPTR_ADDR       0x00804u
#define A650_CP_RB_RPTR            0x00806u
#define A650_CP_RB_WPTR            0x00807u
#define A650_CP_SQE_CNTL           0x00808u
#define A650_CP_SQE_INSTR_BASE     0x00830u

// A6xx PM4 opcodes and events (verified against adreno_pm4.xml / NativeAdrenoRing.cpp / NativeAdrenoCpInit.cpp).
#define A650_PM4_MEM_WRITE         0x3du
#define A650_PM4_EVENT_WRITE       0x46u
#define A650_PM4_ME_INIT           0x48u
#define A650_EVT_CACHE_FLUSH_TS    0x04u
#define A650_EVT_CCU_INV_DEPTH     0x18u
#define A650_EVT_CCU_INV_COLOR     0x19u
#define A650_EVT_CACHE_INVALIDATE  0x31u

namespace {

struct MmioWindow {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    volatile uint8_t *base = nullptr;
    size_t bytes = 0;

    bool init(uint64_t phys, size_t size) {
        desc = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(phys), size, kIODirectionInOut);
        if (!desc) return false;
        map = desc->createMappingInTask(
            kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        if (!map) {
            desc->release();
            desc = nullptr;
            return false;
        }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        bytes = size;
        return base != nullptr;
    }

    void release() {
        if (map) {
            map->release();
            map = nullptr;
        }
        if (desc) {
            desc->release();
            desc = nullptr;
        }
        base = nullptr;
        bytes = 0;
    }

    int read32(size_t offset, uint32_t *out) const {
        if (!base || !out || (offset & 3u) != 0 || offset + 4u > bytes)
            return -1;
        *out = *reinterpret_cast<const volatile uint32_t *>(base + offset);
        return 0;
    }

    int write32(size_t offset, uint32_t val) const {
        if (!base || (offset & 3u) != 0 || offset + 4u > bytes)
            return -1;
        *reinterpret_cast<volatile uint32_t *>(base + offset) = val;
        __asm__ volatile("dsb sy" ::: "memory");
        return 0;
    }
};

struct GpuStage1Context {
    MmioWindow win[A650GpuWindows];
    MmioWindow pdc;
};

int gpu_io_read32(void *cookie, unsigned window, size_t byte_offset, uint32_t *out) {
    auto *ctx = static_cast<GpuStage1Context *>(cookie);
    if (!ctx || window >= A650GpuWindows) return -1;
    return ctx->win[window].read32(byte_offset, out);
}

int gpu_io_write32(void *cookie, unsigned window, size_t byte_offset, uint32_t value) {
    auto *ctx = static_cast<GpuStage1Context *>(cookie);
    if (!ctx || window >= A650GpuWindows) return -1;
    return ctx->win[window].write32(byte_offset, value);
}

int gpu_io_barrier(void *) {
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

void gpu_io_delay_us(void *, unsigned us) {
    IODelay(us);
}

const MmioWindow *gmu_window(const GpuStage1Context *ctx, unsigned window) {
    if (!ctx) return nullptr;
    switch (window) {
        case A650GmuCore: return &ctx->win[A650GpuWinGmu];
        case A650GmuRscc: return &ctx->win[A650GpuWinRscc];
        case A650GmuPdc:  return &ctx->pdc;
        default:          return nullptr;
    }
}

int gmu_io_read32(void *cookie, unsigned window, size_t byte_offset, uint32_t *out) {
    const MmioWindow *w = gmu_window(static_cast<GpuStage1Context *>(cookie), window);
    return w ? w->read32(byte_offset, out) : -1;
}

int gmu_io_write32(void *cookie, unsigned window, size_t byte_offset, uint32_t value) {
    const MmioWindow *w = gmu_window(static_cast<GpuStage1Context *>(cookie), window);
    return w ? w->write32(byte_offset, value) : -1;
}

int gmu_now_us(void *, uint64_t *out_us) {
    if (!out_us) return -1;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    *out_us = ns / 1000ULL;
    return 0;
}

int gmu_wait_us(void *, unsigned us) {
    IODelay(us);
    return 0;
}

struct DmaBuffer {
    IOBufferMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    A650GmuMemory mem = {nullptr, 0, 0};

    bool alloc(size_t bytes) {
        desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task,
            kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryMapperNone,
            bytes, 0x00000000FFFFF000ULL);
        if (!desc) return false;
        if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
            desc->release();
            desc = nullptr;
            return false;
        }
        map = desc->createMappingInTask(
            kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        IOPhysicalAddress pa = desc->getPhysicalAddress();
        if (!map || !pa) {
            if (map) {
                map->release();
                map = nullptr;
            }
            desc->complete(kIODirectionInOut);
            desc->release();
            desc = nullptr;
            return false;
        }
        void *va = reinterpret_cast<void *>(map->getVirtualAddress());
        memset(va, 0, bytes);
        __asm__ volatile("dsb sy" ::: "memory");
        mem.cpu = reinterpret_cast<volatile uint32_t *>(va);
        mem.bytes = bytes;
        mem.iova = static_cast<uint64_t>(pa);
        return true;
    }

    void release() {
        if (map) {
            map->release();
            map = nullptr;
        }
        if (desc) {
            desc->complete(kIODirectionInOut);
            desc->release();
            desc = nullptr;
        }
        mem = {nullptr, 0, 0};
    }
};

void gpu_stage1_thread(void *, wait_result_t) {
    printf("enuma gpu: stage1 start (gmu_fw=%zu sqe_fw=%zu zap_fw=%zu)\n",
           sizeof(g_a650_gmu_fw), sizeof(g_a650_sqe_fw), sizeof(g_a650_zap_fw));

    // 1. Map cmd-db and build HFI startup tables.
    MmioWindow cmd_db;
    if (!cmd_db.init(A650_CMD_DB_BASE, A650_CMD_DB_BYTES)) {
        printf("enuma gpu: cmd-db map failed\n");
        return;
    }
    A650GpuDbResult db_res;
    memset(&db_res, 0, sizeof(db_res));
    const A650GpuDbStatus db_rc = A650GpuCommandDbParse(
        const_cast<const uint8_t *>(reinterpret_cast<const volatile uint8_t *>(cmd_db.base)),
        cmd_db.bytes, &db_res);
    printf("enuma gpu: cmd-db parse rc=%u sh0=0x%x mc0=0x%x acv=0x%x cn0=0x%x\n",
           static_cast<unsigned>(db_rc), db_res.sh0, db_res.mc0, db_res.acv, db_res.cn0);
    if (db_rc != A650GpuDbSuccess) {
        cmd_db.release();
        return;
    }

    AdrenoHfiStartupConfig startup_cfg;
    memset(&startup_cfg, 0, sizeof(startup_cfg));
    const AdrenoHfiStartupStatus build_rc = A650GmuBuildStartup(
        db_res.gfx, db_res.gfx_bytes, db_res.mx, db_res.mx_bytes,
        db_res.cx, db_res.cx_bytes, db_res.mc0, db_res.sh0,
        db_res.acv, db_res.cn0, &startup_cfg);
    cmd_db.release();
    printf("enuma gpu: build startup rc=%u\n", static_cast<unsigned>(build_rc));
    if (build_rc != AdrenoHfiStartupSuccess) return;

    // 2. Map GPU/GMU/SMMU/PDC MMIO windows.
    static const struct { uint64_t phys; size_t size; } kWins[A650GpuWindows] = {
        {A650_GPU_BASE_GCC_GPU,  0x00001000u},
        {A650_GPU_BASE_GCC_VOTE, 0x00001000u},
        {A650_GPU_BASE_GPUCC,    0x00009000u},
        {A650_GPU_BASE_SMMU_GR0, 0x00010000u},
        {A650_GPU_BASE_GPU,      0x00040000u},
        {A650_GPU_BASE_GMU,      A650_GMU_CORE_BYTES},
        {A650_GPU_BASE_RSCC,     A650_GMU_RSCC_BYTES},
    };
    GpuStage1Context ctx;
    unsigned have_windows = 0;
    for (unsigned i = 0; i < A650GpuWindows; ++i) {
        if (ctx.win[i].init(kWins[i].phys, kWins[i].size))
            have_windows |= (1u << i);
        else
            printf("enuma gpu: map win[%u] 0x%llx failed\n", i,
                   static_cast<unsigned long long>(kWins[i].phys));
    }
    const bool have_pdc = ctx.pdc.init(A650_GPU_BASE_PDC, A650_GMU_PDC_BYTES);
    if (!have_pdc)
        printf("enuma gpu: map pdc 0x%llx failed\n", static_cast<unsigned long long>(A650_GPU_BASE_PDC));

    const unsigned required_wins = (1u << A650GpuWinGccGpu) | (1u << A650GpuWinGccVote) |
                                   (1u << A650GpuWinGpucc) | (1u << A650GpuWinSmmu) |
                                   (1u << A650GpuWinGmu) | (1u << A650GpuWinRscc);
    if ((have_windows & required_wins) != required_wins || !have_pdc) {
        for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
        ctx.pdc.release();
        return;
    }

    // 3. Bring up CX/AHB/SMMU clocks (mode 3).
    A650GpuIo gpu_io = {};
    gpu_io.cookie = &ctx;
    gpu_io.read32 = gpu_io_read32;
    gpu_io.write32 = gpu_io_write32;
    gpu_io.barrier = gpu_io_barrier;
    gpu_io.delay_us = gpu_io_delay_us;

    A650GpuResult gpu_res;
    memset(&gpu_res, 0, sizeof(gpu_res));
    A650GpuBringup(&gpu_io, 3u, have_windows, &gpu_res);
    printf("enuma gpu: bringup cx=%u clocks=%u ahb=%u io_err=%d smmu_id0=0x%x\n",
           gpu_res.powered_cx, gpu_res.powered_clocks, gpu_res.enabled_ahb,
           gpu_res.io_error, gpu_res.id0);

    // 4. Normalize idle SMMU-500 S2CR(n) slots (0x000203ff -> 0x00020000) before GMU attach.
    uint32_t smmu_id0 = 0;
    unsigned normalized = 0;
    if (ctx.win[A650GpuWinSmmu].read32(A650_SMMU_ID0, &smmu_id0) == 0) {
        unsigned nsmr = A650GpuSmmuNumSmrs(smmu_id0);
        if (nsmr > A650_SMMU_MAX_SMR) nsmr = A650_SMMU_MAX_SMR;
        for (unsigned n = 0; n < nsmr; ++n) {
            uint32_t s2cr = 0;
            if (ctx.win[A650GpuWinSmmu].read32(A650_SMMU_S2CR(n), &s2cr) == 0 &&
                s2cr == A650_SMMU_S2CR_IDLE_BAD) {
                if (ctx.win[A650GpuWinSmmu].write32(A650_SMMU_S2CR(n), A650_SMMU_S2CR_IDLE_CLEAN) == 0)
                    ++normalized;
            }
        }
    }
    printf("enuma gpu: smmu s2cr pre-clear normalized=%u\n", normalized);

    // 5. Enable GMU clocks (mode 6).
    A650GmuClocksResult clk_res;
    memset(&clk_res, 0, sizeof(clk_res));
    const int clk_rc = A650GmuClocksEnable(&gpu_io, &gpu_res, &clk_res);
    printf("enuma gpu: gmu clocks rc=%d step=%u failed=%d\n",
           clk_rc, clk_res.step, clk_res.failed);
    if (clk_rc != 0) {
        for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
        ctx.pdc.release();
        return;
    }

    // 6. Build clipped GMU firmware region table.
    AdrenoFirmwareRegion regions[16];
    size_t region_count = 0;
    const A650RegionsStatus reg_rc = A650GmuBuildRegions(
        g_a650_gmu_fw, sizeof(g_a650_gmu_fw), regions, 16, &region_count);
    printf("enuma gpu: gmu regions rc=%u count=%zu\n",
           static_cast<unsigned>(reg_rc), region_count);
    if (reg_rc != A650RegionsSuccess) {
        for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
        ctx.pdc.release();
        return;
    }

    // 7. Allocate GMU memory regions and run A650GmuColdStart.
    DmaBuffer icache, dummy, logbuf, hfibuf;
    if (!icache.alloc(0x4000u) || !dummy.alloc(0x1000u) ||
        !logbuf.alloc(0x4000u) || !hfibuf.alloc(0x4000u)) {
        printf("enuma gpu: gmu dma buffer alloc failed\n");
        hfibuf.release(); logbuf.release(); dummy.release(); icache.release();
        for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
        ctx.pdc.release();
        return;
    }

    A650GmuDevice gmu_dev;
    memset(&gmu_dev, 0, sizeof(gmu_dev));
    gmu_dev.io.cookie = &ctx;
    gmu_dev.io.bytes[A650GmuCore] = A650_GMU_CORE_BYTES;
    gmu_dev.io.bytes[A650GmuRscc] = A650_GMU_RSCC_BYTES;
    gmu_dev.io.bytes[A650GmuPdc]  = A650_GMU_PDC_BYTES;
    gmu_dev.io.read32 = gmu_io_read32;
    gmu_dev.io.write32 = gmu_io_write32;
    gmu_dev.io.barrier = gpu_io_barrier;
    gmu_dev.services.cookie = nullptr;
    gmu_dev.services.now_us = gmu_now_us;
    gmu_dev.services.wait_us = gmu_wait_us;

    A650GmuConfig gmu_cfg;
    memset(&gmu_cfg, 0, sizeof(gmu_cfg));
    gmu_cfg.chip_id = A650_GMU_CHIP_ID;
    gmu_cfg.firmware = g_a650_gmu_fw;
    gmu_cfg.firmware_bytes = sizeof(g_a650_gmu_fw);
    gmu_cfg.icache = icache.mem;
    gmu_cfg.dummy = dummy.mem;
    gmu_cfg.log = logbuf.mem;
    gmu_cfg.hfi = hfibuf.mem;
    gmu_cfg.poll_budget = 100u;

    A650GmuStartupLimits limits = {100u, 100u, 10000ULL, 100000ULL};
    A650GmuStartupResult cold_res;
    memset(&cold_res, 0, sizeof(cold_res));
    const A650GmuStatus cold_rc = A650GmuColdStart(
        &gmu_dev, &gmu_cfg, &startup_cfg, &limits, &cold_res);
    printf("enuma gpu: cold start rc=%u phase=%u fw_ver=0x%x hfi_st=0x%x proto=%u\n",
           static_cast<unsigned>(cold_rc), cold_res.load.phase,
           cold_res.load.firmware_version, cold_res.load.hfi_status,
           static_cast<unsigned>(cold_res.protocol_status));

    // 8. Power GX if cold start succeeded, then run Stage 1b smoke.
    if (cold_rc == A650GmuSuccess) {
        A650GmuGxResult gx_res;
        memset(&gx_res, 0, sizeof(gx_res));
        const A650GmuStatus gx_rc = A650GmuPowerGx(&gmu_dev, 1u, &gx_res);
        printf("enuma gpu: power gx rc=%u gx_on=%u before=0x%x after=0x%x\n",
               static_cast<unsigned>(gx_rc), gx_res.gx_on,
               gx_res.gx_before, gx_res.gx_after);

        if (gx_rc == A650GmuSuccess && gx_res.gx_on == 1u &&
            (have_windows & (1u << A650GpuWinGpu)) != 0u) {
            // Stage 1b: SMMU bank 0 + a650_sqe.fw + A6xx CP_ME_INIT + CP_MEM_WRITE + CACHE_FLUSH_TS.
            DmaBuffer smmu_tables, sqe_buf, ring_buf, scratch_buf;
            const size_t sqe_payload_bytes = sizeof(g_a650_sqe_fw) > 4u ? (sizeof(g_a650_sqe_fw) - 4u) : 0u;
            const size_t sqe_alloc_bytes = (sqe_payload_bytes + 0xfffu) & ~static_cast<size_t>(0xfffu);
            if (!sqe_payload_bytes || !smmu_tables.alloc(0x10000u) ||
                !sqe_buf.alloc(sqe_alloc_bytes) || !ring_buf.alloc(0x1000u) ||
                !scratch_buf.alloc(0x1000u)) {
                printf("enuma gpu: stage1b dma alloc failed\n");
                scratch_buf.release(); ring_buf.release(); sqe_buf.release(); smmu_tables.release();
            } else {
                memcpy(const_cast<uint32_t *>(sqe_buf.mem.cpu), g_a650_sqe_fw + 4u, sqe_payload_bytes);
                __asm__ volatile("dsb sy" ::: "memory");

                uint32_t id0 = 0, id2 = 0;
                if (ctx.win[A650GpuWinSmmu].read32(0x20u, &id0) != 0 ||
                    ctx.win[A650GpuWinSmmu].read32(0x28u, &id2) != 0) {
                    printf("enuma gpu: stage1b smmu id read failed\n");
                    scratch_buf.release(); ring_buf.release(); sqe_buf.release(); smmu_tables.release();
                } else {
                    static const unsigned kAddrBits[6] = {32u, 36u, 40u, 42u, 44u, 48u};
                    const unsigned ubs_code = id2 & 0xfu;
                    const unsigned oas_code = (id2 >> 4) & 0xfu;
                    const unsigned ubs = ubs_code < 6u ? kAddrBits[ubs_code] : 36u;
                    unsigned oas = oas_code < 6u ? kAddrBits[oas_code] : 36u;
                    if (oas > 40u) oas = 40u;
                    const unsigned ias = ubs >= 39u ? 39u : ubs;

                    const uint64_t kGpuSqeIova = 0x100000ULL;
                    const uint64_t kGpuRingIova = 0x200000ULL;
                    const uint64_t kGpuScratchIova = 0x300000ULL;

                    ArmSmmu4KConfig pt_cfg = {};
                    pt_cfg.input_bits = ias;
                    pt_cfg.output_bits = oas;
                    pt_cfg.table_physical = smmu_tables.mem.iova;
                    pt_cfg.leaf_budget = 1024u;

                    const ArmSmmu4KRange ranges[3] = {
                        {kGpuSqeIova, sqe_buf.mem.iova, sqe_buf.mem.bytes,
                         ArmSmmu4KRead | ArmSmmu4KExecute, 0u, 2u},
                        {kGpuRingIova, ring_buf.mem.iova, ring_buf.mem.bytes,
                         ArmSmmu4KRead | ArmSmmu4KWrite, 0u, 2u},
                        {kGpuScratchIova, scratch_buf.mem.iova, scratch_buf.mem.bytes,
                         ArmSmmu4KRead | ArmSmmu4KWrite, 0u, 2u},
                    };
                    ArmSmmu4KResult pt_res = {};
                    const ArmSmmu4KStatus pt_rc = ArmSmmu4KBuild(
                        &pt_cfg, ranges, 3u,
                        reinterpret_cast<uint64_t *>(const_cast<uint32_t *>(smmu_tables.mem.cpu)),
                        smmu_tables.mem.bytes / 0x1000u, &pt_res);
                    __asm__ volatile("dsb sy" ::: "memory");

                    ArmSmmu4KMmio smmu_mmio = {ctx.win[A650GpuWinSmmu].base, ctx.win[A650GpuWinSmmu].bytes};
                    ArmSmmu4KIo smmu_io = {};
                    const ArmSmmu4KStatus bind_rc = (pt_rc == ArmSmmu4KSuccess)
                        ? ArmSmmu4KBindMmio(&smmu_mmio, &smmu_io)
                        : pt_rc;

                    ArmSmmu4KContextConfig cb_cfg = {};
                    cb_cfg.lower = &pt_cfg;
                    cb_cfg.lower_tables = &pt_res;
                    cb_cfg.id0 = id0;
                    cb_cfg.id2 = id2;
                    cb_cfg.asid = 1u;
                    cb_cfg.coherent_walk = 0u;

                    ArmSmmu4KProgramResult prog_res = {};
                    const ArmSmmu4KStatus prog_rc = (bind_rc == ArmSmmu4KSuccess)
                        ? ArmSmmu4KProgramDisabledContext(&smmu_io, 0u, &cb_cfg, 1000u, &prog_res)
                        : bind_rc;

                    unsigned free_slots[2] = {0u, 1u};
                    unsigned found_slots = 0u;
                    unsigned nsmr = A650GpuSmmuNumSmrs(id0);
                    if (nsmr > A650_SMMU_MAX_SMR) nsmr = A650_SMMU_MAX_SMR;
                    for (unsigned n = 0u; n < nsmr && found_slots < 2u; ++n) {
                        uint32_t smr = 0u, s2cr = 0u;
                        if (ctx.win[A650GpuWinSmmu].read32(0x800u + n * 4u, &smr) == 0 &&
                            ctx.win[A650GpuWinSmmu].read32(A650_SMMU_S2CR(n), &s2cr) == 0 &&
                            (smr & (1u << 31)) == 0u && ((s2cr >> 16) & 3u) == 2u) {
                            free_slots[found_slots++] = n;
                        }
                    }

                    ArmSmmu4KStreamState stream_state = {};
                    ArmSmmu4KStreamResult stream_res = {};
                    const ArmSmmu4KStream streams[2] = {
                        {free_slots[0], 0x0000u},
                        {free_slots[1], 0x0401u},
                    };
                    const ArmSmmu4KStatus attach_rc = (prog_rc == ArmSmmu4KSuccess)
                        ? ArmSmmu4KAttachStreams(&smmu_io, &stream_state, streams, 2u, 0u, &cb_cfg, &stream_res)
                        : prog_rc;

                    if (attach_rc != ArmSmmu4KSuccess) {
                        printf("enuma gpu: stage1b smmu failed pt=%u bind=%u prog=%u attach=%u\n",
                               static_cast<unsigned>(pt_rc), static_cast<unsigned>(bind_rc),
                               static_cast<unsigned>(prog_rc), static_cast<unsigned>(attach_rc));
                        if (prog_rc != ArmSmmu4KSuccess) {
                            scratch_buf.release(); ring_buf.release(); sqe_buf.release(); smmu_tables.release();
                        }
                    } else {
                        auto gpu_w32 = [&](uint32_t reg, uint32_t val) {
                            return ctx.win[A650GpuWinGpu].write32(static_cast<size_t>(reg) * 4u, val);
                        };
                        auto gpu_r32 = [&](uint32_t reg, uint32_t *out) {
                            return ctx.win[A650GpuWinGpu].read32(static_cast<size_t>(reg) * 4u, out);
                        };

                        // Program A650 CP registers and unhalt SQE.
                        const uint32_t rb_cntl = 9u | (2u << 8) | (1u << 27); // 4 KiB ring, 32B block, NO_UPDATE
                        gpu_w32(A650_CP_SQE_INSTR_BASE, static_cast<uint32_t>(kGpuSqeIova));
                        gpu_w32(A650_CP_SQE_INSTR_BASE + 1u, static_cast<uint32_t>(kGpuSqeIova >> 32));
                        gpu_w32(A650_CP_RB_BASE, static_cast<uint32_t>(kGpuRingIova));
                        gpu_w32(A650_CP_RB_BASE + 1u, static_cast<uint32_t>(kGpuRingIova >> 32));
                        gpu_w32(A650_CP_RB_CNTL, rb_cntl);
                        gpu_w32(A650_CP_RB_RPTR_ADDR, static_cast<uint32_t>(kGpuScratchIova));
                        gpu_w32(A650_CP_RB_RPTR_ADDR + 1u, static_cast<uint32_t>(kGpuScratchIova >> 32));
                        gpu_w32(A650_CP_RB_WPTR, 0u);
                        gpu_w32(A650_RBBM_INT_0_MASK, 0x03d0e242u);
                        gpu_w32(A650_CP_SQE_CNTL, 1u);

                        // Emit A6xx CP_ME_INIT (8 dwords), 6-word prologue, CP_MEM_WRITE, CACHE_FLUSH_TS.
                        volatile uint32_t *rb = ring_buf.mem.cpu;
                        uint32_t wptr = 0u;
                        uint32_t hdr = 0u;
                        bool pm4_ok = true;

                        auto emit7 = [&](uint32_t op, const uint32_t *pl, uint32_t cnt) {
                            if (!pm4_ok || AdrenoPM4Type7(op, cnt, &hdr) != AdrenoPM4Success) {
                                pm4_ok = false;
                                return;
                            }
                            rb[wptr++] = hdr;
                            for (uint32_t i = 0u; i < cnt; ++i) rb[wptr++] = pl[i];
                        };

                        const uint32_t me_init[7] = {0x0000002fu, 0x00000003u, 0x20000000u,
                                                     0x00000002u, 0u, 0u, 0u};
                        emit7(A650_PM4_ME_INIT, me_init, 7u);

                        const uint32_t evt_inv = A650_EVT_CACHE_INVALIDATE;
                        const uint32_t evt_depth = A650_EVT_CCU_INV_DEPTH;
                        const uint32_t evt_color = A650_EVT_CCU_INV_COLOR;
                        emit7(A650_PM4_EVENT_WRITE, &evt_inv, 1u);
                        emit7(A650_PM4_EVENT_WRITE, &evt_depth, 1u);
                        emit7(A650_PM4_EVENT_WRITE, &evt_color, 1u);

                        const uint64_t scratch_iova = kGpuScratchIova + 64ULL;
                        const uint32_t mem_wr[3] = {
                            static_cast<uint32_t>(scratch_iova),
                            static_cast<uint32_t>(scratch_iova >> 32),
                            0xa6500c0du,
                        };
                        emit7(A650_PM4_MEM_WRITE, mem_wr, 3u);

                        const uint64_t fence_iova = kGpuScratchIova + 4ULL;
                        const uint32_t flush_ts[4] = {
                            A650_EVT_CACHE_FLUSH_TS,
                            static_cast<uint32_t>(fence_iova),
                            static_cast<uint32_t>(fence_iova >> 32),
                            1u,
                        };
                        emit7(A650_PM4_EVENT_WRITE, flush_ts, 4u);

                        __asm__ volatile("dsb sy" ::: "memory");
                        if (pm4_ok) {
                            gpu_w32(A650_CP_RB_WPTR, wptr);
                        }

                        uint32_t scratch_val = 0u, fence_val = 0u, rptr_val = 0u;
                        for (unsigned ms = 0u; pm4_ok && ms < 500u; ++ms) {
                            __asm__ volatile("dsb sy" ::: "memory");
                            scratch_val = scratch_buf.mem.cpu[16];
                            fence_val = scratch_buf.mem.cpu[1];
                            if (scratch_val == 0xa6500c0du && fence_val == 1u) break;
                            IODelay(1000u);
                        }
                        gpu_r32(A650_CP_RB_RPTR, &rptr_val);
                        const unsigned stage1b_ok = (pm4_ok && scratch_val == 0xa6500c0du && fence_val == 1u) ? 1u : 0u;
                        printf("enuma gpu: stage1b ok=%u scratch=0x%x fence=0x%x rptr=%u wptr=%u\n",
                               stage1b_ok, scratch_val, fence_val, rptr_val, wptr);
                    }
                }
            }
        }
    }

    if (cold_rc != A650GmuSuccess) {
        hfibuf.release();
        logbuf.release();
        dummy.release();
        icache.release();
    }
    for (unsigned i = 0; i < A650GpuWindows; ++i) ctx.win[i].release();
    ctx.pdc.release();
}

}  // namespace

extern "C" void enuma_gpu_accelerator_publish(void);

extern "C" void enuma_gpu_start(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("enuma-gpu", &mode, sizeof(mode)) || mode < 1u)
        return;
    enuma_gpu_accelerator_publish();
    thread_t th = nullptr;
    if (kernel_thread_start(gpu_stage1_thread, nullptr, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
    } else {
        printf("enuma gpu: failed to start stage1 thread\n");
    }
}
