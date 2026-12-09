#ifndef SOLIN_EDITOR_SFTP_H
#define SOLIN_EDITOR_SFTP_H

#include "mpv_sftp_abi.h"

/* SFTP v3 over the stock OpenSSH client's subsystem channel. Only the server
   name reaches the fixed shell invocation. Paths and contents are packet data. */
enum {
    SFTP_NAME_MAX = 128, SFTP_COMPONENT_MAX = 256, SFTP_PATH_MAX = 1024,
    SFTP_PACKET_MAX = 256 * 1024, SFTP_CHUNK = 8192,
    SFTP_MOVIE_READAHEAD = 128 * 1024,
    SFTP_INIT = 1, SFTP_VERSION, SFTP_OPEN, SFTP_CLOSE, SFTP_READ, SFTP_WRITE,
    SFTP_LSTAT, SFTP_FSTAT, SFTP_SETSTAT, SFTP_FSETSTAT, SFTP_OPENDIR, SFTP_READDIR,
    SFTP_REMOVE, SFTP_REALPATH = 16, SFTP_STATUS = 101, SFTP_HANDLE, SFTP_DATA, SFTP_NAME, SFTP_ATTRS,
    SFTP_EXTENDED = 200,
    SFTP_ATTR_SIZE = 1, SFTP_ATTR_OWNER = 2, SFTP_ATTR_MODE = 4, SFTP_ATTR_TIMES = 8,
    SFTP_ATTR_EXTENDED = 0x80000000u,
    SFTP_MODE_TYPE = 0170000, SFTP_MODE_FILE = 0100000, SFTP_MODE_DIR = 0040000,
    SFTP_MODE_PERMISSIONS = 07777,
    SFTP_READ_FLAG = 1, SFTP_WRITE_FLAG = 2, SFTP_CREATE_FLAG = 8, SFTP_EXCLUSIVE_FLAG = 32,
    SFTP_OK = 0, SFTP_EOF = 1,
    SFTP_LIST = 1, SFTP_LOAD, SFTP_SAVE, SFTP_PLAY, SFTP_HOME,
    SFTP_FAILED = -100, SFTP_CONNECT_FAILED, SFTP_UNSUPPORTED, SFTP_CHANGED,
    SFTP_CANCELLED, SFTP_PROTOCOL_ERROR, SFTP_OUTCOME_UNKNOWN, SFTP_PLAYER_FAILED,
};

struct sftp_request {
    unsigned operation, first, rows, size, expected_size;
};
struct sftp_response {
    int result;
    unsigned bytes;
};
struct files_row {
    unsigned kind;
    char name[SFTP_COMPONENT_MAX];
};
struct sftp_attrs {
    unsigned flags, uid, gid, mode, mtime;
    uint64_t size;
};
struct sftp_handle {
    unsigned size;
    char bytes[256];
};
struct sftp_client {
    int input, output;
    unsigned serial, offset, used;
    unsigned char *packet;
    bool valid, posix_rename, fsync;
};

static bool sftp_io(int fd, void *memory, unsigned size, bool writing)
{
    char *bytes = memory;
    while (size) {
        long count = writing ? fd_write(fd, bytes, size) : fd_read(fd, bytes, size);
        if (count <= 0)
            return false;
        size -= (unsigned)count;
        bytes += count;
    }
    return true;
}

