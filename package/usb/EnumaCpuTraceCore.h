// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lockless per-CPU PC/LR/thread/IPI trace page inside reserved ramoops (0xB03EF000, 4 KiB).
// Disjoint from enuma_lasthang_record (0xB03E0000..0xB03E42xx) and console ramoops (0xB0000000..0xB03E0000).
// Each CPU owns a 128-byte cache-line-aligned slot; updated with `dc cvac; dsb sy` so even a
// simultaneous 8-core hard-lockup followed by hardware WDT bite preserves all 8 cores' last PC/LR.
#ifndef ENUMA_CPU_TRACE_CORE_H
#define ENUMA_CPU_TRACE_CORE_H

#include <stdint.h>

#define ENUMA_CPU_TRACE_PHYS     UINT64_C(0xB03EF000)
#define ENUMA_CPU_TRACE_SIZE     0x1000u
#define ENUMA_CPU_TRACE_MAGIC    UINT32_C(0x43505431) /* "CPT1" */
#define ENUMA_CPU_TRACE_SLOTS    8u
#define ENUMA_CPU_TRACE_STRIDE   128u

enum enuma_cpu_trace_stage {
    ENUMA_CT_INIT      = 0u,
    ENUMA_CT_TIMER     = 1u,
    ENUMA_CT_SGI       = 2u,
    ENUMA_CT_SPI       = 3u,
    ENUMA_CT_SIGCPU    = 4u,
    ENUMA_CT_EDGE_PRE  = 5u,
    ENUMA_CT_EDGE_POST = 6u,
};

struct enuma_cpu_trace_slot {
    uint32_t magic;
    uint32_t seq;
    uint32_t cpu;
    uint32_t stage;
    uint32_t irq_id;
    uint32_t target;
    uint64_t cntvct;
    uint64_t pc;
    uint64_t lr;
    uint64_t sp;
    uint64_t thread;
    uint32_t sgi_cnt;
    uint32_t timer_cnt;
    uint32_t sent_cnt;
    uint32_t mpidr;
    uint64_t pad[6]; /* total = 128 bytes (24+40+16+48) */
};

#ifdef __cplusplus
static_assert(sizeof(enuma_cpu_trace_slot) == ENUMA_CPU_TRACE_STRIDE, "slot must be 128B");
#else
_Static_assert(sizeof(struct enuma_cpu_trace_slot) == ENUMA_CPU_TRACE_STRIDE, "slot must be 128B");
#endif

#endif
