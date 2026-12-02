#include <stddef.h>
#include <stdint.h>
#include "block.h"
#include "store.h"

/* Two independent 4 KiB snapshots on a write-through disk. A successful
   mutation publishes the other copy, leaving the previous generation intact. */
enum { SNAPSHOT_BYTES = 4096, SECTORS = SNAPSHOT_BYTES / 512 };
struct snapshot {
    uint32_t magic, checksum;
    uint64_t generation;
    struct file files[FILE_COUNT];
    uint8_t padding[SNAPSHOT_BYTES - 16 - FILE_COUNT * sizeof(struct file)];
};
_Static_assert(sizeof(struct snapshot) == SNAPSHOT_BYTES, "disk layout");
static struct snapshot copies[2];
static unsigned active;
static bool mounted;
static bool write_failed;

static uint32_t checksum(const struct snapshot *s)
{
    const uint8_t *bytes = (const uint8_t *)s;
    uint32_t hash = 2166136261u;
    for (size_t i = offsetof(struct snapshot, generation); i < sizeof(*s); ++i)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static bool valid(const struct snapshot *s)
{
    if (s->magic != 0x314e4c53 || !s->generation || s->checksum != checksum(s))
        return false;
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (s->files[i].name[NAME_SIZE - 1] || s->files[i].text[LINE_SIZE - 1])
            return false;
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

bool store_set(unsigned slot, const char *name, const char *text)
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
    s->magic = 0x314e4c53; /* "SLN1" in little endian */
    ++s->generation;
    s->checksum = checksum(s);
    if (!block_transfer(true, next * SECTORS, s, sizeof(*s))) {
        write_failed = true;
        return false;
    }
    active = next;
    return true;
}
