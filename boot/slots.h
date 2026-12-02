#ifndef SOLIN_BOOT_SLOTS_H
#define SOLIN_BOOT_SLOTS_H

#include "store.h"
#include <stdbool.h>
#include <stdint.h>

enum {
    BOOT_SECTOR_BYTES = 512,
    BOOT_CHUNK_BYTES = 64 * 1024,
    BOOT_IMAGE_MAX = 2 * 1024 * 1024,
    BOOT_METADATA_SECTOR = DISK_BYTES / BOOT_SECTOR_BYTES,
    BOOT_DISK_BYTES = DISK_BYTES + 2 * BOOT_SECTOR_BYTES,
};

#define BOOT_TRIAL_MAGIC 0x534f4c494e545249UL
#define BOOT_RECOVERY_MAGIC 0x534f4c494e524543UL

enum boot_phase { BOOT_CONFIRMED, BOOT_PENDING, BOOT_ATTEMPTED };
enum boot_userland { BOOT_SHARED_BIN, BOOT_RELEASE_A, BOOT_RELEASE_B };
#define BOOT_RELEASE_MARKER "/boot/.release-live"
enum { BOOT_RELEASE_COUNT = 22 };
struct boot_image { uint32_t size, checksum; };
struct boot_release { struct boot_image files[BOOT_RELEASE_COUNT]; };
struct boot_state {
    uint64_t generation;
    uint32_t confirmed, phase;
    struct boot_image images[2];
    uint32_t userlands[2];
    struct boot_release releases[2];
    bool managed_userland;
    unsigned record;
};

bool boot_read_state(struct boot_state *state);
const char *boot_image_path(unsigned slot);
uint32_t boot_image_checksum(const void *buffer, unsigned size);
/* Verify the installed file, optionally reading it into a BOOT_IMAGE_MAX buffer. */
bool boot_read_image(const struct boot_state *state, unsigned slot, uint8_t *buffer);
const char *boot_release_directory(unsigned userland);
const char *boot_release_name(unsigned member);
bool boot_read_release(const struct boot_state *state, unsigned slot);
bool boot_activate_userland(const struct boot_state *state, unsigned slot);
bool boot_begin_trial(struct boot_state *state);
bool boot_finish_trial(struct boot_state *state, bool success);
bool boot_recover_previous(struct boot_state *state);
bool boot_discard_previous(struct boot_state *state);
bool boot_claim_userland(struct boot_state *state);

bool boot_stage(struct boot_state *state, const struct boot_image *image);
bool boot_stage_release(struct boot_state *state, const struct boot_image *image,
                        const struct boot_release *release);
unsigned boot_next_userland(const struct boot_state *state);
#ifdef SOLIN_IMAGE_TOOL
bool boot_seed(const struct boot_image *image);
#endif

#endif
