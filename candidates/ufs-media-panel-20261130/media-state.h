/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once

/* phase=0 is unpublished. One writer reserves it, fills the payload, and
 * release-publishes the immutable terminal phase. The reader never waits.
 * The reservation also covers repeated argument refusals during matching.
 */
enum enuma_media_phase {
	ENUMA_MEDIA_PENDING, ENUMA_MEDIA_WRITING, ENUMA_MEDIA_COMPLETE,
	ENUMA_MEDIA_DENIED, ENUMA_MEDIA_POISON, ENUMA_MEDIA_TIMEOUT, ENUMA_MEDIA_NA,
};
struct enuma_media_snapshot {
	unsigned phase;
	unsigned short vid, spec;
	unsigned char serial_bytes;
	char sha256[65];
};
#ifdef __cplusplus
extern "C" {
#endif
extern struct enuma_media_snapshot enuma_media_id_state;
#ifdef __cplusplus
}
#endif

static inline void
enuma_media_publish(struct enuma_media_snapshot *s, enum enuma_media_phase phase,
    unsigned short vid, unsigned char serial_bytes, unsigned short spec,
    const unsigned char digest[32])
{
	unsigned expected = ENUMA_MEDIA_PENDING;
	if (!__atomic_compare_exchange_n(&s->phase, &expected, ENUMA_MEDIA_WRITING,
	    false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
		return;
	if (phase == ENUMA_MEDIA_COMPLETE) {
		const char hex[] = "0123456789abcdef";
		s->vid = vid;
		s->serial_bytes = serial_bytes;
		s->spec = spec;
		for (unsigned i = 0; i < 32; ++i) {
			s->sha256[2 * i] = hex[digest[i] >> 4];
			s->sha256[2 * i + 1] = hex[digest[i] & 15];
		}
		s->sha256[64] = '\0';
	}
	__atomic_store_n(&s->phase, (unsigned)phase, __ATOMIC_RELEASE);
}

static inline void
enuma_media_format(const struct enuma_media_snapshot *s, bool requested,
    char *out, size_t size)
{
	const char *status;
	switch (__atomic_load_n(&s->phase, __ATOMIC_ACQUIRE)) {
	case ENUMA_MEDIA_COMPLETE:
		snprintf(out, size, "MEDIA complete vid=%04x sn=%u spec=%04x sha256=%.64s",
		    (unsigned)s->vid, (unsigned)s->serial_bytes, (unsigned)s->spec, s->sha256);
		return;
	case ENUMA_MEDIA_DENIED: status = "denied"; break;
	case ENUMA_MEDIA_POISON: status = "poison"; break;
	case ENUMA_MEDIA_TIMEOUT: status = "timeout"; break;
	case ENUMA_MEDIA_NA: status = "na"; break;
	default: status = requested ? "pending" : "na"; break;
	}
	snprintf(out, size, "MEDIA %s", status);
}
