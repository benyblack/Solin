#include <stddef.h>
#include <stdint.h>
#include "block.h"
#include "store.h"

/* Two independent 4 KiB snapshots on a write-through disk. A successful
   mutation publishes the other copy, leaving the previous generation intact. */
enum { SNAPSHOT_BYTES = 4096, SECTORS = SNAPSHOT_BYTES / 512 };
struct extent { uint32_t size, checksum, bank; };
struct snapshot {
    uint32_t magic, checksum;
    uint64_t generation;
    struct file files[FILE_COUNT];
    struct extent programs[FILE_COUNT];
    uint8_t padding[SNAPSHOT_BYTES - 16 - FILE_COUNT * (sizeof(struct file) + sizeof(struct extent))];
};
_Static_assert(sizeof(struct snapshot) == SNAPSHOT_BYTES, "disk layout");
static struct snapshot copies[2];
static unsigned active;
static bool mounted;
static bool write_failed;

static uint32_t hash_bytes(const uint8_t *bytes, size_t size)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static uint32_t checksum(const struct snapshot *s)
{
    size_t offset = offsetof(struct snapshot, generation);
    return hash_bytes((const uint8_t *)s + offset, sizeof(*s) - offset);
}

enum { TEXT_FORMAT = 0x314e4c53, PROGRAM_FORMAT = 0x324e4c53 };

static bool valid(const struct snapshot *s)
{
    if ((s->magic != TEXT_FORMAT && s->magic != PROGRAM_FORMAT) || !s->generation || s->checksum != checksum(s))
        return false;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (s->files[i].name[NAME_SIZE - 1] || s->files[i].text[LINE_SIZE - 1])
            return false;
        const struct extent *extent = &s->programs[i];
        if (extent->size > PROGRAM_MAX || extent->bank > 1 ||
            (extent->size && (!s->files[i].name[0] || s->magic == TEXT_FORMAT)))
            return false;
    }
    return true;
}

bool store_load(void)
{
    if (!block_init(2 * SECTORS))
        return false;
    for (unsigned i = 0; i < 2; ++i)
        if (!block_transfer(false, i * SECTORS, &copies[i], SNAPSHOT_BYTES))
            return false;
    bool first = valid(&copies[0]), second = valid(&copies[1]);
    if (first || second) {
        active = second && (!first || copies[1].generation > copies[0].generation);
    } else {
        const uint8_t *raw = (const uint8_t *)&copies;
        for (size_t i = 0; i < sizeof(copies); ++i)
            if (raw[i])
                return false;
    }
    mounted = true;
    return true;
}

static const struct file empty_files[FILE_COUNT];

const struct file *store_files(void)
{
    return mounted ? copies[active].files : empty_files;
}

static bool publish(unsigned slot, const char *name, const char *text, struct extent extent)
{
    if (!mounted || write_failed || slot >= FILE_COUNT)
        return false;
    unsigned next = active ^ 1;
    struct snapshot *s = &copies[next];
    *s = copies[active];
    struct file *f = &s->files[slot];
    *f = (struct file){0};
    for (size_t i = 0; name[i]; ++i) {
        if (i >= NAME_SIZE - 1)
            return false;
        f->name[i] = name[i];
    }
    for (size_t i = 0; text[i]; ++i) {
        if (i >= LINE_SIZE - 1)
            return false;
        f->text[i] = text[i];
    }
    s->programs[slot] = extent;
    s->magic = PROGRAM_FORMAT;
    ++s->generation;
    s->checksum = checksum(s);
    if (!block_transfer(true, next * SECTORS, s, sizeof(*s))) {
        write_failed = true;
        return false;
    }
    active = next;
    return true;
}

bool store_set(unsigned slot, const char *name, const char *text)
{
    return publish(slot, name, text, (struct extent){0});
}

unsigned store_program_size(unsigned slot)
{
    return mounted && slot < FILE_COUNT ? copies[active].programs[slot].size : 0;
}

static unsigned payload_sector(unsigned slot, unsigned bank)
{
    return 2 * SECTORS + (2 * slot + bank) * (PROGRAM_MAX / 512);
}

bool store_read_program(unsigned slot, uint8_t buffer[PROGRAM_MAX])
{
    if (!store_program_size(slot))
        return false;
    struct extent e = copies[active].programs[slot];
    return block_transfer(false, payload_sector(slot, e.bank), buffer, (e.size + 511) & ~511u) &&
           hash_bytes(buffer, e.size) == e.checksum;
}

#ifdef SOLIN_IMAGE_TOOL
bool store_install(unsigned slot, const char *name, uint8_t buffer[PROGRAM_MAX], unsigned size)
{
    if (!mounted || slot >= FILE_COUNT || !size || size > PROGRAM_MAX)
        return false;
    struct extent e = {size, hash_bytes(buffer, size), copies[active].programs[slot].bank ^ 1u};
    if (!block_transfer(true, payload_sector(slot, e.bank), buffer, (size + 511) & ~511u))
        return false;
    return publish(slot, name, "", e);
}
#endif
