#ifndef SOLIN_EDITOR_REMOTE_H
#define SOLIN_EDITOR_REMOTE_H

static bool remote_start(struct editor *d, unsigned operation, const char *path, unsigned first)
{
    int input[2], output[2];
    if (fd_pipe(input) < 0)
        goto failed;
    if (fd_pipe(output) < 0) {
        fd_close(input[0]);
        fd_close(input[1]);
        goto failed;
    }
    const char *authority = d->remote.connecting ? d->remote.pending_authority : d->remote.authority;
    const char *args[] = {"editor", "--sftp-worker", authority, path};
    struct solin_spawn_options options = {
        .input_fd = input[0], .output_fd = output[1], .error_fd = 2,
    };
    long pid = fd_nonblock(input[1], 1) < 0 || fd_nonblock(output[0], 1) < 0 ?
               -1 : process_spawn("/bin/editor", sizeof(args) / sizeof(*args), args, &options);
    fd_close(input[0]);
    fd_close(output[1]);
    if (pid < 0) {
        fd_close(input[1]);
        fd_close(output[0]);
        goto failed;
    }
    copy(d->remote.path, path, length(path) + 1);
    d->remote.pid = pid;
    d->remote.input = input[1];
    d->remote.output = output[0];
    d->remote.request = (struct sftp_request){
        .operation = operation, .first = first, .rows = list_rows(d),
        .size = operation == SFTP_SAVE ? d->size : 0,
        .expected_size = operation == SFTP_SAVE ? d->saved_size : 0,
    };
    d->remote.written = d->remote.received = 0;
    d->remote.cancelled = false;
    d->remote.response = (struct sftp_response){0};
    d->paste_pending = d->selecting = false;
    const char *status = d->remote.connecting ? "Connecting...   Esc Cancel" :
        operation == SFTP_LIST ? "Reading server folder...   Esc Cancel" :
        operation == SFTP_LOAD ? "Opening remote file...   Esc Cancel" :
        operation == SFTP_PLAY ? "Opening remote movie in mpv..." : "Saving remote file...   Esc Cancel";
    say(d, status, false);
    return true;

failed:
    say(d, "Could not start SFTP.", true);
    return false;
}

static void remote_connect(struct editor *d)
{
    const char scheme[] = "sftp://";
    if (d->name_size < sizeof(scheme) - 1 || memcmp(d->name, scheme, sizeof(scheme) - 1)) {
        say(d, "Use an address like sftp://dev@server.", true);
        return;
    }
    const char *start = d->name + sizeof(scheme) - 1;
    const char *path = start;
    while (*path && *path != '/')
        ++path;
    unsigned authority_size = path - start;
    if (authority_size >= sizeof(d->remote.pending_authority)) {
        say(d, "Enter a user and server, for example dev@server.", true);
        return;
    }
    copy(d->remote.pending_authority, start, authority_size);
    d->remote.pending_authority[authority_size] = 0;
    if (!sftp_authority_valid(d->remote.pending_authority)) {
        say(d, "Enter a user and server, for example dev@server.", true);
        return;
    }
    unsigned operation = *path ? SFTP_LIST : SFTP_HOME;
    if (operation == SFTP_HOME)
        path = ".";
    char directory[SFTP_PATH_MAX];
    unsigned size = length(path);
    if (size >= sizeof(directory)) {
        say(d, "The server folder path is too long.", true);
        return;
    }
    while (size > 1 && path[size - 1] == '/')
        --size;
    copy(directory, path, size);
    directory[size] = 0;
    d->remote.connecting = true;
    if (!remote_start(d, operation, directory, 0))
        d->remote.connecting = false;
}

static void remote_disconnect(struct editor *d)
{
    d->focus = FILE_ACTIONS;
    if (!can_leave(d))
        return;
    d->remote.connected = false;
    set_document(d, "", 0);
    navigate(d, d->remote.local_directory);
    say(d, "Disconnected from server.", false);
}

static bool remote_cancel(struct editor *d)
{
    if (d->remote.cancelled)
        return false;
    if (d->remote.input >= 0) {
        fd_close(d->remote.input);
        d->remote.input = -1;
    }
    d->remote.cancelled = true;
    say(d, "Cancelling SFTP operation...", false);
    return true;
}

static const char *remote_error(int result, unsigned operation)
{
    switch (result) {
    case SFTP_CONNECT_FAILED: return "SFTP connection failed. Check dev's key and pin.";
    case SFTP_UNSUPPORTED:
        return operation == SFTP_SAVE ? "Server cannot save atomically with this metadata." :
               "Choose a regular remote file.";
    case SFTP_CHANGED: return "The remote file changed. Edits are still open.";
    case SFTP_OUTCOME_UNKNOWN: return "Save reply lost. Verify the remote file.";
    case SOLIN_FILE_BUFFER_SMALL: return "This editor supports files up to 48 KiB.";
    case SOLIN_FILE_MISSING: return "Remote file or folder not found.";
    case SFTP_PROTOCOL_ERROR:
        return operation == SFTP_PLAY ? "The SFTP movie could not be opened." :
               "SFTP interrupted. Unsaved edits are still open.";
    case SFTP_PLAYER_FAILED: return "Could not start mpv.";
    default: return "The server refused the SFTP operation.";
    }
}

