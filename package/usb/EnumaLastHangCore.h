// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lock-free DRAM ramoops last-hang snapshot (0xB03E0000, 64 KiB inside reserved 4 MiB ramoops).
// Written with `dc cvac; dsb sy` to PoC before PSCI SYSTEM_RESET2 / OOB fastboot / WDT,
// then copied into an immutable kernel buffer at early boot for `COM4 last-hang`.
#ifndef ENUMA_LASTHANG_CORE_H
#define ENUMA_LASTHANG_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ENUMA_LASTHANG_PHYS      UINT64_C(0xB03E0000)
#define ENUMA_LASTHANG_SIZE      0xF000u /* 60 KiB; last 4 KiB (0xB03EF000) reserved for ArmCpu trace */
#define ENUMA_LASTHANG_MAGIC     UINT32_C(0x474E4845) /* "EHNG" */
#define ENUMA_LASTHANG_VERSION   2u
#define ENUMA_LASTHANG_KLOG_CAP  16384u

enum enuma_lasthang_reason {
    ENUMA_LH_REASON_NONE            = 0u,
    ENUMA_LH_REASON_REBOOT_FASTBOOT = 1u,
    ENUMA_LH_REASON_REBOOT          = 2u,
    ENUMA_LH_REASON_OOB_FASTBOOT    = 3u,
    ENUMA_LH_REASON_WDT_HANG        = 4u,
    ENUMA_LH_REASON_PANIC           = 5u,
};

struct enuma_lasthang_record {
    uint32_t magic;
    uint32_t version;
    uint32_t reason;
    uint32_t crc32;        /* CRC32 over bytes [offsetof(uptime_ns) .. sizeof(record)) */
    uint64_t uptime_ns;
    uint64_t cpu_id;
    uint64_t pc;
    uint64_t lr;
    uint64_t sp;

    /* Direct lockless GPU MMIO snapshot (valid when hw_valid == 1) */
    uint32_t hw_valid;
    uint32_t hw_rbbm;
    uint32_t hw_rptr;
    uint32_t hw_wptr;
    uint32_t hw_ib1_lo;
    uint32_t hw_ib1_hi;
    uint32_t hw_ib1_init;
    uint32_t hw_ib1_rem;
    uint32_t hw_ib2_lo;
    uint32_t hw_ib2_hi;
    uint32_t hw_ib2_init;
    uint32_t hw_ib2_rem;
    uint32_t hw_cp_flt;
    uint32_t hw_cp_ist;
    uint32_t hw_cp_prot;
    uint32_t hw_sqe_op;

    /* Atomic driver snapshots: GPU / FENCE / MTL / FPS / CPU / PSCI */
    uint32_t gpu_diag2[6];
    uint32_t gpu_diag3[6];
    uint32_t gpu_rec[4];
    uint32_t gpu_fault[5];
    uint32_t gpu_meth[5];  /* sub5, sub19, wait6, stat8, gen20 */
    uint32_t gpu_fence[8];
    uint32_t fps_flips;
    uint32_t fps_dir9;
    uint32_t gpu_lvl;
    uint32_t gpu_busy;
    uint32_t coh_diag;
    uint32_t cpu_freq[4];

    /* Formatted panic message captured in debug.c before gPanicBase/msgbufp */
    uint32_t panic_str_valid;
    uint32_t panic_cpu;
    uint64_t panic_caller;
    char     panic_str[512];

    /* Last 16 KiB klog tail (lockless snapshot of msgbufp ring) */
    uint32_t klog_len;
    char     klog[ENUMA_LASTHANG_KLOG_CAP];
};

static inline uint32_t
enuma_lasthang_crc32_bytes(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (unsigned b = 0; b < 8u; ++b) {
            crc = (crc & 1u) ? ((crc >> 1u) ^ 0xEDB88320u) : (crc >> 1u);
        }
    }
    return ~crc;
}

static inline uint32_t
enuma_lasthang_compute_crc(const struct enuma_lasthang_record *rec)
{
    const size_t off = offsetof(struct enuma_lasthang_record, uptime_ns);
    const uint8_t *base = (const uint8_t *)rec;
    return enuma_lasthang_crc32_bytes(base + off, sizeof(*rec) - off);
}

static inline void
enuma_lasthang_seal(struct enuma_lasthang_record *rec, uint32_t reason)
{
    if (rec->klog_len > ENUMA_LASTHANG_KLOG_CAP)
        rec->klog_len = ENUMA_LASTHANG_KLOG_CAP;
    rec->magic = ENUMA_LASTHANG_MAGIC;
    rec->version = ENUMA_LASTHANG_VERSION;
    rec->reason = reason;
    rec->crc32 = enuma_lasthang_compute_crc(rec);
}

static inline bool
enuma_lasthang_verify(const struct enuma_lasthang_record *rec)
{
    if (!rec) return false;
    if (rec->magic != ENUMA_LASTHANG_MAGIC || rec->version != ENUMA_LASTHANG_VERSION)
        return false;
    if (rec->klog_len > ENUMA_LASTHANG_KLOG_CAP)
        return false;
    return enuma_lasthang_compute_crc(rec) == rec->crc32;
}

/* Lockless copy of last <= cap non-NUL bytes from a circular klog buffer. */
static inline uint32_t
enuma_lasthang_copy_klog_tail(const char *ring, uint32_t ring_size, uint32_t bufx,
                              char *dst, uint32_t cap)
{
    if (!ring || ring_size == 0u || !dst || cap == 0u)
        return 0u;
    if (bufx >= ring_size)
        bufx %= ring_size;
    const uint32_t span = (ring_size < cap) ? ring_size : cap;
    const uint32_t start = (bufx + ring_size - span) % ring_size;
    uint32_t out = 0u;
    for (uint32_t i = 0u; i < span && out < cap; ++i) {
        const char ch = ring[(start + i) % ring_size];
        if (ch != '\0')
            dst[out++] = ch;
    }
    return out;
}

static inline void
enuma_lasthang_flush_poc(const volatile void *addr, size_t len)
{
#if defined(__aarch64__)
    const uintptr_t start = (uintptr_t)addr & ~(uintptr_t)63u;
    const uintptr_t end = ((uintptr_t)addr + len + 63u) & ~(uintptr_t)63u;
    __asm__ volatile("dsb ishst" ::: "memory");
    for (uintptr_t p = start; p < end; p += 64u) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy\nisb" ::: "memory");
#else
    (void)addr;
    (void)len;
#endif
}

static inline const char *
enuma_lasthang_reason_str(uint32_t reason)
{
    switch (reason) {
    case ENUMA_LH_REASON_REBOOT_FASTBOOT: return "reboot-fastboot";
    case ENUMA_LH_REASON_REBOOT:          return "reboot";
    case ENUMA_LH_REASON_OOB_FASTBOOT:    return "oob-fastboot";
    case ENUMA_LH_REASON_WDT_HANG:        return "wdt-hang";
    case ENUMA_LH_REASON_PANIC:           return "panic";
    default:                              return "unknown";
    }
}

#endif
