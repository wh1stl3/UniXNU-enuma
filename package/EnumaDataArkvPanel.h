// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef ENUMA_DATA_ARKV_PANEL_H
#define ENUMA_DATA_ARKV_PANEL_H

struct enuma_arkv_result {
	char uuid[37];
	char md[65];
	const char *vol;
};

extern const struct enuma_arkv_result *enuma_arkv_sample;

static inline void
enuma_arkv_row(char *row, size_t size)
{
	const struct enuma_arkv_result *sample =
	    __atomic_load_n(&enuma_arkv_sample, __ATOMIC_ACQUIRE);
	if (!sample) {
		snprintf(row, size, "ARKV pending");
		return;
	}
	snprintf(row, size, "ARKV uuid=%s md=%.16s vol=%s",
	    sample->uuid[0] ? sample->uuid : "-",
	    sample->md[0] ? sample->md : "-", sample->vol);
}

#endif
