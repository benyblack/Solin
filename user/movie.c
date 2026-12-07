#include "audio.h"
#include "window.h"
#include "desktop_font.h"
#include "film_decoder.h"
#include "graphics.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    WIDTH = 320, VIDEO_HEIGHT = 240, CONTROLS_HEIGHT = 36,
    HEIGHT = VIDEO_HEIGHT + CONTROLS_HEIGHT,
    SURFACE_BYTES = WIDTH * HEIGHT * sizeof(unsigned),
    INPUT_BYTES = 64 * 1024,
    PLAY_LEFT = 6, PLAY_RIGHT = 70,
    CLOCK_X = 138, CLOCK_Y = VIDEO_HEIGHT + 7, CLOCK_WIDTH = 66,
    CLOCK_REFRESH_MS = 20,
    BACKGROUND = 0x142629, INK = 0xf3f9f8,
    PCM_CAPACITY = 24 * SOLIN_AUDIO_MAX_FRAMES,
    PCM_FRAMES_PER_MS = SOLIN_AUDIO_RATE / 1000,
    MPEG_GPU_PREROLL_MS = 60,
    RGB_CLAMP_OFFSET = 300, RGB_CLAMP_SIZE = 900,
    SEEK_LEFT = 78, SEEK_WIDTH = WIDTH - SEEK_LEFT - 6, SEEK_TOP = VIDEO_HEIGHT + 32,
    SEEK_STEP = 5000,
    FILM_IDLE_LIMIT = 150,
    FILM_PACKET_BATCH = 12,
    FILM_AUDIO_LEAD_MS = 40,
    FULLSCREEN_ROWS = 24,
    MOVIE_TEXTURE = 1, MOVIE_CONTROLS_TEXTURE,
};

static bool decoder_exhausted;

static void *decoder_alloc(size_t bytes)
{
    size_t *block = decoder_exhausted || bytes > SOLIN_HEAP_SIZE - 2 * sizeof(size_t)
        ? NULL : user_alloc(bytes + 2 * sizeof(size_t));
    if (!block) {
        decoder_exhausted = true;
        return NULL;
    }
    block[0] = bytes;
    return block + 2;
}

static void *decoder_realloc(void *old, size_t bytes)
{
    if (!old)
        return decoder_alloc(bytes);
    size_t length = ((size_t *)old)[-2];
    if (length >= bytes)
        return old;
    void *block = decoder_alloc(bytes);
    if (block)
        memcpy(block, old, length);
    return block;
}

/* Solin reclaims the process heap on exit. Replay reuses the same decoder. */
static void decoder_free(void *block) { (void)block; }

#define PLM_NO_STDIO
#define PLM_NO_STDLIB
#define PLM_BUFFER_DEFAULT_SIZE (16 * 1024)
#define PL_MPEG_IMPLEMENTATION
#define PLM_MALLOC decoder_alloc
#define PLM_REALLOC decoder_realloc
#define PLM_FREE decoder_free
#include "movie_pl_mpeg.h"

struct input {
    const char *path;
    int fd;
    bool failed;
};

enum playback_state { LOADING, PLAYING, PAUSED, ENDED, FAILED };

struct movie {
    unsigned window;
    unsigned *pixels;
    int renderer;
    unsigned render_id, display_width, display_height;
    bool fullscreen, resizing, prefetched_frame;
    bool gpu_window, video_uploaded, video_changed, controls_uploaded, controls_dirty;
    enum playback_state state;
    unsigned long started, position, duration, frame_time, frame_period;
    unsigned x, y, width, height;
    unsigned shown, dropped, pending;
    unsigned long controls_tenth;
    const char *error;
    plm_frame_t *frame;
    int16_t pcm[PCM_CAPACITY * SOLIN_AUDIO_CHANNELS];
    unsigned long pcm_position;
    unsigned pcm_head, pcm_frames, pcm_sent, sample_rate, resample_phase;
};

struct film_playback {
    struct film_decoder decoder;
    struct film_packet packet, next_video;
    uint32_t *spare;
    const char *path;
    bool pending, ended, pause_on_frame;
    unsigned long buffered_at;
};

static struct {
    int luma[256], red[256], cb_green[256], cr_green[256], blue[256];
    uint8_t clamp[RGB_CLAMP_SIZE];
} yuv;

static unsigned fullscreen_pixels[SOLIN_DISPLAY_MAX_WIDTH * FULLSCREEN_ROWS];

struct video_rect {
    unsigned x, y, width, height;
};

static const char *const states[] = {"Loading", "Playing", "Paused", "Ended", "Error"};

static void input_load(plm_buffer_t *buffer, void *user)
{
    struct input *source = user;
    if (source->failed || buffer->has_ended)
        return;
    plm_buffer_discard_read_bytes(buffer);
    size_t room = buffer->capacity - buffer->length;
    long count = room ? fd_read(source->fd, buffer->bytes + buffer->length, room) : 0;
    if (count > 0) {
        buffer->length += count;
    } else {
        source->failed = count < 0;
        buffer->has_ended = TRUE;
    }
}

static void input_seek(plm_buffer_t *buffer, size_t offset, void *user)
{
    (void)buffer;
    struct input *source = user;
    /* PL_MPEG only asks this application to rewind to the beginning. */
    fd_close(source->fd);
    source->fd = offset ? -1 : fd_open(source->path, SOLIN_FD_RDONLY);
    source->failed = source->fd < 0;
}

static void fill(struct movie *movie, unsigned x, unsigned y, unsigned width,
                 unsigned height, unsigned color)
{
    for (unsigned row = 0; row < height; ++row)
        for (unsigned column = 0; column < width; ++column)
            movie->pixels[(y + row) * WIDTH + x + column] = color;
}

