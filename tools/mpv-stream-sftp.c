/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <errno.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common/msg.h"
#include "misc/thread_tools.h"
#include "solin_mpv_sftp_abi.h"
#include "stream/stream.h"

struct sftp_stream {
    int64_t size;
};

static bool read_reply(stream_t *stream, void *memory, size_t remaining)
{
    char *bytes = memory;
    while (remaining) {
        struct pollfd fds[] = {
            {.fd = STDIN_FILENO, .events = POLLIN},
            {.fd = mp_cancel_get_fd(stream->cancel), .events = POLLIN},
        };
        int ready = poll(fds, 2, -1);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0 || fds[1].revents || !(fds[0].revents & POLLIN))
            return false;
        ssize_t count = read(STDIN_FILENO, bytes, remaining);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        bytes += count;
        remaining -= count;
    }
    return true;
}

static int fill_buffer(stream_t *stream, void *buffer, int max_len)
{
    struct sftp_stream *remote = stream->priv;
    if (stream->pos >= remote->size)
        return 0;
    struct solin_mpv_sftp_read request = {
        .offset = stream->pos,
        .size = max_len < SOLIN_MPV_SFTP_CHUNK ? max_len : SOLIN_MPV_SFTP_CHUNK,
    };
    int32_t count;
    if (write(STDOUT_FILENO, &request, sizeof(request)) == sizeof(request) &&
        read_reply(stream, &count, sizeof(count)) &&
        count >= 0 && (uint32_t)count <= request.size &&
        read_reply(stream, buffer, count))
        return count;
    if (!mp_cancel_test(stream->cancel))
        MP_ERR(stream, "Reading the SFTP movie failed.\n");
    return -1;
}

static int seek(stream_t *stream, int64_t offset)
{
    struct sftp_stream *remote = stream->priv;
    return 0 <= offset && offset <= remote->size;
}

static int64_t get_size(stream_t *stream)
{
    struct sftp_stream *remote = stream->priv;
    return remote->size;
}

static void close_stream(stream_t *stream)
{
    (void)stream;
    close(STDOUT_FILENO);
    close(STDIN_FILENO);
}

static int open_stream(stream_t *stream)
{
    struct stat input, output;
    if (stream->stream_origin != STREAM_ORIGIN_DIRECT || strcmp(stream->path, "media") ||
        fstat(STDIN_FILENO, &input) || !S_ISFIFO(input.st_mode) ||
        fstat(STDOUT_FILENO, &output) || !S_ISFIFO(output.st_mode))
        return STREAM_UNSAFE;
    uint64_t size;
    if (!read_reply(stream, &size, sizeof(size)) || !size || size > INT64_MAX)
        return STREAM_ERROR;
    struct sftp_stream *remote = talloc_ptrtype(stream, remote);
    remote->size = (int64_t)size;
    stream->priv = remote;
    stream->seekable = true;
    stream->streaming = true;
    stream->is_network = true;
    stream->stream_origin = STREAM_ORIGIN_NET;
    stream->access_references = false;
    stream->fill_buffer = fill_buffer;
    stream->seek = seek;
    stream->get_size = get_size;
    stream->close = close_stream;
    return STREAM_OK;
}

const stream_info_t stream_info_solin_sftp = {
    .name = "Solin SFTP",
    .open = open_stream,
    .protocols = (const char *const[]){"solin-sftp", NULL},
};
