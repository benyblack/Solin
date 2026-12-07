#include "desktop_font.h"
#include "window.h"
#include <stdint.h>

enum {
    WIDTH = 256, HEIGHT = 240,
    FRAME_SIZE = 96, SCALE = 2, FRAME_X = 32, FRAME_Y = 16,
    FRAME_PERIOD_MS = 50, REPLY_TIMEOUT_MS = 2000,
    REVOLUTION_MS = 4000, PHASES = 3072, QUARTER = PHASES / 4,
    BACKGROUND = 0x122126, INK = 0xd4e7e8,
};

/* Solin's AArch64 userspace is little-endian. SGT1 carries a frame ID and
 * three signed 16.16 NDC positions. SGF1 echoes the ID before its BGRA pixels. */
struct vertex {
    int32_t x, y;
};

struct draw_request {
    char magic[4];
    uint32_t frame_id;
    struct vertex vertices[3];
};

struct draw_reply {
    char magic[4];
    uint32_t frame_id;
};

static unsigned frame[FRAME_SIZE * FRAME_SIZE];

static int sine(unsigned phase)
{
    static const int samples[] = {
        0, 4411, 8779, 13063, 17221, 21213, 25001, 28548, 31820,
        34785, 37416, 39686, 41575, 43062, 44135, 44783, 45000,
    };
    enum { STEP = QUARTER / 16 };
    phase %= PHASES;
    bool negative = phase >= 2 * QUARTER;
    unsigned position = phase % (2 * QUARTER);
    if (position > QUARTER)
        position = 2 * QUARTER - position;
    unsigned index = position / STEP;
    int value = samples[index];
    if (index < 16)
        value += (samples[index + 1] - value) * (int)(position % STEP) / STEP;
    return negative ? -value : value;
}

static void rotate(struct draw_request *request, unsigned long elapsed)
{
    unsigned phase = (elapsed % REVOLUTION_MS) * PHASES / REVOLUTION_MS;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned angle = phase + i * (PHASES / 3);
        request->vertices[i].x = sine(angle);
        request->vertices[i].y = sine(angle + QUARTER);
    }
}

static void draw_status(unsigned *pixels, const char *status)
{
    for (unsigned y = 216; y < HEIGHT; ++y)
        for (unsigned x = 0; x < WIDTH; ++x)
            pixels[y * WIDTH + x] = BACKGROUND;

    unsigned x = 12;
    while (*status) {
        const unsigned char *glyph = desktop_font[*status++ - ' '];
        for (unsigned y = 0; y < GLYPH_HEIGHT; ++y)
            for (unsigned col = 0; col < GLYPH_WIDTH; ++col)
                if (glyph[y] & (1u << (GLYPH_WIDTH - 1 - col)))
                    pixels[(222 + y) * WIDTH + x + col] = INK;
        x += GLYPH_WIDTH + 1;
    }
}

static void draw_frame(unsigned *pixels)
{
    for (unsigned y = 0; y < SCALE * FRAME_SIZE; ++y)
        for (unsigned x = 0; x < SCALE * FRAME_SIZE; ++x)
            pixels[(FRAME_Y + y) * WIDTH + FRAME_X + x] =
                frame[(y / SCALE) * FRAME_SIZE + x / SCALE] & 0x00ffffff;
}

static bool window_active(unsigned window, bool wait)
{
    solin_gui_event_t event;
    long result;
    while ((result = window_event_read(window, &event, wait)) > 0) {
        if (event.type == SOLIN_WINDOW_CLOSE ||
            (event.type == SOLIN_GUI_KEY && event.key == SOLIN_GUI_ESCAPE &&
             event.value == SOLIN_GUI_PRESS))
            return false;
    }
    return result == 0;
}

static long open_renderer(void)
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
    /* Native connect can wait for TCP. Complete it before opening the window. */
    if (connect(fd, &renderer) == 0 && fd_nonblock(fd, 1) == 0)
        return fd;
    fd_close(fd);
    return -1;
}

enum transfer_result { COMPLETE, DISCONNECTED, CLOSED };

static enum transfer_result transfer(int fd, unsigned window, bool send,
                                     void *data, unsigned bytes, unsigned long deadline)
{
    unsigned char *p = data;
    while (bytes) {
        if (!window_active(window, false))
            return CLOSED;
        if (system_uptime_ms() >= deadline)
            return DISCONNECTED;
        long n = send ? fd_write(fd, p, bytes) : fd_read(fd, p, bytes);
        if (n == SOLIN_FD_WOULD_BLOCK) {
            process_delay(2);
            continue;
        }
        if (n <= 0)
            return DISCONNECTED;
        p += n;
        bytes -= n;
    }
    return COMPLETE;
}

static enum transfer_result render(int fd, unsigned window, struct draw_request *request,
                                   unsigned long deadline)
{
    enum transfer_result result = transfer(fd, window, true, request, sizeof(*request), deadline);
    if (result != COMPLETE)
        return result;

    struct draw_reply reply;
    result = transfer(fd, window, false, &reply, sizeof(reply), deadline);
    if (result != COMPLETE)
        return result;
    if (reply.magic[0] != 'S' || reply.magic[1] != 'G' || reply.magic[2] != 'F' ||
        reply.magic[3] != '1' || reply.frame_id != request->frame_id)
        return DISCONNECTED;
    return transfer(fd, window, false, frame, sizeof(frame), deadline);
}

int main(void)
{
    unsigned *pixels = user_alloc(WIDTH * HEIGHT * sizeof(*pixels));
    if (!pixels)
        return 1;
    long fd = open_renderer();
    long window = window_open(WIDTH, HEIGHT, "Triangle");
    if (window < 0) {
        if (fd >= 0)
            fd_close(fd);
        return 1;
    }

    for (unsigned i = 0; i < WIDTH * HEIGHT; ++i)
        pixels[i] = BACKGROUND;
    draw_status(pixels, fd >= 0 ? "Waiting for host renderer" : "Host renderer unavailable");
    bool active = window_present(window, 0, 0, WIDTH, HEIGHT, pixels, WIDTH, true) >= 0;
    struct draw_request request = {.magic = "SGT1"};
    unsigned long started = system_uptime_ms();
    while (active && fd >= 0) {
        unsigned long now = system_uptime_ms();
        rotate(&request, now - started);
        ++request.frame_id;
        enum transfer_result result = render(fd, window, &request, now + REPLY_TIMEOUT_MS);
        if (result == CLOSED)
            break;
        if (result == DISCONNECTED) {
            fd_close(fd);
            fd = -1;
            draw_status(pixels, "Host renderer disconnected");
            active = window_present(window, 0, 0, WIDTH, HEIGHT, pixels, WIDTH, true) >= 0;
            break;
        }

        if (request.frame_id == 1)
            draw_status(pixels, "Host-rendered triangle  |  Esc closes");
        draw_frame(pixels);
        active = window_present(window, 0, 0, WIDTH, HEIGHT, pixels, WIDTH, true) >= 0;
        while (active && system_uptime_ms() < now + FRAME_PERIOD_MS) {
            active = window_active(window, false);
            process_delay(4);
        }
    }
    if (fd >= 0)
        fd_close(fd);
    else if (active)
        window_active(window, true);
    window_close(window);
    return 0;
}