static void label(struct movie *movie, unsigned x, unsigned y, const char *text, unsigned color)
{
    for (; *text && x + GLYPH_WIDTH <= WIDTH; ++text, x += GLYPH_WIDTH + 1) {
        unsigned c = (unsigned char)*text;
        if (c < ' ' || c >= 127)
            c = '?';
        for (unsigned row = 0; row < GLYPH_HEIGHT; ++row)
            for (unsigned column = 0; column < GLYPH_WIDTH; ++column)
                if (desktop_font[c - ' '][row] & (16u >> column))
                    movie->pixels[(y + row) * WIDTH + x + column] = color;
    }
}

static void number(char *dest, unsigned value, unsigned digits)
{
    while (digits) {
        dest[--digits] = '0' + value % 10;
        value /= 10;
    }
}

static void format_clock(char *field, unsigned long milliseconds)
{
    unsigned long tenths = milliseconds / 100;
    number(field, (tenths / 600) % 60, 2);
    number(field + 3, (tenths / 10) % 60, 2);
    number(field + 6, tenths % 10, 1);
}

static void format_film_clock(char *field, unsigned long milliseconds)
{
    number(field, (milliseconds / 3600000) % 100, 2);
    format_clock(field + 3, milliseconds);
}

static void draw_clock(struct movie *movie)
{
    char clock[] = "00:00:00.00";
    format_film_clock(clock, movie->position);
    if (movie->duration)
        clock[10] = '\0';
    else
        number(clock + 10, (movie->position / 10) % 10, 1);
    fill(movie, CLOCK_X, CLOCK_Y, CLOCK_WIDTH, GLYPH_HEIGHT, BACKGROUND);
    label(movie, CLOCK_X, CLOCK_Y, movie->duration ? clock : clock + 3, INK);
}

static long present_video(struct movie *movie, unsigned height, bool commit);
static bool present_gpu_window(struct movie *movie, struct solin_window_rect damage, bool clock_only);

static long present_clock(struct movie *movie)
{
    if (movie->fullscreen || movie->resizing)
        return 0;
    draw_clock(movie);
    if (movie->gpu_window) {
        struct solin_window_rect damage = {CLOCK_X, CLOCK_Y, CLOCK_WIDTH, GLYPH_HEIGHT};
        return present_gpu_window(movie, damage, true) ? 0 : present_video(movie, HEIGHT, true);
    }
    return window_present(movie->window, CLOCK_X, CLOCK_Y, CLOCK_WIDTH, GLYPH_HEIGHT,
                          movie->pixels + CLOCK_Y * WIDTH + CLOCK_X, WIDTH, true);
}

static void controls(struct movie *movie)
{
    enum { BUTTON = 0x205d54, MUTED = 0xa2c2bd };
    char duration[] = "/ 00:00:00.0";
    char demo_counts[] = "0000 shown  0000 dropped";
    char film_counts[] = "000000 shown  000000 dropped";
    unsigned digits = movie->duration ? 6 : 4;
    char *frame_counts = movie->duration ? film_counts : demo_counts;
    number(frame_counts, movie->shown, digits);
    number(frame_counts + digits + 8, movie->dropped, digits);
    fill(movie, 0, VIDEO_HEIGHT, WIDTH, CONTROLS_HEIGHT, BACKGROUND);
    if (movie->state == PLAYING || movie->state == PAUSED || movie->state == ENDED) {
        fill(movie, PLAY_LEFT, VIDEO_HEIGHT + 5, PLAY_RIGHT - PLAY_LEFT, 25, BUTTON);
        const char *action = movie->state == PLAYING ? "Pause" :
                             movie->state == ENDED ? "Replay" : "Play";
        label(movie, PLAY_LEFT + 8, VIDEO_HEIGHT + 14, action, INK);
    }
    label(movie, 78, VIDEO_HEIGHT + 7, states[movie->state], INK);
    draw_clock(movie);
    if (movie->duration) {
        format_film_clock(duration + 2, movie->duration);
        label(movie, 204, VIDEO_HEIGHT + 7, duration, MUTED);
        unsigned long position = movie->position < movie->duration ? movie->position : movie->duration;
        unsigned progress = position * SEEK_WIDTH / movie->duration;
        fill(movie, SEEK_LEFT, SEEK_TOP, SEEK_WIDTH, 3, BUTTON);
        fill(movie, SEEK_LEFT, SEEK_TOP, progress, 3, MUTED);
    }
    label(movie, 78, VIDEO_HEIGHT + 22, movie->error ? movie->error : frame_counts, MUTED);
    movie->controls_dirty = true;
    movie->controls_tenth = movie->position / 100;
}

static struct video_rect fit_video(unsigned width, unsigned height,
                                   unsigned view_width, unsigned view_height, bool enlarge)
{
    struct video_rect rect = {0, 0, width, height};
    if (width && height && (enlarge || width > view_width || height > view_height)) {
        if (width * view_height >= height * view_width) {
            rect.width = view_width;
            rect.height = height * view_width / width;
        } else {
            rect.width = width * view_height / height;
            rect.height = view_height;
        }
    }
    rect.x = (view_width - rect.width) / 2;
    rect.y = (view_height - rect.height) / 2;
    return rect;
}

static void fit(struct movie *movie, unsigned width, unsigned height)
{
    struct video_rect rect = fit_video(width, height, WIDTH, VIDEO_HEIGHT, false);
    movie->x = rect.x;
    movie->y = rect.y;
    movie->width = rect.width;
    movie->height = rect.height;
}

static void decode_video(plm_t *decoder, plm_frame_t *frame, void *context)
{
    (void)decoder;
    struct movie *movie = context;
    movie->prefetched_frame = false;
    movie->video_uploaded = false;
    movie->video_changed = true;
    ++movie->pending;
    movie->frame_time = (unsigned long)(frame->time * 1000.0 + 0.5);
    movie->frame = frame;
}

