#include "slots.h"
#include "block.h"
#include <stddef.h>
#include <string.h>

/* Keep filesystem offsets and allocation limits intact. Select the newest
   valid record and publish each transition to the other sector. */
enum { BOOT_FORMAT_KERNEL = 0x32425453, BOOT_FORMAT_RELEASE = 0x33425453 };

struct boot_record {
    uint32_t magic, checksum;
    uint64_t generation;
    uint32_t confirmed, phase;
    struct boot_image images[2];
    uint32_t userlands[2];
    struct boot_release releases[2];
    uint32_t managed_userland;
    uint8_t reserved[BOOT_SECTOR_BYTES - 52 - 2 * sizeof(struct boot_release)];
};
_Static_assert(sizeof(struct boot_record) == BOOT_SECTOR_BYTES, "boot record layout");
static _Alignas(BOOT_SECTOR_BYTES) struct boot_record records[2], outgoing;

static const uint32_t checksum_start = 2166136261u;

static uint32_t checksum(uint32_t hash, const void *buffer, size_t size)
{
    const uint8_t *bytes = buffer;
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static uint32_t record_checksum(const struct boot_record *record)
{
    size_t offset = offsetof(struct boot_record, generation);
    return checksum(checksum_start, (const uint8_t *)record + offset, sizeof(*record) - offset);
}

static bool read_record(unsigned index, struct boot_record *record)
{
    if (!block_transfer(false, BOOT_METADATA_SECTOR + index, record, sizeof(*record)) ||
        (record->magic != BOOT_FORMAT_KERNEL && record->magic != BOOT_FORMAT_RELEASE) ||
        record->checksum != record_checksum(record) ||
        !record->generation || record->confirmed >= 2 || record->phase > BOOT_ATTEMPTED)
        return false;
    if (record->magic == BOOT_FORMAT_RELEASE && record->managed_userland != 1)
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        struct boot_image image = record->images[i];
        if (image.size > BOOT_IMAGE_MAX || (!image.size && image.checksum))
            return false;
        if (record->magic == BOOT_FORMAT_RELEASE) {
            unsigned userland = record->userlands[i];
            if (userland > BOOT_RELEASE_B || (!image.size && userland))
                return false;
            if (userland) {
                const struct boot_release *release = &record->releases[userland - 1];
                for (unsigned j = 0; j < BOOT_RELEASE_COUNT; ++j)
                    if (!release->files[j].size || release->files[j].size > PROGRAM_MAX)
                        return false;
            }
        }
    }
    return record->images[record->confirmed].size &&
           (record->phase == BOOT_CONFIRMED || record->images[record->confirmed ^ 1].size);
}

bool boot_read_state(struct boot_state *state)
{
    bool have_first = read_record(0, &records[0]);
    bool have_second = read_record(1, &records[1]);
    if (!have_first && !have_second)
        return false;
    unsigned index = have_second && (!have_first || records[1].generation > records[0].generation);
    const struct boot_record *record = &records[index];
    *state = (struct boot_state){.generation = record->generation, .confirmed = record->confirmed,
        .phase = record->phase, .images = {record->images[0], record->images[1]}, .record = index};
    if (record->magic == BOOT_FORMAT_RELEASE) {
        state->managed_userland = true;
        memcpy(state->userlands, record->userlands, sizeof(state->userlands));
        memcpy(state->releases, record->releases, sizeof(state->releases));
    }
    return true;
}

