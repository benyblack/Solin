#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "block.h"
#include "fd.h"
#include "store.h"
#include "user_abi.h"

/* Each checkpoint owns its namespace and the blocks reachable through its
   immutable file maps. Keep both checkpoints' blocks reserved until the
   write-through device completes publication of the next checkpoint. */
enum {
    SECTOR_BYTES = 512, BLOCK_BYTES = 4096,
    SNAPSHOT_SECTORS = SNAPSHOT_BYTES / SECTOR_BYTES,
    FIRST_BLOCK = 2 * SNAPSHOT_BYTES / BLOCK_BYTES,
    DISK_BLOCKS = DISK_BYTES / BLOCK_BYTES,
    FILE_BLOCKS = FILE_MAX / BLOCK_BYTES,
    BLOCK_BITMAP_BYTES = DISK_BLOCKS / 8,
    ENTRIES_PER_PAGE = 16, NAMESPACE_PAGES = FILE_COUNT / ENTRIES_PER_PAGE,
    /* A full content area must still leave room to replace two directory pages. */
    DATA_END = DISK_BLOCKS - 2 * NAMESPACE_PAGES - 2,
    HELD_COUNT = SOLIN_PROCESS_MAX * SOLIN_FD_MAX,
    STORE_FORMAT = 0x354e4c53
};

struct extent {
    uint32_t size;
    uint16_t index, reserved;
    uint32_t index_checksum;
};
/* A zero parent identifies the root, otherwise the value is slot + 1. */
struct attributes { uint32_t modified; uint16_t parent; uint8_t directory, regular_payload; };
struct page_reference { uint32_t checksum; uint16_t block, reserved; };
struct snapshot {
    uint32_t magic, checksum;
    uint64_t generation;
    uint32_t system_release;
    struct page_reference pages[NAMESPACE_PAGES];
    uint8_t padding[SNAPSHOT_BYTES - 20 - NAMESPACE_PAGES * sizeof(struct page_reference)];
};
struct namespace_page {
    struct file files[ENTRIES_PER_PAGE];
    struct extent extents[ENTRIES_PER_PAGE];
    struct attributes attrs[ENTRIES_PER_PAGE];
    uint8_t padding[BLOCK_BYTES - ENTRIES_PER_PAGE *
                    (sizeof(struct file) + sizeof(struct extent) + sizeof(struct attributes))];
};
struct namespace_state {
    struct file files[FILE_COUNT];
    struct extent extents[FILE_COUNT];
    struct attributes attrs[FILE_COUNT];
};
struct block_map {
    uint16_t blocks[FILE_BLOCKS];
    uint32_t checksums[FILE_BLOCKS];
};

_Static_assert(FILE_COUNT % ENTRIES_PER_PAGE == 0, "namespace slots");
_Static_assert(sizeof(struct namespace_page) == BLOCK_BYTES, "namespace page layout");
_Static_assert(sizeof(struct snapshot) == SNAPSHOT_BYTES, "snapshot layout");
_Static_assert(sizeof(struct block_map) <= BLOCK_BYTES &&
               sizeof(struct block_map) % SECTOR_BYTES == 0, "block map layout");
_Static_assert(DISK_BLOCKS - 1 <= UINT16_MAX && DISK_BLOCKS % 8 == 0, "block numbers");

static _Alignas(SECTOR_BYTES) struct snapshot copies[2], check_copy;
static struct namespace_state namespaces[2];
static _Alignas(SECTOR_BYTES) struct namespace_page directory_page;
static _Alignas(SECTOR_BYTES) struct block_map pending_map, source_map, check_map;
static _Alignas(SECTOR_BYTES) uint8_t transfer_page[BLOCK_BYTES];
static uint8_t ownership[2][BLOCK_BITMAP_BYTES], scratch_ownership[BLOCK_BITMAP_BYTES];
static uint8_t reserved[BLOCK_BITMAP_BYTES];
/* Keep the empty fallback in zero-filled BSS. Readers get a const pointer. */
static struct file empty_files[FILE_COUNT];
static unsigned active, next_free, next_namespace;
static bool mounted, write_failed, out_of_space;

static struct held_file {
    unsigned slot; /* Slot plus one, or zero when free. */
    struct extent extent;
    struct block_map map;
    unsigned size;
    char text[LINE_SIZE];
} held[HELD_COUNT];
static unsigned refs[FILE_COUNT];

static const uint32_t hash_start = 2166136261u;

static uint32_t hash_extend(uint32_t hash, const uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static uint32_t hash_bytes(const void *bytes, size_t size)
{
    return hash_extend(hash_start, bytes, size);
}

static uint32_t checksum(const struct snapshot *s)
{
    size_t offset = offsetof(struct snapshot, generation);
    return hash_bytes((const uint8_t *)s + offset, sizeof(*s) - offset);
}

static bool nonzero(const void *buffer, size_t size)
{
    const uint8_t *bytes = buffer;
    for (size_t i = 0; i < size; ++i)
        if (bytes[i])
            return true;
    return false;
}

static unsigned smaller(unsigned a, unsigned b)
{
    return a < b ? a : b;
}

static unsigned block_sector(unsigned block)
{
    return block * (BLOCK_BYTES / SECTOR_BYTES);
}

static bool transfer_block(bool write, unsigned block, void *buffer, unsigned bytes)
{
    return block_transfer(write, block_sector(block), buffer, bytes);
}

static bool owned(const uint8_t *bitmap, unsigned block)
{
    return bitmap[block / 8] & (1u << (block % 8));
}

static bool claim(uint8_t *bitmap, unsigned block)
{
    if (block < FIRST_BLOCK || block >= DISK_BLOCKS || owned(bitmap, block))
        return false;
    bitmap[block / 8] |= 1u << (block % 8);
    return true;
}

static bool valid_namespace(const struct namespace_state *s)
{
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        const struct file *f = &s->files[i];
        const struct attributes *a = &s->attrs[i];
        const struct extent *e = &s->extents[i];
        if (f->name[NAME_SIZE - 1] || f->text[LINE_SIZE - 1] ||
            a->directory > 1 || a->regular_payload > 1 || a->parent > FILE_COUNT ||
            e->size > (a->regular_payload ? FILE_MAX : PROGRAM_MAX))
            return false;
        if (!f->name[0]) {
            if (nonzero(f, sizeof(*f)) || nonzero(a, sizeof(*a)) || nonzero(e, sizeof(*e)))
                return false;
            continue;
        }
        if ((a->directory && (a->regular_payload || e->size)) ||
            ((a->directory || a->regular_payload || e->size) && f->text[0]))
            return false;
        if (a->parent) {
            if (strcmp(f->name, ".") == 0 || strcmp(f->name, "..") == 0)
                return false;
            for (const char *c = f->name; *c; ++c)
                if (*c == '/')
                    return false;
        }

        unsigned parent = a->parent;
        for (unsigned depth = 0; parent; ++depth) {
            if (depth >= FILE_COUNT || parent > FILE_COUNT || !s->attrs[parent - 1].directory)
                return false;
            parent = s->attrs[parent - 1].parent;
        }
        for (unsigned j = 0; j < i; ++j)
            if (a->parent == s->attrs[j].parent && strcmp(f->name, s->files[j].name) == 0)
                return false;
    }
    return true;
}

