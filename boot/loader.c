#include "kernel_image.h"
#include "slots.h"
#include "watchdog.h"
#include <string.h>

static uint8_t image_bytes[BOOT_IMAGE_MAX];

_Noreturn void boot_jump(uintptr_t entry, uint64_t magic, uint64_t generation);

static void boot_print(const char *text)
{
    volatile uint32_t *const uart = (void *)0x09000000;
    while (*text) {
        while (uart[0x18 / 4] & (1u << 5)) {}
        uart[0] = (uint8_t)*text++;
    }
}

static bool read_kernel(const struct boot_state *state, unsigned slot, struct kernel_image *image)
{
    unsigned size = state->images[slot].size;
    unsigned headers = size < BOOT_CHUNK_BYTES ? size : BOOT_CHUNK_BYTES;
    return boot_read_image(state, slot, image_bytes) &&
           kernel_image_parse(image_bytes, headers, size, image);
}

static void load_segment(const struct kernel_segment *segment)
{
    if (!segment->memory_size)
        return;
    uint8_t *out = (uint8_t *)segment->address;
    memcpy(out, image_bytes + segment->file_offset, segment->file_size);
    memset(out + segment->file_size, 0, segment->memory_size - segment->file_size);
}

static _Noreturn void run_kernel(const struct kernel_image *image, uint64_t magic,
                                 uint64_t generation)
{
    load_segment(&image->code);
    load_segment(&image->data);
    boot_jump(image->entry, magic, generation);
}

void boot_main(void)
{
    boot_print("Solin bootloader\r\n");
    struct boot_state state;
    if (!store_load() || !boot_read_state(&state)) {
        boot_print("Boot disk or metadata unavailable.\r\n");
        return;
    }

    struct kernel_image image;
    if (state.phase == BOOT_PENDING) {
        unsigned candidate = state.confirmed ^ 1;
        bool release = state.userlands[candidate] != state.userlands[state.confirmed];
        if (read_kernel(&state, candidate, &image) && (!release || boot_read_release(&state, candidate)) &&
            boot_watchdog_arm()) {
            if (boot_begin_trial(&state) && boot_activate_userland(&state, candidate)) {
                boot_print(release ? "Booting trial release.\r\n" : "Booting trial kernel.\r\n");
                run_kernel(&image, BOOT_TRIAL_MAGIC, state.generation);
            }
            boot_watchdog_disarm();
        }
        boot_print(release ? "Trial release unavailable. Falling back.\r\n"
                           : "Trial kernel unavailable. Falling back.\r\n");
        boot_finish_trial(&state, false);
    } else if (state.phase == BOOT_ATTEMPTED) {
        if (state.userlands[state.confirmed] != state.userlands[state.confirmed ^ 1])
            boot_print("Trial release did not reach the shell prompt. Falling back.\r\n");
        else
            boot_print("Trial kernel did not reach the shell. Falling back.\r\n");
        boot_finish_trial(&state, false);
    }

    if (read_kernel(&state, state.confirmed, &image) && boot_activate_userland(&state, state.confirmed)) {
        boot_print("Booting confirmed kernel.\r\n");
        run_kernel(&image, 0, 0);
    }
    if (state.phase == BOOT_CONFIRMED && read_kernel(&state, state.confirmed ^ 1, &image) &&
        boot_activate_userland(&state, state.confirmed ^ 1)) {
        boot_print("Confirmed kernel is damaged. Booting previous kernel.\r\n");
        if (boot_recover_previous(&state))
            run_kernel(&image, 0, 0);
        boot_print("Could not save the recovery selection.\r\n");
        run_kernel(&image, BOOT_RECOVERY_MAGIC, 0);
    }
    boot_print("No bootable kernel remains on disk.\r\n");
}
