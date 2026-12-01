// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ENUMA_DATA_ARK_PANEL_H
#define ENUMA_DATA_ARK_PANEL_H

#include <stddef.h>
#include <stdint.h>

struct enuma_data_ark_report {
    uint32_t ready;
    unsigned scanned, parsed;
    const char *state, *plist, *write;
    char target[9];
};

extern struct enuma_data_ark_report enuma_data_ark_report;

static inline void
enuma_data_ark_row(char *row, size_t size, const struct enuma_data_ark_report *report)
{
    if (!__atomic_load_n(&report->ready, __ATOMIC_ACQUIRE)) {
        snprintf(row, size, "ARK pending");
        return;
    }
    snprintf(row, size, "ARK scan=%u parsed=%u state=%s tgt=%.8s plist=%s write=%s",
        report->scanned, report->parsed, report->state, report->target,
        report->plist, report->write);
}

#endif
