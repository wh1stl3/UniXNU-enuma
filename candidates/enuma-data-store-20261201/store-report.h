/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
extern uint32_t enuma_ds_report;
extern uint64_t enuma_ds_open_pages;
extern uint32_t enuma_ds_present;
#ifdef __cplusplus
}
#endif

enum {
	DS_MODE = 0, DS_STARTED = 2, DS_BOUND = 3, DS_OVERLAY = 4,
	DS_WRITE = 7, DS_REASON = 9, DS_READ = 13
};
enum { DS_NONE, DS_KEPT, DS_RESUMED, DS_RESET, DS_BAD };
enum { DS_NA, DS_BUSY, DS_OK, DS_FAIL };
enum {
	DS_CLEAR, DS_NOT_READY, DS_OFF, DS_CRC, DS_RANGE, DS_GEOMETRY,
	DS_CAPACITY, DS_OWNER, DS_MANIFEST, DS_UNSUPPORTED, DS_IO, DS_FMT, DS_ALLOC
};

static inline void
enuma_ds_set(uint32_t mask, uint32_t bits)
{
	uint32_t old = __atomic_load_n(&enuma_ds_report, __ATOMIC_RELAXED);
	while (!__atomic_compare_exchange_n(&enuma_ds_report, &old,
	    (old & ~mask) | bits, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
}

static inline void
enuma_ds_begin(unsigned mode)
{
	enuma_ds_set(7u, (1u << DS_STARTED) | (mode << DS_MODE));
}

static inline void
enuma_ds_reason(unsigned reason)
{
	enuma_ds_set(15u << DS_REASON, reason << DS_REASON);
}

static inline void
enuma_ds_overlay(unsigned overlay, unsigned reason)
{
	enuma_ds_set((7u << DS_OVERLAY) | (15u << DS_REASON),
	    (overlay << DS_OVERLAY) | (reason << DS_REASON));
}

static inline void
enuma_ds_pages(uint32_t present)
{
	__atomic_store_n(&enuma_ds_present, present, __ATOMIC_RELAXED);
}

static inline void
enuma_ds_open(unsigned overlay, uint32_t generation, uint32_t present)
{
	__atomic_store_n(&enuma_ds_open_pages, ((uint64_t)generation << 32) | present,
	    __ATOMIC_RELAXED);
	enuma_ds_pages(present);
	enuma_ds_overlay(overlay, DS_CLEAR);
}

static inline bool
enuma_ds_write_begin(void)
{
	uint32_t old = __atomic_load_n(&enuma_ds_report, __ATOMIC_RELAXED);
	while (!(old & (3u << DS_WRITE))) {
		if (__atomic_compare_exchange_n(&enuma_ds_report, &old,
		    old | (DS_BUSY << DS_WRITE), false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
			return true;
	}
	return false;
}

#ifdef ENUMA_DS_RENDER
static inline void
enuma_ds_row(char *row, unsigned size)
{
	static const char *const overlay[] = {"none", "kept", "resumed", "reset", "bad"};
	static const char *const write[] = {"na", "na", "ok", "fail"};
	static const char *const reason[] = {"NONE", "NOT_READY", "OFF", "CRC", "RANGE",
		"GEOMETRY", "CAPACITY", "OWNER", "MANIFEST", "UNSUPPORTED", "IO", "FMT", "ALLOC"};
	const uint32_t state = __atomic_load_n(&enuma_ds_report, __ATOMIC_ACQUIRE);
	if (!(state & (1u << DS_STARTED))) {
		snprintf(row, size, "DS pending");
		return;
	}
	const unsigned ovl = (state >> DS_OVERLAY) & 7u;
	const int n = snprintf(row, size, "DS mode=%u bound=%u ovl=%s wr=%s rsn=%s",
	    (state >> DS_MODE) & 3u, (state >> DS_BOUND) & 1u, overlay[ovl],
	    write[(state >> DS_WRITE) & 3u], reason[(state >> DS_REASON) & 15u]);
	if ((ovl == DS_RESET || ovl == DS_RESUMED) && n >= 0 && (unsigned)n < size) {
		const uint64_t opened = __atomic_load_n(&enuma_ds_open_pages, __ATOMIC_RELAXED);
		const uint32_t present = __atomic_load_n(&enuma_ds_present, __ATOMIC_RELAXED);
		snprintf(row + n, size - (unsigned)n, " gen=%u pg=%u/%u rd=%s",
		    (uint32_t)(opened >> 32), (uint32_t)opened, present,
		    state & (1u << DS_READ) ? "ok" : "na");
	}
}
#endif
