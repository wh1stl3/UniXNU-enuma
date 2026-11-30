/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "framebuffer.h"
#include "boot-panel.h"

static bool requested;
static bool
PE_parse_boot_argn(const char *key, unsigned *value, size_t size)
{
	assert(strcmp(key, "enuma-media-id") == 0 && size == sizeof(*value));
	*value = requested;
	return requested;
}
#include "maint-panel.inc"

struct enuma_maint_snapshot enuma_maint_state;
static unsigned steps;
void enuma_maint_request_refresh(void) { assert(steps++ == 0); }
static void wait_ms(unsigned ms) { assert(steps++ == 1 && ms == 12000); }

int
main(void)
{
	static uint32_t pixels[48 * 28][1600];
	const struct bp_framebuffer fb = {
		.base = (volatile unsigned char *)pixels, .mapped = sizeof(pixels),
		.stride = sizeof(pixels[0]), .width = 1600, .height = 48 * 28,
	};
	assert(PANEL_ROWS == 48 && PANEL_COLS == 120 && panel_scale(&fb) == 2);
	struct panel_page original = {0}, page;
	for (unsigned i = 0; i < PANEL_ROWS; ++i)
		panel_line(&original.main[i], "original", PANEL_GREY, 0);
	page = original;
	enuma_maint_panel_sample(&page);
	assert(memcmp(&original, &page, sizeof(page)) == 0);
	requested = true;
	struct enuma_maint_result r = {.last=UINT32_MAX-1, .packed_bytes=268435456, .logical_bytes=2147483648};
	memset(r.gpt, 0xa5, sizeof(r.gpt));
	memset(r.root, 0x5a, sizeof(r.root));
	memset(r.os, 0xfa, sizeof(r.os));
	memset(r.systemos, 0xaf, sizeof(r.systemos));
	memset(r.packed, 0xab, sizeof(r.packed));
	memset(r.logical, 0xba, sizeof(r.logical));
	const char *labels[] = {"gpt", "shnroot", "os-policy", "sysos-policy", "seed-packed", "seed-logical"};
	const char *values[] = {"a5", "5a", "fa", "af", "ab", "ba"};
	const char *names[] = {"na", "na", "complete", "denied", "timeout", "poison"};
	for (unsigned phase = MAINT_NA; phase <= MAINT_POISON; ++phase) {
		memset(&enuma_maint_state, 0, sizeof(enuma_maint_state));
		memcpy(enuma_maint_state.result.gpt, "RAW_SERIAL_SENTINEL", 20);
		if (phase == MAINT_WRITING)
			__atomic_store_n(&enuma_maint_state.phase, phase, __ATOMIC_RELAXED);
		else if (phase != MAINT_NA)
			enuma_maint_publish(&enuma_maint_state, phase, &r);
		if (phase == MAINT_COMPLETE)
			enuma_maint_publish(&enuma_maint_state, MAINT_DENIED, NULL);
		page = original;
		enuma_maint_panel_sample(&page);
		assert(memcmp(page.main, original.main, sizeof(page.main[0]) * ENUMA_MAINT_FIRST) == 0);
		assert(memcmp(&page.main[42], &original.main[42], sizeof(page.main[0]) * 6) == 0);
		for (unsigned i = 0; i < 22; ++i)
			assert(!panel_row_changed(&fb, i * 28, &page, &original));
		struct panel_line *row = &page.main[ENUMA_MAINT_FIRST];
		char line[PANEL_COLS];
		snprintf(line, sizeof(line), "MAINT status=%s", names[phase]);
		assert(strcmp(row[0].text, line) == 0);
		assert(strcmp(row[8].text, "MAINT data-uuid=na (offline from exact seed)") == 0);
		assert(strcmp(row[9].text, phase == MAINT_COMPLETE ?
		    "MAINT terminal acquisition-complete; offline validation required; no grant" :
		    "MAINT acquisition incomplete; missing fields; no grant") == 0);
		if (phase != MAINT_COMPLETE) {
			for (unsigned i = 1; i <= 7; ++i)
				assert(row[i].text[0] == '\0');
			continue;
		}
		assert(strstr(row[1].text, "last=4294967294 blocks=4294967295 block=4096"));
		for (unsigned i = 0; i < 6; ++i) {
			unsigned pos = (unsigned)snprintf(line, sizeof(line), "MAINT %s=", labels[i]);
			const unsigned bytes = i == 2 || i == 3 ? 48 : 32;
			assert(pos + 2 * bytes <= 119);
			for (unsigned j = 0; j < bytes; ++j)
				memcpy(line + pos + 2 * j, values[i], 2);
			line[pos + 2 * bytes] = 0;
			assert(strcmp(row[2 + i].text, line) == 0);
			const unsigned col = (unsigned)strlen(line) - 1;
			bool ink = false;
			const unsigned y0 = (ENUMA_MAINT_FIRST + 2 + i) * 28;
			for (unsigned y = y0; y < y0 + 28; ++y) {
				pixels[y][7] = pixels[y][8 + 119 * 12] = 0xabcdef;
				panel_raster(&fb, y, &page, &original);
				assert(pixels[y][7] == 0xabcdef && pixels[y][8 + 119 * 12] == 0xabcdef);
				for (unsigned x = 8 + col * 12; x < 8 + (col + 1) * 12; ++x)
					ink |= pixels[y][x] != 0;
			}
			assert(ink);
		}
		for (unsigned i = 0; i < ENUMA_MAINT_COUNT; ++i)
			assert(!strstr(row[i].text, "RAW_SERIAL_SENTINEL"));
	}
	enuma_maint_visible_window(false, enuma_maint_request_refresh, wait_ms);
	assert(steps == 0);
	enuma_maint_visible_window(true, enuma_maint_request_refresh, wait_ms);
	assert(steps == 2);
	puts("MAINT fixed rows, full raster, failure states and bounded hold: OK");
}
