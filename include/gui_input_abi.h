#ifndef SOLIN_GUI_INPUT_ABI_H
#define SOLIN_GUI_INPUT_ABI_H

#define SOLIN_SYS_GUI_INPUT 83

#ifndef __ASSEMBLER__
/* Motion and button coordinates are in display pixels. */
typedef struct solin_gui_event {
    unsigned type;
    int x, y;
    unsigned key, value;
} solin_gui_event_t;

_Static_assert(sizeof(solin_gui_event_t) == 20, "GUI event ABI");

enum solin_gui_event_type {
    SOLIN_GUI_MOTION = 1,
    SOLIN_GUI_BUTTON,
    SOLIN_GUI_KEY,
};

enum solin_gui_button {
    SOLIN_GUI_BUTTON_PRIMARY = 1,
    SOLIN_GUI_BUTTON_SECONDARY,
    SOLIN_GUI_BUTTON_MIDDLE,
};

enum solin_gui_event_value {
    SOLIN_GUI_RELEASE,
    SOLIN_GUI_PRESS,
    SOLIN_GUI_REPEAT,
};

/* Keyboard events carry an ASCII byte or a special key from this enum. */
enum solin_gui_key {
    SOLIN_GUI_LEFT = 256,
    SOLIN_GUI_RIGHT,
    SOLIN_GUI_UP,
    SOLIN_GUI_DOWN,
    SOLIN_GUI_ESCAPE,
    SOLIN_GUI_DELETE,
    SOLIN_GUI_HOME,
    SOLIN_GUI_END,
};
#endif

#endif