static bool publish(struct boot_state *state)
{
    if (state->generation == UINT64_MAX)
        return false;
    outgoing = (struct boot_record){
        .magic = state->managed_userland ? BOOT_FORMAT_RELEASE : BOOT_FORMAT_KERNEL,
        .generation = state->generation + 1,
        .confirmed = state->confirmed, .phase = state->phase,
        .images = {state->images[0], state->images[1]},
        .managed_userland = state->managed_userland,
    };
    if (outgoing.magic == BOOT_FORMAT_RELEASE) {
        memcpy(outgoing.userlands, state->userlands, sizeof(outgoing.userlands));
        memcpy(outgoing.releases, state->releases, sizeof(outgoing.releases));
    }
    outgoing.checksum = record_checksum(&outgoing);
    unsigned index = state->record ^ 1;
    if (!block_transfer(true, BOOT_METADATA_SECTOR + index, &outgoing, sizeof(outgoing)))
        return false;
    state->record = index;
    state->generation = outgoing.generation;
    return true;
}

const char *boot_image_path(unsigned slot)
{
    return slot ? "/boot/kernel-b.elf" : "/boot/kernel-a.elf";
}

const char *boot_release_directory(unsigned userland)
{
    static const char *const paths[] = {"/boot/release-shared", "/boot/release-a", "/boot/release-b"};
    return paths[userland];
}

static const char *const release_names[] = {
    "init", "sh", "cat", "ls", "grep", "wc", "ed", "echo", "mkdir", "rm", "touch",
    "write", "ps", "uname", "free", "uptime", "poweroff", "reboot", "mv", "fsck",
    "kernel-install", "release-install",
};
_Static_assert(sizeof(release_names) / sizeof(*release_names) == BOOT_RELEASE_COUNT, "release members");

const char *boot_release_name(unsigned member)
{
    return release_names[member];
}

uint32_t boot_image_checksum(const void *buffer, unsigned size)
{
    return checksum(checksum_start, buffer, size);
}

static bool read_file(unsigned slot, struct boot_image image, uint8_t *buffer)
{
    if (!image.size || slot == NO_SLOT || store_directory(slot) || store_file_size(slot) != image.size)
        return false;
    if (buffer)
        return store_read_file(slot, buffer, BOOT_IMAGE_MAX) == (int)image.size &&
               boot_image_checksum(buffer, image.size) == image.checksum;

    static uint8_t chunk[BOOT_CHUNK_BYTES];
    uint32_t hash = checksum_start;
    for (unsigned offset = 0; offset < image.size;) {
        unsigned remaining = image.size - offset;
        unsigned count = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
        if (store_stream_read(slot, chunk, offset, count) != (int)count)
            return false;
        hash = checksum(hash, chunk, count);
        offset += count;
    }
    return hash == image.checksum;
}

bool boot_read_image(const struct boot_state *state, unsigned slot, uint8_t *buffer)
{
    struct path path;
    return !store_lookup(boot_image_path(slot), false, &path) &&
           read_file(path.slot, state->images[slot], buffer);
}

bool boot_read_release(const struct boot_state *state, unsigned slot)
{
    unsigned userland = state->userlands[slot];
    if (!userland)
        return true;
    struct path directory;
    if (store_lookup(boot_release_directory(userland), false, &directory) ||
        !store_directory(directory.slot))
        return false;
    const struct boot_release *release = &state->releases[userland - 1];
    for (unsigned i = 0; i < BOOT_RELEASE_COUNT; ++i) {
        struct path path;
        struct boot_image image = release->files[i];
        if (store_lookup_at(directory.slot, boot_release_name(i), false, &path) ||
            store_program_size(path.slot) != image.size || !read_file(path.slot, image, NULL))
            return false;
    }
    return true;
}

bool boot_activate_userland(const struct boot_state *state, unsigned slot)
{
    if (!state->managed_userland)
        return true;
    unsigned userland = state->userlands[slot];
    struct path marker, live, saved, next;
    if (store_lookup(BOOT_RELEASE_MARKER, false, &marker))
        return false;
    if (marker.slot == NO_SLOT)
        return userland == BOOT_SHARED_BIN;
    char current;
    if (store_directory(marker.slot) || store_file_size(marker.slot) != 1 ||
        store_read_file(marker.slot, &current, 1) != 1 || current < '0' || current > '2')
        return false;
    unsigned active = current - '0';
    if (active == userland)
        return true;
    if (store_lookup("/bin", false, &live) || !store_directory(live.slot) ||
        store_lookup(boot_release_directory(active), false, &saved) || !store_directory(saved.slot) ||
        store_lookup(boot_release_directory(userland), false, &next) || !store_directory(next.slot))
        return false;
    return store_exchange_children(live.slot, saved.slot, next.slot, marker.slot, '0' + userland,
                                   release_names, BOOT_RELEASE_COUNT);
}