static bool map_ownership(const struct extent *e, const struct block_map *map, uint8_t *bitmap)
{
    if (e->reserved || (!e->size && e->index))
        return false;
    if (!e->index)
        return !e->index_checksum;
    if (e->index >= DATA_END || !claim(bitmap, e->index))
        return false;

    unsigned blocks = (e->size + BLOCK_BYTES - 1) / BLOCK_BYTES;
    bool allocated = false;
    for (unsigned i = 0; i < FILE_BLOCKS; ++i) {
        unsigned block = map->blocks[i];
        if (block) {
            if (i >= blocks || block >= DATA_END || !claim(bitmap, block))
                return false;
            allocated = true;
        } else if (map->checksums[i]) {
            return false;
        }
    }
    return allocated;
}

static bool read_page(const struct block_map *map, unsigned chunk)
{
    unsigned block = map->blocks[chunk];
    if (block)
        return transfer_block(false, block, transfer_page, sizeof(transfer_page)) &&
               hash_bytes(transfer_page, sizeof(transfer_page)) == map->checksums[chunk];
    memset(transfer_page, 0, sizeof(transfer_page));
    return true;
}

static bool verify_payload(struct extent e, const struct block_map *map)
{
    unsigned blocks = (e.size + BLOCK_BYTES - 1) / BLOCK_BYTES;
    for (unsigned i = 0; i < blocks; ++i)
        if (map->blocks[i] && !read_page(map, i))
            return false;
    return true;
}

static bool load_map(const struct extent *e, struct block_map *map)
{
    if (!e->index) {
        memset(map, 0, sizeof(*map));
        return true;
    }
    return e->index >= FIRST_BLOCK && e->index < DATA_END &&
           transfer_block(false, e->index, map, sizeof(*map)) &&
           e->index_checksum == hash_bytes(map, sizeof(*map));
}

static bool load_namespace_page(struct page_reference ref, struct namespace_state *ns,
                                unsigned group, uint8_t *bitmap)
{
    if (ref.reserved)
        return false;
    if (!ref.block)
        return !ref.checksum;
    if (ref.block < DATA_END || !claim(bitmap, ref.block) ||
        !transfer_block(false, ref.block, &directory_page, sizeof(directory_page)) ||
        ref.checksum != hash_bytes(&directory_page, sizeof(directory_page)))
        return false;

    bool populated = false;
    for (unsigned i = 0; i < ENTRIES_PER_PAGE; ++i)
        if (directory_page.files[i].name[0])
            populated = true;
    if (!populated || nonzero(directory_page.padding, sizeof(directory_page.padding)))
        return false;
    unsigned start = group * ENTRIES_PER_PAGE;
    memcpy(ns->files + start, directory_page.files, sizeof(directory_page.files));
    memcpy(ns->extents + start, directory_page.extents, sizeof(directory_page.extents));
    memcpy(ns->attrs + start, directory_page.attrs, sizeof(directory_page.attrs));
    return true;
}

static bool scan_snapshot(const struct snapshot *s, struct namespace_state *ns,
                          uint8_t *bitmap, bool verify_data)
{
    memset(bitmap, 0, BLOCK_BITMAP_BYTES);
    memset(ns, 0, sizeof(*ns));
    if (!nonzero(s, sizeof(*s)))
        return true;
    if (s->magic != STORE_FORMAT || !s->generation || s->checksum != checksum(s) ||
        nonzero(s->padding, sizeof(s->padding)))
        return false;
    for (unsigned group = 0; group < NAMESPACE_PAGES; ++group)
        if (!load_namespace_page(s->pages[group], ns, group, bitmap))
            return false;
    if (!valid_namespace(ns))
        return false;

    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        const struct extent *e = &ns->extents[i];
        if (!e->index && !e->index_checksum && !e->reserved)
            continue;
        if (!load_map(e, &check_map) || !map_ownership(e, &check_map, bitmap) ||
            (verify_data && !verify_payload(*e, &check_map)))
            return false;
    }
    return true;
}

bool store_load(void)
{
    mounted = false;
    if (!block_init(DISK_BYTES / SECTOR_BYTES))
        return false;

    for (unsigned i = 0; i < 2; ++i)
        if (!block_transfer(false, i * SNAPSHOT_SECTORS, &copies[i], sizeof(copies[i])))
            return false;

    unsigned latest = copies[1].generation > copies[0].generation;
    unsigned other = latest ^ 1;
    if (copies[latest].generation &&
        scan_snapshot(&copies[latest], &namespaces[latest], ownership[latest], false)) {
        active = latest;
        if (!scan_snapshot(&copies[other], &namespaces[other], ownership[other], false))
            memset(ownership[other], 0, sizeof(ownership[other]));
    } else if (copies[other].generation &&
               scan_snapshot(&copies[other], &namespaces[other], ownership[other], false)) {
        active = other;
        memset(ownership[latest], 0, sizeof(ownership[latest]));
    } else {
        if (nonzero(copies, sizeof(copies)))
            return false;
        active = 0;
        memset(&namespaces[active], 0, sizeof(namespaces[active]));
        memset(ownership, 0, sizeof(ownership));
    }
    write_failed = false;
    out_of_space = false;
    memset(held, 0, sizeof(held));
    memset(refs, 0, sizeof(refs));
    mounted = true;
    return true;
}

