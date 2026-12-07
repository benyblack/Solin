#ifndef SOLIN_USER_GRAPHICS_H
#define SOLIN_USER_GRAPHICS_H

#include "api.h"
#include "window.h"
#include <stdbool.h>
#include <stdint.h>

enum {
    GRAPHICS_BGRA = 1, GRAPHICS_RGBA, GRAPHICS_YUV420, GRAPHICS_YUV420_FULL, GRAPHICS_XRGB,
    GRAPHICS_MAX_SIDE = 4096, GRAPHICS_MAX_LAYERS = 64, GRAPHICS_NATIVE = 0x10000,
};

struct graphics_layer {
    uint32_t texture;
    int32_t x, y;
    uint32_t width, height, opacity; /* 0 is transparent, 255 is opaque. */
};

struct graphics_compositor_layer {
    struct graphics_layer layer;
    struct solin_window_gpu_surface surface; /* Zero source selects a local texture. */
};

_Static_assert(sizeof(struct graphics_compositor_layer) == 56, "SGX1 compositor layer");

/* SGX1 requests and SGR1 replies are little endian. Requests carry a payload
 * length followed by six arguments, and replies echo the request ID.
 * Packed RGB readback is BGRA, top to bottom. YUV planes are Y, Cb, Cr.
 * After an I/O failure, close the connection and recreate its textures.
 */
enum {
    GRAPHICS_UPLOAD = 1, GRAPHICS_DRAW, GRAPHICS_DELETE, GRAPHICS_CREATE, GRAPHICS_UPDATE,
    GRAPHICS_WINDOW_PROBE, GRAPHICS_WINDOW_DRAW, GRAPHICS_WINDOW_COMPOSE, GRAPHICS_WINDOW_FORGET,
    GRAPHICS_REQUEST = 0x31584753, GRAPHICS_REPLY = 0x31524753,
};

struct graphics_request {
    uint32_t magic, operation, id, bytes;
    uint32_t width, height, format_or_layers, flags, x, y;
};

struct graphics_reply {
    uint32_t magic, id, bytes, status, gpu_ns;
};

static inline int graphics_open_tcp(void)
{
    const unsigned char gui_mac[] = {0x52, 0x54, 0x00, 0x53, 0x15, 0x01};
    struct solin_ipv4_config interface;
    if (solin_ipv4_status(&interface) < 0 || !interface.configured)
        return -1;
    for (unsigned i = 0; i < sizeof(gui_mac); ++i)
        if (interface.mac[i] != gui_mac[i])
            return -1;
    const struct solin_sockaddr_in renderer = {SOLIN_AF_INET, 8041, 0x0a000204};
    long fd = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP);
    if (fd < 0)
        return -1;
    if (connect(fd, &renderer) == 0)
        return fd;
    fd_close(fd);
    return -1;
}

static inline int graphics_open(void)
{
    return gpu_stream(0, 0, 0) == 0 ? GRAPHICS_NATIVE : -1;
}

static inline int graphics_open_compositor(void)
{
    return gpu_stream(4, 0, 0) == 0 ? GRAPHICS_NATIVE : -1;
}

static inline void graphics_close(int fd)
{
    if (fd == GRAPHICS_NATIVE)
        gpu_stream(3, 0, 0);
    else if (fd >= 0)
        fd_close(fd);
}

static inline bool graphics_size(unsigned width, unsigned height)
{
    return width && height && width <= GRAPHICS_MAX_SIDE && height <= GRAPHICS_MAX_SIDE;
}

static inline bool graphics_rgb(unsigned format)
{
    return format == GRAPHICS_BGRA || format == GRAPHICS_RGBA || format == GRAPHICS_XRGB;
}

static inline int graphics_transfer(int fd, void *data, unsigned bytes, bool writing)
{
    unsigned char *p = data;
    unsigned long deadline = 0;
    while (bytes) {
        long n;
        if (fd == GRAPHICS_NATIVE)
            n = gpu_stream(writing ? 1 : 2, p, bytes);
        else
            n = writing ? fd_write(fd, p, bytes) : fd_read(fd, p, bytes);
        if (n == SOLIN_FD_WOULD_BLOCK) {
            unsigned long now = system_uptime_ms();
            if (!deadline)
                deadline = now + 3000;
            if (now >= deadline)
                return -1;
            process_delay(1);
            continue;
        }
        if (n <= 0)
            return -1;
        deadline = 0;
        p += n;
        bytes -= n;
    }
    return 0;
}

