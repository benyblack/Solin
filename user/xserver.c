/*
 * A local X11 display for core Xlib/Xt clients. This server advertises only
 * the visuals and extensions implemented here and composites each mapped
 * top-level X window into a Solin desktop window.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "window.h"

enum {
    X_ROOT = 0x100, X_VISUAL = 2, X_COLORMAP = 3,
    X_PROTOCOL = 11, X_SHAPE = 128,
    X_CLIENTS = 2, X_DRAWABLES = 64, X_GCS = 64, X_PROPERTIES = 256,
    X_FONTS = 16, X_CURSORS = 24, X_BUTTON_GRABS = 64,
    X_WIRE_BYTES = 65536, X_REPLY_BYTES = 65536, X_PROPERTY_BYTES = X_WIRE_BYTES,
    X_ATOM_NAME = 80, X_DYNAMIC_ATOMS = 64,
    X_PIXEL_ROWS = 16, X_PIXEL_BANDS = (SOLIN_DISPLAY_MAX_HEIGHT + X_PIXEL_ROWS - 1) / X_PIXEL_ROWS,
    X_TILE_ROWS = 8,
    X_FIRST_FRAME_QUIET_MS = 30, X_FIRST_FRAME_LIMIT_MS = 400, X_PRESENT_INTERVAL_MS = 8,
    X_CLIP_RECTS = 12,
    X_RESOURCE_BITS = 20, X_RESOURCE_MASK = (1 << X_RESOURCE_BITS) - 1,
    X_PORT = 6000, X_LOOPBACK = 0x7f000001,
};

enum x_opcode {
    X_CREATE_WINDOW = 1, X_CHANGE_WINDOW_ATTRIBUTES = 2, X_GET_WINDOW_ATTRIBUTES = 3,
    X_DESTROY_WINDOW = 4, X_REPARENT_WINDOW = 7, X_MAP_WINDOW = 8, X_MAP_SUBWINDOWS = 9,
    X_UNMAP_WINDOW = 10, X_CONFIGURE_WINDOW = 12, X_GET_GEOMETRY = 14, X_QUERY_TREE = 15,
    X_INTERN_ATOM = 16, X_GET_ATOM_NAME = 17, X_CHANGE_PROPERTY = 18,
    X_DELETE_PROPERTY = 19, X_GET_PROPERTY = 20,
    X_SET_SELECTION_OWNER = 22, X_GET_SELECTION_OWNER = 23, X_CONVERT_SELECTION = 24,
    X_SEND_EVENT = 25, X_GRAB_POINTER = 26, X_UNGRAB_POINTER = 27,
    X_GRAB_BUTTON = 28, X_UNGRAB_BUTTON = 29, X_CHANGE_ACTIVE_POINTER_GRAB = 30,
    X_GRAB_KEYBOARD = 31, X_UNGRAB_KEYBOARD = 32, X_ALLOW_EVENTS = 35,
    X_GRAB_SERVER = 36, X_UNGRAB_SERVER = 37, X_QUERY_POINTER = 38,
    X_TRANSLATE_COORDINATES = 40, X_SET_INPUT_FOCUS = 42, X_GET_INPUT_FOCUS = 43,
    X_QUERY_KEYMAP = 44, X_OPEN_FONT = 45, X_CLOSE_FONT = 46, X_QUERY_FONT = 47,
    X_QUERY_TEXT_EXTENTS = 48, X_LIST_FONTS = 49, X_LIST_FONTS_WITH_INFO = 50,
    X_CREATE_PIXMAP = 53, X_FREE_PIXMAP = 54, X_CREATE_GC = 55,
    X_CHANGE_GC = 56, X_SET_CLIP_RECTANGLES = 59, X_FREE_GC = 60,
    X_CLEAR_AREA = 61, X_COPY_AREA = 62, X_COPY_PLANE = 63,
    X_POLY_LINE = 65, X_POLY_SEGMENT = 66, X_POLY_RECTANGLE = 67,
    X_POLY_FILL_RECTANGLE = 70, X_POLY_FILL_ARC = 71, X_PUT_IMAGE = 72, X_GET_IMAGE = 73,
    X_POLY_TEXT8 = 74, X_POLY_TEXT16 = 75, X_IMAGE_TEXT8 = 76, X_IMAGE_TEXT16 = 77,
    X_ALLOC_COLOR = 84, X_ALLOC_NAMED_COLOR = 85, X_QUERY_COLORS = 91,
    X_LOOKUP_COLOR = 92, X_CREATE_GLYPH_CURSOR = 94, X_FREE_CURSOR = 95,
    X_RECOLOR_CURSOR = 96, X_QUERY_EXTENSION = 98, X_LIST_EXTENSIONS = 99,
    X_GET_KEYBOARD_MAPPING = 101, X_GET_MODIFIER_MAPPING = 119, X_NO_OPERATION = 127,
};

enum x_error {
    X_BAD_REQUEST = 1, X_BAD_VALUE = 2, X_BAD_WINDOW = 3, X_BAD_PIXMAP = 4,
    X_BAD_ATOM = 5, X_BAD_CURSOR = 6, X_BAD_FONT = 7, X_BAD_MATCH = 8,
    X_BAD_DRAWABLE = 9, X_BAD_ALLOC = 11,
    X_BAD_COLORMAP = 12, X_BAD_GC = 13, X_BAD_ID = 14, X_BAD_LENGTH = 16,
    X_BAD_NAME = 15, X_BAD_IMPLEMENTATION = 17,
};

enum { X_DEFER_REPLY = 256 };

enum x_event {
    X_KEY_PRESS = 2, X_KEY_RELEASE = 3, X_BUTTON_PRESS = 4, X_BUTTON_RELEASE = 5, X_MOTION_NOTIFY = 6,
    X_ENTER_NOTIFY = 7, X_LEAVE_NOTIFY = 8,
    X_FOCUS_IN = 9, X_FOCUS_OUT = 10, X_EXPOSE = 12, X_GRAPHICS_EXPOSE = 13,
    X_NO_EXPOSE = 14, X_DESTROY_NOTIFY = 17,
    X_UNMAP_NOTIFY = 18, X_MAP_NOTIFY = 19, X_REPARENT_NOTIFY = 21, X_CONFIGURE_NOTIFY = 22,
    X_PROPERTY_NOTIFY = 28, X_SELECTION_CLEAR = 29, X_SELECTION_REQUEST = 30,
    X_SELECTION_NOTIFY = 31, X_CLIENT_MESSAGE = 33,
};

enum {
    X_MASK_KEY_PRESS = 1 << 0, X_MASK_KEY_RELEASE = 1 << 1,
    X_MASK_BUTTON_PRESS = 1 << 2, X_MASK_BUTTON_RELEASE = 1 << 3,
    X_MASK_ENTER = 1 << 4, X_MASK_LEAVE = 1 << 5,
    X_MASK_POINTER_MOTION = 1 << 6, X_MASK_EXPOSURE = 1 << 15,
    X_MASK_STRUCTURE = 1 << 17, X_MASK_SUBSTRUCTURE = 1 << 19,
    X_MASK_FOCUS = 1 << 21, X_MASK_PROPERTY = 1 << 22,
    X_MASK_BACKGROUND = 1 << 1, X_MASK_BORDER = 1 << 3, X_MASK_OVERRIDE = 1 << 9,
    X_MASK_EVENTS = 1 << 11, X_MASK_NO_PROPAGATE = 1 << 12,
    X_INPUT_ONLY_ATTRIBUTES = (1 << 5) | X_MASK_OVERRIDE | X_MASK_EVENTS |
                              X_MASK_NO_PROPAGATE | (1 << 14),
    X_GC_FUNCTION = 1 << 0, X_GC_PLANE_MASK = 1 << 1,
    X_GC_FOREGROUND = 1 << 2, X_GC_BACKGROUND = 1 << 3, X_GC_LINE_WIDTH = 1 << 4,
    X_GC_CAP_STYLE = 1 << 6, X_GC_FONT = 1 << 14,
    X_GC_GRAPHICS_EXPOSURES = 1 << 16, X_GC_CLIP_X = 1 << 17,
    X_GC_CLIP_Y = 1 << 18, X_GC_CLIP_MASK = 1 << 19,
    X_PRIMARY = 1, X_ATOM = 4, X_INTEGER = 19, X_STRING = 31,
    X_WM_NAME = 39, X_WM_NORMAL_HINTS = 40, X_WM_SIZE_HINTS = 41,
    X_WM_CLASS = 67,
    X_CLIPBOARD = 69, X_TARGETS, X_TIMESTAMP, X_UTF8_STRING, X_TEXT,
    X_SOLIN_PRIMARY, X_SOLIN_CLIPBOARD, X_MULTIPLE, X_ATOM_PAIR,
};

enum { X_COPY_FROM_PARENT, X_INPUT_OUTPUT, X_INPUT_ONLY };

struct pixel_span {
    unsigned first, count;
};

enum {
    X_BACKING_SLOTS = X_CLIENTS * X_DRAWABLES,
};

_Static_assert(X_PIXEL_BANDS <= 64, "drawable backing band mask");

struct rectangle {
    int left, top, right, bottom;
};

struct x_drawable {
    uint32_t id, parent, background, uniform, border_color, event_mask, no_propagate;
    uint32_t popup_for;
    struct pixel_span shape, clip_shape;
    unsigned pixel_slot;
    uint64_t pixel_bands;
    unsigned order, native;
    unsigned width, height, border, depth;
    struct solin_display_size native_size;
    int x, y;
    struct rectangle damage;
    uint32_t mapped_at, painted_at, presented_at;
    bool mapped, painted, presented, override_redirect, popup;
};

struct x_gc {
    uint32_t id, foreground, background, plane_mask;
    unsigned depth, function, font, line_width, cap_style;
    int clip_x, clip_y;
    unsigned clip_count;
    bool clip_set, graphics_exposures;
    struct rectangle clip[X_CLIP_RECTS];
};

struct x_font {
    uint32_t id;
    unsigned face;
};

struct x_button_grab {
    uint32_t window, event_mask;
    unsigned button, modifiers;
    bool owner_events;
};

struct x_property {
    uint32_t window, name, type;
    unsigned format, length;
    struct pixel_span storage;
};

struct x_client {
    int fd;
    uint32_t base;
    unsigned sequence, input_length, output_length;
    bool big, setup, closing, failed;
    uint8_t *input;
    uint8_t output[X_REPLY_BYTES];
    struct x_drawable drawables[X_DRAWABLES];
    struct x_gc gcs[X_GCS];
    struct x_font fonts[X_FONTS];
    uint32_t cursors[X_CURSORS];
    struct x_button_grab button_grabs[X_BUTTON_GRABS], active_grab;
    struct x_button_grab pointer_grab;
    uint32_t keyboard_grab;
    bool keyboard_owner_events;
    uint32_t focus, focus_time;
    uint32_t pointer_window;
    unsigned focus_revert, input_buttons;
    unsigned property_slots;
    struct x_property properties[X_PROPERTIES];
};

struct x_request {
    struct x_client *client;
    const uint8_t *bytes;
    unsigned op, detail, length;
};

static const char *const predefined_atoms[] = {
    "", "PRIMARY", "SECONDARY", "ARC", "ATOM", "BITMAP", "CARDINAL", "COLORMAP",
    "CURSOR", "CUT_BUFFER0", "CUT_BUFFER1", "CUT_BUFFER2", "CUT_BUFFER3", "CUT_BUFFER4",
    "CUT_BUFFER5", "CUT_BUFFER6", "CUT_BUFFER7", "DRAWABLE", "FONT", "INTEGER", "PIXMAP",
    "POINT", "RECTANGLE", "RESOURCE_MANAGER", "RGB_COLOR_MAP", "RGB_BEST_MAP",
    "RGB_BLUE_MAP", "RGB_DEFAULT_MAP", "RGB_GRAY_MAP", "RGB_GREEN_MAP", "RGB_RED_MAP",
    "STRING", "VISUALID", "WINDOW", "WM_COMMAND", "WM_HINTS", "WM_CLIENT_MACHINE",
    "WM_ICON_NAME", "WM_ICON_SIZE", "WM_NAME", "WM_NORMAL_HINTS", "WM_SIZE_HINTS",
    "WM_ZOOM_HINTS", "MIN_SPACE", "NORM_SPACE", "MAX_SPACE", "END_SPACE", "SUPERSCRIPT_X",
    "SUPERSCRIPT_Y", "SUBSCRIPT_X", "SUBSCRIPT_Y", "UNDERLINE_POSITION", "UNDERLINE_THICKNESS",
    "STRIKEOUT_ASCENT", "STRIKEOUT_DESCENT", "ITALIC_ANGLE", "X_HEIGHT", "QUAD_WIDTH",
    "WEIGHT", "POINT_SIZE", "RESOLUTION", "COPYRIGHT", "NOTICE", "FONT_NAME", "FAMILY_NAME",
    "FULL_NAME", "CAP_HEIGHT", "WM_CLASS", "WM_TRANSIENT_FOR",
    "CLIPBOARD", "TARGETS", "TIMESTAMP", "UTF8_STRING", "TEXT",
    "_SOLIN_PRIMARY_TRANSFER", "_SOLIN_CLIPBOARD_TRANSFER", "MULTIPLE", "ATOM_PAIR",
};

enum { X_PREDEFINED_ATOMS = sizeof(predefined_atoms) / sizeof(*predefined_atoms) };
static char dynamic_atoms[X_DYNAMIC_ATOMS][X_ATOM_NAME];
static struct x_client clients[X_CLIENTS];
static struct x_client *server_grab;
static struct x_client *pointer_owner, *keyboard_owner;
static struct pixel_span *backing;
static unsigned backing_bands, pixel_capacity;
static unsigned *pixels;
static bool backing_failed;
static unsigned tile[SOLIN_DISPLAY_WIDTH * X_TILE_ROWS];
static unsigned scaled_rows[2][SOLIN_DISPLAY_MAX_WIDTH];
static unsigned order;
static struct solin_display_size screen;
static int pointer_x, pointer_y;
static unsigned pointer_buttons;
static uint32_t desktop_focus;

static unsigned x_button_mask(unsigned buttons)
{
    /* Solin numbers the secondary button before the middle button. */
    return ((buttons & 1u) << 8) | ((buttons & 2u) << 9) | ((buttons & 4u) << 7);
}

static unsigned read16(const struct x_client *c, const uint8_t *p)
{
    return c->big ? (p[0] << 8) | p[1] : p[0] | (p[1] << 8);
}

static uint32_t read32(const struct x_client *c, const uint8_t *p)
{
    uint32_t first = read16(c, p), last = read16(c, p + 2);
    return c->big ? (first << 16) | last : first | (last << 16);
}

static void write16(const struct x_client *c, uint8_t *p, unsigned value)
{
    p[c->big ? 1 : 0] = value;
    p[c->big ? 0 : 1] = value >> 8;
}

static void write32(const struct x_client *c, uint8_t *p, uint32_t value)
{
    write16(c, p + (c->big ? 2 : 0), value);
    write16(c, p + (c->big ? 0 : 2), value >> 16);
}

static unsigned padded(unsigned size)
{
    return (size + 3u) & ~3u;
}

static unsigned req16(const struct x_request *r, unsigned off)
{
    return read16(r->client, r->bytes + off);
}

static int req_position(const struct x_request *r, unsigned off)
{
    return (int16_t)req16(r, off);
}

static uint32_t req32(const struct x_request *r, unsigned off)
{
    return read32(r->client, r->bytes + off);
}

static uint8_t *enqueue(struct x_client *c, unsigned length)
{
    if (length > sizeof(c->output) - c->output_length) {
        c->failed = true;
        return NULL;
    }
    uint8_t *p = c->output + c->output_length;
    c->output_length += length;
    memset(p, 0, length);
    return p;
}

static uint8_t *reply(struct x_client *c, unsigned detail, unsigned extra)
{
    uint8_t *p = enqueue(c, 32 + padded(extra));
    if (p) {
        p[0] = 1;
        p[1] = detail;
        write16(c, p + 2, c->sequence);
        write32(c, p + 4, padded(extra) / 4);
    }
    return p;
}

static uint8_t *event(struct x_client *c, unsigned code)
{
    uint8_t *p = enqueue(c, 32);
    if (p) {
        p[0] = code;
        write16(c, p + 2, c->sequence);
    }
    return p;
}

#include "xserver_keymap.h"

