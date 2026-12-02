#include "slots.h"
#include "block.h"
#include <stddef.h>

/* Keep filesystem offsets and allocation limits intact. Select the newest
   valid record and publish each transition to the other sector. */
enum { BOOT_FORMAT = 0x32425453 };

struct boot_record {
    uint32_t magic, checksum;
    uint64_t generation;
    uint32_t confirmed, phase;
    struct boot_image images[2];
    uint8_t reserved[BOOT_SECTOR_BYTES - 40];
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
        record->magic != BOOT_FORMAT || record->checksum != record_checksum(record) ||
        !record->generation || record->confirmed >= 2 || record->phase > BOOT_ATTEMPTED)
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        struct boot_image image = record->images[i];
        if (image.size > BOOT_IMAGE_MAX || (!image.size && image.checksum))
            return false;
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
    *state = (struct boot_state){
        record->generation, record->confirmed, record->phase,
        {record->images[0], record->images[1]}, index
    };
    return true;
}

static bool publish(struct boot_state *state)
{
    if (state->generation == UINT64_MAX)
        return false;
    outgoing = (struct boot_record){
        .magic = BOOT_FORMAT, .generation = state->generation + 1,
        .confirmed = state->confirmed, .phase = state->phase,
        .images = {state->images[0], state->images[1]},
    };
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

uint32_t boot_image_checksum(const void *buffer, unsigned size)
{
    return checksum(checksum_start, buffer, size);
}

bool boot_read_image(const struct boot_state *state, unsigned slot, uint8_t *buffer)
{
    struct boot_image image = state->images[slot];
    struct path path;
    if (!image.size || store_lookup(boot_image_path(slot), false, &path) ||
        path.slot == NO_SLOT || store_directory(path.slot) || store_file_size(path.slot) != image.size)
        return false;
    if (buffer)
        return store_read_file(path.slot, buffer, BOOT_IMAGE_MAX) == (int)image.size &&
               boot_image_checksum(buffer, image.size) == image.checksum;

    static uint8_t chunk[BOOT_CHUNK_BYTES];
    uint32_t hash = checksum_start;
    for (unsigned offset = 0; offset < image.size;) {
        unsigned remaining = image.size - offset;
        unsigned count = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
        if (store_stream_read(path.slot, chunk, offset, count) != (int)count)
            return false;
        hash = checksum(hash, chunk, count);
        offset += count;
    }
    return hash == image.checksum;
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
    else
        finished.images[finished.confirmed ^ 1] = (struct boot_image){0};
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
    recovered.confirmed ^= 1;
    if (!publish(&recovered))
        return false;
    *state = recovered;
    return true;
}

bool boot_stage(struct boot_state *state, const struct boot_image *image)
{
    if (state->phase != BOOT_CONFIRMED)
        return false;
    state->images[state->confirmed ^ 1] = *image;
    state->phase = BOOT_PENDING;
    return publish(state);
}

#ifdef SOLIN_IMAGE_TOOL
bool boot_seed(const struct boot_image *image)
{
    struct boot_state state = {.images = {*image, {0}}, .record = 1};
    return publish(&state) && publish(&state);
}
#endif