static unsigned pcm_priming(const struct movie *movie)
{
    return movie->sample_rate ? 481 * SOLIN_AUDIO_RATE / movie->sample_rate : 0;
}

static void discard_pcm(struct movie *movie, unsigned frames)
{
    movie->pcm_position += frames;
    movie->pcm_frames -= frames;
    movie->pcm_sent = frames < movie->pcm_sent ? movie->pcm_sent - frames : 0;
    movie->pcm_head = movie->pcm_frames ? (movie->pcm_head + frames) % PCM_CAPACITY : 0;
}

static void discard_played_pcm(struct movie *movie, unsigned limit)
{
    unsigned long head = movie->position * PCM_FRAMES_PER_MS + pcm_priming(movie);
    if (limit && head > movie->pcm_position) {
        unsigned long past = head - movie->pcm_position;
        discard_pcm(movie, past < limit ? past : limit);
    }
}

static void flush_audio(struct movie *movie)
{
    unsigned count = movie->pcm_frames - movie->pcm_sent;
    if (!count || (movie->sample_rate && movie->state == LOADING))
        return;
    if (count > SOLIN_AUDIO_MAX_FRAMES)
        count = SOLIN_AUDIO_MAX_FRAMES;
    unsigned start = (movie->pcm_head + movie->pcm_sent) % PCM_CAPACITY;
    if (count > PCM_CAPACITY - start)
        count = PCM_CAPACITY - start;
    unsigned long frame = movie->pcm_position + movie->pcm_sent;
    unsigned long presentation = movie->started + frame / PCM_FRAMES_PER_MS;
    /* MP2 filter-bank priming precedes the first audible sample. */
    unsigned priming = pcm_priming(movie) / PCM_FRAMES_PER_MS;
    presentation = presentation > priming ? presentation - priming : 0;
    long sent = audio_write_at(movie->pcm + start * SOLIN_AUDIO_CHANNELS,
                               count, presentation);
    if (sent < 0) {
        movie->pcm_head = movie->pcm_frames = movie->pcm_sent = 0;
    } else if (sent > 0) {
        movie->pcm_sent += sent;
        if (!movie->sample_rate)
            discard_pcm(movie, movie->pcm_sent);
    }
}

static void set_audio_position(struct movie *movie, unsigned long frame)
{
    unsigned long expected = movie->pcm_position + movie->pcm_frames;
    /* A container can round packet timestamps to whole milliseconds. */
    unsigned tolerance = 2 * PCM_FRAMES_PER_MS;
    if (movie->pcm_frames && (frame > expected + tolerance || expected > frame + tolerance)) {
        flush_audio(movie);
        movie->pcm_head = movie->pcm_frames = movie->pcm_sent = 0;
    }
    if (!movie->pcm_frames)
        movie->pcm_position = frame;
}

static void reset_audio(struct movie *movie)
{
    movie->pcm_head = movie->pcm_frames = movie->pcm_sent = 0;
    audio_reset();
}

static int16_t quantize(float sample)
{
    if (sample >= 1.0f)
        return 32767;
    if (sample <= -1.0f)
        return -32768;
    return (int16_t)(sample * 32768.0f);
}

static void decode_audio(plm_t *decoder, plm_samples_t *samples, void *context)
{
    (void)decoder;
    struct movie *movie = context;
    flush_audio(movie);
    discard_played_pcm(movie, movie->pcm_sent);
    set_audio_position(movie, (unsigned long)(samples->time * SOLIN_AUDIO_RATE + 0.5));
    unsigned write = (movie->pcm_head + movie->pcm_frames) % PCM_CAPACITY;
    /* Hold each input sample over its output positions. The phase persists
       across MPEG audio packets, including those decoded at 32 or 44.1 kHz. */
    for (unsigned i = 0; i < samples->count; ++i) {
        movie->resample_phase += SOLIN_AUDIO_RATE;
        while (movie->resample_phase >= movie->sample_rate) {
            movie->resample_phase -= movie->sample_rate;
            if (movie->pcm_frames == PCM_CAPACITY)
                break;
            unsigned offset = write++ * SOLIN_AUDIO_CHANNELS;
            movie->pcm[offset] = quantize(samples->interleaved[2 * i]);
            movie->pcm[offset + 1] = quantize(samples->interleaved[2 * i + 1]);
            if (write == PCM_CAPACITY)
                write = 0;
            ++movie->pcm_frames;
        }
        if (movie->pcm_frames == PCM_CAPACITY) {
            movie->resample_phase %= movie->sample_rate;
            /* Keep future audio aligned with video if the device stops draining. */
            break;
        }
    }
}

static double mpeg_audio_lead(const struct movie *movie)
{
    /* A fullscreen GPU readback can run past a video deadline. Queue PCM early
       enough for the browser to keep playing while the video is transferred. */
    if (movie->renderer >= 0)
        return 0.384;
    return movie->fullscreen ? 0.128 : 0.048;
}

static void init_color_tables(void)
{
    for (int i = 0; i < 256; ++i) {
        yuv.luma[i] = ((i - 16) * 76309 >> 16) + RGB_CLAMP_OFFSET;
        yuv.red[i] = (i - 128) * 104597 >> 16;
        yuv.cb_green[i] = (i - 128) * 25674;
        yuv.cr_green[i] = (i - 128) * 53278;
        yuv.blue[i] = (i - 128) * 132201 >> 16;
    }
    for (int i = 0; i < RGB_CLAMP_SIZE; ++i)
        yuv.clamp[i] = plm_clamp(i - RGB_CLAMP_OFFSET);
}

/* MPEG-1 chroma is shared by four adjacent pixels. Reuse its coefficients,
   convert each luma value once, and write one packed word per output pixel. */
#define PACK_RGB(Y) \
    (((unsigned)yuv.clamp[(Y) + r] << 16) | ((unsigned)yuv.clamp[(Y) - g] << 8) | yuv.clamp[(Y) + b])