static void request_error(const struct x_request *r, unsigned error, uint32_t value)
{
    struct x_client *c = r->client;
    uint8_t *p = event(c, 0);
    if (p) {
        p[1] = error;
        write32(c, p + 4, value);
        if (r->op >= 128)
            write16(c, p + 8, r->detail);
        p[10] = r->op;
    }
}

static const char *atom_name(uint32_t atom)
{
    if (atom && atom < X_PREDEFINED_ATOMS)
        return predefined_atoms[atom];
    if (atom >= X_PREDEFINED_ATOMS && atom < X_PREDEFINED_ATOMS + X_DYNAMIC_ATOMS &&
        dynamic_atoms[atom - X_PREDEFINED_ATOMS][0])
        return dynamic_atoms[atom - X_PREDEFINED_ATOMS];
    return NULL;
}

static bool bytes_equal(const uint8_t *a, const uint8_t *b, unsigned size)
{
    for (unsigned i = 0; i < size; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static uint32_t atom_lookup(const uint8_t *name, unsigned size, bool create)
{
    if (!size || size >= X_ATOM_NAME)
        return 0;
    for (unsigned i = 0; i < size; ++i)
        if (!name[i])
            return 0;
    for (unsigned i = 1; i < X_PREDEFINED_ATOMS + X_DYNAMIC_ATOMS; ++i) {
        const char *current = atom_name(i);
        if (current && strlen(current) == size && bytes_equal((const uint8_t *)current, name, size))
            return i;
        if (!current && create) {
            memcpy(dynamic_atoms[i - X_PREDEFINED_ATOMS], name, size);
            dynamic_atoms[i - X_PREDEFINED_ATOMS][size] = 0;
            return i;
        }
    }
    return 0;
}

static uint32_t named_atom(const char *name)
{
    return atom_lookup((const uint8_t *)name, strlen(name), false);
}

static struct x_drawable *drawable(struct x_client *c, uint32_t id)
{
    if (id)
        for (unsigned i = 0; i < X_DRAWABLES; ++i)
            if (c->drawables[i].id == id)
                return &c->drawables[i];
    return NULL;
}

static struct x_drawable *window(struct x_client *c, uint32_t id)
{
    struct x_drawable *d = drawable(c, id);
    return d && d->parent ? d : NULL;
}

static struct x_gc *graphics_context(struct x_client *c, uint32_t id)
{
    if (id)
        for (unsigned i = 0; i < X_GCS; ++i)
            if (c->gcs[i].id == id)
                return &c->gcs[i];
    return NULL;
}

static struct x_font *font(struct x_client *c, uint32_t id)
{
    if (id)
        for (unsigned i = 0; i < X_FONTS; ++i)
            if (c->fonts[i].id == id)
                return &c->fonts[i];
    return NULL;
}

static uint32_t *cursor(struct x_client *c, uint32_t id)
{
    if (id)
        for (unsigned i = 0; i < X_CURSORS; ++i)
            if (c->cursors[i] == id)
                return &c->cursors[i];
    return NULL;
}

static struct x_property *property(struct x_client *c, uint32_t id, uint32_t name,
                                   bool create)
{
    struct x_property *empty = NULL;
    for (unsigned i = 0; i < c->property_slots; ++i) {
        struct x_property *p = &c->properties[i];
        if (p->window == id && p->name == name)
            return p;
        if (!p->window && !empty)
            empty = p;
    }
    if (!create)
        return NULL;
    if (empty)
        return empty;
    if (c->property_slots == X_PROPERTIES)
        return NULL;
    return &c->properties[c->property_slots++];
}

static bool new_id(struct x_client *c, uint32_t id)
{
    return (id & ~X_RESOURCE_MASK) == c->base &&
           !drawable(c, id) && !graphics_context(c, id) && !font(c, id) && !cursor(c, id);
}

static unsigned after_span(struct pixel_span span, unsigned first, unsigned count, unsigned next)
{
    if (span.count && first < span.first + span.count &&
        span.first < first + count && next < span.first + span.count)
        return span.first + span.count;
    return next;
}

/* Find the first reusable gap among live backing bands, shapes and properties. */
static struct pixel_span allocate_pixels(unsigned count)
{
    unsigned first = 0;
    while (count <= pixel_capacity - first) {
        unsigned next = first;
        for (unsigned i = 0; i < X_CLIENTS; ++i) {
            for (unsigned j = 0; j < clients[i].property_slots; ++j)
                next = after_span(clients[i].properties[j].storage, first, count, next);
            for (unsigned j = 0; j < X_DRAWABLES; ++j) {
                const struct x_drawable *d = &clients[i].drawables[j];
                next = after_span(d->shape, first, count, next);
                next = after_span(d->clip_shape, first, count, next);
                uint64_t mask = d->pixel_bands;
                for (unsigned band = 0; mask; ++band, mask >>= 1)
                    if (mask & 1u)
                        next = after_span(backing[d->pixel_slot * backing_bands + band], first, count, next);
            }
        }
        if (first == next)
            return (struct pixel_span){first, count};
        first = next;
    }
    return (struct pixel_span){0, 0};
}

static uint8_t *property_bytes(const struct x_property *p)
{
    return (uint8_t *)(pixels + p->storage.first);
}

static bool reserve_property(struct x_property *p, unsigned bytes, unsigned preserve)
{
    if (bytes > X_PROPERTY_BYTES)
        return false;
    unsigned words = padded(bytes) / 4;
    if (words > p->storage.count) {
        struct pixel_span next = allocate_pixels(words);
        if (!next.count)
            return false;
        if (preserve)
            memcpy(pixels + next.first, property_bytes(p), preserve);
        p->storage = next;
    } else {
        p->storage.count = words;
    }
    return true;
}

static struct x_drawable *create_drawable(struct x_client *c, uint32_t id,
                                          unsigned width, unsigned height)
{
    if (!width || !height || width > SOLIN_DISPLAY_MAX_WIDTH || height > SOLIN_DISPLAY_MAX_HEIGHT)
        return NULL;
    for (unsigned i = 0; i < X_DRAWABLES; ++i) {
        struct x_drawable *d = &c->drawables[i];
        if (d->id)
            continue;
        *d = (struct x_drawable){
            .id = id, .width = width, .height = height, .order = ++order,
            .pixel_slot = (unsigned)(c - clients) * X_DRAWABLES + i,
        };
        return d;
    }
    return NULL;
}

static struct x_drawable *top_level(struct x_client *c, struct x_drawable *d)
{
    while (d && d->parent != X_ROOT)
        d = window(c, d->parent);
    return d;
}

static struct rectangle clipped(const struct x_drawable *d, int x, int y,
                                unsigned width, unsigned height)
{
    int right = x + (int)width, bottom = y + (int)height;
    return (struct rectangle){
        x < 0 ? 0 : x, y < 0 ? 0 : y,
        right > (int)d->width ? (int)d->width : right,
        bottom > (int)d->height ? (int)d->height : bottom,
    };
}

static struct rectangle intersect(struct rectangle a, struct rectangle b)
{
    return (struct rectangle){
        a.left > b.left ? a.left : b.left, a.top > b.top ? a.top : b.top,
        a.right < b.right ? a.right : b.right, a.bottom < b.bottom ? a.bottom : b.bottom,
    };
}

static bool empty_rectangle(struct rectangle r)
{
    return r.left >= r.right || r.top >= r.bottom;
}

static struct rectangle union_rectangle(struct rectangle a, struct rectangle b)
{
    if (empty_rectangle(a))
        return b;
    if (empty_rectangle(b))
        return a;
    return (struct rectangle){
        a.left < b.left ? a.left : b.left, a.top < b.top ? a.top : b.top,
        a.right > b.right ? a.right : b.right, a.bottom > b.bottom ? a.bottom : b.bottom,
    };
}

static struct rectangle drawable_bounds(const struct x_drawable *d)
{
    return (struct rectangle){0, 0, d->width, d->height};
}

static void invalidate(struct x_client *c, struct x_drawable *d)
{
    struct x_drawable *top = top_level(c, d);
    if (top)
        top->damage = drawable_bounds(top);
}

static void damage_region(struct x_client *c, struct x_drawable *d, struct rectangle rect, bool paint)
{
    while (d && d->mapped) {
        rect = intersect(rect, drawable_bounds(d));
        if (empty_rectangle(rect))
            return;
        if (d->parent == X_ROOT) {
            d->damage = union_rectangle(d->damage, rect);
            if (paint && !d->presented) {
                d->painted = true;
                d->painted_at = system_uptime_ms();
            }
            return;
        }
        int x = d->x + (int)d->border, y = d->y + (int)d->border;
        rect = (struct rectangle){rect.left + x, rect.top + y, rect.right + x, rect.bottom + y};
        d = window(c, d->parent);
    }
}

static unsigned *pixel_row(const struct x_drawable *d, unsigned y)
{
    unsigned band = y / X_PIXEL_ROWS;
    if (!(d->pixel_bands & (UINT64_C(1) << band)))
        return NULL;
    return pixels + backing[d->pixel_slot * backing_bands + band].first + (y % X_PIXEL_ROWS) * d->width;
}

static unsigned drawable_pixel(const struct x_drawable *d, unsigned x, unsigned y)
{
    const unsigned *row = pixel_row(d, y);
    return row ? row[x] : d->uniform;
}

/* Untouched rows have the drawable's uniform color. Allocate only the band
 * containing a changed pixel, so a thin border does not back an entire pane.
 */
static unsigned *allocate_band(struct x_drawable *d, unsigned y)
{
    unsigned band = y / X_PIXEL_ROWS;
    unsigned rows = d->height - band * X_PIXEL_ROWS;
    if (rows > X_PIXEL_ROWS)
        rows = X_PIXEL_ROWS;
    struct pixel_span span = allocate_pixels(d->width * rows);
    if (!span.count) {
        backing_failed = true;
        return NULL;
    }
    backing[d->pixel_slot * backing_bands + band] = span;
    d->pixel_bands |= UINT64_C(1) << band;
    for (unsigned i = 0; i < span.count; ++i)
        pixels[span.first + i] = d->uniform;
    return pixels + span.first + (y % X_PIXEL_ROWS) * d->width;
}

static int scale_offset(int offset, unsigned source, unsigned target)
{
    return source && source != target ? offset * (int)target / (int)source : offset;
}

static void position(struct x_client *c, struct x_drawable *d, int *x, int *y)
{
    *x = *y = 0;
    while (d) {
        if (d->native) {
            struct solin_window_pointer p;
            if (window_get_pointer(d->native, &p) >= 0) {
                pointer_x = p.origin_x + scale_offset(p.x - p.origin_x, d->native_size.width, d->width);
                pointer_y = p.origin_y + scale_offset(p.y - p.origin_y, d->native_size.height, d->height);
                pointer_buttons = p.buttons;
                *x += p.origin_x;
                *y += p.origin_y;
                return;
            }
        }
        *x += d->x + (int)d->border;
        *y += d->y + (int)d->border;
        d = window(c, d->parent);
    }
}

static bool mapped(struct x_client *c, struct x_drawable *d)
{
    while (d && d->mapped) {
        if (d->parent == X_ROOT)
            return true;
        d = window(c, d->parent);
    }
    return false;
}

static struct x_drawable *child_at(struct x_client *c, uint32_t id, int x, int y)
{
    struct x_drawable *child = NULL;
    for (unsigned i = 0; i < X_DRAWABLES; ++i) {
        struct x_drawable *d = &c->drawables[i];
        if (d->parent != id || !d->mapped || (child && child->order > d->order))
            continue;
        int px, py;
        position(c, d, &px, &py);
        px = x - px;
        py = y - py;
        if (px >= 0 && py >= 0 && px < (int)d->width && py < (int)d->height &&
            (!d->shape.count || pixels[d->shape.first + py * d->width + px]))
            child = d;
    }
    return child;
}

static struct x_drawable *descendant_at(struct x_client *c, struct x_drawable *d, int x, int y)
{
    for (;;) {
        struct x_drawable *child = child_at(c, d->id, x, y);
        if (!child)
            return d;
        d = child;
    }
}

static void focus_event(struct x_client *c, struct x_drawable *d, unsigned kind, unsigned detail)
{
    if (d && (d->event_mask & X_MASK_FOCUS)) {
        uint8_t *p = event(c, kind);
        if (p) {
            p[1] = detail;
            write32(c, p + 4, d->id);
        }
    }
}

static void expose(struct x_client *c, struct x_drawable *d)
{
    if (!d->depth)
        return;
    if (d->event_mask & X_MASK_EXPOSURE) {
        uint8_t *p = event(c, X_EXPOSE);
        if (p) {
            write32(c, p + 4, d->id);
            write16(c, p + 12, d->width);
            write16(c, p + 14, d->height);
        }
    }
    for (unsigned i = 0; i < X_DRAWABLES; ++i)
        if (c->drawables[i].parent == d->id && c->drawables[i].mapped)
            expose(c, &c->drawables[i]);
}

static void structure_event(struct x_client *c, struct x_drawable *d, unsigned kind)
{
    if (d->event_mask & X_MASK_STRUCTURE) {
        uint8_t *p = event(c, kind);
        if (p) {
            write32(c, p + 4, d->id);
            write32(c, p + 8, d->id);
        }
    }
}

static void configure_event(struct x_client *c, struct x_drawable *d, uint32_t above)
{
    const struct x_drawable *parent = window(c, d->parent);
    uint32_t recipients[] = {
        d->event_mask & X_MASK_STRUCTURE ? d->id : 0,
        parent && (parent->event_mask & X_MASK_SUBSTRUCTURE) ? d->parent : 0,
    };
    for (unsigned i = 0; i < sizeof(recipients) / sizeof(*recipients); ++i) {
        if (!recipients[i])
            continue;
        uint8_t *p = event(c, X_CONFIGURE_NOTIFY);
        if (!p)
            return;
        write32(c, p + 4, recipients[i]);
        write32(c, p + 8, d->id);
        write32(c, p + 12, above);
        write16(c, p + 16, d->x);
        write16(c, p + 18, d->y);
        write16(c, p + 20, d->width);
        write16(c, p + 22, d->height);
        write16(c, p + 24, d->border);
        p[26] = d->override_redirect;
    }
}

static struct pixel_span resize_shape(const struct x_drawable *d, struct pixel_span shape,
                                      unsigned width, unsigned height)
{
    if (!shape.count)
        return shape;
    struct pixel_span next = allocate_pixels(width * height);
    if (next.count) {
        unsigned cols = width < d->width ? width : d->width;
        unsigned rows = height < d->height ? height : d->height;
        memset(pixels + next.first, 0, next.count * sizeof(*pixels));
        for (unsigned y = 0; y < rows; ++y)
            memcpy(pixels + next.first + y * width, pixels + shape.first + y * d->width,
                   cols * sizeof(*pixels));
    }
    return next;
}

static void configure_size(struct x_client *c, struct x_drawable *d,
                           unsigned width, unsigned height)
{
    if (width == d->width && height == d->height)
        return;
    d->pixel_bands = 0;
    d->shape = resize_shape(d, d->shape, width, height);
    d->clip_shape = resize_shape(d, d->clip_shape, width, height);
    d->uniform = d->background;
    d->width = width;
    d->height = height;
    invalidate(c, d);
}

static unsigned desktop_class(struct x_client *c, const struct x_drawable *d)
{
    const struct x_property *p = property(c, d->id, X_WM_CLASS, false);
    if (!p || p->format != 8 || p->type != X_STRING)
        return 0;
    static const char *const classes[] = {
        [SOLIN_WINDOW_X11_EYES] = "xeyes", [SOLIN_WINDOW_X11_TERM] = "xterm",
        [SOLIN_WINDOW_X11_MESSAGE] = "xmessage", [SOLIN_WINDOW_X11_EDIT] = "xedit",
    };
    for (unsigned i = SOLIN_WINDOW_X11_EYES; i <= SOLIN_WINDOW_X11_EDIT; ++i) {
        size_t length = strlen(classes[i]) + 1;
        if (p->length >= length && !memcmp(property_bytes(p), classes[i], length))
            return i;
    }
    return 0;
}

static bool is_tooltip(struct x_client *c, const struct x_drawable *d)
{
    if (!d->override_redirect)
        return false;
    uint32_t type_atom = named_atom("_NET_WM_WINDOW_TYPE");
    uint32_t tooltip_atom = named_atom("_NET_WM_WINDOW_TYPE_TOOLTIP");
    const struct x_property *p = type_atom ? property(c, d->id, type_atom, false) : NULL;
    if (!p || !tooltip_atom || p->type != X_ATOM || p->format != 32)
        return false;
    const uint8_t *bytes = property_bytes(p);
    for (unsigned i = 0; i + 4 <= p->length; i += 4)
        if (read32(c, bytes + i) == tooltip_atom)
            return true;
    return false;
}

static struct solin_window_position popup_position(struct x_client *c, const struct x_drawable *d,
                                                    int x, int y)
{
    struct x_drawable *parent = window(c, d->popup_for);
    if (parent) {
        int left, top;
        position(c, parent, &left, &top);
        x = left + scale_offset(x - left, parent->width, parent->native_size.width);
        y = top + scale_offset(y - top, parent->height, parent->native_size.height);
    }
    return (struct solin_window_position){x, y};
}

static void open_popup(struct x_client *c, struct x_drawable *d)
{
    uint32_t transient_atom = named_atom("WM_TRANSIENT_FOR");
    const struct x_property *p = transient_atom ? property(c, d->id, transient_atom, false) : NULL;
    struct x_drawable *parent = NULL;
    if (p && p->format == 32 && p->length == 4)
        parent = top_level(c, window(c, read32(c, property_bytes(p))));
    if (!parent || !parent->native || parent->popup)
        parent = top_level(c, window(c, desktop_focus));
    if (!parent || !parent->native || parent->popup)
        return;
    d->popup_for = parent->id;
    struct solin_window_open request = {.width = d->width, .height = d->height};
    struct solin_window_popup popup = {
        .position = popup_position(c, d, d->x, d->y),
        .flags = is_tooltip(c, d) ? SOLIN_POPUP_POINTER_PASSTHROUGH : 0,
    };
    long native = window_call(SOLIN_WINDOW_OPEN_POPUP, parent->native, (unsigned long)&request,
                              (unsigned long)&popup);
    if (native > 0)
        d->native = native;
}

static struct solin_display_size fit_window(unsigned width, unsigned height)
{
    const unsigned max_width = screen.width - 2;
    if (width > max_width) {
        height = (height * max_width + width - 1) / width;
        width = max_width;
    }
    if (height > screen.height) {
        width = (width * screen.height + height - 1) / height;
        height = screen.height;
    }
    return (struct solin_display_size){width, height};
}

static struct solin_display_size size_hints(struct x_client *c, const struct x_drawable *d,
                                           unsigned width, unsigned height,
                                           struct solin_display_size fit)
{
    unsigned min_width = width < 64 ? width : 64;
    unsigned min_height = height < 32 ? height : 32;
    const struct x_property *hints = property(c, d->id, X_WM_NORMAL_HINTS, false);
    if (hints && hints->type == X_WM_SIZE_HINTS && hints->format == 32 && hints->length >= 36) {
        const uint8_t *bytes = property_bytes(hints);
        unsigned flags = read32(c, bytes);
        if (flags & (1u << 4)) { /* PMinSize */
            unsigned hint_width = read32(c, bytes + 20);
            unsigned hint_height = read32(c, bytes + 24);
            if (hint_width && hint_width <= width)
                min_width = hint_width;
            if (hint_height && hint_height <= height)
                min_height = hint_height;
        }
        if ((flags & (3u << 4)) == (3u << 4) &&
            read32(c, bytes + 20) == width && read32(c, bytes + 24) == height &&
            read32(c, bytes + 28) == width && read32(c, bytes + 32) == height)
            min_width = min_height = 0;
    }
    return (struct solin_display_size){
        min_width > fit.width ? fit.width : min_width,
        min_height > fit.height ? fit.height : min_height,
    };
}

static long open_toplevel(struct x_client *c, struct x_drawable *d)
{
    struct solin_display_size fit = fit_window(d->width, d->height);
    struct solin_window_open request = {.width = fit.width, .height = fit.height, .title = "X11"};
    const struct x_property *p = property(c, d->id, named_atom("_NET_WM_NAME"), false);
    if (!p || p->format != 8 || !p->length || p->type != X_UTF8_STRING)
        p = property(c, d->id, X_WM_NAME, false);
    if (!p || p->format != 8 || !p->length ||
        (p->type != X_STRING && p->type != X_UTF8_STRING))
        p = property(c, d->id, X_WM_CLASS, false);
    if (p && p->format == 8 && p->length && (p->type == X_STRING || p->type == X_UTF8_STRING)) {
        const uint8_t *bytes = property_bytes(p);
        unsigned size = 0;
        while (size < p->length && size + 1 < sizeof(request.title) && bytes[size]) {
            request.title[size] = bytes[size] >= ' ' && bytes[size] <= '~' ? bytes[size] : '?';
            ++size;
        }
        request.title[size] = 0;
    }
    struct solin_display_size minimum = size_hints(c, d, d->width, d->height, fit);
    unsigned tag = desktop_class(c, d);
    unsigned long hint = minimum.width && minimum.height ? (unsigned long)&minimum : 0;
    long native = window_call(SOLIN_WINDOW_OPEN_STAGED, tag, (unsigned long)&request, hint);
    if (native == SOLIN_DISPLAY_INVALID)
        native = window_call(SOLIN_WINDOW_OPEN, tag, (unsigned long)&request, hint);
    if (native > 0)
        d->native_size = fit;
    return native;
}

static bool map_window(struct x_client *c, struct x_drawable *d)
{
    if (d->mapped)
        return true;
    if (d->parent == X_ROOT && d->depth) {
        d->popup = d->override_redirect;
        if (d->popup) {
            open_popup(c, d);
        } else {
            long native = open_toplevel(c, d);
            if (native <= 0)
                return false;
            d->native = native;
        }
    }
    d->mapped = true;
    if (d->native) {
        d->mapped_at = system_uptime_ms();
        d->painted = d->presented = false;
    }
    invalidate(c, d);
    structure_event(c, d, X_MAP_NOTIFY);
    if (mapped(c, d))
        expose(c, d);
    return true;
}

static void unmap_window(struct x_client *c, struct x_drawable *d)
{
    if (!d->mapped)
        return;
    if (d->native) {
        window_close(d->native);
        d->native = 0;
        d->native_size = (struct solin_display_size){0};
    }
    if (desktop_focus == d->id)
        desktop_focus = 0;
    if (c->pointer_window == d->id)
        c->pointer_window = 0;
    d->mapped = false;
    if (pointer_owner == c && !mapped(c, window(c, c->pointer_grab.window)))
        pointer_owner = NULL;
    if (keyboard_owner == c && !mapped(c, window(c, c->keyboard_grab)))
        keyboard_owner = NULL;
    struct x_drawable *focused = window(c, c->focus);
    if (focused && !mapped(c, focused)) {
        focus_event(c, focused, X_FOCUS_OUT, 3); /* NotifyNonlinear */
        c->focus = c->focus_revert == 2 ? d->parent : c->focus_revert;
        c->focus_revert = 0;
    }
    invalidate(c, d);
    structure_event(c, d, X_UNMAP_NOTIFY);
}

static unsigned reparent_window(const struct x_request *r, struct x_drawable *d)
{
    struct x_client *c = r->client;
    uint32_t parent_id = req32(r, 8);
    struct x_drawable *parent = window(c, parent_id);
    if (!d)
        return X_BAD_MATCH;
    if (parent_id != X_ROOT && !parent)
        return X_BAD_WINDOW;
    if (d->depth && parent && !parent->depth)
        return X_BAD_MATCH;
    for (struct x_drawable *ancestor = parent; ancestor; ancestor = window(c, ancestor->parent))
        if (ancestor == d)
            return X_BAD_MATCH;

    struct x_drawable *old_parent = window(c, d->parent);
    const uint32_t recipients[] = {
        d->event_mask & X_MASK_STRUCTURE ? d->id : 0,
        old_parent && (old_parent->event_mask & X_MASK_SUBSTRUCTURE) ? old_parent->id : 0,
        parent && parent != old_parent && (parent->event_mask & X_MASK_SUBSTRUCTURE) ? parent->id : 0,
    };
    bool was_mapped = d->mapped;
    unmap_window(c, d);
    d->parent = parent_id;
    d->x = req_position(r, 12);
    d->y = req_position(r, 14);
    d->order = ++order;
    for (unsigned i = 0; i < sizeof(recipients) / sizeof(*recipients); ++i) {
        if (!recipients[i])
            continue;
        uint8_t *p = event(c, X_REPARENT_NOTIFY);
        if (p) {
            write32(c, p + 4, recipients[i]);
            write32(c, p + 8, d->id);
            write32(c, p + 12, d->parent);
            write16(c, p + 16, d->x);
            write16(c, p + 18, d->y);
            p[20] = d->override_redirect;
        }
    }
    return !was_mapped || map_window(c, d) ? 0 : X_BAD_ALLOC;
}

static void release_selections(struct x_client *c, uint32_t window_id);

static void destroy_window(struct x_client *c, struct x_drawable *d)
{
    release_selections(NULL, d->id);
    unmap_window(c, d);
    for (unsigned i = 0; i < X_DRAWABLES; ++i)
        if (c->drawables[i].parent == d->id)
            destroy_window(c, &c->drawables[i]);
    for (unsigned i = 0; i < c->property_slots; ++i)
        if (c->properties[i].window == d->id)
            c->properties[i] = (struct x_property){0};
    for (unsigned i = 0; i < X_BUTTON_GRABS; ++i)
        if (c->button_grabs[i].window == d->id)
            c->button_grabs[i].window = 0;
    structure_event(c, d, X_DESTROY_NOTIFY);
    memset(d, 0, sizeof(*d));
}

static void put_pixel(struct x_drawable *d, const struct x_gc *gc,
                      unsigned x, unsigned y, uint32_t source)
{
    if (backing_failed || (d->clip_shape.count && !pixels[d->clip_shape.first + y * d->width + x]))
        return;
    if (gc->clip_set) {
        bool visible = false;
        int cx = (int)x - gc->clip_x, cy = (int)y - gc->clip_y;
        for (unsigned i = 0; i < gc->clip_count; ++i) {
            const struct rectangle *clip = &gc->clip[i];
            if (cx >= clip->left && cx < clip->right && cy >= clip->top && cy < clip->bottom) {
                visible = true;
                break;
            }
        }
        if (!visible)
            return;
    }
    unsigned *row = pixel_row(d, y);
    uint32_t prior = row ? row[x] : d->uniform;
    uint32_t result;
    switch (gc->function) {
    case 0: result = 0; break;
    case 1: result = source & prior; break;
    case 2: result = source & ~prior; break;
    case 3: result = source; break;
    case 4: result = ~source & prior; break;
    case 5: return;
    case 6: result = source ^ prior; break;
    case 7: result = source | prior; break;
    case 8: result = ~(source | prior); break;
    case 9: result = ~(source ^ prior); break;
    case 10: result = ~prior; break;
    case 11: result = source | ~prior; break;
    case 12: result = ~source; break;
    case 13: result = ~source | prior; break;
    case 14: result = ~(source & prior); break;
    default: result = ~0u; break;
    }
    unsigned depth_mask = d->depth == 1 ? 1u : 0xffffffu;
    unsigned plane_mask = gc->plane_mask & depth_mask;
    result = (prior & ~plane_mask) | (result & plane_mask);
    if (result != prior) {
        if (!row)
            row = allocate_band(d, y);
        if (row)
            row[x] = result;
    }
}

static void fill_rectangle(struct x_drawable *d, const struct x_gc *gc,
                           int x, int y, unsigned width, unsigned height)
{
    struct rectangle clip = clipped(d, x, y, width, height);
    for (int row = clip.top; row < clip.bottom; ++row)
        for (int col = clip.left; col < clip.right; ++col)
            put_pixel(d, gc, col, row, gc->foreground);
}

struct point {
    int x, y;
};

static unsigned line_region(const struct x_drawable *d, struct point p)
{
    return (p.x < 0 ? 1 : p.x >= (int)d->width ? 2 : 0) |
           (p.y < 0 ? 4 : p.y >= (int)d->height ? 8 : 0);
}

static bool clip_line(const struct x_drawable *d, struct point *a, struct point *b)
{
    for (;;) {
        unsigned first = line_region(d, *a), last = line_region(d, *b);
        if (!(first | last))
            return true;
        if (first & last)
            return false;
        unsigned side = first ? first : last;
        struct point *out = first ? a : b;
        int64_t dx = b->x - a->x, dy = b->y - a->y;
        if (side & 12) {
            int y = side & 4 ? 0 : (int)d->height - 1;
            *out = (struct point){a->x + dx * (y - a->y) / dy, y};
        } else {
            int x = side & 1 ? 0 : (int)d->width - 1;
            *out = (struct point){x, a->y + dy * (x - a->x) / dx};
        }
    }
}

static int abs_delta(int a, int b)
{
    return a < b ? b - a : a - b;
}

static int64_t floor_sqrt(int64_t value)
{
    int64_t result = 0;
    for (int64_t bit = 1L << 17; bit; bit >>= 1) {
        int64_t next = result | bit;
        if (next * next <= value)
            result = next;
    }
    return result;
}

static void wide_line(struct x_drawable *d, const struct x_gc *gc,
                      struct point a, struct point b)
{
    int width = gc->line_width, radius = (width + 1) / 2;
    int left = (a.x < b.x ? a.x : b.x) - radius;
    int top = (a.y < b.y ? a.y : b.y) - radius;
    struct rectangle clip = clipped(d, left, top, abs_delta(a.x, b.x) + 2 * radius,
                                    abs_delta(a.y, b.y) + 2 * radius);
    int64_t dx = b.x - a.x, dy = b.y - a.y;
    int64_t length_squared = dx * dx + dy * dy, length = floor_sqrt(length_squared);
    int64_t edge = width * length, radius_squared = (int64_t)width * width;
    for (int y = clip.top; y < clip.bottom; ++y)
        for (int x = clip.left; x < clip.right; ++x) {
            int64_t px = 2L * (x - a.x) + 1, py = 2L * (y - a.y) + 1;
            int64_t dot = px * dx + py * dy;
            bool inside;
            if (!length || dot < 0 || dot > 2 * length_squared) {
                if (dot > 0) {
                    px -= 2 * dx;
                    py -= 2 * dy;
                }
                inside = gc->cap_style == 2 && px * px + py * py <= radius_squared;
                if (gc->cap_style == 3 && length) {
                    int64_t cross = px * dy - py * dx;
                    inside = dot >= -edge && dot <= 2 * length_squared + edge &&
                             cross >= -edge && cross <= edge;
                }
            } else {
                int64_t cross = px * dy - py * dx;
                inside = cross >= -edge && cross <= edge;
            }
            if (inside)
                put_pixel(d, gc, x, y, gc->foreground);
        }
}

static void line_segment(struct x_drawable *d, const struct x_gc *gc,
                         struct point a, struct point b, bool draw_last)
{
    if (gc->line_width > 1) {
        wide_line(d, gc, a, b);
        return;
    }
    struct point end = b;
    if (!clip_line(d, &a, &b))
        return;
    bool clipped_end = b.x != end.x || b.y != end.y;
    int dx = abs_delta(a.x, b.x), dy = -abs_delta(a.y, b.y);
    int sx = a.x < b.x ? 1 : -1, sy = a.y < b.y ? 1 : -1;
    int error = dx + dy;
    while (a.x != b.x || a.y != b.y) {
        put_pixel(d, gc, a.x, a.y, gc->foreground);
        int twice = 2 * error;
        if (twice >= dy) {
            error += dy;
            a.x += sx;
        }
        if (twice <= dx) {
            error += dx;
            a.y += sy;
        }
    }
    if (clipped_end || (draw_last && gc->cap_style))
        put_pixel(d, gc, b.x, b.y, gc->foreground);
}

static unsigned outlines(const struct x_request *r, struct x_drawable *d,
                         const struct x_gc *gc)
{
    bool polyline = r->op == X_POLY_LINE;
    unsigned step = polyline ? 4 : 8;
    if ((r->length - 12) % step)
        return X_BAD_LENGTH;
    if (polyline && r->detail > 1)
        return X_BAD_VALUE;
    struct point previous = {0, 0};
    for (unsigned off = 12; off < r->length; off += step) {
        struct point a = {req_position(r, off), req_position(r, off + 2)};
        if (polyline) {
            if (off > 12) {
                if (r->detail) {
                    a.x += previous.x;
                    a.y += previous.y;
                }
                line_segment(d, gc, previous, a, off + step == r->length);
            }
            previous = a;
        } else if (r->op == X_POLY_SEGMENT) {
            struct point b = {req_position(r, off + 4), req_position(r, off + 6)};
            line_segment(d, gc, a, b, true);
        } else {
            unsigned width = req16(r, off + 4), height = req16(r, off + 6);
            fill_rectangle(d, gc, a.x, a.y, width + 1, 1);
            if (height)
                fill_rectangle(d, gc, a.x, a.y + (int)height, width + 1, 1);
            if (height > 1) {
                fill_rectangle(d, gc, a.x, a.y + 1, 1, height - 1);
                if (width)
                    fill_rectangle(d, gc, a.x + (int)width, a.y + 1, 1, height - 1);
            }
        }
    }
    return 0;
}

#include "xserver_font.h"

/* Full X11 arcs use integer pixel centers. Scale each axis to keep the
   ellipse test in integer arithmetic even when the input is mostly clipped. */
static void fill_ellipse(struct x_drawable *d, const struct x_gc *gc,
                         int x, int y, unsigned width, unsigned height)
{
    if (!width || !height)
        return;
    struct rectangle clip = clipped(d, x, y, width, height);
    for (int row = clip.top; row < clip.bottom; ++row) {
        long dy = (2 * (row - y) + 1 - (int)height) * 65536L / height;
        long remaining = 65536L * 65536L - dy * dy;
        for (int col = clip.left; col < clip.right; ++col) {
            long dx = (2 * (col - x) + 1 - (int)width) * 65536L / width;
            if (dx * dx <= remaining)
                put_pixel(d, gc, col, row, gc->foreground);
        }
    }
}

static bool value_list(const struct x_request *r, unsigned offset, uint32_t mask)
{
    unsigned items = 0;
    for (; mask; mask &= mask - 1)
        ++items;
    return r->length == offset + items * 4;
}

static void window_values(const struct x_request *r, struct x_drawable *d,
                          unsigned offset, uint32_t mask)
{
    for (unsigned bit = 1; mask; bit <<= 1) {
        if (!(mask & bit))
            continue;
        mask &= ~bit;
        uint32_t value = req32(r, offset);
        offset += 4;
        if (bit == X_MASK_BACKGROUND)
            d->background = value & 0xffffffu;
        if (bit == X_MASK_BORDER)
            d->border_color = value & 0xffffffu;
        if (bit == X_MASK_EVENTS)
            d->event_mask = value;
        if (bit == X_MASK_OVERRIDE)
            d->override_redirect = value != 0;
        if (bit == X_MASK_NO_PROPAGATE)
            d->no_propagate = value;
    }
}

static unsigned gc_values(const struct x_request *r, struct x_gc *gc, unsigned offset,
                          uint32_t mask)
{
    struct x_gc next = *gc;
    for (unsigned bit = 1; mask; bit <<= 1) {
        if (!(mask & bit))
            continue;
        mask &= ~bit;
        uint32_t value = req32(r, offset);
        offset += 4;
        switch (bit) {
        case X_GC_FUNCTION: next.function = value & 15; break;
        case X_GC_PLANE_MASK: next.plane_mask = value; break;
        case X_GC_FOREGROUND: next.foreground = value; break;
        case X_GC_BACKGROUND: next.background = value; break;
        case X_GC_LINE_WIDTH: next.line_width = (uint16_t)value; break;
        case X_GC_CAP_STYLE: next.cap_style = value; break;
        case X_GC_GRAPHICS_EXPOSURES: next.graphics_exposures = value != 0; break;
        case X_GC_CLIP_X: next.clip_x = (int16_t)value; break;
        case X_GC_CLIP_Y: next.clip_y = (int16_t)value; break;
        case X_GC_CLIP_MASK:
            if (!value)
                next.clip_set = false;
            break;
        case X_GC_FONT: {
            const struct x_font *face = font(r->client, value);
            if (!face)
                return X_BAD_FONT;
            next.font = face->face;
            break;
        }
        }
    }
    *gc = next;
    return 0;
}

static unsigned create_window(const struct x_request *r)
{
    struct x_client *c = r->client;
    uint32_t id = req32(r, 4), parent = req32(r, 8), visual = req32(r, 24);
    uint32_t mask = req32(r, 28);
    struct x_drawable *ancestor = window(c, parent);
    unsigned class = req16(r, 22), border = req16(r, 20);
    if (!value_list(r, 32, mask) || (mask & ~0x7fffu))
        return X_BAD_LENGTH;
    if (!new_id(c, id))
        return X_BAD_ID;
    if (!ancestor && parent != X_ROOT)
        return X_BAD_WINDOW;
    if (class == X_COPY_FROM_PARENT)
        class = ancestor && !ancestor->depth ? X_INPUT_ONLY : X_INPUT_OUTPUT;
    if (class > X_INPUT_ONLY)
        return X_BAD_VALUE;
    if (visual && visual != X_VISUAL)
        return X_BAD_MATCH;
    if (class == X_INPUT_ONLY ? r->detail || border || (mask & ~X_INPUT_ONLY_ATTRIBUTES)
                              : (r->detail && r->detail != 24) || (ancestor && !ancestor->depth))
        return X_BAD_MATCH;
    struct x_drawable *d = create_drawable(c, id, req16(r, 16), req16(r, 18));
    if (!d)
        return X_BAD_ALLOC;
    d->x = req_position(r, 12);
    d->y = req_position(r, 14);
    d->border = border;
    d->parent = parent;
    d->depth = class == X_INPUT_ONLY ? 0 : 24;
    window_values(r, d, 32, mask);
    d->uniform = d->background;
    return 0;
}

static void property_event(struct x_client *c, struct x_drawable *d, uint32_t atom,
                           unsigned state)
{
    if (!d || !(d->event_mask & X_MASK_PROPERTY))
        return;
    uint8_t *p = event(c, X_PROPERTY_NOTIFY);
    if (!p)
        return;
    write32(c, p + 4, d->id);
    write32(c, p + 8, atom);
    write32(c, p + 12, system_uptime_ms());
    p[16] = state;
}

#include "xserver_selection.h"

static unsigned change_property(const struct x_request *r, struct x_drawable *d)
{
    struct x_client *c = r->client;
    uint32_t id = req32(r, 4), atom = req32(r, 8), type = req32(r, 12);
    unsigned format = r->bytes[16], count = req32(r, 20);
    if (!atom_name(atom) || !atom_name(type))
        return X_BAD_ATOM;
    if (r->detail > 2 || (format != 8 && format != 16 && format != 32))
        return X_BAD_VALUE;
    unsigned unit = format / 8;
    if (count > (r->length - 24) / unit || padded(count * unit) != r->length - 24)
        return X_BAD_LENGTH;
    if (id == X_SELECTION_WINDOW)
        return bridge_property(r, atom, type, format, count * unit);
    struct x_client *owner = d ? client_for_window(id) : c;
    struct x_property *p = property(owner, id, atom, true);
    if (!p)
        return X_BAD_ALLOC;
    unsigned size = count * unit, prior = !r->detail || !p->window ? 0 : p->length;
    if (prior && (p->type != type || p->format != format))
        return X_BAD_MATCH;
    if (!reserve_property(p, size + prior, prior))
        return X_BAD_ALLOC;
    uint8_t *bytes = property_bytes(p);
    if (prior && r->detail == 1)
        memmove(bytes + size, bytes, prior);
    change_byte_order(owner, bytes + (r->detail == 2 ? prior : 0), c, r->bytes + 24, format, size);
    p->window = id;
    p->name = atom;
    p->type = type;
    p->format = format;
    p->length = size + prior;
    property_event(owner, d, atom, 0);
    return 0;
}

static unsigned get_property(const struct x_request *r, struct x_drawable *d)
{
    struct x_client *c = r->client;
    uint32_t atom = req32(r, 8), type = req32(r, 12);
    if (!atom_name(atom) || (type && !atom_name(type)))
        return X_BAD_ATOM;
    struct x_client *owner = d ? client_for_window(d->id) : c;
    struct x_property *property_value = property(owner, req32(r, 4), atom, false);
    if (!property_value) {
        reply(c, 0, 0);
        return 0;
    }
    unsigned length = property_value->length;
    if (type && type != property_value->type) {
        uint8_t *p = reply(c, property_value->format, 0);
        if (p) {
            write32(c, p + 8, property_value->type);
            write32(c, p + 12, length);
        }
        return 0;
    }
    uint64_t offset = (uint64_t)req32(r, 16) * 4, limit = (uint64_t)req32(r, 20) * 4;
    if (offset > length)
        return X_BAD_VALUE;
    unsigned size = length - offset;
    if (size > limit)
        size = limit;
    if (size > X_REPLY_BYTES - 32)
        size = X_REPLY_BYTES - 32;
    if (32 + padded(size) > sizeof(c->output) - c->output_length)
        return X_DEFER_REPLY;
    unsigned after = length - offset - size;
    uint8_t *p = reply(c, property_value->format, size);
    if (p) {
        write32(c, p + 8, property_value->type);
        write32(c, p + 12, after);
        write32(c, p + 16, size / (property_value->format / 8));
        change_byte_order(c, p + 32, owner, property_bytes(property_value) + offset,
                          property_value->format, size);
    }
    if (r->detail && !after) {
        *property_value = (struct x_property){0};
        property_event(owner, d, atom, 1);
    }
    return 0;
}

static void copy_image_row(struct x_drawable *d, const uint8_t *source,
                           unsigned y, unsigned left, unsigned right)
{
    unsigned *dest = pixel_row(d, y);
    for (unsigned x = left; x < right; ++x, source += 4) {
        unsigned value = source[0] | (source[1] << 8) | (source[2] << 16);
        if (!dest && value != d->uniform) {
            dest = allocate_band(d, y);
            if (!dest)
                return;
        }
        if (dest)
            dest[x] = value;
    }
}

static unsigned put_image(const struct x_request *r, struct x_drawable *d,
                          const struct x_gc *gc)
{
    unsigned width = req16(r, 12), height = req16(r, 14);
    int x = req_position(r, 16), y = req_position(r, 18);
    unsigned left_pad = r->bytes[20], depth = r->bytes[21];
    bool bitmap = depth == 1;
    if ((r->detail > 2) || (r->detail == 0 && !bitmap) ||
        (r->detail == 1 && !bitmap) || (r->detail && depth != d->depth) ||
        (!bitmap && depth != 24) || left_pad >= 32 || (r->detail == 2 && left_pad))
        return X_BAD_MATCH;
    unsigned stride = bitmap ? ((left_pad + width + 31) / 32) * 4 : width * 4;
    if ((uint64_t)stride * height != r->length - 24)
        return X_BAD_LENGTH;
    struct rectangle clip = clipped(d, x, y, width, height);
    if (empty_rectangle(clip))
        return 0;
    bool copy = !bitmap && gc->function == 3 && (gc->plane_mask & 0xffffffu) == 0xffffffu &&
                !gc->clip_set && !d->clip_shape.count;
    for (int py = clip.top; py < clip.bottom && !backing_failed; ++py) {
        const uint8_t *row = r->bytes + 24 + (py - y) * stride;
        if (copy) {
            copy_image_row(d, row + (clip.left - x) * 4, py, clip.left, clip.right);
            continue;
        }
        for (int px = clip.left; px < clip.right; ++px) {
            unsigned column = px - x, value;
            if (bitmap) {
                unsigned bit = column + left_pad;
                value = (row[bit / 8] >> (bit % 8)) & 1;
                if (r->detail == 0)
                    value = value ? gc->foreground : gc->background;
            } else {
                const uint8_t *source = row + column * 4;
                value = source[0] | (source[1] << 8) | (source[2] << 16);
            }
            put_pixel(d, gc, px, py, value);
        }
    }
    damage_region(r->client, d, clip, true);
    return backing_failed ? X_BAD_ALLOC : 0;
}

static unsigned get_image(const struct x_request *r, const struct x_drawable *d)
{
    if (r->length != 20)
        return X_BAD_LENGTH;
    if (r->detail != 2) /* ZPixmap */
        return X_BAD_VALUE;
    if (!d)
        return X_BAD_DRAWABLE;

    int x = req_position(r, 8), y = req_position(r, 10);
    unsigned width = req16(r, 12), height = req16(r, 14);
    if (x < 0 || y < 0 || !width || !height || x + width > d->width || y + height > d->height)
        return X_BAD_MATCH;

    bool bitmap = d->depth == 1;
    unsigned stride = bitmap ? ((width + 31) / 32) * 4 : width * 4;
    unsigned bytes = stride * height;
    struct x_client *c = r->client;
    if (bytes > sizeof(c->output) - 32)
        return X_BAD_ALLOC;
    if (bytes + 32 > sizeof(c->output) - c->output_length)
        return X_DEFER_REPLY;

    uint8_t *p = reply(c, d->depth, bytes);
    write32(c, p + 8, d->parent ? X_VISUAL : 0);
    unsigned mask = req32(r, 16);
    for (unsigned row = 0; row < height; ++row) {
        uint8_t *dest = p + 32 + row * stride;
        for (unsigned col = 0; col < width; ++col) {
            unsigned color = drawable_pixel(d, x + col, y + row) & mask;
            if (bitmap) {
                dest[col / 8] |= (color & 1u) << (col % 8);
            } else {
                /* Image bytes use the LSB-first order advertised in setup. */
                dest[col * 4] = color;
                dest[col * 4 + 1] = color >> 8;
                dest[col * 4 + 2] = color >> 16;
            }
        }
    }
    return 0;
}

static unsigned shape_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    if (r->detail == 0) { /* ShapeQueryVersion */
        if (r->length != 4)
            return X_BAD_LENGTH;
        uint8_t *p = reply(c, 0, 0);
        if (p) {
            write16(c, p + 8, 1);
            write16(c, p + 10, 0);
        }
        return 0;
    }
    if (r->detail != 2) /* ShapeMask */
        return X_BAD_IMPLEMENTATION;
    if (r->length != 20)
        return X_BAD_LENGTH;
    unsigned operation = r->bytes[4], kind = r->bytes[5];
    struct x_drawable *d = window(c, req32(r, 8));
    uint32_t pixmap = req32(r, 16);
    struct x_drawable *mask = drawable(c, pixmap);
    if (!d)
        return X_BAD_WINDOW;
    if (pixmap && (!mask || mask->parent))
        return X_BAD_PIXMAP;
    if (operation || kind > 1 || (mask && mask->depth != 1))
        return X_BAD_MATCH;
    struct pixel_span *shape = kind == 0 ? &d->shape : &d->clip_shape;
    if (!mask) {
        shape->count = 0;
    } else {
        if (!shape->count) {
            *shape = allocate_pixels(d->width * d->height);
            if (!shape->count)
                return X_BAD_ALLOC;
        }
        int x = req_position(r, 12), y = req_position(r, 14);
        for (unsigned row = 0; row < d->height; ++row) {
            for (unsigned col = 0; col < d->width; ++col) {
                int mx = (int)col - x, my = (int)row - y;
                bool inside = mx >= 0 && my >= 0 && mx < (int)mask->width && my < (int)mask->height;
                pixels[shape->first + row * d->width + col] =
                    inside && drawable_pixel(mask, mx, my);
            }
        }
    }
    invalidate(c, d);
    return 0;
}

/* Protocol request lengths include the four-byte request header. */
static const uint8_t minimum_lengths[128] = {
    [X_CREATE_WINDOW] = 32, [X_CHANGE_WINDOW_ATTRIBUTES] = 12,
    [X_GET_WINDOW_ATTRIBUTES] = 8, [X_DESTROY_WINDOW] = 8, [X_REPARENT_WINDOW] = 16, [X_MAP_WINDOW] = 8,
    [X_MAP_SUBWINDOWS] = 8, [X_UNMAP_WINDOW] = 8, [X_CONFIGURE_WINDOW] = 12,
    [X_GET_GEOMETRY] = 8, [X_QUERY_TREE] = 8,
    [X_INTERN_ATOM] = 8, [X_GET_ATOM_NAME] = 8, [X_CHANGE_PROPERTY] = 24,
    [X_DELETE_PROPERTY] = 12, [X_GET_PROPERTY] = 24,
    [X_SET_SELECTION_OWNER] = 16, [X_GET_SELECTION_OWNER] = 8, [X_CONVERT_SELECTION] = 24,
    [X_SEND_EVENT] = 44, [X_GRAB_BUTTON] = 24,
    [X_GRAB_POINTER] = 24, [X_UNGRAB_POINTER] = 8,
    [X_UNGRAB_BUTTON] = 12, [X_CHANGE_ACTIVE_POINTER_GRAB] = 16,
    [X_GRAB_KEYBOARD] = 16, [X_UNGRAB_KEYBOARD] = 8, [X_ALLOW_EVENTS] = 8, [X_QUERY_POINTER] = 8,
    [X_GRAB_SERVER] = 4, [X_UNGRAB_SERVER] = 4,
    [X_TRANSLATE_COORDINATES] = 16, [X_SET_INPUT_FOCUS] = 12,
    [X_GET_INPUT_FOCUS] = 4, [X_QUERY_KEYMAP] = 4,
    [X_OPEN_FONT] = 12, [X_CLOSE_FONT] = 8, [X_QUERY_FONT] = 8,
    [X_QUERY_TEXT_EXTENTS] = 8, [X_LIST_FONTS] = 8, [X_LIST_FONTS_WITH_INFO] = 8,
    [X_CREATE_PIXMAP] = 16, [X_FREE_PIXMAP] = 8, [X_CREATE_GC] = 16,
    [X_CHANGE_GC] = 12, [X_SET_CLIP_RECTANGLES] = 12, [X_FREE_GC] = 8,
    [X_CLEAR_AREA] = 16, [X_COPY_AREA] = 28, [X_COPY_PLANE] = 32,
    [X_POLY_FILL_RECTANGLE] = 12, [X_POLY_FILL_ARC] = 12, [X_PUT_IMAGE] = 24, [X_GET_IMAGE] = 20,
    [X_POLY_LINE] = 12, [X_POLY_SEGMENT] = 12, [X_POLY_RECTANGLE] = 12,
    [X_POLY_TEXT8] = 16, [X_POLY_TEXT16] = 16, [X_IMAGE_TEXT8] = 16, [X_IMAGE_TEXT16] = 16,
    [X_ALLOC_COLOR] = 16, [X_ALLOC_NAMED_COLOR] = 12, [X_QUERY_COLORS] = 8,
    [X_LOOKUP_COLOR] = 12, [X_CREATE_GLYPH_CURSOR] = 32, [X_FREE_CURSOR] = 8,
    [X_RECOLOR_CURSOR] = 20, [X_QUERY_EXTENSION] = 8, [X_LIST_EXTENSIONS] = 4,
    [X_GET_KEYBOARD_MAPPING] = 8, [X_GET_MODIFIER_MAPPING] = 4, [X_NO_OPERATION] = 4,
};

static unsigned configure_window(const struct x_request *r, struct x_drawable *d)
{
    struct x_client *c = r->client;
    unsigned mask = req16(r, 8);
    if (!value_list(r, 12, mask))
        return X_BAD_LENGTH;
    if (mask & ~0x7fu)
        return X_BAD_VALUE;
    int x = d->x, y = d->y;
    unsigned width = d->width, height = d->height, border = d->border;
    uint32_t sibling = 0;
    unsigned mode = 0;
    unsigned offset = 12;
    for (unsigned bit = 0; bit < 7; ++bit) {
        if (!(mask & (1u << bit)))
            continue;
        uint32_t value = req32(r, offset);
        offset += 4;
        switch (bit) {
        case 0: x = (int16_t)value; break;
        case 1: y = (int16_t)value; break;
        case 2: width = (uint16_t)value; break;
        case 3: height = (uint16_t)value; break;
        case 4: border = (uint16_t)value; break;
        case 5: sibling = value; break;
        case 6: mode = value; break;
        }
    }
    if (!width || !height || mode > 4)
        return X_BAD_VALUE;
    if (!d->depth && (mask & (1u << 4)))
        return X_BAD_MATCH;
    if (width > SOLIN_DISPLAY_MAX_WIDTH || height > SOLIN_DISPLAY_MAX_HEIGHT)
        return X_BAD_ALLOC;
    if (mask & (1u << 5)) {
        const struct x_drawable *neighbor = window(c, sibling);
        if (!neighbor)
            return X_BAD_WINDOW;
        if (neighbor == d || neighbor->parent != d->parent || !(mask & (1u << 6)))
            return X_BAD_MATCH;
    }
    if (d->native && !d->popup) {
        if (width != d->width || height != d->height) {
            struct solin_display_size fit = fit_window(width, height);
            struct solin_window_configuration request = {fit, size_hints(c, d, width, height, fit)};
            if (window_call(SOLIN_WINDOW_CONFIGURE, d->native, (unsigned long)&request, 0) < 0)
                return X_BAD_ALLOC;
            d->native_size = fit;
            configure_size(c, d, width, height);
            d->mapped_at = system_uptime_ms();
            d->painted = d->presented = false;
            expose(c, d);
        }
        configure_event(c, d, 0);
        return 0;
    }
    if (d->native) {
        struct solin_window_geometry geometry = {popup_position(c, d, x, y), {width, height}};
        if (window_call(SOLIN_WINDOW_POPUP_GEOMETRY, d->native,
                        (unsigned long)&geometry, 0) < 0)
            return X_BAD_ALLOC;
    }
    if ((mask & (1u << 6)) && !sibling && mode == 0)
        d->order = ++order;
    d->x = x;
    d->y = y;
    d->border = border;
    bool changed = width != d->width || height != d->height;
    configure_size(c, d, width, height);
    invalidate(c, d);
    configure_event(c, d, mode == 1 ? sibling : 0);
    if (changed && mapped(c, d))
        expose(c, d);
    return 0;
}

static unsigned grab_button(const struct x_request *r, uint32_t id)
{
    struct x_client *c = r->client;
    unsigned button = r->op == X_GRAB_BUTTON ? r->bytes[20] : r->detail;
    unsigned modifiers = req16(r, r->op == X_GRAB_BUTTON ? 22 : 8);
    if (modifiers > 255 && modifiers != 0x8000)
        return X_BAD_VALUE;
    struct x_button_grab *empty = NULL;
    for (unsigned i = 0; i < X_BUTTON_GRABS; ++i) {
        struct x_button_grab *grab = &c->button_grabs[i];
        if (grab->window == id &&
            (button == grab->button || (r->op == X_UNGRAB_BUTTON && !button)) &&
            (modifiers == grab->modifiers || (r->op == X_UNGRAB_BUTTON && modifiers == 0x8000)))
            grab->window = 0;
        if (!grab->window && !empty)
            empty = grab;
    }
    if (r->op == X_UNGRAB_BUTTON)
        return 0;
    if (!empty)
        return X_BAD_ALLOC;
    *empty = (struct x_button_grab){id, req16(r, 8), button, modifiers, r->detail != 0};
    return 0;
}

static unsigned grab_input(const struct x_request *r)
{
    struct x_client *c = r->client;
    if (r->length != minimum_lengths[r->op])
        return X_BAD_LENGTH;
    if (r->op == X_ALLOW_EVENTS)
        return r->detail <= 7 ? 0 : X_BAD_VALUE;

    bool keyboard = r->op == X_GRAB_KEYBOARD || r->op == X_UNGRAB_KEYBOARD;
    struct x_client **owner = keyboard ? &keyboard_owner : &pointer_owner;
    if (r->op == X_UNGRAB_POINTER || r->op == X_UNGRAB_KEYBOARD) {
        if (*owner == c)
            *owner = NULL;
        return 0;
    }

    uint32_t cursor_id = keyboard ? 0 : req32(r, r->op == X_GRAB_POINTER ? 16 : 4);
    if (cursor_id && !cursor(c, cursor_id))
        return X_BAD_CURSOR;
    if (r->op == X_CHANGE_ACTIVE_POINTER_GRAB) {
        if (pointer_owner == c)
            c->pointer_grab.event_mask = req16(r, 12);
        return 0;
    }

    uint32_t id = req32(r, 4);
    struct x_drawable *d = window(c, id);
    if (!d && id != X_ROOT)
        return X_BAD_WINDOW;
    unsigned modes = keyboard ? 12 : 10;
    unsigned pointer_mode = r->bytes[modes], keyboard_mode = r->bytes[modes + 1];
    if (r->detail > 1 || pointer_mode > 1 || keyboard_mode > 1)
        return X_BAD_VALUE;

    enum { GRAB_SUCCESS, GRAB_ALREADY_HELD, GRAB_INVALID_TIME, GRAB_NOT_VIEWABLE, GRAB_FROZEN };
    unsigned status = GRAB_SUCCESS;
    uint32_t time = req32(r, keyboard ? 8 : 20);
    if (*owner && *owner != c)
        status = GRAB_ALREADY_HELD;
    else if (!mapped(c, d) || (!keyboard && req32(r, 12)))
        status = GRAB_NOT_VIEWABLE;
    else if (time && (int32_t)(time - system_uptime_ms()) > 0)
        status = GRAB_INVALID_TIME;
    else if (!pointer_mode || !keyboard_mode)
        status = GRAB_FROZEN; /* The desktop supports asynchronous grabs. */
    if (status == GRAB_SUCCESS) {
        *owner = c;
        if (keyboard) {
            c->keyboard_grab = id;
            c->keyboard_owner_events = r->detail;
        } else {
            c->pointer_grab = (struct x_button_grab){
                .window = id, .event_mask = req16(r, 8), .owner_events = r->detail,
            };
        }
    }
    reply(c, status, 0);
    return 0;
}

static unsigned window_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    uint32_t id = req32(r, 4);
    struct x_drawable *d = window(c, id);
    if (r->op >= X_CHANGE_PROPERTY && r->op <= X_GET_PROPERTY) {
        struct x_client *owner = client_for_window(id);
        if (owner)
            d = window(owner, id);
    }
    if (!d && id != X_ROOT && !(id == X_SELECTION_WINDOW && r->op == X_CHANGE_PROPERTY))
        return X_BAD_WINDOW;
    if (r->op != X_CHANGE_WINDOW_ATTRIBUTES && r->op != X_CHANGE_PROPERTY &&
        r->op != X_CONFIGURE_WINDOW &&
        r->length != minimum_lengths[r->op])
        return X_BAD_LENGTH;
    switch (r->op) {
    case X_CHANGE_WINDOW_ATTRIBUTES: {
        uint32_t mask = req32(r, 8);
        if (!value_list(r, 12, mask))
            return X_BAD_LENGTH;
        if (d) {
            if (!d->depth && (mask & ~X_INPUT_ONLY_ATTRIBUTES))
                return X_BAD_MATCH;
            window_values(r, d, 12, mask);
        }
        return 0;
    }
    case X_GET_WINDOW_ATTRIBUTES: {
        uint8_t *p = reply(c, 0, 12);
        if (p) {
            write32(c, p + 8, X_VISUAL);
            bool input_only = d && !d->depth;
            write16(c, p + 12, input_only ? X_INPUT_ONLY : X_INPUT_OUTPUT);
            write32(c, p + 16, 0xffffffu);
            p[24] = !input_only; /* mapInstalled */
            p[25] = !d || mapped(c, d) ? 2 : d->mapped ? 1 : 0;
            write32(c, p + 28, input_only ? 0 : X_COLORMAP);
            if (d) {
                write32(c, p + 32, d->event_mask);
                write32(c, p + 36, d->event_mask);
                write16(c, p + 40, d->no_propagate);
                p[26] = d->override_redirect;
            }
        }
        return 0;
    }
    case X_DESTROY_WINDOW:
        if (d)
            destroy_window(c, d);
        return 0;
    case X_REPARENT_WINDOW:
        return reparent_window(r, d);
    case X_MAP_WINDOW:
        return !d || map_window(c, d) ? 0 : X_BAD_ALLOC;
    case X_MAP_SUBWINDOWS:
        for (unsigned i = 0; i < X_DRAWABLES; ++i)
            if (c->drawables[i].parent == id && !map_window(c, &c->drawables[i]))
                return X_BAD_ALLOC;
        return 0;
    case X_UNMAP_WINDOW:
        if (d)
            unmap_window(c, d);
        return 0;
    case X_CONFIGURE_WINDOW:
        return d ? configure_window(r, d) : X_BAD_MATCH;
    case X_GRAB_BUTTON: case X_UNGRAB_BUTTON:
        return grab_button(r, id);
    case X_QUERY_TREE: {
        unsigned count = 0;
        for (unsigned i = 0; i < X_DRAWABLES; ++i)
            if (c->drawables[i].parent == id)
                ++count;
        uint8_t *p = reply(c, 0, count * 4);
        if (p) {
            write32(c, p + 8, X_ROOT);
            write32(c, p + 12, d ? d->parent : 0);
            write16(c, p + 16, count);
            unsigned offset = 32;
            for (unsigned i = 0; i < X_DRAWABLES; ++i)
                if (c->drawables[i].parent == id) {
                    write32(c, p + offset, c->drawables[i].id);
                    offset += 4;
                }
        }
        return 0;
    }
    case X_CHANGE_PROPERTY:
        return change_property(r, d);
    case X_GET_PROPERTY:
        return get_property(r, d);
    case X_DELETE_PROPERTY: {
        uint32_t atom = req32(r, 8);
        if (!atom_name(atom))
            return X_BAD_ATOM;
        struct x_client *owner = d ? client_for_window(id) : c;
        struct x_property *p = property(owner, id, atom, false);
        if (p) {
            *p = (struct x_property){0};
            property_event(owner, d, atom, 1);
        }
        return 0;
    }
    case X_QUERY_POINTER: {
        int x, y;
        position(c, d, &x, &y);
        struct x_drawable *child = child_at(c, id, pointer_x, pointer_y);
        uint8_t *p = reply(c, 1, 0);
        if (p) {
            write32(c, p + 8, X_ROOT);
            write32(c, p + 12, child ? child->id : 0);
            write16(c, p + 16, pointer_x);
            write16(c, p + 18, pointer_y);
            write16(c, p + 20, pointer_x - x);
            write16(c, p + 22, pointer_y - y);
            write16(c, p + 24, x_button_mask(pointer_buttons) | keyboard_modifiers);
        }
        return 0;
    }
    case X_TRANSLATE_COORDINATES: {
        uint32_t dest = req32(r, 8);
        struct x_drawable *target = window(c, dest);
        if (!target && dest != X_ROOT)
            return X_BAD_WINDOW;
        int sx, sy, dx, dy;
        position(c, d, &sx, &sy);
        position(c, target, &dx, &dy);
        sx += req_position(r, 12);
        sy += req_position(r, 14);
        struct x_drawable *child = child_at(c, dest, sx, sy);
        uint8_t *p = reply(c, 1, 0);
        if (p) {
            write32(c, p + 8, child ? child->id : 0);
            write16(c, p + 12, sx - dx);
            write16(c, p + 14, sy - dy);
        }
        return 0;
    }
    default:
        return X_BAD_REQUEST;
    }
}

