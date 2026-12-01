/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define ENUMA_DS_RENDER 1
#include "store-report.h"

uint32_t enuma_ds_report = DS_NOT_READY << DS_REASON;

static void
expect(const char *text)
{
	char row[120];
	enuma_ds_row(row, sizeof(row));
	assert(!strcmp(row, text));
}

int
main(void)
{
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
	enuma_ds_overlay(DS_RESET, DS_CLEAR);
	assert(!enuma_ds_write_begin());
	expect("DS mode=2 bound=1 ovl=reset wr=ok rsn=NONE");
	enuma_ds_set(1u << DS_BOUND, 0);
	enuma_ds_overlay(DS_BAD, DS_IO);
	expect("DS mode=2 bound=0 ovl=bad wr=ok rsn=IO");
	enuma_ds_report = 0;
	enuma_ds_begin(1);
	enuma_ds_overlay(DS_RESUMED, DS_CLEAR);
	assert(enuma_ds_write_begin());
	enuma_ds_set(3u << DS_WRITE, DS_FAIL << DS_WRITE);
	expect("DS mode=1 bound=0 ovl=resumed wr=fail rsn=NONE");
}
