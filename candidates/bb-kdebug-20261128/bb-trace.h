/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_BB_TRACE_H
#define ENUMA_BB_TRACE_H

#include <stdint.h>

enum { ENUMA_BB_CODES = 4, ENUMA_BB_SLOTS = 16 };

struct enuma_bb_event {
	uint64_t timestamp;
	uint32_t code;
};

struct enuma_bb_view {
	uint64_t first[ENUMA_BB_CODES];
	uint64_t count[ENUMA_BB_CODES];
	unsigned int n;
	struct enuma_bb_event event[ENUMA_BB_SLOTS];
};

/* Differences are 0, 1, 12, 13: bit 0 is free, bits 2/3 must agree,
 * and all other bits must be zero. Unsigned wrap is intentional. */
static inline int
enuma_bb_match(uint32_t code)
{
	uint32_t diff = code - UINT32_C(0x2b8a00d1);
	return ((diff & ~UINT32_C(13)) | ((diff ^ (diff >> 1)) & 4u)) == 0;
}

void enuma_bb_read(struct enuma_bb_view *);

#endif
