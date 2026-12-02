#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "block.h"
#include "store.h"

/* Two independent directory snapshots on a write-through disk. A successful
   mutation publishes the other copy, leaving the previous generation intact. */
enum { SECTORS = SNAPSHOT_BYTES / 512 };
struct extent { uint32_t size, checksum, bank; };
/* A zero parent identifies the root, otherwise the value is slot + 1.
   Earlier formats zero-filled the area now occupied by these attributes. */
struct attributes { uint32_t modified; uint8_t parent, directory, regular_payload, reserved; };
struct snapshot {
    uint32_t magic, checksum;
    uint64_t generation;
    struct file files[FILE_COUNT];
    struct extent programs[FILE_COUNT];
    struct attributes attrs[FILE_COUNT];
    uint32_t system_release;
    uint8_t padding[SNAPSHOT_BYTES - 20 - FILE_COUNT * (sizeof(struct file) + sizeof(struct extent) + sizeof(struct attributes))];
};
_Static_assert(sizeof(struct snapshot) == SNAPSHOT_BYTES, "disk layout");
static struct snapshot copies[2];
static unsigned active;
static bool mounted;
static bool write_failed;

/* An unlinked file is absent from both namespace operations and new directory
   snapshots. Open descriptions still access its original slot until last close. */
static struct held_file {
    unsigned refs, size;
    bool unlinked, private_bank;
    struct extent extent;
    char text[LINE_SIZE];
} held[FILE_COUNT];

static uint32_t hash_extend(uint32_t hash, const uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static uint32_t hash_bytes(const uint8_t *bytes, size_t size)
{
    return hash_extend(2166136261u, bytes, size);
}

static uint32_t checksum(const struct snapshot *s)
{
    size_t offset = offsetof(struct snapshot, generation);
    return hash_bytes((const uint8_t *)s + offset, sizeof(*s) - offset);
}

enum { TEXT_FORMAT = 0x314e4c53, PROGRAM_FORMAT = 0x324e4c53, DIRECTORY_FORMAT = 0x334e4c53, LARGE_FORMAT = 0x344e4c53 };

static bool valid(const struct snapshot *s)
{
    if (s->magic != LARGE_FORMAT || !s->generation || s->checksum != checksum(s))
        return false;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (s->files[i].name[NAME_SIZE - 1] || s->files[i].text[LINE_SIZE - 1])
            return false;
        const struct attributes *attr = &s->attrs[i];
        if (attr->regular_payload > 1 || attr->directory > 1 || (attr->directory && (!s->files[i].name[0] || s->programs[i].size)))
            return false;
        unsigned parent = attr->parent;
        for (unsigned depth = 0; parent; ++depth) {
            if (depth >= FILE_COUNT || parent > FILE_COUNT || !s->attrs[parent - 1].directory)
                return false;
            parent = s->attrs[parent - 1].parent;
        }
        const struct extent *extent = &s->programs[i];
        if (extent->size > PROGRAM_MAX || extent->bank > 1 ||
            (extent->size && !s->files[i].name[0]))
            return false;
    }
    return true;
}

