#ifndef SOLIN_XSERVER_FONT_H
#define SOLIN_XSERVER_FONT_H

#include "desktop_font.h"

enum {
    X_FONT_FIXED = 1, X_FONT_BOLD, X_FONT_CURSOR,
    X_FONT_WIDTH = 6, X_FONT_ASCENT = 8, X_FONT_DESCENT = 2,
    X_FONT_HEIGHT = X_FONT_ASCENT + X_FONT_DESCENT,
};

static const char fixed_xlfd[] = "-solin-fixed-medium-r-normal--10-120-60-60-c-60-iso8859-1";
static const char bold_xlfd[] = "-solin-fixed-bold-r-normal--10-120-60-60-c-60-iso8859-1";

static unsigned font_lower(unsigned ch)
{
    return ch >= 'A' && ch <= 'Z' ? ch + 'a' - 'A' : ch;
}

static bool font_pattern(const uint8_t *pattern, unsigned length, const char *name)
{
    unsigned i = 0, star = 0;
    const char *resume = NULL;
    while (*name) {
        if (i < length && (pattern[i] == '?' || font_lower(pattern[i]) == font_lower(*name))) {
            ++i;
            ++name;
        } else if (i < length && pattern[i] == '*') {
            star = ++i;
            resume = name;
        } else if (resume) {
            i = star;
            name = ++resume;
        } else {
            return false;
        }
    }
    while (i < length && pattern[i] == '*')
        ++i;
    return i == length;
}

static unsigned font_face(const uint8_t *name, unsigned length)
{
    if (length == 6 && font_pattern(name, length, "cursor"))
        return X_FONT_CURSOR;
    if (font_pattern(name, length, "fixed") || font_pattern(name, length, "6x10") ||
        font_pattern(name, length, "nil2") || font_pattern(name, length, fixed_xlfd))
        return X_FONT_FIXED;
    if (font_pattern(name, length, bold_xlfd))
        return X_FONT_BOLD;
    return 0;
}

static void font_metrics(struct x_client *c, uint8_t *p)
{
    write16(c, p + 2, X_FONT_WIDTH);
    write16(c, p + 4, X_FONT_WIDTH);
    write16(c, p + 6, X_FONT_ASCENT);
    write16(c, p + 8, X_FONT_DESCENT);
}

static void describe_font(struct x_client *c, uint8_t *p, const char *name)
{
    uint32_t name_atom = atom_lookup((const uint8_t *)name, strlen(name), true);
    font_metrics(c, p + 8);
    font_metrics(c, p + 24);
    write16(c, p + 40, ' ');
    write16(c, p + 42, '~');
    write16(c, p + 44, '?');
    write16(c, p + 46, 1);
    p[51] = 1; /* allCharsExist */
    write16(c, p + 52, X_FONT_ASCENT);
    write16(c, p + 54, X_FONT_DESCENT);
    write32(c, p + 60, 18); /* FONT */
    write32(c, p + 64, name_atom);
}

static unsigned list_fonts(const struct x_request *r)
{
    struct x_client *c = r->client;
    unsigned length = req16(r, 6);
    if (r->length != 8 + padded(length))
        return X_BAD_LENGTH;
    static const char *const names[] = {"fixed", "6x10", "cursor", fixed_xlfd, bold_xlfd};
    const char *matches[sizeof(names) / sizeof(*names)];
    unsigned limit = req16(r, 4), count = 0, size = 0;
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names) && count < limit; ++i) {
        if (font_pattern(r->bytes + 8, length, names[i])) {
            matches[count++] = names[i];
            size += 1 + strlen(names[i]);
        }
    }
    if (r->op == X_LIST_FONTS) {
        uint8_t *p = reply(c, 0, size);
        if (p) {
            write16(c, p + 8, count);
            unsigned offset = 32;
            for (unsigned i = 0; i < count; ++i) {
                unsigned n = strlen(matches[i]);
                p[offset++] = n;
                memcpy(p + offset, matches[i], n);
                offset += n;
            }
        }
        return 0;
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned n = strlen(matches[i]);
        uint8_t *p = reply(c, n, 36 + n);
        if (!p)
            return X_BAD_ALLOC;
        describe_font(c, p, matches[i]);
        write32(c, p + 56, count - i - 1);
        memcpy(p + 68, matches[i], n);
    }
    reply(c, 0, 28); /* End of the ListFontsWithInfo reply sequence. */
    return 0;
}