bool store_check(void)
{
    return mounted && block_transfer(false, active * SNAPSHOT_SECTORS, &check_copy, sizeof(check_copy)) &&
           check_copy.generation == copies[active].generation &&
           check_copy.checksum == copies[active].checksum &&
           scan_snapshot(&check_copy, &namespaces[active ^ 1], scratch_ownership, true);
}

unsigned store_allocated_blocks(void)
{
    unsigned count = 0;
    for (unsigned i = FIRST_BLOCK; mounted && i < DISK_BLOCKS; ++i)
        if (owned(ownership[active], i))
            ++count;
    return count;
}

const struct file *store_files(void)
{
    return mounted ? namespaces[active].files : empty_files;
}

unsigned store_parent(unsigned slot)
{
    if (!mounted || slot >= FILE_COUNT || !namespaces[active].attrs[slot].parent)
        return ROOT_SLOT;
    return namespaces[active].attrs[slot].parent - 1u;
}

bool store_directory(unsigned slot)
{
    return slot == ROOT_SLOT || (mounted && slot < FILE_COUNT && namespaces[active].attrs[slot].directory);
}

uint32_t store_modified(unsigned slot)
{
    return slot < FILE_COUNT ? namespaces[active].attrs[slot].modified : 0;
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
        if (files[i].name[0] && store_parent(i) == parent && strcmp(files[i].name, name) == 0)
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

static void begin_allocation(void)
{
    for (unsigned i = 0; i < sizeof(reserved); ++i)
        reserved[i] = ownership[0][i] | ownership[1][i];
    for (unsigned slot = 0; slot < HELD_COUNT; ++slot) {
        const struct held_file *file = &held[slot];
        if (!file->slot)
            continue;
        unsigned blocks = (file->extent.size + BLOCK_BYTES - 1) / BLOCK_BYTES;
        for (unsigned i = 0; i < blocks; ++i) {
            unsigned block = file->map.blocks[i];
            reserved[block / 8] |= 1u << (block % 8);
        }
    }
    next_free = FIRST_BLOCK;
    next_namespace = DATA_END;
}

static struct namespace_state *edit(void)
{
    if (!mounted || write_failed || copies[active].generation == UINT64_MAX)
        return NULL;
    unsigned next = active ^ 1;
    copies[next] = copies[active];
    namespaces[next] = namespaces[active];
    begin_allocation();
    return &namespaces[next];
}

static unsigned allocate_block(unsigned *cursor, unsigned end)
{
    while (*cursor < end && owned(reserved, *cursor))
        ++*cursor;
    if (*cursor < end)
        return (*cursor)++;
    out_of_space = true;
    return 0;
}

static bool write_block(unsigned block, void *data, unsigned bytes)
{
    if (!block)
        return false;
    if (!transfer_block(true, block, data, bytes)) {
        write_failed = true;
        return false;
    }
    return true;
}

static bool stage_page(unsigned chunk)
{
    if (!nonzero(transfer_page, sizeof(transfer_page))) {
        pending_map.blocks[chunk] = 0;
        pending_map.checksums[chunk] = 0;
        return true;
    }
    unsigned block = allocate_block(&next_free, DATA_END);
    if (!write_block(block, transfer_page, sizeof(transfer_page)))
        return false;
    pending_map.blocks[chunk] = block;
    pending_map.checksums[chunk] = hash_bytes(transfer_page, sizeof(transfer_page));
    return true;
}

static bool save_map(struct extent *e)
{
    unsigned blocks = (e->size + BLOCK_BYTES - 1) / BLOCK_BYTES;
    for (unsigned i = 0; i < blocks; ++i) {
        if (!pending_map.blocks[i])
            continue;
        e->index = allocate_block(&next_free, DATA_END);
        e->index_checksum = hash_bytes(&pending_map, sizeof(pending_map));
        return write_block(e->index, &pending_map, sizeof(pending_map));
    }
    return true;
}

static void release_block(uint8_t *bitmap, unsigned block)
{
    bitmap[block / 8] &= ~(1u << (block % 8));
}

static bool stage_group(const struct namespace_state *ns, unsigned group)
{
    struct page_reference *ref = &copies[active ^ 1].pages[group];
    if (ref->block)
        release_block(scratch_ownership, ref->block);
    *ref = (struct page_reference){0};

    unsigned start = group * ENTRIES_PER_PAGE;
    bool populated = false;
    for (unsigned i = start; i < start + ENTRIES_PER_PAGE; ++i)
        if (ns->files[i].name[0])
            populated = true;
    if (!populated)
        return true;

    memcpy(directory_page.files, ns->files + start, sizeof(directory_page.files));
    memcpy(directory_page.extents, ns->extents + start, sizeof(directory_page.extents));
    memcpy(directory_page.attrs, ns->attrs + start, sizeof(directory_page.attrs));
    memset(directory_page.padding, 0, sizeof(directory_page.padding));

    ref->block = allocate_block(&next_namespace, DISK_BLOCKS);
    ref->checksum = hash_bytes(&directory_page, sizeof(directory_page));
    return claim(scratch_ownership, ref->block) &&
           write_block(ref->block, &directory_page, sizeof(directory_page));
}

static bool update_extent_ownership(const struct namespace_state *ns, unsigned slot)
{
    const struct extent *old = &namespaces[active].extents[slot];
    const struct extent *replacement = &ns->extents[slot];
    if (old->index == replacement->index)
        return true;

    if (old->index) {
        if (!load_map(old, &check_map))
            return false;
        release_block(scratch_ownership, old->index);
        unsigned blocks = (old->size + BLOCK_BYTES - 1) / BLOCK_BYTES;
        for (unsigned i = 0; i < blocks; ++i)
            if (check_map.blocks[i])
                release_block(scratch_ownership, check_map.blocks[i]);
    }
    return load_map(replacement, &check_map) &&
           map_ownership(replacement, &check_map, scratch_ownership);
}

static bool commit(void)
{
    unsigned next = active ^ 1;
    struct snapshot *s = &copies[next];
    s->magic = STORE_FORMAT;
    ++s->generation;
    s->checksum = checksum(s);
    if (!block_transfer(true, next * SNAPSHOT_SECTORS, s, sizeof(*s))) {
        write_failed = true;
        return false;
    }
    memcpy(ownership[next], scratch_ownership, sizeof(scratch_ownership));
    active = next;
    return true;
}

static bool publish_slots(const struct namespace_state *ns, const unsigned slots[], unsigned count)
{
    bool changed[NAMESPACE_PAGES] = {0};
    memcpy(scratch_ownership, ownership[active], sizeof(scratch_ownership));
    for (unsigned i = 0; i < count; ++i) {
        unsigned slot = slots[i];
        if (slot < FILE_COUNT) {
            if (!update_extent_ownership(ns, slot))
                return false;
            changed[slot / ENTRIES_PER_PAGE] = true;
        }
    }
    for (unsigned i = 0; i < NAMESPACE_PAGES; ++i)
        if (changed[i] && !stage_group(ns, i))
            return false;
    return commit();
}

static bool publish(const struct namespace_state *ns, unsigned first, unsigned second)
{
    unsigned slots[] = {first, second};
    return publish_slots(ns, slots, 2);
}

static bool reclaim_for_write(void)
{
    unsigned older = active ^ 1;
    for (unsigned block = FIRST_BLOCK; block < DISK_BLOCKS; ++block) {
        if (owned(ownership[older], block) && !owned(ownership[active], block)) {
            /* The active checkpoint already records the new allocation. Publish it
               through both roots before using blocks named by the older one. */
            out_of_space = false;
            struct namespace_state *ns = edit();
            return ns && publish(ns, NO_SLOT, NO_SLOT);
        }
    }
    return false;
}

static unsigned free_slot_in(const struct namespace_state *ns)
{
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (!ns->files[i].name[0] && !refs[i])
            return i;
    return NO_SLOT;
}

static unsigned free_slot(void)
{
    return free_slot_in(&namespaces[active]);
}

bool store_full(void)
{
    return mounted && free_slot() == NO_SLOT;
}

bool store_out_of_space(void)
{
    return out_of_space;
}

static bool valid_target(const struct path *path)
{
    return mounted && !path->directory_alias && path->name[0] && !path->name[NAME_SIZE - 1] &&
           store_directory(path->parent) && child(path->parent, path->name) == path->slot;
}

static unsigned target_slot(const struct path *path)
{
    if (path->slot != NO_SLOT)
        return path->slot;
    unsigned slot = free_slot();
    out_of_space = slot == NO_SLOT;
    return slot;
}

static bool set_entry(struct namespace_state *ns, unsigned parent, const char *name, unsigned slot,
                      const char *text, bool directory, struct extent extent,
                      bool regular_payload, uint32_t now)
{
    size_t length = strlen(text);
    if (length >= LINE_SIZE || (directory && length))
        return false;
    struct file *f = &ns->files[slot];
    *f = (struct file){0};
    memcpy(f->name, name, strlen(name));
    memcpy(f->text, text, length);
    ns->attrs[slot] = (struct attributes){.modified = now, .directory = directory,
        .regular_payload = regular_payload, .parent = parent == ROOT_SLOT ? 0 : parent + 1};
    ns->extents[slot] = extent;
    return true;
}

static bool put(struct namespace_state *ns, const struct path *path, unsigned slot,
                const char *text, bool directory, struct extent extent,
                bool regular_payload, uint32_t now)
{
    return set_entry(ns, path->parent, path->name, slot, text, directory, extent,
                     regular_payload, now) && publish(ns, slot, NO_SLOT);
}

bool store_put(const struct path *path, const char *text, bool directory, uint32_t now)
{
    out_of_space = false;
    unsigned slot = target_slot(path);
    if (!valid_target(path) || slot >= FILE_COUNT || store_directory(slot))
        return false;
    struct namespace_state *ns = edit();
    return ns && put(ns, path, slot, text, directory, (struct extent){0}, false, now);
}

bool store_touch(unsigned slot, uint32_t now)
{
    out_of_space = false;
    if (slot >= FILE_COUNT || !store_files()[slot].name[0])
        return false;
    struct namespace_state *ns = edit();
    if (!ns)
        return false;
    ns->attrs[slot].modified = now;
    return publish(ns, slot, NO_SLOT);
}

static void clear_entry(struct namespace_state *ns, unsigned slot)
{
    ns->files[slot] = (struct file){0};
    ns->attrs[slot] = (struct attributes){0};
    ns->extents[slot] = (struct extent){0};
}

static struct held_file *held_for(unsigned slot)
{
    if (refs[slot])
        for (unsigned i = 0; i < HELD_COUNT; ++i)
            if (held[i].slot == slot + 1)
                return &held[i];
    return NULL;
}

static bool stage_unlink(unsigned slot)
{
    if (!refs[slot])
        return true;

    for (unsigned i = 0; i < HELD_COUNT; ++i) {
        struct held_file *file = &held[i];
        if (file->slot)
            continue;
        file->extent = namespaces[active].extents[slot];
        if (!load_map(&file->extent, &check_map))
            return false;
        file->map = check_map;
        memcpy(file->text, store_files()[slot].text, sizeof(file->text));
        file->size = store_file_size(slot);
        file->slot = slot + 1;
        return true;
    }
    return false;
}

static void cancel_unlink(unsigned slot)
{
    struct held_file *file = held_for(slot);
    if (file)
        file->slot = 0;
}

bool store_remove(unsigned slot)
{
    out_of_space = false;
    if (slot >= FILE_COUNT || !store_files()[slot].name[0] || store_has_children(slot))
        return false;
    struct namespace_state *ns = edit();
    if (!ns || !stage_unlink(slot))
        return false;
    clear_entry(ns, slot);
    if (publish(ns, slot, NO_SLOT))
        return true;
    cancel_unlink(slot);
    return false;
}

bool store_rename(const struct path *source, const struct path *destination)
{
    out_of_space = false;
    unsigned from = source->slot, to = destination->slot;
    if (from >= FILE_COUNT || !valid_target(source) || !valid_target(destination))
        return false;
    if (from == to)
        return true;
    if (to < FILE_COUNT &&
        (store_directory(from) != store_directory(to) || store_has_children(to)))
        return false;
    for (unsigned parent = destination->parent; parent != ROOT_SLOT; parent = store_parent(parent))
        if (parent == from)
            return false;

    struct namespace_state *ns = edit();
    if (!ns)
        return false;
    if (to < FILE_COUNT) {
        if (!stage_unlink(to))
            return false;
        clear_entry(ns, to);
    }
    memset(ns->files[from].name, 0, NAME_SIZE);
    memcpy(ns->files[from].name, destination->name, strlen(destination->name));
    ns->attrs[from].parent = destination->parent == ROOT_SLOT ? 0 : destination->parent + 1;
    if (publish(ns, from, to))
        return true;
    if (to < FILE_COUNT)
        cancel_unlink(to);
    return false;
}

bool store_exchange_children(unsigned live, unsigned saved, unsigned next, unsigned marker,
                             char selection, const char *const names[], unsigned count)
{
    out_of_space = false;
    struct namespace_state *ns = edit();
    if (!ns)
        return false;
    bool changed[NAMESPACE_PAGES] = {0};
    for (unsigned i = 0; i < count; ++i) {
        unsigned old = child(live, names[i]);
        unsigned replacement = child(next, names[i]);
        if (child(saved, names[i]) != NO_SLOT)
            return false;
        if (old != NO_SLOT) {
            ns->attrs[old].parent = saved + 1;
            changed[old / ENTRIES_PER_PAGE] = true;
        }
        if (replacement != NO_SLOT) {
            ns->attrs[replacement].parent = live + 1;
            changed[replacement / ENTRIES_PER_PAGE] = true;
        }
    }
    ns->files[marker].text[0] = selection;
    changed[marker / ENTRIES_PER_PAGE] = true;
    memcpy(scratch_ownership, ownership[active], sizeof(scratch_ownership));
    for (unsigned i = 0; i < NAMESPACE_PAGES; ++i)
        if (changed[i] && !stage_group(ns, i))
            return false;
    return commit();
}

unsigned store_program_size(unsigned slot)
{
    return mounted && slot < FILE_COUNT && !namespaces[active].attrs[slot].regular_payload
        ? namespaces[active].extents[slot].size : 0;
}

unsigned store_file_size(unsigned slot)
{
    if (!mounted || slot >= FILE_COUNT)
        return 0;
    unsigned size = namespaces[active].extents[slot].size;
    return size ? size : strlen(store_files()[slot].text);
}

static int read_payload(const struct block_map *map, void *buffer, unsigned offset, unsigned count)
{
    for (unsigned done = 0; done < count;) {
        unsigned position = offset + done;
        unsigned skip = position % BLOCK_BYTES;
        unsigned bytes = smaller(count - done, BLOCK_BYTES - skip);
        if (!read_page(map, position / BLOCK_BYTES))
            return done ? (int)done : -1;
        memcpy((uint8_t *)buffer + done, transfer_page + skip, bytes);
        done += bytes;
    }
    return count;
}

int store_read_file(unsigned slot, void *buffer, unsigned capacity)
{
    if (!mounted || slot >= FILE_COUNT || !store_files()[slot].name[0] || store_directory(slot))
        return -1;
    unsigned size = store_file_size(slot);
    if (capacity < size)
        return -1;
    const struct extent *e = &namespaces[active].extents[slot];
    if (e->size)
        return load_map(e, &source_map) && read_payload(&source_map, buffer, 0, size) == (int)size
            ? (int)size : -1;
    if (size)
        memcpy(buffer, store_files()[slot].text, size);
    return size;
}

bool store_read_program(unsigned slot, uint8_t buffer[PROGRAM_MAX])
{
    return store_program_size(slot) && store_read_file(slot, buffer, PROGRAM_MAX) >= 0;
}

static bool stage_payload(struct extent *e, const uint8_t *buffer)
{
    pending_map = (struct block_map){0};
    for (unsigned pos = 0; pos < e->size; pos += BLOCK_BYTES) {
        unsigned bytes = smaller(e->size - pos, BLOCK_BYTES);
        memcpy(transfer_page, buffer + pos, bytes);
        memset(transfer_page + bytes, 0, BLOCK_BYTES - bytes);
        if (!stage_page(pos / BLOCK_BYTES))
            return false;
    }
    return save_map(e);
}

static const char package_marker[] = ".solin-packages";
static const char package_db_version[] = "1";
static const char *const package_directories[] = {"var", "lib", "pkg"};

_Static_assert(SOLIN_PKG_LIST_LIMIT == FILE_COUNT / 2, "package list bound");

static bool package_db_recognized(unsigned directory)
{
    unsigned marker = store_directory(directory) ? child(directory, package_marker) : NO_SLOT;
    return marker != NO_SLOT && !store_directory(marker) &&
           !namespaces[active].extents[marker].size &&
           !strcmp(store_files()[marker].text, package_db_version);
}

static unsigned package_db(void)
{
    unsigned directory = ROOT_SLOT;
    for (unsigned i = 0; i < sizeof(package_directories) / sizeof(*package_directories); ++i) {
        directory = child(directory, package_directories[i]);
        if (!store_directory(directory))
            return NO_SLOT;
    }
    return package_db_recognized(directory) ? directory : NO_SLOT;
}

/* A legacy disk can contain a flat absolute path that takes priority over
   the equivalent directory entry during pathname resolution. */
static bool package_bin_alias(const char *name)
{
    char path[5 + NAME_SIZE] = "/bin/";
    memcpy(path + 5, name, strlen(name) + 1);
    return child(ROOT_SLOT, path) != NO_SLOT;
}

static void package_record_text(char text[LINE_SIZE], const char *version,
                                const struct extent *extent)
{
    static const char digits[] = "0123456789abcdef";
    unsigned length = strlen(version);
    memcpy(text, version, length);
    text[length++] = ' ';
    uint32_t checksum = extent->index_checksum;
    for (unsigned i = 0; i < 8; ++i) {
        text[length + 7 - i] = digits[checksum & 15];
        checksum >>= 4;
    }
    text[length + 8] = '\0';
}

/* Binding a record to its immutable file map also detects changes made
   after booting a kernel old enough to lack package path protection. */
static bool package_record(unsigned record, unsigned executable, char *version)
{
    if (record >= FILE_COUNT || !store_program_size(executable) ||
        store_directory(record) || namespaces[active].extents[record].size)
        return false;
    const char *text = store_files()[record].text;
    unsigned length = 0;
    while (length < SOLIN_PKG_VERSION_SIZE && text[length] && text[length] != ' ')
        ++length;
    if (!length || length == SOLIN_PKG_VERSION_SIZE || text[length] != ' ')
        return false;
    char value[SOLIN_PKG_VERSION_SIZE] = {0};
    char expected[LINE_SIZE];
    memcpy(value, text, length);
    package_record_text(expected, value, &namespaces[active].extents[executable]);
    if (strcmp(text, expected))
        return false;
    if (version)
        memcpy(version, value, sizeof(value));
    return true;
}

bool store_package_protected(const struct path *path)
{
    unsigned database = package_db();
    if (database == NO_SLOT)
        return false;
    for (unsigned directory = database; directory != ROOT_SLOT; directory = store_parent(directory))
        if (path->slot == directory)
            return true;
    for (unsigned parent = path->parent; parent < FILE_COUNT; parent = store_parent(parent))
        if (parent == database)
            return true;

    unsigned bin = child(ROOT_SLOT, "bin");
    if (path->slot == bin && bin != NO_SLOT) {
        for (unsigned i = 0; i < FILE_COUNT; ++i)
            if (store_parent(i) == database && strcmp(store_files()[i].name, package_marker))
                return true;
    }
    if (path->parent == bin && path->slot < FILE_COUNT)
        return package_record(child(database, path->name), path->slot, NULL);
    return false;
}

struct package_edit {
    struct namespace_state *state;
    /* bin, var, lib, pkg, marker, old executable, new executable, record */
    unsigned slots[8];
    unsigned count;
};

static unsigned package_entry(struct package_edit *edit, unsigned parent, const char *name,
                              unsigned slot, const char *text, bool directory,
                              struct extent extent, uint32_t now)
{
    if (slot == NO_SLOT)
        slot = free_slot_in(edit->state);
    if (slot == NO_SLOT ||
        !set_entry(edit->state, parent, name, slot, text, directory, extent, false, now))
        return NO_SLOT;
    edit->slots[edit->count++] = slot;
    return slot;
}

static long package_directory(struct package_edit *edit, unsigned parent, const char *name,
                              uint32_t now, unsigned *slot)
{
    *slot = child(parent, name);
    if (*slot != NO_SLOT)
        return store_directory(*slot) ? 0 : SOLIN_FILE_EXISTS;
    *slot = package_entry(edit, parent, name, NO_SLOT, "", true, (struct extent){0}, now);
    return *slot == NO_SLOT ? SOLIN_FILE_FULL : 0;
}

static long install_package(const struct solin_pkg_info *info, const void *elf, unsigned size,
                            uint32_t now)
{
    if (child(ROOT_SLOT, "/bin") != NO_SLOT || child(ROOT_SLOT, "/var") != NO_SLOT ||
        child(ROOT_SLOT, "/var/lib") != NO_SLOT || child(ROOT_SLOT, "/var/lib/pkg") != NO_SLOT)
        return SOLIN_FILE_EXISTS;

    struct package_edit edit_set = {.state = edit()};
    if (!edit_set.state)
        return SOLIN_FILE_IO;

    unsigned bin;
    long result = package_directory(&edit_set, ROOT_SLOT, "bin", now, &bin);
    if (result < 0)
        return result;

    unsigned database = ROOT_SLOT;
    for (unsigned i = 0; i < sizeof(package_directories) / sizeof(*package_directories); ++i) {
        result = package_directory(&edit_set, database, package_directories[i], now, &database);
        if (result < 0)
            return result;
    }
    if (store_directory(database)) {
        if (!package_db_recognized(database))
            return SOLIN_FILE_EXISTS;
    } else if (package_entry(&edit_set, database, package_marker, NO_SLOT, package_db_version,
                             false, (struct extent){0}, now) == NO_SLOT) {
        return SOLIN_FILE_FULL;
    }

    unsigned record = child(database, info->name);
    unsigned previous = child(bin, info->name);
    if (package_bin_alias(info->name) ||
        (previous != NO_SLOT && !package_record(record, previous, NULL)))
        return SOLIN_FILE_EXISTS;
    if (record != NO_SLOT && previous == NO_SLOT)
        return SOLIN_FILE_IO;

    bool unlink = previous != NO_SLOT && refs[previous];
    unsigned slot = unlink ? NO_SLOT : previous;
    struct extent extent = {.size = size};
    if (!stage_payload(&extent, elf))
        return out_of_space ? SOLIN_FILE_FULL : SOLIN_FILE_IO;

    char text[LINE_SIZE];
    package_record_text(text, info->version, &extent);
    if (package_entry(&edit_set, bin, info->name, slot, "", false, extent, now) == NO_SLOT ||
        package_entry(&edit_set, database, info->name, record, text, false,
                      (struct extent){0}, now) == NO_SLOT)
        return SOLIN_FILE_FULL;

    if (unlink) {
        if (!stage_unlink(previous))
            return SOLIN_FILE_IO;
        clear_entry(edit_set.state, previous);
        edit_set.slots[edit_set.count++] = previous;
    }
    if (publish_slots(edit_set.state, edit_set.slots, edit_set.count))
        return 0;
    if (unlink)
        cancel_unlink(previous);
    return out_of_space ? SOLIN_FILE_FULL : SOLIN_FILE_IO;
}

long store_package_install(const struct solin_pkg_info *info, const void *elf, unsigned size,
                           uint32_t now)
{
    out_of_space = false;
    long result = install_package(info, elf, size, now);
    if (result == SOLIN_FILE_FULL && out_of_space && reclaim_for_write())
        result = install_package(info, elf, size, now);
    return result;
}

long store_package_remove(const char *name)
{
    out_of_space = false;
    unsigned database = package_db();
    unsigned record = child(database, name);
    if (record == NO_SLOT)
        return SOLIN_FILE_MISSING;
    unsigned executable = child(child(ROOT_SLOT, "bin"), name);
    if (package_bin_alias(name) ||
        (executable != NO_SLOT && !package_record(record, executable, NULL)))
        return SOLIN_FILE_EXISTS;
    if (executable == NO_SLOT)
        return SOLIN_FILE_IO;

    struct namespace_state *ns = edit();
    if (!ns || !stage_unlink(executable))
        return SOLIN_FILE_IO;
    if (!stage_unlink(record)) {
        cancel_unlink(executable);
        return SOLIN_FILE_IO;
    }
    clear_entry(ns, executable);
    clear_entry(ns, record);
    if (publish(ns, executable, record))
        return 0;
    cancel_unlink(executable);
    cancel_unlink(record);
    return out_of_space ? SOLIN_FILE_FULL : SOLIN_FILE_IO;
}

long store_package_list(struct solin_pkg_info *records, unsigned capacity)
{
    unsigned database = package_db();
    if (database == NO_SLOT)
        return 0;
    unsigned bin = child(ROOT_SLOT, "bin");
    unsigned count = 0;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (store_parent(i) != database)
            continue;
        const char *name = store_files()[i].name;
        if (!strcmp(name, package_marker))
            continue;
        if (count == capacity)
            return SOLIN_FILE_BUFFER_SMALL;
        if (package_bin_alias(name) || !package_record(i, child(bin, name), records[count].version))
            return SOLIN_FILE_IO;
        memcpy(records[count].name, name, NAME_SIZE);
        ++count;
    }
    return count;
}

