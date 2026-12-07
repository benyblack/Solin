#ifndef SOLIN_GUI_ABI_H
#define SOLIN_GUI_ABI_H

#include "gui_input_abi.h"

#define SOLIN_SYS_DISPLAY_SIZE 81
#define SOLIN_SYS_DISPLAY_PRESENT 82
#define SOLIN_DISPLAY_WIDTH 640
#define SOLIN_DISPLAY_HEIGHT 480
#define SOLIN_DISPLAY_MAX_WIDTH 1024
#define SOLIN_DISPLAY_MAX_HEIGHT 768
#define SOLIN_DISPLAY_INVALID (-1)
#define SOLIN_DISPLAY_UNAVAILABLE (-2)
#define SOLIN_DISPLAY_IO (-3)

#ifndef __ASSEMBLER__
struct solin_display_size {
    unsigned width, height;
};
#endif

#endif
