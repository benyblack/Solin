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
    X_ROOT = 1, X_VISUAL = 2, X_COLORMAP = 3,
    X_PROTOCOL = 11, X_SHAPE = 128,
    X_CLIENTS = 2, X_DRAWABLES = 20, X_GCS = 24, X_PROPERTIES = 24,
    X_WIRE_BYTES = 8192, X_PROPERTY_BYTES = 512,
    X_ATOM_NAME = 80, X_DYNAMIC_ATOMS = 64,
    X_PIXELS = 240 * 1024, X_TILE_ROWS = 8,
    X_RESOURCE_BITS = 20, X_RESOURCE_MASK = (1 << X_RESOURCE_BITS) - 1,
    X_PORT = 6000, X_LOOPBACK = 0x7f000001,
};

enum x_opcode {
    X_CREATE_WINDOW = 1, X_CHANGE_WINDOW_ATTRIBUTES = 2, X_GET_WINDOW_ATTRIBUTES = 3,
    X_DESTROY_WINDOW = 4, X_MAP_WINDOW = 8, X_MAP_SUBWINDOWS = 9,
    X_UNMAP_WINDOW = 10, X_GET_GEOMETRY = 14, X_QUERY_TREE = 15,
    X_INTERN_ATOM = 16, X_GET_ATOM_NAME = 17, X_CHANGE_PROPERTY = 18,
    X_DELETE_PROPERTY = 19, X_GET_PROPERTY = 20, X_QUERY_POINTER = 38,
    X_TRANSLATE_COORDINATES = 40, X_GET_INPUT_FOCUS = 43,
    X_CREATE_PIXMAP = 53, X_FREE_PIXMAP = 54, X_CREATE_GC = 55,
    X_CHANGE_GC = 56, X_FREE_GC = 60, X_CLEAR_AREA = 61, X_COPY_AREA = 62,
    X_POLY_FILL_RECTANGLE = 70, X_POLY_FILL_ARC = 71, X_PUT_IMAGE = 72,
    X_ALLOC_COLOR = 84, X_ALLOC_NAMED_COLOR = 85, X_QUERY_COLORS = 91,
    X_LOOKUP_COLOR = 92, X_QUERY_EXTENSION = 98, X_LIST_EXTENSIONS = 99,
    X_GET_KEYBOARD_MAPPING = 101, X_GET_MODIFIER_MAPPING = 119, X_NO_OPERATION = 127,
};

enum x_error {
    X_BAD_REQUEST = 1, X_BAD_VALUE = 2, X_BAD_WINDOW = 3, X_BAD_PIXMAP = 4,
    X_BAD_ATOM = 5, X_BAD_MATCH = 8, X_BAD_DRAWABLE = 9, X_BAD_ALLOC = 11,
    X_BAD_COLORMAP = 12, X_BAD_GC = 13, X_BAD_ID = 14, X_BAD_LENGTH = 16,
    X_BAD_IMPLEMENTATION = 17,
};

enum x_event {
    X_BUTTON_PRESS = 4, X_BUTTON_RELEASE = 5, X_MOTION_NOTIFY = 6,
    X_FOCUS_IN = 9, X_FOCUS_OUT = 10, X_EXPOSE = 12, X_DESTROY_NOTIFY = 17,
    X_UNMAP_NOTIFY = 18, X_MAP_NOTIFY = 19, X_PROPERTY_NOTIFY = 28, X_CLIENT_MESSAGE = 33,
};

enum {
    X_MASK_BUTTON_PRESS = 1 << 2, X_MASK_BUTTON_RELEASE = 1 << 3,
    X_MASK_POINTER_MOTION = 1 << 6, X_MASK_EXPOSURE = 1 << 15,
    X_MASK_STRUCTURE = 1 << 17, X_MASK_FOCUS = 1 << 21, X_MASK_PROPERTY = 1 << 22,
    X_MASK_BACKGROUND = 1 << 1, X_MASK_EVENTS = 1 << 11,
    X_GC_FUNCTION = 1 << 0, X_GC_PLANE_MASK = 1 << 1,
    X_GC_FOREGROUND = 1 << 2, X_GC_BACKGROUND = 1 << 3,
    X_ATOM = 4, X_RESOURCE_MANAGER = 23, X_STRING = 31, X_WM_NAME = 39,
};

