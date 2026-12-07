#include "window.h"
#include "window_abi.h"
#include "display.h"
#include "fd.h"
#include "gpu_stream.h"
#include "gui_input.h"
#include "solin.h"
#include <string.h>

enum { EVENT_CAPACITY = 64 };

struct surface {
    uint64_t owner;
    unsigned id;
    bool added, removed, closing, resized, fullscreen, wants_fullscreen, fullscreen_request;
    bool gpu_lost;
    struct solin_window_gpu_surface gpu, presented_gpu;
    struct solin_window_open window;
    struct solin_display_size minimum;
    struct solin_window_position position;
    struct solin_window_rect pending, damage;
    unsigned head, event_count, close_after;
    unsigned clipboard_wait[SOLIN_CLIPBOARD_COUNT];
    solin_gui_event_t events[EVENT_CAPACITY];
};

struct clipboard {
    struct solin_clipboard_state state;
    unsigned completed, length;
    char bytes[SOLIN_CLIPBOARD_TEXT_MAX];
};

static uint64_t manager;
static unsigned manager_gpu;
static uint64_t clipboard_bridge;
static unsigned clipboard_serial;
static struct clipboard clipboards[SOLIN_CLIPBOARD_COUNT];
static unsigned *scene_pixels, *committed_pixels, *staged_pixels;
static struct solin_display_size screen;
static unsigned next_id;
static struct surface surfaces[SOLIN_WINDOW_MAX];
static int pointer_x = SOLIN_DISPLAY_WIDTH / 2;
static int pointer_y = SOLIN_DISPLAY_HEIGHT / 2;
static unsigned pointer_buttons;
static bool prefer_input;

bool window_display_allowed(uint64_t pid)
{
    return !manager || manager == pid;
}

bool window_manager_owns(uint64_t pid)
{
    return manager == pid;
}

static struct surface *find(unsigned long id, bool pending_removal)
{
    for (unsigned i = 0; id && i < SOLIN_WINDOW_MAX; ++i)
        if (surfaces[i].id == id && (pending_removal || !surfaces[i].removed))
            return &surfaces[i];
    return NULL;
}

static void remove_window(struct surface *surface)
{
    if (surface->added)
        surface->removed = true;
    else
        memset(surface, 0, sizeof(*surface));
}

static unsigned clipboard_token(void)
{
    if (!++clipboard_serial)
        ++clipboard_serial;
    return clipboard_serial;
}

static void clipboard_reset(struct clipboard *clipboard, unsigned source)
{
    clipboard->completed = 0;
    clipboard->state = (struct solin_clipboard_state){
        .source = source, .owner = clipboard_token(), .time = uptime_millis(),
    };
    clipboard->length = 0;
}

static void set_clipboard_bridge(uint64_t pid)
{
    if (clipboard_bridge == pid)
        return;
    clipboard_bridge = pid;
    for (unsigned i = 0; i < SOLIN_CLIPBOARD_COUNT; ++i)
        if (clipboards[i].state.source == SOLIN_CLIPBOARD_EXTERNAL)
            clipboard_reset(&clipboards[i], SOLIN_CLIPBOARD_EMPTY);
}

void window_process_exit(uint64_t pid)
{
    if (manager == pid) {
        display_frame_abort();
        manager = 0;
        manager_gpu = 0;
        clipboard_bridge = 0;
        memset(clipboards, 0, sizeof(clipboards));
        memset(surfaces, 0, sizeof(surfaces));
        pointer_buttons = 0;
        prefer_input = false;
        return;
    }
    if (clipboard_bridge == pid)
        set_clipboard_bridge(0);
    for (unsigned i = 0; i < SOLIN_WINDOW_MAX; ++i)
        if (surfaces[i].owner == pid && !surfaces[i].removed)
            remove_window(&surfaces[i]);
}

static unsigned *pixels_of(unsigned *plane, const struct surface *surface)
{
    return plane + (surface - surfaces) * (screen.width * screen.height);
}

