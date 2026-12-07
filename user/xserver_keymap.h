#ifndef SOLIN_XSERVER_KEYMAP_H
#define SOLIN_XSERVER_KEYMAP_H

enum { X_KEY_MIN = 8, X_KEY_MAX = 255, X_KEYSYM_COLUMNS = 2 };

/* Linux input key codes used by virtio-input, with X11 keysyms in a US layout. */
static const uint16_t keysyms[][X_KEYSYM_COLUMNS] = {
    [1] = {0xff1b}, [2] = {'1', '!'}, [3] = {'2', '@'}, [4] = {'3', '#'},
    [5] = {'4', '$'}, [6] = {'5', '%'}, [7] = {'6', '^'}, [8] = {'7', '&'},
    [9] = {'8', '*'}, [10] = {'9', '('}, [11] = {'0', ')'}, [12] = {'-', '_'},
    [13] = {'=', '+'}, [14] = {0xff08}, [15] = {0xff09, 0xfe20},
    [16] = {'q', 'Q'}, [17] = {'w', 'W'}, [18] = {'e', 'E'}, [19] = {'r', 'R'},
    [20] = {'t', 'T'}, [21] = {'y', 'Y'}, [22] = {'u', 'U'}, [23] = {'i', 'I'},
    [24] = {'o', 'O'}, [25] = {'p', 'P'}, [26] = {'[', '{'}, [27] = {']', '}'},
    [28] = {0xff0d}, [29] = {0xffe3},
    [30] = {'a', 'A'}, [31] = {'s', 'S'}, [32] = {'d', 'D'}, [33] = {'f', 'F'},
    [34] = {'g', 'G'}, [35] = {'h', 'H'}, [36] = {'j', 'J'}, [37] = {'k', 'K'},
    [38] = {'l', 'L'}, [39] = {';', ':'}, [40] = {'\'', '"'}, [41] = {'`', '~'},
    [42] = {0xffe1}, [43] = {'\\', '|'}, [44] = {'z', 'Z'}, [45] = {'x', 'X'},
    [46] = {'c', 'C'}, [47] = {'v', 'V'}, [48] = {'b', 'B'}, [49] = {'n', 'N'},
    [50] = {'m', 'M'}, [51] = {',', '<'}, [52] = {'.', '>'}, [53] = {'/', '?'},
    [54] = {0xffe2}, [55] = {0xffaa}, [56] = {0xffe9, 0xffe7}, [57] = {' '},
    [58] = {0xffe5},
    [59] = {0xffbe}, [60] = {0xffbf}, [61] = {0xffc0}, [62] = {0xffc1},
    [63] = {0xffc2}, [64] = {0xffc3}, [65] = {0xffc4}, [66] = {0xffc5},
    [67] = {0xffc6}, [68] = {0xffc7}, [69] = {0xff7f}, [70] = {0xff14},
    [71] = {0xff95, 0xffb7}, [72] = {0xff97, 0xffb8}, [73] = {0xff9a, 0xffb9},
    [74] = {0xffad},
    [75] = {0xff96, 0xffb4}, [76] = {0xff9d, 0xffb5}, [77] = {0xff98, 0xffb6},
    [78] = {0xffab},
    [79] = {0xff9c, 0xffb1}, [80] = {0xff99, 0xffb2}, [81] = {0xff9b, 0xffb3},
    [82] = {0xff9e, 0xffb0}, [83] = {0xff9f, 0xffae},
    [86] = {'<', '>'}, [87] = {0xffc8}, [88] = {0xffc9},
    [96] = {0xff8d}, [97] = {0xffe4}, [98] = {0xffaf}, [99] = {0xff61},
    [100] = {0xffea, 0xffe8},
    [102] = {0xff50}, [103] = {0xff52}, [104] = {0xff55}, [105] = {0xff51},
    [106] = {0xff53}, [107] = {0xff57}, [108] = {0xff54}, [109] = {0xff56},
    [110] = {0xff63}, [111] = {0xffff}, [119] = {0xff13},
    [125] = {0xffeb}, [126] = {0xffec}, [127] = {0xff67},
};

/* Two keycodes per modifier, in the core protocol's Shift through Mod5 order. */
static const uint8_t modifier_keys[8][2] = {
    {42 + X_KEY_MIN, 54 + X_KEY_MIN},
    {58 + X_KEY_MIN, 0},
    {29 + X_KEY_MIN, 97 + X_KEY_MIN},
    {56 + X_KEY_MIN, 100 + X_KEY_MIN},
    {69 + X_KEY_MIN, 0},
    {0, 0},
    {125 + X_KEY_MIN, 126 + X_KEY_MIN},
    {0, 0},
};

static uint8_t key_down[32];
static unsigned keyboard_modifiers;

static bool key_held(unsigned keycode)
{
    return keycode && (key_down[keycode / 8] & (1u << (keycode % 8)));
}

static void track_key(unsigned keycode, unsigned state, unsigned value)
{
    unsigned mask = 1u << (keycode % 8);
    bool held = key_held(keycode);
    if (value == SOLIN_GUI_RELEASE)
        key_down[keycode / 8] &= ~mask;
    else
        key_down[keycode / 8] |= mask;
    keyboard_modifiers = state;
    for (unsigned i = 0; i < sizeof(modifier_keys) / sizeof(*modifier_keys); ++i) {
        unsigned a = modifier_keys[i][0], b = modifier_keys[i][1];
        if (keycode != a && keycode != b)
            continue;
        unsigned bit = 1u << i;
        if (bit & (SOLIN_GUI_MOD_CAPS_LOCK | SOLIN_GUI_MOD_NUM_LOCK)) {
            if (value == SOLIN_GUI_PRESS && !held)
                keyboard_modifiers ^= bit;
        } else if (key_held(a) || key_held(b)) {
            keyboard_modifiers |= bit;
        } else {
            keyboard_modifiers &= ~bit;
        }
        break;
    }
}

static unsigned keymap_request(const struct x_request *r)
{
    struct x_client *c = r->client;
    uint8_t *p;
    switch (r->op) {
    case X_GET_KEYBOARD_MAPPING: {
        if (r->length != 8)
            return X_BAD_LENGTH;
        unsigned first = r->bytes[4], count = r->bytes[5];
        if (first < X_KEY_MIN || !count || first + count > X_KEY_MAX + 1)
            return X_BAD_VALUE;
        p = reply(c, X_KEYSYM_COLUMNS, count * X_KEYSYM_COLUMNS * 4);
        if (p) {
            for (unsigned i = 0; i < count; ++i) {
                unsigned code = first + i - X_KEY_MIN;
                if (code >= sizeof(keysyms) / sizeof(*keysyms))
                    break;
                for (unsigned j = 0; j < X_KEYSYM_COLUMNS; ++j)
                    write32(c, p + 32 + (i * X_KEYSYM_COLUMNS + j) * 4, keysyms[code][j]);
            }
        }
        return 0;
    }
    case X_GET_MODIFIER_MAPPING:
        if (r->length != 4)
            return X_BAD_LENGTH;
        p = reply(c, sizeof(*modifier_keys), sizeof(modifier_keys));
        if (p)
            memcpy(p + 32, modifier_keys, sizeof(modifier_keys));
        return 0;
    default: /* QueryKeymap */
        if (r->length != 4)
            return X_BAD_LENGTH;
        p = reply(c, 0, 8);
        if (p)
            memcpy(p + 8, key_down, sizeof(key_down));
        return 0;
    }
}

#endif
