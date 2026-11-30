/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "maint-state.h"

static void
enuma_maint_hex(struct panel_line *line, const char *label, const unsigned char *bytes, unsigned count)
{
	static const char digits[] = "0123456789abcdef";
	char hex[97];
	for (unsigned i = 0; i < count; ++i) {
		hex[i * 2] = digits[bytes[i] >> 4];
		hex[i * 2 + 1] = digits[bytes[i] & 15];
	}
	hex[count * 2] = '\0';
	snprintf(line->text, sizeof(line->text), "MAINT %s=%s", label, hex);
	line->fg = PANEL_WHITE;
	line->bg = 0;
}

static __attribute__((noinline)) void
enuma_maint_panel_sample(struct panel_page *page)
{
	unsigned mode = 0;
	if (!PE_parse_boot_argn("enuma-media-id", &mode, sizeof(mode)) || mode == 0)
		return;
	struct panel_line *row = &page->main[ENUMA_MAINT_FIRST];
	const unsigned phase = __atomic_load_n(&enuma_maint_state.phase, __ATOMIC_ACQUIRE);
	const struct enuma_maint_result *r = &enuma_maint_state.result;
	const char *status = phase == MAINT_COMPLETE ? "complete" :
	    phase == MAINT_TIMEOUT ? "timeout" : phase == MAINT_POISON ? "poison" :
	    phase == MAINT_DENIED ? "denied" : "na";
	memset(row, 0, sizeof(*row) * ENUMA_MAINT_COUNT);
	snprintf(row[0].text, sizeof(row[0].text), "MAINT status=%s", status);
	row[0].fg = PANEL_CYAN;
	panel_line(&row[8], "MAINT data-uuid=na (offline from exact seed)", PANEL_WHITE, 0);
	if (phase != MAINT_COMPLETE) {
		panel_line(&row[9], "MAINT acquisition incomplete; missing fields; no grant", PANEL_YELLOW, 0);
		return;
	}
	snprintf(row[1].text, sizeof(row[1].text),
	    "MAINT lun=0 last=%u blocks=%llu block=4096 seed_bytes=%llu seed_logical=%llu",
	    r->last, (unsigned long long)r->last + 1, r->packed_bytes, r->logical_bytes);
	row[1].fg = PANEL_WHITE;
	enuma_maint_hex(&row[2], "gpt", r->gpt, sizeof(r->gpt));
	enuma_maint_hex(&row[3], "shnroot", r->root, sizeof(r->root));
	enuma_maint_hex(&row[4], "os-policy", r->os, sizeof(r->os));
	enuma_maint_hex(&row[5], "sysos-policy", r->systemos, sizeof(r->systemos));
	enuma_maint_hex(&row[6], "seed-packed", r->packed, sizeof(r->packed));
	enuma_maint_hex(&row[7], "seed-logical", r->logical, sizeof(r->logical));
	panel_line(&row[9], "MAINT terminal acquisition-complete; offline validation required; no grant", PANEL_WHITE, 0);
}
