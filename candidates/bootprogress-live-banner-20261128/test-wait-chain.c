/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "wait-chain.h"

struct read_context {
	uint64_t frame[2];
	struct enuma_wait_id *identity;
};

static int
reader(void *arg, uint64_t addr, void *out, unsigned size)
{
	struct read_context *ctx = arg;
	assert(size == 16);
	if (addr != 0x3000)
		return 1;
	memcpy(out, ctx->frame, size);
	if (ctx->identity)
		++ctx->identity->task_id; /* exec while the user copy is in flight */
	return 0;
}

static void
test_identity(void)
{
	struct enuma_wait_hop h = {0};
	struct enuma_wait_id live = {42, 100};
	unsigned scans = 0;
	/* The filter had seen SpringBoard. Only its PID survived to the callout. */
	if (enuma_wait_bind(&h, live, "SpringBoard", "other-program"))
		++scans;
	assert(!scans && h.status == WAIT_CHANGED);

	h.expected = live;
	const struct enuma_wait_id one_read = live;
	++live.task_id;
	assert(enuma_wait_bind(&h, one_read, NULL, "peer"));
	assert(enuma_wait_same(h.observed, one_read) && !enuma_wait_same(h.observed, live));
	assert(!enuma_wait_revalidate(&h, live, 1)); /* stale before any stack read */
	assert(h.status == WAIT_CHANGED && !h.main.entry.pc);
	assert(!enuma_wait_bind(&h, live, NULL, "peer")); /* mismatched expected */

	h.expected = live;
	assert(enuma_wait_bind(&h, live, NULL, "peer"));
	assert(enuma_wait_revalidate(&h, live, 1));
	h.status = WAIT_SAMPLED;
	h.peer = (struct enuma_wait_id){77, 999};
	h.main.entry = (struct bt_entry){.pc = 0x4000, .fp = 0x3000};
	h.kernel[0] = UINT64_C(0xfffffff007100000);
	struct read_context ctx = {{0, 0x4004}, &live};
	bt_walk(&h.main.entry, reader, &ctx);
	assert(h.main.entry.frames[0] == 0x4004);
	assert(!enuma_wait_revalidate(&h, live, 1));
	assert(h.status == WAIT_CHANGED && !h.peer.task_id && !h.main.entry.pc &&
	    !h.main.entry.frames[0] && !h.kernel[0]);
	assert(!enuma_wait_revalidate(&h, h.observed, 0)); /* proc exec generation */
}

int
main(void)
{
	struct read_context ctx = {{0x3010, 0x4004}, NULL};
	struct enuma_wait_snapshot snapshot = {0};
	test_identity();
	for (unsigned i = 0; i < ENUMA_WAIT_HOPS; ++i) {
		struct enuma_wait_hop *h = &snapshot.hop[i];
		h->status = WAIT_SAMPLED;
		h->observed = (struct enuma_wait_id){42, 100 + i};
		h->peer = (struct enuma_wait_id){42, 101 + i};
		h->main.entry = (struct bt_entry){.pc = 0x4000, .fp = 0x3000, .peer_code = PEER_OWNER};
		h->state = 1;
		h->event = 0x1234;
		bt_walk(&h->main.entry, reader, &ctx);
		memcpy(h->main.frames, h->main.entry.frames, sizeof(h->main.entry.frames));
		assert(!enuma_wait_same(h->observed, h->peer)); /* reused PID */
		char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS] = {{0}};
		enuma_wait_format(h, i, rows);
		assert(rows[0][3] == (char)('0' + i) && strstr(rows[1], "state=1") &&
		    strstr(rows[2], "owner (candidate)") && strstr(rows[3], "FPerr=1 4004"));
		h->status = WAIT_CHANGED;
		enuma_wait_format(h, i, rows);
		assert(strstr(rows[1], "state=unavailable") &&
		    strstr(rows[2], "unavailable") && !rows[3][0]);
	}
	assert(enuma_wait_same(snapshot.hop[0].peer, snapshot.hop[1].observed));
	puts("wait-chain rows, filter PID reuse, single-read IDs, exec and user faults: ok");
}