static unsigned font_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    if (r->op == X_LIST_FONTS || r->op == X_LIST_FONTS_WITH_INFO)
        return list_fonts(r);
    uint32_t id = req32(r, 4);
    if (r->op == X_OPEN_FONT) {
        unsigned length = req16(r, 8);
        if (r->length != 12 + padded(length))
            return X_BAD_LENGTH;
        if (!new_id(c, id))
            return X_BAD_ID;
        unsigned face = font_face(r->bytes + 12, length);
        if (!face)
            return X_BAD_NAME;
        for (unsigned i = 0; i < X_FONTS; ++i) {
            if (c->fonts[i].id)
                continue;
            c->fonts[i] = (struct x_font){id, face};
            return 0;
        }
        return X_BAD_ALLOC;
    }
    struct x_font *f = font(c, id);
    if (r->op == X_CLOSE_FONT) {
        if (r->length != 8)
            return X_BAD_LENGTH;
        if (!f)
            return X_BAD_FONT;
        f->id = 0;
        return 0;
    }
    const struct x_gc *gc = f ? NULL : graphics_context(c, id);
    if (!f && !gc)
        return X_BAD_FONT;
    unsigned face = f ? f->face : gc->font;
    if (r->op == X_QUERY_TEXT_EXTENTS) {
        unsigned count = (r->length - 8) / 2;
        if (r->detail > 1 || r->detail > count)
            return X_BAD_LENGTH;
        count -= r->detail;
        uint8_t *p = reply(c, 0, 0);
        if (p) {
            write16(c, p + 8, X_FONT_ASCENT);
            write16(c, p + 10, X_FONT_DESCENT);
            if (count) {
                write16(c, p + 12, X_FONT_ASCENT);
                write16(c, p + 14, X_FONT_DESCENT);
                write32(c, p + 16, count * X_FONT_WIDTH);
                write32(c, p + 24, count * X_FONT_WIDTH);
            }
        }
        return 0;
    }
    if (r->length != 8)
        return X_BAD_LENGTH;

    const char *name = face == X_FONT_CURSOR ? "cursor" :
                       face == X_FONT_BOLD ? bold_xlfd : fixed_xlfd;
    uint8_t *p = reply(c, 0, 36);
    if (p)
        describe_font(c, p, name);
    return 0;
}

static void render_text(struct x_drawable *d, const struct x_gc *gc,
                        int x, int y, const uint8_t *bytes, unsigned count,
                        bool wide, bool opaque)
{
    if (opaque) {
        struct x_gc clear = *gc;
        clear.foreground = gc->background;
        fill_rectangle(d, &clear, x, y - X_FONT_ASCENT, count * X_FONT_WIDTH, X_FONT_HEIGHT);
    }
    for (unsigned i = 0; i < count; ++i, x += X_FONT_WIDTH) {
        unsigned code = *bytes++;
        if (wide)
            code = (code << 8) | *bytes++;
        if (code == ' ')
            continue;
        if (code < ' ' || code > '~')
            code = '?';
        int top = y - GLYPH_HEIGHT;
        struct rectangle clip = clipped(d, x, top, X_FONT_WIDTH, GLYPH_HEIGHT);
        for (int row = clip.top; row < clip.bottom; ++row) {
            unsigned bits = (unsigned)desktop_font[code - ' '][row - top] << 1;
            if (gc->font == X_FONT_BOLD)
                bits |= bits >> 1;
            for (int col = clip.left; col < clip.right; ++col)
                if (bits & (1u << (X_FONT_WIDTH - 1 - (col - x))))
                    put_pixel(d, gc, col, row, gc->foreground);
        }
    }
}

static unsigned text_request(const struct x_request *r, struct x_drawable *d,
                             const struct x_gc *gc)
{
    int x = req_position(r, 12), y = req_position(r, 14);
    bool wide = r->op == X_POLY_TEXT16 || r->op == X_IMAGE_TEXT16;
    unsigned unit = wide ? 2 : 1;
    struct x_gc text_gc = *gc;
    if (r->op == X_IMAGE_TEXT8 || r->op == X_IMAGE_TEXT16) {
        if (r->length != 16 + padded(r->detail * unit))
            return X_BAD_LENGTH;
        text_gc.function = 3; /* ImageText uses GXcopy for background and foreground. */
        render_text(d, &text_gc, x, y, r->bytes + 16, r->detail, wide, true);
        return 0;
    }
    /* Validate the whole stream before drawing. PolyText font shifts are
       encoded MSB first, independently of the connection's byte order. */
    for (unsigned pass = 0; pass < 2; ++pass) {
        unsigned end = r->length, offset = 16;
        while (end - offset >= 2) {
            unsigned count = r->bytes[offset++];
            if (count == 255) {
                if (end - offset <= 2)
                    break;
                if (end - offset < 4)
                    return X_BAD_LENGTH;
                const uint8_t *p = r->bytes + offset;
                uint32_t id = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                              (p[2] << 8) | p[3];
                const struct x_font *f = font(r->client, id);
                if (!f)
                    return X_BAD_FONT;
                text_gc.font = f->face;
                offset += 4;
            } else {
                if (count * unit > end - offset - 1) {
                    if (end - offset <= 2)
                        break; /* Request padding need not be initialized. */
                    return X_BAD_LENGTH;
                }
                x += (int8_t)r->bytes[offset++];
                if (pass)
                    render_text(d, &text_gc, x, y, r->bytes + offset, count, wide, false);
                x += count * X_FONT_WIDTH;
                offset += count * unit;
            }
        }
        x = req_position(r, 12);
        text_gc.font = gc->font;
    }
    return 0;
}

#endif
