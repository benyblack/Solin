/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef SOLIN_MPV_VIDEO_ABI_H
#define SOLIN_MPV_VIDEO_ABI_H

#include <stdint.h>

/* Private little-endian ARM64 connection over the HVF guest network. */
enum {
    SOLIN_VIDEO_PORT = 8052,
    SOLIN_VIDEO_MAGIC = 0x32564453,
    SOLIN_VIDEO_MAX_HEADER = 1024 * 1024,
    SOLIN_VIDEO_MAX_PACKET = 16 * 1024 * 1024,
    /* Bound the cost of transferring and drawing frames in the guest. */
    SOLIN_VIDEO_MAX_WIDTH = 640,
    SOLIN_VIDEO_MAX_HEIGHT = 480,
    SOLIN_VIDEO_PACKET = 1,
    SOLIN_VIDEO_PULL,
    SOLIN_VIDEO_DRAIN,
    SOLIN_VIDEO_FLUSH,
    SOLIN_VIDEO_AGAIN = 0,
    SOLIN_VIDEO_FRAME = 1,
    SOLIN_VIDEO_EOF = 2,
    SOLIN_VIDEO_ERROR = -1,
    SOLIN_VIDEO_RAW = 0,
    SOLIN_VIDEO_ZLIB = 1,
};

struct solin_video_open {
    uint32_t magic, width, height, header_size;
    int32_t time_base_num, time_base_den;
};

struct solin_video_request {
    uint32_t operation, size, keyframe, reserved;
    int64_t pts, dts, duration;
};

/* The payload contains tightly packed Y, U, and V planes, optionally compressed. */
struct solin_video_reply {
    int32_t result;
    uint32_t consumed, width, height, depth, size;
    int64_t pts, duration;
    int32_t sar_num, sar_den, range, matrix, primaries, transfer, chroma, encoding;
};

_Static_assert(sizeof(struct solin_video_open) == 24, "video open protocol");
_Static_assert(sizeof(struct solin_video_request) == 40, "video request protocol");
_Static_assert(sizeof(struct solin_video_reply) == 72, "video reply protocol");

#endif