static void convert_full_size(const plm_frame_t *frame, unsigned *out)
{
    for (unsigned row = 0; row < frame->height; row += 2) {
        const uint8_t *top = frame->y.data + row * frame->y.width;
        const uint8_t *bottom = top + frame->y.width;
        const uint8_t *cb = frame->cb.data + (row / 2) * frame->cb.width;
        const uint8_t *cr = frame->cr.data + (row / 2) * frame->cr.width;
        unsigned *second = out + WIDTH;
        for (unsigned col = 0; col < frame->width; col += 2) {
            unsigned u = *cb++, v = *cr++;
            int r = yuv.red[v], g = (yuv.cb_green[u] + yuv.cr_green[v]) >> 16, b = yuv.blue[u];
            int y0 = yuv.luma[top[col]], y1 = yuv.luma[top[col + 1]];
            int y2 = yuv.luma[bottom[col]], y3 = yuv.luma[bottom[col + 1]];
            out[col] = PACK_RGB(y0);
            out[col + 1] = PACK_RGB(y1);
            second[col] = PACK_RGB(y2);
            second[col + 1] = PACK_RGB(y3);
        }
        out = second + WIDTH;
    }
}
#undef PACK_RGB

static unsigned mpeg_pixel(const plm_frame_t *frame, unsigned x, unsigned y)
{
    int cb = frame->cb.data[(y / 2) * frame->cb.width + x / 2] - 128;
    int cr = frame->cr.data[(y / 2) * frame->cr.width + x / 2] - 128;
    int luma = (frame->y.data[y * frame->y.width + x] - 16) * 76309 >> 16;
    unsigned r = plm_clamp(luma + ((cr * 104597) >> 16));
    unsigned g = plm_clamp(luma - ((cb * 25674 + cr * 53278) >> 16));
    unsigned b = plm_clamp(luma + ((cb * 132201) >> 16));
    return r << 16 | g << 8 | b;
}

static void render_video(struct movie *movie)
{
    const plm_frame_t *frame = movie->frame;
    unsigned *out = movie->pixels + movie->y * WIDTH + movie->x;
    if (movie->width == frame->width && movie->height == frame->height &&
        !(frame->width & 1) && !(frame->height & 1)) {
        convert_full_size(frame, out);
    } else {
        for (unsigned y = 0; y < movie->height; ++y) {
            unsigned sy = y * frame->height / movie->height;
            for (unsigned x = 0; x < movie->width; ++x) {
                unsigned sx = x * frame->width / movie->width;
                out[y * WIDTH + x] = mpeg_pixel(frame, sx, sy);
            }
        }
    }
}

static void clear_alpha(unsigned *pixels, unsigned count)
{
    /* The window ABI reserves opaque BGRA black as its transparency key. */
    for (unsigned i = 0; i < count; ++i)
        pixels[i] &= 0x00ffffff;
}

static int present_fullscreen_rows(void *context, unsigned y, unsigned rows, const void *pixels)
{
    struct movie *movie = context;
    return window_present(movie->window, 0, y, movie->display_width, rows, pixels,
                          movie->display_width, y + rows == movie->display_height);
}

static int present_metal_rows(void *context, unsigned y, unsigned rows, const void *pixels)
{
    struct movie *movie = context;
    clear_alpha(fullscreen_pixels, rows * movie->display_width);
    /* A focus change can restore the window midway through the readback.
       Stop presenting the old geometry and let the next window event handle it. */
    return present_fullscreen_rows(movie, y, rows, pixels) < 0;
}

static int upload_video(const struct movie *movie)
{
    const plm_frame_t *frame = movie->frame;
    if (frame)
        return graphics_upload_420(movie->renderer, MOVIE_TEXTURE, GRAPHICS_YUV420,
                                   frame->width, frame->height, frame->y.data, frame->y.width,
                                   frame->cb.data, frame->cb.width, frame->cr.data, frame->cr.width);
    return graphics_upload_rows(movie->renderer, MOVIE_TEXTURE, GRAPHICS_XRGB,
                                movie->width, movie->height,
                                movie->pixels + movie->y * WIDTH + movie->x,
                                WIDTH * sizeof(*movie->pixels));
}

static void close_renderer(struct movie *movie)
{
    if (movie->renderer >= 0)
        graphics_close(movie->renderer);
    movie->renderer = -1;
    movie->gpu_window = false;
    movie->prefetched_frame = false;
    movie->video_uploaded = false;
}

static bool present_gpu_window(struct movie *movie, struct solin_window_rect damage, bool clock_only)
{
    int result = 0;
    unsigned count = 0;
    struct graphics_layer layers[2];
    if (movie->width && movie->height) {
        if (!movie->video_uploaded) {
            result = upload_video(movie);
            movie->video_uploaded = result == 0;
        }
        layers[count++] = (struct graphics_layer){
            MOVIE_TEXTURE, movie->x, movie->y, movie->width, movie->height, 255,
        };
    }
    if (!result && movie->controls_dirty) {
        result = graphics_upload(movie->renderer, MOVIE_CONTROLS_TEXTURE, GRAPHICS_XRGB,
                                 WIDTH, CONTROLS_HEIGHT, movie->pixels + VIDEO_HEIGHT * WIDTH);
        movie->controls_uploaded = result == 0;
        movie->controls_dirty = false;
    } else if (!result && clock_only && movie->controls_uploaded) {
        result = graphics_update(movie->renderer, MOVIE_CONTROLS_TEXTURE, GRAPHICS_XRGB,
                                 CLOCK_X, CLOCK_Y - VIDEO_HEIGHT, CLOCK_WIDTH, GLYPH_HEIGHT,
                                 movie->pixels + CLOCK_Y * WIDTH + CLOCK_X, WIDTH * sizeof(unsigned));
    }
    layers[count++] = (struct graphics_layer){
        MOVIE_CONTROLS_TEXTURE, 0, VIDEO_HEIGHT, WIDTH, CONTROLS_HEIGHT, 255,
    };
    if (movie->video_changed) {
        unsigned bottom = damage.y + damage.height;
        damage = (struct solin_window_rect){0, 0, WIDTH, bottom < VIDEO_HEIGHT ? VIDEO_HEIGHT : bottom};
    }
    if (!result)
        result = graphics_present_window_rect(movie->renderer, movie->window, ++movie->render_id,
                                              WIDTH, HEIGHT, layers, count, damage, NULL);
    if (result < 0)
        close_renderer(movie);
    else
        movie->video_changed = false;
    return result == 0;
}