static void copy_pixels(const struct surface *surface, unsigned *to, unsigned *from,
                        struct solin_window_rect rect)
{
    unsigned offset = rect.y * screen.width + rect.x;
    unsigned *dest = pixels_of(to, surface) + offset;
    const unsigned *source = pixels_of(from, surface) + offset;
    for (unsigned y = 0; y < rect.height; ++y)
        memcpy(dest + y * screen.width, source + y * screen.width, rect.width * sizeof(unsigned));
}

static void discard_pending(struct surface *surface)
{
    if (surface->pending.width) {
        copy_pixels(surface, staged_pixels, committed_pixels, surface->pending);
        surface->pending = (struct solin_window_rect){0};
    }
}

static void latch_damage(struct surface *surface)
{
    /* A compositor can read several bands to render one rectangle. Advance its
       view only when the matching damage is delivered by the manager queue. */
    surface->presented_gpu = surface->gpu;
    if (!surface->gpu.source && surface->damage.width)
        copy_pixels(surface, scene_pixels, committed_pixels, surface->damage);
}

static long open_window(uint64_t pid, uintptr_t address, uintptr_t min_address)
{
    struct solin_window_open request;
    if (!user_range(address, sizeof(request), false))
        return SOLIN_DISPLAY_INVALID;
    memcpy(&request, (const void *)address, sizeof(request));
    if (!request.width || !request.height || request.width > screen.width ||
        request.height > screen.height)
        return SOLIN_DISPLAY_INVALID;
    struct solin_display_size minimum = {0};
    if (min_address) {
        if (!user_range(min_address, sizeof(minimum), false))
            return SOLIN_DISPLAY_INVALID;
        memcpy(&minimum, (const void *)min_address, sizeof(minimum));
        if (!minimum.width || !minimum.height ||
            minimum.width > request.width || minimum.height > request.height)
            return SOLIN_DISPLAY_INVALID;
    }
    request.title[sizeof(request.title) - 1] = 0;

    for (unsigned i = 0; i < SOLIN_WINDOW_MAX; ++i) {
        struct surface *surface = &surfaces[i];
        if (surface->id)
            continue;
        unsigned id;
        do {
            id = ++next_id;
        } while (!id || find(id, true));
        surface->id = id;
        surface->owner = pid;
        surface->window = request;
        surface->minimum = minimum;
        unsigned bytes = screen.width * request.height * sizeof(unsigned);
        memset(pixels_of(scene_pixels, surface), 0, bytes);
        memset(pixels_of(committed_pixels, surface), 0, bytes);
        memset(pixels_of(staged_pixels, surface), 0, bytes);
        return id;
    }
    return SOLIN_DISPLAY_UNAVAILABLE;
}

static void resize_pixels(unsigned *pixels, unsigned old_width, unsigned old_height,
                          unsigned width, unsigned height)
{
    if (width > old_width) {
        unsigned rows = height < old_height ? height : old_height;
        for (unsigned y = 0; y < rows; ++y)
            memset(pixels + y * screen.width + old_width, 0,
                   (width - old_width) * sizeof(*pixels));
    }
    if (height > old_height)
        memset(pixels + old_height * screen.width, 0,
               (height - old_height) * screen.width * sizeof(*pixels));
}

