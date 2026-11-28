/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "wait-chain.h"

static int
reader(void *arg, uint64_t addr, void *out, unsigned size)
{
	assert(size == 16);
	if (addr != 0x3000)
		return 1;
	memcpy(out, arg, size);
	return 0;
}

int
main(void)
{
	const uint64_t frame[] = { 0x3010, 0x4004 };
	struct enuma_wait_snapshot snapshot = {0};
	for (unsigned i = 0; i < ENUMA_WAIT_HOPS; ++i) {
		struct enuma_wait_hop *h = &snapshot.hop[i];
		h->status = WAIT_SAMPLED;
		h->id = (struct enuma_wait_id){42, 100 + i};
		h->peer = (struct enuma_wait_id){42, 101 + i};
		h->main.entry = (struct bt_entry){.pc = 0x4000, .fp = 0x3000, .peer_code = PEER_OWNER};
		h->state = 1;
		h->event = 0x1234;
		bt_walk(&h->main.entry, reader, (void *)frame);
		memcpy(h->main.frames, h->main.entry.frames, sizeof(h->main.entry.frames));
		assert(!enuma_wait_same(h->id, h->peer)); /* reused PID */
		char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS] = {{0}};
		enuma_wait_format(h, i, rows);
		assert(rows[0][3] == (char)('0' + i) && strstr(rows[1], "state=1") &&
		    strstr(rows[2], "owner (candidate)") && strstr(rows[3], "FPerr=1 4004"));
		h->status = WAIT_CHANGED;
		enuma_wait_format(h, i, rows);
		assert(strstr(rows[1], "state=unavailable") &&
		    strstr(rows[2], "unavailable") && !rows[3][0]);
	}
	assert(enuma_wait_same(snapshot.hop[0].peer, snapshot.hop[1].id));
	puts("wait-chain rows, reused PID and faulted frames: ok");
}
