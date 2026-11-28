/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_LIVE_RASTER_H
#define ENUMA_LIVE_RASTER_H

enum { LIVE_DIAG_ROWS = 10, LIVE_ROWS = LIVE_DIAG_ROWS + 12, LIVE_COLS = 120 };
struct enuma_live_geometry {
	unsigned scale, cols, top, height;
};

/* Constrain the rectangle to the lower half and to the validated visible
 * framebuffer; no pitch padding or bytes after the mapping may be touched. */
static inline int
enuma_live_geometry(const struct bp_framebuffer *fb, struct enuma_live_geometry *g)
{
	if (!bp_framebuffer_valid(fb, 1))
		return 0;
	g->scale = panel_scale(fb);
	g->height = LIVE_ROWS * 14 * g->scale;
	if (fb->height < g->height + 16 ||
	    fb->height - g->height - 16 < fb->height / 2)
		return 0;
	g->top = fb->height - g->height - 16;
	g->cols = (fb->width - 8) / (6 * g->scale);
	if (g->cols >= PANEL_COLS)
		g->cols = PANEL_COLS - 1;
	return g->cols != 0;
}

static inline void
enuma_live_raster_row(const struct bp_framebuffer *fb,
    const struct enuma_live_geometry *g, unsigned y, const char *text)
{
	if (y >= g->height)
		return;
	unsigned textrow = y / (14 * g->scale), glyphrow = (y / g->scale) % 14;
	volatile uint32_t *dst = (volatile uint32_t *)(fb->base +
	    (size_t)(g->top + y) * fb->stride) + 8;
	struct panel_line line;
	size_t n = strlen(text);
	if (n >= sizeof(line.text))
		n = sizeof(line.text) - 1;
	memcpy(line.text, text, n);
	line.text[n] = 0;
	line.fg = textrow == 0 ? 0x00ffffff : 0x00e5e7eb;
	line.bg = textrow == 0 ? 0x00203b58 : 0x000d1117;
	panel_cells(dst, glyphrow, g->scale, g->cols, &line);
}

#endif