static long resize_surface(struct surface *surface, uintptr_t address, unsigned long mode)
{
    struct solin_window_geometry geometry;
    if (!user_range(address, sizeof(geometry), false) || mode > SOLIN_WINDOW_RESIZE_RESTORE ||
        (mode == SOLIN_WINDOW_RESIZE_NORMAL && (!surface->minimum.width || surface->fullscreen)))
        return SOLIN_DISPLAY_INVALID;
    memcpy(&geometry, (const void *)address, sizeof(geometry));
    unsigned width = geometry.size.width, height = geometry.size.height;
    if (!width || !height || width < surface->minimum.width || height < surface->minimum.height ||
        width > screen.width || height > screen.height)
        return SOLIN_DISPLAY_INVALID;

    surface->position = geometry.position;
    unsigned old_width = surface->window.width, old_height = surface->window.height;
    bool fullscreen = mode == SOLIN_WINDOW_RESIZE_FULLSCREEN;
    if (width == old_width && height == old_height && fullscreen == surface->fullscreen)
        return 0;
    discard_pending(surface);
    surface->gpu.source = 0;
    latch_damage(surface);
    surface->fullscreen = fullscreen;
    resize_pixels(pixels_of(scene_pixels, surface), old_width, old_height, width, height);
    resize_pixels(pixels_of(committed_pixels, surface), old_width, old_height, width, height);
    resize_pixels(pixels_of(staged_pixels, surface), old_width, old_height, width, height);
    surface->window.width = width;
    surface->window.height = height;
    /* The desktop repaints the whole frame after changing its geometry. */
    surface->damage.width = 0;
    surface->resized = true;
    return 0;
}

static void union_damage(struct solin_window_rect *out, struct solin_window_rect rect)
{
    if (!out->width) {
        *out = rect;
        return;
    }
    unsigned right = out->x + out->width;
    unsigned bottom = out->y + out->height;
    if (rect.x + rect.width > right)
        right = rect.x + rect.width;
    if (rect.y + rect.height > bottom)
        bottom = rect.y + rect.height;
    if (rect.x < out->x)
        out->x = rect.x;
    if (rect.y < out->y)
        out->y = rect.y;
    out->width = right - out->x;
    out->height = bottom - out->y;
}

static void lose_gpu_surface(struct surface *surface)
{
    if (!surface->gpu.source && !surface->presented_gpu.source)
        return;
    if (surface->gpu.source)
        surface->gpu_lost = true;
    surface->gpu.source = 0;
    surface->damage = (struct solin_window_rect){0, 0, surface->window.width,
                                                   surface->window.height};
}

static void disable_gpu_windows(void)
{
    manager_gpu = 0;
    for (unsigned i = 0; i < SOLIN_WINDOW_MAX; ++i) {
        struct surface *surface = &surfaces[i];
        if (surface->gpu.source || surface->presented_gpu.source) {
            lose_gpu_surface(surface);
            latch_damage(surface);
        }
    }
}

static long publish_gpu_surface(struct surface *surface, uintptr_t address)
{
    unsigned source = user_gpu_session(false);
    if (surface->fullscreen || !gpu_stream_alive(manager_gpu) || !source)
        return SOLIN_DISPLAY_UNAVAILABLE;
    struct solin_window_gpu_present request;
    if (!user_range(address, sizeof(request), false))
        return SOLIN_DISPLAY_INVALID;
    memcpy(&request, (const void *)address, sizeof(request));
    struct solin_window_gpu_image image = request.image;
    struct solin_window_rect damage = request.damage;
    if (image.width != surface->window.width || image.height != surface->window.height ||
        !damage.width || !damage.height || damage.x >= image.width || damage.y >= image.height ||
        damage.width > image.width - damage.x || damage.height > image.height - damage.y ||
        !(image.capability[0] | image.capability[1] | image.capability[2] | image.capability[3]))
        return SOLIN_DISPLAY_INVALID;
    if (surface->gpu.source != source)
        damage = (struct solin_window_rect){0, 0, image.width, image.height};
    surface->gpu = (struct solin_window_gpu_surface){image, source, surface->id};
    surface->gpu_lost = false;
    union_damage(&surface->damage, damage);
    discard_pending(surface);
    return 0;
}

