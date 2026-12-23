/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared kernel <-> CoreAudio AudioServerPlugIn ABI for enuma (SM8250-AC).
 *
 * Memory types exposed by EnumaAudioUserClient::clientMemoryForType():
 *   0: control page (EnumaAudioControl, 4096 bytes)
 *   1: stereo S16LE output ring (ENUMA_AUDIO_RING_FRAMES * 2 * 2 bytes = 128 KiB)
 *
 * Sample time t lives at frame (t % ring_frames). Sample time 0 corresponds to
 * host time out_anchor_host; one frame spans (ticks_per_frame_q32 / 2^32) host ticks.
 * Multiple CoreAudio IO contexts additively mix into the output ring, and the kernel
 * pacing thread zeroes each period as it drains it to Q6ASM WRITE_V2. */
#ifndef ENUMA_AUDIO_ABI_H
#define ENUMA_AUDIO_ABI_H

#include <stdint.h>

#define ENUMA_AUDIO_MAGIC          0x454E4155u /* 'ENAU' */
#define ENUMA_AUDIO_VERSION        1u
#define ENUMA_AUDIO_RATE           48000u
#define ENUMA_AUDIO_OUT_CHANNELS   2u
#define ENUMA_AUDIO_PERIOD_FRAMES  480u        /* 10 ms @ 48 kHz */
#define ENUMA_AUDIO_RING_FRAMES    32768u      /* 682.7 ms */
#define ENUMA_AUDIO_LEAD_FRAMES    (ENUMA_AUDIO_PERIOD_FRAMES * 3u) /* 30 ms */
#define ENUMA_AUDIO_CTRL_BYTES     4096u
#define ENUMA_AUDIO_RING_BYTES     (ENUMA_AUDIO_RING_FRAMES * ENUMA_AUDIO_OUT_CHANNELS * sizeof(int16_t))

enum {
    EnumaAudioMemoryControl = 0u,
    EnumaAudioMemoryOutput  = 1u,
};

typedef struct EnumaAudioControl {
    uint32_t magic;
    uint32_t version;
    uint32_t rate;
    uint32_t out_channels;
    uint32_t period_frames;
    uint32_t ring_frames;
    uint32_t lead_frames;
    volatile uint32_t state;
    uint64_t ticks_per_frame_q32;
    volatile uint64_t out_anchor_host;
    volatile uint64_t out_frames;
    volatile uint64_t out_written;
    volatile uint32_t out_seq;
    volatile uint32_t out_late;
} EnumaAudioControl;

#endif /* ENUMA_AUDIO_ABI_H */
