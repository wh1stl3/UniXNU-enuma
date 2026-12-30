/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C debounce and error-handling state machine for PM8150 hardware buttons. */
#ifndef ENUMA_BUTTONS_CORE_H
#define ENUMA_BUTTONS_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_BTN_BIT_HOME          (1u << 0)
#define ENUMA_BTN_BIT_POWER         (1u << 1)
#define ENUMA_BTN_BIT_VOL_UP        (1u << 2)
#define ENUMA_BTN_BIT_VOL_DOWN      (1u << 3)

#define ENUMA_BTN_POLL_MS           10u
#define ENUMA_BTN_DEBOUNCE_TICKS    3u    /* 3 * 10ms = 30ms symmetric press/release debounce */
#define ENUMA_BTN_MAX_CONSEC_ERRS   4u    /* force-release group after 4 consecutive SPMI errors */
#define ENUMA_BTN_WAKE_SWALLOW_TICKS 25u  /* 25 * 10ms = 250ms swallow of waking Power press */

struct enuma_btn_state {
    uint32_t reported_mask;
    uint32_t press_ticks[4];
    uint32_t rel_ticks[4];
    uint32_t pon_err_streak;
    uint32_t volup_err_streak;
    uint32_t last_wake_cnt;
    uint32_t wake_swallow_ticks;
    uint8_t  wake_swallow_wait_rel;
};

static inline int enuma_buttons_should_use_irq_mode(int pon_irq_ok, int volup_irq_ok,
                                                    int spmi_irq_masked)
{
    return (pon_irq_ok && volup_irq_ok && !spmi_irq_masked) ? 1 : 0;
}

static inline void enuma_btn_init(struct enuma_btn_state *st, uint32_t init_wake_cnt)
{
    st->reported_mask = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        st->press_ticks[i] = 0u;
        st->rel_ticks[i] = 0u;
    }
    st->pon_err_streak = 0u;
    st->volup_err_streak = 0u;
    st->last_wake_cnt = init_wake_cnt;
    st->wake_swallow_ticks = 0u;
    st->wake_swallow_wait_rel = 0u;
}

/* Returns 1 if reported_mask changed, 0 otherwise. */
static inline int enuma_btn_step(struct enuma_btn_state *st,
                                 int pon_ok, uint8_t pon_val,
                                 int volup_ok, uint8_t volup_val,
                                 uint32_t wake_cnt,
                                 uint32_t *out_raw_mask,
                                 int *out_pwr_rising)
{
    const uint32_t prev_reported = st->reported_mask;
    uint32_t next_mask = prev_reported;
    uint32_t raw_mask = 0u;

    /* Detect platform-sleep wake via Power button; swallow until release or timeout. */
    if (wake_cnt != st->last_wake_cnt) {
        st->last_wake_cnt = wake_cnt;
        st->wake_swallow_ticks = ENUMA_BTN_WAKE_SWALLOW_TICKS;
        st->wake_swallow_wait_rel = 1u;
        st->press_ticks[1] = 0u;
        st->rel_ticks[1] = 0u;
        next_mask &= ~ENUMA_BTN_BIT_POWER;
    }

    const int pon_valid = pon_ok && (pon_val != 0xFFu);
    if (pon_valid) {
        st->pon_err_streak = 0u;
        if (pon_val & 0x01u) raw_mask |= ENUMA_BTN_BIT_POWER;
        if (pon_val & 0x02u) raw_mask |= ENUMA_BTN_BIT_VOL_DOWN;
    } else {
        /* Discard invalid/error sample and reset press counters so glitches never accumulate. */
        if (st->pon_err_streak < 0xFFFFFFFFu)
            ++st->pon_err_streak;
        st->press_ticks[1] = 0u;
        st->press_ticks[3] = 0u;
        if (st->pon_err_streak >= ENUMA_BTN_MAX_CONSEC_ERRS) {
            next_mask &= ~(ENUMA_BTN_BIT_POWER | ENUMA_BTN_BIT_VOL_DOWN);
            st->rel_ticks[1] = 0u;
            st->rel_ticks[3] = 0u;
        }
    }

    const int volup_valid = volup_ok && (volup_val != 0xFFu);
    if (volup_valid) {
        st->volup_err_streak = 0u;
        if ((volup_val & 0x01u) == 0u) raw_mask |= ENUMA_BTN_BIT_VOL_UP;
    } else {
        if (st->volup_err_streak < 0xFFFFFFFFu)
            ++st->volup_err_streak;
        st->press_ticks[2] = 0u;
        if (st->volup_err_streak >= ENUMA_BTN_MAX_CONSEC_ERRS) {
            next_mask &= ~ENUMA_BTN_BIT_VOL_UP;
            st->rel_ticks[2] = 0u;
        }
    }

    /* Handle post-wake Power press swallow. */
    if (st->wake_swallow_ticks > 0u || st->wake_swallow_wait_rel) {
        if (st->wake_swallow_ticks > 0u)
            --st->wake_swallow_ticks;
        if (pon_valid && ((raw_mask & ENUMA_BTN_BIT_POWER) == 0u)) {
            st->wake_swallow_wait_rel = 0u;
        }
        if (st->wake_swallow_ticks == 0u && !st->wake_swallow_wait_rel) {
            /* Swallow complete. */
        } else {
            raw_mask &= ~ENUMA_BTN_BIT_POWER;
            st->press_ticks[1] = 0u;
            st->rel_ticks[1] = 0u;
            next_mask &= ~ENUMA_BTN_BIT_POWER;
        }
    }

    /* Symmetric 3-tick debounce per button when its SPMI sample is valid. */
    for (unsigned bit = 1u; bit <= 3u; ++bit) {
        const int valid = (bit == 2u) ? volup_valid : pon_valid;
        if (!valid)
            continue;
        if (bit == 1u && (st->wake_swallow_ticks > 0u || st->wake_swallow_wait_rel))
            continue;
        const uint32_t flag = (1u << bit);
        const int pressed = (raw_mask & flag) != 0u;
        const int reported = (prev_reported & flag) != 0u;
        if (pressed) {
            st->rel_ticks[bit] = 0u;
            if (!reported) {
                if (st->press_ticks[bit] < ENUMA_BTN_DEBOUNCE_TICKS)
                    ++st->press_ticks[bit];
                if (st->press_ticks[bit] >= ENUMA_BTN_DEBOUNCE_TICKS)
                    next_mask |= flag;
            }
        } else {
            st->press_ticks[bit] = 0u;
            if (reported) {
                if (st->rel_ticks[bit] < ENUMA_BTN_DEBOUNCE_TICKS)
                    ++st->rel_ticks[bit];
                if (st->rel_ticks[bit] >= ENUMA_BTN_DEBOUNCE_TICKS)
                    next_mask &= ~flag;
            }
        }
    }

    st->reported_mask = next_mask;
    if (out_raw_mask)
        *out_raw_mask = raw_mask;
    if (out_pwr_rising)
        *out_pwr_rising = ((next_mask & ENUMA_BTN_BIT_POWER) != 0u) &&
                          ((prev_reported & ENUMA_BTN_BIT_POWER) == 0u);
    return (next_mask != prev_reported) ? 1 : 0;
}

#ifdef __cplusplus
}
#endif

#endif // ENUMA_BUTTONS_CORE_H
