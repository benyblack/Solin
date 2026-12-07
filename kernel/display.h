#ifndef SOLIN_DISPLAY_H
#define SOLIN_DISPLAY_H

#include "gui_abi.h"

void display_init(void);
int display_dimensions(struct solin_display_size *out);

/* The syscall validates the rectangle and the complete readable source span. */
int display_draw(unsigned x, unsigned y, unsigned width, unsigned height,
                 const uint32_t *pixels, unsigned stride);
int display_frame_begin(unsigned x, unsigned y, unsigned width, unsigned height);
int display_frame_commit(void);
void display_frame_abort(void);

#endif
