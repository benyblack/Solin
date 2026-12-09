#include "procfs.h"
#include "fd.h"
#include "process_abi.h"
#include "pty.h"
#include "solin.h"
#include "user_abi.h"
#include <string.h>

enum node_kind {
    ROOT = PROCFS_ROOT, CPUINFO, LOADAVG, MEMINFO, STAT, UPTIME, SELF, THREAD_SELF, TTY, TTY_DRIVERS,
    PID_NAMESPACE,
    PID_DIR, PID_STAT, PID_STATM, PID_STATUS, PID_COMM, PID_CMDLINE, PID_EXE, PID_CWD,
    PID_TASK, PID_THREAD, PID_NS, PID_NS_LINK, PID_FD, PID_FD_LINK,
    DEV_ROOT = DEVFS_ROOT, DEV_NULL = DEVFS_NULL, DEV_URANDOM = DEVFS_URANDOM,
    DEV_TTY = DEVFS_TTY, DEV_PTMX = DEVFS_PTMX, DEV_PTS = DEVFS_PTS, DEV_PTS_SLAVE,
};

struct entry {
    const char *name;
    enum node_kind kind;
};

static const struct entry dev_entries[] = {
    {"null", DEV_NULL}, {"urandom", DEV_URANDOM}, {"tty", DEV_TTY}, {"ptmx", DEV_PTMX}, {"pts", DEV_PTS},
};
static const struct entry pts_entries[] = {{"ptmx", DEV_PTMX}};
static const struct entry root_entries[] = {
    {"cpuinfo", CPUINFO}, {"loadavg", LOADAVG}, {"meminfo", MEMINFO}, {"stat", STAT},
    {"uptime", UPTIME}, {"self", SELF}, {"thread-self", THREAD_SELF}, {"tty", TTY},
};
static const struct entry pid_entries[] = {
    {"stat", PID_STAT}, {"statm", PID_STATM}, {"status", PID_STATUS}, {"comm", PID_COMM},
    {"cmdline", PID_CMDLINE}, {"exe", PID_EXE}, {"cwd", PID_CWD}, {"ns", PID_NS}, {"fd", PID_FD},
    {"task", PID_TASK},
};
static const struct entry ns_entries[] = {{"pid", PID_NS_LINK}};
static const struct entry tty_entries[] = {{"drivers", TTY_DRIVERS}};

#define ENTRY_COUNT(entries) (sizeof(entries) / sizeof((entries)[0]))
#define NODE_SHIFT 8

static enum node_kind node_kind(procfs_node node)
{
    return node & ((1u << NODE_SHIFT) - 1);
}

static uint64_t node_pid(procfs_node node)
{
    return node >> NODE_SHIFT;
}

static procfs_node pid_node(uint64_t pid, enum node_kind kind)
{
    return (pid << NODE_SHIFT) | kind;
}