static long transfer_pixels(struct surface *surface, uintptr_t address, unsigned op, uintptr_t flags)
{
    bool to_client = op == SOLIN_WINDOW_MANAGER_PIXELS;
    bool opaque_only = to_client && flags == SOLIN_WINDOW_READ_OPAQUE;
    bool raw = to_client && flags == SOLIN_WINDOW_READ_RAW;
    struct solin_window_pixels request;
    if (!user_range(address, sizeof(request), false))
        return SOLIN_DISPLAY_INVALID;
    memcpy(&request, (const void *)address, sizeof(request));
    struct solin_window_rect rect = request.rect;
    if (!rect.width || !rect.height || rect.x >= surface->window.width ||
        rect.y >= surface->window.height || rect.width > surface->window.width - rect.x ||
        rect.height > surface->window.height - rect.y || request.stride < rect.width ||
        ((uintptr_t)request.pixels & (sizeof(unsigned) - 1)))
        return SOLIN_DISPLAY_INVALID;
    size_t bytes = ((size_t)(rect.height - 1) * request.stride + rect.width) * sizeof(unsigned);
    if (!user_range((uintptr_t)request.pixels, bytes, to_client))
        return SOLIN_DISPLAY_INVALID;
    unsigned pitch = screen.width;
    unsigned *surface_pixels = pixels_of(to_client ? scene_pixels : staged_pixels, surface)
                              + rect.y * pitch + rect.x;
    for (unsigned y = 0; y < rect.height; ++y) {
        unsigned *user_row = request.pixels + (size_t)y * request.stride;
        unsigned *surface_row = surface_pixels + y * pitch;
        if (raw) {
            memcpy(user_row, surface_row, rect.width * sizeof(unsigned));
        } else if (to_client) {
            for (unsigned x = 0; x < rect.width; ++x) {
                unsigned pixel = surface_row[x];
                if (pixel != SOLIN_WINDOW_TRANSPARENT)
                    user_row[x] = pixel;
                else if (opaque_only)
                    return 0;
            }
        } else {
            memcpy(surface_row, user_row, rect.width * sizeof(unsigned));
        }
    }
    if (!to_client) {
        union_damage(&surface->pending, rect);
        if (flags) {
            copy_pixels(surface, committed_pixels, staged_pixels, surface->pending);
            if (surface->gpu.source)
                union_damage(&surface->pending, (struct solin_window_rect){
                    0, 0, surface->window.width, surface->window.height});
            surface->gpu.source = 0;
            surface->gpu_lost = false;
            union_damage(&surface->damage, surface->pending);
            surface->pending.width = 0;
        }
    }
    return opaque_only ? 1 : 0;
}

static long send_event(struct surface *surface, uintptr_t address)
{
    solin_gui_event_t event;
    if (!user_range(address, sizeof(event), false))
        return SOLIN_DISPLAY_INVALID;
    memcpy(&event, (const void *)address, sizeof(event));
    if (event.type == SOLIN_WINDOW_RESIZE || event.type == SOLIN_WINDOW_CLIPBOARD ||
        event.type == SOLIN_WINDOW_GPU_LOST)
        return SOLIN_DISPLAY_INVALID;
    if (event.type == SOLIN_WINDOW_CLOSE) {
        if (!surface->closing) {
            surface->closing = true;
            surface->close_after = surface->event_count;
        }
        return 0;
    }
    if (surface->event_count && (!surface->closing || surface->close_after < surface->event_count)) {
        unsigned tail = (surface->head + surface->event_count - 1) % EVENT_CAPACITY;
        if (event.type == SOLIN_GUI_MOTION && surface->events[tail].type == SOLIN_GUI_MOTION) {
            surface->events[tail] = event;
            return 0;
        }
    }
    if (surface->event_count == EVENT_CAPACITY) {
        if (event.type == SOLIN_GUI_MOTION)
            return 0;
        surface->head = (surface->head + 1) % EVENT_CAPACITY;
        --surface->event_count;
        if (surface->close_after)
            --surface->close_after;
    }
    unsigned tail = (surface->head + surface->event_count) % EVENT_CAPACITY;
    surface->events[tail] = event;
    ++surface->event_count;
    return 0;
}

