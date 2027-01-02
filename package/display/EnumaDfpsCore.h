/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 dynamic refresh rate (120 Hz <-> 60 Hz via VFP porch) state machine
 * for SM8250-AC enuma LCD ("dfps_immediate_porch_mode_vfp", no PLL reload).
 *
 * Host-testable with ASan+UBSan (package/display/test_dfps.c).
 */
#ifndef ENUMA_DFPS_CORE_H
#define ENUMA_DFPS_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_DFPS_HZ_HIGH       120u
#define ENUMA_DFPS_HZ_LOW        60u
#define ENUMA_DFPS_IDLE_ENTER_NS 1500000000ULL /* 1.5 s static -> 60 Hz */

struct enuma_dfps_timing {
    uint32_t intf_vsync_period_120; /* INTF_VSYNC_PERIOD_F0 (+0x008) in pclk cycles */
    uint32_t intf_hsync_ctl_120;    /* INTF_HSYNC_CTL (+0x004): [31:16]=htotal */
    uint32_t dsi_vid_total_120;     /* DSI_VIDEO_MODE_TOTAL (+0x02C): [31:16]=vtotal */
    uint32_t vtotal_120;
    uint32_t vtotal_60;
    uint32_t intf_vsync_period_60;
    uint32_t dsi_vid_total_60;
    bool valid;
};

struct enuma_dfps_state {
    bool enabled;
    bool faulted;
    uint32_t cur_hz;
    uint64_t last_active_ns;
    uint64_t switches_to_60;
    uint64_t switches_to_120;
    uint64_t rollbacks;
    uint32_t last_vblank_us;
};

static inline bool enuma_dfps_compute_60hz(uint32_t intf_period_120,
                                           uint32_t intf_hsync_ctl,
                                           uint32_t dsi_total_120,
                                           struct enuma_dfps_timing *out)
{
    if (!out) return false;
    out->valid = false;
    const uint32_t htotal = (intf_hsync_ctl >> 16) & 0xFFFFu;
    const uint32_t vtotal_120 = (dsi_total_120 >> 16) & 0xFFFFu;
    const uint32_t dsi_htotal = dsi_total_120 & 0xFFFFu;
    if (intf_period_120 == 0u || htotal == 0u || vtotal_120 < 200u || vtotal_120 > 8192u) {
        return false;
    }
    if (intf_period_120 > (UINT32_MAX / 2u)) {
        return false;
    }
    const uint32_t vtotal_60 = vtotal_120 * 2u;
    if (vtotal_60 > 0xFFFFu) {
        return false;
    }
    out->intf_vsync_period_120 = intf_period_120;
    out->intf_hsync_ctl_120 = intf_hsync_ctl;
    out->dsi_vid_total_120 = dsi_total_120;
    out->vtotal_120 = vtotal_120;
    out->vtotal_60 = vtotal_60;
    out->intf_vsync_period_60 = intf_period_120 * 2u;
    out->dsi_vid_total_60 = (vtotal_60 << 16) | dsi_htotal;
    out->valid = true;
    return true;
}

static inline void enuma_dfps_init(struct enuma_dfps_state *st, bool enabled, uint64_t now_ns)
{
    if (!st) return;
    st->enabled = enabled;
    st->faulted = false;
    st->cur_hz = ENUMA_DFPS_HZ_HIGH;
    st->last_active_ns = now_ns;
    st->switches_to_60 = 0ULL;
    st->switches_to_120 = 0ULL;
    st->rollbacks = 0ULL;
    st->last_vblank_us = 0u;
}

static inline bool enuma_dfps_can_apply(const struct enuma_dfps_state *st,
                                        uint32_t target_hz)
{
    if (!st) return false;
    if (st->faulted && target_hz != ENUMA_DFPS_HZ_HIGH) return false;
    if (!st->enabled && target_hz == ENUMA_DFPS_HZ_LOW) return false;
    return (target_hz == ENUMA_DFPS_HZ_LOW || target_hz == ENUMA_DFPS_HZ_HIGH);
}

static inline uint32_t enuma_dfps_eval_target_hz(struct enuma_dfps_state *st,
                                                 uint64_t now_ns,
                                                 bool screen_on,
                                                 bool touch_active,
                                                 bool frame_active,
                                                 bool video_playing)
{
    if (!st) {
        return ENUMA_DFPS_HZ_HIGH;
    }
    if (!screen_on) {
        st->last_active_ns = now_ns;
        return ENUMA_DFPS_HZ_HIGH;
    }
    if (!st->enabled || st->faulted) {
        return ENUMA_DFPS_HZ_HIGH;
    }
    if (touch_active || frame_active || video_playing) {
        st->last_active_ns = now_ns;
        return ENUMA_DFPS_HZ_HIGH;
    }
    if (now_ns > st->last_active_ns &&
        (now_ns - st->last_active_ns) >= ENUMA_DFPS_IDLE_ENTER_NS) {
        return ENUMA_DFPS_HZ_LOW;
    }
    return st->cur_hz;
}

static inline void enuma_dfps_note_switch(struct enuma_dfps_state *st,
                                          uint32_t target_hz,
                                          bool ok)
{
    if (!st) return;
    if (!ok) {
        st->faulted = true;
        st->cur_hz = ENUMA_DFPS_HZ_HIGH;
        st->rollbacks++;
        return;
    }
    if (target_hz == ENUMA_DFPS_HZ_LOW && st->cur_hz != ENUMA_DFPS_HZ_LOW) {
        st->cur_hz = ENUMA_DFPS_HZ_LOW;
        st->switches_to_60++;
    } else if (target_hz == ENUMA_DFPS_HZ_HIGH && st->cur_hz != ENUMA_DFPS_HZ_HIGH) {
        st->cur_hz = ENUMA_DFPS_HZ_HIGH;
        st->switches_to_120++;
    }
}

/* Wave 10 #4: Unify software VBlank divider with effective hardware DPU refresh rate
 * so 60 Hz HW DFPS never stacks with 4s/8s SW /2 or /4 into 30/15 Hz notifications. */
struct enuma_vsync_divider_result {
    uint32_t target_hz;
    uint32_t sw_div;
    uint32_t eff_interval_mul;
};

static inline void enuma_dfps_compute_sw_divider(uint32_t base_hz,
                                                 uint32_t hw_hz,
                                                 uint64_t idle_ns,
                                                 struct enuma_vsync_divider_result *out)
{
    if (!out) return;
    if (base_hz == 0u) base_hz = ENUMA_DFPS_HZ_HIGH;
    uint32_t eff_hw = (hw_hz > 0u && hw_hz <= base_hz) ? hw_hz : base_hz;
    uint32_t target_hz = eff_hw;
    if (base_hz >= ENUMA_DFPS_HZ_HIGH) {
        if (idle_ns >= 8000000000ULL) {
            target_hz = 30u;
        } else if (idle_ns >= 4000000000ULL) {
            target_hz = 60u;
        }
    }
    if (target_hz > eff_hw) target_hz = eff_hw;
    if (target_hz == 0u) target_hz = eff_hw;
    uint32_t sw_div = eff_hw / target_hz;
    if (sw_div == 0u) sw_div = 1u;
    uint32_t mul = base_hz / target_hz;
    if (mul == 0u) mul = 1u;
    out->target_hz = target_hz;
    out->sw_div = sw_div;
    out->eff_interval_mul = mul;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_DFPS_CORE_H */
