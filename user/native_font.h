#ifndef SOLIN_NATIVE_FONT_H
#define SOLIN_NATIVE_FONT_H

struct native_font {
    unsigned advance, height, stride;
    const unsigned char *masks;
};

#include "native_font_data.h"

static inline const unsigned char *native_font_glyph(const struct native_font *font, unsigned char c)
{
    if (c < ' ' || c > '~')
        c = '?';
    /* Each packed mask has a trailing NUL from its C string initializer. */
    return font->masks + (c - ' ') * (font->stride * font->height + 1);
}

static inline unsigned native_font_coverage(const struct native_font *font, const unsigned char *glyph,
                                            unsigned row, unsigned col)
{
    unsigned packed = glyph[row * font->stride + col / 2];
    return col % 2 ? packed & 15 : packed >> 4;
}

static inline unsigned native_font_blend(unsigned ink, unsigned paper, unsigned coverage)
{
    unsigned rest = 15 - coverage;
    unsigned r = (((ink >> 16) & 255) * coverage + ((paper >> 16) & 255) * rest + 7) / 15;
    unsigned g = (((ink >> 8) & 255) * coverage + ((paper >> 8) & 255) * rest + 7) / 15;
    unsigned b = ((ink & 255) * coverage + (paper & 255) * rest + 7) / 15;
    return r << 16 | g << 8 | b;
}

#endif