static bool clipboard_ready(const struct surface *surface, unsigned selection)
{
    unsigned token = surface->clipboard_wait[selection];
    return token && token != clipboards[selection].state.transfer;
}

static long read_event(struct surface *surface, uintptr_t address, bool wait)
{
    if (!user_range(address, sizeof(solin_gui_event_t), true))
        return SOLIN_DISPLAY_INVALID;
    solin_gui_event_t event = {0};
    if (surface->resized) {
        surface->resized = false;
        event.type = SOLIN_WINDOW_RESIZE;
        event.x = surface->window.width;
        event.y = surface->window.height;
        event.value = surface->fullscreen;
    } else if (surface->gpu_lost) {
        surface->gpu_lost = false;
        event.type = SOLIN_WINDOW_GPU_LOST;
    } else if (surface->closing && !surface->close_after) {
        surface->closing = false;
        event.type = SOLIN_WINDOW_CLOSE;
        event.value = SOLIN_GUI_PRESS;
    } else if (surface->event_count) {
        event = surface->events[surface->head];
        surface->head = (surface->head + 1) % EVENT_CAPACITY;
        --surface->event_count;
        if (surface->close_after)
            --surface->close_after;
    } else {
        for (unsigned i = 0; i < SOLIN_CLIPBOARD_COUNT; ++i) {
            if (!clipboard_ready(surface, i))
                continue;
            event.type = SOLIN_WINDOW_CLIPBOARD;
            event.key = i;
            event.value = surface->clipboard_wait[i];
            surface->clipboard_wait[i] = 0;
            break;
        }
        if (!event.type)
            return wait ? SOLIN_FD_BLOCKED : 0;
    }
    memcpy((void *)address, &event, sizeof(event));
    return 1;
}

static bool surface_pending(const struct surface *surface)
{
    return surface->id && (!surface->added || surface->removed ||
                           surface->fullscreen_request || surface->damage.width);
}

bool window_ready(uint64_t pid, unsigned long op, unsigned long id)
{
    if (op == SOLIN_WINDOW_EVENT) {
        struct surface *surface = find(id, false);
        return !surface || surface->owner != pid || surface->resized ||
               surface->gpu_lost || surface->closing || surface->event_count ||
               clipboard_ready(surface, SOLIN_CLIPBOARD_PRIMARY) ||
               clipboard_ready(surface, SOLIN_CLIPBOARD_TEXT);
    }

    if (op != SOLIN_WINDOW_MANAGER_EVENT || manager != pid)
        return true;
    if (manager_gpu && !gpu_stream_alive(manager_gpu))
        return true;
    for (unsigned i = 0; i < SOLIN_WINDOW_MAX; ++i)
        if (surface_pending(&surfaces[i]) ||
            (surfaces[i].gpu.source && !gpu_stream_alive(surfaces[i].gpu.source)))
            return true;
    return gui_input_ready();
}

static int read_hardware(struct solin_window_manager_event *event)
{
    solin_gui_event_t *input = &event->input;
    int result = gui_input_next(input);
    if (result > 0) {
        event->type = SOLIN_WINDOW_HARDWARE;
        if (input->type == SOLIN_GUI_MOTION || input->type == SOLIN_GUI_BUTTON) {
            pointer_x = input->x;
            pointer_y = input->y;
        }
        if (input->type == SOLIN_GUI_BUTTON) {
            unsigned bit = 1u << (input->key - 1);
            if (input->value == SOLIN_GUI_PRESS)
                pointer_buttons |= bit;
            else
                pointer_buttons &= ~bit;
        }
    }
    return result;
}

