/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "framebuffer.h"
#include "boot-panel.h"

struct enuma_media_snapshot;
static bool requested;
static bool
PE_parse_boot_argn(const char *key, unsigned *value, size_t size)
{
	assert(strcmp(key, "enuma-media-id") == 0 && size == sizeof(*value));
	*value = requested;
	return requested;
}
#include "media-panel.inc"

struct enuma_media_snapshot enuma_media_id_state;

static void
check_raster(void)
{
	static uint32_t pixels[2560][1600];
	struct bp_framebuffer fb = {
		.base = (volatile unsigned char *)pixels, .mapped = sizeof(pixels),
		.stride = sizeof(pixels[0]), .width = 1600, .height = 2560,
	};
	assert(bp_framebuffer_valid(&fb, 1));
	struct panel_page page = {0};
	enuma_media_panel_sample(&page);
	const unsigned last = (unsigned)strlen(page.main[42].text) - 1;
	assert(last < 119);
	bool ink = false;
	for (unsigned y = 42 * 28; y < 43 * 28; ++y) {
		pixels[y][7] = pixels[y][8 + 119 * 12] = 0xabcdef;
		panel_raster(&fb, y, &page, NULL);
		assert(pixels[y][7] == 0xabcdef && pixels[y][8 + 119 * 12] == 0xabcdef);
		for (unsigned x = 8 + last * 12; x < 8 + (last + 1) * 12; ++x)
			ink |= pixels[y][x] != 0;
	}
	assert(ink); /* the last SHA-256 nibble was inside the painted range */
}

static void
check(const char *line)
{
	struct panel_page old, page;
	memset(&page, 0, sizeof(page));
	panel_line(&page.main[41], "preceding diagnostic", PANEL_GREY, 0);
	old = page;
	enuma_media_panel_sample(&page);
	assert(strcmp(page.main[42].text, line) == 0);
	assert(page.main[42].fg == PANEL_WHITE);
	assert(memcmp(page.main, old.main, sizeof(page.main[0]) * 42) == 0);
	assert(memcmp(&page.main[43], &old.main[43], sizeof(page.main[0]) * (PANEL_ROWS - 43)) == 0);
	struct bp_framebuffer fb = {.width = 1600, .height = 2560};
	assert(panel_row_changed(&fb, 42 * 28, &page, &old));
	assert(!panel_row_changed(&fb, 41 * 28, &page, &old));
	assert(!panel_row_changed(&fb, 42 * 28, &page, &page));
}

int
main(void)
{
	check("MEDIA na");
	requested = true;
	check("MEDIA pending");
	__atomic_store_n(&enuma_media_id_state.phase, ENUMA_MEDIA_WRITING, __ATOMIC_RELAXED);
	strcpy(enuma_media_id_state.sha256, "RAW_SERIAL_SENTINEL");
	check("MEDIA pending");
	const struct { enum enuma_media_phase phase; const char *line; } outcomes[] = {
		{ENUMA_MEDIA_DENIED, "MEDIA denied"}, {ENUMA_MEDIA_TIMEOUT, "MEDIA timeout"},
		{ENUMA_MEDIA_POISON, "MEDIA poison"}, {ENUMA_MEDIA_NA, "MEDIA na"},
	};
	for (unsigned i = 0; i < sizeof(outcomes) / sizeof(outcomes[0]); ++i) {
		__atomic_store_n(&enuma_media_id_state.phase, ENUMA_MEDIA_PENDING, __ATOMIC_RELAXED);
		enuma_media_publish(&enuma_media_id_state, outcomes[i].phase, 0, 0, 0, NULL);
		check(outcomes[i].line);
	}
	memset(&enuma_media_id_state, 0, sizeof(enuma_media_id_state));
	unsigned char digest[32];
	memset(digest, 0xa5, sizeof(digest));
	enuma_media_publish(&enuma_media_id_state, ENUMA_MEDIA_COMPLETE, 0x1234, 252, 0x0310, digest);
	enuma_media_publish(&enuma_media_id_state, ENUMA_MEDIA_DENIED, 0, 0, 0, NULL);
	check("MEDIA complete vid=1234 sn=252 spec=0310 sha256="
	    "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5");
	check_raster();
	char small[9] = "ZZZZZZZZ";
	enuma_media_format(&enuma_media_id_state, true, small, sizeof(small) - 1);
	assert(strcmp(small, "MEDIA c") == 0 && small[8] == '\0');
	puts("MEDIA row and r13 differential sampling: OK");
}