static void remote_finish(struct editor *d, bool complete)
{
    if (d->remote.input >= 0)
        fd_close(d->remote.input);
    fd_close(d->remote.output);
    d->remote.pid = 0;
    bool connecting = d->remote.connecting;
    d->remote.connecting = false;
    unsigned op = d->remote.request.operation;
    int result = complete ? d->remote.response.result :
                 connecting ? SFTP_CONNECT_FAILED : op == SFTP_SAVE ? SFTP_OUTCOME_UNKNOWN :
                 SFTP_PROTOCOL_ERROR;
    if (result == SFTP_CANCELLED ||
        (d->remote.cancelled && (op != SFTP_SAVE || d->remote.written < sizeof(d->remote.request) +
                                 d->remote.request.size + d->remote.request.expected_size))) {
        say(d, "SFTP operation canceled.", false);
        return;
    }
    if (result < 0) {
        say(d, remote_error(result, op), true);
        return;
    }
    if (op == SFTP_PLAY) {
        say(d, "Opened remote movie in mpv.", false);
    } else if (op == SFTP_LOAD) {
        open_text(d, d->remote.path, result);
    } else if (op == SFTP_SAVE) {
        copy(d->saved, d->text, d->size);
        d->saved_size = d->size;
        d->dirty = false;
        say(d, "Saved remote file.", false);
    } else {
        if (connecting) {
            copy(d->remote.local_directory, d->directory, length(d->directory) + 1);
            copy(d->remote.authority, d->remote.pending_authority, length(d->remote.pending_authority) + 1);
            char support[2];
            d->remote.mpv_available = file_read("/etc/mpv/solin-sftp", support, sizeof(support)) == sizeof(support) &&
                                      desktop_app_executable("/bin/mpv");
            d->remote.connected = true;
            d->naming = NAME_NONE;
            set_document(d, "", 0);
        }
        unsigned prefix = op == SFTP_HOME ? SFTP_PATH_MAX : 0;
        const char *path = prefix ? d->scratch : d->remote.path;
        copy(d->directory, path, length(path) + 1);
        d->first_entry = d->remote.request.first;
        d->row_count = min(result, list_rows(d));
        d->more = (unsigned)result > d->row_count;
        d->selected = 0;
        d->focus = FILES;
        const struct files_row *rows = (const struct files_row *)(d->scratch + prefix);
        for (unsigned i = 0; i < d->row_count; ++i)
            d->rows[i] = rows[i];
        say(d, connecting ? "Connected to server." : "Enter to open from the server", false);
    }
}

static void remote_write_request(struct editor *d)
{
    if (d->remote.input < 0)
        return;
    const char *blocks[] = {(const char *)&d->remote.request, d->text, d->saved};
    const unsigned sizes[] = {sizeof(d->remote.request), d->remote.request.size,
                              d->remote.request.expected_size};
    unsigned consumed = d->remote.written;
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
        if (consumed >= sizes[i]) {
            consumed -= sizes[i];
            continue;
        }
        long count = fd_write(d->remote.input, blocks[i] + consumed, sizes[i] - consumed);
        if (count > 0) {
            d->remote.written += count;
            if ((unsigned)count == sizes[i] - consumed) {
                consumed = 0;
                continue;
            }
        }
        if (count <= 0 && count != SOLIN_FD_WOULD_BLOCK) {
            fd_close(d->remote.input);
            d->remote.input = -1;
        }
        break;
    }
}

static bool remote_response_valid(const struct editor *d)
{
    const struct sftp_response *response = &d->remote.response;
    if (response->result < 0)
        return response->bytes == 0;
    switch (d->remote.request.operation) {
    case SFTP_HOME:
    case SFTP_LIST: {
        unsigned prefix = d->remote.request.operation == SFTP_HOME ? SFTP_PATH_MAX : 0;
        return (unsigned)response->result <= d->remote.request.rows + 1 &&
               response->bytes == prefix + response->result * sizeof(struct files_row);
    }
    case SFTP_LOAD:
        return response->result <= TEXT_LIMIT && response->bytes == (unsigned)response->result;
    default:
        return !response->result && !response->bytes;
    }
}

static bool remote_poll(struct editor *d)
{
    remote_write_request(d);
    unsigned header = sizeof(d->remote.response);
    while (true) {
        void *buffer;
        unsigned capacity;
        if (d->remote.received < header) {
            buffer = (char *)&d->remote.response + d->remote.received;
            capacity = header - d->remote.received;
        } else {
            if (!remote_response_valid(d)) {
                remote_finish(d, false);
                return true;
            }
            unsigned position = d->remote.received - header;
            if (position == d->remote.response.bytes) {
                remote_finish(d, true);
                return true;
            }
            buffer = d->scratch + position;
            capacity = d->remote.response.bytes - position;
        }
        long count = fd_read(d->remote.output, buffer, capacity);
        if (count == SOLIN_FD_WOULD_BLOCK)
            return false;
        if (count <= 0) {
            remote_finish(d, false);
            return true;
        }
        d->remote.received += (unsigned)count;
    }
}
#endif