static bool write_file(const struct path *path, unsigned slot, const void *buffer,
                       unsigned size, bool executable, uint32_t now)
{
    struct namespace_state *ns = edit();
    struct extent extent = {.size = size};
    return ns && stage_payload(&extent, buffer) &&
           put(ns, path, slot, "", false, extent, !executable, now);
}

bool store_write_file(const struct path *path, const void *buffer, unsigned size,
                      bool executable, uint32_t now)
{
    out_of_space = false;
    unsigned slot = target_slot(path);
    if (!valid_target(path) || write_failed || slot >= FILE_COUNT || store_directory(slot) ||
        size > (executable ? PROGRAM_MAX : FILE_MAX) || (executable && !size))
        return false;
    if (write_file(path, slot, buffer, size, executable, now))
        return true;
    return out_of_space && reclaim_for_write() && write_file(path, slot, buffer, size, executable, now);
}

static bool copy_file(unsigned source, const struct path *destination, unsigned slot,
                      uint32_t now, bool executable, uint32_t *checksum)
{
    const struct extent *old = &namespaces[active].extents[source];
    struct extent extent = {.size = store_file_size(source)};
    struct namespace_state *ns = edit();
    if (!ns || !load_map(old, &source_map))
        return false;
    pending_map = (struct block_map){0};
    uint32_t hash = hash_start;
    for (unsigned pos = 0; pos < extent.size; pos += BLOCK_BYTES) {
        unsigned chunk = pos / BLOCK_BYTES;
        if (!read_page(&source_map, chunk))
            return false;
        unsigned bytes = smaller(extent.size - pos, BLOCK_BYTES);
        if (!old->size)
            memcpy(transfer_page, store_files()[source].text, bytes);
        memset(transfer_page + bytes, 0, BLOCK_BYTES - bytes);
        hash = hash_extend(hash, transfer_page, bytes);
        if (!stage_page(chunk))
            return false;
    }
    if (!save_map(&extent) || !put(ns, destination, slot, "", false, extent, !executable, now))
        return false;
    *checksum = hash;
    return true;
}

