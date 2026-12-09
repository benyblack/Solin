#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "block.h"
#include "fd.h"
#include "package_sha256.h"
#include "solin.h"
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
    LEAF_BLOCKS = 512, MAP_GROUPS = FILE_BLOCKS / LEAF_BLOCKS,
    BLOCK_BITMAP_BYTES = DISK_BLOCKS / 8,
    ENTRIES_PER_PAGE = 16, NAMESPACE_PAGES = FILE_COUNT / ENTRIES_PER_PAGE,
    /* A full content area must still leave room to replace two directory pages. */
    DATA_END = DISK_BLOCKS - 2 * NAMESPACE_PAGES - 2,
    HELD_COUNT = SOLIN_ADDRESS_SPACE_MAX * SOLIN_FD_MAX,
    STORE_FORMAT = 0x354e4c53,
    DISK_NAME_SIZE = 32
};

struct extent {
    uint32_t size;
    uint16_t index, reserved;
    uint32_t index_checksum;
};
/* A zero parent identifies the root, otherwise the value is slot + 1. */
struct attributes { uint32_t modified; uint16_t parent; uint8_t directory, regular_payload; };
/* Legacy readers ignore bytes after the inline text terminator. Keep the
   extension there so older kernels can mount and preserve these checkpoints. */
struct entry_extension {
    uint32_t magic, nanoseconds, uid, gid;
    int32_t modified_high;
    uint16_t mode, symlink;
};
enum {
    ENTRY_EXTENSION_MAGIC = 0x314d4c53,
    ENTRY_EXTENSION_OFFSET = LINE_SIZE - 1 - sizeof(struct entry_extension),
    SOCKET_MARKER = 0x31534c53,
    SOCKET_MARKER_OFFSET = ENTRY_EXTENSION_OFFSET - sizeof(uint32_t),
};
struct page_reference { uint32_t checksum; uint16_t block, reserved; };
struct snapshot {
    uint32_t magic, checksum;
    uint64_t generation;
    uint32_t system_release;
    struct page_reference pages[NAMESPACE_PAGES];
    uint8_t padding[SNAPSHOT_BYTES - 20 - NAMESPACE_PAGES * sizeof(struct page_reference)];
};
struct disk_file { char name[DISK_NAME_SIZE], text[LINE_SIZE]; };
struct namespace_page {
    struct disk_file files[ENTRIES_PER_PAGE];
    struct extent extents[ENTRIES_PER_PAGE];
    struct attributes attrs[ENTRIES_PER_PAGE];
    uint32_t names_checksum;
    uint8_t padding[BLOCK_BYTES - ENTRIES_PER_PAGE *
                    (sizeof(struct disk_file) + sizeof(struct extent) + sizeof(struct attributes)) -
                    sizeof(uint32_t)];
};
/* Long names keep their first 32 bytes in the original slot. An optional
   block, referenced by the namespace page's previously unused field, holds
   their remaining bytes. Short-name pages retain their original encoding. */
struct namespace_names {
    char suffix[ENTRIES_PER_PAGE][NAME_SIZE - DISK_NAME_SIZE];
    uint8_t padding[BLOCK_BYTES - ENTRIES_PER_PAGE * (NAME_SIZE - DISK_NAME_SIZE)];
};
struct namespace_state {
    struct file files[FILE_COUNT];
    struct extent extents[FILE_COUNT];
    struct attributes attrs[FILE_COUNT];
};
/* Files up to 2 MiB retain the original one-leaf disk format. Larger
   extents use one checksummed directory of immutable map leaves. */
struct map_leaf {
    uint16_t blocks[LEAF_BLOCKS];
    uint32_t checksums[LEAF_BLOCKS];
};
struct map_root {
    struct page_reference groups[MAP_GROUPS];
    uint8_t padding[SECTOR_BYTES - MAP_GROUPS * sizeof(struct page_reference)];
};
struct block_map {
    uint16_t leaves[MAP_GROUPS];
    uint16_t blocks[FILE_BLOCKS];
    uint32_t checksums[FILE_BLOCKS];
};

_Static_assert(FILE_COUNT % ENTRIES_PER_PAGE == 0, "namespace slots");
_Static_assert(sizeof(struct namespace_page) == BLOCK_BYTES, "namespace page layout");
_Static_assert(sizeof(struct namespace_names) == BLOCK_BYTES, "namespace name layout");
_Static_assert(sizeof(struct snapshot) == SNAPSHOT_BYTES, "snapshot layout");
_Static_assert(sizeof(struct map_leaf) == 3072 && sizeof(struct map_root) == SECTOR_BYTES &&
               LEAF_BLOCKS * MAP_GROUPS == FILE_BLOCKS, "block map layout");
_Static_assert(DISK_BLOCKS - 1 <= UINT16_MAX && DISK_BLOCKS % 8 == 0, "block numbers");

static _Alignas(SECTOR_BYTES) struct snapshot copies[2], check_copy;
static struct namespace_state namespaces[2];
static _Alignas(SECTOR_BYTES) struct namespace_page directory_page;
static _Alignas(SECTOR_BYTES) struct namespace_names directory_names;
static _Alignas(SECTOR_BYTES) struct block_map pending_map, source_map, check_map;
static _Alignas(SECTOR_BYTES) struct map_leaf leaf_io;
static _Alignas(SECTOR_BYTES) struct map_root root_io;
static _Alignas(SECTOR_BYTES) uint8_t transfer_page[BLOCK_BYTES];
enum { READ_BATCH_PAGES = 32 };
static _Alignas(SECTOR_BYTES) uint8_t read_batch[READ_BATCH_PAGES * BLOCK_BYTES];
static uint8_t ownership[2][BLOCK_BITMAP_BYTES], scratch_ownership[BLOCK_BITMAP_BYTES];
static uint8_t reserved[BLOCK_BITMAP_BYTES];
/* Keep the empty fallback in zero-filled BSS. Readers get a const pointer. */
static struct file empty_files[FILE_COUNT];
static unsigned active, next_free, next_namespace;
static bool mounted, write_failed, out_of_space;
static bool trial_recovery_failed;