static inline int graphics_write(int fd, const void *data, unsigned bytes)
{
    return graphics_transfer(fd, (void *)data, bytes, true);
}

static inline int graphics_read(int fd, void *data, unsigned bytes)
{
    return graphics_transfer(fd, data, bytes, false);
}

static inline int graphics_receive(int fd, uint32_t id, unsigned bytes, uint32_t *gpu_ns)
{
    struct graphics_reply reply;
    if (graphics_read(fd, &reply, sizeof(reply)) < 0 || reply.magic != GRAPHICS_REPLY ||
        reply.id != id || reply.status || reply.bytes != bytes)
        return -1;
    if (gpu_ns)
        *gpu_ns = reply.gpu_ns;
    return 0;
}

static inline int graphics_write_rows(int fd, const void *pixels, unsigned row_bytes,
                                      unsigned stride, unsigned rows)
{
    if (row_bytes == stride)
        return graphics_write(fd, pixels, row_bytes * rows);
    const unsigned char *source = pixels;
    unsigned char packed[8192];
    unsigned rows_per_chunk = sizeof(packed) / row_bytes;
    if (!rows_per_chunk)
        rows_per_chunk = 1;
    while (rows) {
        unsigned count = rows < rows_per_chunk ? rows : rows_per_chunk;
        if (count == 1) {
            if (graphics_write(fd, source, row_bytes) < 0)
                return -1;
        } else {
            for (unsigned y = 0; y < count; ++y)
                for (unsigned x = 0; x < row_bytes; ++x)
                    packed[y * row_bytes + x] = source[y * stride + x];
            if (graphics_write(fd, packed, count * row_bytes) < 0)
                return -1;
        }
        source += count * stride;
        rows -= count;
    }
    return 0;
}

static inline int graphics_upload_rows(int fd, uint32_t texture, uint32_t format,
                                       uint32_t width, uint32_t height, const void *pixels,
                                       unsigned stride)
{
    if (!graphics_rgb(format) || !graphics_size(width, height) || !pixels || stride < width * 4)
        return -1;
    unsigned bytes = width * height * 4;
    struct graphics_request request = {
        GRAPHICS_REQUEST, GRAPHICS_UPLOAD, texture, bytes, width, height, format, 0, 0, 0
    };
    if (graphics_write(fd, &request, sizeof(request)) < 0 ||
        graphics_write_rows(fd, pixels, width * 4, stride, height) < 0)
        return -1;
    return graphics_receive(fd, texture, 0, 0);
}

static inline int graphics_upload(int fd, uint32_t texture, uint32_t format,
                                  uint32_t width, uint32_t height, const void *pixels)
{
    return graphics_upload_rows(fd, texture, format, width, height, pixels, width * 4);
}

static inline int graphics_upload_420(int fd, uint32_t texture, uint32_t format,
                                      uint32_t width, uint32_t height, const void *y,
                                      unsigned y_stride, const void *cb, unsigned cb_stride,
                                      const void *cr, unsigned cr_stride)
{
    unsigned cw = (width + 1) / 2, ch = (height + 1) / 2;
    if ((format != GRAPHICS_YUV420 && format != GRAPHICS_YUV420_FULL) ||
        !graphics_size(width, height) || !y || !cb || !cr ||
        y_stride < width || cb_stride < cw || cr_stride < cw)
        return -1;
    struct graphics_request request = {
        GRAPHICS_REQUEST, GRAPHICS_UPLOAD, texture, width * height + 2 * cw * ch,
        width, height, format, 0, 0, 0
    };
    if (graphics_write(fd, &request, sizeof(request)) < 0 ||
        graphics_write_rows(fd, y, width, y_stride, height) < 0 ||
        graphics_write_rows(fd, cb, cw, cb_stride, ch) < 0 ||
        graphics_write_rows(fd, cr, cw, cr_stride, ch) < 0)
        return -1;
    return graphics_receive(fd, texture, 0, 0);
}

/* Initialize the full extent with graphics_update before drawing a new texture. */
static inline int graphics_create(int fd, uint32_t texture, uint32_t format,
                                  uint32_t width, uint32_t height)
{
    if (!graphics_rgb(format) || !graphics_size(width, height))
        return -1;
    struct graphics_request request = {
        GRAPHICS_REQUEST, GRAPHICS_CREATE, texture, 0, width, height, format, 0, 0, 0
    };
    if (graphics_write(fd, &request, sizeof(request)) < 0)
        return -1;
    return graphics_receive(fd, texture, 0, 0);
}

