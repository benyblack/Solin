/*
 * ICCCM text selections. The native clipboard keeps native text after its
 * publishing window exits. X selections retain an owner until it is replaced
 * or its window or connection disappears.
 */
enum { X_SELECTION_WINDOW = 0x101, X_SELECTION_TIMEOUT = 1000 };

struct x_selection {
    struct x_client *client;
    uint32_t window, time;
};

struct x_transfer {
    unsigned owner, token, length;
    uint32_t time, target;
    unsigned long deadline;
    bool data;
    char bytes[SOLIN_CLIPBOARD_TEXT_MAX];
};

static struct x_selection selections[X_PREDEFINED_ATOMS + X_DYNAMIC_ATOMS];
static struct x_transfer transfers[SOLIN_CLIPBOARD_COUNT];
static const uint32_t bridge_selections[] = {X_PRIMARY, X_CLIPBOARD};
static const uint32_t bridge_properties[] = {X_SOLIN_PRIMARY, X_SOLIN_CLIPBOARD};

static struct x_client *client_for_window(uint32_t id)
{
    for (unsigned i = 0; i < X_CLIENTS; ++i)
        if (window(&clients[i], id))
            return &clients[i];
    return NULL;
}

static void change_byte_order(struct x_client *dest, uint8_t *out, const struct x_client *source,
                              const uint8_t *in, unsigned format, unsigned size)
{
    if (dest->big == source->big || format == 8) {
        memcpy(out, in, size);
    } else if (format == 16) {
        for (unsigned i = 0; i < size; i += 2)
            write16(dest, out + i, read16(source, in + i));
    } else {
        for (unsigned i = 0; i < size; i += 4)
            write32(dest, out + i, read32(source, in + i));
    }
}

static void send_selection_clear(const struct x_selection *selection, uint32_t atom, uint32_t time)
{
    if (!selection->client)
        return;
    uint8_t *p = event(selection->client, X_SELECTION_CLEAR);
    if (p) {
        write32(selection->client, p + 4, time);
        write32(selection->client, p + 8, selection->window);
        write32(selection->client, p + 12, atom);
    }
}

static void send_selection_request(const struct x_selection *owner, uint32_t requestor,
                                   uint32_t atom, uint32_t target, uint32_t name, uint32_t time)
{
    uint8_t *p = event(owner->client, X_SELECTION_REQUEST);
    if (p) {
        write32(owner->client, p + 4, time);
        write32(owner->client, p + 8, owner->window);
        write32(owner->client, p + 12, requestor);
        write32(owner->client, p + 16, atom);
        write32(owner->client, p + 20, target);
        write32(owner->client, p + 24, name);
    }
}

static void send_selection_notify(struct x_client *dest, unsigned code, uint32_t requestor,
                                  uint32_t atom, uint32_t target, uint32_t name, uint32_t time)
{
    uint8_t *p = event(dest, code);
    if (p) {
        write32(dest, p + 4, time);
        write32(dest, p + 8, requestor);
        write32(dest, p + 12, atom);
        write32(dest, p + 16, target);
        write32(dest, p + 20, name);
    }
}

static void complete_transfer(unsigned channel)
{
    struct x_transfer *transfer = &transfers[channel];
    struct solin_clipboard_text text = {
        transfer->bytes, transfer->data ? transfer->length : 0, channel, transfer->token,
    };
    window_call(SOLIN_WINDOW_CLIPBOARD_RESULT, 0, (unsigned long)&text, 0);
    transfer->token = 0;
    transfer->data = false;
}

static void request_external(unsigned channel, unsigned token, uint32_t target)
{
    struct x_transfer *transfer = &transfers[channel];
    const struct x_selection *selection = &selections[bridge_selections[channel]];
    unsigned long now = system_uptime_ms();
    transfer->token = token;
    transfer->target = target;
    transfer->time = now;
    transfer->deadline = now + X_SELECTION_TIMEOUT;
    transfer->data = false;
    send_selection_request(selection, X_SELECTION_WINDOW, bridge_selections[channel], target,
                           bridge_properties[channel], transfer->time);
}

static void fail_transfer(unsigned channel)
{
    struct x_transfer *transfer = &transfers[channel];
    if (transfer->target == X_UTF8_STRING && selections[bridge_selections[channel]].client)
        request_external(channel, transfer->token, X_STRING);
    else
        complete_transfer(channel);
}

