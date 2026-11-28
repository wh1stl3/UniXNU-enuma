/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "once-report.h"

/* main[30..32] were empty in the pinned panel. These readers never collect. */
static __attribute__((always_inline)) inline void
panel_once_reports(struct panel_page *page)
{
	char text[PANEL_COLS];
	struct enuma_ustack_view stack;
	struct enuma_sr_view sr;
	unsigned int hid;

	if (!enuma_once_ustack_read(&stack)) {
		panel_line(&page->main[30], "USTACK: not observed", PANEL_GREY, 0);
	} else if (!stack.n) {
		panel_line(&page->main[30], "USTACK: n=0 (attempt returned)", PANEL_WHITE, 0);
	} else {
		size_t used = (size_t)snprintf(text, sizeof(text), "USTACK: n=%u", stack.n);
		for (unsigned int i = 0; i < stack.n; ++i) {
			/* Each low-32-bit address takes nine columns plus the final NUL. */
			if (sizeof(text) - used < 10) {
				text[used++] = ' ';
				text[used++] = '.';
				text[used++] = '.';
				text[used++] = '.';
				text[used] = '\0';
				break;
			}
			unsigned int address = (unsigned int)stack.frame[i];
			text[used++] = ' ';
			for (int shift = 28; shift >= 0; shift -= 4) {
				unsigned int digit = (address >> shift) & 15u;
				text[used++] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
			}
			text[used] = '\0';
		}
		panel_line(&page->main[30], text, PANEL_WHITE, 0);
	}

	if (!enuma_once_sr_read(&sr)) {
		panel_line(&page->main[31], "SR: not observed", PANEL_GREY, 0);
	} else {
		snprintf(text, sizeof(text), "SR: ret=%d first=%u", sr.ret, sr.first);
		panel_line(&page->main[31], text, PANEL_WHITE, 0);
	}

	if (!enuma_once_hid_read(&hid)) {
		panel_line(&page->main[32], "HID: not observed", PANEL_GREY, 0);
	} else {
		snprintf(text, sizeof(text), "HID: props=%u", hid);
		panel_line(&page->main[32], text, PANEL_WHITE, 0);
	}
}
