#include "desktop_font.h"
#include "graphics.h"
#include "window.h"
#include <string.h>

enum {
    WIDTH = 416, HEIGHT = 328,
    FIELD_LEFT = 14, FIELD_TOP = 43, FIELD_RIGHT = WIDTH - FIELD_LEFT, FIELD_BOTTOM = 298,
    ROWS = 4, COLUMNS = 8, BRICK_X = 20, BRICK_Y = 62,
    BRICK_PITCH_X = 48, BRICK_PITCH_Y = 17, BRICK_WIDTH = 44, BRICK_HEIGHT = 12,
    PADDLE_Y = 278, PADDLE_WIDTH = 58, PADDLE_HEIGHT = 8, PADDLE_SPEED = 4,
    BALL_SIZE = 7, BALL_SPEED_Y = 3, MAX_BALL_SPEED_X = 3, STARTING_BALLS = 3,
    HUD_X = 18, HUD_Y = 10, HUD_WIDTH = 380, HUD_HEIGHT = 24,
    CARD_WIDTH = 230, CARD_HEIGHT = 47, CARD_Y = 196,
    TICK_MS = 12, FRAME_MS = 24, MAX_TICKS = 8, CHUNK_ROWS = 32,
};

#define COLOR(rgb) (0xff000000u | (rgb))
#define BACKGROUND COLOR(0x101a2d)
#define FIELD COLOR(0x172539)
#define BORDER COLOR(0x334a60)
#define INK COLOR(0xf1f6fc)
#define MUTED COLOR(0xa6bacd)
#define MINT COLOR(0x69edc1)
#define GOLD COLOR(0xffda83)

enum texture_id {
    BACKDROP = 1, FIRST_BRICK, PADDLE = FIRST_BRICK + ROWS, BALL, HUD, CARD, TEXTURE_COUNT,
};

enum phase { READY, PLAYING, PAUSED, LOST, WON };

struct game {
    unsigned bricks[ROWS], remaining, score, balls;
    int paddle, ball_x, ball_y, dx, dy;
    bool left, right;
    enum phase phase;
};

struct texture {
    unsigned width, height;
    uint32_t *pixels;
};

struct renderer {
    int gpu;
    unsigned window, frame;
    struct texture textures[TEXTURE_COUNT];
    uint32_t *fallback;
};

static const uint32_t brick_colors[ROWS] = {
    COLOR(0xff8c84), COLOR(0xffbf6f), COLOR(0x7be6d2), COLOR(0x91b8ff),
};

static int bound(int value, int lo, int hi)
{
    if (value < lo)
        return lo;
    return value > hi ? hi : value;
}

static void anchor_ball(struct game *g)
{
    g->ball_x = g->paddle + (PADDLE_WIDTH - BALL_SIZE) / 2;
    g->ball_y = PADDLE_Y - BALL_SIZE - 3;
}

static void restart(struct game *g)
{
    *g = (struct game){
        .remaining = ROWS * COLUMNS, .balls = STARTING_BALLS,
        .paddle = (WIDTH - PADDLE_WIDTH) / 2, .phase = READY,
    };
    for (unsigned row = 0; row < ROWS; ++row)
        g->bricks[row] = (1u << COLUMNS) - 1;
    anchor_ball(g);
}

static bool move_paddle(struct game *g)
{
    if (g->phase != READY && g->phase != PLAYING)
        return false;
    int direction = (int)g->right - (int)g->left;
    int position = bound(g->paddle + direction * PADDLE_SPEED,
                         FIELD_LEFT + 1, FIELD_RIGHT - PADDLE_WIDTH);
    if (position == g->paddle)
        return false;
    g->paddle = position;
    if (g->phase == READY)
        anchor_ball(g);
    return true;
}

static bool overlaps(int first, int size, int second, int extent)
{
    return first < second + extent && first + size > second;
}

/* Return the boundary the ball just crossed. Each move is shorter than a brick
   or the paddle, so testing independently on each axis prevents tunneling. */
