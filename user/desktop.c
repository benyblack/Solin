#include "window.h"
#include "graphics.h"
#include "desktop_session.h"
#include "desktop_settings.h"
#include "native_font.h"
#include <stddef.h>

enum {
    BAND = 128, BAR = 68, TITLE_HEIGHT = 22, CURSOR_SIZE = 16,
    MIN_FRAME_WIDTH = 52, MIN_RESIZABLE_FRAME_WIDTH = 76,
    RESIZE_MARGIN = 4, MENU_ROWS = 12, MENU_ROW_HEIGHT = 24,
    TASK_MARGIN = 16, TASK_GAP = 4, TASK_HEIGHT = 18,
    TASK_TEXT_PADDING = 12, TASK_MIN_WIDTH = 52,
};

enum resize_edge { WEST = 1, EAST = 2, NORTH = 4, SOUTH = 8 };

enum color {
    BACKGROUND = 0xe9eeec, HEADER = 0x182e35, PAPER = 0xffffff,
    INK = 0x172b32, EDGE = 0x789190, ACCENT = 0x17675d, HINT = 0xa6c8c0,
    LAUNCHER = 0x29454b, INACTIVE = 0x506267, CLOSE = 0x923b28,
};

enum application { EDITOR, TERMINAL, XSERVER, XEYES, APP_COUNT };

enum texture {
    GPU_BACKGROUND = 1, GPU_EDGE, GPU_TOOLBAR, GPU_MENU, GPU_POINTER,
    GPU_TITLE_BASE, GPU_SURFACE_BASE = GPU_TITLE_BASE + SOLIN_WINDOW_MAX,
};

struct rect { int x, y, w, h; };

static const struct rect applications_button = {231, 51, 114, 16};

static const struct {
    const char *path, *title, *label;
    struct rect button;
} apps[APP_COUNT] = {
    [EDITOR] = {"/bin/editor", "Files and Editor", "Files", {353, 22, 87, 30}},
    [TERMINAL] = {"/bin/terminal", "Terminal", "Terminal", {447, 22, 87, 30}},
    [XSERVER] = {"/bin/xserver", "", "", {0, 0, 0, 0}},
    [XEYES] = {"/bin/xeyes", "xeyes", "Xeyes", {541, 22, 82, 30}},
};

static const struct {
    const char *path, *title;
} stock_session_apps[SESSION_APP_COUNT] = {
    [SESSION_EDITOR] = {"/bin/editor", "Files and Editor"},
    [SESSION_TERMINAL] = {"/bin/terminal", "Terminal"},
    [SESSION_XEYES] = {"/bin/xeyes", "xeyes"},
    [SESSION_TRIANGLE] = {"/bin/triangle", "Triangle"},
    [SESSION_CHECKER] = {"/bin/checker", "Checkerboard"},
    [SESSION_BREAKOUT] = {"/bin/breakout", "Breakout"},
    [SESSION_MOVIE] = {"/bin/movie", "Movie Player"},
};

struct window_launch {
    long pid;
    unsigned tag;
    struct desktop_session_launch app;
};

struct window {
    unsigned id, popup_parent, popup_flags;
    int width;
    struct solin_display_size minimum;
    struct rect frame, restore_frame, normal_frame;
    int restore_width, normal_width;
    unsigned texture_slot;
    int texture_width, texture_height, title_width;
    bool title_focused, fullscreen, minimized, maximized;
    char title[SOLIN_WINDOW_TITLE_MAX];
    bool session_known;
    struct desktop_session_launch session_launch;
};

static struct desktop {
    unsigned *pixels;
    int width, height, gpu;
    unsigned fullscreen, gpu_frame;
    bool toolbar_open, toolbar_uploaded, menu_uploaded, atomic_scanout;
    struct rect clip;
    struct window windows[SOLIN_WINDOW_MAX];
    struct window popups[SOLIN_WINDOW_POPUP_MAX];
    unsigned count, focused, dragged, capture, capture_buttons;
    unsigned hovered;
    unsigned resize_edges;
    bool xeyes_available;
    enum desktop_text_size text_size;
    long children[APP_COUNT];
    bool menu_open, menu_more, menu_error, menu_save_error;
    unsigned menu_start, menu_count;
    int menu_selection;
    struct {
        char entry[SOLIN_COMPONENT_MAX];
        char label[DESKTOP_APP_NAME_MAX];
    } menu[MENU_ROWS];
    unsigned alt_keys, switch_count, switch_index, switch_order[SOLIN_WINDOW_MAX];
    bool switch_tab;
    int mouse_x, mouse_y, drag_dx, drag_dy;
    struct rect drag_frame;
    int drag_width;
    bool session_supported;
    struct desktop_session session;
    struct window_launch pending[SOLIN_WINDOW_MAX];
    struct window_launch restoring;
    const struct desktop_session_window *restore_window;
    unsigned restored_id;
} desktop = {.gpu = -1};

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

static struct rect minimize_button(struct rect frame)
{
    struct rect button = close_button(frame);
    button.x -= 23;
    return button;
}

static struct rect maximize_button(struct rect frame)
{
    struct rect button = minimize_button(frame);
    button.x -= 23;
    return button;
}

static struct rect content(const struct window *w)
{
    struct rect frame = w->frame;
    if (w->fullscreen || w->popup_parent)
        return frame;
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

static struct window *find_popup(struct desktop *d, unsigned id)
{
    for (unsigned i = 0; id && i < SOLIN_WINDOW_POPUP_MAX; ++i)
        if (d->popups[i].id == id)
            return &d->popups[i];
    return NULL;
}

static bool popup_visible(const struct desktop *d, const struct window *w)
{
    return w->id && w->popup_parent == d->focused;
}

static unsigned pointer_popup(const struct desktop *d)
{
    unsigned id = 0;
    for (unsigned i = 0; i < SOLIN_WINDOW_POPUP_MAX; ++i) {
        const struct window *w = &d->popups[i];
        if (popup_visible(d, w) && !(w->popup_flags & SOLIN_POPUP_POINTER_PASSTHROUGH) && w->id > id)
            id = w->id;
    }
    return id;
}

static const struct window *front_window(const struct desktop *d)
{
    for (unsigned i = d->count; i > 0; --i)
        if (!d->windows[i - 1].minimized)
            return &d->windows[i - 1];
    return NULL;
}

static struct rect taskbar(const struct desktop *d)
{
    return (struct rect){TASK_MARGIN, 2, d->width - 2 * TASK_MARGIN, TASK_HEIGHT};
}

static const struct native_font *ui_font(const struct desktop *d)
{
    return d->text_size == DESKTOP_TEXT_LARGE ? &native_font_term_large : &native_font_ui_compact;
}

static struct rect task_button(const struct desktop *d, const struct window *w)
{
    struct rect bar = taskbar(d);
    int available = bar.w + TASK_GAP;
    int share = available / d->count;
    const int advance = ui_font(d)->advance;
    int preferred[SOLIN_WINDOW_MAX];
    for (unsigned i = 0; i < d->count; ++i)
        preferred[i] = TASK_GAP + max(TASK_MIN_WIDTH,
            (int)strlen(d->windows[i].title) * advance + TASK_TEXT_PADDING);

    /* Divide the width left by shorter titles among the remaining tasks. */
    for (;;) {
        int used = 0, flexible = 0;
        for (unsigned i = 0; i < d->count; ++i) {
            used += min(share, preferred[i]);
            flexible += preferred[i] > share;
        }
        if (!flexible || available - used < flexible)
            break;
        share += (available - used) / flexible;
    }

