/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>

enum { PC_PENDING, PC_FAIL, PC_MISSING, PC_OK };
struct enuma_pc_result {
	uint64_t count;
	unsigned read, written;
};
extern struct enuma_pc_result enuma_pc_report;

static inline int
enuma_pc_parse(const char *text, unsigned size, uint64_t *count)
{
	uint64_t n = 0;
	if (size < 2 || text[size - 1] != '\n') return 0;
	for (unsigned i = 0; i < size - 1; ++i) {
		unsigned digit = (unsigned)(text[i] - '0');
		if (digit > 9 || n > (UINT64_MAX - digit) / 10) return 0;
		n = n * 10 + digit;
	}
	*count = n;
	return 1;
}

#ifdef ENUMA_DS_RENDER
static inline void
enuma_pc_row(char *row, unsigned size)
{
	static const char *const reads[] = {"fail", "fail", "missing", "ok"};
	unsigned read = __atomic_load_n(&enuma_pc_report.read, __ATOMIC_ACQUIRE);
	if (read == PC_PENDING) {
		snprintf(row, size, "PC pending");
		return;
	}
	snprintf(row, size, "PC n=%llu rd=%s wr=%s",
	    (unsigned long long)enuma_pc_report.count, reads[read],
	    enuma_pc_report.written ? "ok" : "fail");
}
#endif
