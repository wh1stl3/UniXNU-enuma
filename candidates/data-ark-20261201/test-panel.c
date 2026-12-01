// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "EnumaDataArkPanel.h"

static struct enuma_data_ark_report report;

static void *
reader(void *unused)
{
    (void)unused;
    char row[120];
    do {
        enuma_data_ark_row(row, sizeof(row), &report);
        if (strcmp(row, "ARK pending"))
            assert(!strcmp(row, "ARK scan=1025 parsed=1024 state=metadata-bad tgt=none plist=na write=na"));
    } while (!__atomic_load_n(&report.ready, __ATOMIC_ACQUIRE));
    enuma_data_ark_row(row, sizeof(row), &report);
    assert(!strcmp(row, "ARK scan=1025 parsed=1024 state=metadata-bad tgt=none plist=na write=na"));
    return NULL;
}

int
main(void)
{
    char row[120];
    enuma_data_ark_row(row, sizeof(row), &report);
    assert(!strcmp(row, "ARK pending"));
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, reader, NULL));
    report.scanned = 1025;
    report.parsed = 1024;
    report.state = "metadata-bad";
    report.plist = "na";
    report.write = "na";
    memcpy(report.target, "none", 5);
    __atomic_store_n(&report.ready, 1, __ATOMIC_RELEASE);
    assert(!pthread_join(thread, NULL));
    assert(strlen(row) < 119);

    struct enuma_data_ark_report unique = {
        .ready = 1, .scanned = 17, .parsed = 17,
        .state = "unique", .plist = "yes", .write = "ok", .target = "12345678"
    };
    enuma_data_ark_row(row, sizeof(row), &unique);
    assert(!strcmp(row, "ARK scan=17 parsed=17 state=unique tgt=12345678 plist=yes write=ok"));
    assert(strlen(row) < 119);
    puts("DataArk snapshot and fixed row: ok");
    return 0;
}
