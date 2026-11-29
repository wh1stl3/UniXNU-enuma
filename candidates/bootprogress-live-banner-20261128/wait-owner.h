/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_WAIT_OWNER_H
#define ENUMA_WAIT_OWNER_H
enum enuma_owner_status {
	OWNER_UNRESOLVABLE, OWNER_RESOLVED, OWNER_NON_OWNER, OWNER_CHANGED
};

static inline unsigned
enuma_owner_opcode(unsigned opcode)
{
	/* d8b80295 sys_ulock.c wait switch and sys/ulock.h:84–89.
	 * Only private unfair lock (2) is a supported owner lookup. */
	switch (opcode) {
	case 2: return OWNER_RESOLVED; /* eligible; no owner resolved yet */
	case 1: case 3: case 5: case 6: return OWNER_NON_OWNER;
	default: return OWNER_UNRESOLVABLE;
	}
}
#endif