static bool render_metal(struct movie *movie, struct video_rect rect)
{
    if (movie->renderer < 0 || !rect.width || !rect.height)
        return false;
    struct graphics_layer layer = {MOVIE_TEXTURE, rect.x, rect.y, rect.width, rect.height, 255};
    int result = upload_video(movie);
    if (!result && movie->fullscreen) {
        result = graphics_render_chunks(movie->renderer, ++movie->render_id, movie->display_width,
                                        movie->display_height, &layer, 1, fullscreen_pixels,
                                        FULLSCREEN_ROWS, present_metal_rows, movie, NULL);
    } else if (!result) {
        result = graphics_render(movie->renderer, ++movie->render_id, WIDTH, VIDEO_HEIGHT,
                                 &layer, 1, movie->pixels, NULL);
        if (!result)
            clear_alpha(movie->pixels, WIDTH * VIDEO_HEIGHT);
    }
    if (result < 0) {
        close_renderer(movie);
        if (!movie->fullscreen)
            fill(movie, 0, 0, WIDTH, VIDEO_HEIGHT, 0);
    }
    return result >= 0;
}

static long present_fullscreen(struct movie *movie)
{
    const plm_frame_t *frame = movie->frame;
    unsigned source_width = frame ? frame->width : movie->width;
    unsigned source_height = frame ? frame->height : movie->height;
    unsigned width = movie->display_width, height = movie->display_height;
    struct video_rect rect = fit_video(source_width, source_height, width, height, true);
    if (render_metal(movie, rect))
        return 0;
    if (frame && source_width == movie->width && source_height == movie->height) {
        render_video(movie);
        frame = NULL;
    }

    /* Scale into a band at a time. A fullscreen frame can exceed the guest heap. */
    unsigned columns[SOLIN_DISPLAY_MAX_WIDTH];
    for (unsigned x = 0; x < rect.width; ++x)
        columns[x] = x * source_width / rect.width;
    const unsigned *source = movie->pixels + movie->y * WIDTH + movie->x;
    for (unsigned y = 0; y < height; y += FULLSCREEN_ROWS) {
        unsigned rows = height - y < FULLSCREEN_ROWS ? height - y : FULLSCREEN_ROWS;
        for (unsigned row = 0; row < rows; ++row) {
            unsigned *out = fullscreen_pixels + row * width;
            memset(out, 0, width * sizeof(*out));
            if (y + row < rect.y || y + row >= rect.y + rect.height)
                continue;
            unsigned sy = (y + row - rect.y) * source_height / rect.height;
            out += rect.x;
            if (frame) {
                for (unsigned x = 0; x < rect.width; ++x)
                    out[x] = mpeg_pixel(frame, columns[x], sy);
            } else {
                const unsigned *in = source + sy * WIDTH;
                for (unsigned x = 0; x < rect.width; ++x)
                    out[x] = in[columns[x]];
            }
        }
        if (present_fullscreen_rows(movie, y, rows, fullscreen_pixels) < 0)
            break;
    }
    return 0;
}

static long present_video(struct movie *movie, unsigned height, bool commit)
{
    if (movie->resizing)
        return 0;
    if (movie->fullscreen) {
        movie->prefetched_frame = false;
        return present_fullscreen(movie);
    }
    if (movie->gpu_window) {
        struct solin_window_rect damage = {0, 0, WIDTH, height};
        if (present_gpu_window(movie, damage, false))
            return 0;
        height = HEIGHT;
        commit = true;
    }
    if (movie->frame && !movie->prefetched_frame) {
        struct video_rect rect = {movie->x, movie->y, movie->width, movie->height};
        if (!render_metal(movie, rect))
            render_video(movie);
    }
    movie->prefetched_frame = false;
    return window_present(movie->window, 0, 0, WIDTH, height, movie->pixels, WIDTH, commit);
}

static long present(struct movie *movie, unsigned top)
{
    if (!top)
        return present_video(movie, HEIGHT, true);
    if (movie->fullscreen || movie->resizing)
        return 0;
    if (movie->gpu_window) {
        struct solin_window_rect damage = {0, top, WIDTH, HEIGHT - top};
        return present_gpu_window(movie, damage, false) ? 0 : present_video(movie, HEIGHT, true);
    }
    return window_present(movie->window, 0, top, WIDTH, HEIGHT - top,
                          movie->pixels + top * WIDTH, WIDTH, true);
}

static void copy_film_frame(struct movie *movie, const struct film_packet *packet)
{
    movie->video_uploaded = false;
    movie->video_changed = true;
    if (movie->width != packet->width || movie->height != packet->height) {
        fit(movie, packet->width, packet->height);
        fill(movie, 0, 0, WIDTH, VIDEO_HEIGHT, 0);
    }
    const unsigned *in = packet->data;
    unsigned *out = movie->pixels + movie->y * WIDTH + movie->x;
    for (unsigned y = 0; y < movie->height; ++y)
        for (unsigned x = 0; x < movie->width; ++x)
            out[y * WIDTH + x] = in[y * packet->width + x] & 0x00ffffff;
    movie->frame_time = packet->time_ms;
}