static inline int graphics_update(int fd, uint32_t texture, uint32_t format, uint32_t x, uint32_t y,
                                  uint32_t width, uint32_t height, const void *pixels, unsigned stride)
{
    if (!graphics_rgb(format) || !graphics_size(width, height) || !pixels ||
        stride < width * 4 || x >= GRAPHICS_MAX_SIDE || y >= GRAPHICS_MAX_SIDE)
        return -1;
    struct graphics_request request = {
        GRAPHICS_REQUEST, GRAPHICS_UPDATE, texture, width * height * 4,
        width, height, format, 0, x, y
    };
    if (graphics_write(fd, &request, sizeof(request)) < 0 ||
        graphics_write_rows(fd, pixels, width * 4, stride, height) < 0)
        return -1;
    return graphics_receive(fd, texture, 0, 0);
}

static inline int graphics_delete(int fd, uint32_t texture)
{
    struct graphics_request request = {
        GRAPHICS_REQUEST, GRAPHICS_DELETE, texture, 0, 0, 0, 0, 0, 0, 0
    };
    if (graphics_write(fd, &request, sizeof(request)) < 0)
        return -1;
    return graphics_receive(fd, texture, 0, 0);
}

static inline bool graphics_window_available(unsigned window)
{
    return window_call(SOLIN_WINDOW_GPU_AVAILABLE, window, 0, 0) == 1;
}

static inline bool graphics_window_probe(int fd)
{
    const struct graphics_request request = {.magic = GRAPHICS_REQUEST,
                                              .operation = GRAPHICS_WINDOW_PROBE};
    return graphics_write(fd, &request, sizeof(request)) == 0 && graphics_receive(fd, 0, 0, 0) == 0;
}

/* Render and atomically publish one full, opaque window frame. Source textures
 * remain local, and the published output is immutable until retired by Metal.
 */
static inline int graphics_present_window_rect(int fd, unsigned window, uint32_t frame_id,
                                               uint32_t width, uint32_t height,
                                               const struct graphics_layer *layers, uint32_t count,
                                               struct solin_window_rect damage, uint32_t *gpu_ns)
{
    if (fd != GRAPHICS_NATIVE || !graphics_window_available(window) ||
        !graphics_size(width, height) || count > GRAPHICS_MAX_LAYERS || (count && !layers))
        return -1;
    unsigned bytes = count * sizeof(*layers);
    struct graphics_request request = {
        GRAPHICS_REQUEST, GRAPHICS_WINDOW_DRAW, frame_id, bytes, width, height, count, 0, window, 0
    };
    struct solin_window_gpu_present present = {{.width = width, .height = height}, damage};
    unsigned *capability = present.image.capability;
    if (graphics_write(fd, &request, sizeof(request)) < 0 ||
        graphics_write(fd, layers, bytes) < 0 ||
        graphics_receive(fd, frame_id, sizeof(present.image.capability), gpu_ns) < 0 ||
        graphics_read(fd, capability, sizeof(present.image.capability)) < 0)
        return -1;
    return window_call(SOLIN_WINDOW_GPU_PUBLISH, window, (unsigned long)&present, 0);
}

static inline int graphics_present_window(int fd, unsigned window, uint32_t frame_id,
                                          uint32_t width, uint32_t height,
                                          const struct graphics_layer *layers, uint32_t count,
                                          uint32_t *gpu_ns)
{
    struct solin_window_rect damage = {0, 0, width, height};
    return graphics_present_window_rect(fd, window, frame_id, width, height, layers, count,
                                        damage, gpu_ns);
}

/* Called after closing a GPU window when its stream is shared with other windows. */
static inline void graphics_forget_window(int fd, unsigned window)
{
    const struct graphics_request request = {.magic = GRAPHICS_REQUEST,
                                             .operation = GRAPHICS_WINDOW_FORGET, .x = window};
    if (fd == GRAPHICS_NATIVE && graphics_write(fd, &request, sizeof(request)) == 0)
        graphics_receive(fd, 0, 0, 0);
}

