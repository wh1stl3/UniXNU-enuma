/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "optical-wire.h"

extern unsigned enuma_maint_optical_slot;
extern bool enuma_maint_optical_frame(unsigned slot, struct enuma_optical_frame *);

enum { OPT_TEXT_H = 56, OPT_HEIGHT = OPT_TEXT_H + OPT_H * OPT_CELL, OPT_WIDTH = OPT_W * OPT_CELL };

static void
enuma_optical_receipt(const struct enuma_optical_frame *f, struct panel_line lines[2])
{
	enuma_maint_hex(&lines[0], "packet-run", f->wire + 8, 16);
	const unsigned len = f->wire[24] | (unsigned)f->wire[25] << 8 | (unsigned)f->wire[26] << 16;
	const unsigned used = (unsigned)strlen(lines[0].text);
	snprintf(lines[0].text + used, sizeof(lines[0].text) - used, " bytes=%u", len);
	enuma_maint_hex(&lines[1], "packet-sha256", f->digest, sizeof(f->digest));
}

static void
enuma_optical_row(const struct bp_framebuffer *fb, unsigned y, unsigned top,
    unsigned slot, unsigned old_slot, const struct enuma_optical_frame *f,
    const struct enuma_optical_frame *old, const struct panel_line lines[2])
{
	const unsigned dy = y - top;
	volatile uint32_t *dst = (volatile uint32_t *)(fb->base + (size_t)y * fb->stride) +
	    (fb->width - OPT_WIDTH) / 2;
	if (dy < OPT_TEXT_H && slot) {
		if (!old_slot)
			panel_cells(dst, (dy / 2) % 14, 2, OPT_WIDTH / 12, &lines[dy / 28]);
		return;
	}
	for (unsigned x = 0; x < OPT_W; ++x, dst += OPT_CELL) {
		const unsigned white = slot && enuma_opt_white(f->wire, x, (dy - OPT_TEXT_H) / OPT_CELL);
		if (slot && old_slot && white == enuma_opt_white(old->wire, x, (dy - OPT_TEXT_H) / OPT_CELL))
			continue;
		const uint32_t color = white ? 0xffffffU : 0;
		for (unsigned dx = 0; dx < OPT_CELL; ++dx)
			dst[dx] = color;
	}
}