static bool hit_brick(struct game *g, bool horizontal, int *boundary)
{
    for (unsigned row = 0; row < ROWS; ++row) {
        int y = BRICK_Y + row * BRICK_PITCH_Y;
        if (!overlaps(g->ball_y, BALL_SIZE, y, BRICK_HEIGHT))
            continue;
        for (unsigned col = 0; col < COLUMNS; ++col) {
            unsigned bit = 1u << col;
            int x = BRICK_X + col * BRICK_PITCH_X;
            if (!(g->bricks[row] & bit) || !overlaps(g->ball_x, BALL_SIZE, x, BRICK_WIDTH))
                continue;
            g->bricks[row] &= ~bit;
            g->score += 10;
            if (!--g->remaining)
                g->phase = WON;
            if (horizontal)
                *boundary = g->dx > 0 ? x - BALL_SIZE : x + BRICK_WIDTH;
            else
                *boundary = g->dy > 0 ? y - BALL_SIZE : y + BRICK_HEIGHT;
            return true;
        }
    }
    return false;
}

static bool tick(struct game *g)
{
    bool moved = move_paddle(g);
    if (g->phase != PLAYING)
        return moved;

    g->ball_x += g->dx;
    int old_y = g->ball_y;
    int boundary;
    if (g->ball_x < FIELD_LEFT + 1 || g->ball_x > FIELD_RIGHT - BALL_SIZE) {
        g->ball_x = bound(g->ball_x, FIELD_LEFT + 1, FIELD_RIGHT - BALL_SIZE);
        g->dx = -g->dx;
    } else if (hit_brick(g, true, &boundary)) {
        g->ball_x = boundary;
        g->dx = -g->dx;
        if (g->phase == WON)
            return true;
    }

    g->ball_y += g->dy;
    if (g->ball_y < FIELD_TOP + 1) {
        g->ball_y = FIELD_TOP + 1;
        g->dy = -g->dy;
    } else if (hit_brick(g, false, &boundary)) {
        g->ball_y = boundary;
        g->dy = -g->dy;
    } else if (g->dy > 0 && old_y + BALL_SIZE <= PADDLE_Y &&
               g->ball_y + BALL_SIZE >= PADDLE_Y &&
               overlaps(g->ball_x, BALL_SIZE, g->paddle, PADDLE_WIDTH)) {
        g->ball_y = PADDLE_Y - BALL_SIZE;
        g->dy = -BALL_SPEED_Y;
        int offset = g->ball_x + BALL_SIZE / 2 - (g->paddle + PADDLE_WIDTH / 2);
        g->dx = bound(offset * (MAX_BALL_SPEED_X + 1) / (PADDLE_WIDTH / 2),
                      -MAX_BALL_SPEED_X, MAX_BALL_SPEED_X);
        if (!g->dx)
            g->dx = offset < 0 ? -1 : 1;
    } else if (g->ball_y + BALL_SIZE >= FIELD_BOTTOM) {
        g->phase = --g->balls ? READY : LOST;
        anchor_ball(g);
    }
    return true;
}

static bool idle(const struct game *g)
{
    return g->phase != PLAYING && !(g->phase == READY && g->left != g->right);
}

static bool handle_event(struct game *g, solin_gui_event_t event)
{
    if (event.type == SOLIN_WINDOW_FOCUS && event.value == SOLIN_GUI_RELEASE) {
        /* The desktop sends subsequent key-up events to the newly focused window. */
        g->left = g->right = false;
        if (g->phase == PLAYING) {
            g->phase = PAUSED;
            return true;
        }
    }
    if (event.type != SOLIN_GUI_KEY || event.value == SOLIN_GUI_REPEAT)
        return false;
    bool pressed = event.value == SOLIN_GUI_PRESS;
    if (event.key == SOLIN_GUI_LEFT || event.key == SOLIN_GUI_RIGHT) {
        bool *held = event.key == SOLIN_GUI_LEFT ? &g->left : &g->right;
        bool started = pressed && !*held;
        *held = pressed;
        return started && move_paddle(g);
    }
    if (!pressed)
        return false;
    if (event.key == 'r' || event.key == 'R') {
        restart(g);
        return true;
    }
    if (event.key == 'p' || event.key == 'P' || event.key == ' ') {
        if (g->phase == PAUSED)
            g->phase = PLAYING;
        else if (g->phase == PLAYING)
            g->phase = PAUSED;
        else if (event.key != ' ')
            return false;
        else if (g->phase == READY) {
            g->phase = PLAYING;
            g->dx = 1;
            g->dy = -BALL_SPEED_Y;
        } else
            restart(g);
        return true;
    }
    return false;
}

