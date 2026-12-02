#include "kernel_boot.h"
#include "kernel_image.h"
#include "program.h"
#include "slots.h"
#include "solin.h"
#include "user_abi.h"
#include "watchdog.h"
#include <string.h>

static uint64_t trial_generation;
static bool release_trial, recovery_boot, managed_userland;

void kernel_boot_begin(uint64_t magic, uint64_t generation)
{
    trial_generation = magic == BOOT_TRIAL_MAGIC ? generation : 0;
    recovery_boot = magic == BOOT_RECOVERY_MAGIC;
    struct boot_state state;
    if (!boot_read_state(&state))
        return;
    managed_userland = state.managed_userland;
    if (trial_generation && state.generation == trial_generation)
        release_trial = state.userlands[state.confirmed] != state.userlands[state.confirmed ^ 1];
}

void kernel_boot_shell_ready(bool prompted)
{
    if (!trial_generation || release_trial != prompted)
        return;
    struct boot_state state;
    if (boot_read_state(&state) && state.generation == trial_generation &&
        boot_finish_trial(&state, true))
        boot_watchdog_disarm();
    else
        console_print("\nCannot confirm trial kernel.\n");
    trial_generation = 0;
}

void kernel_boot_shell_lost(void)
{
    if (trial_generation && release_trial)
        reboot();
}

bool kernel_boot_protected(const struct path *path)
{
    if (!managed_userland || path->slot == ROOT_SLOT)
        return false;
    const struct file *files = store_files();
    if (path->parent == ROOT_SLOT)
        return !strcmp(path->name, "bin") || !strcmp(path->name, "boot");

    unsigned parent = path->parent;
    const char *name = path->name;
    while (store_parent(parent) != ROOT_SLOT) {
        name = files[parent].name;
        parent = store_parent(parent);
    }
    return !strcmp(files[parent].name, "boot") &&
           (!strcmp(name, ".release-live") || !strcmp(name, "release-shared") ||
            !strcmp(name, "release-a") || !strcmp(name, "release-b"));
}

static long mutation_error(void)
{
    return store_out_of_space() ? SOLIN_FILE_FULL : SOLIN_FILE_IO;
}

static long make_release_directories(struct boot_state *state, uint32_t now, unsigned userland)
{
    struct path marker;
    if (store_lookup(BOOT_RELEASE_MARKER, false, &marker))
        return SOLIN_FILE_IO;
    if (marker.slot != NO_SLOT && !state->managed_userland)
        return SOLIN_FILE_EXISTS;
    struct path directories[BOOT_RELEASE_B + 1];
    for (unsigned i = 0; i <= BOOT_RELEASE_B; ++i) {
        struct path *path = &directories[i];
        if (store_lookup(boot_release_directory(i), false, path))
            return SOLIN_FILE_IO;
        if (path->slot != NO_SLOT && (!state->managed_userland || !store_directory(path->slot)))
            return SOLIN_FILE_EXISTS;
    }
    if (directories[userland].slot != NO_SLOT) {
        for (unsigned i = 0; i < BOOT_RELEASE_COUNT; ++i) {
            struct path member;
            if (store_lookup_at(directories[userland].slot, boot_release_name(i), false, &member))
                return SOLIN_FILE_IO;
            if (store_directory(member.slot))
                return SOLIN_FILE_IS_DIRECTORY;
        }
    }
    /* A collision-free reservation becomes durable before any managed files
       are created. An interrupted first install can safely retry setup. */
    if (!boot_claim_userland(state))
        return SOLIN_FILE_IO;
    managed_userland = true;
    if (marker.slot == NO_SLOT) {
        if (!store_put(&marker, "0", false, now))
            return mutation_error();
    }
    for (unsigned i = 0; i <= BOOT_RELEASE_B; ++i) {
        const struct path *path = &directories[i];
        if (path->slot == NO_SLOT && !store_put(path, "", true, now))
            return mutation_error();
    }
    return 0;
}

static long stage_release_files(unsigned directory, const unsigned sources[BOOT_RELEASE_COUNT],
                                uint32_t now, struct boot_release *release)
{
    for (unsigned i = 0; i < BOOT_RELEASE_COUNT; ++i) {
        const char *name = boot_release_name(i);
        struct path destination;
        if (store_lookup_at(directory, name, false, &destination))
            return SOLIN_FILE_IO;
        struct boot_image *file = &release->files[i];
        file->size = store_program_size(sources[i]);
        if (!store_copy_file(sources[i], &destination, now, true, &file->checksum))
            return mutation_error();
    }
    return 0;
}

long kernel_boot_install(unsigned slot, unsigned tools, uint8_t scratch[PROGRAM_MAX])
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
    unsigned header_size = size < BOOT_CHUNK_BYTES ? size : BOOT_CHUNK_BYTES;
    if (store_stream_read(slot, scratch, 0, header_size) != (int)header_size)
        return SOLIN_FILE_IO;
    struct kernel_image image;
    if (!kernel_image_parse(scratch, header_size, size, &image))
        return SOLIN_FILE_BAD_EXECUTABLE;
    struct path destination;
    if (!boot_read_image(&state, state.confirmed, NULL) ||
        store_lookup(boot_image_path(state.confirmed ^ 1), false, &destination))
        return SOLIN_FILE_IO;
    if (destination.slot != NO_SLOT && store_directory(destination.slot))
        return SOLIN_FILE_IS_DIRECTORY;

    unsigned sources[BOOT_RELEASE_COUNT];
    if (tools != NO_SLOT) {
        struct path bin;
        if (store_lookup("/bin", false, &bin) || !store_directory(bin.slot))
            return SOLIN_FILE_NOT_DIRECTORY;
        for (unsigned i = 0; i < BOOT_RELEASE_COUNT; ++i) {
            struct path source;
            if (store_lookup_at(tools, boot_release_name(i), false, &source) || source.slot == NO_SLOT)
                return SOLIN_FILE_MISSING;
            if (kernel_boot_protected(&source))
                return SOLIN_FILE_BUSY;
            unsigned bytes = store_program_size(source.slot);
            struct program program;
            if (!bytes || bytes > PROGRAM_MAX)
                return SOLIN_FILE_BAD_EXECUTABLE;
            if (!store_read_program(source.slot, scratch))
                return SOLIN_FILE_IO;
            if (!program_parse(scratch, bytes, &program))
                return SOLIN_FILE_BAD_EXECUTABLE;
            sources[i] = source.slot;
        }
    }

    uint32_t now = wall_seconds();
    struct boot_release release;
    if (tools != NO_SLOT) {
        unsigned userland = boot_next_userland(&state);
        long result = make_release_directories(&state, now, userland);
        if (result < 0)
            return result;
        struct path inactive;
        /* Disarm fallback to files that this installation is about to reuse. */
        if (state.userlands[state.confirmed ^ 1] == userland && !boot_discard_previous(&state))
            return SOLIN_FILE_IO;
        if (store_lookup(boot_release_directory(userland), false, &inactive) ||
            !store_directory(inactive.slot))
            return SOLIN_FILE_IO;
        result = stage_release_files(inactive.slot, sources, now, &release);
        if (result < 0)
            return result;
    }

    struct boot_image installed = {.size = size};
    if (!store_copy_file(slot, &destination, now, false, &installed.checksum))
        return mutation_error();
    /* The filesystem checkpoints make the complete candidate durable before
       the boot record names it as pending. */
    bool staged = tools == NO_SLOT ? boot_stage(&state, &installed)
                                  : boot_stage_release(&state, &installed, &release);
    return staged ? 0 : SOLIN_FILE_IO;
}
