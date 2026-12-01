/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define ENUMA_DS_RENDER 1
#include "store-report.h"
#include "persist-count.h"
#if XNU_ENUMA_DATA_ARKV
#include "EnumaDataArkvPanel.h"
const struct enuma_arkv_result *enuma_arkv_sample;
#endif

uint32_t enuma_ds_report = DS_NOT_READY << DS_REASON;
uint64_t enuma_ds_open_pages;
uint32_t enuma_ds_present;
struct enuma_pc_result enuma_pc_report;

#include "test-store-live.inc"

static void
expect(const char *text)
{
	char row[120];
	enuma_ds_row(row, sizeof(row));
	assert(!strcmp(row, text));
}

static void
test_live_rows(void)
{
	_Static_assert(LIVE_ROWS == 24 + XNU_ENUMA_DATA_ARKV, "fixed reports plus twelve wait rows");
	fake_now = 10000;
	seed(1, "lsd", 0x58, 9000);
	struct enuma_wait_snapshot *sample = &wait_channel[1].latest;
	sample->hop[2] = sample->hop[0];
	for (unsigned slice = 0; slice < ENUMA_OWNER_PAGES; ++slice) {
		fake_elapsed = 12000 + slice * 2000;
		memset(enuma_live_rows, 0, sizeof(enuma_live_rows));
		enuma_ds_pages(20 + slice);
		fill_reports();
		char ds[LIVE_COLS];
		enuma_ds_row(ds, sizeof(ds));
		refresh();
		assert(!strncmp(ds, "DS ", 3) && !strcmp(enuma_live_rows[10], ds));
		assert(!strcmp(enuma_live_rows[11], "PC n=1 rd=ok wr=ok"));
#if XNU_ENUMA_DATA_ARKV
		assert(!strcmp(enuma_live_rows[12],
		    "ARKV uuid=12345678-1234-4123-8123-123456789abc md=0123456789abcdef vol=ok"));
#endif
		char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS] = {{0}};
		enuma_wait_format(&sample->hop[0], 0, slice < ENUMA_CHAIN_PAGES ? slice : 0, rows);
		assert(rows[0][0] && !strcmp(enuma_live_rows[LIVE_DIAG_ROWS], rows[0]));
		enuma_wait_format(&sample->hop[2], 2, slice < ENUMA_CHAIN_PAGES ? slice : 0, rows);
		if (slice >= ENUMA_CHAIN_PAGES)
			snprintf(rows[3], sizeof(rows[3]), "OWNER2 s=L58 deep-stack=not-applicable");
		assert(rows[3][0] && !strcmp(enuma_live_rows[LIVE_ROWS - 1], rows[3]));
	}
}

int
main(void)
{
	char row[120];
	uint64_t count;
	assert(enuma_pc_parse("1\n", 2, &count) && count == 1);
	assert(enuma_pc_parse("18446744073709551615\n", 21, &count) && count == UINT64_MAX);
	assert(!enuma_pc_parse("18446744073709551616\n", 21, &count));
	assert(!enuma_pc_parse("1 \n", 3, &count));
	assert(!enuma_pc_parse("1\0\n", 3, &count));
	assert(!enuma_pc_parse("12", 2, &count));
	enuma_pc_row(row, sizeof(row));
	assert(!strcmp(row, "PC pending"));
	enuma_pc_report = (struct enuma_pc_result){0, PC_MISSING, 1};
	enuma_pc_row(row, sizeof(row));
	assert(!strcmp(row, "PC n=0 rd=missing wr=ok"));
	enuma_pc_report = (struct enuma_pc_result){0, PC_FAIL, 0};
	enuma_pc_row(row, sizeof(row));
	assert(!strcmp(row, "PC n=0 rd=fail wr=fail"));
	enuma_pc_report = (struct enuma_pc_result){1, PC_OK, 1};
#if XNU_ENUMA_DATA_ARKV
	enuma_arkv_row(row, sizeof(row));
	assert(!strcmp(row, "ARKV pending"));
	static const struct enuma_arkv_result no_match = {.vol = "na"};
	enuma_arkv_sample = &no_match;
	enuma_arkv_row(row, sizeof(row));
	assert(!strcmp(row, "ARKV uuid=- md=- vol=na"));
	static const struct enuma_arkv_result found = {
		.uuid = "12345678-1234-4123-8123-123456789abc",
		.md = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
		.vol = "ok",
	};
	enuma_arkv_sample = &found;
#endif
	expect("DS pending");
	enuma_ds_begin(2);
	expect("DS mode=2 bound=0 ovl=none wr=na rsn=NOT_READY");
	enuma_ds_reason(DS_CRC);
	expect("DS mode=2 bound=0 ovl=none wr=na rsn=CRC");
	enuma_ds_set(1u << DS_BOUND, 1u << DS_BOUND);
	enuma_ds_overlay(DS_KEPT, DS_CLEAR);
	expect("DS mode=2 bound=1 ovl=kept wr=na rsn=NONE");
	assert(enuma_ds_write_begin());
	assert(!enuma_ds_write_begin());
	expect("DS mode=2 bound=1 ovl=kept wr=na rsn=NONE");
	enuma_ds_set(3u << DS_WRITE, DS_OK << DS_WRITE);
	enuma_ds_open(DS_RESET, 1, 0);
	assert(!enuma_ds_write_begin());
	expect("DS mode=2 bound=1 ovl=reset wr=ok rsn=NONE gen=1 pg=0/0 rd=na");
	enuma_ds_pages(17);
	expect("DS mode=2 bound=1 ovl=reset wr=ok rsn=NONE gen=1 pg=0/17 rd=na");
	enuma_ds_set(1u << DS_BOUND, 0);
	enuma_ds_overlay(DS_BAD, DS_IO);
	expect("DS mode=2 bound=0 ovl=bad wr=ok rsn=IO");
	enuma_ds_overlay(DS_BAD, DS_ALLOC);
	expect("DS mode=2 bound=0 ovl=bad wr=ok rsn=ALLOC");
	enuma_ds_overlay(DS_BAD, DS_FMT);
	expect("DS mode=2 bound=0 ovl=bad wr=ok rsn=FMT");
	enuma_ds_report = 0;
	enuma_ds_begin(2);
	enuma_ds_open(DS_RESUMED, 1, 17);
	enuma_ds_set(1u << DS_READ, 1u << DS_READ);
	expect("DS mode=2 bound=0 ovl=resumed wr=na rsn=NONE gen=1 pg=17/17 rd=ok");
	test_live_rows();
	assert(enuma_ds_write_begin());
	enuma_ds_set(3u << DS_WRITE, DS_FAIL << DS_WRITE);
	expect("DS mode=2 bound=0 ovl=resumed wr=fail rsn=NONE gen=1 pg=17/25 rd=ok");
	puts("fixed reports and live trace rows: ok");
}