bool store_load(void)
{
    if (!block_init(DISK_BYTES / 512))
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

const char *store_lookup_at(unsigned directory, const char *name, bool allow_directory_suffix,
                            struct path *path)
{
    if (!*name)
        return "A path is required.";
    if (*name == '/')
        directory = ROOT_SLOT;
    *path = (struct path){.parent = directory, .slot = directory};
    /* Preserve exact spellings of old flat names, including embedded slashes. */
    if (directory == ROOT_SLOT) {
        unsigned old = child(ROOT_SLOT, name);
        if (old != NO_SLOT) {
            path->slot = old;
            memcpy(path->name, store_files()[old].name, NAME_SIZE);
            return NULL;
        }
    }
    while (*name) {
        if (*name == '/') { ++name; continue; }
        directory = path->slot;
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

const char *store_lookup(const char *name, bool allow_directory_suffix, struct path *path)
{
    return store_lookup_at(ROOT_SLOT, name, allow_directory_suffix, path);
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
    s->magic = LARGE_FORMAT;
    ++s->generation;
    s->checksum = checksum(s);
    if (!block_transfer(true, next * SECTORS, s, sizeof(*s))) {
        write_failed = true;
        return false;
    }
    active = next;
    return true;
}

static unsigned free_slot(void)
{
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (!store_files()[i].name[0] && !held[i].refs)
            return i;
    return NO_SLOT;
}

bool store_full(void)
{
    return mounted && free_slot() == NO_SLOT;
}

static unsigned target_slot(const struct path *path)
{
    return path->slot == NO_SLOT ? free_slot() : path->slot;
}

static bool put(const struct path *path, unsigned slot, const char *text, bool directory,
                struct extent extent, bool regular_payload, uint32_t now)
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
    s->attrs[slot] = (struct attributes){.modified = now, .directory = directory, .regular_payload = regular_payload,
        .parent = path->parent == ROOT_SLOT ? 0 : path->parent + 1};
    s->programs[slot] = extent;
    return publish(s);
}

bool store_put(const struct path *path, const char *text, bool directory, uint32_t now)
{
    return put(path, target_slot(path), text, directory, (struct extent){0}, false, now);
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
    if (slot >= FILE_COUNT || !store_files()[slot].name[0] || store_has_children(slot))
        return false;
    struct snapshot *s = edit();
    if (!s)
        return false;
    const struct snapshot *previous = &copies[active];
    unsigned size = store_file_size(slot);
    s->files[slot] = (struct file){0};
    s->attrs[slot] = (struct attributes){0};
    s->programs[slot] = (struct extent){0};
    if (!publish(s))
        return false;
    struct held_file *file = &held[slot];
    if (file->refs) {
        file->unlinked = true;
        file->extent = previous->programs[slot];
        memcpy(file->text, previous->files[slot].text, sizeof(file->text));
        file->size = size;
    }
    return true;
}

unsigned store_program_size(unsigned slot)
{
    return mounted && slot < FILE_COUNT && !copies[active].attrs[slot].regular_payload
        ? copies[active].programs[slot].size : 0;
}

static unsigned payload_sector(unsigned slot, unsigned bank)
{
    return 2 * SECTORS + (2 * slot + bank) * (PROGRAM_MAX / 512);
}

unsigned store_file_size(unsigned slot)
{
    if (!mounted || slot >= FILE_COUNT)
        return 0;
    const struct snapshot *s = &copies[active];
    if (s->programs[slot].size)
        return s->programs[slot].size;
    unsigned n = 0;
    while (s->files[slot].text[n])
        ++n;
    return n;
}

/* VirtIO DMA requires a physical address, sector padding and a buffer that
   stays resident on timeout. User buffers need none of those properties. */
static _Alignas(512) uint8_t transfer_page[16384];

static bool transfer_payload(bool writing, unsigned sector, uint8_t *out, const uint8_t *in,
                             unsigned size)
{
    for (unsigned offset = 0; offset < size; offset += sizeof(transfer_page)) {
        unsigned bytes = size - offset;
        if (bytes > sizeof(transfer_page))
            bytes = sizeof(transfer_page);
        unsigned padded = (bytes + 511u) & ~511u;
        if (writing) {
            memcpy(transfer_page, in + offset, bytes);
            memset(transfer_page + bytes, 0, padded - bytes);
        }
        if (!block_transfer(writing, sector + offset / 512, transfer_page, padded))
            return false;
        if (!writing)
            memcpy(out + offset, transfer_page, bytes);
    }
    return true;
}

int store_read_file(unsigned slot, void *buffer, unsigned capacity)
{
    if (!mounted || slot >= FILE_COUNT || !store_files()[slot].name[0] || store_directory(slot))
        return -1;
    unsigned size = store_file_size(slot);
    if (capacity < size)
        return -1;
    struct extent e = copies[active].programs[slot];
    if (e.size == 0) {
        if (size)
            memcpy(buffer, store_files()[slot].text, size);
    } else if (!transfer_payload(false, payload_sector(slot, e.bank), buffer, NULL, size) ||
               hash_bytes(buffer, size) != e.checksum) {
        return -1;
    }
    return (int)size;
}

bool store_read_program(unsigned slot, uint8_t buffer[PROGRAM_MAX])
{
    return store_program_size(slot) && store_read_file(slot, buffer, PROGRAM_MAX) >= 0;
}

bool store_write_file(const struct path *path, const void *buffer, unsigned size,
                      bool executable, uint32_t now)
{
    unsigned slot = target_slot(path);
    if (!mounted || write_failed || slot >= FILE_COUNT || store_directory(slot) ||
        size > PROGRAM_MAX || (executable && !size))
        return false;
    struct extent e = {size, hash_bytes(buffer, size), copies[active].programs[slot].bank ^ 1u};
    if (!transfer_payload(true, payload_sector(slot, e.bank), NULL, buffer, size)) {
        write_failed = true;
        return false;
    }
    return put(path, slot, "", false, e, !executable, now);
}

static struct extent stream_extent(unsigned slot)
{
    return held[slot].unlinked ? held[slot].extent : copies[active].programs[slot];
}

static const char *stream_text(unsigned slot)
{
    return held[slot].unlinked ? held[slot].text : store_files()[slot].text;
}

bool store_stream_hold(unsigned slot)
{
    if (!mounted || slot >= FILE_COUNT || !store_files()[slot].name[0] || store_directory(slot))
        return false;
    if (!held[slot].refs) {
        /* Verify existing data in bounded chunks before opening the first handle. */
        struct extent extent = stream_extent(slot);
        uint32_t hash = 2166136261u;
        unsigned sector = payload_sector(slot, extent.bank);
        for (unsigned offset = 0; offset < extent.size; offset += sizeof(transfer_page)) {
            unsigned bytes = extent.size - offset;
            if (bytes > sizeof(transfer_page))
                bytes = sizeof(transfer_page);
            if (!block_transfer(false, sector + offset / 512, transfer_page, (bytes + 511u) & ~511u))
                return false;
            hash = hash_extend(hash, transfer_page, bytes);
        }
        if (extent.size && hash != extent.checksum)
            return false;
    }
    ++held[slot].refs;
    return true;
}

void store_stream_drop(unsigned slot)
{
    struct held_file *file = &held[slot];
    if (--file->refs == 0)
        *file = (struct held_file){0};
}

unsigned store_stream_size(unsigned slot)
{
    return held[slot].unlinked ? held[slot].size : store_file_size(slot);
}

int store_stream_read(unsigned slot, void *buffer, unsigned offset, unsigned count)
{
    unsigned size = store_stream_size(slot);
    if (offset >= size || !count)
        return 0;
    if (count > size - offset)
        count = size - offset;

    struct extent extent = stream_extent(slot);
    if (!extent.size) {
        memcpy(buffer, stream_text(slot) + offset, count);
        return count;
    }

    unsigned sector = payload_sector(slot, extent.bank);
    for (unsigned done = 0; done < count;) {
        unsigned position = offset + done;
        unsigned skip = position % 512;
        unsigned bytes = count - done;
        if (bytes > sizeof(transfer_page) - skip)
            bytes = sizeof(transfer_page) - skip;
        unsigned padded = (skip + bytes + 511u) & ~511u;
        if (!block_transfer(false, sector + position / 512, transfer_page, padded))
            return done ? (int)done : -1;
        memcpy((uint8_t *)buffer + done, transfer_page + skip, bytes);
        done += bytes;
    }
    return count;
}

bool store_stream_write(unsigned slot, const void *buffer, unsigned offset, unsigned count,
                        uint32_t now)
{
    if (write_failed || offset > PROGRAM_MAX || count > PROGRAM_MAX - offset || !count)
        return false;

    struct held_file *file = &held[slot];
    struct extent original = stream_extent(slot);
    unsigned old_size = store_stream_size(slot);
    unsigned finish = offset + count;
    unsigned size = old_size > finish ? old_size : finish;
    /* A named write publishes the other bank. After unlink, use a private
       bank so a fallback snapshot can still reference the old payload. */
    unsigned bank = file->private_bank ? original.bank : original.bank ^ 1u;
    unsigned source = payload_sector(slot, original.bank);
    unsigned target = payload_sector(slot, bank);
    uint32_t hash = 2166136261u;

    for (unsigned pos = 0; pos < size; pos += sizeof(transfer_page)) {
        unsigned bytes = size - pos;
        if (bytes > sizeof(transfer_page))
            bytes = sizeof(transfer_page);
        unsigned old_bytes = pos < old_size ? old_size - pos : 0;
        if (old_bytes > bytes)
            old_bytes = bytes;
        if (old_bytes && (offset > pos || finish < pos + old_bytes)) {
            if (original.size) {
                if (!block_transfer(false, source + pos / 512, transfer_page, (old_bytes + 511u) & ~511u))
                    return false;
            } else {
                memcpy(transfer_page, stream_text(slot) + pos, old_bytes);
            }
        }
        unsigned padded = (bytes + 511u) & ~511u;
        memset(transfer_page + old_bytes, 0, padded - old_bytes);
        unsigned start = offset > pos ? offset : pos;
        unsigned end = finish < pos + bytes ? finish : pos + bytes;
        if (start < end)
            memcpy(transfer_page + (start - pos), (const uint8_t *)buffer + (start - offset), end - start);

        hash = hash_extend(hash, transfer_page, bytes);
        if (!block_transfer(true, target + pos / 512, transfer_page, padded)) {
            write_failed = true;
            return false;
        }
    }

    struct extent extent = {size, hash, bank};
    if (file->unlinked) {
        file->extent = extent;
        file->size = size;
        file->private_bank = true;
        return true;
    }
    struct path path = {.parent = store_parent(slot), .slot = slot};
    memcpy(path.name, store_files()[slot].name, NAME_SIZE);
    return put(&path, slot, "", false, extent, true, now);
}

#ifdef SOLIN_IMAGE_TOOL
unsigned store_system_release(void)
{
    return copies[active].system_release;
}

bool store_set_system_release(unsigned release)
{
    struct snapshot *s = edit();
    if (!s)
        return false;
    s->system_release = release;
    return publish(s);
}

/* The offline upgrader works on a fresh sparse image, preserving slot numbers
   (including directory parent IDs), generations and both payload banks. */
enum { OLD_COUNT = 16, OLD_BANK = 16384, OLD_PAGE = 4096 };
struct old_snapshot {
    uint32_t magic, checksum;
    uint64_t generation;
    struct file files[OLD_COUNT];
    struct extent extents[OLD_COUNT];
    struct attributes attrs[OLD_COUNT];
};

bool store_import_legacy(const uint8_t *old_disk, unsigned size)
{
    if (size != 2 * OLD_PAGE && size != 2 * OLD_PAGE + 2 * OLD_COUNT * OLD_BANK)
        return false;
    bool recovered = false;
    for (unsigned page = 0; page < 2; ++page) {
        const uint8_t *raw = old_disk + page * OLD_PAGE;
        struct old_snapshot old;
        memcpy(&old, raw, sizeof(old));
        if ((old.magic != TEXT_FORMAT && old.magic != PROGRAM_FORMAT && old.magic != DIRECTORY_FORMAT) ||
            old.checksum != hash_bytes(raw + 8, OLD_PAGE - 8))
            continue;
        struct snapshot *s = &copies[page];
        memset(s, 0, sizeof(*s));
        s->magic = LARGE_FORMAT;
        s->generation = old.generation;
        memcpy(s->files, old.files, sizeof(old.files));
        memcpy(s->programs, old.extents, sizeof(old.extents));
        memcpy(s->attrs, old.attrs, sizeof(old.attrs));
        bool bounds_ok = true;
        for (unsigned i = 0; i < OLD_COUNT; ++i) {
            if (s->programs[i].size > (size == 2 * OLD_PAGE ? 0u : (unsigned)OLD_BANK) ||
                s->attrs[i].parent > OLD_COUNT || s->attrs[i].regular_payload ||
                (old.magic == TEXT_FORMAT && s->programs[i].size))
                bounds_ok = false;
        }
        s->checksum = checksum(s);
        if (!bounds_ok || !valid(s))
            continue;
        if (!block_transfer(true, page * SECTORS, s, sizeof(*s)))
            return false;
        recovered = true;
    }
    if (!recovered) {
        for (unsigned i = 0; i < 2 * OLD_PAGE; ++i)
            if (old_disk[i])
                return false;
    }
    if (size > 2 * OLD_PAGE) {
        for (unsigned i = 0; i < OLD_COUNT; ++i)
            for (unsigned bank = 0; bank < 2; ++bank) {
                unsigned offset = 2 * OLD_PAGE + (2 * i + bank) * OLD_BANK;
                if (!transfer_payload(true, payload_sector(i, bank), NULL, old_disk + offset, OLD_BANK))
                    return false;
            }
    }
    return true;
}
#endif
