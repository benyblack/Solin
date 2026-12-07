#ifndef SOLIN_TERMINAL_GRAPHICS_H
#define SOLIN_TERMINAL_GRAPHICS_H

enum {
    BOX_FIRST = 0x2500, BLOCK_FIRST = 0x2580, BLOCK_END = 0x25a0,
    SORT_UP = BLOCK_END, SORT_DOWN, GRAPHIC_END,
};

/* Stroke weights at the four cell edges, in Unicode order. */
#define STROKES(up, right, down, left) ((up) | (right) << 2 | (down) << 4 | (left) << 6)
static const unsigned char terminal_strokes[BLOCK_FIRST - BOX_FIRST] = {
#define L 1
#define H 2
#define D 3
    STROKES(0, L, 0, L), STROKES(0, H, 0, H), STROKES(L, 0, L, 0), STROKES(H, 0, H, 0), /* U+2500 */
    STROKES(0, L, 0, L), STROKES(0, H, 0, H), STROKES(L, 0, L, 0), STROKES(H, 0, H, 0), /* U+2504 */
    STROKES(0, L, 0, L), STROKES(0, H, 0, H), STROKES(L, 0, L, 0), STROKES(H, 0, H, 0), /* U+2508 */
    STROKES(0, L, L, 0), STROKES(0, H, L, 0), STROKES(0, L, H, 0), STROKES(0, H, H, 0), /* U+250C */
    STROKES(0, 0, L, L), STROKES(0, 0, L, H), STROKES(0, 0, H, L), STROKES(0, 0, H, H), /* U+2510 */
    STROKES(L, L, 0, 0), STROKES(L, H, 0, 0), STROKES(H, L, 0, 0), STROKES(H, H, 0, 0), /* U+2514 */
    STROKES(L, 0, 0, L), STROKES(L, 0, 0, H), STROKES(H, 0, 0, L), STROKES(H, 0, 0, H), /* U+2518 */
    STROKES(L, L, L, 0), STROKES(L, H, L, 0), STROKES(H, L, L, 0), STROKES(L, L, H, 0), /* U+251C */
    STROKES(H, L, H, 0), STROKES(H, H, L, 0), STROKES(L, H, H, 0), STROKES(H, H, H, 0), /* U+2520 */
    STROKES(L, 0, L, L), STROKES(L, 0, L, H), STROKES(H, 0, L, L), STROKES(L, 0, H, L), /* U+2524 */
    STROKES(H, 0, H, L), STROKES(H, 0, L, H), STROKES(L, 0, H, H), STROKES(H, 0, H, H), /* U+2528 */
    STROKES(0, L, L, L), STROKES(0, L, L, H), STROKES(0, H, L, L), STROKES(0, H, L, H), /* U+252C */
    STROKES(0, L, H, L), STROKES(0, L, H, H), STROKES(0, H, H, L), STROKES(0, H, H, H), /* U+2530 */
    STROKES(L, L, 0, L), STROKES(L, L, 0, H), STROKES(L, H, 0, L), STROKES(L, H, 0, H), /* U+2534 */
    STROKES(H, L, 0, L), STROKES(H, L, 0, H), STROKES(H, H, 0, L), STROKES(H, H, 0, H), /* U+2538 */
    STROKES(L, L, L, L), STROKES(L, L, L, H), STROKES(L, H, L, L), STROKES(L, H, L, H), /* U+253C */
    STROKES(H, L, L, L), STROKES(L, L, H, L), STROKES(H, L, H, L), STROKES(H, L, L, H), /* U+2540 */
    STROKES(H, H, L, L), STROKES(L, L, H, H), STROKES(L, H, H, L), STROKES(H, H, L, H), /* U+2544 */
    STROKES(L, H, H, H), STROKES(H, L, H, H), STROKES(H, H, H, L), STROKES(H, H, H, H), /* U+2548 */
    STROKES(0, L, 0, L), STROKES(0, H, 0, H), STROKES(L, 0, L, 0), STROKES(H, 0, H, 0), /* U+254C */
    STROKES(0, D, 0, D), STROKES(D, 0, D, 0), STROKES(0, D, L, 0), STROKES(0, L, D, 0), /* U+2550 */
    STROKES(0, D, D, 0), STROKES(0, 0, L, D), STROKES(0, 0, D, L), STROKES(0, 0, D, D), /* U+2554 */
    STROKES(L, D, 0, 0), STROKES(D, L, 0, 0), STROKES(D, D, 0, 0), STROKES(L, 0, 0, D), /* U+2558 */
    STROKES(D, 0, 0, L), STROKES(D, 0, 0, D), STROKES(L, D, L, 0), STROKES(D, L, D, 0), /* U+255C */
    STROKES(D, D, D, 0), STROKES(L, 0, L, D), STROKES(D, 0, D, L), STROKES(D, 0, D, D), /* U+2560 */
    STROKES(0, D, L, D), STROKES(0, L, D, L), STROKES(0, D, D, D), STROKES(L, D, 0, D), /* U+2564 */
    STROKES(D, L, 0, L), STROKES(D, D, 0, D), STROKES(L, D, L, D), STROKES(D, L, D, L), /* U+2568 */
    STROKES(D, D, D, D), STROKES(0, L, L, 0), STROKES(0, 0, L, L), STROKES(L, 0, 0, L), /* U+256C */
    STROKES(L, L, 0, 0), 0, 0, 0, /* U+2570 */
    STROKES(0, 0, 0, L), STROKES(L, 0, 0, 0), STROKES(0, L, 0, 0), STROKES(0, 0, L, 0), /* U+2574 */
    STROKES(0, 0, 0, H), STROKES(H, 0, 0, 0), STROKES(0, H, 0, 0), STROKES(0, 0, H, 0), /* U+2578 */
    STROKES(0, H, 0, L), STROKES(L, 0, H, 0), STROKES(0, L, 0, H), STROKES(H, 0, L, 0), /* U+257C */
#undef L
#undef H
#undef D
};
#undef STROKES

