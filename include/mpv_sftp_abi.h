#ifndef SOLIN_MPV_SFTP_ABI_H
#define SOLIN_MPV_SFTP_ABI_H

#include <stdint.h>

enum { SOLIN_MPV_SFTP_CHUNK = 64 * 1024 };

/* The worker sends a file size, then answers each request with a signed byte
   count followed by that many bytes. Zero is EOF and a negative result is I/O. */
struct solin_mpv_sftp_read {
    uint64_t offset;
    uint32_t size;
    uint32_t reserved;
};

#endif