bool boot_begin_trial(struct boot_state *state)
{
    if (state->phase != BOOT_PENDING)
        return false;
    struct boot_state pending = *state;
    pending.phase = BOOT_ATTEMPTED;
    if (!publish(&pending))
        return false;
    *state = pending;
    return true;
}

bool boot_finish_trial(struct boot_state *state, bool success)
{
    if (state->phase == BOOT_CONFIRMED || (success && state->phase != BOOT_ATTEMPTED))
        return false;
    struct boot_state finished = *state;
    finished.phase = BOOT_CONFIRMED;
    if (success)
        finished.confirmed ^= 1;
    else {
        finished.images[finished.confirmed ^ 1] = (struct boot_image){0};
        finished.userlands[finished.confirmed ^ 1] = BOOT_SHARED_BIN;
    }
    if (!publish(&finished))
        return false;
    *state = finished;
    return true;
}

bool boot_recover_previous(struct boot_state *state)
{
    if (state->phase != BOOT_CONFIRMED || !state->images[state->confirmed ^ 1].size)
        return false;
    struct boot_state recovered = *state;
    recovered.images[recovered.confirmed] = (struct boot_image){0};
    recovered.userlands[recovered.confirmed] = BOOT_SHARED_BIN;
    recovered.confirmed ^= 1;
    if (!publish(&recovered))
        return false;
    *state = recovered;
    return true;
}

bool boot_discard_previous(struct boot_state *state)
{
    unsigned previous = state->confirmed ^ 1;
    if (!state->images[previous].size)
        return true;
    struct boot_state remaining = *state;
    remaining.images[previous] = (struct boot_image){0};
    remaining.userlands[previous] = BOOT_SHARED_BIN;
    if (!publish(&remaining))
        return false;
    *state = remaining;
    return true;
}

bool boot_claim_userland(struct boot_state *state)
{
    if (state->managed_userland)
        return true;
    struct boot_state owned = *state;
    owned.managed_userland = true;
    if (!publish(&owned))
        return false;
    *state = owned;
    return true;
}

static bool stage(struct boot_state *state, const struct boot_image *image,
                  unsigned userland, const struct boot_release *release)
{
    if (state->phase != BOOT_CONFIRMED)
        return false;
    struct boot_state pending = *state;
    pending.images[state->confirmed ^ 1] = *image;
    pending.userlands[state->confirmed ^ 1] = userland;
    if (release)
        pending.releases[userland - 1] = *release;
    pending.phase = BOOT_PENDING;
    if (!publish(&pending))
        return false;
    *state = pending;
    return true;
}

bool boot_stage(struct boot_state *state, const struct boot_image *image)
{
    return stage(state, image, state->userlands[state->confirmed], NULL);
}

unsigned boot_next_userland(const struct boot_state *state)
{
    return state->userlands[state->confirmed] == BOOT_RELEASE_A ? BOOT_RELEASE_B : BOOT_RELEASE_A;
}

bool boot_stage_release(struct boot_state *state, const struct boot_image *image,
                        const struct boot_release *release)
{
    return stage(state, image, boot_next_userland(state), release);
}

#ifdef SOLIN_IMAGE_TOOL
bool boot_seed(const struct boot_image *image)
{
    struct boot_state state = {.images = {*image, {0}}, .record = 1};
    return publish(&state) && publish(&state);
}

#endif