bool store_copy_file(unsigned source, const struct path *destination, uint32_t now,
                     bool executable, uint32_t *checksum)
{
    out_of_space = false;
    unsigned slot = target_slot(destination);
    if (!valid_target(destination) || write_failed || slot >= FILE_COUNT || store_directory(slot) ||
        source >= FILE_COUNT || !store_files()[source].name[0] || store_directory(source) ||
        (executable && !store_program_size(source)))
        return false;
    if (copy_file(source, destination, slot, now, executable, checksum))
        return true;
    return out_of_space && reclaim_for_write() &&
           copy_file(source, destination, slot, now, executable, checksum);
}

bool store_stream_hold(unsigned slot)
{
    if (!mounted || slot >= FILE_COUNT || !store_files()[slot].name[0] || store_directory(slot))
        return false;
    const struct extent *e = &namespaces[active].extents[slot];
    if (!refs[slot] && (!load_map(e, &source_map) || !verify_payload(*e, &source_map)))
        return false;
    ++refs[slot];
    return true;
}

void store_stream_drop(unsigned slot)
{
    if (refs[slot] == 1)
        cancel_unlink(slot);
    --refs[slot];
}

unsigned store_stream_size(unsigned slot)
{
    struct held_file *file = held_for(slot);
    return file ? file->size : store_file_size(slot);
}