static void queue_film_audio(struct movie *movie, const struct film_packet *packet)
{
    set_audio_position(movie, packet->time_ms * PCM_FRAMES_PER_MS);
    unsigned count = packet->frames;
    if (count > PCM_CAPACITY - movie->pcm_frames)
        return;
    unsigned start = (movie->pcm_head + movie->pcm_frames) % PCM_CAPACITY;
    unsigned first = count < PCM_CAPACITY - start ? count : PCM_CAPACITY - start;
    const int16_t *samples = packet->data;
    size_t frame_bytes = SOLIN_AUDIO_CHANNELS * sizeof(*samples);
    memcpy(movie->pcm + start * SOLIN_AUDIO_CHANNELS, samples, first * frame_bytes);
    if (first < count)
        memcpy(movie->pcm, samples + first * SOLIN_AUDIO_CHANNELS, (count - first) * frame_bytes);
    movie->pcm_frames += count;
}

static void seek_film(struct movie *movie, struct film_playback *film, unsigned long position,
                      bool pause_after_seek)
{
    reset_audio(movie);
    film->pending = film->ended = false;
    film->next_video.data = NULL;
    film->pause_on_frame = pause_after_seek;
    film->buffered_at = system_uptime_ms();
    movie->position = position;
    movie->state = LOADING;
    movie->shown = movie->dropped = 0;
    movie->error = NULL;
    if (!film_open(&film->decoder, film->path, position)) {
        struct solin_file_info_long info;
        bool installed = file_stat_long("/bin/film-decode", &info, SOLIN_FILE_SELF) == 1 &&
                         info.kind == SOLIN_FILE_EXECUTABLE;
        movie->error = installed ? "Could not start film decoder" : "Install with make install-film";
        movie->state = FAILED;
    }
}

static bool advance_film(struct movie *movie, struct film_playback *film)
{
    unsigned long now = system_uptime_ms();
    unsigned long position = movie->position;
    enum playback_state previous_state = movie->state;
    unsigned long previous_duration = movie->duration;
    if (movie->state == PLAYING)
        position = now - movie->started;
    bool frame = false;
    if (film->next_video.data && film->next_video.time_ms <= position) {
        copy_film_frame(movie, &film->next_video);
        film->next_video.data = NULL;
        frame = true;
    }
    for (unsigned i = 0; !film->ended && i < FILM_PACKET_BATCH; ++i) {
        if (!film->pending) {
            int result = film_read(&film->decoder, &film->packet);
            if (result == -2) {
                if (movie->state == PLAYING && now - film->buffered_at > FILM_IDLE_LIMIT) {
                    reset_audio(movie);
                    movie->state = LOADING;
                }
                break;
            }
            if (result < 0) {
                reset_audio(movie);
                film_close(&film->decoder);
                movie->error = "Could not decode the film";
                movie->state = FAILED;
                break;
            }
            if (result == 0) {
                film->ended = true;
                break;
            }
            if (film->packet.type == FILM_INFO) {
                movie->duration = film->packet.duration_ms;
                continue;
            }
            film->pending = true;
        }

        film->buffered_at = now;
        if (movie->state == LOADING) {
            movie->started = now - position;
            movie->state = PLAYING;
        }
        if (film->packet.type == FILM_VIDEO && film->packet.time_ms > position) {
            if (film->pause_on_frame || film->next_video.data)
                break;
            /* An MP4 may put the next picture before audio that is due sooner.
               Hold one picture and keep reading PCM without moving the clock. */
            if (!film->spare)
                film->spare = user_alloc(FILM_MAX_WIDTH * FILM_MAX_HEIGHT * FILM_PIXEL_BYTES);
            if (!film->spare)
                break;
            film->next_video = film->packet;
            uint32_t *saved = film->decoder.payload;
            film->decoder.payload = film->spare;
            film->spare = saved;
            film->pending = false;
            continue;
        }
        if (film->packet.type == FILM_AUDIO &&
            film->packet.time_ms > position + FILM_AUDIO_LEAD_MS)
            break;

        film->pending = false;
        if (film->packet.type == FILM_VIDEO) {
            copy_film_frame(movie, &film->packet);
            if (frame)
                ++movie->dropped;
            frame = true;
            if (film->pause_on_frame) {
                film->pause_on_frame = false;
                movie->state = PAUSED;
                break;
            }
        } else if (!film->pause_on_frame) {
            queue_film_audio(movie, &film->packet);
        }
    }

    if (frame)
        ++movie->shown;
    if (film->ended && !film->next_video.data &&
        (position >= movie->duration || movie->state == LOADING)) {
        position = movie->duration;
        movie->state = ENDED;
    }

    bool clock_changed = movie->position / 100 != position / 100;
    movie->position = position;
    flush_audio(movie);
    if (frame || clock_changed || previous_state != movie->state || previous_duration != movie->duration) {
        controls(movie);
        return present(movie, frame ? 0 : VIDEO_HEIGHT) >= 0;
    }
    return true;
}

static bool film_seek_action(const struct movie *movie, const solin_gui_event_t *event,
                             unsigned long *target)
{
    if (!movie->duration || event->value != SOLIN_GUI_PRESS)
        return false;
    if (event->type == SOLIN_GUI_KEY && event->key == SOLIN_GUI_RIGHT) {
        *target = movie->position + SEEK_STEP;
    } else if (event->type == SOLIN_GUI_KEY && event->key == SOLIN_GUI_LEFT) {
        *target = movie->position > SEEK_STEP ? movie->position - SEEK_STEP : 0;
    } else if (!movie->fullscreen && !movie->resizing && event->type == SOLIN_GUI_BUTTON &&
               event->key == SOLIN_GUI_BUTTON_PRIMARY &&
               event->y >= SEEK_TOP - 2 && event->y < HEIGHT &&
               event->x >= SEEK_LEFT && event->x < SEEK_LEFT + SEEK_WIDTH) {
        *target = (event->x - SEEK_LEFT) * movie->duration / SEEK_WIDTH;
    } else {
        return false;
    }
    unsigned long last = movie->duration > 100 ? movie->duration - 100 : 0;
    if (*target > last)
        *target = last;
    return true;
}