static struct held_file {
    unsigned slot; /* Slot plus one, or zero when free. */
    struct extent extent;
    uint8_t pinned[BLOCK_BITMAP_BYTES];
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

static struct entry_extension entry_extension(const struct file *file)
{
    struct entry_extension extension = {0};
    if (strlen(file->text) < ENTRY_EXTENSION_OFFSET) {
        memcpy(&extension, file->text + ENTRY_EXTENSION_OFFSET, sizeof(extension));
        if (extension.magic != ENTRY_EXTENSION_MAGIC)
            extension = (struct entry_extension){0};
    }
    return extension;
}

static void set_metadata(struct namespace_state *ns, unsigned slot,
                         const struct store_metadata *metadata)
{
    uint64_t modified = metadata->modified;
    struct entry_extension extension = {
        .magic = ENTRY_EXTENSION_MAGIC, .mode = metadata->mode,
        .symlink = metadata->symlink, .nanoseconds = metadata->nanoseconds,
        .uid = metadata->uid, .gid = metadata->gid,
        .modified_high = (int32_t)(modified >> 32),
    };
    ns->attrs[slot].modified = modified;
    memcpy(ns->files[slot].text + ENTRY_EXTENSION_OFFSET, &extension, sizeof(extension));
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
        struct entry_extension extension = entry_extension(f);
        if (extension.mode > STORE_DEFAULT_MODE || extension.nanoseconds >= 1000000000 ||
            extension.symlink > 1 || (extension.symlink &&
            (!a->regular_payload || !e->size || e->size >= SOLIN_PATH_MAX)))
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

    for (unsigned group = 0; group < MAP_GROUPS; ++group)
        if (map->leaves[group] && !claim(bitmap, map->leaves[group]))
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

static int read_payload(const struct block_map *map, void *buffer, unsigned offset, unsigned count)
{
    /* A null destination validates blocks without copying their contents. */
    uint8_t *output = buffer;
    for (unsigned done = 0; done < count;) {
        unsigned position = offset + done;
        unsigned chunk = position / BLOCK_BYTES;
        unsigned skip = position % BLOCK_BYTES;
        unsigned first = map->blocks[chunk], pages = 1;
        if (!skip && first) {
            unsigned limit = smaller((count - done) / BLOCK_BYTES, READ_BATCH_PAGES);
            while (pages < limit && map->blocks[chunk + pages] == first + pages)
                ++pages;
        }
        /* This guest-owned buffer is safe for DMA even when output is virtual.
           Verify each block before returning its bytes, as for a single page. */
        if (pages > 1 && transfer_block(false, first, read_batch, pages * BLOCK_BYTES)) {
            for (unsigned i = 0; i < pages; ++i) {
                const uint8_t *page = read_batch + i * BLOCK_BYTES;
                if (hash_bytes(page, BLOCK_BYTES) != map->checksums[chunk + i])
                    return done ? (int)done : -1;
                if (output)
                    memcpy(output + done, page, BLOCK_BYTES);
                done += BLOCK_BYTES;
            }
            continue;
        }
        unsigned bytes = smaller(count - done, BLOCK_BYTES - skip);
        if ((first || output) && !read_page(map, chunk))
            return done ? (int)done : -1;
        if (output)
            memcpy(output + done, transfer_page + skip, bytes);
        done += bytes;
    }
    return count;
}

static bool verify_payload(struct extent e, const struct block_map *map)
{
    return read_payload(map, NULL, 0, e.size) == (int)e.size;
}

static bool read_index(unsigned block, uint32_t checksum, void *data, size_t bytes)
{
    return block >= FIRST_BLOCK && block < DATA_END &&
           transfer_block(false, block, data, bytes) && hash_bytes(data, bytes) == checksum;
}

static bool load_map(const struct extent *e, struct block_map *map)
{
    memset(map, 0, sizeof(*map));
    if (e->size > FILE_MAX)
        return false;
    if (!e->index)
        return !e->index_checksum;
    bool indirect = e->size > LEAF_BLOCKS * BLOCK_BYTES;
    if (indirect && (!read_index(e->index, e->index_checksum, &root_io, sizeof(root_io)) ||
                     nonzero(root_io.padding, sizeof(root_io.padding))))
        return false;
    for (unsigned g = 0; g < (indirect ? MAP_GROUPS : 1); ++g) {
        unsigned block = e->index;
        uint32_t checksum = e->index_checksum;
        if (indirect) {
            struct page_reference ref = root_io.groups[g];
            if (ref.reserved || (!ref.block && ref.checksum))
                return false;
            if (!ref.block)
                continue;
            if (g * LEAF_BLOCKS * BLOCK_BYTES >= e->size)
                return false;
            map->leaves[g] = block = ref.block;
            checksum = ref.checksum;
        }
        if (!read_index(block, checksum, &leaf_io, sizeof(leaf_io)))
            return false;
        memcpy(map->blocks + g * LEAF_BLOCKS, leaf_io.blocks, sizeof(leaf_io.blocks));
        memcpy(map->checksums + g * LEAF_BLOCKS, leaf_io.checksums, sizeof(leaf_io.checksums));
    }
    return true;
}

static bool load_namespace_page(struct page_reference ref, struct namespace_state *ns,
                                unsigned group, uint8_t *bitmap)
{
    if (!ref.block)
        return !ref.checksum && !ref.reserved;
    if (ref.block < DATA_END || !claim(bitmap, ref.block) ||
        !transfer_block(false, ref.block, &directory_page, sizeof(directory_page)) ||
        ref.checksum != hash_bytes(&directory_page, sizeof(directory_page)) ||
        nonzero(directory_page.padding, sizeof(directory_page.padding)))
        return false;
    if (ref.reserved) {
        if (!claim(bitmap, ref.reserved) ||
            !read_index(ref.reserved, directory_page.names_checksum, &directory_names,
                        sizeof(directory_names)) ||
            nonzero(directory_names.padding, sizeof(directory_names.padding)))
            return false;
    } else if (directory_page.names_checksum) {
        return false;
    }

    unsigned start = group * ENTRIES_PER_PAGE;
    bool populated = false, extended = false;
    for (unsigned i = 0; i < ENTRIES_PER_PAGE; ++i) {
        const struct disk_file *disk_file = &directory_page.files[i];
        struct file *file = &ns->files[start + i];
        if (disk_file->name[0])
            populated = true;
        memcpy(file->name, disk_file->name, sizeof(disk_file->name));
        memcpy(file->text, disk_file->text, sizeof(disk_file->text));
        if (disk_file->name[DISK_NAME_SIZE - 1]) {
            if (!ref.reserved || !disk_file->name[0] ||
                strlen(file->name) != DISK_NAME_SIZE)
                return false;
            memcpy(file->name + DISK_NAME_SIZE, directory_names.suffix[i],
                   sizeof(directory_names.suffix[i]));
            if (file->name[NAME_SIZE - 1])
                return false;
            size_t end = strlen(file->name) + 1;
            if (nonzero(file->name + end, sizeof(file->name) - end))
                return false;
            extended = true;
        } else if (ref.reserved &&
                   nonzero(directory_names.suffix[i], sizeof(directory_names.suffix[i]))) {
            return false;
        }
    }
    memcpy(ns->extents + start, directory_page.extents, sizeof(directory_page.extents));
    memcpy(ns->attrs + start, directory_page.attrs, sizeof(directory_page.attrs));
    return populated && extended == !!ref.reserved;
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
    trial_recovery_failed = false;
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

struct store_metadata store_metadata(unsigned slot)
{
    struct store_metadata metadata = {.mode = STORE_DEFAULT_MODE};
    if (slot < FILE_COUNT) {
        struct entry_extension extension = entry_extension(&store_files()[slot]);
        uint64_t high = (uint32_t)extension.modified_high;
        metadata.modified = (int64_t)((high << 32) | store_modified(slot));
        metadata.nanoseconds = extension.nanoseconds;
        metadata.uid = extension.uid;
        metadata.gid = extension.gid;
        metadata.symlink = extension.symlink;
        if (extension.magic)
            metadata.mode = extension.mode;
    }
    return metadata;
}

unsigned store_permissions(unsigned slot, struct store_metadata metadata)
{
    if (metadata.mode != STORE_DEFAULT_MODE)
        return metadata.mode;
    return store_directory(slot) || store_executable(slot) ? 0755 : 0644;
}

bool store_symlink(unsigned slot)
{
    return slot < FILE_COUNT && entry_extension(&store_files()[slot]).symlink;
}

bool store_socket(unsigned slot)
{
    /* A socket uses an empty inline entry. Older readers see an empty file
       and can still load checkpoints containing the socket. */
    if (slot >= FILE_COUNT || store_directory(slot) ||
        namespaces[active].attrs[slot].regular_payload || namespaces[active].extents[slot].size)
        return false;
    const struct file *file = &store_files()[slot];
    if (!file->name[0] || file->text[0] || !entry_extension(file).magic)
        return false;
    uint32_t marker;
    memcpy(&marker, file->text + SOCKET_MARKER_OFFSET, sizeof(marker));
    return marker == SOCKET_MARKER;
}

bool store_explicit_mode(unsigned slot)
{
    return store_metadata(slot).mode != STORE_DEFAULT_MODE;
}

int store_readlink(unsigned slot, char *target, unsigned capacity)
{
    if (!store_symlink(slot))
        return -1;
    return store_read_file_range(slot, target, 0, smaller(capacity, store_file_size(slot)));
}

bool store_has_children(unsigned slot)
{
    const struct file *files = store_files();
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (files[i].name[0] && store_parent(i) == slot)
            return true;
    return false;
}

static unsigned namespace_child(const struct namespace_state *ns, unsigned parent, const char *name)
{
    if (parent > ROOT_SLOT || !name[0])
        return NO_SLOT;
    unsigned encoded = parent == ROOT_SLOT ? 0 : parent + 1;
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (ns->attrs[i].parent == encoded && !strcmp(ns->files[i].name, name))
            return i;
    return NO_SLOT;
}

static unsigned child(unsigned parent, const char *name)
{
    return mounted ? namespace_child(&namespaces[active], parent, name) : NO_SLOT;
}

const char *store_walk_at_checked(unsigned directory, const char *name, bool allow_directory_suffix,
                                  bool follow, struct path *path, const char **suffix,
                                  bool (*search)(unsigned, bool), bool effective)
{
    *suffix = NULL;
    if (!*name)
        return "A path is required.";
    if (*name == '/')
        directory = ROOT_SLOT;
    *path = (struct path){.parent = directory, .slot = directory};
    /* Preserve exact spellings of old flat names, including embedded slashes. */
    if (directory == ROOT_SLOT && !search) {
        unsigned old = child(ROOT_SLOT, name);
        if (old != NO_SLOT) {
            path->slot = old;
            memcpy(path->name, store_files()[old].name, NAME_SIZE);
            if (follow && store_symlink(old))
                *suffix = name + strlen(name);
            return NULL;
        }
    }
    while (*name) {
        if (*name == '/') { ++name; continue; }
        directory = path->slot;
        if (search && !search(directory, effective))
            return STORE_SEARCH_DENIED;
        size_t length = 0;
        while (*name && *name != '/') {
            if (length == NAME_SIZE - 1)
                return STORE_NAME_TOO_LONG;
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
        if ((*name || follow) && store_symlink(path->slot)) {
            *suffix = name;
            return NULL;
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

const char *store_walk_at(unsigned directory, const char *name, bool allow_directory_suffix,
                          bool follow, struct path *path, const char **suffix)
{
    return store_walk_at_checked(directory, name, allow_directory_suffix, follow, path,
                                 suffix, NULL, true);
}

static const char *resolve_at(unsigned directory, const char *name, bool allow_directory_suffix,
                              bool follow, struct path *path)
{
    char link_path[SOLIN_PATH_MAX], target[SOLIN_PATH_MAX];
    for (unsigned links = 0; ; ++links) {
        const char *suffix;
        const char *error = store_walk_at(directory, name, allow_directory_suffix, follow, path,
                                          &suffix);
        if (error || !suffix)
            return error;
        if (!follow) {
            const char *next = suffix;
            while (*next == '/')
                ++next;
            if (!*next)
                return "Not a directory.";
        }
        if (links == 40)
            return "Too many symbolic links.";
        int length = store_readlink(path->slot, target, sizeof(target));
        if (length <= 0)
            return "Cannot read symbolic link.";
        size_t tail = strlen(suffix) + 1;
        if ((size_t)length + tail > sizeof(target))
            return "Path exceeds the filesystem limit.";
        memcpy(target + length, suffix, tail);
        memcpy(link_path, target, length + tail);
        directory = path->parent;
        name = link_path;
    }
}

const char *store_lookup_at(unsigned directory, const char *name, bool allow_directory_suffix,
                            struct path *path)
{
    return resolve_at(directory, name, allow_directory_suffix, false, path);
}

const char *store_follow_at(unsigned directory, const char *name, bool allow_directory_suffix,
                            struct path *path)
{
    return resolve_at(directory, name, allow_directory_suffix, true, path);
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
        for (unsigned i = 0; i < sizeof(reserved); ++i)
            reserved[i] |= file->pinned[i];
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
    bool indirect = e->size > LEAF_BLOCKS * BLOCK_BYTES;
    memset(&root_io, 0, sizeof(root_io));
    memset(pending_map.leaves, 0, sizeof(pending_map.leaves));
    for (unsigned g = 0; g * LEAF_BLOCKS * BLOCK_BYTES < e->size; ++g) {
        unsigned first = g * LEAF_BLOCKS;
        if (!nonzero(pending_map.blocks + first, sizeof(leaf_io.blocks)))
            continue;
        memcpy(leaf_io.blocks, pending_map.blocks + first, sizeof(leaf_io.blocks));
        memcpy(leaf_io.checksums, pending_map.checksums + first, sizeof(leaf_io.checksums));
        unsigned block = allocate_block(&next_free, DATA_END);
        uint32_t checksum = hash_bytes(&leaf_io, sizeof(leaf_io));
        if (!write_block(block, &leaf_io, sizeof(leaf_io)))
            return false;
        if (!indirect) {
            e->index = block;
            e->index_checksum = checksum;
            return true;
        }
        pending_map.leaves[g] = block;
        root_io.groups[g] = (struct page_reference){.block = block, .checksum = checksum};
    }
    if (nonzero(root_io.groups, sizeof(root_io.groups))) {
        e->index = allocate_block(&next_free, DATA_END);
        e->index_checksum = hash_bytes(&root_io, sizeof(root_io));
        return write_block(e->index, &root_io, sizeof(root_io));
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
    unsigned previous_names = ref->reserved;
    if (ref->block)
        release_block(scratch_ownership, ref->block);
    *ref = (struct page_reference){0};

    unsigned start = group * ENTRIES_PER_PAGE;
    bool populated = false;
    for (unsigned i = start; i < start + ENTRIES_PER_PAGE; ++i)
        if (ns->files[i].name[0])
            populated = true;
    if (!populated) {
        if (previous_names)
            release_block(scratch_ownership, previous_names);
        return true;
    }

    bool extended = false, reuse_names = previous_names != 0;
    memset(&directory_names, 0, sizeof(directory_names));
    for (unsigned i = 0; i < ENTRIES_PER_PAGE; ++i) {
        const struct file *file = &ns->files[start + i];
        struct disk_file *disk_file = &directory_page.files[i];
        memcpy(disk_file->name, file->name, sizeof(disk_file->name));
        memcpy(disk_file->text, file->text, sizeof(disk_file->text));
        if (disk_file->name[DISK_NAME_SIZE - 1]) {
            memcpy(directory_names.suffix[i], file->name + DISK_NAME_SIZE,
                   sizeof(directory_names.suffix[i]));
            extended = true;
        }
        const char *old_name = namespaces[active].files[start + i].name;
        if (strcmp(directory_names.suffix[i], old_name + DISK_NAME_SIZE))
            reuse_names = false;
    }
    memcpy(directory_page.extents, ns->extents + start, sizeof(directory_page.extents));
    memcpy(directory_page.attrs, ns->attrs + start, sizeof(directory_page.attrs));
    memset(directory_page.padding, 0, sizeof(directory_page.padding));
    directory_page.names_checksum = 0;
    if (previous_names && (!extended || !reuse_names))
        release_block(scratch_ownership, previous_names);
    if (extended) {
        ref->reserved = previous_names;
        if (!reuse_names) {
            ref->reserved = allocate_block(&next_free, DATA_END);
            if (!claim(scratch_ownership, ref->reserved) ||
                !write_block(ref->reserved, &directory_names, sizeof(directory_names)))
                return false;
        }
        directory_page.names_checksum = hash_bytes(&directory_names, sizeof(directory_names));
    }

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
        for (unsigned g = 0; g < MAP_GROUPS; ++g)
            if (check_map.leaves[g])
                release_block(scratch_ownership, check_map.leaves[g]);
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
    if (entry_extension(&ns->files[slot]).magic) {
        struct store_metadata metadata = store_metadata(slot);
        metadata.modified = now;
        metadata.nanoseconds = 0;
        set_metadata(ns, slot, &metadata);
    }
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
    if (!refs[slot] || store_directory(slot))
        return true;

    for (unsigned i = 0; i < HELD_COUNT; ++i) {
        struct held_file *file = &held[i];
        if (file->slot)
            continue;
        file->extent = namespaces[active].extents[slot];
        if (!load_map(&file->extent, &check_map))
            return false;
        memset(file->pinned, 0, sizeof(file->pinned));
        if (!map_ownership(&file->extent, &check_map, file->pinned))
            return false;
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

static bool write_metadata(struct namespace_state *ns, unsigned slot,
                           const struct store_metadata *metadata);

static bool rename_entry(const struct path *source, const struct path *destination,
                         bool preserve_permissions)
{
    out_of_space = false;
    unsigned from = source->slot, to = destination->slot;
    if (from >= FILE_COUNT || !valid_target(source) || !valid_target(destination))
        return false;
    if (preserve_permissions &&
        (to >= FILE_COUNT || store_directory(from) || store_symlink(from) || store_symlink(to)))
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
    if (preserve_permissions) {
        struct store_metadata existing = store_metadata(to);
        struct store_metadata replacement = store_metadata(from);
        replacement.mode = store_permissions(to, existing);
        replacement.uid = existing.uid;
        replacement.gid = existing.gid;
        if (!write_metadata(ns, from, &replacement))
            return false;
    }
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

bool store_rename(const struct path *source, const struct path *destination)
{
    return rename_entry(source, destination, false);
}

bool store_replace_file(const struct path *source, const struct path *destination)
{
    return rename_entry(source, destination, true);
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

int store_read_file_range(unsigned slot, void *buffer, unsigned offset, unsigned count)
{
    if (!mounted || slot >= FILE_COUNT || !store_files()[slot].name[0] || store_directory(slot))
        return -1;
    unsigned size = store_file_size(slot);
    if (offset > size || count > size - offset)
        return -1;
    if (!count)
        return 0;
    const struct extent *e = &namespaces[active].extents[slot];
    if (e->size)
        return load_map(e, &source_map) ? read_payload(&source_map, buffer, offset, count) : -1;
    memcpy(buffer, store_files()[slot].text + offset, count);
    return count;
}

int store_read_file(unsigned slot, void *buffer, unsigned capacity)
{
    unsigned size = store_file_size(slot);
    return capacity >= size && store_read_file_range(slot, buffer, 0, size) == (int)size
        ? (int)size : -1;
}

/* Large Linux images fit ordinary file extents on all disk revisions.
   This header check supplies the directory mode. Exec validates every segment. */
bool store_executable(unsigned slot)
{
    if (store_symlink(slot) || store_socket(slot))
        return false;
    struct store_metadata metadata = store_metadata(slot);
    if (metadata.mode != STORE_DEFAULT_MODE)
        return (metadata.mode & 0111) != 0;
    if (store_program_size(slot))
        return true;
    unsigned char header[20];
    if (store_file_size(slot) <= PROGRAM_MAX ||
        store_read_file_range(slot, header, 0, sizeof(header)) != sizeof(header))
        return false;
    return header[0] == 127 && header[1] == 'E' && header[2] == 'L' && header[3] == 'F' &&
           header[4] == 2 && header[5] == 1 && header[6] == 1 &&
           (header[16] == 2 || header[16] == 3) && !header[17] &&
           header[18] == 183 && !header[19];
}

bool store_file_sha256(unsigned slot, unsigned char digest[PKG_DIGEST_SIZE])
{
    if (!mounted || slot >= FILE_COUNT || !store_files()[slot].name[0] || store_directory(slot))
        return false;
    const struct extent *extent = &namespaces[active].extents[slot];
    struct pkg_sha256_state hash;
    pkg_sha256_begin(&hash);
    if (extent->size) {
        if (!load_map(extent, &source_map))
            return false;
        for (unsigned pos = 0; pos < extent->size; pos += BLOCK_BYTES) {
            if (!read_page(&source_map, pos / BLOCK_BYTES))
                return false;
            pkg_sha256_update(&hash, transfer_page, smaller(BLOCK_BYTES, extent->size - pos));
        }
    } else {
        const char *text = store_files()[slot].text;
        pkg_sha256_update(&hash, text, strlen(text));
    }
    pkg_sha256_end(&hash, digest);
    return true;
}

bool store_read_program(unsigned slot, uint8_t buffer[PROGRAM_MAX])
{
    return store_program_size(slot) && store_read_file(slot, buffer, PROGRAM_MAX) >= 0;
}

static bool stage_payload(struct extent *e, const uint8_t *buffer)
{
    memset(&pending_map, 0, sizeof(pending_map));
    for (unsigned pos = 0; pos < e->size; pos += BLOCK_BYTES) {
        unsigned bytes = smaller(e->size - pos, BLOCK_BYTES);
        memcpy(transfer_page, buffer + pos, bytes);
        memset(transfer_page + bytes, 0, BLOCK_BYTES - bytes);
        if (!stage_page(pos / BLOCK_BYTES))
            return false;
    }
    return save_map(e);
}

bool store_create_symlink(const struct path *path, const char *target, uint32_t now,
                          uint32_t uid, uint32_t gid)
{
    unsigned size = strlen(target);
    out_of_space = false;
    if (!valid_target(path) || path->slot != NO_SLOT || !size || size >= SOLIN_PATH_MAX)
        return false;
    unsigned slot = target_slot(path);
    struct namespace_state *ns = slot < FILE_COUNT ? edit() : NULL;
    struct extent extent = {.size = size};
    if (!ns || !stage_payload(&extent, (const uint8_t *)target) ||
        !set_entry(ns, path->parent, path->name, slot, "", false, extent, true, now))
        return false;
    const struct store_metadata metadata = {
        .mode = 0777, .modified = now, .uid = uid, .gid = gid, .symlink = true,
    };
    set_metadata(ns, slot, &metadata);
    return publish(ns, slot, NO_SLOT);
}

bool store_create_directory(const struct path *path, unsigned mode, uint32_t now,
                            uint32_t uid, uint32_t gid)
{
    out_of_space = false;
    if (!valid_target(path) || path->slot != NO_SLOT)
        return false;
    unsigned slot = target_slot(path);
    struct namespace_state *ns = slot < FILE_COUNT ? edit() : NULL;
    if (!ns || !set_entry(ns, path->parent, path->name, slot, "", true,
                         (struct extent){0}, false, now))
        return false;
    const struct store_metadata metadata = {.mode = mode, .modified = now, .uid = uid, .gid = gid};
    set_metadata(ns, slot, &metadata);
    return publish(ns, slot, NO_SLOT);
}

unsigned store_create_socket(const struct path *path, unsigned mode, uint32_t now,
                             uint32_t uid, uint32_t gid)
{
    out_of_space = false;
    if (!valid_target(path) || path->slot != NO_SLOT)
        return NO_SLOT;
    unsigned slot = target_slot(path);
    struct namespace_state *ns = slot < FILE_COUNT ? edit() : NULL;
    if (!ns || !set_entry(ns, path->parent, path->name, slot, "", false,
                         (struct extent){0}, false, now))
        return NO_SLOT;
    const struct store_metadata metadata = {.mode = mode, .modified = now, .uid = uid, .gid = gid};
    set_metadata(ns, slot, &metadata);
    uint32_t marker = SOCKET_MARKER;
    memcpy(ns->files[slot].text + SOCKET_MARKER_OFFSET, &marker, sizeof(marker));
    return publish(ns, slot, NO_SLOT) ? slot : NO_SLOT;
}

static bool write_metadata(struct namespace_state *ns, unsigned slot,
                           const struct store_metadata *metadata)
{
    unsigned length = strlen(ns->files[slot].text);
    if (length >= ENTRY_EXTENSION_OFFSET) {
        struct extent extent = {.size = length};
        if (!stage_payload(&extent, (const uint8_t *)ns->files[slot].text))
            return false;
        ns->extents[slot] = extent;
        ns->attrs[slot].regular_payload = true;
        memset(ns->files[slot].text, 0, LINE_SIZE);
    }
    set_metadata(ns, slot, metadata);
    return true;
}

bool store_set_metadata(unsigned slot, const struct store_metadata *metadata)
{
    out_of_space = false;
    if (slot >= FILE_COUNT || !store_files()[slot].name[0])
        return false;
    struct namespace_state *ns = edit();
    return ns && write_metadata(ns, slot, metadata) && publish(ns, slot, NO_SLOT);
}

static const char package_marker[] = ".solin-packages";
static const char package_db_version[] = "1";
static const char package_version_entry[] = ".version";
static const char package_trial_entry[] = ".trial";
static const char *const package_directories[] = {"var", "lib", "pkg"};

_Static_assert(SOLIN_PKG_LIST_LIMIT == FILE_COUNT / 2, "package list bound");
_Static_assert(SOLIN_PKG_DIGEST_SIZE == PKG_DIGEST_SIZE, "package digest size");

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

unsigned store_package_directory(const char *name)
{
    unsigned record = child(package_db(), name);
    return store_directory(record) ? record : NO_SLOT;
}

static unsigned package_trial(void)
{
    return child(package_db(), package_trial_entry);
}

bool store_package_trial_pending(void)
{
    return package_trial() != NO_SLOT;
}

static bool package_legacy_alias(const char *name)
{
    char path[5 + NAME_SIZE] = "/bin/";
    memcpy(path + 5, name, strlen(name) + 1);
    return child(ROOT_SLOT, path) != NO_SLOT;
}

static void package_hex(char text[9], uint32_t value)
{
    static const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < 8; ++i) {
        text[7 - i] = digits[value & 15];
        value >>= 4;
    }
    text[8] = '\0';
}

static bool package_legacy_record(unsigned record, unsigned executable, char *version)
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
    char expected[9];
    package_hex(expected, namespaces[active].extents[executable].index_checksum);
    if (strcmp(text + length + 1, expected))
        return false;
    if (version) {
        memset(version, 0, SOLIN_PKG_VERSION_SIZE);
        memcpy(version, text, length);
    }
    return true;
}

/* Modern records hold the version, exact dependencies, and owned-file entries.
   The owner entry name identifies a slot. Its stamp binds the immutable file
   map and the path, including any ancestors changed by older kernels. */
static uint32_t package_file_stamp(const struct namespace_state *ns, unsigned slot)
{
    const struct extent *extent = &ns->extents[slot];
    uint32_t hash = hash_bytes(extent, sizeof(*extent));
    hash = hash_extend(hash, &ns->attrs[slot].regular_payload, 1);
    while (slot < FILE_COUNT) {
        const char *name = ns->files[slot].name;
        hash = hash_extend(hash, (const uint8_t *)name, strlen(name) + 1);
        unsigned parent = ns->attrs[slot].parent;
        slot = parent ? parent - 1 : ROOT_SLOT;
    }
    return hash;
}

static unsigned package_owned_slot(const struct namespace_state *ns, unsigned item)
{
    const char *name = ns->files[item].name;
    if (name[0] != '@' || strlen(name) != 9 || ns->attrs[item].directory || ns->extents[item].size)
        return NO_SLOT;
    unsigned slot = 0;
    for (unsigned i = 1; i < 9; ++i) {
        char c = name[i];
        unsigned digit = c >= '0' && c <= '9' ? (unsigned)(c - '0') : (unsigned)(c - 'a' + 10);
        if (digit > 15 || (c > '9' && c < 'a') || slot >= FILE_COUNT)
            return NO_SLOT;
        slot = slot * 16 + digit;
    }
    char stamp[9];
    if (slot >= FILE_COUNT || !ns->files[slot].name[0] || ns->attrs[slot].directory)
        return NO_SLOT;
    package_hex(stamp, package_file_stamp(ns, slot));
    return strcmp(ns->files[item].text, stamp) ? NO_SLOT : slot;
}

static bool package_owned_files_valid(const struct namespace_state *ns, unsigned record)
{
    unsigned count = 0;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (ns->attrs[i].parent != record + 1 || ns->files[i].name[0] != '@')
            continue;
        if (package_owned_slot(ns, i) == NO_SLOT)
            return false;
        ++count;
    }
    return count && count <= SOLIN_PKG_FILE_LIMIT;
}

static bool package_contains(unsigned slot, unsigned ancestor)
{
    for (; slot < FILE_COUNT; slot = store_parent(slot))
        if (slot == ancestor)
            return true;
    return false;
}

bool store_package_trial_hidden(unsigned slot)
{
    return package_contains(slot, package_trial());
}

static bool package_trial_location(const char *name, unsigned *parent, unsigned *slot)
{
    unsigned fields[2] = {0};
    if (strlen(name) != 17 || name[8] != '-')
        return false;
    for (unsigned field = 0; field < 2; ++field) {
        for (unsigned digit = 0; digit < 8; ++digit) {
            char c = name[field * 9 + digit];
            unsigned value = c >= '0' && c <= '9' ? (unsigned)(c - '0') : (unsigned)(c - 'a' + 10);
            if (value > 15 || (c > '9' && c < 'a') || fields[field] >= FILE_COUNT)
                return false;
            fields[field] = fields[field] * 16 + value;
        }
    }
    *parent = fields[0];
    *slot = fields[1];
    return *parent < FILE_COUNT && *slot < FILE_COUNT;
}

static unsigned service_data_parent(void)
{
    return child(child(ROOT_SLOT, "var"), "lib");
}

/* The supervisor owns this name for the lifetime of a backup lease. */
static const char *frozen_service;

void store_freeze_service(const char *name)
{
    frozen_service = name;
}

bool store_service_data_frozen(unsigned slot)
{
    return frozen_service && package_contains(slot, child(service_data_parent(), frozen_service));
}

static bool backup_path_frozen(const struct path *path)
{
    if (!frozen_service)
        return false;
    unsigned lib = service_data_parent();
    return package_contains(lib, path->slot) || store_service_data_frozen(path->parent) ||
           (path->parent == lib && !strcmp(path->name, frozen_service));
}

static unsigned service_selection_parent(void)
{
    return child(child(ROOT_SLOT, "etc"), "services");
}

static const char *restore_service_name(unsigned journal)
{
    unsigned entry = child(journal, "name");
    return entry == NO_SLOT ? NULL : store_files()[entry].text;
}

/* The trial may modify files below its data directory. Keep both that
   directory's location and the boot selection stable until it finishes. */
static bool restore_path_protected(const struct path *path, unsigned trial)
{
    const char *name = restore_service_name(child(trial, "restore"));
    if (!name)
        return false;
    unsigned data = service_data_parent(), selection = service_selection_parent();
    return package_contains(selection, path->slot) ||
           ((path->parent == data || path->parent == selection) && !strcmp(path->name, name));
}

static bool package_trial_path_protected(const struct path *path)
{
    unsigned trial = package_trial();
    if (restore_path_protected(path, trial))
        return true;
    unsigned saved = child(trial, "files");
    if (saved == NO_SLOT)
        return false;
    const struct file *files = store_files();
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        unsigned parent, slot;
        if (store_parent(i) == saved && package_trial_location(files[i].name, &parent, &slot) &&
            (package_contains(parent, path->slot) ||
             (path->parent == parent && !strcmp(path->name, files[slot].name))))
            return true;
    }
    return false;
}

bool store_package_protected(const struct path *path)
{
    if (backup_path_frozen(path))
        return true;
    unsigned database = package_db();
    if (database == NO_SLOT)
        return false;
    if (package_contains(database, path->slot) || package_contains(path->parent, database))
        return true;
    if (package_trial_path_protected(path))
        return true;
    if (path->slot >= FILE_COUNT)
        return false;

    unsigned bin = child(ROOT_SLOT, "bin");
    if (path->parent == bin && package_legacy_record(child(database, path->name), path->slot, NULL))
        return true;

    const struct namespace_state *ns = &namespaces[active];
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        unsigned record = store_parent(i);
        if (ns->files[i].name[0] == '@' && store_directory(record) &&
            store_parent(record) == database && package_contains(package_owned_slot(ns, i), path->slot))
            return true;
        if (path->slot == bin && store_parent(i) == database && !ns->attrs[i].directory &&
            strcmp(ns->files[i].name, package_marker))
            return true;
    }
    return false;
}

static struct package_edit {
    struct namespace_state *state;
    unsigned slots[FILE_COUNT];
    unsigned count;
    bool changed[FILE_COUNT], unlinked[FILE_COUNT];
} package_edit;

static void package_changed(unsigned slot)
{
    if (!package_edit.changed[slot]) {
        package_edit.changed[slot] = true;
        package_edit.slots[package_edit.count++] = slot;
    }
}

static bool package_begin(void)
{
    package_edit.state = edit();
    package_edit.count = 0;
    memset(package_edit.changed, 0, sizeof(package_edit.changed));
    memset(package_edit.unlinked, 0, sizeof(package_edit.unlinked));
    return package_edit.state != NULL;
}

static long package_finish(long result)
{
    if (!result && publish_slots(package_edit.state, package_edit.slots, package_edit.count))
        return 0;
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (package_edit.unlinked[i])
            cancel_unlink(i);
    return result ? result : out_of_space ? SOLIN_FILE_FULL : SOLIN_FILE_IO;
}

static unsigned package_entry(unsigned parent, const char *name, const char *text, bool directory,
                              struct extent extent, bool data, uint32_t now)
{
    struct namespace_state *ns = package_edit.state;
    unsigned slot = free_slot_in(ns);
    if (slot == NO_SLOT || !set_entry(ns, parent, name, slot, text, directory, extent, data, now))
        return NO_SLOT;
    package_changed(slot);
    return slot;
}

static bool package_drop(unsigned slot)
{
    if (!package_edit.state->files[slot].name[0] || !stage_unlink(slot))
        return false;
    package_edit.unlinked[slot] = refs[slot] != 0;
    clear_entry(package_edit.state, slot);
    package_changed(slot);
    return true;
}

static void package_move(unsigned slot, unsigned parent)
{
    package_edit.state->attrs[slot].parent = parent + 1;
    package_changed(slot);
}

static long package_directory(unsigned parent, const char *name, uint32_t now, unsigned *slot)
{
    const struct namespace_state *ns = package_edit.state;
    *slot = namespace_child(ns, parent, name);
    if (*slot != NO_SLOT)
        return ns->attrs[*slot].directory ? 0 : SOLIN_FILE_EXISTS;
    *slot = package_entry(parent, name, "", true, (struct extent){0}, false, now);
    return *slot == NO_SLOT ? SOLIN_FILE_FULL : 0;
}

static long package_prepare_db(uint32_t now, unsigned *db)
{
    char path[sizeof("/var/lib/pkg")] = "";
    *db = ROOT_SLOT;
    for (unsigned i = 0; i < sizeof(package_directories) / sizeof(*package_directories); ++i) {
        unsigned length = strlen(path);
        path[length++] = '/';
        memcpy(path + length, package_directories[i], strlen(package_directories[i]) + 1);
        if (child(ROOT_SLOT, path) != NO_SLOT)
            return SOLIN_FILE_EXISTS;
        long result = package_directory(*db, package_directories[i], now, db);
        if (result < 0)
            return result;
    }
    if (store_directory(*db))
        return package_db_recognized(*db) ? 0 : SOLIN_FILE_EXISTS;
    return package_entry(*db, package_marker, package_db_version, false, (struct extent){0},
                         false, now) == NO_SLOT ? SOLIN_FILE_FULL : 0;
}

static long package_drop_record(unsigned record)
{
    if (!store_directory(record)) {
        const char *name = store_files()[record].name;
        unsigned executable = child(child(ROOT_SLOT, "bin"), name);
        if (package_legacy_alias(name) ||
            (executable != NO_SLOT && !package_legacy_record(record, executable, NULL)))
            return SOLIN_FILE_EXISTS;
        if (executable == NO_SLOT || !package_drop(executable))
            return SOLIN_FILE_IO;
    } else {
        const struct namespace_state *ns = &namespaces[active];
        if (!package_owned_files_valid(ns, record))
            return SOLIN_FILE_IO;
        for (unsigned i = 0; i < FILE_COUNT; ++i) {
            if (store_parent(i) != record)
                continue;
            if (ns->files[i].name[0] == '@') {
                unsigned owned = package_owned_slot(ns, i);
                if (owned == NO_SLOT || !package_drop(owned))
                    return SOLIN_FILE_IO;
            }
            if (store_directory(i) || !package_drop(i))
                return SOLIN_FILE_IO;
        }
    }
    return package_drop(record) ? 0 : SOLIN_FILE_IO;
}

static unsigned package_legacy_program(unsigned record)
{
    const char *name = store_files()[record].name;
    unsigned executable = child(child(ROOT_SLOT, "bin"), name);
    return !package_legacy_alias(name) && package_legacy_record(record, executable, NULL)
        ? executable : NO_SLOT;
}

bool store_package_uses_executable(const char *name, bool (*running)(unsigned))
{
    unsigned record = child(package_db(), name);
    if (record == NO_SLOT)
        return false;
    if (!store_directory(record)) {
        unsigned executable = package_legacy_program(record);
        return executable < FILE_COUNT && running(executable);
    }
    const struct namespace_state *ns = &namespaces[active];
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (store_parent(i) != record || ns->files[i].name[0] != '@')
            continue;
        unsigned slot = package_owned_slot(ns, i);
        if (slot < FILE_COUNT && store_program_size(slot) && running(slot))
            return true;
    }
    return false;
}

static bool package_owns_program(unsigned record, unsigned executable)
{
    if (record == NO_SLOT || !store_program_size(executable))
        return false;
    if (!store_directory(record))
        return package_legacy_program(record) == executable;
    const struct namespace_state *ns = &namespaces[active];
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (store_parent(i) == record && package_owned_slot(ns, i) == executable)
            return true;
    return false;
}

/* Preserve the original entries and their block ownership by moving them
   under the package database. The slots keep the original ownership stamps
   valid when the entries are eventually moved back. */
static long package_save_file(unsigned slot, unsigned saved, uint32_t now)
{
    char name[18];
    package_hex(name, store_parent(slot));
    name[8] = '-';
    package_hex(name + 9, slot);
    unsigned wrapper = package_entry(saved, name, "", true, (struct extent){0}, false, now);
    if (wrapper == NO_SLOT)
        return SOLIN_FILE_FULL;
    package_move(slot, wrapper);
    return 0;
}

static long package_save_record(unsigned record, unsigned before, unsigned saved, uint32_t now)
{
    if (store_directory(record)) {
        const struct namespace_state *ns = &namespaces[active];
        if (!package_owned_files_valid(ns, record))
            return SOLIN_FILE_IO;
        for (unsigned i = 0; i < FILE_COUNT; ++i) {
            if (store_parent(i) != record)
                continue;
            if (store_directory(i))
                return SOLIN_FILE_IO;
            if (ns->files[i].name[0] == '@') {
                long result = package_save_file(package_owned_slot(ns, i), saved, now);
                if (result < 0)
                    return result;
            }
        }
    } else {
        unsigned executable = package_legacy_program(record);
        if (executable == NO_SLOT)
            return SOLIN_FILE_IO;
        long result = package_save_file(executable, saved, now);
        if (result < 0)
            return result;
    }
    package_move(record, before);
    return 0;
}

/* Split validated destinations, rejecting old flat filesystem aliases along
   the path. Create missing parent directories inside the same checkpoint. */
static long package_destination(const char *path, uint32_t now, unsigned *parent, char name[NAME_SIZE])
{
    char prefix[SOLIN_PATH_MAX];
    memcpy(prefix, path, strlen(path) + 1);
    *parent = ROOT_SLOT;
    const char *component = path + 1;
    for (unsigned end = 1;; ++end) {
        if (path[end] && path[end] != '/')
            continue;
        prefix[end] = '\0';
        if (child(ROOT_SLOT, prefix) != NO_SLOT)
            return SOLIN_FILE_EXISTS;
        prefix[end] = path[end];
        unsigned length = path + end - component;
        memcpy(name, component, length);
        name[length] = '\0';
        if (!path[end])
            break;
        long result = package_directory(*parent, name, now, parent);
        if (result < 0)
            return result;
        component = path + end + 1;
    }
    return namespace_child(package_edit.state, *parent, name) == NO_SLOT ? 0 : SOLIN_FILE_EXISTS;
}

static bool package_stage_source(struct extent *extent, unsigned source, unsigned offset)
{
    static uint8_t source_page[BLOCK_BYTES];
    const struct extent *input = &namespaces[active].extents[source];
    if (!input->size)
        return stage_payload(extent, (const uint8_t *)store_files()[source].text + offset);
    if (!load_map(input, &source_map))
        return false;
    memset(&pending_map, 0, sizeof(pending_map));
    for (unsigned pos = 0; pos < extent->size; pos += BLOCK_BYTES) {
        unsigned size = smaller(BLOCK_BYTES, extent->size - pos);
        if (read_payload(&source_map, source_page, offset + pos, size) != (int)size)
            return false;
        memcpy(transfer_page, source_page, size);
        memset(transfer_page + size, 0, BLOCK_BYTES - size);
        if (!stage_page(pos / BLOCK_BYTES))
            return false;
    }
    return save_map(extent);
}

static long package_add_file(unsigned record, const struct solin_pkg_file *file, unsigned source,
                             uint32_t now)
{
    unsigned parent;
    char name[NAME_SIZE];
    long result = package_destination(file->path, now, &parent, name);
    if (result < 0)
        return result;
    struct extent extent = {.size = file->size};
    bool staged = source == NO_SLOT ? stage_payload(&extent, file->data)
                                   : package_stage_source(&extent, source, file->offset);
    if (!staged)
        return out_of_space ? SOLIN_FILE_FULL : SOLIN_FILE_IO;
    unsigned slot = package_entry(parent, name, "", false, extent, file->kind == SOLIN_FILE_DATA, now);
    if (slot == NO_SLOT)
        return SOLIN_FILE_FULL;
    char owned[10] = "@", stamp[9];
    package_hex(owned + 1, slot);
    package_hex(stamp, package_file_stamp(package_edit.state, slot));
    return package_entry(record, owned, stamp, false, (struct extent){0}, false, now) == NO_SLOT
        ? SOLIN_FILE_FULL : 0;
}

static long package_add_record(unsigned database, const struct solin_pkg_install *plan,
                               unsigned source, uint32_t now)
{
    struct extent empty = {0};
    unsigned record = package_entry(database, plan->info.name, "", true, empty, false, now);
    if (record == NO_SLOT || package_entry(record, package_version_entry, plan->info.version, false,
                                           empty, false, now) == NO_SLOT)
        return SOLIN_FILE_FULL;
    for (unsigned i = 0; i < plan->file_count; ++i) {
        long result = package_add_file(record, &plan->files[i], source, now);
        if (result < 0)
            return result;
    }
    for (unsigned i = 0; i < plan->dep_count; ++i)
        if (package_entry(record, plan->deps[i].name, plan->deps[i].version, false,
                          empty, false, now) == NO_SLOT)
            return SOLIN_FILE_FULL;
    return 0;
}

/* For legacy records the only owned file is /bin/PACKAGE. They have no
   dependency entries and remain readable after upgrading the kernel. */
static bool package_version(const struct namespace_state *ns, unsigned record,
                            char version[SOLIN_PKG_VERSION_SIZE])
{
    if (record >= FILE_COUNT || strlen(ns->files[record].name) >= SOLIN_NAME_MAX)
        return false;
    if (!ns->attrs[record].directory) {
        const char *name = ns->files[record].name;
        return !package_legacy_alias(name) &&
               package_legacy_record(record, child(child(ROOT_SLOT, "bin"), name), version);
    }
    unsigned entry = namespace_child(ns, record, package_version_entry);
    if (entry == NO_SLOT || ns->attrs[entry].directory || ns->extents[entry].size)
        return false;
    const char *text = ns->files[entry].text;
    unsigned length = strlen(text);
    if (!length || length >= SOLIN_PKG_VERSION_SIZE)
        return false;
    memset(version, 0, SOLIN_PKG_VERSION_SIZE);
    memcpy(version, text, length);
    return true;
}

static bool package_dependency(const struct namespace_state *ns, unsigned entry, unsigned database)
{
    const char *name = ns->files[entry].name;
    if (!name[0] || name[0] == '.' || name[0] == '@' || !ns->attrs[entry].parent)
        return false;
    unsigned record = ns->attrs[entry].parent - 1;
    return ns->files[record].name[0] != '.' && ns->attrs[record].parent == database + 1;
}

static bool package_dependencies(unsigned database, struct solin_pkg_info *blocked)
{
    const struct namespace_state *ns = package_edit.state;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (!package_dependency(ns, i, database))
            continue;
        unsigned requirement = namespace_child(ns, database, ns->files[i].name);
        char version[SOLIN_PKG_VERSION_SIZE];
        if (package_version(ns, requirement, version) && !strcmp(version, ns->files[i].text) &&
            (!ns->attrs[requirement].directory || package_owned_files_valid(ns, requirement)))
            continue;
        if (blocked) {
            unsigned dependent = ns->attrs[i].parent - 1;
            if (package_version(ns, dependent, blocked->version))
                memcpy(blocked->name, ns->files[dependent].name, sizeof(blocked->name));
        }
        return false;
    }
    return true;
}

/* Existing records form an acyclic graph. A new cycle must include a record
   from this transaction. Walk their dependencies without growing the stack. */
static bool package_cycle(unsigned database, unsigned start)
{
    static unsigned queue[FILE_COUNT];
    static bool seen[FILE_COUNT];
    memset(seen, 0, sizeof(seen));
    seen[start] = true;
    queue[0] = start;
    unsigned count = 1;
    const struct namespace_state *ns = package_edit.state;
    for (unsigned head = 0; head < count; ++head) {
        unsigned record = queue[head];
        for (unsigned i = 0; i < FILE_COUNT; ++i) {
            if (ns->attrs[i].parent != record + 1 || !package_dependency(ns, i, database))
                continue;
            unsigned next = namespace_child(ns, database, ns->files[i].name);
            if (next == start)
                return true;
            if (next < FILE_COUNT && !seen[next]) {
                seen[next] = true;
                queue[count++] = next;
            }
        }
    }
    return false;
}

static long package_save_trial(unsigned database, const struct solin_pkg_install *plans,
                               unsigned count, uint32_t now)
{
    unsigned trial, before, after, saved;
    long result = package_directory(database, package_trial_entry, now, &trial);
    if (!result)
        result = package_directory(trial, "before", now, &before);
    if (!result)
        result = package_directory(trial, "after", now, &after);
    if (!result)
        result = package_directory(trial, "files", now, &saved);
    if (result < 0)
        return result;

    for (unsigned i = 0; i < count; ++i) {
        const char *name = plans[i].info.name;
        if (package_entry(after, name, "", false, (struct extent){0}, false, now) == NO_SLOT)
            return SOLIN_FILE_FULL;
        unsigned record = child(database, name);
        if (record != NO_SLOT) {
            result = package_save_record(record, before, saved, now);
            if (result < 0)
                return result;
        }
    }
    return 0;
}

static void package_move_as(unsigned slot, unsigned parent, const char *name)
{
    memcpy(package_edit.state->files[slot].name, name, strlen(name) + 1);
    package_move(slot, parent);
}

/* Both data trees already have durable contents. Publish the directory name
   change in the same checkpoint as the new packages. Reserve the eventual
   boot marker here so confirming never needs another free directory slot. */
static long package_stage_restore(unsigned database, const struct solin_restore_spec *spec, uint32_t now)
{
    unsigned lib = service_data_parent(), stage = child(lib, spec->stage + sizeof("/var/lib/") - 1);
    unsigned old = child(lib, spec->service);
    if (!store_directory(stage) || (old != NO_SLOT && !store_directory(old)))
        return SOLIN_FILE_INVALID;
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (refs[i] && (package_contains(i, old) || package_contains(i, stage)))
            return SOLIN_FILE_BUSY;

    unsigned etc, selection, journal;
    unsigned trial = namespace_child(package_edit.state, database, package_trial_entry);
    long result = package_directory(trial, "restore", now, &journal);
    if (!result)
        result = package_directory(ROOT_SLOT, "etc", now, &etc);
    if (!result)
        result = package_directory(etc, "services", now, &selection);
    if (result < 0)
        return result;
    if (package_entry(journal, "name", spec->service, false, (struct extent){0}, false, now) == NO_SLOT)
        return SOLIN_FILE_FULL;
    unsigned marker = namespace_child(package_edit.state, selection, spec->service);
    if (marker == NO_SLOT) {
        if (package_entry(journal, "enable", "", false, (struct extent){0}, false, now) == NO_SLOT)
            return SOLIN_FILE_FULL;
    } else if (store_directory(marker) || store_file_size(marker)) {
        return SOLIN_FILE_EXISTS;
    }
    if (old != NO_SLOT)
        package_move_as(old, journal, "old");
    package_move_as(stage, lib, spec->service);
    return 0;
}

/* Parent links are read from the immutable, currently mounted namespace;
   deleting parents in the draft cannot hide descendants from this scan. */
static bool package_drop_tree(unsigned root)
{
    if (!store_directory(root))
        return false;
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (store_files()[i].name[0] && package_contains(i, root) && !package_drop(i))
            return false;
    return true;
}

static long package_finish_restore(unsigned journal, bool confirm)
{
    const char *name = restore_service_name(journal);
    if (!name || !*name)
        return SOLIN_FILE_IO;
    unsigned lib = service_data_parent(), current = child(lib, name), old = child(journal, "old");
    unsigned selection = service_selection_parent(), marker = child(journal, "enable");
    if (!store_directory(current) || !store_directory(selection))
        return SOLIN_FILE_IO;
    if (confirm) {
        if (old != NO_SLOT && !package_drop_tree(old))
            return SOLIN_FILE_IO;
        if (marker != NO_SLOT)
            package_move_as(marker, selection, name);
    } else {
        if (!package_drop_tree(current) || (marker != NO_SLOT && !package_drop(marker)))
            return SOLIN_FILE_IO;
        if (old != NO_SLOT)
            package_move_as(old, lib, name);
    }
    return package_drop(child(journal, "name")) && package_drop(journal) ? 0 : SOLIN_FILE_IO;
}

static long install_packages(const struct solin_pkg_install *plans, const unsigned sources[],
                             unsigned count, uint32_t now, struct solin_pkg_info *blocked,
                             bool trial, const struct solin_restore_spec *restore)
{
    unsigned database;
    long result = package_prepare_db(now, &database);
    if (result < 0)
        return result;

    if (trial) {
        result = package_save_trial(database, plans, count, now);
        if (result < 0)
            return result;
    } else {
        for (unsigned i = 0; i < count; ++i) {
            unsigned record = child(database, plans[i].info.name);
            if (record != NO_SLOT) {
                result = package_drop_record(record);
                if (result < 0)
                    return result;
            }
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        result = package_add_record(database, &plans[i], sources[i], now);
        if (result < 0)
            return result;
    }
    if (!package_dependencies(database, blocked))
        return SOLIN_FILE_DEPENDENCY;
    for (unsigned i = 0; i < count; ++i) {
        unsigned record = namespace_child(package_edit.state, database, plans[i].info.name);
        if (package_cycle(database, record)) {
            if (blocked)
                *blocked = plans[i].info;
            return SOLIN_FILE_DEPENDENCY;
        }
    }
    return restore ? package_stage_restore(database, restore, now) : 0;
}

static long package_install(const struct solin_pkg_install *plans, const unsigned sources[],
                            unsigned count, uint32_t now, struct solin_pkg_info *blocked,
                            bool trial, const struct solin_restore_spec *restore)
{
    if (store_package_trial_pending())
        return SOLIN_FILE_BUSY;
    out_of_space = false;
    if (!package_begin())
        return SOLIN_FILE_IO;
    long result = package_finish(install_packages(plans, sources, count, now, blocked, trial, restore));
    if (result == SOLIN_FILE_FULL && out_of_space && reclaim_for_write() && package_begin())
        result = package_finish(install_packages(plans, sources, count, now, blocked, trial, restore));
    return result;
}

long store_package_install(const struct solin_pkg_install *plans, const unsigned sources[],
                           unsigned count, uint32_t now, struct solin_pkg_info *blocked)
{
    return package_install(plans, sources, count, now, blocked, false, NULL);
}

long store_package_trial_install(const struct solin_pkg_install *plans, const unsigned sources[],
                                 unsigned count, uint32_t now, struct solin_pkg_info *blocked,
                                 const char *executable)
{
    struct path path;
    if (store_lookup(executable, false, &path) ||
        !package_owns_program(child(package_db(), plans[0].info.name), path.slot))
        return SOLIN_FILE_INVALID;
    for (unsigned i = 0; i < plans[0].file_count; ++i)
        if (plans[0].files[i].kind == SOLIN_FILE_EXECUTABLE &&
            !strcmp(plans[0].files[i].path, executable))
            return package_install(plans, sources, count, now, blocked, true, NULL);
    return SOLIN_FILE_INVALID;
}

long store_package_restore(const struct solin_pkg_install *plans, const unsigned sources[],
                           unsigned count, uint32_t now, struct solin_pkg_info *blocked,
                           const struct solin_restore_spec *spec)
{
    char definition[SOLIN_PATH_MAX] = "/share/services/";
    memcpy(definition + sizeof("/share/services/") - 1, spec->service, strlen(spec->service));
    memcpy(definition + strlen(definition), ".svc", sizeof(".svc"));
    bool owns_executable = false, owns_definition = false;
    for (unsigned i = 0; i < plans[0].file_count; ++i) {
        const struct solin_pkg_file *file = &plans[0].files[i];
        if (file->kind == SOLIN_FILE_EXECUTABLE && !strcmp(file->path, spec->executable))
            owns_executable = true;
        if (file->kind == SOLIN_FILE_DATA && !strcmp(file->path, definition))
            owns_definition = true;
    }
    if (!owns_executable || !owns_definition)
        return SOLIN_FILE_INVALID;
    return package_install(plans, sources, count, now, blocked, true, spec);
}

static long package_end_trial(unsigned database, unsigned trial, bool confirm)
{
    unsigned before = child(trial, "before"), after = child(trial, "after");
    unsigned saved = child(trial, "files");
    if (!store_directory(before) || !store_directory(after) || !store_directory(saved))
        return SOLIN_FILE_IO;
    const struct file *files = store_files();
    const struct namespace_state *state = package_edit.state;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (store_parent(i) != after)
            continue;
        if (!confirm) {
            unsigned replacement = child(database, files[i].name);
            if (replacement == NO_SLOT)
                return SOLIN_FILE_IO;
            long result = package_drop_record(replacement);
            if (result < 0)
                return result;
        }
        if (!package_drop(i))
            return SOLIN_FILE_IO;
    }
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        unsigned parent, slot;
        if (store_parent(i) != saved)
            continue;
        if (!package_trial_location(files[i].name, &parent, &slot) || !store_directory(parent) ||
            store_parent(slot) != i || store_directory(slot))
            return SOLIN_FILE_IO;
        if (confirm) {
            if (!package_drop(slot))
                return SOLIN_FILE_IO;
        } else {
            if (namespace_child(state, parent, files[slot].name) != NO_SLOT)
                return SOLIN_FILE_EXISTS;
            package_move(slot, parent);
        }
        if (!package_drop(i))
            return SOLIN_FILE_IO;
    }
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (store_parent(i) != before)
            continue;
        if (confirm) {
            for (unsigned entry = 0; entry < FILE_COUNT; ++entry)
                if (store_parent(entry) == i && !package_drop(entry))
                    return SOLIN_FILE_IO;
            if (!package_drop(i))
                return SOLIN_FILE_IO;
        } else {
            if (namespace_child(state, database, files[i].name) != NO_SLOT)
                return SOLIN_FILE_EXISTS;
            package_move(i, database);
        }
    }
    unsigned restore = child(trial, "restore");
    if (restore != NO_SLOT) {
        long result = package_finish_restore(restore, confirm);
        if (result < 0)
            return result;
    }
    return package_drop(before) && package_drop(after) && package_drop(saved) && package_drop(trial)
        ? 0 : SOLIN_FILE_IO;
}

long store_package_trial_finish(bool confirm)
{
    unsigned database = package_db(), trial = child(database, package_trial_entry);
    if (trial == NO_SLOT)
        return SOLIN_FILE_MISSING;
    out_of_space = false;
    if (!store_directory(trial) || !package_begin())
        return SOLIN_FILE_IO;
    long result = package_finish(package_end_trial(database, trial, confirm));
    if (result == SOLIN_FILE_FULL && out_of_space && reclaim_for_write() && package_begin())
        result = package_finish(package_end_trial(database, trial, confirm));
    if (result == 0)
        trial_recovery_failed = false;
    return result;
}

bool store_package_trial_recover(void)
{
    if (store_package_trial_pending())
        trial_recovery_failed = store_package_trial_finish(false) != 0;
    return !trial_recovery_failed;
}

bool store_package_trial_blocks_program(unsigned slot)
{
    if (store_package_trial_hidden(slot))
        return true;
    if (!trial_recovery_failed)
        return false;
    unsigned db = package_db(), after = child(package_trial(), "after");
    const struct file *files = store_files();
    for (unsigned i = 0; i < FILE_COUNT; ++i)
        if (store_parent(i) == after && package_owns_program(child(db, files[i].name), slot))
            return true;
    return false;
}

long store_package_remove(const char *name, struct solin_pkg_info *blocked)
{
    if (store_package_trial_pending())
        return SOLIN_FILE_BUSY;
    out_of_space = false;
    unsigned database = package_db();
    unsigned record = child(database, name);
    if (record == NO_SLOT)
        return SOLIN_FILE_MISSING;
    if (!package_begin())
        return SOLIN_FILE_IO;
    long result = package_drop_record(record);
    if (!result && !package_dependencies(database, blocked))
        result = SOLIN_FILE_DEPENDENCY;
    return package_finish(result);
}

long store_package_list(struct solin_pkg_info *records, unsigned capacity)
{
    unsigned database = package_db();
    if (database == NO_SLOT)
        return 0;
    unsigned count = 0;
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (store_parent(i) != database)
            continue;
        const char *name = store_files()[i].name;
        if (!strcmp(name, package_marker) || !strcmp(name, package_trial_entry))
            continue;
        if (count == capacity)
            return SOLIN_FILE_BUFFER_SMALL;
        const struct namespace_state *ns = &namespaces[active];
        if (!package_version(ns, i, records[count].version) ||
            (store_directory(i) && !package_owned_files_valid(ns, i)))
            return SOLIN_FILE_IO;
        memcpy(records[count].name, name, sizeof(records[count].name));
        ++count;
    }
    return count;
}

long store_package_service_closure(unsigned executable, struct solin_pkg_info *records,
                                   unsigned capacity)
{
    unsigned database = package_db();
    if (database == NO_SLOT || !store_program_size(executable))
        return SOLIN_FILE_MISSING;
    const struct namespace_state *ns = &namespaces[active];
    unsigned owner = NO_SLOT;
    char stamp_name[10] = "@";
    package_hex(stamp_name + 1, executable);
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        unsigned record = store_parent(i);
        if (record < FILE_COUNT && store_parent(record) == database && store_directory(record) &&
            !strcmp(ns->files[i].name, stamp_name) && package_owned_slot(ns, i) == executable) {
            owner = record;
            break;
        }
    }
    if (owner == NO_SLOT) {
        owner = child(database, ns->files[executable].name);
        if (owner == NO_SLOT || store_directory(owner) || package_legacy_program(owner) != executable)
            return SOLIN_FILE_MISSING;
    }

    unsigned pending[SOLIN_PKG_CLOSURE_LIMIT] = {owner};
    unsigned count = 1;
    for (unsigned current = 0; current < count; ++current) {
        unsigned record = pending[current];
        if (record >= FILE_COUNT || !package_version(ns, record, records[current].version) ||
            (store_directory(record) && !package_owned_files_valid(ns, record)))
            return SOLIN_FILE_IO;
        memcpy(records[current].name, ns->files[record].name, sizeof(records[current].name));
        if (!store_directory(record))
            continue;
        for (unsigned i = 0; i < FILE_COUNT; ++i) {
            if (store_parent(i) != record || !package_dependency(ns, i, database))
                continue;
            unsigned required = namespace_child(ns, database, ns->files[i].name);
            char version[SOLIN_PKG_VERSION_SIZE];
            if (ns->attrs[i].directory || ns->extents[i].size ||
                !package_version(ns, required, version) || strcmp(version, ns->files[i].text))
                return SOLIN_FILE_DEPENDENCY;
            unsigned found = 0;
            while (found < count && pending[found] != required)
                ++found;
            if (found != count)
                continue;
            if (count == capacity || count == SOLIN_PKG_CLOSURE_LIMIT)
                return SOLIN_FILE_BUFFER_SMALL;
            pending[count++] = required;
        }
    }
    return count;
}

static bool write_file(const struct path *path, unsigned slot, const void *buffer,
                       unsigned size, bool executable, uint32_t now)
{
    struct namespace_state *ns = edit();
    struct extent extent = {.size = size};
    if (!ns || !stage_payload(&extent, buffer))
        return false;
    unsigned old = path->slot;
    if (!set_entry(ns, path->parent, path->name, slot, "", false, extent, !executable, now))
        return false;
    if (old < FILE_COUNT && !executable && !store_program_size(old)) {
        struct store_metadata metadata = store_metadata(old);
        if (!metadata.symlink && (metadata.uid || metadata.gid || metadata.mode != STORE_DEFAULT_MODE)) {
            metadata.modified = now;
            metadata.nanoseconds = 0;
            set_metadata(ns, slot, &metadata);
        }
    }
    if (old == slot || old >= FILE_COUNT)
        return publish(ns, slot, NO_SLOT);
    if (!stage_unlink(old))
        return false;
    clear_entry(ns, old);
    if (publish(ns, old, slot))
        return true;
    cancel_unlink(old);
    return false;
}

static bool write_file_mode(const struct path *path, const void *buffer, unsigned size,
                            bool executable, bool preserve_open, uint32_t now)
{
    out_of_space = false;
    if (!valid_target(path) || write_failed || store_directory(path->slot) ||
        size > (executable ? PROGRAM_MAX : FILE_MAX) || (executable && !size))
        return false;
    unsigned slot = target_slot(path);
    if (preserve_open && slot < FILE_COUNT && refs[slot])
        slot = free_slot();
    if (slot >= FILE_COUNT) {
        out_of_space = true;
        return false;
    }
    if (write_file(path, slot, buffer, size, executable, now))
        return true;
    return out_of_space && reclaim_for_write() && write_file(path, slot, buffer, size, executable, now);
}

bool store_write_file(const struct path *path, const void *buffer, unsigned size,
                      bool executable, uint32_t now)
{
    return write_file_mode(path, buffer, size, executable, false, now);
}

bool store_open_file(const struct path *path, unsigned mode, uint32_t now, uint32_t uid, uint32_t gid)
{
    out_of_space = false;
    if (!valid_target(path) || store_directory(path->slot) || store_symlink(path->slot))
        return false;
    unsigned slot = target_slot(path);
    struct namespace_state *ns = slot < FILE_COUNT ? edit() : NULL;
    if (!ns || !set_entry(ns, path->parent, path->name, slot, "", false,
                         (struct extent){0}, true, now))
        return false;
    struct store_metadata metadata = path->slot == NO_SLOT
        ? (struct store_metadata){.mode = mode, .uid = uid, .gid = gid} : store_metadata(path->slot);
    if (path->slot != NO_SLOT && metadata.mode == STORE_DEFAULT_MODE)
        metadata.mode = store_executable(slot) ? 0755 : 0644;
    metadata.modified = now;
    metadata.nanoseconds = 0;
    set_metadata(ns, slot, &metadata);
    return publish(ns, slot, NO_SLOT);
}

bool store_publish_data(const struct path *path, const void *buffer, unsigned size, uint32_t now)
{
    return write_file_mode(path, buffer, size, false, true, now);
}

static bool copy_payload(unsigned source, struct extent *extent, uint32_t *checksum)
{
    const struct extent *old = &namespaces[active].extents[source];
    extent->size = store_file_size(source);
    if (!load_map(old, &source_map))
        return false;
    memset(&pending_map, 0, sizeof(pending_map));
    uint32_t hash = hash_start;
    for (unsigned pos = 0; pos < extent->size; pos += BLOCK_BYTES) {
        unsigned chunk = pos / BLOCK_BYTES;
        if (!read_page(&source_map, chunk))
            return false;
        unsigned bytes = smaller(extent->size - pos, BLOCK_BYTES);
        if (!old->size)
            memcpy(transfer_page, store_files()[source].text, bytes);
        memset(transfer_page + bytes, 0, BLOCK_BYTES - bytes);
        if (checksum)
            hash = hash_extend(hash, transfer_page, bytes);
        if (!stage_page(chunk))
            return false;
    }
    if (checksum)
        *checksum = hash;
    return save_map(extent);
}

static bool copy_file(unsigned source, const struct path *destination, unsigned slot,
                      uint32_t now, bool executable, uint32_t *checksum)
{
    struct namespace_state *ns = edit();
    struct extent extent = {0};
    return ns && copy_payload(source, &extent, checksum) &&
           put(ns, destination, slot, "", false, extent, !executable, now);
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

/* Build the entire new subtree in the inactive namespace. A full table,
   full disk, or interrupted write leaves the destination name unpublished. */
static bool duplicate_tree(unsigned source, const struct path *target, struct store_copy_work *work)
{
    const struct namespace_state *old = &namespaces[active];
    struct namespace_state *ns = edit();
    if (!ns)
        return false;
    unsigned count = 1;
    work->original[0] = source;
    work->parent[0] = target->parent;
    for (unsigned i = 0; i < count; ++i) {
        unsigned from = work->original[i], to = free_slot_in(ns);
        if (to == NO_SLOT) {
            out_of_space = true;
            return false;
        }
        unsigned parent = work->parent[i];
        work->created[i] = to;
        ns->files[to] = old->files[from];
        ns->attrs[to] = old->attrs[from];
        ns->attrs[to].parent = parent == ROOT_SLOT ? 0 : parent + 1;
        if (!i) {
            memset(ns->files[to].name, 0, NAME_SIZE);
            memcpy(ns->files[to].name, target->name, strlen(target->name));
        }
        ns->extents[to] = (struct extent){0};
        if (old->extents[from].size && !copy_payload(from, &ns->extents[to], NULL))
            return false;
        if (!store_directory(from))
            continue;
        for (unsigned child = 0; child < FILE_COUNT; ++child) {
            if (old->files[child].name[0] && store_parent(child) == from) {
                if (count == FILE_COUNT)
                    return false;
                work->original[count] = child;
                work->parent[count++] = to;
            }
        }
    }
    return publish_slots(ns, work->created, count);
}

bool store_duplicate_tree(unsigned source, const struct path *target, struct store_copy_work *work)
{
    out_of_space = false;
    if (source >= FILE_COUNT || !store_files()[source].name[0] ||
        !valid_target(target) || target->slot != NO_SLOT || write_failed)
        return false;
    if (duplicate_tree(source, target, work))
        return true;
    return out_of_space && reclaim_for_write() && duplicate_tree(source, target, work);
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

bool store_directory_hold(unsigned slot)
{
    if (!store_directory(slot))
        return false;
    if (slot != ROOT_SLOT)
        ++refs[slot];
    return true;
}

void store_stream_drop(unsigned slot)
{
    if (slot == ROOT_SLOT)
        return;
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

static bool publish_stream(struct namespace_state *ns, unsigned slot, struct extent extent,
                           uint32_t now)
{
    if (!save_map(&extent))
        return false;
    struct path path = {.parent = store_parent(slot), .slot = slot};
    memcpy(path.name, store_files()[slot].name, NAME_SIZE);
    if (!set_entry(ns, path.parent, path.name, slot, "", false, extent, true, now))
        return false;
    if (entry_extension(&store_files()[slot]).magic) {
        struct store_metadata metadata = store_metadata(slot);
        metadata.modified = now;
        metadata.nanoseconds = 0;
        set_metadata(ns, slot, &metadata);
    }
    return publish(ns, slot, NO_SLOT);
}

static bool publish_held_stream(struct held_file *file, struct extent extent)
{
    if (!save_map(&extent))
        return false;
    memset(scratch_ownership, 0, sizeof(scratch_ownership));
    if (!map_ownership(&extent, &pending_map, scratch_ownership))
        return false;
    memcpy(file->pinned, scratch_ownership, sizeof(file->pinned));
    file->extent = extent;
    file->size = extent.size;
    memset(file->text, 0, sizeof(file->text));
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
        if (!load_map(&file->extent, &source_map) ||
            !stage_stream_pages(&source_map, file->extent.size ? NULL : file->text, buffer, offset, end))
            return false;
        return publish_held_stream(file, extent);
    }

    struct namespace_state *ns = edit();
    const struct extent *old = &namespaces[active].extents[slot];
    return ns && load_map(old, &source_map) &&
           stage_stream_pages(&source_map, old->size ? NULL : store_files()[slot].text, buffer, offset, end) &&
           publish_stream(ns, slot, extent, now);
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

static bool stage_stream_resize(const struct block_map *map, const char *text,
                                unsigned old_size, unsigned size)
{
    pending_map = *map;
    if (text && *text && size) {
        memset(transfer_page, 0, sizeof(transfer_page));
        memcpy(transfer_page, text, smaller(old_size, size));
        return stage_page(0);
    }
    if (size >= old_size)
        return true;
    /* A later extension must see zeros even within the previously final block. */
    unsigned chunk = size / BLOCK_BYTES, prefix = size % BLOCK_BYTES;
    if (prefix && map->blocks[chunk]) {
        if (!read_page(map, chunk))
            return false;
        memset(transfer_page + prefix, 0, BLOCK_BYTES - prefix);
        if (!stage_page(chunk))
            return false;
    }
    for (unsigned i = chunk + (prefix != 0); i < FILE_BLOCKS; ++i) {
        pending_map.blocks[i] = 0;
        pending_map.checksums[i] = 0;
    }
    return true;
}

static bool truncate_stream(unsigned slot, unsigned size, uint32_t now)
{
    struct held_file *file = held_for(slot);
    struct extent extent = {.size = size};
    if (file) {
        begin_allocation();
        if (!load_map(&file->extent, &source_map) ||
            !stage_stream_resize(&source_map, file->extent.size ? NULL : file->text, file->size, size))
            return false;
        return publish_held_stream(file, extent);
    }
    struct namespace_state *ns = edit();
    const struct extent *old = &namespaces[active].extents[slot];
    return ns && load_map(old, &source_map) &&
           stage_stream_resize(&source_map, old->size ? NULL : store_files()[slot].text,
                               store_file_size(slot), size) &&
           publish_stream(ns, slot, extent, now);
}

bool store_stream_truncate(unsigned slot, unsigned size, uint32_t now)
{
    out_of_space = false;
    if (!mounted || write_failed || slot >= FILE_COUNT || size > FILE_MAX ||
        (!held_for(slot) && (!store_files()[slot].name[0] || store_directory(slot))))
        return false;
    if (store_stream_size(slot) == size || truncate_stream(slot, size, now))
        return true;
    return out_of_space && reclaim_for_write() && truncate_stream(slot, size, now);
}

#ifndef SOLIN_IMAGE_TOOL
bool store_sync(void)
{
    return mounted && !write_failed && block_sync();
}
#endif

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
    const uint8_t *extents = raw + image->count * sizeof(struct disk_file);
    const uint8_t *attrs = extents + image->count * sizeof(struct legacy_extent);
    for (unsigned i = 0; i < image->count; ++i) {
        struct disk_file file;
        struct legacy_attrs a;
        struct legacy_extent e;
        memcpy(&file, raw + i * sizeof(file), sizeof(file));
        memcpy(&a, attrs + i * sizeof(a), sizeof(a));
        memcpy(&e, extents + i * sizeof(e), sizeof(e));
        if (file.name[DISK_NAME_SIZE - 1] ||
            a.parent > image->count || a.reserved || (!large && a.regular_payload) ||
            e.bank > 1 || e.size > image->bank_bytes || (header.magic == TEXT_FORMAT && e.size))
            return false;
        memcpy(s->files[i].name, file.name, sizeof(file.name));
        memcpy(s->files[i].text, file.text, sizeof(file.text));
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