static void copy_exposure(struct x_client *c, unsigned opcode, uint32_t dest,
                          struct rectangle rect, struct rectangle source)
{
    struct rectangle copied = intersect(rect, source);
    struct rectangle missing[4] = {rect};
    unsigned count = empty_rectangle(rect) ? 0 : 1;
    if (!empty_rectangle(copied)) {
        const struct rectangle edges[] = {
            {rect.left, rect.top, rect.right, copied.top},
            {rect.left, copied.bottom, rect.right, rect.bottom},
            {rect.left, copied.top, copied.left, copied.bottom},
            {copied.right, copied.top, rect.right, copied.bottom},
        };
        count = 0;
        for (unsigned i = 0; i < sizeof(edges) / sizeof(*edges); ++i)
            if (!empty_rectangle(edges[i]))
                missing[count++] = edges[i];
    }

    if (!count) {
        uint8_t *p = event(c, X_NO_EXPOSE);
        if (p) {
            write32(c, p + 4, dest);
            p[10] = opcode;
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        uint8_t *p = event(c, X_GRAPHICS_EXPOSE);
        if (!p)
            return;
        const struct rectangle *r = &missing[i];
        write32(c, p + 4, dest);
        write16(c, p + 8, r->left);
        write16(c, p + 10, r->top);
        write16(c, p + 12, r->right - r->left);
        write16(c, p + 14, r->bottom - r->top);
        write16(c, p + 18, count - i - 1);
        p[20] = opcode;
    }
}

static unsigned fill_rectangles(const struct x_request *r, struct x_drawable *d,
                                const struct x_gc *gc)
{
    if ((r->length - 12) % 8)
        return X_BAD_LENGTH;
    uint32_t mask = (1u << d->depth) - 1;
    uint32_t color = gc->foreground & mask;
    bool solid_copy = gc->function == 3 && (gc->plane_mask & mask) == mask;
    struct rectangle damage = {0};
    for (unsigned off = 12; off < r->length; off += 8) {
        int x = req_position(r, off), y = req_position(r, off + 2);
        unsigned width = req16(r, off + 4), height = req16(r, off + 6);
        struct rectangle rect = clipped(d, x, y, width, height);
        if (empty_rectangle(rect) || (solid_copy && !d->pixel_bands && d->uniform == color))
            continue;
        damage = union_rectangle(damage, rect);
        if (solid_copy && !gc->clip_set && !d->clip_shape.count && !rect.left && !rect.top &&
            rect.right == (int)d->width && rect.bottom == (int)d->height) {
            d->pixel_bands = 0;
            d->uniform = color;
            continue;
        }
        fill_rectangle(d, gc, x, y, width, height);
        if (backing_failed)
            break;
    }
    damage_region(r->client, d, damage, true);
    return backing_failed ? X_BAD_ALLOC : 0;
}

static unsigned graphics_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    backing_failed = false;
    uint32_t id = req32(r, 4);
    struct x_drawable *d = drawable(c, id);
    unsigned depth = d ? d->depth : 24;
    if (d && !depth && r->op != X_GET_GEOMETRY)
        return r->op == X_CLEAR_AREA ? X_BAD_MATCH : X_BAD_DRAWABLE;
    switch (r->op) {
    case X_GET_IMAGE:
        return get_image(r, d);
    case X_GET_GEOMETRY: {
        if (r->length != 8)
            return X_BAD_LENGTH;
        if (!d && id != X_ROOT)
            return X_BAD_DRAWABLE;
        uint8_t *p = reply(c, depth, 0);
        if (p) {
            write32(c, p + 8, X_ROOT);
            write16(c, p + 12, d ? d->x : 0);
            write16(c, p + 14, d ? d->y : 0);
            write16(c, p + 16, d ? d->width : screen.width);
            write16(c, p + 18, d ? d->height : screen.height);
            write16(c, p + 20, d ? d->border : 0);
        }
        return 0;
    }
    case X_CREATE_PIXMAP: {
        if (r->length != 16)
            return X_BAD_LENGTH;
        uint32_t reference = req32(r, 8);
        struct x_drawable *parent = drawable(c, reference);
        if (reference != X_ROOT && (!parent || !parent->depth))
            return X_BAD_DRAWABLE;
        if (!new_id(c, id))
            return X_BAD_ID;
        if (r->detail != 1 && r->detail != 24)
            return X_BAD_VALUE;
        d = create_drawable(c, id, req16(r, 12), req16(r, 14));
        if (!d)
            return X_BAD_ALLOC;
        d->depth = r->detail;
        return 0;
    }
    case X_FREE_PIXMAP:
        if (r->length != 8)
            return X_BAD_LENGTH;
        if (!d || d->parent)
            return X_BAD_PIXMAP;
        memset(d, 0, sizeof(*d));
        return 0;
    case X_CREATE_GC: {
        uint32_t reference = req32(r, 8), mask = req32(r, 12);
        if (!value_list(r, 16, mask) || (mask & ~0x7fffffu))
            return X_BAD_LENGTH;
        if (!new_id(c, id))
            return X_BAD_ID;
        d = drawable(c, reference);
        if (reference != X_ROOT && (!d || !d->depth))
            return X_BAD_DRAWABLE;
        for (unsigned i = 0; i < X_GCS; ++i) {
            struct x_gc *gc = &c->gcs[i];
            if (gc->id)
                continue;
            struct x_gc initial = {
                .id = id, .depth = d ? d->depth : 24, .function = 3,
                .plane_mask = ~0u, .background = 1, .font = X_FONT_FIXED, .cap_style = 1,
                .graphics_exposures = true,
            };
            unsigned error = gc_values(r, &initial, 16, mask);
            if (error)
                return error;
            *gc = initial;
            return 0;
        }
        return X_BAD_ALLOC;
    }
    case X_CHANGE_GC:
    case X_SET_CLIP_RECTANGLES:
    case X_FREE_GC: {
        struct x_gc *gc = graphics_context(c, id);
        if (!gc)
            return X_BAD_GC;
        if (r->op == X_FREE_GC) {
            if (r->length != 8)
                return X_BAD_LENGTH;
            gc->id = 0;
        } else if (r->op == X_SET_CLIP_RECTANGLES) {
            unsigned bytes = r->length - 12, count = bytes / 8;
            if (bytes % 8)
                return X_BAD_LENGTH;
            if (r->detail > 3)
                return X_BAD_VALUE;
            if (count > X_CLIP_RECTS)
                return X_BAD_ALLOC;
            gc->clip_x = req_position(r, 8);
            gc->clip_y = req_position(r, 10);
            gc->clip_set = true;
            gc->clip_count = count;
            for (unsigned i = 0; i < count; ++i) {
                unsigned off = 12 + i * 8;
                int x = req_position(r, off), y = req_position(r, off + 2);
                gc->clip[i] = (struct rectangle){
                    x, y, x + (int)req16(r, off + 4), y + (int)req16(r, off + 6),
                };
            }
        } else {
            uint32_t mask = req32(r, 8);
            if (!value_list(r, 12, mask) || (mask & ~0x7fffffu))
                return X_BAD_LENGTH;
            return gc_values(r, gc, 12, mask);
        }
        return 0;
    }
    case X_CLEAR_AREA: {
        if (r->length != 16)
            return X_BAD_LENGTH;
        if (!d || !d->parent)
            return X_BAD_WINDOW;
        int x = req_position(r, 8), y = req_position(r, 10);
        unsigned width = req16(r, 12), height = req16(r, 14);
        struct x_gc gc = {.function = 3, .plane_mask = ~0u, .foreground = d->background};
        if (!width && x < (int)d->width)
            width = (int)d->width - x;
        if (!height && y < (int)d->height)
            height = (int)d->height - y;
        if (x <= 0 && y <= 0 && x + (int)width >= (int)d->width &&
            y + (int)height >= (int)d->height) {
            d->pixel_bands = 0;
            d->uniform = d->background;
        } else if (d->pixel_bands || d->uniform != d->background) {
            fill_rectangle(d, &gc, x, y, width, height);
        }
        damage_region(c, d, clipped(d, x, y, width, height), false);
        if (backing_failed)
            return X_BAD_ALLOC;
        if (r->detail && mapped(c, d))
            expose(c, d);
        return 0;
    }
    case X_COPY_AREA: case X_COPY_PLANE: {
        if (r->length != minimum_lengths[r->op])
            return X_BAD_LENGTH;
        bool copy_plane = r->op == X_COPY_PLANE;
        uint32_t plane = copy_plane ? req32(r, 28) : 0;
        struct x_drawable *dest = drawable(c, req32(r, 8));
        struct x_gc *gc = graphics_context(c, req32(r, 12));
        if (!d || !dest || !dest->depth)
            return X_BAD_DRAWABLE;
        if (!gc)
            return X_BAD_GC;
        if ((!copy_plane && d->depth != dest->depth) || gc->depth != dest->depth)
            return X_BAD_MATCH;
        if (copy_plane && (!plane || (plane & (plane - 1)) || plane >= (1u << d->depth)))
            return X_BAD_VALUE;
        int dx = req_position(r, 20), dy = req_position(r, 22);
        int sx = req_position(r, 16) - dx, sy = req_position(r, 18) - dy;
        struct rectangle rect = clipped(dest, dx, dy, req16(r, 24), req16(r, 26));
        for (int j = rect.top; j < rect.bottom; ++j) {
            int y = d == dest && sy < 0 ? rect.top + rect.bottom - j - 1 : j;
            if (y + sy < 0 || y + sy >= (int)d->height)
                continue;
            for (int i = rect.left; i < rect.right; ++i) {
                int x = d == dest && sx < 0 ? rect.left + rect.right - i - 1 : i;
                if (x + sx >= 0 && x + sx < (int)d->width) {
                    unsigned color = drawable_pixel(d, x + sx, y + sy);
                    if (copy_plane)
                        color = color & plane ? gc->foreground : gc->background;
                    put_pixel(dest, gc, x, y, color);
                }
            }
        }
        damage_region(c, dest, rect, true);
        if (backing_failed)
            return X_BAD_ALLOC;
        if (gc->graphics_exposures) {
            struct rectangle source = {-sx, -sy, (int)d->width - sx, (int)d->height - sy};
            copy_exposure(c, r->op, dest->id, rect, source);
        }
        return 0;
    }
    case X_POLY_TEXT8: case X_POLY_TEXT16: case X_IMAGE_TEXT8: case X_IMAGE_TEXT16:
    case X_POLY_LINE: case X_POLY_SEGMENT: case X_POLY_RECTANGLE:
    case X_POLY_FILL_RECTANGLE:
    case X_POLY_FILL_ARC:
    case X_PUT_IMAGE: {
        struct x_gc *gc = graphics_context(c, req32(r, 8));
        if (!d)
            return X_BAD_DRAWABLE;
        if (!gc)
            return X_BAD_GC;
        if (gc->depth != d->depth)
            return X_BAD_MATCH;
        if (r->op == X_POLY_FILL_RECTANGLE)
            return fill_rectangles(r, d, gc);
        if (r->op == X_PUT_IMAGE)
            return put_image(r, d, gc);
        if (r->op >= X_POLY_LINE && r->op <= X_POLY_RECTANGLE) {
            unsigned error = outlines(r, d, gc);
            if (error)
                return error;
        } else if (r->op >= X_POLY_TEXT8 && r->op <= X_IMAGE_TEXT16) {
            unsigned error = text_request(r, d, gc);
            if (error)
                return error;
        } else {
            if ((r->length - 12) % 12)
                return X_BAD_LENGTH;
            for (unsigned off = 12; off < r->length; off += 12) {
                int angle = req_position(r, off + 10);
                if (angle > -360 * 64 && angle < 360 * 64)
                    return X_BAD_IMPLEMENTATION;
            }
            for (unsigned off = 12; off < r->length; off += 12) {
                int x = req_position(r, off), y = req_position(r, off + 2);
                unsigned width = req16(r, off + 4), height = req16(r, off + 6);
                fill_ellipse(d, gc, x, y, width, height);
            }
        }
        damage_region(c, d, drawable_bounds(d), true);
        return backing_failed ? X_BAD_ALLOC : 0;
    }
    default:
        return X_BAD_REQUEST;
    }
}

