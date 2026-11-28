/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_ONCE_REPORT_H
#define ENUMA_ONCE_REPORT_H

#include <stdint.h>

enum { ENUMA_USTACK_FRAMES = 12 };

struct enuma_ustack_view {
	unsigned int n;
	uint64_t pc;
	unsigned int pc_valid;
	uintptr_t frame[ENUMA_USTACK_FRAMES];
};

struct enuma_sr_view {
	int ret;
	unsigned int first;
};

#ifdef __cplusplus
extern "C" {
#endif
unsigned int enuma_once_ustack_read(struct enuma_ustack_view *);
void enuma_once_sr_publish(int, unsigned int);
unsigned int enuma_once_sr_read(struct enuma_sr_view *);
void enuma_once_hid_publish(unsigned int);
unsigned int enuma_once_hid_read(unsigned int *);
#ifdef __cplusplus
}
#endif

#endif
