/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "media-state.h"

/* Early full-screen page only. Use the existing panel line/raster lifecycle. */
static __attribute__((noinline)) void
enuma_media_panel_sample(struct panel_page *page)
{
	char text[PANEL_COLS];
	unsigned mode = 0;
	const bool requested = PE_parse_boot_argn("enuma-media-id", &mode, sizeof(mode)) && mode != 0;
	enuma_media_format(&enuma_media_id_state, requested, text, sizeof(text));
	panel_line(&page->main[42], text, PANEL_WHITE, 0);
}