    struct rect button = {bar.x, bar.y, 0, bar.h};
    for (unsigned i = 0; i < d->count; ++i) {
        const struct window *task = &d->windows[i];
        int step = min(share, preferred[i]);
        if (task == w)
            button.w = step - TASK_GAP;
        else if (task->texture_slot < w->texture_slot)
            button.x += step;
    }
    return button;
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

static struct rect launcher_button(const struct desktop *d)
{
    if (d->text_size == DESKTOP_TEXT_LARGE)
        return (struct rect){219, 49, 126, 18};
    return applications_button;
}

static void font_label(struct desktop *d, const struct native_font *font, struct rect bounds, int x,
                       const char *s, unsigned color, unsigned background, int width)
{
    int advance = font->advance, height = font->height;
    int y = bounds.y + (bounds.h - height) / 2;
    int count = max(0, width) / advance;
    bool shortened = strlen(s) > (unsigned)count;
    for (int i = 0; i < count && s[i]; ++i) {
        unsigned char c = shortened && i + 3 >= count ? '.' : (unsigned char)s[i];
        const unsigned char *glyph = native_font_glyph(font, c);
        int left = x + i * advance;
        struct rect glyph_area = intersect((struct rect){left, y, advance, height}, d->clip);
        for (int py = glyph_area.y; py < glyph_area.y + glyph_area.h; ++py) {
            unsigned *line = d->pixels + (py - d->clip.y) * d->clip.w;
            for (int px = glyph_area.x; px < glyph_area.x + glyph_area.w; ++px) {
                unsigned coverage = native_font_coverage(font, glyph, py - y, px - left);
                if (coverage)
                    line[px - d->clip.x] = native_font_blend(color, background, coverage);
            }
        }
    }
}

static void ui_label(struct desktop *d, struct rect bounds, int x, const char *s,
                     unsigned color, unsigned background, int width)
{
    font_label(d, ui_font(d), bounds, x, s, color, background, width);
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

static long read_surface(struct desktop *d, const struct window *w, struct rect area,
                         struct rect clipped, unsigned flags)
{
    unsigned *pixels = d->pixels + (clipped.y - d->clip.y) * d->clip.w + clipped.x - d->clip.x;
    struct solin_window_pixels request = {
        {clipped.x - area.x, clipped.y - area.y, clipped.w, clipped.h}, pixels, d->clip.w,
    };
    /* A client can die between two bands. Its removal event redraws the overlap. */
    return window_call(SOLIN_WINDOW_MANAGER_PIXELS, w->id, (unsigned long)&request, flags);
}

static void draw_title(struct desktop *d, const struct window *w)
{
    struct rect title = titlebar(w->frame);
    struct rect close = close_button(w->frame);
    struct rect minimize = minimize_button(w->frame);
    struct rect maximize = maximize_button(w->frame);
    int controls = w->minimum.width ? maximize.x : minimize.x;
    unsigned background = w->id == d->focused ? ACCENT : INACTIVE;
    fill(d, title, background);
    ui_label(d, title, title.x + 9, w->title, PAPER, background, controls - title.x - 12);
    fill(d, minimize, LAUNCHER);
    fill(d, (struct rect){minimize.x + 7, minimize.y + 10, 7, 1}, PAPER);
    if (w->minimum.width) {
        fill(d, maximize, LAUNCHER);
        if (w->maximized) {
            fill(d, (struct rect){maximize.x + 9, maximize.y + 4, 6, 5}, PAPER);
            fill(d, (struct rect){maximize.x + 10, maximize.y + 5, 4, 3}, LAUNCHER);
        }
        int x = maximize.x + 7, y = maximize.y + (w->maximized ? 7 : 5);
        fill(d, (struct rect){x, y, 7, 6}, PAPER);
        fill(d, (struct rect){x + 1, y + 1, 5, 4}, LAUNCHER);
    }
    fill(d, close, CLOSE);
    for (int i = 0; i < 7; ++i) {
        fill(d, (struct rect){close.x + 7 + i, close.y + 4 + i, 1, 1}, PAPER);
        fill(d, (struct rect){close.x + 13 - i, close.y + 4 + i, 1, 1}, PAPER);
    }
}

static void draw_window(struct desktop *d, const struct window *w)
{
    struct rect area = content(w);
    struct rect clipped = intersect(area, d->clip);
    draw_title(d, w);
    fill(d, (struct rect){w->frame.x, area.y, 1, area.h}, EDGE);
    int pad = w->frame.w - area.w - 2;
    fill(d, (struct rect){area.x + area.w, area.y, pad, area.h}, BACKGROUND);
    fill(d, (struct rect){area.x + area.w + pad, area.y, 1, area.h}, EDGE);
    fill(d, (struct rect){w->frame.x, area.y + area.h, w->frame.w, 1}, EDGE);
    if (!clipped.w || !clipped.h)
        return;

    read_surface(d, w, area, clipped, 0);
}

static void draw_popups(struct desktop *d)
{
    for (unsigned i = 0; i < SOLIN_WINDOW_POPUP_MAX; ++i) {
        const struct window *w = &d->popups[i];
        struct rect clipped = intersect(w->frame, d->clip);
        if (popup_visible(d, w) && clipped.w && clipped.h)
            read_surface(d, w, w->frame, clipped, 0);
    }
}

static int menu_width(const struct desktop *d)
{
    return d->text_size == DESKTOP_TEXT_LARGE ? 306 : 252;
}

static struct rect menu_row(const struct desktop *d, unsigned index)
{
    return (struct rect){launcher_button(d).x + 1, BAR + 1 + index * MENU_ROW_HEIGHT,
                         menu_width(d) - 2, MENU_ROW_HEIGHT};
}

static unsigned menu_content_rows(const struct desktop *d)
{
    return max(1, d->menu_count) + (d->menu_start || d->menu_more) + d->menu_error + d->menu_save_error;
}

static struct rect size_choice(const struct desktop *d, enum desktop_text_size size)
{
    struct rect row = menu_row(d, menu_content_rows(d));
    int step = row.w / 3;
    return (struct rect){row.x + step * (1 + size), row.y + 2, step - 3, row.h - 4};
}

static struct rect menu_panel(const struct desktop *d)
{
    return (struct rect){launcher_button(d).x, BAR, menu_width(d),
                         2 + (menu_content_rows(d) + 1) * MENU_ROW_HEIGHT};
}

static void draw_menu(struct desktop *d)
{
    if (!d->menu_open)
        return;
    struct rect panel = menu_panel(d);
    fill(d, panel, EDGE);
    fill(d, (struct rect){panel.x + 1, panel.y + 1, panel.w - 2, panel.h - 2}, LAUNCHER);
    for (unsigned i = 0; i < d->menu_count; ++i) {
        struct rect row = menu_row(d, i);
        unsigned background = (int)i == d->menu_selection ? ACCENT : LAUNCHER;
        if (background == ACCENT)
            fill(d, row, background);
        ui_label(d, row, row.x + 10, d->menu[i].label, PAPER, background, row.w - 20);
    }
    if (!d->menu_count) {
        struct rect row = menu_row(d, 0);
        ui_label(d, row, row.x + 10, "No applications installed", HINT, LAUNCHER, row.w - 20);
    }
    struct rect footer = menu_row(d, max(1, d->menu_count));
    if (d->menu_start || d->menu_more) {
        if (d->menu_start)
            ui_label(d, footer, footer.x + 10, "< Previous", PAPER, LAUNCHER, footer.w / 2 - 20);
        if (d->menu_more) {
            int margin = d->text_size == DESKTOP_TEXT_LARGE ? 64 : 57;
            ui_label(d, footer, footer.x + footer.w - margin, "Next >", PAPER, LAUNCHER, margin);
        }
        footer.y += MENU_ROW_HEIGHT;
    }
    if (d->menu_error) {
        ui_label(d, footer, footer.x + 10, "Application could not start", PAPER, LAUNCHER, footer.w - 20);
        footer.y += MENU_ROW_HEIGHT;
    }
    if (d->menu_save_error) {
        ui_label(d, footer, footer.x + 10, "Could not save text size", PAPER, LAUNCHER, footer.w - 20);
        footer.y += MENU_ROW_HEIGHT;
    }
    fill(d, (struct rect){footer.x, footer.y, footer.w, 1}, EDGE);
    ui_label(d, footer, footer.x + 10, "Text size", PAPER, LAUNCHER, footer.w / 3 - 10);
    for (unsigned size = DESKTOP_TEXT_COMPACT; size <= DESKTOP_TEXT_LARGE; ++size) {
        struct rect button = size_choice(d, size);
        struct rect interior = button;
        unsigned background = size == (unsigned)d->text_size ? ACCENT : HEADER;
        if (d->menu_selection == (int)(d->menu_count + size)) {
            fill(d, button, HINT);
            interior = (struct rect){button.x + 1, button.y + 1, button.w - 2, button.h - 2};
        }
        fill(d, interior, background);
        ui_label(d, button, button.x + 6,
                 size == DESKTOP_TEXT_COMPACT ? "Compact" : "Large", PAPER, background, button.w - 12);
    }
}

static void draw_toolbar(struct desktop *d)
{
    fill(d, (struct rect){0, 0, d->width, BAR}, HEADER);
    for (unsigned i = 0; i < d->count; ++i) {
        const struct window *w = &d->windows[i];
        struct rect r = task_button(d, w);
        unsigned background = w->id == d->focused ? ACCENT : LAUNCHER;
        if (w->minimized) {
            fill(d, r, EDGE);
            fill(d, (struct rect){r.x + 1, r.y + 1, r.w - 2, r.h - 2}, HEADER);
        } else {
            fill(d, r, background);
        }
        ui_label(d, r, r.x + 7, w->title, w->minimized ? HINT : PAPER,
                 w->minimized ? HEADER : background, r.w - TASK_TEXT_PADDING);
    }
    fill(d, (struct rect){16, 22, 4, 33}, HINT);
    font_label(d, &native_font_editor_large, (struct rect){31, 22, 310, 32}, 31,
               "Hello from Solin", PAPER, HEADER, 310);
    struct rect applications = launcher_button(d);
    unsigned background = d->menu_open ? ACCENT : LAUNCHER;
    fill(d, applications, background);
    ui_label(d, applications, applications.x + 9, "Applications", PAPER, background, applications.w - 18);
    for (unsigned i = 0; i < APP_COUNT; ++i) {
        struct rect r = apps[i].button;
        if (r.w && (i != XEYES || d->xeyes_available)) {
            fill(d, r, LAUNCHER);
            ui_label(d, r, r.x + 9, apps[i].label, PAPER, LAUNCHER, r.w - 15);
        }
    }
}

static void draw(struct desktop *d)
{
    if (d->fullscreen) {
        const struct window *front = lookup(d, d->fullscreen);
        struct rect area = content(front);
        if (read_surface(d, front, area, d->clip, SOLIN_WINDOW_READ_OPAQUE) != 1) {
            fill(d, d->clip, 0);
            read_surface(d, front, area, d->clip, 0);
        }
        draw_popups(d);
        return;
    }
    /* Most movie updates fit inside the front window. An opaque band already
       contains its final pixels, so skip painting covered windows and chrome. */
    const struct window *front = front_window(d);
    if (front) {
        struct rect area = content(front);
        struct rect visible = intersect(area, d->clip);
        if (visible.w == d->clip.w && visible.h == d->clip.h &&
            read_surface(d, front, area, visible, SOLIN_WINDOW_READ_OPAQUE) == 1) {
            draw_popups(d);
            draw_menu(d);
            draw_pointer(d);
            return;
        }
    }
    fill(d, d->clip, BACKGROUND);
    draw_toolbar(d);
    for (unsigned i = 0; i < d->count; ++i)
        if (!d->windows[i].minimized)
            draw_window(d, &d->windows[i]);
    draw_popups(d);
    draw_menu(d);
    draw_pointer(d);
}

static int gpu_surface_upload(struct desktop *d, const struct window *w, struct rect r)
{
    for (int y = r.y; y < r.y + r.h; y += BAND) {
        unsigned rows = min(BAND, r.y + r.h - y);
        struct solin_window_pixels request = {{r.x, y, r.w, rows}, d->pixels, r.w};
        if (window_call(SOLIN_WINDOW_MANAGER_PIXELS, w->id, (unsigned long)&request,
                        SOLIN_WINDOW_READ_RAW) < 0)
            return 0; /* The client exited before its removal event arrived. */
        for (unsigned i = 0; i < (unsigned)r.w * rows; ++i) {
            unsigned pixel = d->pixels[i];
            d->pixels[i] = pixel == SOLIN_WINDOW_TRANSPARENT ? 0 : pixel | 0xff000000u;
        }
        if (graphics_update(d->gpu, GPU_SURFACE_BASE + w->texture_slot, GRAPHICS_BGRA,
                            r.x, y, r.w, rows, d->pixels, r.w * sizeof(*d->pixels)) < 0)
            return -1;
    }
    return 1;
}

static int gpu_upload_chrome(struct desktop *d, unsigned texture)
{
    unsigned count = d->clip.w * d->clip.h;
    for (unsigned i = 0; i < count; ++i) {
        unsigned pixel = d->pixels[i];
        d->pixels[i] = pixel == SOLIN_WINDOW_TRANSPARENT ? 0 : pixel | 0xff000000u;
    }
    return graphics_upload(d->gpu, texture, GRAPHICS_BGRA, d->clip.w, d->clip.h, d->pixels);
}

static int gpu_menu(struct desktop *d, struct rect panel)
{
    if (graphics_create(d->gpu, GPU_MENU, GRAPHICS_BGRA, panel.w, panel.h) < 0)
        return -1;
    for (int y = 0; y < panel.h; y += BAND) {
        d->clip = (struct rect){panel.x, panel.y + y, panel.w, min(BAND, panel.h - y)};
        draw_menu(d);
        for (int i = 0; i < d->clip.w * d->clip.h; ++i)
            d->pixels[i] |= 0xff000000u;
        if (graphics_update(d->gpu, GPU_MENU, GRAPHICS_BGRA, 0, y, panel.w, d->clip.h,
                            d->pixels, panel.w * sizeof(*d->pixels)) < 0)
            return -1;
    }
    d->menu_uploaded = true;
    return 0;
}

struct gpu_scene {
    struct rect region;
    unsigned count;
    bool shared;
    struct graphics_compositor_layer layers[GRAPHICS_MAX_LAYERS];
};

static bool visible(struct rect area, struct rect region)
{
    struct rect clipped = intersect(area, region);
    return clipped.w && clipped.h;
}

static void gpu_layer(struct gpu_scene *scene, unsigned texture, struct rect area)
{
    if (visible(area, scene->region))
        scene->layers[scene->count++].layer = (struct graphics_layer){
            texture, area.x - scene->region.x, area.y - scene->region.y, area.w, area.h, 255,
        };
}

static bool gpu_window_surface(const struct window *w, struct solin_window_gpu_surface *surface)
{
    return window_call(SOLIN_WINDOW_MANAGER_GPU_SURFACE, w->id, (unsigned long)surface, 0) == 1;
}

static int gpu_window(struct desktop *d, struct gpu_scene *scene, struct window *w)
{
    struct rect area = content(w);
    if (!w->popup_parent && visible(w->frame, scene->region)) {
        struct rect title = titlebar(w->frame);
        unsigned texture = GPU_TITLE_BASE + w->texture_slot;
        if (visible(title, scene->region) &&
            (w->title_width != title.w || w->title_focused != (w->id == d->focused))) {
            d->clip = title;
            draw_title(d, w);
            if (gpu_upload_chrome(d, texture) < 0)
                return -1;
            w->title_width = title.w;
            w->title_focused = w->id == d->focused;
        }
        gpu_layer(scene, texture, title);
        int pad = w->frame.w - area.w - 2;
        gpu_layer(scene, GPU_EDGE, (struct rect){w->frame.x, area.y, 1, area.h});
        gpu_layer(scene, GPU_BACKGROUND, (struct rect){area.x + area.w, area.y, pad, area.h});
        gpu_layer(scene, GPU_EDGE, (struct rect){area.x + area.w + pad, area.y, 1, area.h});
        gpu_layer(scene, GPU_EDGE, (struct rect){w->frame.x, area.y + area.h, w->frame.w, 1});
    }
    if (!visible(area, scene->region))
        return 0;
    struct solin_window_gpu_surface surface;
    if (gpu_window_surface(w, &surface)) {
        gpu_layer(scene, 0, area);
        scene->layers[scene->count - 1].surface = surface;
        scene->shared = true;
        w->texture_width = 0;
        return 0;
    }
    unsigned texture = GPU_SURFACE_BASE + w->texture_slot;
    if (w->texture_width != area.w || w->texture_height != area.h) {
        if (graphics_create(d->gpu, texture, GRAPHICS_BGRA, area.w, area.h) < 0)
            return -1;
        int result = gpu_surface_upload(d, w, (struct rect){0, 0, area.w, area.h});
        if (result <= 0) {
            w->texture_width = 0;
            return result;
        }
        w->texture_width = area.w;
        w->texture_height = area.h;
    }
    gpu_layer(scene, texture, area);
    return 0;
}

static int gpu_present(void *context, unsigned y, unsigned rows, const void *pixels)
{
    const struct rect *r = context;
    return display_present(r->x, r->y + y, r->w, rows, pixels, r->w);
}

static int gpu_draw_scene(struct desktop *d, struct rect region,
                          struct solin_window_gpu_surface *unavailable)
{
    struct gpu_scene scene = {.region = region};
    gpu_layer(&scene, GPU_BACKGROUND, region);
    struct rect toolbar = {0, 0, d->width, BAR};
    if (visible(toolbar, region) && (!d->toolbar_uploaded || d->toolbar_open != d->menu_open)) {
        d->clip = toolbar;
        draw_toolbar(d);
        if (gpu_upload_chrome(d, GPU_TOOLBAR) < 0)
            return -1;
        d->toolbar_uploaded = true;
        d->toolbar_open = d->menu_open;
    }
    gpu_layer(&scene, GPU_TOOLBAR, toolbar);
    for (unsigned i = 0; i < d->count; ++i)
        if (!d->windows[i].minimized && gpu_window(d, &scene, &d->windows[i]) < 0)
            return -1;
    for (unsigned i = 0; i < SOLIN_WINDOW_POPUP_MAX; ++i)
        if (popup_visible(d, &d->popups[i]) && gpu_window(d, &scene, &d->popups[i]) < 0)
            return -1;
    if (d->menu_open) {
        struct rect panel = menu_panel(d);
        if (visible(panel, region) && !d->menu_uploaded && gpu_menu(d, panel) < 0)
            return -1;
        gpu_layer(&scene, GPU_MENU, panel);
    }
    gpu_layer(&scene, GPU_POINTER, (struct rect){d->mouse_x, d->mouse_y, CURSOR_SIZE, CURSOR_SIZE});
    uint32_t frame = UINT32_C(0x80000000) | ++d->gpu_frame;
    if (scene.shared) {
        int result = graphics_composite_chunks(d->gpu, frame, region.x, region.y, region.w, region.h,
                                               scene.layers, scene.count, d->pixels, BAND,
                                               gpu_present, &region);
        if (result > 0)
            *unavailable = scene.layers[result - 1].surface;
        return result;
    }
    struct graphics_layer local[GRAPHICS_MAX_LAYERS];
    for (unsigned i = 0; i < scene.count; ++i)
        local[i] = scene.layers[i].layer;
    return graphics_render_chunks(d->gpu, frame, region.w, region.h,
                                  local, scene.count, d->pixels, BAND,
                                  gpu_present, &region, NULL);
}

static void cpu_compositor(struct desktop *d)
{
    if (d->gpu >= 0) {
        window_call(SOLIN_WINDOW_MANAGER_GPU_ENABLE, 0, 0, 0);
        graphics_close(d->gpu);
    }
    d->gpu = -1;
}

static void init_compositor(struct desktop *d)
{
    d->gpu = graphics_open_compositor();
    if (d->gpu >= 0) {
        unsigned background = BACKGROUND | 0xff000000u, edge = EDGE | 0xff000000u;
        d->clip = (struct rect){d->mouse_x, d->mouse_y, CURSOR_SIZE, CURSOR_SIZE};
        fill(d, d->clip, SOLIN_WINDOW_TRANSPARENT);
        draw_pointer(d);
        if (graphics_upload(d->gpu, GPU_BACKGROUND, GRAPHICS_BGRA, 1, 1, &background) == 0 &&
            graphics_upload(d->gpu, GPU_EDGE, GRAPHICS_BGRA, 1, 1, &edge) == 0 &&
            gpu_upload_chrome(d, GPU_POINTER) == 0) {
            if (graphics_window_probe(d->gpu))
                window_call(SOLIN_WINDOW_MANAGER_GPU_ENABLE, 0, 1, 0);
            return;
        }
    }
    cpu_compositor(d);
}

static bool begin_repaint(const struct desktop *d, struct rect r)
{
    return !d->atomic_scanout || display_frame(SOLIN_DISPLAY_FRAME_BEGIN, r.x, r.y, r.w, r.h) == 0;
}

static bool end_repaint(const struct desktop *d, bool complete)
{
    if (!d->atomic_scanout)
        return complete;
    if (complete && display_frame(SOLIN_DISPLAY_FRAME_COMMIT, 0, 0, 0, 0) == 0)
        return true;
    display_frame(SOLIN_DISPLAY_FRAME_ABORT, 0, 0, 0, 0);
    return false;
}

static int gpu_repaint(struct desktop *d, struct rect region, struct rect screen)
{
    struct solin_window_gpu_surface unavailable;
    int result = gpu_draw_scene(d, region, &unavailable);
    for (unsigned i = 0; result > 0 && i < 2 * SOLIN_WINDOW_MAX; ++i) {
        /* Refreshing a retired texture can advance a window's scene version.
           Repaint the full desktop to publish all of that version together. */
        end_repaint(d, false);
        window_call(SOLIN_WINDOW_MANAGER_GPU_INVALIDATE, unavailable.window,
                    (unsigned long)&unavailable, 0);
        if (!begin_repaint(d, screen))
            return -1;
        result = gpu_draw_scene(d, screen, &unavailable);
    }
    return result;
}

static bool repaint(struct desktop *d, struct rect region)
{
    struct rect screen = {0, 0, d->width, d->height};
    struct rect r = intersect(region, screen);
    if (!r.w || !r.h)
        return true;
    if (!begin_repaint(d, r))
        return false;
    /* A fullscreen surface covers scanout by itself. Copy it in bounded bands
       without a second trip through the host renderer. */
    if (d->gpu >= 0 && !d->fullscreen) {
        if (gpu_repaint(d, r, screen) == 0)
            return end_repaint(d, true);
        end_repaint(d, false);
        cpu_compositor(d);
        r = screen;
        if (!begin_repaint(d, r))
            return false;
    }
    for (int y = r.y; y < r.y + r.h; y += BAND) {
        d->clip = (struct rect){r.x, y, r.w, min(BAND, r.y + r.h - y)};
        draw(d);
        if (display_present(r.x, y, r.w, d->clip.h, d->pixels, r.w) < 0)
            return end_repaint(d, false);
    }
    return end_repaint(d, true);
}

static bool repaint_taskbar(struct desktop *d)
{
    d->toolbar_uploaded = false;
    return repaint(d, taskbar(d));
}

static void send(unsigned id, solin_gui_event_t event)
{
    if (id)
        window_call(SOLIN_WINDOW_MANAGER_SEND, id, (unsigned long)&event, 0);
}

static void notify_text_size(const struct desktop *d, unsigned id)
{
    send(id, (solin_gui_event_t){.type = SOLIN_WINDOW_TEXT_SIZE, .value = d->text_size});
}

static void place(const struct window *w)
{
    struct rect r = content(w);
    struct solin_window_position position = {r.x, r.y};
    window_call(SOLIN_WINDOW_MANAGER_PLACE, w->id, (unsigned long)&position, 0);
}

static unsigned resize_hit(const struct desktop *d, const struct window *w, int x, int y)
{
    if (!w->minimum.width || w->maximized)
        return 0;
    struct rect r = intersect(w->frame, (struct rect){0, BAR, d->width, d->height - BAR});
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

static bool resize_frame(struct window *w, struct rect frame, int width)
{
    struct solin_window_geometry geometry = {
        {frame.x + 1, frame.y + TITLE_HEIGHT},
        {width, frame.h - TITLE_HEIGHT - 1},
    };
    if (window_call(SOLIN_WINDOW_MANAGER_RESIZE, w->id, (unsigned long)&geometry,
                    SOLIN_WINDOW_RESIZE_NORMAL) < 0)
        return false;
    w->frame = frame;
    w->width = width;
    return true;
}

static void resize(struct desktop *d, struct window *w, int x, int y)
{
    struct rect frame = d->drag_frame;
    unsigned edges = d->resize_edges;
    int dx = x - d->drag_dx, dy = y - d->drag_dy;
    int width = d->drag_width;
    if (edges & (WEST | EAST)) {
        int room = edges & WEST ? frame.x + frame.w : d->width - frame.x;
        int limit = min(d->width, max(width, room - 2));
        width = max(w->minimum.width, min(limit, width + (edges & WEST ? -dx : dx)));
        int old_width = frame.w;
        frame.w = max(MIN_RESIZABLE_FRAME_WIDTH, width + 2);
        if (edges & WEST)
            frame.x += old_width - frame.w;
    }
    if (edges & (NORTH | SOUTH)) {
        int room = edges & NORTH ? frame.y + frame.h - BAR : d->height - frame.y;
        int limit = min(d->height, max(frame.h, room));
        int old_height = frame.h;
        frame.h = max((int)w->minimum.height + TITLE_HEIGHT + 1,
                      min(limit, frame.h + (edges & NORTH ? -dy : dy)));
        if (edges & NORTH)
            frame.y += old_height - frame.h;
    }
    if (width == w->width && frame.h == w->frame.h)
        return;
    resize_frame(w, frame, width);
}

static bool toggle_maximize(struct desktop *d, struct window *w)
{
    struct rect old = w->frame;
    int old_width = w->width;
    struct rect frame = w->maximized ? w->normal_frame :
                        (struct rect){0, BAR, d->width, d->height - BAR};
    int width = w->maximized ? w->normal_width : frame.w - 2;
    if (!resize_frame(w, frame, width))
        return true;
    if (!w->maximized) {
        w->normal_frame = old;
        w->normal_width = old_width;
    }
    w->maximized = !w->maximized;
    w->title_width = 0;
    d->dragged = 0;
    return repaint(d, cover(old, frame));
}

static bool change_fullscreen(struct desktop *d, struct window *w, bool enabled)
{
    struct rect frame = enabled ? (struct rect){0, 0, d->width, d->height} : w->restore_frame;
    int width = enabled ? d->width : w->restore_width;
    struct solin_window_geometry geometry = {
        {enabled ? 0 : frame.x + 1, enabled ? 0 : frame.y + TITLE_HEIGHT},
        {width, enabled ? frame.h : frame.h - TITLE_HEIGHT - 1},
    };
    unsigned mode = enabled ? SOLIN_WINDOW_RESIZE_FULLSCREEN : SOLIN_WINDOW_RESIZE_RESTORE;
    if (window_call(SOLIN_WINDOW_MANAGER_RESIZE, w->id, (unsigned long)&geometry, mode) < 0)
        return false;
    if (enabled) {
        w->restore_frame = w->frame;
        w->restore_width = w->width;
        d->menu_open = false;
    }
    d->fullscreen = enabled ? w->id : 0;
    d->dragged = 0;
    w->fullscreen = enabled;
    w->frame = frame;
    w->width = width;
    w->texture_width = 0;
    return true;
}

static bool activate_window(struct desktop *d, unsigned id, bool raise)
{
    if (d->focused == id && (!raise || !id || (d->count && d->windows[d->count - 1].id == id)))
        return true;
    struct window *target = lookup(d, id);
    struct window *previous = lookup(d, d->focused);
    bool restored = previous && previous->fullscreen && change_fullscreen(d, previous, false);
    struct rect previous_title = previous ? titlebar(previous->frame) : (struct rect){0};
    if (d->focused != id) {
        unsigned old_focus = d->focused;
        send(d->focused, (solin_gui_event_t){.type = SOLIN_WINDOW_FOCUS, .value = SOLIN_GUI_RELEASE});
        d->focused = id;
        send(id, (solin_gui_event_t){.type = SOLIN_WINDOW_FOCUS, .value = SOLIN_GUI_PRESS});
        for (unsigned i = 0; i < SOLIN_WINDOW_POPUP_MAX; ++i) {
            const struct window *w = &d->popups[i];
            if (w->id && (w->popup_parent == old_focus || w->popup_parent == id) &&
                !repaint(d, w->frame))
                return false;
        }
    }
    if (target) {
        target->minimized = false;
        struct rect changed = raise ? target->frame : titlebar(target->frame);
        if (raise) {
            struct window raised = *target;
            for (struct window *w = target; w + 1 < d->windows + d->count; ++w)
                *w = *(w + 1);
            d->windows[d->count - 1] = raised;
        }
        if (!restored && !repaint(d, changed))
            return false;
    }
    return repaint_taskbar(d) &&
           repaint(d, restored ? (struct rect){0, 0, d->width, d->height} : previous_title);
}

static bool focus(struct desktop *d, unsigned id)
{
    return activate_window(d, id, true);
}

static bool minimize_window(struct desktop *d, struct window *w)
{
    struct rect old = w->frame;
    w->minimized = true;
    d->dragged = 0;
    const struct window *front = front_window(d);
    return focus(d, front ? front->id : 0) && repaint(d, old);
}

static bool fullscreen_request(struct desktop *d, unsigned id, bool enabled)
{
    struct window *w = lookup(d, id);
    if (!w || w->fullscreen == enabled)
        return true;
    if (enabled && !focus(d, id))
        return false;
    w = lookup(d, id);
    return !change_fullscreen(d, w, enabled) || repaint(d, (struct rect){0, 0, d->width, d->height});
}

static bool matching_launch(const struct desktop *d, const struct window_launch *launch,
                            long pid, long tag)
{
    return launch->pid > 0 && (launch->tag ? pid == d->children[XSERVER] && tag == launch->tag
                                           : pid == launch->pid);
}

enum local_movie_format { LOCAL_MOVIE_INVALID, LOCAL_MOVIE_MPEG, LOCAL_MOVIE_MP4 };

static enum local_movie_format local_movie_format(const char *path)
{
    size_t length = strlen(path);
    if (path[0] != '/' || length >= SOLIN_PATH_MAX)
        return LOCAL_MOVIE_INVALID;
    enum local_movie_format format = LOCAL_MOVIE_INVALID;
    if (length > 4 && !strcmp(path + length - 4, ".mp4"))
        format = LOCAL_MOVIE_MP4;
    else if ((length > 4 && !strcmp(path + length - 4, ".mpg")) ||
             (length > 5 && !strcmp(path + length - 5, ".mpeg")))
        format = LOCAL_MOVIE_MPEG;
    struct solin_file_info_long info;
    return format && file_stat_long(path, &info, SOLIN_FILE_SELF) == 1 && info.kind == SOLIN_FILE_DATA
           ? format : LOCAL_MOVIE_INVALID;
}

static void identify_local_movie(struct window *w)
{
    struct solin_window_command command;
    long bytes = window_call(SOLIN_WINDOW_MANAGER_COMMAND, w->id, (unsigned long)&command, 0);
    const char *path = stock_session_apps[SESSION_MOVIE].path;
    if (bytes <= 0 || bytes >= (long)sizeof(command.argv) || command.argv[bytes - 1] ||
        strcmp(command.executable, path) || strcmp(command.argv, path))
        return;
    const char *document = command.argv + strlen(path) + 1;
    const char *end = command.argv + bytes;
    if (document == end)
        return;
    bool film = !strcmp(document, "--film");
    if (film)
        document += sizeof("--film");
    if (document == end || document + strlen(document) + 1 != end ||
        local_movie_format(document) != (film ? LOCAL_MOVIE_MP4 : LOCAL_MOVIE_MPEG))
        return;
    memcpy(w->session_launch.document, document, end - document);
    w->session_launch.app = SESSION_MOVIE;
    w->session_known = true;
}

static void identify_window(struct desktop *d, struct window *w, long pid, long tag)
{
    for (unsigned i = 0; i < SOLIN_WINDOW_MAX; ++i) {
        struct window_launch *pending = &d->pending[i];
        if (matching_launch(d, pending, pid, tag)) {
            w->session_launch = pending->app;
            w->session_known = true;
            pending->pid = 0;
            return;
        }
    }

    if (!strcmp(w->title, stock_session_apps[SESSION_MOVIE].title)) {
        identify_local_movie(w);
        return;
    }

    /* A stock native app started outside Applications has a safe default command. */
    struct solin_process_info process;
    for (unsigned i = 0; pid > 0 && process_info(i, &process) > 0; ++i) {
        if (process.pid != (unsigned long)pid)
            continue;
        for (unsigned j = SESSION_EDITOR; j < SESSION_MOVIE; ++j) {
            if (j != SESSION_XEYES && !strcmp(w->title, stock_session_apps[j].title) &&
                !strcmp(process.name, stock_session_apps[j].path + sizeof("/bin/") - 1)) {
                w->session_launch.app = j;
                w->session_known = true;
                break;
            }
        }
        return;
    }
}

static struct rect place_frame(struct desktop *d, struct rect frame)
{
    /* A frame fitted to the display has no horizontal room to move. */
    if (frame.w == d->width) {
        frame.x = 0;
        if (frame.h <= d->height - BAR)
            frame.y = min(frame.y, d->height - frame.h);
    }
    frame.x = max(32 - frame.w, min(d->width - 32, frame.x));
    frame.y = max(BAR, min(d->height - TITLE_HEIGHT, frame.y));
    return frame;
}

static bool restore_layout(struct desktop *d, struct window *w,
                           const struct desktop_session_window *saved)
{
    bool changed_display = d->width != (int)d->session.display_width ||
                           d->height != (int)d->session.display_height;
    int width = w->width, height = w->frame.h - TITLE_HEIGHT - 1;
    if (w->minimum.width) {
        width = max(w->minimum.width, saved->width);
        height = max(w->minimum.height, saved->height);
        if (changed_display) {
            width = max(w->minimum.width, min(width, d->width - 2));
            height = max(w->minimum.height, min(height, d->height - BAR - TITLE_HEIGHT - 1));
        }
    }
    int minimum = w->minimum.width ? MIN_RESIZABLE_FRAME_WIDTH : MIN_FRAME_WIDTH;
    struct rect frame = {saved->x, saved->y, max(minimum, width + 2), height + TITLE_HEIGHT + 1};
    if (changed_display)
        frame.x = max(0, min(d->width - frame.w, frame.x));
    frame = place_frame(d, frame);
    if (width == w->width && frame.h == w->frame.h) {
        w->frame = frame;
    } else if (!resize_frame(w, frame, width)) {
        w->frame.x = frame.x;
        w->frame.y = frame.y;
    }
    place(w);
    w->minimized = saved->flags & SESSION_MINIMIZED;
    if ((saved->flags & SESSION_MAXIMIZED) && w->minimum.width && !toggle_maximize(d, w))
        return false;
    return true;
}

static bool add(struct desktop *d, const struct solin_window_manager_event *event)
{
    if (d->count == SOLIN_WINDOW_MAX)
        return false;
    const struct solin_window_open *window = &event->window;
    unsigned used = 0;
    for (unsigned i = 0; i < d->count; ++i)
        used |= 1u << d->windows[i].texture_slot;
    unsigned slot = 0;
    while (used & (1u << slot))
        ++slot;
    struct window *w = &d->windows[d->count++];
    *w = (struct window){.id = event->id, .width = window->width, .minimum = event->minimum,
                         .texture_slot = slot};
    notify_text_size(d, w->id);
    for (unsigned i = 0; i < sizeof(w->title); ++i)
        w->title[i] = window->title[i];

    int min_width = w->minimum.width ? MIN_RESIZABLE_FRAME_WIDTH : MIN_FRAME_WIDTH;
    struct rect frame = {341, 219, max(min_width, w->width + 2),
                         window->height + TITLE_HEIGHT + 1};
    if (!strcmp(w->title, apps[EDITOR].title)) {
        frame.x = -1;
        frame.y = BAR;
    } else if (!strcmp(w->title, apps[TERMINAL].title)) {
        frame.x = 85;
        frame.y = 130;
    } else {
        frame.x = max(0, min(frame.x, d->width - frame.w));
        frame.y = max(BAR, min(frame.y, d->height - frame.h));
    }
    w->frame = frame;
    if (d->session_supported) {
        long pid = window_call(SOLIN_WINDOW_MANAGER_OWNER, w->id, 0, 0);
        long tag = pid == d->children[XSERVER] ?
                   window_call(SOLIN_WINDOW_MANAGER_OWNER, w->id, 1, 0) : 0;
        if (d->restore_window && matching_launch(d, &d->restoring, pid, tag)) {
            w->session_launch = d->restore_window->launch;
            w->session_known = true;
            d->restored_id = w->id;
            if (!restore_layout(d, w, d->restore_window))
                return false;
            return w->minimized ? repaint_taskbar(d) : focus(d, w->id);
        }
        identify_window(d, w, pid, tag);
    }
    if (w->session_launch.app == SESSION_EDITOR && w->session_launch.fingerprint) {
        if (d->text_size == DESKTOP_TEXT_LARGE) {
            struct rect frame = w->frame;
            frame.w = min(frame.w, d->width);
            frame.h = min(frame.h, d->height - BAR);
            frame.x = d->width - frame.w;
            frame.y = min(BAR + 44, d->height - frame.h);
            w->frame.x = frame.x;
            w->frame.y = frame.y;
            if (frame.w != w->frame.w || frame.h != w->frame.h)
                resize_frame(w, frame, frame.w - 2);
        } else {
            w->frame.x = max(235, d->width - w->frame.w);
            w->frame.y = BAR + 44;
        }
    }
    place(w);
    return focus(d, w->id);
}

static bool update_popup(struct desktop *d, const struct solin_window_manager_event *event)
{
    struct window *w = find_popup(d, event->id);
    if (!w)
        for (unsigned i = 0; i < SOLIN_WINDOW_POPUP_MAX; ++i) {
            if (!d->popups[i].id) {
                w = &d->popups[i];
                w->texture_slot = SOLIN_WINDOW_MAX + i;
                break;
            }
        }
    if (!w)
        return true;
    struct rect old = w->frame;
    w->id = event->id;
    w->popup_parent = event->popup.parent;
    w->popup_flags = event->popup.flags;
    w->frame = (struct rect){event->popup.position.x, event->popup.position.y,
                             event->window.width, event->window.height};
    w->texture_width = 0;
    return repaint(d, old.w ? cover(old, w->frame) : w->frame);
}

static bool configure_window(struct desktop *d, const struct solin_window_manager_event *event)
{
    struct window *w = lookup(d, event->id);
    if (!w)
        return true;
    struct rect old = w->frame;
    w->width = event->window.width;
    w->minimum = event->minimum;
    w->frame.w = max(w->minimum.width ? MIN_RESIZABLE_FRAME_WIDTH : MIN_FRAME_WIDTH, w->width + 2);
    w->frame.h = event->window.height + TITLE_HEIGHT + 1;
    w->frame.x = max(0, min(w->frame.x, d->width - w->frame.w));
    w->frame.y = max(BAR, min(w->frame.y, d->height - w->frame.h));
    w->texture_width = 0;
    place(w);
    return w->minimized || repaint(d, cover(old, w->frame));
}

static bool remove_window(struct desktop *d, unsigned id)
{
    struct window *popup = find_popup(d, id);
    if (popup) {
        struct rect old = popup->frame;
        if (d->gpu >= 0 && graphics_delete(d->gpu, GPU_SURFACE_BASE + popup->texture_slot) < 0)
            cpu_compositor(d);
        *popup = (struct window){0};
        if (d->capture == id) {
            d->capture = 0;
            d->capture_buttons = 0;
        }
        if (d->hovered == id)
            d->hovered = 0;
        return repaint(d, old);
    }
    struct window *w = lookup(d, id);
    if (!w)
        return true;
    struct rect old = w->frame;
    if (d->gpu >= 0 &&
        (graphics_delete(d->gpu, GPU_TITLE_BASE + w->texture_slot) < 0 ||
         graphics_delete(d->gpu, GPU_SURFACE_BASE + w->texture_slot) < 0))
        cpu_compositor(d);
    if (d->fullscreen == id)
        d->fullscreen = 0;
    for (; w + 1 < d->windows + d->count; ++w)
        *w = *(w + 1);
    --d->count;
    if (d->dragged == id)
        d->dragged = 0;
    if (d->hovered == id)
        d->hovered = 0;
    if (d->capture == id) {
        d->capture = 0;
        d->capture_buttons = 0;
    }
    if (d->focused == id) {
        d->focused = 0;
        const struct window *front = front_window(d);
        if (front && !focus(d, front->id))
            return false;
    }
    return repaint_taskbar(d) && repaint(d, old);
}

static bool repaint_surface(struct desktop *d, unsigned id, struct solin_window_rect damage)
{
    struct window *w = lookup(d, id);
    if (!w)
        w = find_popup(d, id);
    if (!w)
        return true;
    if (w->popup_parent ? !popup_visible(d, w) :
        w->minimized || (d->fullscreen && d->fullscreen != id)) {
        w->texture_width = 0;
        return true;
    }
    struct rect area = content(w);
    struct solin_window_gpu_surface surface;
    if (d->gpu >= 0 && !d->fullscreen && w->texture_width == area.w && w->texture_height == area.h &&
        !gpu_window_surface(w, &surface)) {
        int result = gpu_surface_upload(d, w, (struct rect){damage.x, damage.y, damage.width, damage.height});
        if (result < 0)
            cpu_compositor(d);
        else if (!result)
            w->texture_width = 0;
    }
    return repaint(d, (struct rect){area.x + (int)damage.x, area.y + (int)damage.y,
                                    damage.width, damage.height});
}

static void reap(struct desktop *d)
{
    long child;
    while ((child = process_wait(0, NULL, SOLIN_WAIT_NOHANG)) > 0) {
        for (unsigned i = 0; i < APP_COUNT; ++i)
            if (d->children[i] == child)
                d->children[i] = 0;
        for (unsigned i = 0; i < SOLIN_WINDOW_MAX; ++i)
            if (d->pending[i].pid == child)
                d->pending[i].pid = 0;
        if (d->restoring.pid == child)
            d->restoring.pid = 0;
    }
}

static unsigned x11_session_tag(const struct desktop_app *app)
{
    static const char *const paths[] = {
        [SOLIN_WINDOW_X11_EYES] = "/bin/xeyes", [SOLIN_WINDOW_X11_TERM] = "/bin/xterm",
        [SOLIN_WINDOW_X11_MESSAGE] = "/bin/xmessage", [SOLIN_WINDOW_X11_EDIT] = "/bin/xedit",
    };
    if (app->x11)
        for (unsigned i = SOLIN_WINDOW_X11_EYES; i <= SOLIN_WINDOW_X11_EDIT; ++i)
            if (!strcmp(app->argv[0], paths[i]))
                return i;
    return 0;
}

static void remember_launch(struct desktop *d, const struct window_launch *launch)
{
    if (!d->session_supported)
        return;
    for (unsigned i = 0; i < SOLIN_WINDOW_MAX; ++i)
        if (!d->pending[i].pid) {
            d->pending[i] = *launch;
            return;
        }
}

static long spawn_stock(const char *path, bool xeyes)
{
    const char *const args[] = {path, "-display", "127.0.0.1:0", "+shape"};
    const struct solin_spawn_options options = {-1, 1, 2, 0, 0};
    return process_spawn(path, xeyes ? 4 : 1, args, &options);
}

static long spawn_files_window(unsigned slot, bool restore)
{
    char number[] = {'0' + slot, 0};
    const char *path = apps[EDITOR].path;
    const char *const args[] = {path, restore ? "--restore-window" : "--new-window", number};
    const struct solin_spawn_options options = {-1, 1, 2, 0, 0};
    return process_spawn(path, 3, args, &options);
}

static bool new_files_window(struct desktop *d, unsigned id)
{
    const struct window *from = lookup(d, id);
    if (!from || strcmp(from->title, apps[EDITOR].title))
        return true;
    unsigned used = 1, opening = 0;
    for (unsigned i = 0; i < d->count; ++i)
        if (d->windows[i].session_launch.app == SESSION_EDITOR)
            used |= 1u << d->windows[i].session_launch.fingerprint;
    for (unsigned i = 0; i < SOLIN_WINDOW_MAX; ++i) {
        const struct window_launch *pending = &d->pending[i];
        if (pending->pid > 0) {
            ++opening;
            if (pending->app.app == SESSION_EDITOR)
                used |= 1u << pending->app.fingerprint;
        }
    }
    unsigned slot = 1;
    while (slot <= SOLIN_WINDOW_MAX && (used & (1u << slot)))
        ++slot;
    if (d->count + opening < SOLIN_WINDOW_MAX && slot <= SOLIN_WINDOW_MAX) {
        struct window_launch started = {
            .pid = spawn_files_window(slot, false),
            .app = {.app = SESSION_EDITOR, .fingerprint = slot},
        };
        if (started.pid > 0) {
            remember_launch(d, &started);
            return true;
        }
    }
    send(id, (solin_gui_event_t){.type = SOLIN_WINDOW_FILES_NEW_FAILED});
    return true;
}

static bool launch(struct desktop *d, enum application app)
{
    const char *path = apps[app].path;
    if (app != XSERVER) {
        for (unsigned i = 0; i < d->count; ++i)
            if (!strcmp(d->windows[i].title, apps[app].title))
                return focus(d, d->windows[i].id);
    }
    if (d->children[app] > 0)
        return true;
    if (app == XEYES) {
        launch(d, XSERVER);
        if (!d->children[XSERVER] || !desktop_xserver_ready()) {
            print("desktop: X server unavailable.\n");
            return true;
        }
    }
    long pid = spawn_stock(path, app == XEYES);
    if (pid > 0) {
        d->children[app] = pid;
        if (app == XSERVER)
            window_call(SOLIN_WINDOW_CLIPBOARD_BRIDGE, 0, pid, 0);
        else if (app == XEYES) {
            const struct window_launch started = {
                .pid = pid, .tag = SOLIN_WINDOW_X11_EYES, .app = {.app = SESSION_XEYES},
            };
            remember_launch(d, &started);
        }
    } else if (app != XSERVER) {
        print("desktop: application could not start.\n");
    }
    return true;
}

static bool next_application(unsigned *index, char entry[SOLIN_COMPONENT_MAX],
                             struct desktop_app *app)
{
    while (dir_entry(DESKTOP_APPS_DIR, (*index)++, entry, SOLIN_COMPONENT_MAX) > 0)
        if (desktop_app_read(entry, app))
            return true;
    return false;
}

static bool registered_x11(void)
{
    unsigned index = 0;
    char entry[SOLIN_COMPONENT_MAX];
    struct desktop_app app;
    while (next_application(&index, entry, &app))
        if (app.x11)
            return true;
    return false;
}

static bool menu_page(struct desktop *d, unsigned start)
{
    struct rect old = d->menu_open ? menu_panel(d) : (struct rect){0};
    d->menu_open = true;
    d->menu_uploaded = false;
    d->menu_start = start;
    d->menu_count = 0;
    d->menu_more = false;
    d->menu_error = false;
    d->menu_save_error = false;
    d->menu_selection = -1;
    unsigned index = 0, skip = start;
    char entry[SOLIN_COMPONENT_MAX];
    struct desktop_app app;
    while (next_application(&index, entry, &app)) {
        if (skip) {
            --skip;
            continue;
        }
        if (d->menu_count == MENU_ROWS) {
            d->menu_more = true;
            break;
        }
        memcpy(d->menu[d->menu_count].entry, entry, strlen(entry) + 1);
        memcpy(d->menu[d->menu_count].label, app.name, strlen(app.name) + 1);
        ++d->menu_count;
    }
    return repaint(d, cover(launcher_button(d), menu_panel(d))) && repaint(d, old);
}

static bool close_menu(struct desktop *d)
{
    struct rect panel = menu_panel(d);
    d->menu_open = false;
    return repaint(d, cover(launcher_button(d), panel));
}

static bool choose_text_size(struct desktop *d, enum desktop_text_size size)
{
    if (size == d->text_size)
        return true;
    if (!desktop_text_size_write(size)) {
        d->menu_save_error = true;
        d->menu_uploaded = false;
        return repaint(d, menu_panel(d));
    }

    d->text_size = size;
    d->menu_save_error = false;
    d->toolbar_uploaded = false;
    d->menu_uploaded = false;
    for (unsigned i = 0; i < d->count; ++i) {
        struct window *w = &d->windows[i];
        w->title_width = 0;
        notify_text_size(d, w->id);
    }
    return repaint(d, (struct rect){0, 0, d->width, d->height});
}

static bool launch_registered(struct desktop *d, unsigned index)
{
    struct desktop_app app;
    const char *entry = d->menu[index].entry;
    if (desktop_app_read(entry, &app)) {
        if (app.argc == 1)
            for (unsigned shortcut = EDITOR; shortcut <= TERMINAL; ++shortcut)
                if (!strcmp(app.argv[0], apps[shortcut].path))
                    return close_menu(d) && launch(d, shortcut);
        if (app.x11)
            launch(d, XSERVER);
        if (!app.x11 || d->children[XSERVER]) {
            long pid = desktop_app_spawn(&app, NULL);
            if (pid > 0) {
                struct window_launch started = {
                    .pid = pid, .tag = x11_session_tag(&app),
                    .app = {.fingerprint = desktop_session_fingerprint(&app)},
                };
                if (!app.x11 || started.tag) {
                    memcpy(started.app.entry, entry, strlen(entry) + 1);
                    remember_launch(d, &started);
                }
                return close_menu(d);
            }
        }
    }
    d->menu_error = true;
    d->menu_uploaded = false;
    return repaint(d, menu_panel(d));
}

static int menu_hit(const struct desktop *d, int x, int y)
{
    for (unsigned i = 0; i < d->menu_count; ++i)
        if (contains(menu_row(d, i), x, y))
            return i;
    for (unsigned size = DESKTOP_TEXT_COMPACT; size <= DESKTOP_TEXT_LARGE; ++size)
        if (contains(size_choice(d, size), x, y))
            return d->menu_count + size;
    return -1;
}

static struct rect menu_selection_row(const struct desktop *d, unsigned selection)
{
    return menu_row(d, selection < d->menu_count ? selection : menu_content_rows(d));
}

static bool menu_select(struct desktop *d, int selection)
{
    if (selection == d->menu_selection)
        return true;
    int previous = d->menu_selection;
    d->menu_selection = selection;
    d->menu_uploaded = false;
    return (previous < 0 || repaint(d, menu_selection_row(d, previous))) &&
           (selection < 0 || repaint(d, menu_selection_row(d, selection)));
}

static bool menu_activate(struct desktop *d, unsigned selection)
{
    if (selection < d->menu_count)
        return launch_registered(d, selection);
    return choose_text_size(d, selection - d->menu_count);
}

static unsigned hit(struct desktop *d, int x, int y)
{
    for (unsigned i = d->count; i > 0; --i)
        if (!d->windows[i - 1].minimized && contains(d->windows[i - 1].frame, x, y))
            return d->windows[i - 1].id;
    return 0;
}

static void send_pointer(struct desktop *d, unsigned id, solin_gui_event_t event)
{
    const struct window *w = lookup(d, id);
    if (!w)
        w = find_popup(d, id);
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
    if (d->fullscreen)
        return true;
    struct window *drag = lookup(d, d->dragged);
    if (drag) {
        struct rect former = drag->frame;
        if (d->resize_edges) {
            resize(d, drag, x, y);
        } else {
            drag->frame.x = x - d->drag_dx;
            drag->frame.y = y - d->drag_dy;
            drag->frame = place_frame(d, drag->frame);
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
            if (primary && !d->fullscreen) {
                unsigned target = hit(d, event.x, event.y);
                const struct window *w = lookup(d, target);
                const struct window *source = lookup(d, d->capture);
                if (w && source && target != d->capture &&
                    !strcmp(w->title, apps[EDITOR].title) && !strcmp(source->title, apps[EDITOR].title)) {
                    struct rect area = content(w);
                    struct rect files = {area.x + DESKTOP_FILES_PANEL_X, area.y,
                        DESKTOP_FILES_PANEL_RIGHT - DESKTOP_FILES_PANEL_X, area.h - DESKTOP_FILES_PANEL_BOTTOM};
                    if (contains(files, event.x, event.y))
                        send(d->capture, (solin_gui_event_t){.type = SOLIN_WINDOW_FILES_DRAG_END,
                             .x = event.x - area.x, .y = event.y - area.y, .key = target});
                }
            }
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
    unsigned popup = pointer_popup(d);
    if (popup) {
        d->capture = popup;
        d->capture_buttons |= bit;
        send_pointer(d, popup, event);
        return true;
    }
    if (d->fullscreen) {
        d->capture = d->fullscreen;
        d->capture_buttons |= bit;
        send_pointer(d, d->fullscreen, event);
        return true;
    }
    if (primary && contains(launcher_button(d), event.x, event.y))
        return d->menu_open ? close_menu(d) : menu_page(d, 0);
    if (d->menu_open) {
        if (!primary)
            return true;
        int selection = menu_hit(d, event.x, event.y);
        if (selection >= 0)
            return menu_activate(d, selection);
        struct rect pages = menu_row(d, max(1, d->menu_count));
        if (contains(pages, event.x, event.y)) {
            if (event.x < pages.x + pages.w / 2 && d->menu_start)
                return menu_page(d, d->menu_start - MENU_ROWS);
            if (event.x >= pages.x + pages.w / 2 && d->menu_more)
                return menu_page(d, d->menu_start + MENU_ROWS);
        }
        return contains(menu_panel(d), event.x, event.y) || close_menu(d);
    }
    if (primary && contains(taskbar(d), event.x, event.y))
        for (unsigned i = 0; i < d->count; ++i) {
            struct window *w = &d->windows[i];
            if (contains(task_button(d, w), event.x, event.y))
                return w->id == d->focused && w == front_window(d) ?
                       minimize_window(d, w) : focus(d, w->id);
        }
    unsigned id = hit(d, event.x, event.y);
    if (!id && primary) {
        for (unsigned i = 0; i < APP_COUNT; ++i)
            if ((i != XEYES || d->xeyes_available) && contains(apps[i].button, event.x, event.y))
                return launch(d, i);
    }
    const struct window *front = front_window(d);
    const struct window *clicked = lookup(d, id);
    bool keep_stack = false;
    if (primary && front && clicked && !strcmp(front->title, apps[EDITOR].title) &&
        !strcmp(clicked->title, apps[EDITOR].title)) {
        /* Starting a file drag should leave its visible destination in place. */
        struct rect area = content(clicked);
        int rows = min(DESKTOP_FILES_LIST_ROWS,
            (area.h - DESKTOP_FILES_LIST_Y - DESKTOP_FILES_LIST_BOTTOM) / DESKTOP_FILES_LIST_STEP);
        struct rect list = {area.x + DESKTOP_FILES_LIST_X, area.y + DESKTOP_FILES_LIST_Y,
                            DESKTOP_FILES_LIST_WIDTH, rows * DESKTOP_FILES_LIST_STEP};
        keep_stack = contains(list, event.x, event.y);
    }
    if (!activate_window(d, id, !keep_stack))
        return false;
    struct window *w = lookup(d, id);
    if (!w)
        return true;
    unsigned edges = primary ? resize_hit(d, w, event.x, event.y) : 0;
    if (primary && contains(close_button(w->frame), event.x, event.y)) {
        send(id, (solin_gui_event_t){.type = SOLIN_WINDOW_CLOSE, .value = SOLIN_GUI_PRESS});
    } else if (primary && contains(minimize_button(w->frame), event.x, event.y)) {
        return minimize_window(d, w);
    } else if (primary && w->minimum.width && contains(maximize_button(w->frame), event.x, event.y)) {
        return toggle_maximize(d, w);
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
    } else if (primary && !w->maximized && contains(titlebar(w->frame), event.x, event.y)) {
        d->dragged = id;
        d->resize_edges = 0;
        d->drag_dx = event.x - w->frame.x;
        d->drag_dy = event.y - w->frame.y;
    }
    return true;
}

static bool menu_key(struct desktop *d, solin_gui_event_t event)
{
    if (event.value == SOLIN_GUI_RELEASE)
        return true;
    switch (event.key) {
    case SOLIN_GUI_ESCAPE:
        return close_menu(d);
    case SOLIN_GUI_UP:
        return menu_select(d, d->menu_selection > 0 ? d->menu_selection - 1 : (int)d->menu_count + 1);
    case SOLIN_GUI_DOWN:
        return menu_select(d, d->menu_selection + 1 < (int)d->menu_count + 2 ? d->menu_selection + 1 : 0);
    case SOLIN_GUI_LEFT:
        return !d->menu_start || menu_page(d, d->menu_start - MENU_ROWS);
    case SOLIN_GUI_RIGHT:
        return !d->menu_more || menu_page(d, d->menu_start + MENU_ROWS);
    case '\n':
        return event.value != SOLIN_GUI_PRESS || d->menu_selection < 0 ||
               menu_activate(d, d->menu_selection);
    }
    return true;
}

static bool switch_window(struct desktop *d, bool reverse)
{
    if (!d->switch_count) {
        if (d->count < 2 && (d->focused || !d->count))
            return true;
        d->switch_count = d->count;
        d->switch_index = reverse ? 0 : d->count - 1;
        /* Raising each selection changes the stack. Keep the original order
           until Alt is released so repeated Tab reaches every window. */
        for (unsigned i = 0; i < d->count; ++i) {
            unsigned id = d->windows[d->count - 1 - i].id;
            d->switch_order[i] = id;
            if (id == d->focused)
                d->switch_index = i;
        }
    }
    for (unsigned i = 0; i < d->switch_count; ++i) {
        unsigned step = reverse ? d->switch_count - 1 : 1;
        d->switch_index = (d->switch_index + step) % d->switch_count;
        unsigned id = d->switch_order[d->switch_index];
        if (lookup(d, id))
            return focus(d, id);
    }
    return true;
}

static bool desktop_key(struct desktop *d, solin_gui_event_t event)
{
    enum { KEY_LEFT_ALT = 56, KEY_RIGHT_ALT = 100 };
    if (event.x == KEY_LEFT_ALT || event.x == KEY_RIGHT_ALT) {
        unsigned bit = event.x == KEY_LEFT_ALT ? 1 : 2;
        if (event.value == SOLIN_GUI_RELEASE) {
            bool switching = d->switch_count != 0;
            d->alt_keys &= ~bit;
            if (!d->alt_keys)
                d->switch_count = 0;
            if (switching)
                return true;
        } else {
            d->alt_keys |= bit;
        }
    }
    if (event.key == '\t') {
        if (event.value == SOLIN_GUI_RELEASE && d->switch_tab) {
            d->switch_tab = false;
            return true;
        }
        if (event.value != SOLIN_GUI_RELEASE && (event.y & SOLIN_GUI_MOD_ALT)) {
            d->switch_tab = true;
            return (!d->menu_open || close_menu(d)) &&
                   switch_window(d, event.y & SOLIN_GUI_MOD_SHIFT);
        }
        /* Alt may be released while Tab is still repeating. */
        if (d->switch_tab)
            return true;
    }
    if (d->menu_open)
        return menu_key(d, event);
    send(d->focused, event);
    return true;
}

static bool hardware(struct desktop *d, solin_gui_event_t event)
{
    if (event.type == SOLIN_GUI_KEY)
        return desktop_key(d, event);
    if (!move_pointer(d, event.x, event.y))
        return false;
    unsigned target = 0;
    if (!d->menu_open && !d->dragged) {
        target = d->capture ? d->capture : pointer_popup(d);
        if (!target) {
            const struct window *w = lookup(d, hit(d, event.x, event.y));
            if (w && contains(content(w), event.x, event.y))
                target = w->id;
        }
    }
    if (d->hovered != target) {
        solin_gui_event_t leave = event;
        leave.type = SOLIN_WINDOW_POINTER_LEAVE;
        send_pointer(d, d->hovered, leave);
        d->hovered = target;
    }
    if (event.type == SOLIN_GUI_BUTTON)
        return pointer_button(d, event);
    if (d->menu_open)
        return menu_select(d, menu_hit(d, event.x, event.y));
    send_pointer(d, target, event);
    return true;
}

static void save_session(struct desktop *d)
{
    struct desktop_session saved = {
        .version = DESKTOP_SESSION_VERSION, .display_width = d->width, .display_height = d->height,
    };
    for (unsigned i = 0; i < d->count; ++i) {
        const struct window *w = &d->windows[i];
        if (!w->session_known)
            continue;
        struct rect frame = w->maximized ? w->normal_frame :
                            w->fullscreen ? w->restore_frame : w->frame;
        struct desktop_session_window *entry = &saved.windows[saved.count++];
        *entry = (struct desktop_session_window){
            .launch = w->session_launch, .x = frame.x, .y = frame.y,
            .width = w->maximized ? w->normal_width : w->fullscreen ? w->restore_width : w->width,
            .height = frame.h - TITLE_HEIGHT - 1,
            .flags = (w->minimized ? SESSION_MINIMIZED : 0) | (w->maximized ? SESSION_MAXIMIZED : 0),
        };
        if (w->id == d->focused)
            saved.focus = saved.count;
    }
    if (!d->session.version && !saved.count)
        return;
    saved.checksum = desktop_session_checksum(&saved);
    if (memcmp(&saved, &d->session, sizeof(saved)) &&
        file_write(DESKTOP_SESSION_PATH, &saved, sizeof(saved), 0) == sizeof(saved))
        d->session = saved;
}

static bool dispatch(struct desktop *d, const struct solin_window_manager_event *event)
{
    switch (event->type) {
    case SOLIN_WINDOW_ADDED: return add(d, event);
    case SOLIN_WINDOW_POPUP: return update_popup(d, event);
    case SOLIN_WINDOW_CONFIGURED: return configure_window(d, event);
    case SOLIN_WINDOW_REMOVED: return remove_window(d, event->id);
    case SOLIN_WINDOW_DAMAGE: return repaint_surface(d, event->id, event->damage);
    case SOLIN_WINDOW_HARDWARE: return hardware(d, event->input);
    case SOLIN_WINDOW_MANAGER_GPU_LOST:
        cpu_compositor(d);
        return repaint(d, (struct rect){0, 0, d->width, d->height});
    case SOLIN_WINDOW_FULLSCREEN_REQUEST:
        return fullscreen_request(d, event->id, event->input.value != 0);
    case SOLIN_WINDOW_FILES_NEW_REQUEST: return new_files_window(d, event->id);
    case SOLIN_WINDOW_FILES_DROP_NOTIFY: return focus(d, event->id);
    }
    return true;
}

static void start_saved_app(struct desktop *d, const struct desktop_session_launch *saved)
{
    d->restoring = (struct window_launch){0};
    if (saved->app == SESSION_REGISTERED) {
        struct desktop_app app;
        if (!desktop_app_read(saved->entry, &app) ||
            desktop_session_fingerprint(&app) != saved->fingerprint)
            return;
        d->restoring.tag = x11_session_tag(&app);
        if (app.x11 && (!d->restoring.tag || !d->children[XSERVER]))
            return;
        d->restoring.pid = desktop_app_spawn(&app, NULL);
        return;
    }
    if (saved->app == SESSION_MOVIE) {
        enum local_movie_format format = local_movie_format(saved->document);
        if (format) {
            bool film = format == LOCAL_MOVIE_MP4;
            const char *args[] = {stock_session_apps[SESSION_MOVIE].path,
                                  film ? "--film" : saved->document, saved->document};
            const struct solin_spawn_options options = {-1, 1, 2, 0, 0};
            d->restoring.pid = process_spawn(args[0], film ? 3 : 2, args, &options);
        }
        return;
    }
    if (saved->app == SESSION_EDITOR && saved->fingerprint) {
        d->restoring.pid = spawn_files_window(saved->fingerprint, true);
        return;
    }
    bool xeyes = saved->app == SESSION_XEYES;
    if (xeyes && (!d->children[XSERVER] || !desktop_xserver_ready()))
        return;
    d->restoring.tag = xeyes ? SOLIN_WINDOW_X11_EYES : 0;
    d->restoring.pid = spawn_stock(stock_session_apps[saved->app].path, xeyes);
}

static bool restore_session(struct desktop *d)
{
    unsigned focused = 0;
    for (unsigned i = 0; i < d->session.count; ++i) {
        const struct desktop_session_window *saved = &d->session.windows[i];
        start_saved_app(d, &saved->launch);
        if (d->restoring.pid <= 0)
            continue;
        d->restored_id = 0;
        d->restore_window = saved;
        unsigned long deadline = system_uptime_ms() + 1500;
        while (d->restoring.pid > 0 && !d->restored_id && system_uptime_ms() < deadline) {
            struct solin_window_manager_event event;
            long result = window_call(SOLIN_WINDOW_MANAGER_EVENT, 0, (unsigned long)&event, 1);
            if (result > 0 && !dispatch(d, &event))
                return false;
            if (result < 0)
                return false;
            if (!result)
                process_delay(10);
            reap(d);
        }
        d->restore_window = NULL;
        if (d->session.focus == i + 1)
            focused = d->restored_id;
    }
    if ((focused || !d->session.focus) && !activate_window(d, focused, false))
        return false;
    return d->count || !d->session.count || launch(d, EDITOR);
}

int main(void)
{
    struct desktop *d = &desktop;
    struct solin_display_size size;
    if (display_size(&size) < 0 || !size.width || !size.height ||
        size.width > SOLIN_DISPLAY_MAX_WIDTH || size.height > SOLIN_DISPLAY_MAX_HEIGHT ||
        window_call(SOLIN_WINDOW_CLAIM, 0, 0, 0) < 0) {
        print("desktop: display session unavailable.\n");
        return 1;
    }
    d->width = size.width;
    d->height = size.height;
    d->text_size = desktop_text_size_read();
    d->atomic_scanout = display_frame(SOLIN_DISPLAY_FRAME_ABORT, 0, 0, 0, 0) == 0;
    d->mouse_x = d->width / 2;
    d->mouse_y = d->height / 2;
    d->pixels = user_alloc(d->width * BAND * sizeof(*d->pixels));
    if (!d->pixels) {
        print("desktop: out of memory.\n");
        return 1;
    }
    d->xeyes_available = desktop_app_executable(apps[XEYES].path);
    d->session_supported = window_call(SOLIN_WINDOW_MANAGER_OWNER, 0, 0, 0) == 0;
    bool xserver_available = d->xeyes_available || desktop_app_executable("/bin/xmessage") ||
                             desktop_app_executable("/bin/xterm") || registered_x11();
    init_compositor(d);
    if (!repaint(d, (struct rect){0, 0, d->width, d->height}) ||
        (xserver_available && !launch(d, XSERVER)))
        return 1;
    if (d->session_supported && desktop_session_read(&d->session)) {
        if (!restore_session(d))
            return 1;
    } else {
        memset(&d->session, 0, sizeof(d->session));
        if (!launch(d, EDITOR))
            return 1;
    }

    struct solin_window_manager_event event;
    bool running = true;
    while (running && window_call(SOLIN_WINDOW_MANAGER_EVENT, 0, (unsigned long)&event, 0) > 0) {
        reap(d);
        running = dispatch(d, &event);
        if (running && d->session_supported && !d->dragged &&
            (event.type == SOLIN_WINDOW_ADDED || event.type == SOLIN_WINDOW_REMOVED ||
             event.type == SOLIN_WINDOW_FULLSCREEN_REQUEST ||
             event.type == SOLIN_WINDOW_FILES_DROP_NOTIFY ||
             (event.type == SOLIN_WINDOW_HARDWARE && (event.input.type == SOLIN_GUI_BUTTON ||
              (event.input.type == SOLIN_GUI_KEY && event.input.key == '\t')))))
            save_session(d);
    }
    if (d->gpu >= 0)
        graphics_close(d->gpu);
    print("desktop: graphics session ended.\n");
    return 1;
}