static bool play_action(const struct movie *movie, const solin_gui_event_t *event)
{
    if (event->value != SOLIN_GUI_PRESS)
        return false;
    return (event->type == SOLIN_GUI_KEY && event->key == ' ') ||
           (!movie->fullscreen && !movie->resizing && event->type == SOLIN_GUI_BUTTON &&
            event->key == SOLIN_GUI_BUTTON_PRIMARY &&
            event->x >= PLAY_LEFT && event->x < PLAY_RIGHT &&
            event->y >= VIDEO_HEIGHT + 5 && event->y < VIDEO_HEIGHT + 30);
}

static void close_input(struct input *source)
{
    if (source->fd >= 0)
        fd_close(source->fd);
    source->fd = -1;
}

static const char *input_error(const struct input *source, const char *fallback)
{
    if (decoder_exhausted)
        return "Movie exceeds decoder memory";
    if (source->failed)
        return "Could not read the movie";
    return fallback;
}

static plm_t *open_mpeg(struct movie *movie, struct input *source)
{
    source->fd = fd_open(source->path, SOLIN_FD_RDONLY);
    if (source->fd < 0) {
        movie->error = "Could not open movie";
        return NULL;
    }
    plm_buffer_t *buffer = plm_buffer_create_with_capacity(INPUT_BYTES);
    plm_t *decoder = NULL;
    if (buffer) {
        plm_buffer_set_load_callback(buffer, input_load, source);
        buffer->seek_callback = input_seek;
        decoder = plm_create_with_buffer(buffer, TRUE);
    }
    if (decoder && !decoder_exhausted) {
        unsigned width = plm_get_width(decoder), height = plm_get_height(decoder);
        double fps = plm_get_framerate(decoder);
        if (width && height && fps > 0) {
            fit(movie, width, height);
            init_color_tables();
            movie->frame_period = (unsigned long)(1000.0 / fps + 0.5);
            plm_set_video_decode_callback(decoder, decode_video, movie);
            movie->sample_rate = plm_get_samplerate(decoder);
            if (movie->sample_rate) {
                /* Decode audio ahead so a PCM block reaches the browser before playback. */
                plm_set_audio_lead_time(decoder, mpeg_audio_lead(movie));
                plm_set_audio_decode_callback(decoder, decode_audio, movie);
            } else {
                plm_set_audio_enabled(decoder, FALSE);
            }
            if (!decoder_exhausted && !source->failed)
                return decoder;
        }
    }
    movie->error = input_error(source, "Cannot decode this MPEG-1 file");
    if (decoder)
        plm_destroy(decoder);
    close_input(source);
    return NULL;
}

static void start_mpeg(struct movie *movie, plm_t *decoder)
{
    unsigned preroll = 0;
    if (movie->renderer >= 0) {
        /* Warm decoding and GPU input before setting media time. The PCM
           buffered during this stage will get the new clock's deadlines. */
        movie->state = LOADING;
        movie->frame = NULL;
        plm_set_audio_lead_time(decoder, mpeg_audio_lead(movie));
        plm_decode(decoder, 0.001);
        if (movie->frame && !movie->fullscreen) {
            struct video_rect rect = {movie->x, movie->y, movie->width, movie->height};
            if (movie->gpu_window) {
                movie->video_uploaded = upload_video(movie) == 0;
                if (!movie->video_uploaded)
                    close_renderer(movie);
            } else {
                movie->prefetched_frame = render_metal(movie, rect);
            }
        }
        if (movie->sample_rate)
            preroll = MPEG_GPU_PREROLL_MS;
    }
    movie->started = system_uptime_ms() + preroll;
    movie->state = PLAYING;
}

static void toggle(struct movie *movie, plm_t *decoder, struct film_playback *film)
{
    unsigned long now = system_uptime_ms();
    switch (movie->state) {
    case ENDED:
        if (film->path) {
            seek_film(movie, film, 0, false);
            break;
        }
        reset_audio(movie);
        plm_rewind(decoder);
        movie->resample_phase = 0;
        movie->position = movie->frame_time = 0;
        movie->shown = movie->dropped = 0;
        start_mpeg(movie, decoder);
        break;
    case PAUSED:
        film->buffered_at = now;
        movie->started = now - movie->position;
        movie->state = PLAYING;
        break;
    case PLAYING:
        if (movie->sample_rate) {
            /* Keep decoded samples past the frozen playhead. Their old browser
               deadlines are flushed, and resume resubmits them on its new clock. */
            discard_played_pcm(movie, movie->pcm_frames);
            movie->pcm_sent = 0;
            audio_reset();
        } else {
            reset_audio(movie);
        }
        movie->state = PAUSED;
        break;
    default:
        break;
    }
}