static unsigned color_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    if (req32(r, 4) != X_COLORMAP)
        return X_BAD_COLORMAP;
    if (r->op == X_QUERY_COLORS) {
        unsigned count = (r->length - 8) / 4;
        if (count > (X_WIRE_BYTES - 32) / 8)
            return X_BAD_LENGTH;
        uint8_t *p = reply(c, 0, count * 8);
        if (!p)
            return X_BAD_ALLOC;
        write16(c, p + 8, count);
        for (unsigned i = 0; i < count; ++i) {
            uint32_t color = req32(r, 8 + i * 4);
            for (unsigned channel = 0; channel < 3; ++channel)
                write16(c, p + 32 + i * 8 + channel * 2,
                    ((color >> (16 - channel * 8)) & 0xff) * 257);
        }
        return 0;
    }
    if (r->op == X_ALLOC_COLOR) {
        if (r->length != 16)
            return X_BAD_LENGTH;
        uint8_t *p = reply(c, 0, 0);
        if (p) {
            uint32_t color = 0;
            for (unsigned i = 0; i < 3; ++i) {
                unsigned value = req16(r, 8 + i * 2) >> 8;
                write16(c, p + 8 + i * 2, value * 257);
                color = (color << 8) | value;
            }
            write32(c, p + 16, color);
        }
        return 0;
    }

    static const struct {
        const char *name;
        uint32_t rgb;
    } names[] = {
        {"black", 0}, {"white", 0xffffff}, {"red", 0xff0000}, {"green", 0x00ff00},
        {"blue", 0x0000ff}, {"yellow", 0xffff00}, {"cyan", 0x00ffff},
        {"magenta", 0xff00ff}, {"gray", 0xbebebe}, {"grey", 0xbebebe},
    };
    unsigned length = req16(r, 8);
    if (r->length != 12 + padded(length))
        return X_BAD_LENGTH;
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        if (length != strlen(names[i].name))
            continue;
        unsigned n = 0;
        while (n < length) {
            unsigned ch = r->bytes[12 + n];
            if (ch >= 'A' && ch <= 'Z')
                ch += 'a' - 'A';
            if (ch != (unsigned char)names[i].name[n])
                break;
            ++n;
        }
        if (n != length)
            continue;
        uint8_t *p = reply(c, 0, 0);
        if (!p)
            return X_BAD_ALLOC;
        unsigned offset = 8;
        if (r->op == X_ALLOC_NAMED_COLOR) {
            write32(c, p + offset, names[i].rgb);
            offset += 4;
        }
        for (unsigned repetition = 0; repetition < 2; ++repetition)
            for (unsigned channel = 0; channel < 3; ++channel) {
                write16(c, p + offset, ((names[i].rgb >> (16 - channel * 8)) & 0xff) * 257);
                offset += 2;
            }
        return 0;
    }
    return X_BAD_NAME;
}