static void fill(struct texture *t, unsigned x, unsigned y, unsigned w,
                 unsigned h, uint32_t color)
{
    for (unsigned row = y; row < y + h; ++row)
        for (unsigned col = x; col < x + w; ++col)
            t->pixels[row * t->width + col] = color;
}

static void text(struct texture *t, unsigned x, unsigned y, const char *s,
                 unsigned scale, uint32_t color)
{
    for (; *s; ++s, x += (GLYPH_WIDTH + 1) * scale) {
        const unsigned char *glyph = desktop_font[(unsigned)*s - ' '];
        for (unsigned row = 0; row < GLYPH_HEIGHT; ++row)
            for (unsigned col = 0; col < GLYPH_WIDTH; ++col)
                if (glyph[row] & (16u >> col))
                    fill(t, x + col * scale, y + row * scale, scale, scale, color);
    }
}

static void centered(struct texture *t, unsigned y, const char *s, unsigned scale, uint32_t color)
{
    unsigned width = (strlen(s) * (GLYPH_WIDTH + 1) - 1) * scale;
    text(t, (t->width - width) / 2, y, s, scale, color);
}

static void draw_hud(struct texture *t, unsigned score, unsigned balls)
{
    char score_text[] = "SCORE 000";
    for (unsigned i = sizeof(score_text) - 2; i >= 6; --i) {
        score_text[i] = '0' + score % 10;
        score /= 10;
    }
    char balls_text[] = "BALLS 0";
    balls_text[6] += balls;
    fill(t, 0, 0, t->width, t->height, BACKGROUND);
    fill(t, 0, 4, 3, 14, MINT);
    text(t, 11, 4, score_text, 2, INK);
    text(t, 332, 8, balls_text, 1, MUTED);
}

static void draw_card(struct texture *t, enum phase phase)
{
    const char *title, *prompt;
    switch (phase) {
    case READY: title = "Ready"; prompt = "Space to launch"; break;
    case PAUSED: title = "Paused"; prompt = "Space or P to resume"; break;
    case LOST: title = "Out of balls"; prompt = "Space or R to restart"; break;
    case WON: title = "Board cleared"; prompt = "Space or R to restart"; break;
    default: return;
    }
    fill(t, 0, 0, t->width, t->height, BORDER);
    fill(t, 1, 1, t->width - 2, t->height - 2, BACKGROUND);
    centered(t, 8, title, 2, phase == LOST ? GOLD : MINT);
    centered(t, 29, prompt, 1, INK);
}

static bool allocate_texture(struct renderer *r, unsigned id, unsigned w, unsigned h)
{
    r->textures[id] = (struct texture){w, h, user_alloc(w * h * sizeof(uint32_t))};
    return r->textures[id].pixels != 0;
}

