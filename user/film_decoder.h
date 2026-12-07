#ifndef SOLIN_FILM_DECODER_H
#define SOLIN_FILM_DECODER_H

#include <stdbool.h>
#include "api.h"
#include "film_abi.h"

struct film_packet {
    unsigned type, width, height, frames;
    unsigned long time_ms, duration_ms;
    const void *data;
};

struct film_decoder {
    long child;
    int fd;
    struct film_record record;
    unsigned header_read;
    bool ended;
    uint32_t *payload;
};

static inline void film_close(struct film_decoder *film)
{
    if (!film->child)
        return;
    fd_close(film->fd);
    if (!film->ended)
        process_kill(film->child);
    int status;
    process_wait(film->child, &status, 0);
    film->child = 0;
}

static inline bool film_open(struct film_decoder *film, const char *path, unsigned long seek_ms)
{
    film_close(film);
    if (!film->payload)
        film->payload = user_alloc(FILM_MAX_WIDTH * FILM_MAX_HEIGHT * FILM_PIXEL_BYTES);
    if (!film->payload)
        return false;
    char digits[24];
    unsigned index = sizeof(digits) - 1;
    digits[index] = '\0';
    do {
        digits[--index] = '0' + seek_ms % 10;
        seek_ms /= 10;
    } while (seek_ms);
    const char *argv[] = {"/bin/film-decode", path, digits + index};
    int pipe[2];
    if (fd_pipe(pipe) < 0)
        return false;
    struct solin_spawn_options options = {
        .input_fd = -1, .output_fd = pipe[1], .error_fd = 2,
        .flags = SOLIN_SPAWN_SAME_GROUP,
    };
    film->child = process_spawn(argv[0], sizeof(argv) / sizeof(*argv), argv, &options);
    fd_close(pipe[1]);
    if (film->child <= 0) {
        film->child = 0;
        fd_close(pipe[0]);
        return false;
    }
    film->fd = pipe[0];
    film->ended = false;
    film->header_read = 0;
    if (fd_nonblock(film->fd, 1) < 0) {
        film_close(film);
        return false;
    }
    return true;
}

/* Return 1 for a packet, 0 at clean end, -1 on failure, or -2 if still waiting.
   The payload is aligned and lives until the next call or close. */
static inline int film_read(struct film_decoder *film, struct film_packet *packet)
{
    if (!film->child)
        return -1;
    if (film->ended)
        return 0;
    struct film_record *r = &film->record;
    while (film->header_read < sizeof(*r)) {
        long n = fd_read(film->fd, (char *)r + film->header_read, sizeof(*r) - film->header_read);
        if (n <= 0)
            return n == SOLIN_FD_WOULD_BLOCK ? -2 : -1;
        film->header_read += n;
    }
    if (r->magic != FILM_MAGIC)
        return -1;
    switch (r->type) {
    case FILM_INFO:
    case FILM_END:
        if (r->bytes || r->width || r->height || r->frames)
            return -1;
        break;
    case FILM_VIDEO:
        if (!r->width || r->width > FILM_MAX_WIDTH || !r->height || r->height > FILM_MAX_HEIGHT ||
            r->bytes != r->width * r->height * FILM_PIXEL_BYTES || r->frames)
            return -1;
        break;
    case FILM_AUDIO:
        if (!r->frames || r->frames > FILM_AUDIO_FRAMES || r->width || r->height ||
            r->bytes != r->frames * FILM_CHANNELS * FILM_SAMPLE_BYTES)
            return -1;
        break;
    default:
        return -1;
    }
    /* The decoder writes the header only after preparing the complete
       payload. Drain it now so a full pipe does not wait on the UI timer. */
    if (r->bytes) {
        if (fd_nonblock(film->fd, 0) < 0)
            return -1;
        unsigned received = 0;
        while (received < r->bytes) {
            long n = fd_read(film->fd, (char *)film->payload + received, r->bytes - received);
            if (n <= 0)
                return -1;
            received += n;
        }
        if (fd_nonblock(film->fd, 1) < 0)
            return -1;
    }
    film->header_read = 0;
    film->ended = r->type == FILM_END;
    if (film->ended)
        return 0;
    *packet = (struct film_packet){
        .type = r->type, .width = r->width, .height = r->height, .frames = r->frames,
        .time_ms = r->time_ms, .duration_ms = r->type == FILM_INFO ? r->time_ms : 0,
        .data = film->payload,
    };
    return 1;
}

#endif
