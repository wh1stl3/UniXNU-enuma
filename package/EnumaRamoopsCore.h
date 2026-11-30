// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ENUMA_RAMOOPS_CORE_H
#define ENUMA_RAMOOPS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ENUMA_RAMOOPS_BASE UINT64_C(0xb0000000)
#define ENUMA_RAMOOPS_RESERVE UINT64_C(0x400000)
#define ENUMA_RAMOOPS_CONSOLE 0x200000u
#define ENUMA_RAMOOPS_HEADER 12u
#define ENUMA_RAMOOPS_DATA (ENUMA_RAMOOPS_CONSOLE - ENUMA_RAMOOPS_HEADER)
#define ENUMA_RAMOOPS_SIGNATURE UINT32_C(0x43474244)
#define ENUMA_RAMOOPS_MAX_APPEND 4096u

static inline bool
enuma_ramoops_window_safe(uint64_t base, uint64_t size)
{
	if (!size || size > UINT64_MAX - base)
		return false;
	return base + size <= ENUMA_RAMOOPS_BASE ||
	    base >= ENUMA_RAMOOPS_BASE + ENUMA_RAMOOPS_RESERVE;
}

/* Caller serializes all writers, including panic; invalid headers are untouched. */
static inline bool
enuma_ramoops_append(volatile uint8_t *zone, const uint8_t *bytes,
    size_t count, bool *truncated)
{
	static const uint8_t marker[] = "\n[ENURAMOOPS: ring truncated]\n";
	volatile uint32_t *header = (volatile uint32_t *)(void *)zone;
	uint32_t start = header[1], used = header[2];
	if (header[0] != ENUMA_RAMOOPS_SIGNATURE || start >= ENUMA_RAMOOPS_DATA ||
	    used > ENUMA_RAMOOPS_DATA || count > ENUMA_RAMOOPS_MAX_APPEND)
		return false;
	if (count && !*truncated && count > ENUMA_RAMOOPS_DATA - used) {
		for (size_t i = 0; i < sizeof(marker) - 1; i++) {
			zone[ENUMA_RAMOOPS_HEADER + start] = marker[i];
			start = start + 1 == ENUMA_RAMOOPS_DATA ? 0 : start + 1;
			if (used < ENUMA_RAMOOPS_DATA)
				used++;
		}
		*truncated = true;
	}
	for (size_t i = 0; i < count; i++) {
		zone[ENUMA_RAMOOPS_HEADER + start] = bytes[i];
		start = start + 1 == ENUMA_RAMOOPS_DATA ? 0 : start + 1;
		if (used < ENUMA_RAMOOPS_DATA)
			used++;
	}
	header[1] = start;
	header[2] = used;
	return true;
}

#endif