static bool prepare_textures(struct renderer *r)
{
    if (!allocate_texture(r, BACKDROP, WIDTH, HEIGHT) ||
        !allocate_texture(r, PADDLE, PADDLE_WIDTH, PADDLE_HEIGHT) ||
        !allocate_texture(r, BALL, BALL_SIZE, BALL_SIZE) ||
        !allocate_texture(r, HUD, HUD_WIDTH, HUD_HEIGHT) ||
        !allocate_texture(r, CARD, CARD_WIDTH, CARD_HEIGHT))
        return false;
    for (unsigned row = 0; row < ROWS; ++row)
        if (!allocate_texture(r, FIRST_BRICK + row, BRICK_WIDTH, BRICK_HEIGHT))
            return false;

    struct texture *t = &r->textures[BACKDROP];
    fill(t, 0, 0, WIDTH, HEIGHT, BACKGROUND);
    fill(t, FIELD_LEFT, FIELD_TOP, FIELD_RIGHT - FIELD_LEFT + 1,
         FIELD_BOTTOM - FIELD_TOP + 1, BORDER);
    fill(t, FIELD_LEFT + 1, FIELD_TOP + 1, FIELD_RIGHT - FIELD_LEFT - 1,
         FIELD_BOTTOM - FIELD_TOP - 1, FIELD);
    centered(t, 312, "< > Move    Space Launch    P Pause    R Restart", 1, MUTED);
    t = &r->textures[PADDLE];
    fill(t, 0, 0, t->width, t->height, MINT);
    fill(t, 0, 6, t->width, 2, COLOR(0x3e9c95));
    fill(t, 24, 2, 10, 2, COLOR(0x1d785f));
    t = &r->textures[BALL];
    fill(t, 0, 0, t->width, t->height, GOLD);
    fill(t, 1, 1, 4, 1, INK);

    for (unsigned row = 0; row < ROWS; ++row) {
        t = &r->textures[FIRST_BRICK + row];
        fill(t, 0, 0, t->width, t->height, brick_colors[row]);
        fill(t, 1, 1, t->width - 2, 1, INK);
        fill(t, 0, t->height - 2, t->width, 2, COLOR(0x466281));
    }
    return true;
}

static void stop_gpu(struct renderer *r)
{
    graphics_close(r->gpu);
    r->gpu = -1;
}

static void start_gpu(struct renderer *r)
{
    if (!graphics_window_available(r->window))
        return;
    r->gpu = graphics_open();
    if (r->gpu < 0)
        return;
    for (unsigned id = 1; id < TEXTURE_COUNT; ++id) {
        struct texture *t = &r->textures[id];
        int result = id == HUD || id == CARD ?
                     graphics_create(r->gpu, id, GRAPHICS_BGRA, t->width, t->height) :
                     graphics_upload(r->gpu, id, GRAPHICS_BGRA, t->width, t->height, t->pixels);
        if (result < 0) {
            stop_gpu(r);
            return;
        }
    }
}

static void update_texture(struct renderer *r, unsigned id)
{
    const struct texture *t = &r->textures[id];
    if (r->gpu >= 0 && graphics_update(r->gpu, id, GRAPHICS_BGRA, 0, 0,
                                      t->width, t->height, t->pixels, t->width * 4) < 0)
        stop_gpu(r);
}

static struct graphics_layer sprite(const struct renderer *r, unsigned id, int x, int y)
{
    const struct texture *t = &r->textures[id];
    return (struct graphics_layer){id, x, y, t->width, t->height, 255};
}

static long draw_cpu(struct renderer *r, const struct graphics_layer *layers, unsigned count)
{
    if (!r->fallback)
        r->fallback = user_alloc(WIDTH * CHUNK_ROWS * sizeof(*r->fallback));
    if (!r->fallback)
        return -1;
    for (unsigned top = 0; top < HEIGHT; top += CHUNK_ROWS) {
        unsigned rows = HEIGHT - top < CHUNK_ROWS ? HEIGHT - top : CHUNK_ROWS;
        for (unsigned i = 0; i < count; ++i) {
            const struct graphics_layer *layer = &layers[i];
            const struct texture *t = &r->textures[layer->texture];
            unsigned y = layer->y, end = y + t->height;
            unsigned first = y > top ? y : top;
            unsigned last = end < top + rows ? end : top + rows;
            for (unsigned row = first; row < last; ++row)
                memcpy(r->fallback + (row - top) * WIDTH + layer->x,
                       t->pixels + (row - y) * t->width, t->width * sizeof(*t->pixels));
        }
        long result = window_present(r->window, 0, top, WIDTH, rows, r->fallback,
                                     WIDTH, top + rows == HEIGHT);
        if (result < 0)
            return result;
    }
    return 0;
}