static unsigned cursor_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    if (r->length != minimum_lengths[r->op])
        return X_BAD_LENGTH;
    uint32_t id = req32(r, 4);
    if (r->op == X_CREATE_GLYPH_CURSOR) {
        if (!new_id(c, id))
            return X_BAD_ID;
        uint32_t mask = req32(r, 12);
        if (!font(c, req32(r, 8)) || (mask && !font(c, mask)))
            return X_BAD_FONT;
        for (unsigned i = 0; i < X_CURSORS; ++i) {
            if (c->cursors[i])
                continue;
            c->cursors[i] = id;
            return 0;
        }
        return X_BAD_ALLOC;
    }
    uint32_t *id_slot = cursor(c, id);
    if (!id_slot)
        return X_BAD_CURSOR;
    if (r->op == X_FREE_CURSOR)
        *id_slot = 0;
    return 0;
}

static unsigned server_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    switch (r->op) {
    case X_INTERN_ATOM: {
        unsigned size = req16(r, 4);
        if (r->length != 8 + padded(size))
            return X_BAD_LENGTH;
        uint32_t atom = atom_lookup(r->bytes + 8, size, !r->detail);
        if (!atom && !r->detail)
            return X_BAD_ALLOC;
        uint8_t *p = reply(c, 0, 0);
        if (p)
            write32(c, p + 8, atom);
        return 0;
    }
    case X_GET_ATOM_NAME: {
        if (r->length != 8)
            return X_BAD_LENGTH;
        const char *name = atom_name(req32(r, 4));
        if (!name)
            return X_BAD_ATOM;
        unsigned size = strlen(name);
        uint8_t *p = reply(c, 0, size);
        if (p) {
            write16(c, p + 8, size);
            memcpy(p + 32, name, size);
        }
        return 0;
    }
    case X_SET_INPUT_FOCUS: {
        if (r->length != 12)
            return X_BAD_LENGTH;
        if (r->detail > 2)
            return X_BAD_VALUE;
        uint32_t id = req32(r, 4), now = system_uptime_ms(), stamp = req32(r, 8);
        struct x_drawable *target = window(c, id);
        if (!target && id > 1 && id != X_ROOT)
            return X_BAD_WINDOW;
        if (target && !mapped(c, target))
            return X_BAD_MATCH;
        if (stamp && ((int32_t)(stamp - now) > 0 || (int32_t)(stamp - c->focus_time) < 0))
            return 0;
        struct x_drawable *previous = window(c, c->focus_time ? c->focus : desktop_focus);
        if (previous != target) {
            focus_event(c, previous, X_FOCUS_OUT, 3); /* NotifyNonlinear */
            focus_event(c, target, X_FOCUS_IN, 3);
        }
        c->focus = id;
        c->focus_revert = r->detail;
        c->focus_time = stamp ? stamp : now;
        return 0;
    }
    case X_GET_INPUT_FOCUS: {
        if (r->length != 4)
            return X_BAD_LENGTH;
        uint8_t *p = reply(c, c->focus_revert, 0);
        if (p)
            write32(c, p + 8, c->focus_time ? c->focus : desktop_focus ? desktop_focus : 1);
        return 0;
    }
    case X_QUERY_EXTENSION: {
        unsigned size = req16(r, 4);
        if (r->length != 8 + padded(size))
            return X_BAD_LENGTH;
        uint8_t *p = reply(c, 0, 0);
        if (p && size == 5 && bytes_equal(r->bytes + 8, (const uint8_t *)"SHAPE", 5)) {
            p[8] = 1;
            p[9] = X_SHAPE;
        }
        return 0;
    }
    case X_LIST_EXTENSIONS: {
        if (r->length != 4)
            return X_BAD_LENGTH;
        uint8_t *p = reply(c, 1, 6);
        if (p)
            memcpy(p + 32, "\005SHAPE", 6);
        return 0;
    }
    case X_QUERY_KEYMAP: case X_GET_KEYBOARD_MAPPING: case X_GET_MODIFIER_MAPPING:
        return keymap_request(r);
    case X_GRAB_SERVER:
    case X_UNGRAB_SERVER:
        if (r->length != 4)
            return X_BAD_LENGTH;
        server_grab = r->op == X_GRAB_SERVER ? c : NULL;
        return 0;
    case X_NO_OPERATION:
        return 0;
    default:
        return X_BAD_REQUEST;
    }
}