int store_stream_read(unsigned slot, void *buffer, unsigned offset, unsigned count)
{
    struct held_file *file = held_for(slot);
    unsigned size = file ? file->size : store_file_size(slot);
    if (offset >= size || !count)
        return 0;
    count = smaller(count, size - offset);

    const struct extent *e = file ? &file->extent : &namespaces[active].extents[slot];
    if (!e->size) {
        const char *text = file ? file->text : store_files()[slot].text;
        memcpy(buffer, text + offset, count);
        return count;
    }
    if (file)
        return read_payload(&file->map, buffer, offset, count);
    return load_map(e, &source_map) ? read_payload(&source_map, buffer, offset, count) : -1;
}

static bool stage_stream_pages(const struct block_map *map, const char *text, const uint8_t *buffer,
                               unsigned offset, unsigned end)
{
    pending_map = *map;
    unsigned first = offset / BLOCK_BYTES;
    bool inline_text = text && *text;
    if (inline_text) {
        /* Inline text becomes the first data block, even for an append into a hole. */
        memset(transfer_page, 0, sizeof(transfer_page));
        memcpy(transfer_page, text, strlen(text));
        if (first && !stage_page(0))
            return false;
    }

    for (unsigned chunk = first; chunk <= (end - 1) / BLOCK_BYTES; ++chunk) {
        unsigned pos = chunk * BLOCK_BYTES;
        unsigned start = offset > pos ? offset - pos : 0;
        unsigned finish = smaller(end - pos, BLOCK_BYTES);
        if ((!inline_text || chunk) && (start || finish < BLOCK_BYTES) && !read_page(map, chunk))
            return false;
        memcpy(transfer_page + start, buffer + (pos + start - offset), finish - start);
        if (!stage_page(chunk))
            return false;
    }
    return true;
}

