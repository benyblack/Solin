#ifndef SOLIN_USER_AUDIO_H
#define SOLIN_USER_AUDIO_H

#include "audio_abi.h"
#include <stdint.h>

long solin_audio_call(unsigned operation, const int16_t *samples, unsigned frames,
                      unsigned long presentation_ms);

/* Interleaved S16LE PCM at SOLIN_AUDIO_RATE. The first writer owns the stream
 * until reset or exit. Returns accepted frames, zero to retry, or a file error.
 */
static inline long audio_write(const int16_t *samples, unsigned frames)
{
    return solin_audio_call(SOLIN_AUDIO_WRITE, samples, frames, 0);
}

/* Target the first sample at an absolute system_uptime_ms() on the media clock. */
static inline long audio_write_at(const int16_t *samples, unsigned frames,
                                  unsigned long presentation_ms)
{
    return solin_audio_call(SOLIN_AUDIO_WRITE_AT, samples, frames, presentation_ms);
}

/* Release the stream and discard queued browser audio. */
static inline long audio_reset(void)
{
    return solin_audio_call(SOLIN_AUDIO_RESET, 0, 0, 0);
}

#endif
