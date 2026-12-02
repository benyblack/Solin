#ifndef SOLIN_CC_SPAWN_H
#define SOLIN_CC_SPAWN_H

/* The bootstrap compiler supports byte stores and no structs. Populate the
   little-endian solin_spawn_options ABI using the zero-filled user heap. */
static void *job_options(void)
{
    char *options;
    options = user_alloc(24);
    if (options) {
        options[4] = 1;   /* output_fd */
        options[8] = 2;   /* error_fd */
        options[12] = 2;  /* SOLIN_SPAWN_SAME_GROUP */
    }
    return options;
}

#endif