static bool write_stream(unsigned slot, const void *buffer, unsigned offset, unsigned count,
                         uint32_t now)
{
    struct held_file *file = held_for(slot);
    unsigned size = file ? file->size : store_file_size(slot);
    unsigned end = offset + count;
    struct extent extent = {.size = size > end ? size : end};
    if (file) {
        begin_allocation();
        if (!stage_stream_pages(&file->map, file->extent.size ? NULL : file->text, buffer, offset, end))
            return false;
        file->extent = extent;
        file->map = pending_map;
        file->size = extent.size;
        return true;
    }

    struct namespace_state *ns = edit();
    const struct extent *old = &namespaces[active].extents[slot];
    if (!ns || !load_map(old, &source_map) ||
        !stage_stream_pages(&source_map, old->size ? NULL : store_files()[slot].text, buffer, offset, end) ||
        !save_map(&extent))
        return false;
    struct path path = {.parent = store_parent(slot), .slot = slot};
    memcpy(path.name, store_files()[slot].name, NAME_SIZE);
    return put(ns, &path, slot, "", false, extent, true, now);
}

bool store_stream_write(unsigned slot, const void *buffer, unsigned offset, unsigned count,
                        uint32_t now)
{
    out_of_space = false;
    if (write_failed || offset > FILE_MAX || count > FILE_MAX - offset || !count)
        return false;
    if (write_stream(slot, buffer, offset, count, now))
        return true;
    return out_of_space && reclaim_for_write() && write_stream(slot, buffer, offset, count, now);
}