static long draw(struct renderer *r, const struct game *g)
{
    struct graphics_layer layers[ROWS * COLUMNS + 5];
    unsigned count = 0;
    layers[count++] = sprite(r, BACKDROP, 0, 0);
    layers[count++] = sprite(r, HUD, HUD_X, HUD_Y);
    for (unsigned row = 0; row < ROWS; ++row)
        for (unsigned col = 0; col < COLUMNS; ++col)
            if (g->bricks[row] & (1u << col))
                layers[count++] = sprite(r, FIRST_BRICK + row, BRICK_X + col * BRICK_PITCH_X,
                                         BRICK_Y + row * BRICK_PITCH_Y);
    layers[count++] = sprite(r, PADDLE, g->paddle, PADDLE_Y);
    if (g->phase != LOST)
        layers[count++] = sprite(r, BALL, g->ball_x, g->ball_y);
    if (g->phase != PLAYING)
        layers[count++] = sprite(r, CARD, (WIDTH - CARD_WIDTH) / 2, CARD_Y);

    if (r->gpu >= 0) {
        if (!graphics_present_window(r->gpu, r->window, ++r->frame, WIDTH, HEIGHT, layers, count, 0))
            return 0;
        stop_gpu(r);
    }
    return draw_cpu(r, layers, count);
}

static int play(struct renderer *r)
{
    struct game g;
    restart(&g);
    unsigned last_score = ~0u, last_balls = 0;
    enum phase last_phase = PLAYING;
    bool dirty = true;
    unsigned long next_tick = system_uptime_ms();
    unsigned long next_frame = next_tick;
    while (true) {
        if (dirty) {
            if (last_score != g.score || last_balls != g.balls) {
                draw_hud(&r->textures[HUD], g.score, g.balls);
                update_texture(r, HUD);
                last_score = g.score;
                last_balls = g.balls;
            }
            if (last_phase != g.phase && g.phase != PLAYING) {
                draw_card(&r->textures[CARD], g.phase);
                update_texture(r, CARD);
            }
            last_phase = g.phase;
            if (draw(r, &g) < 0)
                return 1;
            dirty = false;
        }

        bool waiting = idle(&g);
        solin_gui_event_t event;
        long received = window_event_read(r->window, &event, waiting);
        while (received > 0) {
            if (event.type == SOLIN_WINDOW_CLOSE ||
                (event.type == SOLIN_GUI_KEY && event.key == SOLIN_GUI_ESCAPE &&
                 event.value == SOLIN_GUI_PRESS))
                return 0;
            if (event.type == SOLIN_WINDOW_GPU_LOST && r->gpu >= 0) {
                stop_gpu(r);
                dirty = true;
            }
            dirty |= handle_event(&g, event);
            received = window_event_read(r->window, &event, false);
        }
        if (received < 0)
            return 1;

        unsigned long now = system_uptime_ms();
        if (waiting || (now > next_tick && now - next_tick > MAX_TICKS * TICK_MS))
            next_tick = now;
        unsigned ticks = 0;
        while (!idle(&g) && next_tick <= now && ticks < MAX_TICKS) {
            dirty |= tick(&g);
            next_tick += TICK_MS;
            ++ticks;
        }
        if (!idle(&g)) {
            if (waiting || now >= next_frame)
                next_frame = now + FRAME_MS;
            if (next_frame > now)
                process_delay(next_frame - now);
        }
    }
}

int main(void)
{
    struct renderer renderer = {.gpu = -1};
    if (!prepare_textures(&renderer))
        return 1;
    long id = window_open(WIDTH, HEIGHT, "Breakout");
    if (id < 0)
        return 1;
    renderer.window = id;
    start_gpu(&renderer);
    int status = play(&renderer);
    stop_gpu(&renderer);
    window_close(id);
    return status;
}