static unsigned dispatch(const struct x_request *r)
{
    if (r->op == X_SHAPE)
        return shape_request(r);
    if (r->op >= 128 || !minimum_lengths[r->op])
        return X_BAD_REQUEST;
    if (r->length < minimum_lengths[r->op])
        return X_BAD_LENGTH;
    if (r->op == X_CREATE_WINDOW)
        return create_window(r);
    if (r->op >= X_SET_SELECTION_OWNER && r->op <= X_SEND_EVENT)
        return selection_request(r, minimum_lengths[r->op]);
    if (r->op == X_GRAB_POINTER || r->op == X_UNGRAB_POINTER ||
        (r->op >= X_CHANGE_ACTIVE_POINTER_GRAB && r->op <= X_UNGRAB_KEYBOARD) ||
        r->op == X_ALLOW_EVENTS)
        return grab_input(r);
    if ((r->op >= X_CHANGE_WINDOW_ATTRIBUTES && r->op <= X_UNMAP_WINDOW) ||
        r->op == X_CONFIGURE_WINDOW ||
        r->op == X_QUERY_TREE || (r->op >= X_CHANGE_PROPERTY && r->op <= X_GET_PROPERTY) ||
        r->op == X_GRAB_BUTTON || r->op == X_UNGRAB_BUTTON ||
        r->op == X_QUERY_POINTER || r->op == X_TRANSLATE_COORDINATES)
        return window_request(r);
    if (r->op == X_GET_GEOMETRY || (r->op >= X_CREATE_PIXMAP && r->op <= X_IMAGE_TEXT16))
        return graphics_request(r);
    if (r->op >= X_ALLOC_COLOR && r->op <= X_LOOKUP_COLOR)
        return color_request(r);
    if (r->op >= X_OPEN_FONT && r->op <= X_LIST_FONTS_WITH_INFO)
        return font_request(r);
    if (r->op >= X_CREATE_GLYPH_CURSOR && r->op <= X_RECOLOR_CURSOR)
        return cursor_request(r);
    return server_request(r);
}

