// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "EnumaDataArkPanel.h"

static struct enuma_data_ark_report report;
static unsigned done;

static const struct enuma_data_ark_report samples[] = {
    { .waited = 4, .scanned = 2, .parsed = 2, .state = "no-match",
      .plist = "na", .write = "pending", .target = "none" },
    { .waited = 7, .scanned = 17, .parsed = 17, .state = "unique",
      .plist = "yes", .write = "skip", .target = "12345678" }
};

static void *
reader(void *unused)
{
    (void)unused;
    char row[120];
    do {
        enuma_data_ark_row(row, sizeof(row), &report);
        assert(!strcmp(row, "ARK pending") || !strcmp(row, "ARK updating") ||
            !strcmp(row, "ARK wait=4 scan=2 parsed=2 state=no-match tgt=none plist=na write=pending") ||
            !strcmp(row, "ARK wait=7 scan=17 parsed=17 state=unique tgt=12345678 plist=yes write=skip"));
        assert(strlen(row) < 119);
    } while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE));
    return NULL;
}

int
main(void)
{
    char row[120];
    enuma_data_ark_row(row, sizeof(row), &report);
    assert(!strcmp(row, "ARK pending"));
    pthread_t threads[3];
    for (unsigned i = 0; i < 3; ++i)
        assert(!pthread_create(&threads[i], NULL, reader, NULL));
    for (unsigned i = 0; i < 100000; ++i)
        enuma_data_ark_publish(&report, &samples[i & 1]);
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < 3; ++i)
        assert(!pthread_join(threads[i], NULL));
    enuma_data_ark_row(row, sizeof(row), &report);
    assert(!strcmp(row, "ARK wait=7 scan=17 parsed=17 state=unique tgt=12345678 plist=yes write=skip"));
    struct enuma_data_ark_report terminal = {
        .waited = 120, .scanned = 3, .parsed = 2, .state = "metadata-bad",
        .plist = "na", .write = "na", .target = "none"
    };
    enuma_data_ark_publish(&report, &terminal);
    enuma_data_ark_row(row, sizeof(row), &report);
    assert(!strcmp(row, "ARK wait=120 scan=3 parsed=2 state=metadata-bad tgt=none plist=na write=na"));
    assert(strlen(row) < 119);
    puts("DataArk repeated snapshots and fixed row: ok");
    return 0;
}