struct pixel_span {
    unsigned first, count;
};

struct x_drawable {
    uint32_t id, parent, background, event_mask;
    struct pixel_span pixels, shape;
    unsigned order, native;
    unsigned width, height, border, depth;
    int x, y;
    bool mapped, dirty;
};

struct x_gc {
    uint32_t id, foreground, background, plane_mask;
    unsigned depth, function;
};

struct x_property {
    uint32_t window, name, type;
    unsigned format, length;
    uint8_t bytes[X_PROPERTY_BYTES];
};

struct x_client {
    int fd;
    uint32_t base;
    unsigned sequence, input_length, output_length;
    bool big, setup, closing, failed;
    uint8_t input[X_WIRE_BYTES], output[X_WIRE_BYTES];
    struct x_drawable drawables[X_DRAWABLES];
    struct x_gc gcs[X_GCS];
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
};

enum { X_PREDEFINED_ATOMS = sizeof(predefined_atoms) / sizeof(*predefined_atoms) };
static char dynamic_atoms[X_DYNAMIC_ATOMS][X_ATOM_NAME];
static struct x_client clients[X_CLIENTS];
static unsigned *pixels;
static unsigned tile[SOLIN_DISPLAY_WIDTH * X_TILE_ROWS];
static unsigned order;
static struct solin_display_size screen;
static int pointer_x, pointer_y;
static unsigned pointer_buttons;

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

static struct x_property *property(struct x_client *c, uint32_t id, uint32_t name,
                                   bool create)
{
    struct x_property *empty = NULL;
    for (unsigned i = 0; i < X_PROPERTIES; ++i) {
        struct x_property *p = &c->properties[i];
        if (p->window == id && p->name == name)
            return p;
        if (!p->window && !empty)
            empty = p;
    }
    return create ? empty : NULL;
}

static bool new_id(struct x_client *c, uint32_t id)
{
    return (id & ~X_RESOURCE_MASK) == c->base &&
           !drawable(c, id) && !graphics_context(c, id);
}

/* Find the first reusable gap between live drawable and shape allocations. */
static struct pixel_span allocate_pixels(unsigned count)
{
    unsigned first = 0;
    while (count <= X_PIXELS - first) {
        unsigned next = first;
        for (unsigned i = 0; i < X_CLIENTS; ++i) {
            for (unsigned j = 0; j < X_DRAWABLES; ++j) {
                const struct x_drawable *d = &clients[i].drawables[j];
                const struct pixel_span spans[] = {d->pixels, d->shape};
                for (unsigned k = 0; k < sizeof(spans) / sizeof(*spans); ++k) {
                    const struct pixel_span s = spans[k];
                    if (s.count && first < s.first + s.count &&
                        s.first < first + count && next < s.first + s.count)
                        next = s.first + s.count;
                }
            }
        }
        if (first == next)
            return (struct pixel_span){first, count};
        first = next;
    }
    return (struct pixel_span){0, 0};
}

