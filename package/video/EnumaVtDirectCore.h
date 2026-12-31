/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 zero-copy classification & telemetry counters for vt-direct=1 (#Wave 2).
 * Host-testable with ASan+UBSan (package/video/test_vt_direct.c).
 */
#ifndef ENUMA_VT_DIRECT_CORE_H
#define ENUMA_VT_DIRECT_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum enuma_vt_direct_diag_idx {
    ENUMA_VT_DIR_ATTEMPT  = 0,
    ENUMA_VT_DIR_OK       = 1,
    ENUMA_VT_DIR_FALLBACK = 2,
    ENUMA_VT_DIR_FB_RPC   = 3, /* hostRequest failed / pool empty / no surface */
    ENUMA_VT_DIR_FB_FMT   = 4, /* pixel format mismatch */
    ENUMA_VT_DIR_FB_LAY   = 5, /* planes/stride/offset/align/size mismatch */
    ENUMA_VT_DIR_FB_MAP   = 6, /* IOMemoryDescriptor prepare / scatter failed */
    ENUMA_VT_DIR_FB_DIS   = 7, /* vt-direct != 1 */
    ENUMA_VT_DIR_COUNT    = 8,
};

enum enuma_vt_fit_rc {
    ENUMA_VT_FIT_OK     = 0,
    ENUMA_VT_FIT_FORMAT = 1,
    ENUMA_VT_FIT_LAYOUT = 2,
};

struct enuma_vt_surface_desc {
    uint32_t format;
    uint32_t planes;
    uint64_t base;
    uint64_t size;
    uint64_t p0_offset;
    uint64_t p0_bpr;
    uint64_t p1_offset;
    uint64_t p1_bpr;
};

static inline enum enuma_vt_fit_rc
enuma_vt_classify_surface(bool capture_p010,
                          uint32_t capture_stride,
                          uint32_t capture_height,
                          uint64_t length,
                          const struct enuma_vt_surface_desc *v)
{
    if (!v) return ENUMA_VT_FIT_LAYOUT;
    const bool fmt_ok = capture_p010
        ? (v->format == 0x78343230u || v->format == 0x78663230u)   /* 'x420', 'xf20' */
        : (v->format == 875704438u  || v->format == 875704422u);   /* '420v', '420f' */
    if (!fmt_ok) return ENUMA_VT_FIT_FORMAT;

    const bool lay_ok =
        (v->planes == 2u) &&
        (v->p0_bpr == capture_stride) &&
        (v->p1_bpr == capture_stride) &&
        (v->p1_offset == v->p0_offset + (uint64_t)capture_stride * capture_height) &&
        (v->p0_offset + length <= v->size) &&
        (((v->base + v->p0_offset) & 4095ULL) == 0ULL) &&
        ((length & 4095ULL) == 0ULL);
    return lay_ok ? ENUMA_VT_FIT_OK : ENUMA_VT_FIT_LAYOUT;
}

static inline uint32_t enuma_vt_direct_hit_pct(uint64_t attempt, uint64_t ok)
{
    if (attempt == 0ULL) return 0u;
    if (ok >= attempt) return 100u;
    return (uint32_t)((ok * 100ULL) / attempt);
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_VT_DIRECT_CORE_H */