static long manage_event(uintptr_t address)
{
    struct solin_window_manager_event event = {0};
    if (!user_range(address, sizeof(event), true))
        return SOLIN_DISPLAY_INVALID;

    int result = 0;
    if (manager_gpu && !gpu_stream_alive(manager_gpu)) {
        disable_gpu_windows();
        event.type = SOLIN_WINDOW_MANAGER_GPU_LOST;
        result = 1;
    }
    for (unsigned i = 0; i < SOLIN_WINDOW_MAX; ++i)
        if (surfaces[i].gpu.source && !gpu_stream_alive(surfaces[i].gpu.source))
            lose_gpu_surface(&surfaces[i]);
    if (!result && prefer_input)
        result = read_hardware(&event);
    for (unsigned i = 0; result <= 0 && i < SOLIN_WINDOW_MAX; ++i) {
        struct surface *surface = &surfaces[i];
        if (!surface_pending(surface))
            continue;
        event.id = surface->id;
        result = 1;
        if (surface->removed) {
            event.type = SOLIN_WINDOW_REMOVED;
            memset(surface, 0, sizeof(*surface));
        } else if (!surface->added) {
            event.type = SOLIN_WINDOW_ADDED;
            event.window = surface->window;
            event.minimum = surface->minimum;
            surface->added = true;
        } else if (surface->fullscreen_request) {
            surface->fullscreen_request = false;
            event.type = SOLIN_WINDOW_FULLSCREEN_REQUEST;
            event.input.value = surface->wants_fullscreen;
        } else {
            event.type = SOLIN_WINDOW_DAMAGE;
            event.damage = surface->damage;
            latch_damage(surface);
            surface->damage.width = 0;
        }
    }
    if (!result && !prefer_input)
        result = read_hardware(&event);
    if (result > 0) {
        prefer_input = event.type != SOLIN_WINDOW_HARDWARE;
        memcpy((void *)address, &event, sizeof(event));
        return result;
    }
    return result ? result : SOLIN_FD_BLOCKED;
}

static long clipboard_text(unsigned long op, struct surface *surface, uintptr_t address)
{
    struct solin_clipboard_text text;
    if (!user_range(address, sizeof(text), false))
        return SOLIN_DISPLAY_INVALID;
    memcpy(&text, (const void *)address, sizeof(text));
    if (text.selection >= SOLIN_CLIPBOARD_COUNT || text.length > SOLIN_CLIPBOARD_TEXT_MAX)
        return SOLIN_DISPLAY_INVALID;
    struct clipboard *clipboard = &clipboards[text.selection];
    if (op == SOLIN_WINDOW_CLIPBOARD_COPY || op == SOLIN_WINDOW_CLIPBOARD_RESULT) {
        if (text.length && !user_range((uintptr_t)text.bytes, text.length, false))
            return SOLIN_DISPLAY_INVALID;
        if (op == SOLIN_WINDOW_CLIPBOARD_COPY) {
            clipboard_reset(clipboard, SOLIN_CLIPBOARD_NATIVE);
        } else {
            if (!text.token || text.token != clipboard->state.transfer)
                return SOLIN_DISPLAY_UNAVAILABLE;
            clipboard->completed = text.token;
            clipboard->state.transfer = 0;
        }
        if (text.length)
            memcpy(clipboard->bytes, text.bytes, text.length);
        clipboard->length = text.length;
        return text.length;
    }
    if (text.length && !user_range((uintptr_t)text.bytes, text.length, true))
        return SOLIN_DISPLAY_INVALID;
    if (text.token) {
        if (clipboard->state.source != SOLIN_CLIPBOARD_EXTERNAL ||
            text.token != clipboard->completed)
            return SOLIN_DISPLAY_UNAVAILABLE;
    } else if (clipboard->state.source == SOLIN_CLIPBOARD_EXTERNAL) {
        if (!surface)
            return SOLIN_DISPLAY_UNAVAILABLE;
        if (!clipboard->state.transfer)
            clipboard->state.transfer = clipboard_token();
        surface->clipboard_wait[text.selection] = clipboard->state.transfer;
        return SOLIN_CLIPBOARD_PENDING;
    }
    if (clipboard->length > text.length)
        return SOLIN_DISPLAY_INVALID;
    if (clipboard->length)
        memcpy(text.bytes, clipboard->bytes, clipboard->length);
    return clipboard->length;
}

