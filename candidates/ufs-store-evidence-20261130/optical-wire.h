/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once

enum {
	OPT_W = 96, OPT_H = 72, OPT_DATA_W = 88,
	OPT_CELL = 16, OPT_WIRE = 704, OPT_PAYLOAD = 664,
	OPT_TICK_MS = 80
};

struct enuma_optical_frame {
	uint8_t wire[OPT_WIRE];
	uint8_t digest[32];
};

static inline uint32_t
enuma_opt_crc(const uint8_t *bytes, unsigned n)
{
	uint32_t crc = 0xffffffffU;
	for (unsigned i = 0; i < n; ++i) {
		crc ^= bytes[i];
		for (unsigned bit = 0; bit < 8; ++bit)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
	}
	return ~crc;
}

static inline void
enuma_opt_put(uint8_t *p, uint32_t n, unsigned width)
{
	for (unsigned i = 0; i < width; ++i)
		p[i] = (uint8_t)(n >> (8 * i));
}

static inline void
enuma_opt_encode(uint8_t *out, const uint8_t *packet, unsigned length, unsigned index)
{
	const unsigned offset = index * OPT_PAYLOAD;
	const unsigned left = length - offset;
	const unsigned useful = left < OPT_PAYLOAD ? left : OPT_PAYLOAD;
	memset(out, 0, OPT_WIRE);
	memcpy(out, "EGO1", 4);
	enuma_opt_put(out + 4, index, 2);
	enuma_opt_put(out + 6, (length + OPT_PAYLOAD - 1) / OPT_PAYLOAD, 2);
	memcpy(out + 8, packet + 96, 16);
	enuma_opt_put(out + 24, length, 4);
	enuma_opt_put(out + 28, useful, 2);
	enuma_opt_put(out + 32, enuma_opt_crc(out, 32), 4);
	memcpy(out + 36, packet + offset, useful);
	enuma_opt_put(out + 700, enuma_opt_crc(out, 700), 4);
}

static inline unsigned
enuma_opt_white(const uint8_t *wire, unsigned x, unsigned y)
{
	if (x < 2 || y < 2 || x >= OPT_W - 2 || y >= OPT_H - 2)
		return 1;
	if (x == 2 || y == 2 || x == OPT_W - 3 || y == OPT_H - 3)
		return 0;
	if (y == 3)
		return x % 3 != 0;
	if (y == OPT_H - 4)
		return x % 5 < 2;
	if (x == 3)
		return y % 4 < 2;
	if (x == OPT_W - 4)
		return y % 7 < 3;
	const unsigned bit = (y - 4) * OPT_DATA_W + x - 4;
	return ((wire[bit / 8] >> (7 - bit % 8)) ^ (x + y)) & 1;
}