static bool sftp_alphanumeric(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool sftp_authority_valid(const char *authority)
{
    if (length(authority) >= SFTP_NAME_MAX)
        return false;
    const char *p = authority;
    if (!sftp_alphanumeric(*p) && *p != '_')
        return false;
    while (sftp_alphanumeric(*p) || *p == '_' || *p == '-' || *p == '.')
        ++p;
    if (*p++ != '@' || !sftp_alphanumeric(*p))
        return false;
    while (sftp_alphanumeric(*p) || *p == '.' || *p == '-')
        ++p;
    if (!sftp_alphanumeric(p[-1]))
        return false;
    if (*p == ':') {
        unsigned port = 0;
        for (++p; *p >= '0' && *p <= '9'; ++p) {
            port = port * 10 + (unsigned)(*p - '0');
            if (port > 65535)
                return false;
        }
        if (!port)
            return false;
    }
    return !*p;
}

static long sftp_ssh(const char *authority, struct sftp_client *s)
{
    const char prefix[] = "exec /bin/ssh -F/dev/null -oBatchMode=yes -oStrictHostKeyChecking=yes "
        "-oUserKnownHostsFile=/home/dev/.ssh/known_hosts -oGlobalKnownHostsFile=/dev/null "
        "-oIdentitiesOnly=yes -oIdentityAgent=none -oUpdateHostKeys=no -oConnectTimeout=8 "
        "-oIPQoS=none -oTCPKeepAlive=no -i/home/dev/.ssh/id_ed25519 -Ts ssh://";
    char command[sizeof(prefix) + SFTP_NAME_MAX + sizeof(" sftp")];
    unsigned address_size = length(authority);
    copy(command, prefix, sizeof(prefix) - 1);
    copy(command + sizeof(prefix) - 1, authority, address_size);
    copy(command + sizeof(prefix) - 1 + address_size, " sftp", sizeof(" sftp"));

    int in[2], out[2];
    if (fd_pipe(in) < 0)
        return SFTP_CONNECT_FAILED;
    if (fd_pipe(out) < 0) {
        fd_close(in[0]);
        fd_close(in[1]);
        return SFTP_CONNECT_FAILED;
    }
    const char *args[] = {"busybox", "su", "-s", "/bin/dash", "-", "dev", "-c", command};
    /* Keep SSH diagnostics off the workstation console. The GUI reports
       connection failures and the enrolled identity the user should check. */
    struct solin_spawn_options options = {.input_fd = in[0], .output_fd = out[1], .error_fd = -1};
    long pid = process_spawn("/bin/busybox", sizeof(args) / sizeof(*args), args, &options);
    fd_close(in[0]);
    fd_close(out[1]);
    if (pid < 0) {
        fd_close(in[1]);
        fd_close(out[0]);
        return SFTP_CONNECT_FAILED;
    }
    s->input = out[0];
    s->output = in[1];
    return pid;
}

static void sftp_put32(unsigned char *p, unsigned value)
{
    p[0] = value >> 24;
    p[1] = value >> 16;
    p[2] = value >> 8;
    p[3] = value;
}

static unsigned sftp_get32(const unsigned char *p)
{
    return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

static void sftp_uint(struct sftp_client *s, unsigned value)
{
    sftp_put32(s->packet + s->used, value);
    s->used += 4;
}

static void sftp_blob(struct sftp_client *s, const char *bytes, unsigned size)
{
    sftp_uint(s, size);
    copy((char *)s->packet + s->used, bytes, size);
    s->used += size;
}

static void sftp_string(struct sftp_client *s, const char *value)
{
    sftp_blob(s, value, length(value));
}

static const unsigned char *sftp_take(struct sftp_client *s, unsigned size)
{
    if (!s->valid || size > s->used - s->offset) {
        s->valid = false;
        return NULL;
    }
    const unsigned char *start = s->packet + s->offset;
    s->offset += size;
    return start;
}

static unsigned sftp_read_uint(struct sftp_client *s)
{
    const unsigned char *bytes = sftp_take(s, 4);
    return bytes ? sftp_get32(bytes) : 0;
}

static const char *sftp_read_blob(struct sftp_client *s, unsigned *size)
{
    *size = sftp_read_uint(s);
    return (const char *)sftp_take(s, *size);
}

static bool sftp_matches(const char *bytes, unsigned size, const char *value)
{
    return bytes && size == length(value) && !memcmp(bytes, value, size);
}

static void sftp_begin(struct sftp_client *s, unsigned type)
{
    s->packet[4] = type;
    s->used = 5;
    sftp_uint(s, type == SFTP_INIT ? 3 : ++s->serial);
}

static int sftp_exchange(struct sftp_client *s)
{
    sftp_put32(s->packet, s->used - 4);
    s->offset = 0;
    s->valid = false;
    if (!sftp_io(s->output, s->packet, s->used, true) ||
        !sftp_io(s->input, s->packet, 4, false))
        return SFTP_PROTOCOL_ERROR;
    s->used = sftp_get32(s->packet);
    if (s->used < 5 || s->used > SFTP_PACKET_MAX ||
        !sftp_io(s->input, s->packet, s->used, false))
        return SFTP_PROTOCOL_ERROR;
    s->valid = true;
    s->offset = 1;
    return s->packet[0];
}

static bool sftp_handshake(struct sftp_client *s)
{
    sftp_begin(s, SFTP_INIT);
    if (sftp_exchange(s) != SFTP_VERSION || sftp_read_uint(s) != 3)
        return false;
    while (s->offset < s->used && s->valid) {
        unsigned name_size, value_size;
        const char *name = sftp_read_blob(s, &name_size);
        const char *value = sftp_read_blob(s, &value_size);
        if (sftp_matches(value, value_size, "1")) {
            s->posix_rename |= sftp_matches(name, name_size, "posix-rename@openssh.com");
            s->fsync |= sftp_matches(name, name_size, "fsync@openssh.com");
        }
    }
    return s->valid;
}

static int sftp_reply(struct sftp_client *s)
{
    int type = sftp_exchange(s);
    if (type < 0 || sftp_read_uint(s) != s->serial)
        return SFTP_PROTOCOL_ERROR;
    return type;
}

static int sftp_status(struct sftp_client *s, int type)
{
    if (type != SFTP_STATUS)
        return SFTP_PROTOCOL_ERROR;
    unsigned code = sftp_read_uint(s);
    if (!s->valid)
        return SFTP_PROTOCOL_ERROR;
    switch (code) {
    case SFTP_OK: return 0;
    case SFTP_EOF: return 1;
    case 2: return SOLIN_FILE_MISSING;
    case 3: return SFTP_FAILED;
    default: return SFTP_FAILED;
    }
}

static int sftp_expect_status(struct sftp_client *s)
{
    int result = sftp_status(s, sftp_reply(s));
    return result > 0 ? SFTP_PROTOCOL_ERROR : result;
}

static struct sftp_attrs sftp_attributes(struct sftp_client *s)
{
    struct sftp_attrs attr = {.flags = sftp_read_uint(s)};
    if (attr.flags & SFTP_ATTR_SIZE) {
        uint64_t high = sftp_read_uint(s);
        attr.size = (high << 32) | sftp_read_uint(s);
    }
    if (attr.flags & SFTP_ATTR_OWNER) {
        attr.uid = sftp_read_uint(s);
        attr.gid = sftp_read_uint(s);
    }
    if (attr.flags & SFTP_ATTR_MODE)
        attr.mode = sftp_read_uint(s);
    if (attr.flags & SFTP_ATTR_TIMES) {
        sftp_take(s, 4);
        attr.mtime = sftp_read_uint(s);
    }
    if (attr.flags & SFTP_ATTR_EXTENDED) {
        unsigned count = sftp_read_uint(s);
        unsigned size;
        while (count-- && s->valid) {
            sftp_read_blob(s, &size);
            sftp_read_blob(s, &size);
        }
    }
    return attr;
}

static int sftp_read_handle(struct sftp_client *s, struct sftp_handle *handle)
{
    int type = sftp_reply(s);
    if (type != SFTP_HANDLE) {
        int result = sftp_status(s, type);
        return result < 0 ? result : SFTP_PROTOCOL_ERROR;
    }
    unsigned size;
    const char *bytes = sftp_read_blob(s, &size);
    if (!bytes || !size || size > sizeof(handle->bytes))
        return SFTP_PROTOCOL_ERROR;
    copy(handle->bytes, bytes, size);
    handle->size = size;
    return 0;
}

static int sftp_close(struct sftp_client *s, const struct sftp_handle *handle)
{
    sftp_begin(s, SFTP_CLOSE);
    sftp_blob(s, handle->bytes, handle->size);
    return sftp_expect_status(s);
}

static bool sftp_entry(const char *name, unsigned size)
{
    if (!name || !size || size >= SFTP_COMPONENT_MAX || name[0] == '.')
        return false;
    for (unsigned i = 0; i < size; ++i)
        if ((unsigned char)name[i] < ' ' || name[i] == 127 || name[i] == '/')
            return false;
    return true;
}

static int sftp_home(struct sftp_client *s, char path[SFTP_PATH_MAX])
{
    sftp_begin(s, SFTP_REALPATH);
    sftp_string(s, ".");
    int type = sftp_reply(s);
    if (type != SFTP_NAME) {
        int result = sftp_status(s, type);
        return result < 0 ? result : SFTP_PROTOCOL_ERROR;
    }
    if (sftp_read_uint(s) != 1)
        return SFTP_PROTOCOL_ERROR;
    unsigned size;
    const char *name = sftp_read_blob(s, &size);
    if (!name || !size || size >= SFTP_PATH_MAX || name[0] != '/')
        return SFTP_PROTOCOL_ERROR;
    for (unsigned i = 0; i < size; ++i)
        if ((unsigned char)name[i] < ' ' || name[i] == 127)
            return SFTP_PROTOCOL_ERROR;
    while (size > 1 && name[size - 1] == '/')
        --size;
    memset(path, 0, SFTP_PATH_MAX);
    copy(path, name, size);
    return 0;
}

static int sftp_list(struct sftp_client *s, const char *path, unsigned first,
                     unsigned capacity, struct files_row *rows)
{
    struct sftp_handle handle;
    sftp_begin(s, SFTP_OPENDIR);
    sftp_string(s, path);
    int status = sftp_read_handle(s, &handle);
    if (status < 0)
        return status;
    unsigned seen = 0, count = 0;
    do {
        sftp_begin(s, SFTP_READDIR);
        sftp_blob(s, handle.bytes, handle.size);
        int type = sftp_reply(s);
        if (type != SFTP_NAME) {
            status = sftp_status(s, type);
            if (!status)
                status = SFTP_PROTOCOL_ERROR;
            break;
        }
        unsigned entries = sftp_read_uint(s);
        if (!entries) {
            status = SFTP_PROTOCOL_ERROR;
            break;
        }
        while (entries-- && s->valid && count < capacity) {
            unsigned size, ignored;
            const char *name = sftp_read_blob(s, &size);
            sftp_read_blob(s, &ignored); /* Human-readable long name. */
            struct sftp_attrs attr = sftp_attributes(s);
            unsigned kind = attr.mode & SFTP_MODE_TYPE;
            if (!sftp_entry(name, size) || (kind != SFTP_MODE_FILE && kind != SFTP_MODE_DIR))
                continue;
            if (seen++ < first)
                continue;
            rows[count].kind = kind == SFTP_MODE_DIR ? SOLIN_FILE_DIRECTORY : SOLIN_FILE_DATA;
            copy(rows[count].name, name, size);
            rows[count++].name[size] = 0;
        }
        if (!s->valid)
            status = SFTP_PROTOCOL_ERROR;
    } while (!status && count < capacity);
    int closed = sftp_close(s, &handle);
    return status < 0 ? status : closed < 0 ? closed : (int)count;
}

static int sftp_file_attrs(struct sftp_client *s, const char *path,
                           const struct sftp_handle *handle, struct sftp_attrs *attrs,
                           unsigned required)
{
    sftp_begin(s, handle ? SFTP_FSTAT : SFTP_LSTAT);
    if (handle)
        sftp_blob(s, handle->bytes, handle->size);
    else
        sftp_string(s, path);
    int type = sftp_reply(s);
    if (type != SFTP_ATTRS) {
        int result = sftp_status(s, type);
        return result < 0 ? result : SFTP_PROTOCOL_ERROR;
    }
    *attrs = sftp_attributes(s);
    required |= SFTP_ATTR_MODE;
    if (!s->valid)
        return SFTP_PROTOCOL_ERROR;
    if ((attrs->flags & required) != required || (attrs->mode & SFTP_MODE_TYPE) != SFTP_MODE_FILE)
        return SFTP_UNSUPPORTED;
    return 0;
}

static bool sftp_same_file(const struct sftp_attrs *a, const struct sftp_attrs *b)
{
    return a->uid == b->uid && a->gid == b->gid && a->mode == b->mode && a->mtime == b->mtime;
}

static int sftp_open(struct sftp_client *s, const char *path, unsigned flags,
                     struct sftp_handle *handle)
{
    sftp_begin(s, SFTP_OPEN);
    sftp_string(s, path);
    sftp_uint(s, flags);
    sftp_uint(s, flags == SFTP_READ_FLAG ? 0 : SFTP_ATTR_MODE);
    if (flags != SFTP_READ_FLAG)
        sftp_uint(s, 0600);
    return sftp_read_handle(s, handle);
}

/* Returns the validated data length and borrows the packet until the next request. */
static int sftp_read_at(struct sftp_client *s, const struct sftp_handle *handle,
                        uint64_t offset, unsigned requested, const char **data)
{
    sftp_begin(s, SFTP_READ);
    sftp_blob(s, handle->bytes, handle->size);
    sftp_uint(s, offset >> 32);
    sftp_uint(s, (unsigned)offset);
    sftp_uint(s, requested);
    int type = sftp_reply(s);
    if (type != SFTP_DATA) {
        int status = sftp_status(s, type);
        return status == SFTP_EOF ? 0 : status < 0 ? status : SFTP_PROTOCOL_ERROR;
    }
    unsigned size;
    *data = sftp_read_blob(s, &size);
    return *data && size && size <= requested ? (int)size : SFTP_PROTOCOL_ERROR;
}

static int sftp_read_file(struct sftp_client *s, const char *path, char *bytes,
                          unsigned capacity, struct sftp_attrs *attrs)
{
    struct sftp_attrs initial;
    int status = sftp_file_attrs(s, path, NULL, &initial, SFTP_ATTR_OWNER);
    if (status < 0)
        return status;
    struct sftp_handle handle;
    status = sftp_open(s, path, SFTP_READ_FLAG, &handle);
    if (status < 0)
        return status;
    status = sftp_file_attrs(s, path, &handle, attrs, SFTP_ATTR_OWNER);
    if (!status && !sftp_same_file(&initial, attrs))
        status = SFTP_CHANGED;
    unsigned offset = 0;
    while (!status) {
        const char *data;
        int size = sftp_read_at(s, &handle, offset, SFTP_CHUNK, &data);
        if (size <= 0) {
            status = size;
            break;
        }
        if ((unsigned)size > capacity - offset) {
            status = SOLIN_FILE_BUFFER_SMALL;
        } else {
            copy(bytes + offset, data, size);
            offset += size;
        }
    }
    int closed = sftp_close(s, &handle);
    return status < 0 ? status : closed < 0 ? closed : (int)offset;
}

static bool sftp_cancelled(void)
{
    char unused;
    return fd_read(0, &unused, 1) != SOLIN_FD_WOULD_BLOCK;
}

static int sftp_write_stage(struct sftp_client *s, const struct sftp_handle *handle,
                            const struct sftp_attrs *original, const char *bytes, unsigned size)
{
    for (unsigned offset = 0; offset < size;) {
        if (sftp_cancelled())
            return SFTP_CANCELLED;
        unsigned chunk = size - offset < SFTP_CHUNK ? size - offset : SFTP_CHUNK;
        sftp_begin(s, SFTP_WRITE);
        sftp_blob(s, handle->bytes, handle->size);
        sftp_uint(s, 0);
        sftp_uint(s, offset);
        sftp_blob(s, bytes + offset, chunk);
        int status = sftp_expect_status(s);
        if (status < 0)
            return status;
        offset += chunk;
    }
    struct sftp_attrs staged;
    int status = sftp_file_attrs(s, NULL, handle, &staged, SFTP_ATTR_OWNER);
    if (status < 0)
        return status;
    if (staged.uid != original->uid || staged.gid != original->gid)
        return SFTP_UNSUPPORTED;
    if (staged.mode != original->mode) {
        sftp_begin(s, SFTP_FSETSTAT);
        sftp_blob(s, handle->bytes, handle->size);
        sftp_uint(s, SFTP_ATTR_MODE);
        sftp_uint(s, original->mode & SFTP_MODE_PERMISSIONS);
        status = sftp_expect_status(s);
        if (status < 0)
            return status;
        status = sftp_file_attrs(s, NULL, handle, &staged, SFTP_ATTR_OWNER);
        if (status < 0 || staged.mode != original->mode)
            return status < 0 ? status : SFTP_UNSUPPORTED;
    }
    if (s->fsync) {
        sftp_begin(s, SFTP_EXTENDED);
        sftp_string(s, "fsync@openssh.com");
        sftp_blob(s, handle->bytes, handle->size);
        status = sftp_expect_status(s);
    }
    return status;
}

static int sftp_compare(struct sftp_client *s, const char *path, const char *expected,
                        unsigned expected_size, char *scratch, struct sftp_attrs *attrs)
{
    int result = sftp_read_file(s, path, scratch, expected_size, attrs);
    if (result == SOLIN_FILE_BUFFER_SMALL || result == SOLIN_FILE_MISSING ||
        (result >= 0 && ((unsigned)result != expected_size || memcmp(scratch, expected, expected_size))))
        return SFTP_CHANGED;
    return result < 0 ? result : 0;
}

static int sftp_save_file(struct sftp_client *s, const char *path, const char *bytes, unsigned size,
                          const char *expected, unsigned expected_size, char *scratch)
{
    if (!s->posix_rename)
        return SFTP_UNSUPPORTED;
    struct sftp_attrs original, current;
    int status = sftp_compare(s, path, expected, expected_size, scratch, &original);
    if (status < 0 || sftp_cancelled())
        return status < 0 ? status : SFTP_CANCELLED;

    char stage[SFTP_PATH_MAX + 32];
    unsigned prefix = base_name(path) - path;
    const char staging_name[] = ".solin-edit-0000000000000000";
    copy(stage, path, prefix);
    copy(stage + prefix, staging_name, sizeof(staging_name));
    unsigned long id = system_uptime_ms();
    for (unsigned i = 0; i < 16; ++i)
        stage[prefix + sizeof(staging_name) - 2 - i] = "0123456789abcdef"[(id >> (4 * i)) & 15u];
    struct sftp_handle handle;
    status = sftp_open(s, stage, SFTP_WRITE_FLAG | SFTP_CREATE_FLAG | SFTP_EXCLUSIVE_FLAG, &handle);
    if (status < 0)
        return status;
    status = sftp_write_stage(s, &handle, &original, bytes, size);
    int closed = sftp_close(s, &handle);
    if (!status)
        status = closed;
    if (!status)
        status = sftp_compare(s, path, expected, expected_size, scratch, &current);
    if (!status && !sftp_same_file(&original, &current))
        status = SFTP_CHANGED;
    if (!status && sftp_cancelled())
        status = SFTP_CANCELLED;
    if (!status) {
        sftp_begin(s, SFTP_EXTENDED);
        sftp_string(s, "posix-rename@openssh.com");
        sftp_string(s, stage);
        sftp_string(s, path);
        status = sftp_expect_status(s);
        if (!status)
            return 0;
        if (status == SFTP_PROTOCOL_ERROR)
            return SFTP_OUTCOME_UNKNOWN;
    }
    sftp_begin(s, SFTP_REMOVE);
    sftp_string(s, stage);
    sftp_expect_status(s);
    return status;
}

static int sftp_start_player(struct sftp_client *s, const char *path)
{
    struct sftp_handle handle;
    int status = sftp_open(s, path, SFTP_READ_FLAG, &handle);
    if (status < 0)
        return status;

    struct sftp_attrs attrs;
    status = sftp_file_attrs(s, NULL, &handle, &attrs, SFTP_ATTR_SIZE);
    if (!status && (!attrs.size || attrs.size > (UINT64_MAX >> 1)))
        status = SFTP_UNSUPPORTED;
    if (!status && sftp_cancelled())
        status = SFTP_CANCELLED;
    if (status < 0) {
        sftp_close(s, &handle);
        return status;
    }

    int requests[2], replies[2];
    if (fd_pipe(requests) < 0) {
        sftp_close(s, &handle);
        return SFTP_PLAYER_FAILED;
    }
    if (fd_pipe(replies) < 0) {
        fd_close(requests[0]);
        fd_close(requests[1]);
        sftp_close(s, &handle);
        return SFTP_PLAYER_FAILED;
    }
    const char title_option[] = "--force-media-title=";
    char title[sizeof(title_option) + SFTP_COMPONENT_MAX];
    const char *name = base_name(path);
    copy(title, title_option, sizeof(title_option) - 1);
    copy(title + sizeof(title_option) - 1, name, length(name) + 1);
    const char *args[] = {"/bin/mpv", "--terminal=no", "--idle=no", "--force-window=immediate",
                          "--autoload-files=no", "--access-references=no",
                          "--sws-scaler=fast-bilinear", "--sws-fast=yes",
                          "--demuxer-max-bytes=8MiB", "--demuxer-max-back-bytes=2MiB",
                          title, "solin-sftp://media"};
    const struct solin_spawn_options options = {
        .input_fd = replies[0], .output_fd = requests[1], .error_fd = 2,
    };
    long pid = desktop_xserver_ready() ?
               desktop_spawn(args, sizeof(args) / sizeof(*args), options) : -1;
    fd_close(replies[0]);
    fd_close(requests[1]);

    if (pid > 0) {
        struct sftp_response response = {0};
        bool reported = sftp_io(1, &response, sizeof(response), true);
        fd_close(1);
        process_alarm(0);
        struct solin_mpv_sftp_read request;
        bool ready = reported && sftp_io(replies[1], &attrs.size, sizeof(attrs.size), true);
        const char *cached = NULL;
        uint64_t cached_offset = 0, next_offset = UINT64_MAX;
        unsigned cached_size = 0;
        bool read_ahead = true;
        while (ready && sftp_io(requests[0], &request, sizeof(request), false)) {
            const char *data = NULL;
            int32_t count = SFTP_PROTOCOL_ERROR;
            if (request.size && request.size <= SOLIN_MPV_SFTP_CHUNK && !request.reserved) {
                uint64_t remaining = request.offset < attrs.size ? attrs.size - request.offset : 0;
                unsigned size = remaining < request.size ? (unsigned)remaining : request.size;
                count = 0;
                if (size) {
                    if (request.offset < cached_offset || request.offset - cached_offset >= cached_size) {
                        unsigned fetch = read_ahead && request.offset == next_offset ?
                                         SFTP_MOVIE_READAHEAD : size;
                        if (remaining < fetch)
                            fetch = (unsigned)remaining;
                        process_alarm(25000);
                        count = sftp_read_at(s, &handle, request.offset, fetch, &cached);
                        if (count == SFTP_FAILED && fetch > size) {
                            read_ahead = false;
                            count = sftp_read_at(s, &handle, request.offset, size, &cached);
                        }
                        process_alarm(0);
                        cached_offset = request.offset;
                        cached_size = count > 0 ? (unsigned)count : 0;
                    }
                    if (cached_size) {
                        /* The SFTP packet stays valid until the next network read. */
                        unsigned offset = (unsigned)(request.offset - cached_offset);
                        unsigned available = cached_size - offset;
                        data = cached + offset;
                        count = size < available ? size : available;
                        next_offset = request.offset + count;
                    } else if (!count) {
                        count = SFTP_CHANGED;
                    }
                }
            }
            if (!sftp_io(replies[1], &count, sizeof(count), true) ||
                (count > 0 && !sftp_io(replies[1], (void *)data, count, true)) || count < 0)
                break;
        }
    }
    fd_close(requests[0]);
    fd_close(replies[1]);
    process_alarm(25000);
    sftp_close(s, &handle);
    return pid > 0 ? 0 : SFTP_PLAYER_FAILED;
}

static int sftp_worker(const char *authority, const char *path)
{
    if (!sftp_authority_valid(authority) || length(path) >= SFTP_PATH_MAX)
        return 1;
    process_alarm(25000);
    struct sftp_request request;
    if (!sftp_io(0, &request, sizeof(request), false))
        return 1;
    if ((request.operation == SFTP_HOME ? strcmp(path, ".") != 0 : path[0] != '/') ||
        request.size > TEXT_LIMIT || request.expected_size > TEXT_LIMIT || request.rows > LIST_ROWS)
        return 1;
    char *bytes = user_alloc(TEXT_LIMIT * 3);
    struct sftp_client s = {.packet = user_alloc(SFTP_PACKET_MAX)};
    if (!bytes || !s.packet)
        return 1;
    if (request.operation == SFTP_SAVE &&
        (!sftp_io(0, bytes, request.size, false) ||
         !sftp_io(0, bytes + TEXT_LIMIT, request.expected_size, false) || fd_nonblock(0, 1) < 0))
        return 1;
    if (request.operation == SFTP_PLAY &&
        (length(base_name(path)) >= SFTP_COMPONENT_MAX || fd_nonblock(0, 1) < 0))
        return 1;
    struct sftp_response response = {.result = SFTP_CONNECT_FAILED};
    long pid = sftp_ssh(authority, &s);
    if (pid > 0) {
        if (sftp_handshake(&s)) {
            if (request.operation == SFTP_LIST || request.operation == SFTP_HOME) {
                unsigned prefix = request.operation == SFTP_HOME ? SFTP_PATH_MAX : 0;
                response.result = prefix ? sftp_home(&s, bytes) : 0;
                if (!response.result)
                    response.result = sftp_list(&s, prefix ? bytes : path, request.first,
                                                request.rows + 1, (struct files_row *)(bytes + prefix));
                if (response.result >= 0)
                    response.bytes = prefix + response.result * sizeof(struct files_row);
            } else if (request.operation == SFTP_LOAD) {
                struct sftp_attrs attrs;
                response.result = sftp_read_file(&s, path, bytes, TEXT_LIMIT, &attrs);
                if (response.result >= 0)
                    response.bytes = response.result;
            } else if (request.operation == SFTP_PLAY) {
                response.result = sftp_start_player(&s, path);
                if (!response.result) {
                    fd_close(s.output);
                    fd_close(s.input);
                    return 0;
                }
            } else if (request.operation == SFTP_SAVE) {
                response.result = sftp_save_file(&s, path, bytes, request.size,
                                                 bytes + TEXT_LIMIT, request.expected_size,
                                                 bytes + 2 * TEXT_LIMIT);
            }
        }
        fd_close(s.output);
        fd_close(s.input);
    }
    sftp_io(1, &response, sizeof(response), true);
    if (response.bytes)
        sftp_io(1, bytes, response.bytes, true);
    if (pid > 0)
        process_wait(pid, NULL, SOLIN_WAIT_NOHANG);
    return 0;
}
#endif