long window_syscall(unsigned long op, unsigned long id, unsigned long a0, unsigned long a1)
{
    uint64_t pid = process_current_pid();
    if (op == SOLIN_WINDOW_CLAIM) {
        if (manager)
            return manager == pid ? 0 : SOLIN_DISPLAY_UNAVAILABLE;
        if (display_dimensions(&screen) < 0)
            return SOLIN_DISPLAY_UNAVAILABLE;
        size_t pixels = SOLIN_WINDOW_MAX * (size_t)screen.width * screen.height;
        size_t bytes = pixels * sizeof(unsigned);
        staged_pixels = user_window_staging(2 * bytes);
        if (staged_pixels) {
            scene_pixels = user_window_backing(bytes);
            committed_pixels = staged_pixels + pixels;
        } else {
            staged_pixels = user_window_staging(bytes);
            scene_pixels = user_window_backing(2 * bytes);
            committed_pixels = scene_pixels ? scene_pixels + pixels : NULL;
        }
        if (!scene_pixels || !staged_pixels)
            return SOLIN_DISPLAY_UNAVAILABLE;
        pointer_x = screen.width / 2;
        pointer_y = screen.height / 2;
        manager = pid;
        return 0;
    }
    if (!manager)
        return SOLIN_DISPLAY_UNAVAILABLE;
    if (op == SOLIN_WINDOW_OPEN)
        return open_window(pid, a0, a1);
    if (op == SOLIN_WINDOW_MANAGER_EVENT)
        return manager == pid ? manage_event(a0) : SOLIN_DISPLAY_INVALID;
    if (op == SOLIN_WINDOW_MANAGER_GPU_ENABLE) {
        if (manager != pid)
            return SOLIN_DISPLAY_INVALID;
        if (!a0) {
            disable_gpu_windows();
            return 0;
        }
        manager_gpu = user_gpu_session(true);
        return manager_gpu ? 0 : SOLIN_DISPLAY_UNAVAILABLE;
    }
    if (op == SOLIN_WINDOW_CLIPBOARD_BRIDGE) {
        if (manager != pid)
            return SOLIN_DISPLAY_INVALID;
        set_clipboard_bridge(a0);
        return 0;
    }
    if (op == SOLIN_WINDOW_CLIPBOARD_STATE || op == SOLIN_WINDOW_CLIPBOARD_OWNER) {
        if (pid != clipboard_bridge || id >= SOLIN_CLIPBOARD_COUNT)
            return SOLIN_DISPLAY_INVALID;
        struct clipboard *clipboard = &clipboards[id];
        if (op == SOLIN_WINDOW_CLIPBOARD_OWNER) {
            if (a0 || a1 || clipboard->state.source == SOLIN_CLIPBOARD_EXTERNAL)
                clipboard_reset(clipboard, a0 ? SOLIN_CLIPBOARD_EXTERNAL : SOLIN_CLIPBOARD_EMPTY);
            return 0;
        }
        if (!user_range(a0, sizeof(clipboard->state), true))
            return SOLIN_DISPLAY_INVALID;
        memcpy((void *)a0, &clipboard->state, sizeof(clipboard->state));
        return 0;
    }
    if (op == SOLIN_WINDOW_CLIPBOARD_RESULT || (op == SOLIN_WINDOW_CLIPBOARD_PASTE && !id))
        return pid == clipboard_bridge ? clipboard_text(op, NULL, a0) : SOLIN_DISPLAY_INVALID;

    bool scene_read = manager == pid && (op == SOLIN_WINDOW_MANAGER_PIXELS ||
                                         op == SOLIN_WINDOW_MANAGER_GPU_SURFACE ||
                                         op == SOLIN_WINDOW_MANAGER_GPU_INVALIDATE);
    struct surface *surface = find(id, scene_read);
    if (!surface)
        return SOLIN_DISPLAY_UNAVAILABLE;
    if (op == SOLIN_WINDOW_MANAGER_GPU_SURFACE || op == SOLIN_WINDOW_MANAGER_GPU_INVALIDATE) {
        if (manager != pid)
            return SOLIN_DISPLAY_INVALID;
        if (op == SOLIN_WINDOW_MANAGER_GPU_SURFACE) {
            if (!surface->presented_gpu.source)
                return 0;
            if (!user_range(a0, sizeof(surface->presented_gpu), true))
                return SOLIN_DISPLAY_INVALID;
            memcpy((void *)a0, &surface->presented_gpu, sizeof(surface->presented_gpu));
            return 1;
        }
        struct solin_window_gpu_surface current;
        if (!user_range(a0, sizeof(current), false))
            return SOLIN_DISPLAY_INVALID;
        memcpy(&current, (const void *)a0, sizeof(current));
        if (surface->presented_gpu.source &&
            !memcmp(&surface->presented_gpu, &current, sizeof(current))) {
            if (!surface->removed && surface->gpu.source &&
                memcmp(&surface->gpu, &current, sizeof(current)) &&
                gpu_stream_alive(surface->gpu.source)) {
                surface->presented_gpu = surface->gpu;
            } else {
                lose_gpu_surface(surface);
                latch_damage(surface);
            }
            surface->damage = (struct solin_window_rect){0, 0, surface->window.width,
                                                           surface->window.height};
        }
        return 0;
    }
    if (op == SOLIN_WINDOW_MANAGER_PIXELS || op == SOLIN_WINDOW_MANAGER_SEND ||
        op == SOLIN_WINDOW_MANAGER_PLACE || op == SOLIN_WINDOW_MANAGER_RESIZE) {
        if (manager != pid)
            return SOLIN_DISPLAY_INVALID;
        if (op == SOLIN_WINDOW_MANAGER_PIXELS)
            return transfer_pixels(surface, a0, op, a1);
        if (op == SOLIN_WINDOW_MANAGER_SEND)
            return send_event(surface, a0);
        if (op == SOLIN_WINDOW_MANAGER_RESIZE)
            return resize_surface(surface, a0, a1);
        if (!user_range(a0, sizeof(surface->position), false))
            return SOLIN_DISPLAY_INVALID;
        memcpy(&surface->position, (const void *)a0, sizeof(surface->position));
        return 0;
    }
    if (surface->owner != pid)
        return SOLIN_DISPLAY_INVALID;
    switch (op) {
    case SOLIN_WINDOW_GPU_AVAILABLE:
        return !surface->fullscreen && gpu_stream_alive(manager_gpu) ? 1 : 0;
    case SOLIN_WINDOW_GPU_PUBLISH:
        return publish_gpu_surface(surface, a0);
    case SOLIN_WINDOW_CLIPBOARD_COPY: case SOLIN_WINDOW_CLIPBOARD_PASTE:
        return clipboard_text(op, surface, a0);
    case SOLIN_WINDOW_PRESENT:
        return transfer_pixels(surface, a0, op, a1);
    case SOLIN_WINDOW_EVENT:
        return read_event(surface, a0, a1 != 0);
    case SOLIN_WINDOW_DROP:
        remove_window(surface);
        return 0;
    case SOLIN_WINDOW_FULLSCREEN:
        if (a0 > 1)
            return SOLIN_DISPLAY_INVALID;
        surface->wants_fullscreen = a0;
        surface->fullscreen_request = true;
        return 0;
    case SOLIN_WINDOW_POINTER: {
        struct solin_window_pointer pointer = {
            pointer_x, pointer_y, surface->position.x, surface->position.y, pointer_buttons,
        };
        if (!user_range(a0, sizeof(pointer), true))
            return SOLIN_DISPLAY_INVALID;
        memcpy((void *)a0, &pointer, sizeof(pointer));
        return 0;
    }
    default:
        return SOLIN_DISPLAY_INVALID;
    }
}