static bool parse_number(const char *text, uint64_t *pid)
{
    if (*text < '0' || *text > '9' || (*text == '0' && text[1]))
        return false;
    const uint64_t limit = UINT64_MAX >> NODE_SHIFT;
    uint64_t value = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9')
            return false;
        unsigned digit = *text - '0';
        if (value > (limit - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    *pid = value;
    return true;
}

static procfs_node parent_node(procfs_node node)
{
    switch (node_kind(node)) {
    case PID_THREAD: return pid_node(node_pid(node), PID_TASK);
    case PID_TASK:
    case PID_FD:
    case PID_NS: return pid_node(node_pid(node), PID_DIR);
    case DEV_PTS: return DEVFS_ROOT;
    default: return PROCFS_ROOT;
    }
}

procfs_node procfs_pts_node(const struct pty *terminal)
{
    return pid_node(pty_id(terminal), DEV_PTS_SLAVE);
}

struct pty *procfs_pts_terminal(procfs_node node)
{
    if (node_kind(node) != DEV_PTS_SLAVE)
        return NULL;
    struct pty *terminal = pty_find(node_pid(node));
    return pty_is_linux(terminal) ? terminal : NULL;
}

bool procfs_is_character(procfs_node node)
{
    return node == DEVFS_NULL || node == DEVFS_URANDOM || node == DEVFS_TTY ||
           node == DEVFS_PTMX || procfs_pts_terminal(node);
}

void procfs_owner(procfs_node node, uint32_t *uid, uint32_t *gid)
{
    enum node_kind kind = node_kind(node);
    uint64_t pid = node_pid(node);
    if (kind == PID_FD_LINK)
        procfs_process_owner(pid / SOLIN_FD_MAX, uid, gid);
    else if (kind >= PID_DIR && kind <= PID_FD)
        procfs_process_owner(pid, uid, gid);
}

long procfs_type(procfs_node node, enum procfs_type *type)
{
    enum node_kind kind = node_kind(node);
    if (node == DEVFS_ROOT || node == DEVFS_PTS) {
        *type = PROCFS_DIRECTORY;
        return 0;
    }
    if (procfs_is_character(node)) {
        *type = DEVFS_CHARACTER;
        return 0;
    }
    if (kind == PID_FD_LINK) {
        uint64_t key = node_pid(node);
        if (procfs_process_fd_path(key / SOLIN_FD_MAX, key % SOLIN_FD_MAX, NULL, 0) < 0)
            return SOLIN_FILE_MISSING;
        *type = PROCFS_SYMLINK;
        return 0;
    }
    if (kind < ROOT || kind > PID_FD)
        return SOLIN_FILE_MISSING;
    uint64_t pid = node_pid(node);
    if (kind >= PID_DIR ? !procfs_process_get(pid, NULL) : pid != 0)
        return SOLIN_FILE_MISSING;
    switch (kind) {
    case ROOT: case TTY: case PID_DIR: case PID_TASK: case PID_THREAD: case PID_NS: case PID_FD:
        *type = PROCFS_DIRECTORY;
        break;
    case SELF: case THREAD_SELF: case PID_EXE: case PID_CWD: case PID_NS_LINK:
        *type = PROCFS_SYMLINK;
        break;
    default:
        *type = PROCFS_FILE;
        break;
    }
    return 0;
}

static long require_directory(procfs_node dir)
{
    enum procfs_type type;
    long result = procfs_type(dir, &type);
    if (result < 0)
        return result;
    return type == PROCFS_DIRECTORY ? 0 : SOLIN_FILE_NOT_DIRECTORY;
}

static size_t directory_entries(enum node_kind kind, const struct entry **entries)
{
    switch (kind) {
    case DEV_ROOT: *entries = dev_entries; return ENTRY_COUNT(dev_entries);
    case DEV_PTS: *entries = pts_entries; return ENTRY_COUNT(pts_entries);
    case ROOT: *entries = root_entries; return ENTRY_COUNT(root_entries);
    case TTY: *entries = tty_entries; return ENTRY_COUNT(tty_entries);
    case PID_DIR: *entries = pid_entries; return ENTRY_COUNT(pid_entries);
    case PID_THREAD:
        /* Task directories expose the process fields without a nested "task" entry. */
        *entries = pid_entries;
        return ENTRY_COUNT(pid_entries) - 1;
    case PID_NS: *entries = ns_entries; return ENTRY_COUNT(ns_entries);
    default: *entries = NULL; return 0;
    }
}

long procfs_lookup(procfs_node dir, const char *name, bool follow, procfs_node *node)
{
    long result = require_directory(dir);
    if (result < 0)
        return result;
    if (!strcmp(name, ".")) {
        *node = dir;
        return 0;
    }
    if (!strcmp(name, "..")) {
        *node = parent_node(dir);
        return 0;
    }

    enum node_kind kind = node_kind(dir);
    const struct entry *entries;
    size_t count = directory_entries(kind, &entries);
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(name, entries[i].name))
            continue;
        enum node_kind child = entries[i].kind;
        uint64_t pid = node_pid(dir);
        if (follow && (child == SELF || child == THREAD_SELF)) {
            pid = process_current_pid();
            if (!pid)
                return SOLIN_FILE_MISSING;
            child = child == SELF ? PID_DIR : PID_THREAD;
        } else if (follow && child == PID_NS_LINK) {
            pid = 0;
            child = PID_NAMESPACE;
        }
        *node = pid_node(pid, child);
        return 0;
    }

    uint64_t index;
    if (!parse_number(name, &index))
        return SOLIN_FILE_MISSING;
    if (kind == ROOT && index && procfs_process_get(index, NULL))
        *node = pid_node(index, PID_DIR);
    else if (kind == PID_TASK && index == node_pid(dir))
        *node = pid_node(index, PID_THREAD);
    else if (kind == DEV_PTS && index < PTY_COUNT && pty_find_number(index))
        *node = procfs_pts_node(pty_find_number(index));
    else if (kind == PID_FD && index < SOLIN_FD_MAX &&
             procfs_process_fd_path(node_pid(dir), index, NULL, 0) >= 0)
        *node = pid_node(node_pid(dir) * SOLIN_FD_MAX + index, PID_FD_LINK);
    else
        return SOLIN_FILE_MISSING;
    return 0;
}

