/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "bb-trace.h"

/* Only the previously empty logical main rows 37 and 38 are written. */
static __attribute__((always_inline)) inline void
panel_bb_reports(struct panel_page *page)
{
	struct enuma_bb_view view;
	char text[PANEL_COLS];
	char sequence[ENUMA_BB_SLOTS * 3 + 1];
	enuma_bb_read(&view);
	snprintf(text, sizeof(text), "BB2: in=%u out=%u | BB6: in=%u out=%u",
	    (unsigned int)(view.count[0] != 0), (unsigned int)(view.count[1] != 0),
	    (unsigned int)(view.count[2] != 0), (unsigned int)(view.count[3] != 0));
	panel_line(&page->main[37], text, PANEL_WHITE, 0);
	unsigned int used = 0;
	for (unsigned int i = 0; i < view.n; ++i) {
		unsigned int low = view.event[i].code & 0xffu;
		if (used)
			sequence[used++] = ' ';
		sequence[used++] = 'D';
		sequence[used++] = (char)((low & 15u) < 10 ? '0' + (low & 15u) :
		    'A' + (low & 15u) - 10);
	}
	if (!used)
		sequence[used++] = '-';
	sequence[used] = '\0';
	snprintf(text, sizeof(text), "BB seq(first16): %s", sequence);
	panel_line(&page->main[38], text, PANEL_WHITE, 0);
}
