#include "graphics.h"
#include "stream.h"
#include "window.h"
#include "desktop_font.h"
#include <string.h>

enum {
    TEXTURE_SIDE = 64, CELL = 8, CHUNK_ROWS = 32, SAMPLES = 5,
    WIDTH = 320, HEIGHT = 240, LIGHT = 0xffe5b744u, DARK = 0xff245075u,
};

struct output {
    unsigned width, height, window;
};

static uint32_t color(unsigned x, unsigned y)
{
    return ((x / CELL + y / CELL) & 1) ? DARK : LIGHT;
}

static uint32_t displayed_color(unsigned x, unsigned y, const struct output *output)
{
    return color((2 * x + 1) * TEXTURE_SIDE / (2 * output->width),
                 (2 * y + 1) * TEXTURE_SIDE / (2 * output->height));
}

static int verify_rows(void *context, unsigned y, unsigned rows, const void *pixels)
{
    const struct output *output = context;
    const uint32_t *raster = pixels;
    unsigned right = output->width - 1;
    for (unsigned row = 0; row < rows; ++row) {
        const uint32_t *line = raster + row * output->width;
        if (line[0] != displayed_color(0, y + row, output) ||
            line[right] != displayed_color(right, y + row, output))
            return -1;
    }
    return 0;
}

static int present_rows(void *context, unsigned y, unsigned rows, const void *pixels)
{
    const struct output *output = context;
    unsigned *rgb = (unsigned *)pixels;
    for (unsigned i = 0; i < rows * output->width; ++i)
        rgb[i] &= 0x00ffffff;
    return window_present(output->window, 0, y, output->width, rows, rgb,
                          output->width, y + rows == output->height) < 0 ? -1 : 0;
}

static int render(int fd, uint32_t id, struct output *output, void *pixels, uint32_t *gpu_ns)
{
    struct graphics_layer layer = {1, 0, 0, output->width, output->height, 255};
    return graphics_render_chunks(fd, id, output->width, output->height, &layer, 1,
                                  pixels, CHUNK_ROWS, verify_rows, output, gpu_ns);
}

static void number(unsigned long value)
{
    char digits[24];
    print(format_unsigned(digits + sizeof(digits) - 1, value));
}

enum {
    ANIMATION_WIDTH = 650, ANIMATION_HEIGHT = 448, ANIMATION_BAND = 32,
    ANIMATION_PERIOD = 33, ANIMATION_LENGTH = 180, MARKER_WIDTH = 36,
};

static void numbered_marker(uint32_t *raster, unsigned row, unsigned frame)
{
    unsigned left = ANIMATION_WIDTH - MARKER_WIDTH;
    for (unsigned x = left; x < ANIMATION_WIDTH; ++x)
        raster[x] = 0xc30000u | (frame & 0xffffu);
    unsigned glyph_row = row % 32;
    if (glyph_row < 4 || glyph_row >= 18)
        return;
    const unsigned divisors[] = {100, 10, 1};
    for (unsigned i = 0; i < sizeof(divisors) / sizeof(*divisors); ++i) {
        unsigned digit = frame / divisors[i] % 10;
        unsigned bits = desktop_font['0' - ' ' + digit][(glyph_row - 4) / 2];
        for (unsigned x = 0; x < GLYPH_WIDTH; ++x)
            if (bits & (1u << (GLYPH_WIDTH - 1 - x))) {
                unsigned col = left + 4 + i * 10 + x;
                raster[col] = 0xffffffu;
            }
    }
}

static int animation_frame(unsigned window, uint32_t *pixels, unsigned frame)
{
    for (unsigned y = 0; y < ANIMATION_HEIGHT; y += ANIMATION_BAND) {
        for (unsigned row = 0; row < ANIMATION_BAND; ++row) {
            uint32_t *raster = pixels + row * ANIMATION_WIDTH;
            for (unsigned x = 0; x < ANIMATION_WIDTH; ++x)
                raster[x] = ((x / 32 + (y + row) / 32 + frame) & 1) ?
                            0xe5b744u : 0x245075u;
            numbered_marker(raster, y + row, frame);
        }
        bool last = y + ANIMATION_BAND == ANIMATION_HEIGHT;
        if (window_present(window, 0, y, ANIMATION_WIDTH, ANIMATION_BAND,
                           pixels, ANIMATION_WIDTH, last) < 0)
            return -1;
        /* Let input and unrelated damage exercise reads during an open batch. */
        if (y + ANIMATION_BAND == ANIMATION_HEIGHT / 2)
            process_delay(3);
    }
    return 0;
}

static int animate(void)
{
    uint32_t *pixels = user_alloc(ANIMATION_WIDTH * ANIMATION_BAND * sizeof(*pixels));
    if (!pixels)
        return 1;
    long window = window_open(ANIMATION_WIDTH, ANIMATION_HEIGHT, "Numbered Checkerboard");
    if (window < 0)
        return 1;
    unsigned long deadline = system_uptime_ms();
    unsigned long total_ms = 0, max_ms = 0;
    unsigned frames = 0, missed = 0;
    int result = 0;
    while (frames + missed < ANIMATION_LENGTH) {
        solin_gui_event_t event;
        bool closing = false;
        while (window_event_read(window, &event, false) > 0) {
            if (event.type == SOLIN_WINDOW_CLOSE ||
                (event.type == SOLIN_GUI_KEY && event.key == SOLIN_GUI_ESCAPE)) {
                closing = true;
                break;
            }
        }
        if (closing)
            break;
        unsigned long now = system_uptime_ms();
        if (now < deadline) {
            process_delay(deadline - now);
            now = system_uptime_ms();
        }
        unsigned skipped = (now - deadline) / ANIMATION_PERIOD;
        if (skipped > ANIMATION_LENGTH - frames - missed)
            skipped = ANIMATION_LENGTH - frames - missed;
        missed += skipped;
        deadline += skipped * ANIMATION_PERIOD;
        if (frames + missed == ANIMATION_LENGTH)
            break;
        if (animation_frame(window, pixels, frames + missed + 1) < 0) {
            result = 1;
            break;
        }
        unsigned long elapsed = system_uptime_ms() - now;
        total_ms += elapsed;
        if (elapsed > max_ms)
            max_ms = elapsed;
        ++frames;
        deadline += ANIMATION_PERIOD;
    }
    window_close(window);
    print("checker animation period_ms=");
    number(ANIMATION_PERIOD);
    print(" submitted=");
    number(frames);
    print(" missed=");
    number(missed);
    print(" submit_total_ms=");
    number(total_ms);
    print(" submit_max_ms=");
    number(max_ms);
    print("\n");
    return result;
}