struct output {
    char *data;
    size_t size, capacity;
    bool overflow;
};

static void append_bytes(struct output *out, const char *text, size_t length)
{
    if (out->overflow || length > out->capacity - out->size) {
        out->overflow = true;
        return;
    }
    memcpy(out->data + out->size, text, length);
    out->size += length;
}

static void append(struct output *out, const char *text)
{
    append_bytes(out, text, strlen(text));
}

static void append_char(struct output *out, char value)
{
    append_bytes(out, &value, 1);
}

static void number(struct output *out, uint64_t value)
{
    char digits[20];
    size_t start = sizeof(digits);
    do {
        digits[--start] = '0' + value % 10;
        value /= 10;
    } while (value);
    append_bytes(out, digits + start, sizeof(digits) - start);
}

static void number_list(struct output *out, const uint64_t values[], size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (i)
            append(out, " ");
        number(out, values[i]);
    }
    append(out, "\n");
}

static void hundredths(struct output *out, uint64_t value)
{
    number(out, value / 100);
    append(out, ".");
    if (value % 100 < 10)
        append(out, "0");
    number(out, value % 100);
}

static void field(struct output *out, const char *label, uint64_t value, const char *suffix)
{
    append(out, label);
    number(out, value);
    append(out, suffix);
    append(out, "\n");
}

long procfs_readdir(procfs_node dir, uint64_t index, char name[NAME_SIZE], procfs_node *node)
{
    long result = require_directory(dir);
    if (result < 0)
        return result;
    if (index < 2) {
        memcpy(name, index ? ".." : ".", index + 2);
        *node = index ? parent_node(dir) : dir;
        return 1;
    }
    index -= 2;

    enum node_kind kind = node_kind(dir);
    const struct entry *entries;
    size_t count = directory_entries(kind, &entries);
    if (index < count) {
        const struct entry *entry = &entries[index];
        memcpy(name, entry->name, strlen(entry->name) + 1);
        *node = pid_node(node_pid(dir), entry->kind);
        return 1;
    }
    index -= count;

    if (kind == DEV_PTS || kind == PID_FD) {
        unsigned limit = kind == DEV_PTS ? PTY_COUNT : SOLIN_FD_MAX;
        for (unsigned slot = 0; slot < limit; ++slot) {
            if (kind == DEV_PTS) {
                struct pty *terminal = pty_find_number(slot);
                if (!terminal)
                    continue;
                *node = procfs_pts_node(terminal);
            } else {
                if (procfs_process_fd_path(node_pid(dir), slot, NULL, 0) < 0)
                    continue;
                *node = pid_node(node_pid(dir) * SOLIN_FD_MAX + slot, PID_FD_LINK);
            }
            if (!index) {
                struct output out = {.data = name, .capacity = NAME_SIZE - 1};
                number(&out, slot);
                name[out.size] = 0;
                return 1;
            }
            --index;
        }
        return 0;
    }

    uint64_t pid = 0;
    if (kind == ROOT) {
        for (unsigned slot = 0; slot < SOLIN_PROCESS_MAX; ++slot) {
            uint64_t candidate = procfs_process_pid(slot);
            if (!candidate)
                continue;
            if (!index) {
                pid = candidate;
                break;
            }
            --index;
        }
    } else if (kind == PID_TASK && !index) {
        pid = node_pid(dir);
    }
    if (!pid)
        return 0;

    struct output out = {.data = name, .capacity = NAME_SIZE - 1};
    number(&out, pid);
    if (out.overflow)
        return SOLIN_FILE_BUFFER_SMALL;
    name[out.size] = '\0';
    *node = pid_node(pid, kind == ROOT ? PID_DIR : PID_THREAD);
    return 1;
}

