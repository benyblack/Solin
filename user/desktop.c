#include "window.h"
#include "desktop_font.h"
#include <stddef.h>

enum {
    WIDTH = SOLIN_DISPLAY_WIDTH, HEIGHT = SOLIN_DISPLAY_HEIGHT,
    BAND = 128, BAR = 68, TITLE_HEIGHT = 22, CURSOR_SIZE = 16, MIN_FRAME_WIDTH = 52,
    RESIZE_MARGIN = 4,
};

enum resize_edge { WEST = 1, EAST = 2, NORTH = 4, SOUTH = 8 };

enum color {
    BACKGROUND = 0xe9eeec, HEADER = 0x182e35, PAPER = 0xffffff,
    INK = 0x172b32, EDGE = 0x789190, ACCENT = 0x17675d, HINT = 0xa6c8c0,
    LAUNCHER = 0x29454b, INACTIVE = 0x506267, CLOSE = 0x923b28,
};

enum application { EDITOR, TERMINAL, XSERVER, XEYES, APP_COUNT };

struct rect { int x, y, w, h; };

static const struct {
    const char *path, *title, *label;
    struct rect button;
} apps[APP_COUNT] = {
    [EDITOR] = {"/bin/editor", "Files and Editor", "Files", {353, 22, 87, 30}},
    [TERMINAL] = {"/bin/terminal", "Terminal", "Terminal", {447, 22, 87, 30}},
    [XSERVER] = {"/bin/xserver", "", "", {0, 0, 0, 0}},
    [XEYES] = {"/bin/xeyes", "xeyes", "Xeyes", {541, 22, 82, 30}},
};

struct window {
    unsigned id;
    int width;
    struct solin_display_size minimum;
    struct rect frame;
    char title[SOLIN_WINDOW_TITLE_MAX];
};

static struct desktop {
    unsigned *pixels;
    struct rect clip;
    struct window windows[SOLIN_WINDOW_MAX];
    unsigned count, focused, dragged, capture, capture_buttons;
    unsigned resize_edges;
    bool xeyes_available;
    long children[APP_COUNT];
    int mouse_x, mouse_y, drag_dx, drag_dy;
    struct rect drag_frame;
    int drag_width;
} desktop = {.mouse_x = WIDTH / 2, .mouse_y = HEIGHT / 2};

static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }

static bool contains(struct rect r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static struct rect intersect(struct rect a, struct rect b)
{
    int x = max(a.x, b.x), y = max(a.y, b.y);
    int right = min(a.x + a.w, b.x + b.w);
    int bottom = min(a.y + a.h, b.y + b.h);
    return (struct rect){x, y, max(0, right - x), max(0, bottom - y)};
}

static struct rect cover(struct rect a, struct rect b)
{
    int x = min(a.x, b.x), y = min(a.y, b.y);
    return (struct rect){x, y, max(a.x + a.w, b.x + b.w) - x, max(a.y + a.h, b.y + b.h) - y};
}

static struct rect titlebar(struct rect frame)
{
    return (struct rect){frame.x, frame.y, frame.w, TITLE_HEIGHT};
}

static struct rect close_button(struct rect frame)
{
    return (struct rect){frame.x + frame.w - 24, frame.y + 3, 21, 16};
}

static struct rect content(const struct window *w)
{
    struct rect frame = w->frame;
    return (struct rect){frame.x + 1, frame.y + TITLE_HEIGHT, w->width,
                         frame.h - TITLE_HEIGHT - 1};
}

static struct window *lookup(struct desktop *d, unsigned id)
{
    for (unsigned i = 0; id && i < d->count; ++i)
        if (d->windows[i].id == id)
            return &d->windows[i];
    return NULL;
}

static bool equals(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static void fill(struct desktop *d, struct rect region, unsigned color)
{
    struct rect r = intersect(region, d->clip);
    if (!r.w)
        return;
    for (int y = r.y; y < r.y + r.h; ++y) {
        unsigned *row = d->pixels + (y - d->clip.y) * d->clip.w + r.x - d->clip.x;
        for (int x = 0; x < r.w; ++x)
            row[x] = color;
    }
}

static void label(struct desktop *d, int x, int y, const char *s, int scale, unsigned color, int limit)
{
    for (int i = 0; s[i] && i < limit; ++i) {
        unsigned char c = s[i];
        if (c < ' ' || c >= 127)
            c = '?';
        int left = x + i * (GLYPH_WIDTH + 1) * scale;
        if (!intersect(d->clip, (struct rect){left, y, GLYPH_WIDTH * scale, GLYPH_HEIGHT * scale}).w)
            continue;
        for (int row = 0; row < GLYPH_HEIGHT; ++row)
            for (int col = 0; col < GLYPH_WIDTH; ++col)
                if (desktop_font[c - ' '][row] & (1u << (GLYPH_WIDTH - 1 - col)))
                    fill(d, (struct rect){left + col * scale, y + row * scale, scale, scale}, color);
    }
}

static void draw_pointer(struct desktop *d)
{
    static const char *const arrow[CURSOR_SIZE] = {
        "#", "##", "#.#", "#..#", "#...#", "#....#", "#.....#", "#......#",
        "#.......#", "#....#####", "#..#..#", "#.# #..#", "##  #..#", "#    #..#", "     #..#", "      ##",
    };
    for (int y = 0; y < CURSOR_SIZE; ++y)
        for (int x = 0; arrow[y][x]; ++x)
            if (arrow[y][x] != ' ')
                fill(d, (struct rect){d->mouse_x + x, d->mouse_y + y, 1, 1}, arrow[y][x] == '#' ? INK : PAPER);
}

static void draw_window(struct desktop *d, const struct window *w)
{
    struct rect area = content(w);
    struct rect clipped = intersect(area, d->clip);
    struct rect title = titlebar(w->frame);
    struct rect close = close_button(w->frame);
    fill(d, title, w->id == d->focused ? ACCENT : INACTIVE);
    label(d, title.x + 9, title.y + 7, w->title, 1, PAPER, max(0, (title.w - 36) / 6));
    fill(d, close, CLOSE);
    label(d, close.x + 8, close.y + 5, "x", 1, PAPER, 1);
    fill(d, (struct rect){w->frame.x, area.y, 1, area.h}, EDGE);
    int pad = w->frame.w - area.w - 2;
    fill(d, (struct rect){area.x + area.w, area.y, pad, area.h}, BACKGROUND);
    fill(d, (struct rect){area.x + area.w + pad, area.y, 1, area.h}, EDGE);
    fill(d, (struct rect){w->frame.x, area.y + area.h, w->frame.w, 1}, EDGE);
    if (!clipped.w || !clipped.h)
        return;

    unsigned *pixels = d->pixels + (clipped.y - d->clip.y) * d->clip.w + clipped.x - d->clip.x;
    struct solin_window_pixels request = {
        {clipped.x - area.x, clipped.y - area.y, clipped.w, clipped.h}, pixels, d->clip.w,
    };
    /* A client can die between two bands. Its removal event redraws the overlap. */
    window_call(SOLIN_WINDOW_MANAGER_PIXELS, w->id, (unsigned long)&request, 0);
}

static void draw(struct desktop *d)
{
    fill(d, (struct rect){0, 0, WIDTH, HEIGHT}, BACKGROUND);
    fill(d, (struct rect){0, 0, WIDTH, BAR}, HEADER);
    fill(d, (struct rect){16, 22, 4, 33}, HINT);
    label(d, 31, 28, "Hello from Solin", 3, PAPER, 30);
    for (unsigned i = 0; i < APP_COUNT; ++i) {
        struct rect r = apps[i].button;
        if (r.w && (i != XEYES || d->xeyes_available)) {
            fill(d, r, LAUNCHER);
            label(d, r.x + 9, r.y + 12, apps[i].label, 1, PAPER, 12);
        }
    }
    for (unsigned i = 0; i < d->count; ++i)
        draw_window(d, &d->windows[i]);
    draw_pointer(d);
}

static bool repaint(struct desktop *d, struct rect region)
{
    struct rect r = intersect(region, (struct rect){0, 0, WIDTH, HEIGHT});
    if (r.w) {
        for (int y = r.y; y < r.y + r.h; y += BAND) {
            d->clip = (struct rect){r.x, y, r.w, min(BAND, r.y + r.h - y)};
            draw(d);
            if (display_present(r.x, y, r.w, d->clip.h, d->pixels, r.w) < 0)
                return false;
        }
    }
    return true;
}

static void send(unsigned id, solin_gui_event_t event)
{
    if (id)
        window_call(SOLIN_WINDOW_MANAGER_SEND, id, (unsigned long)&event, 0);
}

static void place(const struct window *w)
{
    struct rect r = content(w);
    struct solin_window_position position = {r.x, r.y};
    window_call(SOLIN_WINDOW_MANAGER_PLACE, w->id, (unsigned long)&position, 0);
}

static unsigned resize_hit(const struct window *w, int x, int y)
{
    if (!w->minimum.width)
        return 0;
    struct rect r = intersect(w->frame, (struct rect){0, BAR, WIDTH, HEIGHT - BAR});
    if (!contains(r, x, y))
        return 0;
    unsigned edges = 0;
    if (x < r.x + RESIZE_MARGIN)
        edges |= WEST;
    else if (x >= r.x + r.w - RESIZE_MARGIN)
        edges |= EAST;
    if (y < r.y + RESIZE_MARGIN)
        edges |= NORTH;
    else if (y >= r.y + r.h - RESIZE_MARGIN)
        edges |= SOUTH;
    return edges;
}

static void resize(struct desktop *d, struct window *w, int x, int y)
{
    struct rect frame = d->drag_frame;
    unsigned edges = d->resize_edges;
    int dx = x - d->drag_dx, dy = y - d->drag_dy;
    int width = d->drag_width;
    if (edges & (WEST | EAST)) {
        int room = edges & WEST ? frame.x + frame.w : WIDTH - frame.x;
        int limit = min(WIDTH, max(width, room - 2));
        width = max(w->minimum.width, min(limit, width + (edges & WEST ? -dx : dx)));
        int old_width = frame.w;
        frame.w = max(MIN_FRAME_WIDTH, width + 2);
        if (edges & WEST)
            frame.x += old_width - frame.w;
    }
    if (edges & (NORTH | SOUTH)) {
        int room = edges & NORTH ? frame.y + frame.h - BAR : HEIGHT - frame.y;
        int limit = min(HEIGHT, max(frame.h, room));
        int old_height = frame.h;
        frame.h = max((int)w->minimum.height + TITLE_HEIGHT + 1,
                      min(limit, frame.h + (edges & NORTH ? -dy : dy)));
        if (edges & NORTH)
            frame.y += old_height - frame.h;
    }
    if (width == w->width && frame.h == w->frame.h)
        return;
    struct solin_window_geometry geometry = {
        {frame.x + 1, frame.y + TITLE_HEIGHT},
        {width, frame.h - TITLE_HEIGHT - 1},
    };
    if (window_call(SOLIN_WINDOW_MANAGER_RESIZE, w->id, (unsigned long)&geometry, 0) >= 0) {
        w->frame = frame;
        w->width = width;
    }
}

static bool focus(struct desktop *d, unsigned id)
{
    if (d->focused == id && (!id || (d->count && d->windows[d->count - 1].id == id)))
        return true;
    struct window *target = lookup(d, id);
    struct window *previous = lookup(d, d->focused);
    struct rect previous_title = previous ? titlebar(previous->frame) : (struct rect){0};
    if (d->focused != id) {
        send(d->focused, (solin_gui_event_t){.type = SOLIN_WINDOW_FOCUS, .value = SOLIN_GUI_RELEASE});
        d->focused = id;
        send(id, (solin_gui_event_t){.type = SOLIN_WINDOW_FOCUS, .value = SOLIN_GUI_PRESS});
    }
    if (target) {
        struct window raised = *target;
        for (struct window *w = target; w + 1 < d->windows + d->count; ++w)
            *w = *(w + 1);
        d->windows[d->count - 1] = raised;
        if (!repaint(d, raised.frame))
            return false;
    }
    return repaint(d, previous_title);
}

static bool add(struct desktop *d, const struct solin_window_manager_event *event)
{
    if (d->count == SOLIN_WINDOW_MAX)
        return false;
    const struct solin_window_open *window = &event->window;
    struct window *w = &d->windows[d->count++];
    w->id = event->id;
    w->width = window->width;
    w->minimum = event->minimum;
    for (unsigned i = 0; i < sizeof(w->title); ++i)
        w->title[i] = window->title[i];

    struct rect frame = {341, 219, max(MIN_FRAME_WIDTH, w->width + 2),
                         window->height + TITLE_HEIGHT + 1};
    if (equals(w->title, apps[EDITOR].title)) {
        frame.x = -1;
        frame.y = BAR;
    } else if (equals(w->title, apps[TERMINAL].title)) {
        frame.x = 85;
        frame.y = 130;
    } else {
        frame.x = max(0, min(frame.x, WIDTH - frame.w));
        frame.y = max(BAR, min(frame.y, HEIGHT - frame.h));
    }
    w->frame = frame;
    place(w);
    return focus(d, w->id);
}

static bool remove_window(struct desktop *d, unsigned id)
{
    struct window *w = lookup(d, id);
    if (!w)
        return true;
    struct rect old = w->frame;
    for (; w + 1 < d->windows + d->count; ++w)
        *w = *(w + 1);
    --d->count;
    if (d->dragged == id)
        d->dragged = 0;
    if (d->capture == id) {
        d->capture = 0;
        d->capture_buttons = 0;
    }
    if (d->focused == id) {
        d->focused = 0;
        if (d->count && !focus(d, d->windows[d->count - 1].id))
            return false;
    }
    return repaint(d, old);
}

static bool repaint_surface(struct desktop *d, unsigned id, struct solin_window_rect damage)
{
    struct window *w = lookup(d, id);
    if (!w)
        return true;
    struct rect area = content(w);
    return repaint(d, (struct rect){area.x + (int)damage.x, area.y + (int)damage.y,
                                    damage.width, damage.height});
}

static void reap(struct desktop *d)
{
    for (unsigned i = 0; i < APP_COUNT; ++i) {
        if (d->children[i] > 0) {
            int status;
            if (process_wait(d->children[i], &status, SOLIN_WAIT_NOHANG) != 0)
                d->children[i] = 0;
        }
    }
}

static bool launch(struct desktop *d, enum application app)
{
    const char *path = apps[app].path;
    if (app != XSERVER) {
        for (unsigned i = 0; i < d->count; ++i)
            if (equals(d->windows[i].title, apps[app].title))
                return focus(d, d->windows[i].id);
    }
    if (d->children[app] > 0)
        return true;
    if (app == XEYES && !launch(d, XSERVER))
        return false;
    const char *const args[] = {path, "-display", "127.0.0.1:0", "+shape"};
    const struct solin_spawn_options options = {-1, 1, 2, 0, 0};
    long pid = process_spawn(path, app == XEYES ? 4 : 1, args, &options);
    if (pid > 0)
        d->children[app] = pid;
    else if (app != XSERVER)
        print("desktop: application could not start.\n");
    return true;
}

static unsigned hit(struct desktop *d, int x, int y)
{
    for (unsigned i = d->count; i > 0; --i)
        if (contains(d->windows[i - 1].frame, x, y))
            return d->windows[i - 1].id;
    return 0;
}

static void send_pointer(struct desktop *d, unsigned id, solin_gui_event_t event)
{
    const struct window *w = lookup(d, id);
    if (w) {
        struct rect area = content(w);
        event.x -= area.x;
        event.y -= area.y;
        send(id, event);
    }
}

static bool move_pointer(struct desktop *d, int x, int y)
{
    if (x == d->mouse_x && y == d->mouse_y)
        return true;
    struct rect old = {d->mouse_x, d->mouse_y, CURSOR_SIZE, CURSOR_SIZE};
    struct rect now = {x, y, CURSOR_SIZE, CURSOR_SIZE};
    d->mouse_x = x;
    d->mouse_y = y;
    struct window *drag = lookup(d, d->dragged);
    if (drag) {
        struct rect former = drag->frame;
        if (d->resize_edges) {
            resize(d, drag, x, y);
        } else {
            drag->frame.x = max(32 - former.w, min(WIDTH - 32, x - d->drag_dx));
            drag->frame.y = max(BAR, min(HEIGHT - TITLE_HEIGHT, y - d->drag_dy));
            place(drag);
        }
        return repaint(d, cover(cover(former, drag->frame), cover(old, now)));
    }
    return repaint(d, old) && repaint(d, now);
}

static bool pointer_button(struct desktop *d, solin_gui_event_t event)
{
    unsigned bit = 1u << (event.key - 1);
    bool primary = event.key == SOLIN_GUI_BUTTON_PRIMARY;
    if (event.value == SOLIN_GUI_RELEASE) {
        if (primary)
            d->dragged = 0;
        if (d->capture_buttons & bit) {
            send_pointer(d, d->capture, event);
            d->capture_buttons &= ~bit;
            if (!d->capture_buttons)
                d->capture = 0;
        }
        return true;
    }
    if (d->dragged)
        return true;
    if (d->capture) {
        d->capture_buttons |= bit;
        send_pointer(d, d->capture, event);
        return true;
    }
    unsigned id = hit(d, event.x, event.y);
    if (!id && primary) {
        for (unsigned i = 0; i < APP_COUNT; ++i)
            if ((i != XEYES || d->xeyes_available) && contains(apps[i].button, event.x, event.y))
                return launch(d, i);
    }
    if (!focus(d, id))
        return false;
    const struct window *w = lookup(d, id);
    if (!w)
        return true;
    unsigned edges = primary ? resize_hit(w, event.x, event.y) : 0;
    if (primary && contains(close_button(w->frame), event.x, event.y)) {
        send(id, (solin_gui_event_t){.type = SOLIN_WINDOW_CLOSE, .value = SOLIN_GUI_PRESS});
    } else if (edges) {
        d->dragged = id;
        d->resize_edges = edges;
        d->drag_frame = w->frame;
        d->drag_width = w->width;
        d->drag_dx = event.x;
        d->drag_dy = event.y;
    } else if (contains(content(w), event.x, event.y)) {
        d->capture = id;
        d->capture_buttons |= bit;
        send_pointer(d, id, event);
    } else if (primary && contains(titlebar(w->frame), event.x, event.y)) {
        d->dragged = id;
        d->resize_edges = 0;
        d->drag_dx = event.x - w->frame.x;
        d->drag_dy = event.y - w->frame.y;
    }
    return true;
}

static bool executable(const char *path)
{
    struct solin_file_info info;
    return file_stat(path, &info, SOLIN_FILE_SELF) >= 0 && info.kind == SOLIN_FILE_EXECUTABLE;
}

static bool hardware(struct desktop *d, solin_gui_event_t event)
{
    if (event.type == SOLIN_GUI_KEY) {
        send(d->focused, event);
        return true;
    }
    if (!move_pointer(d, event.x, event.y))
        return false;
    if (event.type == SOLIN_GUI_BUTTON)
        return pointer_button(d, event);
    if (!d->dragged) {
        unsigned id = d->capture ? d->capture : hit(d, event.x, event.y);
        const struct window *w = lookup(d, id);
        if (d->capture || (w && contains(content(w), event.x, event.y)))
            send_pointer(d, id, event);
    }
    return true;
}

int main(void)
{
    struct desktop *d = &desktop;
    if (window_call(SOLIN_WINDOW_CLAIM, 0, 0, 0) < 0) {
        print("desktop: display session unavailable.\n");
        return 1;
    }
    d->pixels = user_alloc(WIDTH * BAND * sizeof(*d->pixels));
    if (!d->pixels) {
        print("desktop: out of memory.\n");
        return 1;
    }
    d->xeyes_available = executable(apps[XEYES].path);
    bool xserver_available = d->xeyes_available || executable("/bin/xmessage") || executable("/bin/xterm");
    if (!repaint(d, (struct rect){0, 0, WIDTH, HEIGHT}) || !launch(d, EDITOR) ||
        (xserver_available && !launch(d, XSERVER)))
        return 1;

    struct solin_window_manager_event event;
    bool running = true;
    while (running && window_call(SOLIN_WINDOW_MANAGER_EVENT, 0, (unsigned long)&event, 0) > 0) {
        reap(d);
        switch (event.type) {
        case SOLIN_WINDOW_ADDED: running = add(d, &event); break;
        case SOLIN_WINDOW_REMOVED: running = remove_window(d, event.id); break;
        case SOLIN_WINDOW_DAMAGE: running = repaint_surface(d, event.id, event.damage); break;
        case SOLIN_WINDOW_HARDWARE: running = hardware(d, event.input); break;
        }
    }
    print("desktop: graphics session ended.\n");
    return 1;
}
