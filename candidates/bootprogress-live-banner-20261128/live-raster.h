/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_LIVE_RASTER_H
#define ENUMA_LIVE_RASTER_H

enum { LIVE_ROWS = 10, LIVE_COLS = 120 };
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
	g->scale = fb->width >= 800 && fb->height >= 600 ? 2 : 1;
	g->height = LIVE_ROWS * 16 * g->scale;
	if (fb->height < g->height + 16 ||
	    fb->height - g->height - 16 < fb->height / 2)
		return 0;
	g->top = fb->height - g->height - 16;
	g->cols = (fb->width - 8) / (8 * g->scale);
	if (g->cols >= LIVE_COLS)
		g->cols = LIVE_COLS - 1;
	return g->cols != 0;
}

static inline void
enuma_live_raster_row(const struct bp_framebuffer *fb,
    const struct enuma_live_geometry *g, unsigned y, const char *text,
    const unsigned char *font)
{
	if (y >= g->height)
		return;
	unsigned textrow = y / (16 * g->scale), glyphrow = (y / g->scale) % 16;
	unsigned length = (unsigned)strlen(text);
	volatile uint32_t *dst = (volatile uint32_t *)(fb->base +
	    (size_t)(g->top + y) * fb->stride) + 8;
	for (unsigned x = 0; x < g->cols; ++x) {
		unsigned ch = x < length ? (unsigned char)text[x] : ' ';
		if (ch < 32 || ch > 126)
			ch = '?';
		unsigned bits = font[ch * 16 + glyphrow];
		for (unsigned px = 0; px < 8 * g->scale; ++px)
			*dst++ = bits & (1u << (px / g->scale)) ?
			    (textrow == 0 ? 0x00ffffff : 0x00e5e7eb) :
			    (textrow == 0 ? 0x00203b58 : 0x000d1117);
	}
}

#endif
