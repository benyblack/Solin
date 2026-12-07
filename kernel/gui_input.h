#ifndef SOLIN_GUI_INPUT_H
#define SOLIN_GUI_INPUT_H

#include "gui_input_abi.h"
#include <stdbool.h>

/* True when a read can deliver an event or report unavailable input. */
bool gui_input_ready(void);
/* Return 1 for an event, 0 when empty, or -1 when input is unavailable. */
int gui_input_next(solin_gui_event_t *event);

#endif
