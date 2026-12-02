#include "kernel_boot.h"
#include "kernel_image.h"
#include "slots.h"
#include "solin.h"
#include "user_abi.h"
#include "watchdog.h"

static uint8_t headers[BOOT_CHUNK_BYTES];
static uint64_t trial_generation;
static bool recovery_boot;

void kernel_boot_begin(uint64_t magic, uint64_t generation)
{
    trial_generation = magic == BOOT_TRIAL_MAGIC ? generation : 0;
    recovery_boot = magic == BOOT_RECOVERY_MAGIC;
}

void kernel_boot_shell_ready(void)
{
    if (!trial_generation)
        return;
    struct boot_state state;
    if (boot_read_state(&state) && state.generation == trial_generation &&
        boot_finish_trial(&state, true))
        boot_watchdog_disarm();
    else
        console_print("\nCannot confirm trial kernel.\n");
    trial_generation = 0;
}

long kernel_boot_install(unsigned slot)
{
    /* A reused previous slot may be the only bootable kernel left. */
    if (recovery_boot)
        return SOLIN_FILE_IO;
    unsigned size = store_file_size(slot);
    if (!size || size > BOOT_IMAGE_MAX)
        return SOLIN_FILE_BAD_EXECUTABLE;
    struct boot_state state;
    if (!boot_read_state(&state))
        return SOLIN_FILE_IO;
    if (state.phase != BOOT_CONFIRMED)
        return SOLIN_FILE_BUSY;
    unsigned header_size = size < sizeof(headers) ? size : sizeof(headers);
    if (store_stream_read(slot, headers, 0, header_size) != (int)header_size)
        return SOLIN_FILE_IO;
    struct kernel_image image;
    if (!kernel_image_parse(headers, header_size, size, &image))
        return SOLIN_FILE_BAD_EXECUTABLE;
    struct path destination;
    if (!boot_read_image(&state, state.confirmed, NULL) ||
        store_lookup(boot_image_path(state.confirmed ^ 1), false, &destination))
        return SOLIN_FILE_IO;
    if (destination.slot != NO_SLOT && store_directory(destination.slot))
        return SOLIN_FILE_IS_DIRECTORY;
    struct boot_image installed = {.size = size};
    if (!store_copy_file(slot, &destination, wall_seconds(), &installed.checksum))
        return store_out_of_space() ? SOLIN_FILE_FULL : SOLIN_FILE_IO;
    /* The filesystem checkpoint makes the complete file durable before the
       boot record names it as the candidate. */
    return boot_stage(&state, &installed) ? 0 : SOLIN_FILE_IO;
}