static inline int graphics_draw(int fd, uint32_t frame_id, uint32_t width, uint32_t height,
                                const struct graphics_layer *layers, uint32_t count,
                                bool readback, uint32_t *gpu_ns)
{
    if (!graphics_size(width, height) || count > GRAPHICS_MAX_LAYERS || (count && !layers))
        return -1;
    unsigned bytes = count * sizeof(*layers);
    struct graphics_request request = {
        GRAPHICS_REQUEST, GRAPHICS_DRAW, frame_id, bytes, width, height, count, readback, 0, 0
    };
    if (graphics_write(fd, &request, sizeof(request)) < 0 ||
        graphics_write(fd, layers, bytes) < 0)
        return -1;
    return graphics_receive(fd, frame_id, readback ? width * height * 4 : 0, gpu_ns);
}

static inline int graphics_render_rows(int fd, uint32_t frame_id, uint32_t width, uint32_t height,
                                       const struct graphics_layer *layers, uint32_t count,
                                       void *bgra, unsigned stride, uint32_t *gpu_ns)
{
    if (bgra && stride < width * 4)
        return -1;
    if (graphics_draw(fd, frame_id, width, height, layers, count, bgra != 0, gpu_ns) < 0)
        return -1;
    if (!bgra)
        return 0;
    if (stride == width * 4)
        return graphics_read(fd, bgra, stride * height);
    unsigned char *row = bgra;
    for (unsigned y = 0; y < height; ++y) {
        if (graphics_read(fd, row, width * 4) < 0)
            return -1;
        row += stride;
    }
    return 0;
}

static inline int graphics_render(int fd, uint32_t frame_id, uint32_t width, uint32_t height,
                                  const struct graphics_layer *layers, uint32_t count,
                                  void *bgra, uint32_t *gpu_ns)
{
    return graphics_render_rows(fd, frame_id, width, height, layers, count, bgra, width * 4, gpu_ns);
}

static inline int graphics_read_chunks(int fd, uint32_t width, uint32_t height,
                                      void *buffer, unsigned rows_per_chunk,
                                      int (*consume)(void *context, unsigned y, unsigned rows,
                                                     const void *bgra),
                                      void *context)
{
    int result = 0;
    for (unsigned y = 0; y < height;) {
        unsigned rows = height - y < rows_per_chunk ? height - y : rows_per_chunk;
        if (graphics_read(fd, buffer, rows * width * 4) < 0)
            return -1;
        if (result == 0)
            result = consume(context, y, rows, buffer);
        y += rows;
    }
    return result;
}

static inline int graphics_render_chunks(int fd, uint32_t frame_id, uint32_t width, uint32_t height,
                                        const struct graphics_layer *layers, uint32_t count,
                                        void *buffer, unsigned rows_per_chunk,
                                        int (*consume)(void *context, unsigned y, unsigned rows,
                                                       const void *bgra),
                                        void *context, uint32_t *gpu_ns)
{
    if (!buffer || !rows_per_chunk || !consume ||
        graphics_draw(fd, frame_id, width, height, layers, count, true, gpu_ns) < 0)
        return -1;
    return graphics_read_chunks(fd, width, height, buffer, rows_per_chunk, consume, context);
}

/* A positive result identifies the one-based index of an expired surface.
 * The stream stays synchronized, so the compositor can refresh and retry.
 */
static inline int graphics_composite_chunks(int fd, uint32_t frame_id, unsigned x, unsigned y,
                                           uint32_t width, uint32_t height,
                                           const struct graphics_compositor_layer *layers,
                                           uint32_t count, void *buffer, unsigned rows_per_chunk,
                                           int (*consume)(void *context, unsigned y, unsigned rows,
                                                          const void *bgra),
                                           void *context)
{
    if (!graphics_size(width, height) || count > GRAPHICS_MAX_LAYERS || (count && !layers) ||
        !buffer || !rows_per_chunk || !consume)
        return -1;
    unsigned bytes = count * sizeof(*layers);
    struct graphics_request request = {
        GRAPHICS_REQUEST, GRAPHICS_WINDOW_COMPOSE, frame_id, bytes, width, height, count, 0, x, y,
    };
    struct graphics_reply reply;
    if (graphics_write(fd, &request, sizeof(request)) < 0 ||
        graphics_write(fd, layers, bytes) < 0 ||
        graphics_read(fd, &reply, sizeof(reply)) < 0 ||
        reply.magic != GRAPHICS_REPLY || reply.id != frame_id)
        return -1;
    if (reply.status)
        return !reply.bytes && reply.status <= count && layers[reply.status - 1].surface.source
            ? (int)reply.status : -1;
    if (reply.bytes != width * height * 4)
        return -1;
    int result = graphics_read_chunks(fd, width, height, buffer, rows_per_chunk, consume, context);
    return result ? -1 : 0;
}

#endif