static uint64_t clock_ticks(uint64_t ticks)
{
    uint64_t frequency = timer_frequency();
    return ticks / frequency * PROCFS_CLOCK_TICKS +
           ticks % frequency * PROCFS_CLOCK_TICKS / frequency;
}

static uint64_t ticks_from_millis(uint64_t milliseconds)
{
    return milliseconds / (1000 / PROCFS_CLOCK_TICKS);
}

static void render_cpu(struct output *out, const char *label,
                       uint64_t user, uint64_t system, uint64_t idle)
{
    append(out, label);
    const uint64_t times[] = {user, 0, system, idle, 0, 0, 0, 0, 0, 0};
    number_list(out, times, ENTRY_COUNT(times));
}

static void render_system(enum node_kind kind, struct output *out)
{
    switch (kind) {
    case CPUINFO:
        for (unsigned i = 0; i < process_cpu_count(); ++i)
            field(out, "processor\t: ", i, "\nCPU architecture: 8\n\n");
        return;
    case MEMINFO: {
        struct solin_memory_info info;
        memory_info(&info);
        /* Process backing is reserved at boot, with individual pages claimed on demand. */
        uint64_t free_kib = info.free_kib + procfs_unused_process_kib();
        field(out, "MemTotal:       ", info.total_kib, " kB");
        field(out, "MemFree:        ", free_kib, " kB");
        field(out, "MemAvailable:   ", free_kib, " kB");
        append(out, "Buffers:        0 kB\nCached:         0 kB\nShmem:          0 kB\n"
                    "SwapTotal:      0 kB\nSwapFree:       0 kB\n");
        return;
    }
    case TTY_DRIVERS:
        append(out, "solin-console        /dev/console    5       1 system\n");
        return;
    case PID_NAMESPACE:
        return;
    default:
        break;
    }

    struct procfs_system_info info;
    procfs_system_get(&info);
    uint64_t user = 0, system = 0, idle = 0;
    for (unsigned i = 0; i < info.cpu_count; ++i) {
        user += info.cpu[i].user_ticks;
        system += info.cpu[i].system_ticks;
        idle += info.cpu[i].idle_ticks;
    }
    if (kind == STAT) {
        render_cpu(out, "cpu  ", clock_ticks(user), clock_ticks(system), clock_ticks(idle));
        for (unsigned i = 0; i < info.cpu_count; ++i) {
            char label[] = "cpu0 ";
            label[3] += i;
            render_cpu(out, label, clock_ticks(info.cpu[i].user_ticks),
                       clock_ticks(info.cpu[i].system_ticks), clock_ticks(info.cpu[i].idle_ticks));
        }
        field(out, "btime ", info.boot_time, "");
        field(out, "processes ", info.last_pid, "");
        field(out, "procs_running ", info.runnable, "");
        field(out, "procs_blocked ", 0, "");
    } else if (kind == LOADAVG) {
        for (unsigned i = 0; i < ENTRY_COUNT(info.load); ++i) {
            hundredths(out, (info.load[i] * 100 + PROCFS_LOAD_SCALE / 2) / PROCFS_LOAD_SCALE);
            append(out, " ");
        }
        number(out, info.runnable);
        append(out, "/");
        number(out, info.processes);
        append(out, " ");
        number(out, info.last_pid);
        append(out, "\n");
    } else if (kind == UPTIME) {
        hundredths(out, clock_ticks(info.elapsed_ticks));
        append(out, " ");
        hundredths(out, clock_ticks(idle));
        append(out, "\n");
    }
}