static void send_setup(struct x_client *c)
{
    static const char vendor[] = "Solin";
    unsigned vendor_length = sizeof(vendor) - 1;
    unsigned size = 8 + 32 + padded(vendor_length) + 2 * 8 + 40 + 2 * 8 + 24;
    uint8_t *p = enqueue(c, size);
    if (!p)
        return;
    p[0] = 1;
    write16(c, p + 2, X_PROTOCOL);
    write16(c, p + 6, (size - 8) / 4);
    write32(c, p + 8, 1); /* release */
    write32(c, p + 12, c->base);
    write32(c, p + 16, X_RESOURCE_MASK);
    write16(c, p + 24, vendor_length);
    write16(c, p + 26, X_WIRE_BYTES / 4);
    p[28] = 1; /* screens */
    p[29] = 2; /* pixmap formats */
    p[32] = 32; /* bitmap scanline unit */
    p[33] = 32; /* bitmap scanline padding */
    p[34] = X_KEY_MIN;
    p[35] = X_KEY_MAX;
    p += 40;
    memcpy(p, vendor, vendor_length);
    p += padded(vendor_length);
    p[0] = 1; p[1] = 1; p[2] = 32;
    p[8] = 24; p[9] = 32; p[10] = 32;
    p += 16;
    write32(c, p, X_ROOT);
    write32(c, p + 4, X_COLORMAP);
    write32(c, p + 8, 0xffffff); /* white pixel */
    write16(c, p + 20, screen.width);
    write16(c, p + 22, screen.height);
    write16(c, p + 24, screen.width * 254 / 960);
    write16(c, p + 26, screen.height * 254 / 960);
    write16(c, p + 28, 1); /* minimum installed colormaps */
    write16(c, p + 30, 1);
    write32(c, p + 32, X_VISUAL);
    p[38] = 24;
    p[39] = 2; /* depths */
    p += 40;
    p[0] = 1;
    p[8] = 24;
    write16(c, p + 10, 1); /* visuals at depth 24 */
    p += 16;
    write32(c, p, X_VISUAL);
    p[4] = 4; /* TrueColor */
    p[5] = 8; /* bits per RGB value */
    write16(c, p + 6, 256);
    write32(c, p + 8, 0xff0000);
    write32(c, p + 12, 0x00ff00);
    write32(c, p + 16, 0x0000ff);
}

static unsigned consume_setup(struct x_client *c)
{
    if (c->input_length < 12)
        return 0;
    const uint8_t *p = c->input;
    if (p[0] != 'B' && p[0] != 'l') {
        c->failed = true;
        return 0;
    }
    c->big = p[0] == 'B';
    unsigned length = 12 + padded(read16(c, p + 6)) + padded(read16(c, p + 8));
    if (length > X_WIRE_BYTES) {
        c->failed = true;
        return 0;
    }
    if (c->input_length < length)
        return 0;
    if (read16(c, p + 2) != X_PROTOCOL) {
        static const char reason[] = "X11 protocol version 11 is required";
        uint8_t *failure = enqueue(c, 8 + padded(sizeof(reason) - 1));
        if (failure) {
            failure[1] = sizeof(reason) - 1;
            write16(c, failure + 2, X_PROTOCOL);
            write16(c, failure + 6, padded(sizeof(reason) - 1) / 4);
            memcpy(failure + 8, reason, sizeof(reason) - 1);
        }
        c->closing = true;
        return length;
    }
    send_setup(c);
    c->setup = true;
    return length;
}

static bool consume_requests(struct x_client *c)
{
    unsigned offset = c->setup ? 0 : consume_setup(c);
    for (unsigned n = 0; n < 48 && c->setup && !c->failed && !c->closing &&
         c->input_length - offset >= 4 &&
         sizeof(c->output) - c->output_length >= 4096; ++n) {
        const uint8_t *p = c->input + offset;
        unsigned length = read16(c, p + 2) * 4;
        if (length < 4 || length > X_WIRE_BYTES) {
            ++c->sequence;
            struct x_request r = {c, p, p[0], p[1], 0};
            request_error(&r, X_BAD_LENGTH, 0);
            c->closing = true;
            break;
        }
        if (length > c->input_length - offset)
            break;
        ++c->sequence;
        struct x_request r = {c, p, p[0], p[1], length};
        unsigned error = dispatch(&r);
        if (error == X_DEFER_REPLY) {
            --c->sequence;
            break;
        }
        if (error)
            request_error(&r, error, length >= 8 ? req32(&r, 4) : 0);
        offset += length;
    }
    if (offset) {
        c->input_length -= offset;
        memmove(c->input, c->input + offset, c->input_length);
    }
    return offset != 0;
}

static void compose_window(struct x_client *c, struct x_drawable *d, int x, int y,
                           struct rectangle clip, unsigned *out, unsigned stride, unsigned first_row)
{
    clip = intersect(clip, (struct rectangle){x, y, x + (int)d->width, y + (int)d->height});
    if (empty_rectangle(clip))
        return;
    for (int row = clip.top; row < clip.bottom; ++row) {
        const unsigned *source = pixel_row(d, row - y);
        unsigned *destination = out + (row - first_row) * stride;
        if (source && !d->shape.count && !d->clip_shape.count) {
            memcpy(destination + clip.left, source + (clip.left - x),
                   (clip.right - clip.left) * sizeof(*tile));
            continue;
        }
        for (int col = clip.left; col < clip.right; ++col) {
            unsigned index = (row - y) * d->width + col - x;
            if (!d->shape.count || pixels[d->shape.first + index]) {
                bool inside = !d->clip_shape.count || pixels[d->clip_shape.first + index];
                destination[col] = inside ? (source ? source[col - x] : d->uniform) : d->border_color;
            }
        }
    }
    unsigned previous = 0;
    for (;;) {
        struct x_drawable *child = NULL;
        for (unsigned i = 0; i < X_DRAWABLES; ++i) {
            struct x_drawable *candidate = &c->drawables[i];
            if (candidate->mapped && candidate->depth && candidate->parent == d->id &&
                candidate->order > previous &&
                (!child || candidate->order < child->order))
                child = candidate;
        }
        if (!child)
            break;
        int cx = x + child->x, cy = y + child->y, border = child->border;
        if (border) {
            struct rectangle outer = {cx, cy, cx + (int)child->width + 2 * border,
                                      cy + (int)child->height + 2 * border};
            outer = intersect(clip, outer);
            for (int row = outer.top; row < outer.bottom; ++row) {
                unsigned *destination = out + (row - first_row) * stride;
                for (int col = outer.left; col < outer.right; ++col)
                    if (col < cx + border || col >= cx + border + (int)child->width ||
                        row < cy + border || row >= cy + border + (int)child->height)
                        destination[col] = child->border_color;
            }
        }
        compose_window(c, child, cx + border, cy + border, clip, out, stride, first_row);
        previous = child->order;
    }
}

/* Sample between pixel centers so fitting a window preserves thin strokes. */
static unsigned scaled_sample(unsigned position, unsigned source, unsigned target)
{
    return (2 * position + 1) * source * 128 / target - 128;
}

static unsigned mix_pixels(unsigned left, unsigned right, unsigned weight)
{
    if (left == SOLIN_WINDOW_TRANSPARENT || right == SOLIN_WINDOW_TRANSPARENT)
        return weight < 128 ? left : right;
    const unsigned rb = 0xff00ff, g = 0xff00;
    unsigned red_blue = (left & rb) * (256 - weight) + (right & rb) * weight + 0x800080;
    unsigned green = (left & g) * (256 - weight) + (right & g) * weight + 0x8000;
    return ((red_blue >> 8) & rb) | ((green >> 8) & g);
}

static const unsigned *scaled_source_row(struct x_client *c, struct x_drawable *d,
                                        unsigned y, unsigned cached[2])
{
    unsigned slot = y & 1;
    unsigned *row = scaled_rows[slot];
    if (cached[slot] != y) {
        struct rectangle clip = {0, y, d->width, y + 1};
        compose_window(c, d, 0, 0, clip, row, d->width, y);
        if (d->shape.count) {
            const unsigned *shape = pixels + d->shape.first + y * d->width;
            for (unsigned x = 0; x < d->width; ++x)
                if (!shape[x])
                    row[x] = SOLIN_WINDOW_TRANSPARENT;
        }
        cached[slot] = y;
    }
    return row;
}

static bool present_scaled(struct x_client *c, struct x_drawable *d, struct rectangle damage)
{
    unsigned width = d->native_size.width, height = d->native_size.height;
    /* Neighboring pixels can contribute to the resampled damage edges. */
    damage = clipped(d, damage.left - 1, damage.top - 1,
                     damage.right - damage.left + 2, damage.bottom - damage.top + 2);
    unsigned left = damage.left * width / d->width;
    unsigned right = (damage.right * width + d->width - 1) / d->width;
    unsigned top = damage.top * height / d->height;
    unsigned bottom = (damage.bottom * height + d->height - 1) / d->height;
    unsigned row_limit = sizeof(tile) / sizeof(*tile) / width;
    unsigned x_samples[SOLIN_DISPLAY_MAX_WIDTH], cached[2] = {UINT32_MAX, UINT32_MAX};
    for (unsigned x = left; x < right; ++x)
        x_samples[x] = scaled_sample(x, d->width, width);
    for (unsigned y = top; y < bottom;) {
        unsigned rows = bottom - y < row_limit ? bottom - y : row_limit;
        for (unsigned i = 0; i < rows; ++i) {
            unsigned sample = scaled_sample(y + i, d->height, height);
            unsigned source = sample >> 8;
            const unsigned *upper = scaled_source_row(c, d, source, cached);
            const unsigned *lower = source + 1 < d->height && (sample & 255)
                                  ? scaled_source_row(c, d, source + 1, cached) : upper;
            for (unsigned x = left; x < right; ++x) {
                unsigned col = x_samples[x] >> 8;
                unsigned weight = x_samples[x] & 255;
                unsigned next = weight && col + 1 < d->width ? col + 1 : col;
                unsigned a = mix_pixels(upper[col], upper[next], weight);
                unsigned b = mix_pixels(lower[col], lower[next], weight);
                tile[i * width + x] = mix_pixels(a, b, sample & 255);
            }
        }
        bool commit = y + rows == bottom;
        if (window_present(d->native, left, y, right - left, rows, tile + left, width, commit) < 0)
            return false;
        y += rows;
    }
    return true;
}

static bool present(struct x_client *c, struct x_drawable *d, uint32_t now)
{
    struct rectangle damage = d->damage;
    bool scaled = d->native_size.width &&
                  (d->native_size.width != d->width || d->native_size.height != d->height);
    if (scaled && !present_scaled(c, d, damage))
        return false;
    unsigned tile_rows = sizeof(tile) / sizeof(*tile) / d->width;
    if (tile_rows > X_TILE_ROWS)
        tile_rows = X_TILE_ROWS;
    for (unsigned y = damage.top; !scaled && y < (unsigned)damage.bottom; y += tile_rows) {
        unsigned rows = damage.bottom - y;
        if (rows > tile_rows)
            rows = tile_rows;
        struct rectangle bounds = {damage.left, y, damage.right, y + rows};
        compose_window(c, d, 0, 0, bounds, tile, d->width, y);
        if (d->shape.count) {
            const unsigned *shape = pixels + d->shape.first + y * d->width;
            for (unsigned row = 0; row < rows; ++row)
                for (int col = damage.left; col < damage.right; ++col) {
                    unsigned i = row * d->width + col;
                    if (!shape[i])
                        tile[i] = SOLIN_WINDOW_TRANSPARENT;
                }
        }
        if (window_present(d->native, damage.left, y, damage.right - damage.left, rows,
                           tile + damage.left, d->width, y + rows == (unsigned)damage.bottom) < 0)
            return false;
    }
    d->damage = (struct rectangle){0};
    d->presented_at = now;
    d->presented = true;
    return true;
}

static bool frame_due(const struct x_drawable *d, uint32_t now)
{
    if (d->presented)
        return now - d->presented_at >= X_PRESENT_INTERVAL_MS;
    /* Core X11 has no end-of-frame request. Let startup painting settle, with a
       deadline for windows that only expose a background or draw continuously. */
    return (d->painted && now - d->painted_at >= X_FIRST_FRAME_QUIET_MS) ||
           now - d->mapped_at >= X_FIRST_FRAME_LIMIT_MS;
}

static void close_event(struct x_client *c, struct x_drawable *d)
{
    uint32_t protocols = named_atom("WM_PROTOCOLS");
    uint32_t delete_window = named_atom("WM_DELETE_WINDOW");
    const struct x_property *p = property(c, d->id, protocols, false);
    if (delete_window && p && p->format == 32 && p->type == X_ATOM) {
        for (unsigned off = 0; off < p->length; off += 4) {
            if (read32(c, property_bytes(p) + off) != delete_window)
                continue;
            uint8_t *wire = event(c, X_CLIENT_MESSAGE | 0x80);
            if (wire) {
                wire[1] = 32;
                write32(c, wire + 4, d->id);
                write32(c, wire + 8, protocols);
                write32(c, wire + 12, delete_window);
                write32(c, wire + 16, system_uptime_ms());
            }
            return;
        }
    }
    c->failed = true;
}

