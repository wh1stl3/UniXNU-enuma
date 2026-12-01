// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ENUMA_DATA_ARK_PANEL_H
#define ENUMA_DATA_ARK_PANEL_H

#include <stddef.h>
#include <stdint.h>

struct enuma_data_ark_report {
    uint32_t sequence;
    unsigned waited, scanned, parsed;
    const char *state, *plist, *rename, *readback, *write;
    char target[9];
};

extern struct enuma_data_ark_report enuma_data_ark_report;

static inline void
enuma_data_ark_publish(struct enuma_data_ark_report *dst,
    const struct enuma_data_ark_report *src)
{
    __atomic_add_fetch(&dst->sequence, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dst->waited, src->waited, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dst->scanned, src->scanned, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dst->parsed, src->parsed, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dst->state, src->state, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dst->plist, src->plist, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dst->rename, src->rename, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dst->readback, src->readback, __ATOMIC_SEQ_CST);
    __atomic_store_n(&dst->write, src->write, __ATOMIC_SEQ_CST);
    for (unsigned i = 0; i < sizeof(dst->target); ++i)
        __atomic_store_n(&dst->target[i], src->target[i], __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&dst->sequence, 1, __ATOMIC_SEQ_CST);
}

static inline void
enuma_data_ark_row(char *row, size_t size, const struct enuma_data_ark_report *report)
{
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        uint32_t sequence = __atomic_load_n(&report->sequence, __ATOMIC_SEQ_CST);
        if (!sequence) {
            snprintf(row, size, "ARK pending");
            return;
        }
        if (sequence & 1) continue;
        unsigned waited = __atomic_load_n(&report->waited, __ATOMIC_SEQ_CST);
        unsigned scanned = __atomic_load_n(&report->scanned, __ATOMIC_SEQ_CST);
        unsigned parsed = __atomic_load_n(&report->parsed, __ATOMIC_SEQ_CST);
        const char *state = __atomic_load_n(&report->state, __ATOMIC_SEQ_CST);
        const char *plist = __atomic_load_n(&report->plist, __ATOMIC_SEQ_CST);
        const char *rename = __atomic_load_n(&report->rename, __ATOMIC_SEQ_CST);
        const char *readback = __atomic_load_n(&report->readback, __ATOMIC_SEQ_CST);
        const char *write = __atomic_load_n(&report->write, __ATOMIC_SEQ_CST);
        char target[9];
        for (unsigned i = 0; i < sizeof(target); ++i)
            target[i] = __atomic_load_n(&report->target[i], __ATOMIC_SEQ_CST);
        if (sequence != __atomic_load_n(&report->sequence, __ATOMIC_SEQ_CST)) continue;
        snprintf(row, size, "ARK wait=%u scan=%u parsed=%u state=%s tgt=%.8s plist=%s rn=%s rd=%s write=%s",
            waited, scanned, parsed, state, target, plist, rename, readback, write);
        return;
    }
    snprintf(row, size, "ARK updating");
}

#endif