static void render_process_stat(struct output *out, uint64_t pid, const struct procfs_process_info *p)
{
    number(out, pid);
    append(out, " (");
    append(out, p->name);
    append(out, ") ");
    append_char(out, p->state);
    append(out, " ");

    uint64_t tty = p->tty_device ? p->tty_device : p->terminal ? (5u << 8) | 1 : 0;
    const uint64_t identity[] = {p->parent, p->group, p->session, tty};
    for (size_t i = 0; i < ENTRY_COUNT(identity); ++i) {
        number(out, identity[i]);
        append(out, " ");
    }
    if (p->terminal)
        number(out, p->foreground_group);
    else
        append(out, "-1");
    append(out, " ");

    /* Linux stat columns 9 through 52, with CPU and start times in USER_HZ. */
    const uint64_t fields[52 - 8] = {
        [14 - 9] = clock_ticks(p->user_ticks), [15 - 9] = clock_ticks(p->system_ticks),
        [18 - 9] = 20, [20 - 9] = 1, [22 - 9] = ticks_from_millis(p->started_ms),
        [23 - 9] = (uint64_t)p->virtual_pages * SOLIN_PAGE_SIZE, [24 - 9] = p->resident_pages,
        [25 - 9] = UINT64_MAX, [38 - 9] = 17,
    };
    number_list(out, fields, ENTRY_COUNT(fields));
}

static void render_process(enum node_kind kind, uint64_t pid, const struct procfs_process_info *p,
                           struct output *out)
{
    switch (kind) {
    case PID_STAT:
        render_process_stat(out, pid, p);
        break;
    case PID_STATM: {
        const uint64_t values[] = {p->virtual_pages, p->resident_pages, 0, p->text_pages, 0,
                                   p->data_pages, 0};
        number_list(out, values, ENTRY_COUNT(values));
        break;
    }
    case PID_COMM:
        append(out, p->name);
        append(out, "\n");
        break;
    case PID_STATUS:
        append(out, "Name:\t");
        append(out, p->name);
        append(out, "\nState:\t");
        append_char(out, p->state);
        append(out, "\n");
        field(out, "Tgid:\t", pid, "");
        field(out, "Pid:\t", pid, "");
        field(out, "PPid:\t", p->parent, "");
        append(out, "Uid:");
        for (unsigned i = 0; i < 4; ++i) {
            append_char(out, '\t');
            number(out, p->uid[i == 3 ? 1 : i]);
        }
        append(out, "\nGid:");
        for (unsigned i = 0; i < 4; ++i) {
            append_char(out, '\t');
            number(out, p->gid[i == 3 ? 1 : i]);
        }
        append(out, "\nThreads:\t1\n");
        field(out, "NSpid:\t", pid, "");
        field(out, "VmSize:\t", (uint64_t)p->virtual_pages * (SOLIN_PAGE_SIZE / 1024), " kB");
        field(out, "VmRSS:\t", (uint64_t)p->resident_pages * (SOLIN_PAGE_SIZE / 1024), " kB");
        field(out, "voluntary_ctxt_switches:\t", p->voluntary_switches, "");
        field(out, "nonvoluntary_ctxt_switches:\t", p->involuntary_switches, "");
        break;
    default:
        break;
    }
}

static size_t copy_slice(const char *source, size_t size, void *target, size_t count, uint64_t offset)
{
    if (!count || offset >= size)
        return 0;
    if (count > size - offset)
        count = size - offset;
    memcpy(target, source + offset, count);
    return count;
}

