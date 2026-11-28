/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "once-report.h"

/* The pinned panel leaves main[33..36] empty. These readers never collect. */
static __attribute__((always_inline)) inline void
panel_once_reports(struct panel_page *page)
{
	char text[PANEL_COLS];
	struct enuma_ustack_view stack;
	struct enuma_sr_view sr;
	unsigned int hid;

	if (!enuma_once_ustack_read(&stack)) {
		panel_line(&page->main[30], "USTACK: not observed", PANEL_GREY, 0);
	} else {
		const char *pc_note = stack.pc_valid ? "" : " (pc unavailable)";
		if (!stack.n)
			snprintf(text, sizeof(text), "USTACK: n=0 pc=%016llx (attempt returned)%s",
			    (unsigned long long)stack.pc, pc_note);
		else
			snprintf(text, sizeof(text), "USTACK: n=%u pc=%016llx%s",
			    stack.n, (unsigned long long)stack.pc, pc_note);
		panel_line(&page->main[30], text, PANEL_WHITE, 0);
		for (unsigned int first = 0; first < stack.n; first += 3) {
			size_t used = (size_t)snprintf(text, sizeof(text), "USTACK[%02u]:", first);
			for (unsigned int i = first; i < stack.n && i < first + 3; ++i) {
				uint64_t address = (uint64_t)stack.frame[i];
				text[used++] = ' ';
				for (int shift = 60; shift >= 0; shift -= 4) {
					unsigned int digit = (unsigned int)((address >> shift) & 15u);
					text[used++] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
				}
			}
			text[used] = '\0';
			panel_line(&page->main[33 + first / 3], text, PANEL_WHITE, 0);
		}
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