static int benchmark(int fd, void *pixels)
{
    struct output sizes[] = {{320, 240, 0}, {640, 480, 0}, {1024, 768, 0}};
    uint32_t id = 100;
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        struct output *output = &sizes[i];
        if (render(fd, ++id, output, pixels, 0) < 0)
            return -1;
        for (unsigned sample = 0; sample < SAMPLES; ++sample) {
            uint32_t gpu_ns = 0;
            unsigned long start = system_uptime_ms();
            if (render(fd, ++id, output, pixels, &gpu_ns) < 0)
                return -1;
            unsigned long elapsed = system_uptime_ms() - start;
            print(fd == GRAPHICS_NATIVE ? "checker native " : "checker tcp ");
            number(output->width);
            print("x");
            number(output->height);
            print(" frame=");
            number(id);
            print(" bytes=");
            number(output->width * output->height * 4);
            print(" roundtrip_ms=");
            number(elapsed);
            print(" gpu_ns=");
            number(gpu_ns);
            print("\n");
        }
    }
    return 0;
}

static bool adjust(struct graphics_layer *layer, unsigned key)
{
    enum { MOVE = 16, SCALE_X = 32, SCALE_Y = 24 };
    unsigned x = layer->x, y = layer->y;
    unsigned w = layer->width, h = layer->height;
    if (key == SOLIN_GUI_LEFT && x >= MOVE)
        x -= MOVE;
    else if (key == SOLIN_GUI_RIGHT && x + w + MOVE <= WIDTH)
        x += MOVE;
    else if (key == SOLIN_GUI_UP && y >= MOVE)
        y -= MOVE;
    else if (key == SOLIN_GUI_DOWN && y + h + MOVE <= HEIGHT)
        y += MOVE;
    else if (key == '-' && w > SCALE_X && h > SCALE_Y) {
        w -= SCALE_X;
        h -= SCALE_Y;
    } else if ((key == '+' || key == '=') && w + SCALE_X <= WIDTH && h + SCALE_Y <= HEIGHT) {
        w += SCALE_X;
        h += SCALE_Y;
        if (x + w > WIDTH)
            x = WIDTH - w;
        if (y + h > HEIGHT)
            y = HEIGHT - h;
    } else
        return false;
    layer->x = x;
    layer->y = y;
    layer->width = w;
    layer->height = h;
    return true;
}

static int show(int fd, void *pixels)
{
    long window = window_open(WIDTH, HEIGHT, "Checkerboard");
    if (window < 0)
        return -1;
    struct output output = {WIDTH, HEIGHT, window};
    struct graphics_layer layer = {1, 0, 0, WIDTH, HEIGHT, 255};
    unsigned id = 0;
    int result;
    do {
        result = graphics_render_chunks(fd, ++id, WIDTH, HEIGHT, &layer, 1, pixels,
                                        CHUNK_ROWS, present_rows, &output, 0);
        if (result < 0)
            break;

        solin_gui_event_t event;
        bool redraw = false;
        while (!redraw && window_event_read(window, &event, true) > 0) {
            if (event.type == SOLIN_WINDOW_CLOSE)
                break;
            if (event.type != SOLIN_GUI_KEY || event.value == SOLIN_GUI_RELEASE)
                continue;
            if (event.key == SOLIN_GUI_ESCAPE)
                break;
            redraw = adjust(&layer, event.key);
        }
        if (!redraw)
            break;
    } while (true);
    window_close(window);
    return result;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--animate"))
        return animate();
    bool tcp = argc == 2 && !strcmp(argv[1], "--bench-tcp");
    bool measure = tcp || (argc == 2 && !strcmp(argv[1], "--bench"));
    if (argc != 1 && !measure) {
        print("usage: checker [--animate | --bench | --bench-tcp]\n");
        return 2;
    }
    uint32_t *pixels = user_alloc((measure ? 1024 : WIDTH) * CHUNK_ROWS * sizeof(*pixels));
    if (!pixels)
        return 1;
    for (unsigned y = 0; y < TEXTURE_SIDE; ++y)
        for (unsigned x = 0; x < TEXTURE_SIDE; ++x)
            pixels[y * TEXTURE_SIDE + x] = color(x, y);

    int fd = tcp ? graphics_open_tcp() : graphics_open();
    if (fd < 0) {
        print("checker: host Metal renderer unavailable\n");
        return 1;
    }
    int result = graphics_upload(fd, 1, GRAPHICS_BGRA, TEXTURE_SIDE, TEXTURE_SIDE, pixels);
    if (!result)
        result = measure ? benchmark(fd, pixels) : show(fd, pixels);
    graphics_close(fd);
    if (result < 0)
        print("checker: texture render failed\n");
    return result < 0;
}