static unsigned x_button(unsigned button)
{
    if (button == SOLIN_GUI_BUTTON_MIDDLE)
        return 2;
    if (button == SOLIN_GUI_BUTTON_SECONDARY)
        return 3;
    return button;
}

static void input_event(struct x_client *c, struct x_drawable *d, uint32_t child,
                        unsigned kind, unsigned detail, int root_x, int root_y,
                        unsigned state, uint32_t timestamp)
{
    int x, y;
    position(c, d, &x, &y);
    uint8_t *p = event(c, kind);
    if (p) {
        p[1] = detail;
        write32(c, p + 4, timestamp);
        write32(c, p + 8, X_ROOT);
        write32(c, p + 12, d->id);
        write32(c, p + 16, child);
        write16(c, p + 20, root_x);
        write16(c, p + 22, root_y);
        write16(c, p + 24, root_x - x);
        write16(c, p + 26, root_y - y);
        write16(c, p + 28, state);
        if (kind == X_ENTER_NOTIFY || kind == X_LEAVE_NOTIFY) {
            p[30] = 0; /* NotifyNormal */
            p[31] = 2 | (top_level(c, d) == window(c, desktop_focus));
        } else {
            p[30] = 1;
        }
    }
}

static struct x_drawable *common_ancestor(struct x_client *c, struct x_drawable *a,
                                          struct x_drawable *b)
{
    for (; a; a = window(c, a->parent))
        for (struct x_drawable *w = b; w; w = window(c, w->parent))
            if (a == w)
                return a;
    return NULL;
}

enum crossing_detail {
    NOTIFY_ANCESTOR, NOTIFY_VIRTUAL, NOTIFY_INFERIOR, NOTIFY_NONLINEAR, NOTIFY_NONLINEAR_VIRTUAL,
};

struct crossing {
    struct x_client *client;
    struct x_drawable *ancestor, *from, *to;
    int x, y;
    unsigned state;
    uint32_t timestamp;
};

static void enter_windows(const struct crossing *change, struct x_drawable *w, uint32_t child)
{
    if (!w || (w == change->ancestor && w != change->to))
        return;
    struct x_client *c = change->client;
    if (w != change->ancestor)
        enter_windows(change, window(c, w->parent), w->id);
    if (!(w->event_mask & X_MASK_ENTER))
        return;
    unsigned detail = change->ancestor == change->to ? NOTIFY_INFERIOR :
        change->ancestor == change->from ? (child ? NOTIFY_VIRTUAL : NOTIFY_ANCESTOR) :
        child ? NOTIFY_NONLINEAR_VIRTUAL : NOTIFY_NONLINEAR;
    input_event(c, w, child, X_ENTER_NOTIFY, detail, change->x, change->y,
                change->state, change->timestamp);
}

static void pointer_crossing(struct x_client *c, struct x_drawable *to, int x, int y, unsigned state)
{
    uint32_t id = to ? to->id : 0;
    if (c->pointer_window == id)
        return;
    struct x_drawable *from = window(c, c->pointer_window);
    struct x_drawable *ancestor = common_ancestor(c, from, to);
    struct crossing change = {c, ancestor, from, to, x, y, state, system_uptime_ms()};
    uint32_t child = 0;
    for (struct x_drawable *w = from; w; w = window(c, w->parent)) {
        if (w == ancestor && w != from)
            break;
        if (w->event_mask & X_MASK_LEAVE) {
            unsigned detail = ancestor == from ? NOTIFY_INFERIOR :
                ancestor == to && to ? (child ? NOTIFY_VIRTUAL : NOTIFY_ANCESTOR) :
                child ? NOTIFY_NONLINEAR_VIRTUAL : NOTIFY_NONLINEAR;
            input_event(c, w, child, X_LEAVE_NOTIFY, detail, x, y, state, change.timestamp);
        }
        if (w == ancestor)
            break;
        child = w->id;
    }
    enter_windows(&change, to, 0);
    c->pointer_window = id;
}

static void pointer_event(struct x_client *c, struct x_drawable *d, const solin_gui_event_t *input)
{
    if (pointer_owner && pointer_owner != c)
        return;
    struct x_drawable *top = d;
    int x, y;
    position(c, d, &x, &y);
    int root_x = x + scale_offset(input->x, d->native_size.width, d->width);
    int root_y = y + scale_offset(input->y, d->native_size.height, d->height);
    unsigned select = X_MASK_POINTER_MOTION, kind = X_MOTION_NOTIFY, detail = 0;
    /* A queued drag can precede a release already visible through QueryPointer. */
    unsigned buttons = c->input_buttons;
    if (input->type == SOLIN_GUI_BUTTON) {
        detail = x_button(input->key);
        if (detail < 1 || detail > 3)
            return;
        if (input->value == SOLIN_GUI_PRESS) {
            kind = X_BUTTON_PRESS;
            select = X_MASK_BUTTON_PRESS;
            c->input_buttons |= 1u << (7 + detail);
        } else {
            kind = X_BUTTON_RELEASE;
            select = X_MASK_BUTTON_RELEASE;
            c->input_buttons &= ~(1u << (7 + detail));
        }
    } else if (buttons) {
        select |= (1u << 13) | (buttons & 0x1f00);
    }
    d = descendant_at(c, d, root_x, root_y);
    pointer_crossing(c, d, root_x, root_y, buttons | keyboard_modifiers);
    if (kind == X_BUTTON_PRESS && !pointer_owner && !c->active_grab.window) {
        /* Passive grabs on an ancestor take precedence over a descendant's. */
        for (struct x_drawable *ancestor = d; ancestor; ancestor = window(c, ancestor->parent)) {
            for (unsigned i = 0; i < X_BUTTON_GRABS; ++i) {
                const struct x_button_grab *grab = &c->button_grabs[i];
                if (grab->window == ancestor->id && (!grab->button || grab->button == detail) &&
                    (grab->modifiers == 0x8000 || grab->modifiers == keyboard_modifiers))
                    c->active_grab = *grab;
            }
        }
    }
    struct x_button_grab grab = pointer_owner == c ? c->pointer_grab : c->active_grab;
    if (kind == X_BUTTON_RELEASE && !(buttons & ~(1u << (7 + detail))))
        c->active_grab.window = 0;
    uint32_t child = 0;
    while (d && !(d->event_mask & select)) {
        if (d->no_propagate & select) {
            d = NULL;
            break;
        }
        child = d->id;
        d = window(c, d->parent);
    }
    if (grab.window && (!d || !grab.owner_events)) {
        d = (grab.event_mask & select) ? window(c, grab.window) : NULL;
        if (d && !pointer_owner && top_level(c, d) != top)
            d = NULL;
        child = 0;
        if (d) {
            struct x_drawable *under = child_at(c, d->id, root_x, root_y);
            if (under)
                child = under->id;
        }
    }
    if (d)
        input_event(c, d, child, kind, detail, root_x, root_y,
                    buttons | keyboard_modifiers, system_uptime_ms());
}

static void keyboard_event(struct x_client *c, struct x_drawable *top,
                           const solin_gui_event_t *input)
{
    if (keyboard_owner && keyboard_owner != c)
        return;
    unsigned keycode = input->x + X_KEY_MIN;
    if (keycode <= X_KEY_MIN || keycode > X_KEY_MAX)
        return;
    track_key(keycode, input->y, input->value);
    if (c->focus_time && !c->focus)
        return;
    struct x_drawable *focus = window(c, c->focus);
    if (!focus || top_level(c, focus) != top)
        focus = top;
    int x, y;
    position(c, top, &x, &y);
    unsigned state = input->y | c->input_buttons;
    struct x_drawable *start = descendant_at(c, focus, pointer_x, pointer_y);
    /* A repeated key produces an adjacent Release and Press with the same time. */
    unsigned first = input->value == SOLIN_GUI_PRESS ? X_KEY_PRESS : X_KEY_RELEASE;
    unsigned last = input->value == SOLIN_GUI_REPEAT ? X_KEY_PRESS : first;
    uint32_t timestamp = system_uptime_ms();
    for (unsigned kind = first;; kind = last) {
        unsigned select = kind == X_KEY_PRESS ? X_MASK_KEY_PRESS : X_MASK_KEY_RELEASE;
        uint32_t child = 0;
        bool sent = false;
        struct x_drawable *d = !keyboard_owner || c->keyboard_owner_events ? start : NULL;
        for (; d; d = window(c, d->parent)) {
            if (d->event_mask & select) {
                input_event(c, d, child, kind, keycode, pointer_x, pointer_y, state, timestamp);
                sent = true;
                break;
            }
            if (d == focus || (d->no_propagate & select))
                break;
            child = d->id;
        }
        if (!sent && keyboard_owner) {
            d = window(c, c->keyboard_grab);
            if (d)
                input_event(c, d, 0, kind, keycode, pointer_x, pointer_y, state, timestamp);
        }
        if (kind == last)
            break;
    }
}

static void desktop_event(struct x_client *c, struct x_drawable *d, const solin_gui_event_t *input)
{
    if (input->type == SOLIN_WINDOW_POINTER_LEAVE &&
        top_level(c, window(c, c->pointer_window)) == d) {
        int x, y;
        position(c, d, &x, &y);
        x += scale_offset(input->x, d->native_size.width, d->width);
        y += scale_offset(input->y, d->native_size.height, d->height);
        pointer_crossing(c, NULL, x, y, c->input_buttons | keyboard_modifiers);
    }
    if (input->type == SOLIN_WINDOW_CLOSE)
        close_event(c, d);
    if (input->type == SOLIN_GUI_MOTION || input->type == SOLIN_GUI_BUTTON)
        pointer_event(c, d, input);
    if (input->type == SOLIN_GUI_KEY)
        keyboard_event(c, d, input);
    if (input->type == SOLIN_WINDOW_FOCUS) {
        bool gained = input->value == SOLIN_GUI_PRESS;
        if (gained)
            desktop_focus = d->id;
        else if (desktop_focus == d->id)
            desktop_focus = 0;
        memset(key_down, 0, sizeof(key_down));
        keyboard_modifiers = 0;
        unsigned kind = gained ? X_FOCUS_IN : X_FOCUS_OUT;
        focus_event(c, d, kind, 3); /* NotifyNonlinear */
        struct x_drawable *focus = window(c, c->focus);
        if (focus && focus != d && top_level(c, focus) == d)
            focus_event(c, focus, kind, 4); /* NotifyNonlinearVirtual */
    }
    if (input->type == SOLIN_WINDOW_RESIZE) {
        d->native_size = (struct solin_display_size){input->x, input->y};
        configure_size(c, d, input->x, input->y);
        int x, y;
        position(c, d, &x, &y);
        d->x = x - (int)d->border;
        d->y = y - (int)d->border;
        configure_event(c, d, 0);
        expose(c, d);
    }
}

static bool update_windows(struct x_client *c)
{
    bool has_window = false;
    for (unsigned i = 0; i < X_DRAWABLES && !c->failed; ++i) {
        struct x_drawable *d = &c->drawables[i];
        if (!d->native)
            continue;
        has_window = true;
        for (unsigned count = 0; count < 16; ++count) {
            solin_gui_event_t input;
            long result = window_event_read(d->native, &input, false);
            if (result < 0)
                c->failed = true;
            if (result <= 0)
                break;
            desktop_event(c, d, &input);
        }
        if (!c->failed && !empty_rectangle(d->damage)) {
            uint32_t now = system_uptime_ms();
            if (frame_due(d, now))
                present(c, d, now);
        }
    }
    return has_window;
}

static void disconnect(struct x_client *c)
{
    if (server_grab == c)
        server_grab = NULL;
    if (pointer_owner == c)
        pointer_owner = NULL;
    if (keyboard_owner == c)
        keyboard_owner = NULL;
    release_selections(c, 0);
    if ((desktop_focus & ~X_RESOURCE_MASK) == c->base)
        desktop_focus = 0;
    for (unsigned i = 0; i < X_DRAWABLES; ++i)
        if (c->drawables[i].native)
            window_close(c->drawables[i].native);
    fd_close(c->fd);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

static bool update_client(struct x_client *c, bool *has_window)
{
    if (!c->closing && c->input_length < X_WIRE_BYTES) {
        long count = fd_read(c->fd, c->input + c->input_length, X_WIRE_BYTES - c->input_length);
        if (count > 0)
            c->input_length += count;
        else if (count != SOLIN_FD_WOULD_BLOCK) {
            disconnect(c);
            return true;
        }
    }
    bool progress = false;
    if (!c->closing) {
        if (!server_grab || server_grab == c)
            progress = consume_requests(c);
        *has_window |= update_windows(c);
    }
    if (c->output_length && !c->failed) {
        long count = fd_write(c->fd, c->output, c->output_length);
        if (count > 0) {
            c->output_length -= count;
            memmove(c->output, c->output + count, c->output_length);
            progress = true;
        } else if (count != SOLIN_FD_WOULD_BLOCK) {
            c->failed = true;
        }
    }
    if (c->failed || (c->closing && !c->output_length))
        disconnect(c);
    return progress;
}

int main(void)
{
    if (display_size(&screen) < 0 || !screen.width || !screen.height ||
        screen.width > SOLIN_DISPLAY_MAX_WIDTH || screen.height > SOLIN_DISPLAY_MAX_HEIGHT)
        return 1;
    backing_bands = X_PIXEL_BANDS;
    unsigned backing_bytes = X_BACKING_SLOTS * backing_bands * sizeof(*backing);
    unsigned input_bytes = X_CLIENTS * X_WIRE_BYTES;
    uint8_t *inputs = user_alloc(input_bytes);
    backing = user_alloc(backing_bytes);
    pixels = user_alloc_arena(SOLIN_USER_ARENA_SIZE);
    if ((intptr_t)pixels > 0) {
        pixel_capacity = SOLIN_USER_ARENA_SIZE / sizeof(*pixels);
    } else {
        pixel_capacity = (SOLIN_HEAP_SIZE - backing_bytes - input_bytes) / sizeof(*pixels);
        pixels = user_alloc(pixel_capacity * sizeof(*pixels));
        if (!pixels) {
            /* Older kernels have a smaller heap and no separate arena. */
            pixel_capacity = (0x00100000 - backing_bytes - input_bytes) / sizeof(*pixels);
            pixels = user_alloc(pixel_capacity * sizeof(*pixels));
        }
    }
    if (!inputs || !backing || !pixels)
        return 1;
    const struct solin_sockaddr_in local = {SOLIN_AF_INET, X_PORT, X_LOOPBACK};
    long listener = socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP);
    if (listener < 0 || bind(listener, &local) < 0 || listen(listener, X_CLIENTS) < 0 ||
        fd_nonblock(listener, 1) < 0) {
        print("xserver: cannot listen on 127.0.0.1:6000\n");
        return 1;
    }
    for (unsigned i = 0; i < X_CLIENTS; ++i)
        clients[i].fd = -1;
    for (;;) {
        poll_selections();
        bool has_window = false, progress = false, available = false;
        unsigned reads = 0, writes = 0;
        for (unsigned i = 0; i < X_CLIENTS; ++i) {
            struct x_client *c = &clients[i];
            if (c->fd < 0) {
                long fd = accept(listener, NULL);
                if (fd < 0) {
                    available = true;
                    continue;
                }
                if (fd_nonblock(fd, 1) < 0) {
                    fd_close(fd);
                    continue;
                }
                c->fd = fd;
                c->base = (i + 1) << X_RESOURCE_BITS;
                c->input = inputs + i * X_WIRE_BYTES;
            }
            progress |= update_client(c, &has_window);
            if (c->fd < 0) {
                available = true;
                continue;
            }
            if (!c->closing && c->input_length < X_WIRE_BYTES)
                reads |= 1u << c->fd;
            if (c->output_length)
                writes |= 1u << c->fd;
        }
        if (progress)
            continue;
        if (available)
            reads |= 1u << listener;
        /* Sockets wake the server directly. Poll more frequently when there
           is a window or an external selection to service as well. */
        unsigned timeout = has_window || selections[X_PRIMARY].client ||
                           selections[X_CLIPBOARD].client ? 8 : 32;
        if (fd_wait(reads, writes, timeout) < 0)
            process_delay(timeout);
    }
}