#ifdef SOLIN_IMAGE_TOOL
unsigned store_system_release(void)
{
    return copies[active].system_release;
}

bool store_set_system_release(unsigned release)
{
    out_of_space = false;
    struct namespace_state *ns = edit();
    if (!ns)
        return false;
    copies[active ^ 1].system_release = release;
    return publish(ns, NO_SLOT, NO_SLOT);
}

enum {
    TEXT_FORMAT = 0x314e4c53, PROGRAM_FORMAT = 0x324e4c53,
    DIRECTORY_FORMAT = 0x334e4c53, LARGE_FORMAT = 0x344e4c53,
    OLD_COUNT = 16, OLD_BANK = 16384, OLD_PAGE = 4096,
    LARGE_COUNT = 64, LARGE_BANK = PROGRAM_MAX, LARGE_PAGE = 16384
};
struct legacy_extent { uint32_t size, checksum, bank; };
struct legacy_attrs { uint32_t modified; uint8_t parent, directory, regular_payload, reserved; };
struct legacy_snapshot {
    uint32_t magic, checksum;
    uint64_t generation;
};
struct legacy_image {
    unsigned page_bytes, count, bank_bytes;
    const uint8_t *disk;
};
struct legacy_version {
    struct namespace_state ns;
    unsigned system_release;
    uint64_t generation;
    const uint8_t *payloads[LARGE_COUNT];
};

static bool read_legacy(const struct legacy_image *image, unsigned page, struct legacy_version *out)
{
    const uint8_t *raw = image->disk + page * image->page_bytes;
    struct legacy_snapshot header;
    memcpy(&header, raw, sizeof(header));
    bool large = image->count == LARGE_COUNT;
    if ((large ? header.magic != LARGE_FORMAT :
         header.magic != TEXT_FORMAT && header.magic != PROGRAM_FORMAT &&
         header.magic != DIRECTORY_FORMAT) || !header.generation ||
        header.checksum != hash_bytes(raw + 8, image->page_bytes - 8))
        return false;

    struct namespace_state *s = &out->ns;
    out->generation = header.generation;
    raw += sizeof(header);
    memcpy(s->files, raw, image->count * sizeof(*s->files));
    raw += image->count * sizeof(*s->files);
    const uint8_t *attrs = raw + image->count * sizeof(struct legacy_extent);
    for (unsigned i = 0; i < image->count; ++i) {
        struct legacy_attrs a;
        struct legacy_extent e;
        memcpy(&a, attrs + i * sizeof(a), sizeof(a));
        memcpy(&e, raw + i * sizeof(e), sizeof(e));
        if (a.parent > image->count || a.reserved || (!large && a.regular_payload) ||
            e.bank > 1 || e.size > image->bank_bytes || (header.magic == TEXT_FORMAT && e.size))
            return false;
        s->attrs[i] = (struct attributes){a.modified, a.parent, a.directory, a.regular_payload};
        s->extents[i].size = e.size;
        if (e.size) {
            const uint8_t *payload = image->disk + 2 * image->page_bytes +
                                     (2 * i + e.bank) * image->bank_bytes;
            if (hash_bytes(payload, e.size) != e.checksum)
                return false;
            out->payloads[i] = payload;
        }
    }
    if (large)
        memcpy(&out->system_release, attrs + image->count * sizeof(struct legacy_attrs),
               sizeof(out->system_release));
    return valid_namespace(s);
}

static bool publish_legacy(struct legacy_version *old)
{
    struct namespace_state *ns = edit();
    if (!ns)
        return false;
    *ns = old->ns;
    struct snapshot *s = &copies[active ^ 1];
    memset(s, 0, sizeof(*s));
    s->generation = old->generation - 1;
    s->system_release = old->system_release;
    memset(scratch_ownership, 0, sizeof(scratch_ownership));
    for (unsigned i = 0; i < LARGE_COUNT; ++i) {
        if (!ns->extents[i].size)
            continue;
        if (!stage_payload(&ns->extents[i], old->payloads[i]) ||
            !map_ownership(&ns->extents[i], &pending_map, scratch_ownership))
            return false;
    }
    for (unsigned group = 0; group < NAMESPACE_PAGES; ++group)
        if (!stage_group(ns, group))
            return false;
    return commit();
}

bool store_import_legacy(const uint8_t *old_disk, unsigned size)
{
    struct legacy_image image = {.disk = old_disk};
    switch (size) {
    case 2 * OLD_PAGE:
        image = (struct legacy_image){OLD_PAGE, OLD_COUNT, 0, old_disk};
        break;
    case 2 * OLD_PAGE + 2 * OLD_COUNT * OLD_BANK:
        image = (struct legacy_image){OLD_PAGE, OLD_COUNT, OLD_BANK, old_disk};
        break;
    case 2 * LARGE_PAGE + 2 * LARGE_COUNT * LARGE_BANK:
        image = (struct legacy_image){LARGE_PAGE, LARGE_COUNT, LARGE_BANK, old_disk};
        break;
    default:
        return false;
    }
    if (!mounted || copies[active].generation)
        return false;

    struct legacy_version versions[2] = {0};
    bool valid[2] = {read_legacy(&image, 0, &versions[0]), read_legacy(&image, 1, &versions[1])};
    if (!valid[0] && !valid[1])
        return !nonzero(old_disk, 2 * image.page_bytes) &&
               store_set_system_release(0) && store_set_system_release(0);

    unsigned latest = valid[1] && (!valid[0] || versions[1].generation >
                                                    versions[0].generation);
    unsigned earlier = latest ^ 1;
    return (!valid[earlier] || publish_legacy(&versions[earlier])) && publish_legacy(&versions[latest]);
}
#endif