static bool advance(struct movie *movie, plm_t *decoder, struct input *source)
{
    unsigned long now = system_uptime_ms();
    if (now < movie->started) {
        flush_audio(movie);
        return true;
    }
    unsigned long position = now - movie->started;
    bool gpu_window = movie->gpu_window && !movie->fullscreen && !movie->resizing;
    unsigned long previous_tenth = gpu_window ? movie->controls_tenth : movie->position / 100;
    bool clock_changed = gpu_window || movie->position / CLOCK_REFRESH_MS != position / CLOCK_REFRESH_MS;
    movie->position = position;
    double target = (position + 1) / 1000.0;
    double next_picture = plm_video_get_time(decoder->video_decoder);
    double period = 1.0 / plm_get_framerate(decoder);
    double behind = target - next_picture;
    /* A scheduler wakeup just after two frame deadlines can still present
       both. Give the first picture its own surface update, then catch up
       against the original clock. A larger stall drops obsolete pictures. */
    double video_target = behind >= period && behind < 2 * period ? next_picture + 0.001 : target;
    if (movie->sample_rate)
        plm_set_audio_lead_time(decoder, mpeg_audio_lead(movie) + target - video_target);
    double elapsed = video_target - plm_get_time(decoder);
    if (elapsed > 0 && !plm_has_ended(decoder))
        plm_decode(decoder, elapsed);
    flush_audio(movie);

    bool frame = movie->pending != 0;
    if (frame) {
        movie->dropped += movie->pending - 1;
        movie->pending = 0;
        ++movie->shown;
    }

    if (decoder_exhausted || source->failed || (plm_has_ended(decoder) && !movie->shown)) {
        movie->state = FAILED;
        movie->error = input_error(source, "No video frames in the movie");
        close_input(source);
        reset_audio(movie);
    } else if (plm_has_ended(decoder) && position >= movie->frame_time + movie->frame_period) {
        movie->position = movie->frame_time + movie->frame_period;
        movie->state = ENDED;
    }

    /* Publish the playhead with its picture. A clock-only update would render
       and synchronize another full immutable texture between video frames. */
    if (gpu_window && !frame && movie->state == PLAYING)
        return true;
    if (previous_tenth != movie->position / 100 || movie->state != PLAYING) {
        controls(movie);
        return present(movie, frame ? 0 : VIDEO_HEIGHT) >= 0;
    }
    if (frame && gpu_window) {
        draw_clock(movie);
        struct solin_window_rect damage = {0, 0, WIDTH, CLOCK_Y + GLYPH_HEIGHT};
        return present_gpu_window(movie, damage, true) || present_video(movie, HEIGHT, true) >= 0;
    }
    if (frame && present_video(movie, VIDEO_HEIGHT, !clock_changed) < 0)
        return false;
    return !clock_changed || present_clock(movie) >= 0;
}

static void set_fullscreen(struct movie *movie, bool enabled)
{
    if (!movie->resizing && window_set_fullscreen(movie->window, enabled) >= 0)
        movie->resizing = true;
}

static long resized(struct movie *movie, const solin_gui_event_t *event)
{
    movie->resizing = false;
    movie->fullscreen = event->value != 0;
    movie->display_width = event->x;
    movie->display_height = event->y;
    controls(movie);
    return present(movie, 0);
}

int main(int argc, char **argv)
{
    bool use_film = argc == 3 && !strcmp(argv[1], "--film");
    if (argc > 2 && !use_film) {
        print("Usage: movie [file.mpg] | movie --film SOURCE\n");
        return 1;
    }
    static struct movie movie;
    movie.state = LOADING;
    movie.pixels = user_alloc(SURFACE_BYTES);
    if (!movie.pixels)
        return 1;
    long id = window_open(WIDTH, HEIGHT, "Movie Player");
    if (id < 0)
        return 1;
    movie.window = id;
    movie.renderer = -1;
    controls(&movie);
    present(&movie, 0);
    movie.renderer = graphics_open();
    movie.gpu_window = movie.renderer >= 0 && graphics_window_available(movie.window);

    struct input source = {.path = argc == 2 ? argv[1] : "/movies/demo.mpg", .fd = -1};
    struct film_playback film = {.path = use_film ? argv[2] : NULL};
    plm_t *decoder = NULL;
    if (use_film) {
        seek_film(&movie, &film, 0, false);
    } else {
        decoder = open_mpeg(&movie, &source);
        if (decoder)
            start_mpeg(&movie, decoder);
        else
            movie.state = FAILED;
    }
    controls(&movie);
    bool running = present(&movie, VIDEO_HEIGHT) >= 0;
    while (running) {
        solin_gui_event_t event;
        bool active = movie.state == PLAYING || movie.state == LOADING;
        long result = window_event_read(movie.window, &event, !active);
        if (result < 0 || (result > 0 && event.type == SOLIN_WINDOW_CLOSE))
            break;
        if (result > 0) {
            unsigned long target;
            bool key = event.type == SOLIN_GUI_KEY && event.value == SOLIN_GUI_PRESS;
            if (key && event.key == SOLIN_GUI_ESCAPE) {
                if (!movie.fullscreen && !movie.resizing)
                    break;
                set_fullscreen(&movie, false);
            } else if (key && (event.key == 'f' || event.key == 'F')) {
                set_fullscreen(&movie, !movie.fullscreen);
            } else if (event.type == SOLIN_WINDOW_RESIZE) {
                running = resized(&movie, &event) >= 0;
            } else if (event.type == SOLIN_WINDOW_GPU_LOST) {
                close_renderer(&movie);
                running = present(&movie, 0) >= 0;
            } else if (use_film && film_seek_action(&movie, &event, &target)) {
                seek_film(&movie, &film, target, movie.state == PAUSED || film.pause_on_frame);
                controls(&movie);
                running = present(&movie, VIDEO_HEIGHT) >= 0;
            } else if (play_action(&movie, &event)) {
                toggle(&movie, decoder, &film);
                controls(&movie);
                running = present(&movie, VIDEO_HEIGHT) >= 0;
            }
        }
        if (running && use_film && (movie.state == PLAYING || movie.state == LOADING))
            running = advance_film(&movie, &film);
        else if (running && movie.state == PLAYING)
            running = advance(&movie, decoder, &source);
        if (running && (movie.state == PLAYING || movie.state == LOADING) && result == 0)
            process_delay(4);
    }
    reset_audio(&movie);
    window_close(movie.window);
    close_renderer(&movie);
    film_close(&film.decoder);
    if (decoder)
        plm_destroy(decoder);
    close_input(&source);
    return 0;
}