/* Center the stroke in its cell so adjacent glyphs meet at the edge. For a
   double stroke, each rail extends far enough to join perpendicular strokes. */
static bool terminal_stroke(unsigned weight, int position)
{
    switch (weight) {
    case 1: return position == 0;
    case 2: return position == 0 || position == 1;
    case 3: return position == -1 || position == 1;
    default: return false;
    }
}

static unsigned terminal_graphic_coverage(unsigned ch, unsigned x, unsigned y,
                                         unsigned width, unsigned height)
{
    if (ch >= BLOCK_END) {
        unsigned center = width / 2, radius = width / 3;
        unsigned top = (height - radius) / 2;
        if (ch == SORT_DOWN)
            y = height - 1 - y;
        if (y < top || y > top + radius)
            return 0;
        unsigned inset = x < center ? center - x : x - center;
        return (y == top + radius ? inset <= radius : inset == y - top) ? 15 : 0;
    }
    if (ch >= BLOCK_FIRST) {
        static const unsigned char quadrants[] = {4, 8, 1, 13, 9, 7, 11, 2, 6, 14};
        bool covered;
        if (ch <= 0x2588)
            covered = ch == 0x2580 ? y < height / 2 :
                      y >= height - ((ch - 0x2580) * height + 4) / 8;
        else if (ch <= 0x258f)
            covered = x < ((0x2590 - ch) * width + 4) / 8;
        else if (ch == 0x2590)
            covered = x >= width / 2;
        else if (ch <= 0x2593) {
            /* Preserve a recognizable 25%, 50%, or 75% texture. */
            unsigned dot = ((x & 1) << 1) | ((x ^ y) & 1);
            covered = dot < ch - 0x2590;
        } else if (ch <= 0x2595)
            covered = ch == 0x2594 ? y < (height + 4) / 8 : x >= width - (width + 4) / 8;
        else {
            unsigned quadrant = (x >= width / 2) + 2 * (y >= height / 2);
            covered = (quadrants[ch - 0x2596] >> quadrant) & 1;
        }
        return covered ? 15 : 0;
    }
    if (ch >= 0x2571 && ch <= 0x2573) {
        unsigned diagonal = ((width - 1) * y + (height - 1) / 2) / (height - 1);
        bool slash = x + diagonal == width - 1;
        bool backslash = x == diagonal;
        return ((slash && ch != 0x2572) || (backslash && ch != 0x2571)) ? 15 : 0;
    }
    unsigned shape = terminal_strokes[ch - BOX_FIRST];
    unsigned up = shape & 3, right = (shape >> 2) & 3;
    unsigned down = (shape >> 4) & 3, left = shape >> 6;
    int dx = (int)x - (int)(width / 2), dy = (int)y - (int)(height / 2);
    int hjoin = up == 3 || down == 3;
    int vjoin = left == 3 || right == 3;
    bool horizontal = (dx <= hjoin && terminal_stroke(left, dy)) ||
                      (dx >= -hjoin && terminal_stroke(right, dy));
    bool vertical = (dy <= vjoin && terminal_stroke(up, dx)) ||
                    (dy >= -vjoin && terminal_stroke(down, dx));

    unsigned dashes = (ch >= 0x2504 && ch <= 0x250b) ? 3 + (ch >= 0x2508) :
                      (ch >= 0x254c && ch <= 0x254f) ? 2 : 0;
    if (dashes) {
        if (left)
            horizontal = horizontal && (dashes * x) % width < width / 2;
        else
            vertical = vertical && (dashes * y) % height < height / 2;
    }
    return horizontal || vertical ? 15 : 0;
}

#endif
