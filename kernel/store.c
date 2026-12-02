#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "block.h"
#include "store.h"

/* Two independent 4 KiB snapshots on a write-through disk. A successful
   mutation publishes the other copy, leaving the previous generation intact. */
enum { SNAPSHOT_BYTES = 4096, SECTORS = SNAPSHOT_BYTES / 512 };
struct extent { uint32_t size, checksum, bank; };
/* A zero parent identifies the root, otherwise the value is slot + 1.
   Earlier formats zero-filled the area now occupied by these attributes. */
struct attributes { uint32_t modified; uint8_t parent, directory, reserved[2]; };
struct snapshot {
    uint32_t magic, checksum;
    uint64_t generation;
    struct file files[FILE_COUNT];
    struct extent programs[FILE_COUNT];
    struct attributes attrs[FILE_COUNT];
    uint8_t padding[SNAPSHOT_BYTES - 16 - FILE_COUNT * (sizeof(struct file) + sizeof(struct extent) + sizeof(struct attributes))];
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

enum { TEXT_FORMAT = 0x314e4c53, PROGRAM_FORMAT = 0x324e4c53, DIRECTORY_FORMAT = 0x334e4c53 };

static bool valid(const struct snapshot *s)
{
    if ((s->magic != TEXT_FORMAT && s->magic != PROGRAM_FORMAT && s->magic != DIRECTORY_FORMAT) || !s->generation || s->checksum != checksum(s))
        return false;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (s->files[i].name[NAME_SIZE - 1] || s->files[i].text[LINE_SIZE - 1])
            return false;
        const struct attributes *attr = &s->attrs[i];
        if (attr->directory > 1 || (attr->directory && (!s->files[i].name[0] || s->programs[i].size)))
            return false;
        unsigned parent = attr->parent;
        for (unsigned depth = 0; parent; ++depth) {
            if (depth >= FILE_COUNT || parent > FILE_COUNT || !s->attrs[parent - 1].directory)
                return false;
            parent = s->attrs[parent - 1].parent;
        }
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

unsigned store_parent(unsigned slot)
{
    if (slot >= FILE_COUNT || !copies[active].attrs[slot].parent)
        return ROOT_SLOT;
    return copies[active].attrs[slot].parent - 1u;
}

bool store_directory(unsigned slot)
{
    return slot == ROOT_SLOT || (mounted && slot < FILE_COUNT && copies[active].attrs[slot].directory);
}

uint32_t store_modified(unsigned slot)
{
    return slot < FILE_COUNT ? copies[active].attrs[slot].modified : 0;
}

bool store_has_children(unsigned slot)
{
    const struct file *files = store_files();
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (files[i].name[0] && store_parent(i) == slot)
            return true;
    return false;
}

static unsigned child(unsigned parent, const char *name)
{
    const struct file *files = store_files();
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (store_parent(i) == parent && strcmp(files[i].name, name) == 0)
            return i;
    }
    return NO_SLOT;
}

const char *store_lookup(const char *name, bool allow_directory_suffix, struct path *path)
{
    if (!*name)
        return "A path is required.";
    *path = (struct path){.parent = ROOT_SLOT, .slot = ROOT_SLOT};
    /* Preserve exact spellings of old flat names, including embedded slashes. */
    unsigned old = child(ROOT_SLOT, name);
    if (old != NO_SLOT) {
        path->slot = old;
        memcpy(path->name, store_files()[old].name, NAME_SIZE);
        return NULL;
    }
    while (*name) {
        if (*name == '/') { ++name; continue; }
        unsigned directory = path->slot;
        size_t length = 0;
        while (*name && *name != '/') {
            if (length == NAME_SIZE - 1)
                return "Path component exceeds 31 characters.";
            path->name[length++] = *name++;
        }
        path->name[length] = 0;
        path->parent = directory;
        path->directory_alias = true;
        if (strcmp(path->name, ".") == 0) {
            path->slot = directory;
        } else if (strcmp(path->name, "..") == 0) {
            path->slot = store_parent(directory);
        } else {
            path->directory_alias = false;
            path->slot = child(directory, path->name);
        }
        if (*name == '/') {
            while (*name == '/') ++name;
            if (path->slot == NO_SLOT && (!allow_directory_suffix || *name))
                return "Directory not found.";
            if (path->slot != NO_SLOT && !store_directory(path->slot))
                return "Not a directory.";
        }
    }
    if (path->slot != NO_SLOT && path->slot != ROOT_SLOT) {
        path->parent = store_parent(path->slot);
        memcpy(path->name, store_files()[path->slot].name, NAME_SIZE);
    }
    return NULL;
}

static struct snapshot *edit(void)
{
    if (!mounted || write_failed)
        return NULL;
    struct snapshot *s = &copies[active ^ 1];
    *s = copies[active];
    return s;
}

static bool publish(struct snapshot *s)
{
    unsigned next = active ^ 1;
    s->magic = DIRECTORY_FORMAT;
    ++s->generation;
    s->checksum = checksum(s);
    if (!block_transfer(true, next * SECTORS, s, sizeof(*s))) {
        write_failed = true;
        return false;
    }
    active = next;
    return true;
}

bool store_full(void)
{
    return mounted && child(ROOT_SLOT, "") == NO_SLOT;
}

static unsigned target_slot(const struct path *path)
{
    return path->slot == NO_SLOT ? child(ROOT_SLOT, "") : path->slot;
}

static bool put(const struct path *path, unsigned slot, const char *text, bool directory,
                struct extent extent, uint32_t now)
{
    if (slot >= FILE_COUNT || store_directory(slot) || !store_directory(path->parent))
        return false;
    struct snapshot *s = edit();
    if (!s)
        return false;
    struct file *f = &s->files[slot];
    *f = (struct file){0};
    for (unsigned i = 0; path->name[i]; ++i)
        f->name[i] = path->name[i];
    for (unsigned i = 0; text[i]; ++i) {
        if (i >= LINE_SIZE - 1)
            return false;
        f->text[i] = text[i];
    }
    s->attrs[slot] = (struct attributes){.modified = now, .directory = directory,
        .parent = path->parent == ROOT_SLOT ? 0 : path->parent + 1};
    s->programs[slot] = extent;
    return publish(s);
}

bool store_put(const struct path *path, const char *text, bool directory, uint32_t now)
{
    return put(path, target_slot(path), text, directory, (struct extent){0}, now);
}

bool store_touch(unsigned slot, uint32_t now)
{
    struct snapshot *s = edit();
    if (!s || slot >= FILE_COUNT || !s->files[slot].name[0])
        return false;
    s->attrs[slot].modified = now;
    return publish(s);
}

bool store_remove(unsigned slot)
{
    if (slot >= FILE_COUNT || store_has_children(slot))
        return false;
    struct snapshot *s = edit();
    if (!s)
        return false;
    s->files[slot] = (struct file){0};
    s->attrs[slot] = (struct attributes){0};
    s->programs[slot] = (struct extent){0};
    return publish(s);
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
bool store_install(const struct path *path, uint8_t buffer[PROGRAM_MAX], unsigned size, uint32_t now)
{
    unsigned slot = target_slot(path);
    if (!mounted || slot >= FILE_COUNT || !size || size > PROGRAM_MAX)
        return false;
    struct extent e = {size, hash_bytes(buffer, size), copies[active].programs[slot].bank ^ 1u};
    if (!block_transfer(true, payload_sector(slot, e.bank), buffer, (size + 511) & ~511u))
        return false;
    return put(path, slot, "", false, e, now);
}
#endif
