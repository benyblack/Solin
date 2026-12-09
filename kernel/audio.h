#ifndef SOLIN_KERNEL_AUDIO_H
#define SOLIN_KERNEL_AUDIO_H

#include <stdint.h>

void audio_init(void);
long audio_status(unsigned pid);
long audio_write(unsigned pid, const int16_t *samples, unsigned frames, uint64_t presentation_ms);
long audio_reset(unsigned pid);

#endif