long procfs_read(procfs_node node, void *buffer, size_t count, uint64_t offset)
{
    enum procfs_type type;
    long result = procfs_type(node, &type);
    if (result < 0)
        return result;
    if (type != PROCFS_FILE)
        return type == PROCFS_DIRECTORY ? SOLIN_FILE_IS_DIRECTORY : SOLIN_FILE_INVALID;

    enum node_kind kind = node_kind(node);
    uint64_t pid = node_pid(node);
    if (kind == PID_CMDLINE)
        return procfs_process_can_inspect(pid) ?
            (long)procfs_process_cmdline(pid, buffer, count, offset) : SOLIN_FILE_MISSING;

    /* Each generated record has fixed labels and at most 52 integer fields. */
    char content[2048];
    struct output out = {.data = content, .capacity = sizeof(content)};
    if (pid) {
        struct procfs_process_info info;
        if (!procfs_process_get(pid, &info))
            return SOLIN_FILE_MISSING;
        render_process(kind, pid, &info, &out);
    } else {
        render_system(kind, &out);
    }
    return out.overflow ? SOLIN_FILE_BUFFER_SMALL : (long)copy_slice(content, out.size, buffer, count, offset);
}

long procfs_store_path(unsigned slot, char *buffer, size_t count)
{
    if (slot == ROOT_SLOT)
        return copy_slice("/", 1, buffer, count, 0);
    const struct file *files = store_files();
    size_t size = 0;
    for (unsigned part = slot; part != ROOT_SLOT; part = store_parent(part)) {
        if (part >= FILE_COUNT || !files[part].name[0])
            return SOLIN_FILE_MISSING;
        size += strlen(files[part].name) + 1;
    }
    size_t position = size;
    for (unsigned part = slot; part != ROOT_SLOT; part = store_parent(part)) {
        size_t length = strlen(files[part].name);
        position -= length;
        if (position < count)
            copy_slice(files[part].name, length, buffer + position, count - position, 0);
        --position;
        if (position < count)
            buffer[position] = '/';
    }
    return size < count ? size : count;
}

long procfs_readlink(procfs_node node, char *buffer, size_t count)
{
    enum procfs_type type;
    long result = procfs_type(node, &type);
    if (result < 0)
        return result;
    if (type != PROCFS_SYMLINK)
        return SOLIN_FILE_INVALID;

    enum node_kind kind = node_kind(node);
    if (kind == PID_FD_LINK) {
        uint64_t key = node_pid(node);
        return procfs_process_fd_path(key / SOLIN_FD_MAX, key % SOLIN_FD_MAX, buffer, count);
    }
    if (kind == PID_NS_LINK) {
        char target[32];
        struct output out = {.data = target, .capacity = sizeof(target)};
        append(&out, "pid:[");
        number(&out, PROCFS_INODE_BASE + PID_NAMESPACE);
        append(&out, "]");
        return out.overflow ? SOLIN_FILE_BUFFER_SMALL : (long)copy_slice(target, out.size, buffer, count, 0);
    }
    if (kind == SELF || kind == THREAD_SELF) {
        uint64_t pid = process_current_pid();
        if (!pid)
            return SOLIN_FILE_MISSING;
        char target[48];
        struct output out = {.data = target, .capacity = sizeof(target)};
        number(&out, pid);
        if (kind == THREAD_SELF) {
            append(&out, "/task/");
            number(&out, pid);
        }
        return out.overflow ? SOLIN_FILE_BUFFER_SMALL : (long)copy_slice(target, out.size, buffer, count, 0);
    }

    struct procfs_process_info info;
    if (!procfs_process_can_inspect(node_pid(node)) || !procfs_process_get(node_pid(node), &info))
        return SOLIN_FILE_MISSING;
    return procfs_store_path(kind == PID_CWD ? info.cwd : info.executable, buffer, count);
}
