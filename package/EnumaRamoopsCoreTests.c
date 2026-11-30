// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "EnumaRamoopsCore.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
	assert(enuma_ramoops_window_safe(0xc0000000, 0x20000000));
	assert(enuma_ramoops_window_safe(0x80000000, 0x30000000));
	assert(enuma_ramoops_window_safe(0xb0400000, 1));
	assert(!enuma_ramoops_window_safe(0xafffffff, 2));
	assert(!enuma_ramoops_window_safe(0xb03fffff, 2));
	assert(!enuma_ramoops_window_safe(UINT64_MAX - 1, 2));
	assert(!enuma_ramoops_window_safe(0, 0));

	uint8_t *zone = calloc(1, (size_t)ENUMA_RAMOOPS_RESERVE);
	assert(zone);
	uint32_t *header = (uint32_t *)(void *)zone;
	bool truncated = false;
	assert(!enuma_ramoops_append(zone, (const uint8_t *)"X", 1, &truncated));
	assert(header[0] == 0 && header[1] == 0 && header[2] == 0);
	header[0] = ENUMA_RAMOOPS_SIGNATURE;
	assert(memcmp(zone, "DBGC", 4) == 0);
	header[1] = 3;
	header[2] = 3;
	memcpy(zone + ENUMA_RAMOOPS_HEADER, "UEF", 3);
	memset(zone + ENUMA_RAMOOPS_CONSOLE, 0xa5, ENUMA_RAMOOPS_CONSOLE);
	assert(enuma_ramoops_append(zone, (const uint8_t *)"IX", 2, &truncated));
	assert(header[1] == 5 && header[2] == 5 && !truncated);
	assert(memcmp(zone + ENUMA_RAMOOPS_HEADER, "UEFIX", 5) == 0);
	header[1] = ENUMA_RAMOOPS_DATA - 1;
	header[2] = ENUMA_RAMOOPS_DATA - 1;
	assert(enuma_ramoops_append(zone, (const uint8_t *)"AB", 2, &truncated));
	assert(truncated && header[2] == ENUMA_RAMOOPS_DATA);
	assert(zone[ENUMA_RAMOOPS_HEADER + ENUMA_RAMOOPS_DATA - 1] == '\n');
	assert(memcmp(zone + ENUMA_RAMOOPS_HEADER,
	    "[ENURAMOOPS: ring truncated]\nAB",
	    sizeof("[ENURAMOOPS: ring truncated]\nAB") - 1) == 0);
	assert(enuma_ramoops_append(zone, (const uint8_t *)"C", 1, &truncated));
	assert(zone[ENUMA_RAMOOPS_HEADER + header[1] - 1] == 'C');
	assert(zone[ENUMA_RAMOOPS_CONSOLE] == 0xa5);
	assert(zone[ENUMA_RAMOOPS_RESERVE - 1] == 0xa5);
	uint32_t start = header[1];
	assert(!enuma_ramoops_append(zone, (const uint8_t *)"X",
	    ENUMA_RAMOOPS_MAX_APPEND + 1, &truncated));
	assert(header[1] == start && header[2] == ENUMA_RAMOOPS_DATA);
	free(zone);
	return 0;
}