static void poll_selections(void)
{
    for (unsigned channel = 0; channel < SOLIN_CLIPBOARD_COUNT; ++channel) {
        struct solin_clipboard_state state;
        if (window_call(SOLIN_WINDOW_CLIPBOARD_STATE, channel, (unsigned long)&state, 0) < 0)
            continue;
        struct x_selection *selection = &selections[bridge_selections[channel]];
        struct x_transfer *transfer = &transfers[channel];
        if (state.owner != transfer->owner) {
            transfer->owner = state.owner;
            transfer->token = 0;
            if (state.source != SOLIN_CLIPBOARD_EXTERNAL) {
                send_selection_clear(selection, bridge_selections[channel], state.time);
                *selection = (struct x_selection){
                    .window = state.source == SOLIN_CLIPBOARD_NATIVE ? X_SELECTION_WINDOW : 0,
                    .time = state.time,
                };
            }
        }
        if (!state.transfer)
            continue;
        if (!selection->client) {
            transfer->token = state.transfer;
            transfer->data = false;
            complete_transfer(channel);
        } else if (state.transfer != transfer->token) {
            request_external(channel, state.transfer, X_UTF8_STRING);
        } else if (system_uptime_ms() >= transfer->deadline) {
            fail_transfer(channel);
        }
    }
}

static void drop_selection(unsigned atom)
{
    selections[atom].client = NULL;
    selections[atom].window = 0;
    for (unsigned channel = 0; channel < SOLIN_CLIPBOARD_COUNT; ++channel) {
        if (atom == bridge_selections[channel]) {
            window_call(SOLIN_WINDOW_CLIPBOARD_OWNER, channel, 0, 0);
            transfers[channel].token = 0;
        }
    }
}

static void release_selections(struct x_client *client, uint32_t window_id)
{
    for (unsigned atom = 1; atom < sizeof(selections) / sizeof(*selections); ++atom) {
        const struct x_selection *selection = &selections[atom];
        if ((client && (selection->client == client ||
                        client_for_window(selection->window) == client)) ||
            (window_id && selection->window == window_id))
            drop_selection(atom);
    }
}

