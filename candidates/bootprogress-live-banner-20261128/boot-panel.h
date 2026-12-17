/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_BOOT_PANEL_H
#define ENUMA_BOOT_PANEL_H
#include "Font.h"

#if defined(ENUMA_DIAG_LEVEL) && ENUMA_DIAG_LEVEL == 0
enum { PANEL_COLS = 132, PANEL_ROWS = 90 };
#else
enum { PANEL_COLS = 120, PANEL_ROWS = 48 };
#endif
enum { PANEL_WHITE = 0xffffff, PANEL_GREY = 0xaaaaaa,
	PANEL_CYAN = 0x00ffff, PANEL_YELLOW = 0xffff00 };
struct panel_line {
	char text[PANEL_COLS];
	uint32_t fg, bg;
};
struct panel_page { struct panel_line main[PANEL_ROWS]; };
static const uint64_t font[] = GLYPH_FONT;
#include "sheng-pixels.inc"

static void
panel_line(struct panel_line *line, const char *text, uint32_t fg, uint32_t bg)
{
	snprintf(line->text, sizeof(line->text), "%s", text);
	line->fg = fg;
	line->bg = bg;
}

static unsigned
panel_scale(const struct bp_framebuffer *fb)
{
	return fb->width >= 119 * 12 + 8 && fb->height >= PANEL_ROWS * 28 ? 2 : 1;
}

static void
panel_cells(volatile uint32_t *dst, unsigned gy, unsigned scale, unsigned cols,
    const struct panel_line *line)
{
	const unsigned len = (unsigned)strlen(line->text);
	for (unsigned x = 0; x < cols; ++x, dst += 6 * scale) {
		unsigned c = x < len ? (unsigned char)line->text[x] : ' ';
		if (c < 32 || c > 126)
			c = '?';
		unsigned bits = sheng_pixel_bits(font[c - 32], gy);
		for (unsigned dx = 0; dx < 6; ++dx) {
			uint32_t color = (dx < 5 && (bits & (1u << dx)) ? line->fg : line->bg) & 0xffffff;
			for (unsigned sx = 0; sx < scale; ++sx)
				dst[dx * scale + sx] = color;
		}
	}
}

static int
panel_row_changed(const struct bp_framebuffer *fb, unsigned y,
    const struct panel_page *page, const struct panel_page *old)
{
	unsigned row = y / (14 * panel_scale(fb));
	return row < PANEL_ROWS && (!old ||
	    memcmp(&page->main[row], &old->main[row], sizeof(page->main[row])));
}

static void
panel_raster(const struct bp_framebuffer *fb, unsigned y,
    const struct panel_page *page, const struct panel_page *old __attribute__((unused)))
{
	unsigned scale = panel_scale(fb), gy = (y / scale) % 14;
	unsigned cols = (fb->width - 8) / (6 * scale);
	if (cols >= PANEL_COLS)
		cols = PANEL_COLS - 1;
	panel_cells((volatile uint32_t *)(fb->base + (size_t)y * fb->stride) + 8,
	    gy, scale, cols, &page->main[y / (14 * scale)]);
}
#endif
