#ifndef SOLIN_FILM_ABI_H
#define SOLIN_FILM_ABI_H

#include <stdint.h>

#define FILM_MAGIC 0x4d4c4946u
#define FILM_MAX_WIDTH 320
#define FILM_MAX_HEIGHT 240
#define FILM_AUDIO_FRAMES 1152
#define FILM_SAMPLE_RATE 48000
#define FILM_CHANNELS 2
#define FILM_PIXEL_BYTES 4
#define FILM_SAMPLE_BYTES 2

enum film_packet_type {
    FILM_INFO = 1,
    FILM_VIDEO,
    FILM_AUDIO,
    FILM_END,
};

/* AArch64 little-endian pipe records. A VIDEO is XRGB8888 and AUDIO is S16LE.
   INFO carries total duration in time_ms. END is mandatory at a clean EOF. */
struct film_record {
    uint32_t magic, type, bytes, width, height, frames;
    uint64_t time_ms;
};

_Static_assert(sizeof(struct film_record) == 32, "film record ABI");

#endif