static bool time_before(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static unsigned set_selection_owner(const struct x_request *r)
{
    uint32_t id = req32(r, 4), atom = req32(r, 8), time = req32(r, 12);
    if (!atom_name(atom))
        return X_BAD_ATOM;
    if (id && id != X_ROOT && id != X_SELECTION_WINDOW && !client_for_window(id))
        return X_BAD_WINDOW;
    struct x_selection *selection = &selections[atom];
    uint32_t now = system_uptime_ms();
    if (!time)
        time = now;
    if (time_before(now, time) || (selection->time && time_before(time, selection->time)))
        return 0;
    if (selection->client != r->client || !id)
        send_selection_clear(selection, atom, time);
    *selection = (struct x_selection){id ? r->client : NULL, id, time};
    for (unsigned channel = 0; channel < SOLIN_CLIPBOARD_COUNT; ++channel)
        if (atom == bridge_selections[channel])
            window_call(SOLIN_WINDOW_CLIPBOARD_OWNER, channel, id != 0, id == 0);
    return 0;
}

static unsigned utf8_to_latin1(uint8_t *bytes, unsigned size)
{
    unsigned out = 0;
    for (unsigned i = 0; i < size;) {
        unsigned c = bytes[i++];
        if (c < 0x80) {
            bytes[out++] = c;
            continue;
        }
        if (c >= 0xc2 && c <= 0xc3 && i < size && (bytes[i] & 0xc0) == 0x80) {
            bytes[out++] = ((c & 3) << 6) | (bytes[i++] & 0x3f);
            continue;
        }
        unsigned extra = c < 0xc2 ? 0 : c < 0xe0 ? 1 : c < 0xf0 ? 2 : c <= 0xf4 ? 3 : 0;
        while (extra-- && i < size && (bytes[i] & 0xc0) == 0x80)
            ++i;
        bytes[out++] = '?';
    }
    return out;
}

static bool native_property(struct x_client *dest, uint32_t requestor, uint32_t atom,
                            uint32_t target, uint32_t name, uint32_t time)
{
    struct x_property *p = property(dest, requestor, name, true);
    if (!p)
        return false;
    uint8_t bytes[SOLIN_CLIPBOARD_TEXT_MAX];
    unsigned type, format, length;
    if (target == X_TARGETS) {
        const uint32_t targets[] = {
            X_TARGETS, X_TIMESTAMP, X_MULTIPLE, X_UTF8_STRING, X_STRING, X_TEXT,
        };
        for (unsigned i = 0; i < sizeof(targets) / sizeof(*targets); ++i)
            write32(dest, bytes + i * 4, targets[i]);
        type = X_ATOM;
        format = 32;
        length = sizeof(targets);
    } else if (target == X_TIMESTAMP) {
        write32(dest, bytes, time);
        type = X_INTEGER;
        format = 32;
        length = 4;
    } else if (target == X_UTF8_STRING || target == X_STRING || target == X_TEXT) {
        unsigned channel = atom == X_PRIMARY ? SOLIN_CLIPBOARD_PRIMARY : SOLIN_CLIPBOARD_TEXT;
        long size = window_clipboard_paste(0, channel, (char *)bytes, sizeof(bytes), 0);
        if (size < 0)
            return false;
        type = target == X_STRING ? X_STRING : X_UTF8_STRING;
        format = 8;
        length = target == X_STRING ? utf8_to_latin1(bytes, size) : (unsigned)size;
    } else {
        return false;
    }
    if (!reserve_property(p, length, 0))
        return false;
    memcpy(property_bytes(p), bytes, length);
    p->window = requestor;
    p->name = name;
    p->type = type;
    p->format = format;
    p->length = length;
    property_event(dest, window(dest, requestor), name, 0);
    return true;
}

static bool native_multiple(struct x_client *dest, uint32_t requestor, uint32_t atom,
                            uint32_t name, uint32_t time)
{
    struct x_property *pairs = property(dest, requestor, name, false);
    if (!pairs || pairs->type != X_ATOM_PAIR || pairs->format != 32 || pairs->length % 8)
        return false;
    for (unsigned i = 0; i < pairs->length; i += 8) {
        uint32_t target = read32(dest, property_bytes(pairs) + i);
        uint32_t output = read32(dest, property_bytes(pairs) + i + 4);
        if (output == name || !atom_name(output) ||
            !native_property(dest, requestor, atom, target, output, time))
            write32(dest, property_bytes(pairs) + i + 4, 0);
    }
    property_event(dest, window(dest, requestor), name, 0);
    return true;
}

static unsigned convert_selection(const struct x_request *r)
{
    uint32_t requestor = req32(r, 4), atom = req32(r, 8), target = req32(r, 12);
    uint32_t name = req32(r, 16), time = req32(r, 20);
    struct x_client *dest = requestor == X_ROOT ? r->client : client_for_window(requestor);
    if (!dest)
        return X_BAD_WINDOW;
    if (!atom_name(atom) || !atom_name(target) || (name && !atom_name(name)))
        return X_BAD_ATOM;
    const struct x_selection *selection = &selections[atom];
    if (selection->client) {
        send_selection_request(selection, requestor, atom, target, name, time);
    } else {
        uint32_t result = name ? name : target;
        bool converted = false;
        if (selection->window) {
            converted = target == X_MULTIPLE ? native_multiple(dest, requestor, atom, name,
                                                               selection->time) :
                        native_property(dest, requestor, atom, target, result, selection->time);
        }
        if (!converted)
            result = 0;
        send_selection_notify(r->client, X_SELECTION_NOTIFY, requestor, atom, target, result, time);
    }
    return 0;
}

static unsigned bridge_property(const struct x_request *r, uint32_t name, uint32_t type,
                                unsigned format, unsigned size)
{
    for (unsigned channel = 0; channel < SOLIN_CLIPBOARD_COUNT; ++channel) {
        struct x_transfer *transfer = &transfers[channel];
        if (name != bridge_properties[channel] || !transfer->token ||
            selections[bridge_selections[channel]].client != r->client)
            continue;
        transfer->data = false;
        /* An INCR announcement is valid X11 but this clipboard accepts bounded text. */
        if (r->detail || format != 8 || (type != X_UTF8_STRING && type != X_STRING))
            return 0;
        if (size > sizeof(transfer->bytes))
            return 0;
        if (type == X_UTF8_STRING) {
            memcpy(transfer->bytes, r->bytes + 24, size);
            transfer->length = size;
        } else {
            unsigned out = 0;
            for (unsigned i = 0; i < size; ++i) {
                unsigned c = r->bytes[24 + i];
                if (out + 1 + (c >= 0x80) > sizeof(transfer->bytes))
                    return 0;
                if (c >= 0x80) {
                    transfer->bytes[out++] = 0xc0 | (c >> 6);
                    c = 0x80 | (c & 0x3f);
                }
                transfer->bytes[out++] = c;
            }
            transfer->length = out;
        }
        transfer->data = true;
        return 0;
    }
    return X_BAD_WINDOW;
}

static unsigned send_selection_event(const struct x_request *r)
{
    uint32_t id = req32(r, 4), time = req32(r, 16), requestor = req32(r, 20);
    uint32_t atom = req32(r, 24), target = req32(r, 28), name = req32(r, 32);
    if (id == X_SELECTION_WINDOW) {
        for (unsigned channel = 0; channel < SOLIN_CLIPBOARD_COUNT; ++channel) {
            struct x_transfer *transfer = &transfers[channel];
            if (atom != bridge_selections[channel] || requestor != id || !transfer->token ||
                selections[atom].client != r->client || target != transfer->target ||
                time != transfer->time)
                continue;
            if (name == bridge_properties[channel] && transfer->data)
                complete_transfer(channel);
            else
                fail_transfer(channel);
        }
        return 0;
    }
    struct x_client *dest = id == X_ROOT ? r->client : client_for_window(id);
    if (!dest)
        return X_BAD_WINDOW;
    const struct x_drawable *d = window(dest, id);
    uint32_t mask = req32(r, 8);
    if (!mask || (d && d->event_mask & mask))
        send_selection_notify(dest, X_SELECTION_NOTIFY | 0x80, requestor, atom, target, name, time);
    return 0;
}

static unsigned send_window_event(const struct x_request *r)
{
    uint32_t id = req32(r, 4), mask = req32(r, 8);
    unsigned kind = r->bytes[12], format = r->bytes[13];
    if (kind == X_CLIENT_MESSAGE && format != 8 && format != 16 && format != 32)
        return X_BAD_VALUE;
    /* The native desktop manages the root. No X client owns or selects it. */
    if (id == X_ROOT)
        return 0;
    struct x_client *dest = client_for_window(id);
    if (!dest)
        return X_BAD_WINDOW;
    struct x_drawable *d = window(dest, id);
    while (d && mask && !(d->event_mask & mask)) {
        if (!r->detail || (d->no_propagate & mask))
            return 0;
        d = window(dest, d->parent);
    }
    if (d) {
        uint8_t *wire = event(dest, kind | 0x80);
        if (wire) {
            write32(dest, wire + 4, req32(r, 16));
            write32(dest, wire + 8, req32(r, 20));
            if (kind == X_CLIENT_MESSAGE) {
                wire[1] = format;
                change_byte_order(dest, wire + 12, r->client, r->bytes + 24, format, 20);
            } else {
                wire[12] = r->bytes[24]; /* UnmapNotify from-configure */
            }
        }
    }
    return 0;
}

static unsigned selection_request(const struct x_request *r, unsigned length)
{
    if (r->length != length)
        return X_BAD_LENGTH;
    poll_selections();
    switch (r->op) {
    case X_SET_SELECTION_OWNER:
        return set_selection_owner(r);
    case X_GET_SELECTION_OWNER: {
        uint32_t atom = req32(r, 4);
        if (!atom_name(atom))
            return X_BAD_ATOM;
        uint8_t *p = reply(r->client, 0, 0);
        if (p)
            write32(r->client, p + 8, selections[atom].window);
        return 0;
    }
    case X_CONVERT_SELECTION:
        return convert_selection(r);
    case X_SEND_EVENT:
        if (r->detail <= 1) {
            if (r->bytes[12] == X_SELECTION_NOTIFY)
                return send_selection_event(r);
            if (r->bytes[12] == X_CLIENT_MESSAGE || r->bytes[12] == X_UNMAP_NOTIFY)
                return send_window_event(r);
        }
        return X_BAD_VALUE;
    default:
        return X_BAD_REQUEST;
    }
}