static struct x_drawable *create_drawable(struct x_client *c, uint32_t id,
                                          unsigned width, unsigned height)
{
    if (!width || !height || width > screen.width || height > screen.height)
        return NULL;
    for (unsigned i = 0; i < X_DRAWABLES; ++i) {
        struct x_drawable *d = &c->drawables[i];
        if (d->id)
            continue;
        struct pixel_span span = allocate_pixels(width * height);
        if (!span.count)
            return NULL;
        *d = (struct x_drawable){
            .id = id, .pixels = span, .width = width, .height = height, .order = ++order,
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

static void invalidate(struct x_client *c, struct x_drawable *d)
{
    struct x_drawable *top = top_level(c, d);
    if (top)
        top->dirty = true;
}

static void background(struct x_drawable *d, uint32_t color)
{
    for (unsigned i = 0; i < d->pixels.count; ++i)
        pixels[d->pixels.first + i] = color;
}

static void position(struct x_client *c, struct x_drawable *d, int *x, int *y)
{
    *x = *y = 0;
    while (d) {
        if (d->native) {
            struct solin_window_pointer p;
            if (window_get_pointer(d->native, &p) >= 0) {
                pointer_x = p.x;
                pointer_y = p.y;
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

static void expose(struct x_client *c, struct x_drawable *d)
{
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

static bool map_window(struct x_client *c, struct x_drawable *d)
{
    if (d->mapped)
        return true;
    if (d->parent == X_ROOT) {
        char title[32] = "X11";
        const struct x_property *p = property(c, d->id, X_WM_NAME, false);
        if (p && p->format == 8 && p->length && p->type == X_STRING) {
            unsigned size = p->length < sizeof(title) ? p->length : sizeof(title) - 1;
            for (unsigned i = 0; i < size; ++i)
                title[i] = p->bytes[i] >= ' ' && p->bytes[i] <= '~' ? p->bytes[i] : '?';
            title[size] = 0;
        }
        long native = window_open(d->width, d->height, title);
        if (native <= 0)
            return false;
        d->native = native;
    }
    d->mapped = true;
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
    }
    d->mapped = false;
    invalidate(c, d);
    structure_event(c, d, X_UNMAP_NOTIFY);
}

static void destroy_window(struct x_client *c, struct x_drawable *d)
{
    unmap_window(c, d);
    for (unsigned i = 0; i < X_DRAWABLES; ++i)
        if (c->drawables[i].parent == d->id)
            destroy_window(c, &c->drawables[i]);
    for (unsigned i = 0; i < X_PROPERTIES; ++i)
        if (c->properties[i].window == d->id)
            c->properties[i].window = 0;
    structure_event(c, d, X_DESTROY_NOTIFY);
    memset(d, 0, sizeof(*d));
}

struct rectangle {
    int left, top, right, bottom;
};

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

static void put_pixel(struct x_drawable *d, const struct x_gc *gc,
                      unsigned x, unsigned y, uint32_t source)
{
    unsigned *out = pixels + d->pixels.first + y * d->width + x;
    uint32_t prior = *out;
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
    *out = (prior & ~plane_mask) | (result & plane_mask);
}

static void fill_rectangle(struct x_drawable *d, const struct x_gc *gc,
                           int x, int y, unsigned width, unsigned height)
{
    struct rectangle clip = clipped(d, x, y, width, height);
    for (int row = clip.top; row < clip.bottom; ++row)
        for (int col = clip.left; col < clip.right; ++col)
            put_pixel(d, gc, col, row, gc->foreground);
}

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
        if (bit == X_MASK_EVENTS)
            d->event_mask = value;
    }
}

static void gc_values(const struct x_request *r, struct x_gc *gc, unsigned offset,
                      uint32_t mask)
{
    for (unsigned bit = 1; mask; bit <<= 1) {
        if (!(mask & bit))
            continue;
        mask &= ~bit;
        uint32_t value = req32(r, offset);
        offset += 4;
        switch (bit) {
        case X_GC_FUNCTION: gc->function = value & 15; break;
        case X_GC_PLANE_MASK: gc->plane_mask = value; break;
        case X_GC_FOREGROUND: gc->foreground = value; break;
        case X_GC_BACKGROUND: gc->background = value; break;
        }
    }
}

static unsigned create_window(const struct x_request *r)
{
    struct x_client *c = r->client;
    uint32_t id = req32(r, 4), parent = req32(r, 8), visual = req32(r, 24);
    uint32_t mask = req32(r, 28);
    struct x_drawable *ancestor = window(c, parent);
    if (!value_list(r, 32, mask) || (mask & ~0x7fffu))
        return X_BAD_LENGTH;
    if (!new_id(c, id))
        return X_BAD_ID;
    if (!ancestor && parent != X_ROOT)
        return X_BAD_WINDOW;
    if ((r->detail && r->detail != 24) || req16(r, 22) > 1 ||
        (visual && visual != X_VISUAL))
        return X_BAD_MATCH;
    struct x_drawable *d = create_drawable(c, id, req16(r, 16), req16(r, 18));
    if (!d)
        return X_BAD_ALLOC;
    d->x = req_position(r, 12);
    d->y = req_position(r, 14);
    d->border = req16(r, 20);
    d->parent = parent;
    d->depth = 24;
    window_values(r, d, 32, mask);
    background(d, d->background);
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
    struct x_property *p = property(c, id, atom, true);
    if (!p)
        return X_BAD_ALLOC;
    unsigned size = count * unit, prior = !r->detail || !p->window ? 0 : p->length;
    if (prior && (p->type != type || p->format != format))
        return X_BAD_MATCH;
    if (size + prior > sizeof(p->bytes))
        return X_BAD_ALLOC;
    if (prior && r->detail == 1)
        memmove(p->bytes + size, p->bytes, prior);
    memcpy(p->bytes + (r->detail == 2 ? prior : 0), r->bytes + 24, size);
    p->window = id;
    p->name = atom;
    p->type = type;
    p->format = format;
    p->length = size + prior;
    property_event(c, d, atom, 0);
    return 0;
}

static unsigned get_property(const struct x_request *r, struct x_drawable *d)
{
    struct x_client *c = r->client;
    uint32_t atom = req32(r, 8), type = req32(r, 12);
    if (!atom_name(atom) || (type && !atom_name(type)))
        return X_BAD_ATOM;
    struct x_property *property_value = property(c, req32(r, 4), atom, false);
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
    unsigned after = length - offset - size;
    uint8_t *p = reply(c, property_value->format, size);
    if (p) {
        write32(c, p + 8, property_value->type);
        write32(c, p + 12, after);
        write32(c, p + 16, size / (property_value->format / 8));
        memcpy(p + 32, property_value->bytes + offset, size);
    }
    if (r->detail && !after) {
        property_value->window = 0;
        property_event(c, d, atom, 1);
    }
    return 0;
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
    for (int py = clip.top; py < clip.bottom; ++py) {
        const uint8_t *row = r->bytes + 24 + (py - y) * stride;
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
    if (operation || kind || (mask && mask->depth != 1))
        return X_BAD_MATCH;
    if (!mask) {
        d->shape.count = 0;
    } else {
        if (!d->shape.count) {
            d->shape = allocate_pixels(d->width * d->height);
            if (!d->shape.count)
                return X_BAD_ALLOC;
        }
        int x = req_position(r, 12), y = req_position(r, 14);
        for (unsigned row = 0; row < d->height; ++row) {
            for (unsigned col = 0; col < d->width; ++col) {
                int mx = (int)col - x, my = (int)row - y;
                bool inside = mx >= 0 && my >= 0 &&
                    mx < (int)mask->width && my < (int)mask->height;
                pixels[d->shape.first + row * d->width + col] =
                    inside && pixels[mask->pixels.first + my * mask->width + mx];
            }
        }
    }
    invalidate(c, d);
    return 0;
}

/* Protocol request lengths include the four-byte request header. */
static const uint8_t minimum_lengths[128] = {
    [X_CREATE_WINDOW] = 32, [X_CHANGE_WINDOW_ATTRIBUTES] = 12,
    [X_GET_WINDOW_ATTRIBUTES] = 8, [X_DESTROY_WINDOW] = 8, [X_MAP_WINDOW] = 8,
    [X_MAP_SUBWINDOWS] = 8, [X_UNMAP_WINDOW] = 8, [X_GET_GEOMETRY] = 8, [X_QUERY_TREE] = 8,
    [X_INTERN_ATOM] = 8, [X_GET_ATOM_NAME] = 8, [X_CHANGE_PROPERTY] = 24,
    [X_DELETE_PROPERTY] = 12, [X_GET_PROPERTY] = 24, [X_QUERY_POINTER] = 8,
    [X_TRANSLATE_COORDINATES] = 16, [X_GET_INPUT_FOCUS] = 4,
    [X_CREATE_PIXMAP] = 16, [X_FREE_PIXMAP] = 8, [X_CREATE_GC] = 16,
    [X_CHANGE_GC] = 12, [X_FREE_GC] = 8, [X_CLEAR_AREA] = 16, [X_COPY_AREA] = 28,
    [X_POLY_FILL_RECTANGLE] = 12, [X_POLY_FILL_ARC] = 12, [X_PUT_IMAGE] = 24,
    [X_ALLOC_COLOR] = 16, [X_ALLOC_NAMED_COLOR] = 12, [X_QUERY_COLORS] = 8,
    [X_LOOKUP_COLOR] = 12, [X_QUERY_EXTENSION] = 8, [X_LIST_EXTENSIONS] = 4,
    [X_GET_KEYBOARD_MAPPING] = 8, [X_GET_MODIFIER_MAPPING] = 4, [X_NO_OPERATION] = 4,
};

static unsigned window_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    uint32_t id = req32(r, 4);
    struct x_drawable *d = window(c, id);
    if (!d && id != X_ROOT)
        return X_BAD_WINDOW;
    if (r->op != X_CHANGE_WINDOW_ATTRIBUTES && r->op != X_CHANGE_PROPERTY &&
        r->length != minimum_lengths[r->op])
        return X_BAD_LENGTH;
    switch (r->op) {
    case X_CHANGE_WINDOW_ATTRIBUTES:
        if (!value_list(r, 12, req32(r, 8)))
            return X_BAD_LENGTH;
        if (d)
            window_values(r, d, 12, req32(r, 8));
        return 0;
    case X_GET_WINDOW_ATTRIBUTES: {
        uint8_t *p = reply(c, 0, 12);
        if (p) {
            write32(c, p + 8, X_VISUAL);
            write16(c, p + 12, 1); /* InputOutput */
            write32(c, p + 16, 0xffffffu);
            p[24] = 1; /* mapInstalled */
            p[25] = !d || mapped(c, d) ? 2 : d->mapped ? 1 : 0;
            write32(c, p + 28, X_COLORMAP);
            if (d) {
                write32(c, p + 32, d->event_mask);
                write32(c, p + 36, d->event_mask);
            }
        }
        return 0;
    }
    case X_DESTROY_WINDOW:
        if (d)
            destroy_window(c, d);
        return 0;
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
        struct x_property *p = property(c, id, atom, false);
        if (p) {
            p->window = 0;
            property_event(c, d, atom, 1);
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
            write16(c, p + 24, x_button_mask(pointer_buttons));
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

static unsigned graphics_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    uint32_t id = req32(r, 4);
    struct x_drawable *d = drawable(c, id);
    unsigned depth = d ? d->depth : 24;
    switch (r->op) {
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
        if (reference != X_ROOT && !drawable(c, reference))
            return X_BAD_DRAWABLE;
        if (!new_id(c, id))
            return X_BAD_ID;
        if (r->detail != 1 && r->detail != 24)
            return X_BAD_VALUE;
        d = create_drawable(c, id, req16(r, 12), req16(r, 14));
        if (!d)
            return X_BAD_ALLOC;
        d->depth = r->detail;
        background(d, 0);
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
        if (reference != X_ROOT && !d)
            return X_BAD_DRAWABLE;
        for (unsigned i = 0; i < X_GCS; ++i) {
            struct x_gc *gc = &c->gcs[i];
            if (gc->id)
                continue;
            *gc = (struct x_gc){
                .id = id, .depth = d ? d->depth : 24, .function = 3,
                .plane_mask = ~0u, .background = 1,
            };
            gc_values(r, gc, 16, mask);
            return 0;
        }
        return X_BAD_ALLOC;
    }
    case X_CHANGE_GC:
    case X_FREE_GC: {
        struct x_gc *gc = graphics_context(c, id);
        if (!gc)
            return X_BAD_GC;
        if (r->op == X_FREE_GC) {
            if (r->length != 8)
                return X_BAD_LENGTH;
            gc->id = 0;
        } else {
            uint32_t mask = req32(r, 8);
            if (!value_list(r, 12, mask) || (mask & ~0x7fffffu))
                return X_BAD_LENGTH;
            gc_values(r, gc, 12, mask);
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
        fill_rectangle(d, &gc, x, y, width, height);
        invalidate(c, d);
        if (r->detail && mapped(c, d))
            expose(c, d);
        return 0;
    }
    case X_COPY_AREA: {
        if (r->length != 28)
            return X_BAD_LENGTH;
        struct x_drawable *dest = drawable(c, req32(r, 8));
        struct x_gc *gc = graphics_context(c, req32(r, 12));
        if (!d || !dest)
            return X_BAD_DRAWABLE;
        if (!gc)
            return X_BAD_GC;
        if (d->depth != dest->depth || gc->depth != dest->depth)
            return X_BAD_MATCH;
        int dx = req_position(r, 20), dy = req_position(r, 22);
        int sx = req_position(r, 16) - dx, sy = req_position(r, 18) - dy;
        struct rectangle rect = clipped(dest, dx, dy, req16(r, 24), req16(r, 26));
        for (int j = rect.top; j < rect.bottom; ++j) {
            int y = d == dest && sy < 0 ? rect.top + rect.bottom - j - 1 : j;
            if (y + sy < 0 || y + sy >= (int)d->height)
                continue;
            for (int i = rect.left; i < rect.right; ++i) {
                int x = d == dest && sx < 0 ? rect.left + rect.right - i - 1 : i;
                if (x + sx >= 0 && x + sx < (int)d->width)
                    put_pixel(dest, gc, x, y, pixels[d->pixels.first + (y + sy) * d->width + x + sx]);
            }
        }
        invalidate(c, dest);
        return 0;
    }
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
        if (r->op == X_PUT_IMAGE) {
            unsigned error = put_image(r, d, gc);
            if (error)
                return error;
        } else {
            bool arc = r->op == X_POLY_FILL_ARC;
            unsigned step = arc ? 12 : 8;
            if ((r->length - 12) % step)
                return X_BAD_LENGTH;
            if (arc)
                for (unsigned off = 12; off < r->length; off += step) {
                    int angle = req_position(r, off + 10);
                    if (angle > -360 * 64 && angle < 360 * 64)
                        return X_BAD_IMPLEMENTATION;
                }
            for (unsigned off = 12; off < r->length; off += step) {
                int x = req_position(r, off), y = req_position(r, off + 2);
                unsigned width = req16(r, off + 4), height = req16(r, off + 6);
                if (arc)
                    fill_ellipse(d, gc, x, y, width, height);
                else
                    fill_rectangle(d, gc, x, y, width, height);
            }
        }
        invalidate(c, d);
        return 0;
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
    return 15; /* BadName */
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
    case X_GET_INPUT_FOCUS: {
        if (r->length != 4)
            return X_BAD_LENGTH;
        uint8_t *p = reply(c, 0, 0);
        if (p)
            write32(c, p + 8, 1); /* PointerRoot */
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
    case X_GET_KEYBOARD_MAPPING:
        if (r->length != 8)
            return X_BAD_LENGTH;
        reply(c, 1, r->bytes[5] * 4);
        return 0;
    case X_GET_MODIFIER_MAPPING:
        if (r->length != 4)
            return X_BAD_LENGTH;
        reply(c, 0, 0);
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
    if ((r->op >= X_CHANGE_WINDOW_ATTRIBUTES && r->op <= X_UNMAP_WINDOW) ||
        r->op == X_QUERY_TREE || (r->op >= X_CHANGE_PROPERTY && r->op <= X_GET_PROPERTY) ||
        r->op == X_QUERY_POINTER || r->op == X_TRANSLATE_COORDINATES)
        return window_request(r);
    if (r->op == X_GET_GEOMETRY || (r->op >= X_CREATE_PIXMAP && r->op <= X_PUT_IMAGE))
        return graphics_request(r);
    if (r->op >= X_ALLOC_COLOR && r->op <= X_LOOKUP_COLOR)
        return color_request(r);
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
    p[34] = 8; /* minimum keycode */
    p[35] = 255; /* maximum keycode */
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
    if (length > sizeof(c->input)) {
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

static void consume_requests(struct x_client *c)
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
        if (error)
            request_error(&r, error, length >= 8 ? req32(&r, 4) : 0);
        offset += length;
    }
    if (offset) {
        c->input_length -= offset;
        memmove(c->input, c->input + offset, c->input_length);
    }
}

static struct rectangle intersect(struct rectangle a, struct rectangle b)
{
    return (struct rectangle){
        a.left > b.left ? a.left : b.left, a.top > b.top ? a.top : b.top,
        a.right < b.right ? a.right : b.right, a.bottom < b.bottom ? a.bottom : b.bottom,
    };
}

static void compose_window(struct x_client *c, struct x_drawable *d, int x, int y,
                           struct rectangle clip, unsigned stride, unsigned first_row)
{
    clip = intersect(clip, (struct rectangle){x, y, x + (int)d->width, y + (int)d->height});
    if (clip.left >= clip.right || clip.top >= clip.bottom)
        return;
    for (int row = clip.top; row < clip.bottom; ++row) {
        const unsigned *source = pixels + d->pixels.first + (row - y) * d->width;
        unsigned *destination = tile + (row - first_row) * stride;
        for (int col = clip.left; col < clip.right; ++col)
            if (!d->shape.count || pixels[d->shape.first + (row - y) * d->width + col - x])
                destination[col] = source[col - x];
    }
    unsigned previous = 0;
    for (;;) {
        struct x_drawable *child = NULL;
        for (unsigned i = 0; i < X_DRAWABLES; ++i) {
            struct x_drawable *candidate = &c->drawables[i];
            if (candidate->mapped && candidate->parent == d->id && candidate->order > previous &&
                (!child || candidate->order < child->order))
                child = candidate;
        }
        if (!child)
            break;
        compose_window(c, child, x + child->x + (int)child->border,
                       y + child->y + (int)child->border, clip, stride, first_row);
        previous = child->order;
    }
}

static bool present(struct x_client *c, struct x_drawable *d)
{
    for (unsigned y = 0; y < d->height; y += X_TILE_ROWS) {
        unsigned rows = d->height - y;
        if (rows > X_TILE_ROWS)
            rows = X_TILE_ROWS;
        struct rectangle bounds = {0, y, d->width, y + rows};
        compose_window(c, d, 0, 0, bounds, d->width, y);
        if (d->shape.count) {
            const unsigned *shape = pixels + d->shape.first + y * d->width;
            for (unsigned i = 0; i < d->width * rows; ++i)
                if (!shape[i])
                    tile[i] = SOLIN_WINDOW_TRANSPARENT;
        }
        if (window_present(d->native, 0, y, d->width, rows, tile, d->width,
                           y + rows == d->height) < 0)
            return false;
    }
    d->dirty = false;
    return true;
}

static void close_event(struct x_client *c, struct x_drawable *d)
{
    uint32_t protocols = named_atom("WM_PROTOCOLS");
    uint32_t delete_window = named_atom("WM_DELETE_WINDOW");
    const struct x_property *p = property(c, d->id, protocols, false);
    if (delete_window && p && p->format == 32 && p->type == X_ATOM) {
        for (unsigned off = 0; off < p->length; off += 4) {
            if (read32(c, p->bytes + off) != delete_window)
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

static void pointer_event(struct x_client *c, struct x_drawable *d, const solin_gui_event_t *input)
{
    int x, y;
    position(c, d, &x, &y);
    int root_x = x + input->x, root_y = y + input->y;
    unsigned select = X_MASK_POINTER_MOTION, kind = X_MOTION_NOTIFY, detail = 0;
    unsigned buttons = x_button_mask(pointer_buttons);
    if (input->type == SOLIN_GUI_BUTTON) {
        detail = x_button(input->key);
        if (detail < 1 || detail > 3)
            return;
        if (input->value == SOLIN_GUI_PRESS) {
            kind = X_BUTTON_PRESS;
            select = X_MASK_BUTTON_PRESS;
            buttons &= ~(1u << (7 + detail));
        } else {
            kind = X_BUTTON_RELEASE;
            select = X_MASK_BUTTON_RELEASE;
            buttons |= 1u << (7 + detail);
        }
    }
    for (;;) {
        struct x_drawable *child = child_at(c, d->id, root_x, root_y);
        if (!child)
            break;
        d = child;
    }
    uint32_t child = 0;
    while (d && !(d->event_mask & select)) {
        child = d->id;
        d = window(c, d->parent);
    }
    if (!d)
        return;
    position(c, d, &x, &y);
    uint8_t *p = event(c, kind);
    if (p) {
        p[1] = detail;
        write32(c, p + 4, system_uptime_ms());
        write32(c, p + 8, X_ROOT);
        write32(c, p + 12, d->id);
        write32(c, p + 16, child);
        write16(c, p + 20, root_x);
        write16(c, p + 22, root_y);
        write16(c, p + 24, root_x - x);
        write16(c, p + 26, root_y - y);
        write16(c, p + 28, buttons);
        p[30] = 1;
    }
}

static void desktop_event(struct x_client *c, struct x_drawable *d, const solin_gui_event_t *input)
{
    if (input->type == SOLIN_WINDOW_CLOSE)
        close_event(c, d);
    if (input->type == SOLIN_GUI_MOTION || input->type == SOLIN_GUI_BUTTON)
        pointer_event(c, d, input);
    if (input->type == SOLIN_WINDOW_FOCUS && (d->event_mask & X_MASK_FOCUS)) {
        uint8_t *p = event(c, input->value == SOLIN_GUI_PRESS ? X_FOCUS_IN : X_FOCUS_OUT);
        if (p)
            write32(c, p + 4, d->id);
    }
}

static void update_windows(struct x_client *c)
{
    for (unsigned i = 0; i < X_DRAWABLES && !c->failed; ++i) {
        struct x_drawable *d = &c->drawables[i];
        if (!d->native)
            continue;
        for (unsigned count = 0; count < 16; ++count) {
            solin_gui_event_t input;
            long result = window_event_read(d->native, &input, false);
            if (result < 0)
                c->failed = true;
            if (result <= 0)
                break;
            desktop_event(c, d, &input);
        }
        if (!c->failed && d->dirty && !present(c, d))
            c->failed = true;
    }
}

static void disconnect(struct x_client *c)
{
    for (unsigned i = 0; i < X_DRAWABLES; ++i)
        if (c->drawables[i].native)
            window_close(c->drawables[i].native);
    fd_close(c->fd);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

static void update_client(struct x_client *c)
{
    if (!c->closing && c->input_length < sizeof(c->input)) {
        long count = fd_read(c->fd, c->input + c->input_length, sizeof(c->input) - c->input_length);
        if (count > 0)
            c->input_length += count;
        else if (count != SOLIN_FD_WOULD_BLOCK) {
            disconnect(c);
            return;
        }
    }
    if (!c->closing) {
        consume_requests(c);
        update_windows(c);
    }
    if (c->output_length && !c->failed) {
        long count = fd_write(c->fd, c->output, c->output_length);
        if (count > 0) {
            c->output_length -= count;
            memmove(c->output, c->output + count, c->output_length);
        } else if (count != SOLIN_FD_WOULD_BLOCK) {
            c->failed = true;
        }
    }
    if (c->failed || (c->closing && !c->output_length))
        disconnect(c);
}

int main(void)
{
    if (display_size(&screen) < 0 || !screen.width || !screen.height ||
        screen.width > SOLIN_DISPLAY_WIDTH || screen.height > SOLIN_DISPLAY_HEIGHT)
        return 1;
    pixels = user_alloc(X_PIXELS * sizeof(*pixels));
    if (!pixels)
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
        bool active = false;
        for (unsigned i = 0; i < X_CLIENTS; ++i) {
            struct x_client *c = &clients[i];
            if (c->fd < 0) {
                long fd = accept(listener, NULL);
                if (fd < 0)
                    continue;
                if (fd_nonblock(fd, 1) < 0) {
                    fd_close(fd);
                    continue;
                }
                c->fd = fd;
                c->base = (i + 1) << X_RESOURCE_BITS;
            }
            update_client(c);
            active |= c->fd >= 0;
        }
        process_delay(active ? 8 : 32);
    }
}
