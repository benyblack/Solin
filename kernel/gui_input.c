#include "arch.h"
#include "display.h"
#include "gui_abi.h"
#include "gui_input.h"
#include "solin.h"

enum {
    MAGIC = 0, VERSION = 4, DEVICE = 8, FEATURES = 0x10, FEATURE_SEL = 0x14,
    DRIVER_FEATURES = 0x20, DRIVER_SEL = 0x24, QUEUE_SEL = 0x30,
    QUEUE_MAX = 0x34, QUEUE_NUM = 0x38, QUEUE_READY = 0x44, NOTIFY = 0x50,
    INT_STATUS = 0x60, INT_ACK = 0x64, STATUS = 0x70, DESC_ADDR = 0x80,
    AVAIL_ADDR = 0x90, USED_ADDR = 0xa0, CONFIG = 0x100
};
enum {
    ACKNOWLEDGE = 1, DRIVER = 2, DRIVER_OK = 4, FEATURES_OK = 8,
    DEVICE_NEEDS_RESET = 64, FAILED = 128,
    FEATURE_VERSION_1 = 1, NO_INTERRUPT = 1, DEVICE_WRITES = 2,
    INPUT_DEVICE = 18, EVENT_QUEUE = 0, STATUS_QUEUE = 1,
    QUEUE_SIZE = 32, EVENT_COUNT = 128,
    POINTER_EVENT_MAX = QUEUE_SIZE + 1
};
enum {
    CONFIG_EV_BITS = 0x11, CONFIG_ABS_INFO = 0x12,
    EV_SYN = 0, EV_KEY = 1, EV_ABS = 3, SYN_REPORT = 0,
    ABS_X = 0, ABS_Y = 1, KEY_A = 30,
    KEY_LEFTCTRL = 29, KEY_LEFTSHIFT = 42, KEY_RIGHTSHIFT = 54,
    KEY_CAPSLOCK = 58, KEY_NUMLOCK = 69, KEY_RIGHTCTRL = 97, KEY_DELETE = 111,
    KEY_LEFTALT = 56, KEY_RIGHTALT = 100, KEY_LEFTMETA = 125, KEY_RIGHTMETA = 126,
    X11_KEYCODE_OFFSET = 8, KEY_PHYSICAL_MAX = 255 - X11_KEYCODE_OFFSET,
    BTN_LEFT = 0x110, BTN_MIDDLE = 0x112
};

struct raw_event {
    uint16_t type, code;
    uint32_t value;
};

_Static_assert(sizeof(struct raw_event) == 8, "virtio input event");

struct descriptor {
    uint64_t address;
    uint32_t bytes;
    uint16_t flags, next;
};

struct input_queue {
    _Alignas(16) struct descriptor desc[QUEUE_SIZE];
    struct { uint16_t flags, index, ring[QUEUE_SIZE]; } avail;
    volatile struct {
        uint16_t flags, index;
        struct { uint32_t id, bytes; } ring[QUEUE_SIZE];
    } used;
    uint16_t consumed;
};

struct input_device {
    uintptr_t base;
    struct input_queue eventq, statusq;
    volatile struct raw_event buffers[QUEUE_SIZE];
};

struct axis {
    int32_t minimum, maximum, raw;
};

/* The kernel identity map gives these resident buffers their DMA addresses. */
static struct input_device keyboard, tablet;
static bool discovered;
static struct axis axes[2];
static unsigned pointer_x, pointer_y, button_count;
static struct { uint8_t button, value; } button_events[QUEUE_SIZE];
static unsigned shifts, controls, alts, supers;
static bool caps_lock, caps_lock_held, num_lock, num_lock_held;
static uint16_t held_keys[KEY_DELETE + 1];
static solin_gui_event_t events[EVENT_COUNT];
static unsigned head, event_count;

#define REG(base, offset) (*(volatile uint32_t *)((base) + (offset)))

static void set_address(uintptr_t base, unsigned reg, uintptr_t address)
{
    REG(base, reg) = (uint32_t)address;
    REG(base, reg + 4) = (uint32_t)(address >> 32);
}

static bool negotiate(uintptr_t base)
{
    REG(base, STATUS) = 0;
    uint64_t start = timer_ticks();
    while (REG(base, STATUS))
        if (timer_ticks() - start >= timer_frequency())
            return false;
    REG(base, STATUS) = ACKNOWLEDGE;
    REG(base, STATUS) = ACKNOWLEDGE | DRIVER;
    REG(base, FEATURE_SEL) = 1;
    if (!(REG(base, FEATURES) & FEATURE_VERSION_1))
        return false;
    REG(base, DRIVER_SEL) = 0;
    REG(base, DRIVER_FEATURES) = 0;
    REG(base, DRIVER_SEL) = 1;
    REG(base, DRIVER_FEATURES) = FEATURE_VERSION_1;
    REG(base, STATUS) |= FEATURES_OK;
    return (REG(base, STATUS) & FEATURES_OK) != 0;
}

static volatile uint8_t *select_config(uintptr_t base, unsigned select, unsigned subsel)
{
    volatile uint8_t *config = (volatile uint8_t *)(base + CONFIG);
    config[0] = select;
    config[1] = subsel;
    arch_barrier();
    return config;
}

static bool has_event(uintptr_t base, unsigned type, unsigned code)
{
    const volatile uint8_t *config = select_config(base, CONFIG_EV_BITS, type);
    return code / 8 < config[2] && (config[8 + code / 8] & (1u << (code % 8)));
}

static bool read_axis(uintptr_t base, unsigned code, struct axis *axis)
{
    const volatile uint8_t *config = select_config(base, CONFIG_ABS_INFO, code);
    if (config[2] < 8)
        return false;
    axis->minimum = (int32_t)REG(base, CONFIG + 8);
    axis->maximum = (int32_t)REG(base, CONFIG + 12);
    axis->raw = axis->minimum;
    return axis->minimum < axis->maximum;
}

static bool setup_queue(uintptr_t base, unsigned number, struct input_queue *queue)
{
    REG(base, QUEUE_SEL) = number;
    if (REG(base, QUEUE_READY) || REG(base, QUEUE_MAX) < QUEUE_SIZE)
        return false;
    queue->avail.flags = NO_INTERRUPT;
    REG(base, QUEUE_NUM) = QUEUE_SIZE;
    set_address(base, DESC_ADDR, (uintptr_t)queue->desc);
    set_address(base, AVAIL_ADDR, (uintptr_t)&queue->avail);
    set_address(base, USED_ADDR, (uintptr_t)&queue->used);
    arch_barrier();
    REG(base, QUEUE_READY) = 1;
    return true;
}

static void post(struct input_queue *queue, unsigned id)
{
    uint16_t index = queue->avail.index;
    queue->avail.ring[index % QUEUE_SIZE] = id;
    arch_barrier();
    queue->avail.index = (uint16_t)(index + 1);
}

static bool start_device(uintptr_t base, struct input_device *device)
{
    if (!setup_queue(base, EVENT_QUEUE, &device->eventq) ||
        !setup_queue(base, STATUS_QUEUE, &device->statusq))
        return false;

    for (unsigned id = 0; id < QUEUE_SIZE; ++id) {
        device->eventq.desc[id] = (struct descriptor){
            (uintptr_t)&device->buffers[id], sizeof(struct raw_event), DEVICE_WRITES, 0
        };
        post(&device->eventq, id);
    }
    arch_barrier();
    REG(base, STATUS) |= DRIVER_OK;
    REG(base, NOTIFY) = EVENT_QUEUE;
    device->base = base;
    return true;
}

static void discover_input(void)
{
    /* QEMU virt exposes 32 transports, 0x200 bytes apart. */
    for (uintptr_t base = 0x0a000000; base < 0x0a004000; base += 0x200) {
        if (REG(base, MAGIC) != 0x74726976 ||
            REG(base, VERSION) != 2 || REG(base, DEVICE) != INPUT_DEVICE)
            continue;
        if (negotiate(base)) {
            if (!tablet.base && has_event(base, EV_ABS, ABS_X) &&
                has_event(base, EV_ABS, ABS_Y) &&
                read_axis(base, ABS_X, &axes[ABS_X]) &&
                read_axis(base, ABS_Y, &axes[ABS_Y]) && start_device(base, &tablet))
                continue;
            if (!keyboard.base && has_event(base, EV_KEY, KEY_A) &&
                start_device(base, &keyboard))
                continue;
        }
        REG(base, STATUS) |= FAILED;
    }
    discovered = true;
}

static void enqueue(solin_gui_event_t event)
{
    events[(head + event_count) % EVENT_COUNT] = event;
    ++event_count;
}

static void set_modifier(unsigned *state, unsigned bit, unsigned value)
{
    if (value == SOLIN_GUI_RELEASE)
        *state &= ~bit;
    else
        *state |= bit;
}

static unsigned translate_key(unsigned code)
{
    /* Linux input key codes used by virtio-input, in US QWERTY order. */
    static const char keys[KEY_DELETE + 1][2] = {
        [2] = {'1', '!'}, [3] = {'2', '@'}, [4] = {'3', '#'}, [5] = {'4', '$'},
        [6] = {'5', '%'}, [7] = {'6', '^'}, [8] = {'7', '&'}, [9] = {'8', '*'},
        [10] = {'9', '('}, [11] = {'0', ')'}, [12] = {'-', '_'}, [13] = {'=', '+'},
        [14] = {'\b', '\b'}, [15] = {'\t', '\t'},
        [16] = {'q', 'Q'}, [17] = {'w', 'W'}, [18] = {'e', 'E'}, [19] = {'r', 'R'},
        [20] = {'t', 'T'}, [21] = {'y', 'Y'}, [22] = {'u', 'U'}, [23] = {'i', 'I'},
        [24] = {'o', 'O'}, [25] = {'p', 'P'}, [26] = {'[', '{'}, [27] = {']', '}'},
        [28] = {'\n', '\n'},
        [30] = {'a', 'A'}, [31] = {'s', 'S'}, [32] = {'d', 'D'}, [33] = {'f', 'F'},
        [34] = {'g', 'G'}, [35] = {'h', 'H'}, [36] = {'j', 'J'}, [37] = {'k', 'K'},
        [38] = {'l', 'L'}, [39] = {';', ':'}, [40] = {'\'', '"'}, [41] = {'`', '~'},
        [43] = {'\\', '|'}, [44] = {'z', 'Z'}, [45] = {'x', 'X'}, [46] = {'c', 'C'},
        [47] = {'v', 'V'}, [48] = {'b', 'B'}, [49] = {'n', 'N'}, [50] = {'m', 'M'},
        [51] = {',', '<'}, [52] = {'.', '>'}, [53] = {'/', '?'}, [57] = {' ', ' '},
        [96] = {'\n', '\n'},
    };
    switch (code) {
    case 1: return SOLIN_GUI_ESCAPE;
    case 102: return SOLIN_GUI_HOME;
    case 103: return SOLIN_GUI_UP;
    case 105: return SOLIN_GUI_LEFT;
    case 106: return SOLIN_GUI_RIGHT;
    case 107: return SOLIN_GUI_END;
    case 108: return SOLIN_GUI_DOWN;
    case KEY_DELETE: return SOLIN_GUI_DELETE;
    }
    unsigned key = keys[code][0];
    if (key >= 'a' && key <= 'z') {
        if (controls)
            return key - 'a' + 1;
        return keys[code][(shifts != 0) != caps_lock];
    }
    return keys[code][shifts != 0];
}

static unsigned modifier_state(void)
{
    return (shifts ? SOLIN_GUI_MOD_SHIFT : 0) |
           (caps_lock ? SOLIN_GUI_MOD_CAPS_LOCK : 0) |
           (controls ? SOLIN_GUI_MOD_CONTROL : 0) |
           (alts ? SOLIN_GUI_MOD_ALT : 0) |
           (num_lock ? SOLIN_GUI_MOD_NUM_LOCK : 0) |
           (supers ? SOLIN_GUI_MOD_SUPER : 0);
}

static void toggle_lock(bool *lock, bool *held, unsigned value)
{
    if (value == SOLIN_GUI_PRESS && !*held)
        *lock = !*lock;
    *held = value != SOLIN_GUI_RELEASE;
}

static void keyboard_event(struct raw_event event)
{
    unsigned code = event.code, value = event.value;
    if (event.type != EV_KEY || !code || code > KEY_PHYSICAL_MAX || value > SOLIN_GUI_REPEAT)
        return;
    unsigned modifiers = modifier_state(), key = 0;
    switch (code) {
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT:
        set_modifier(&shifts, code == KEY_LEFTSHIFT ? 1 : 2, value);
        break;
    case KEY_LEFTCTRL: case KEY_RIGHTCTRL:
        set_modifier(&controls, code == KEY_LEFTCTRL ? 1 : 2, value);
        break;
    case KEY_LEFTALT: case KEY_RIGHTALT:
        set_modifier(&alts, code == KEY_LEFTALT ? 1 : 2, value);
        break;
    case KEY_LEFTMETA: case KEY_RIGHTMETA:
        set_modifier(&supers, code == KEY_LEFTMETA ? 1 : 2, value);
        break;
    case KEY_CAPSLOCK:
        toggle_lock(&caps_lock, &caps_lock_held, value);
        break;
    case KEY_NUMLOCK:
        toggle_lock(&num_lock, &num_lock_held, value);
        break;
    default:
        if (code > KEY_DELETE)
            break;
        key = held_keys[code];
        if (value == SOLIN_GUI_RELEASE)
            held_keys[code] = 0;
        else if (!key)
            held_keys[code] = key = translate_key(code);
    }
    enqueue((solin_gui_event_t){SOLIN_GUI_KEY, code, modifiers, key, value});
}

static unsigned scale_axis(const struct axis *axis, unsigned pixels)
{
    if (axis->raw <= axis->minimum)
        return 0;
    if (axis->raw >= axis->maximum)
        return pixels - 1;
    uint64_t range = (int64_t)axis->maximum - axis->minimum;
    uint64_t position = (int64_t)axis->raw - axis->minimum;
    return (position * (pixels - 1) + range / 2) / range;
}

static void publish_pointer(void)
{
    struct solin_display_size size = {SOLIN_DISPLAY_WIDTH, SOLIN_DISPLAY_HEIGHT};
    display_dimensions(&size);
    unsigned x = scale_axis(&axes[ABS_X], size.width);
    unsigned y = scale_axis(&axes[ABS_Y], size.height);
    if (x != pointer_x || y != pointer_y) {
        pointer_x = x;
        pointer_y = y;
        enqueue((solin_gui_event_t){SOLIN_GUI_MOTION, x, y, 0, 0});
    }
    for (unsigned i = 0; i < button_count; ++i)
        enqueue((solin_gui_event_t){SOLIN_GUI_BUTTON, x, y,
                button_events[i].button, button_events[i].value});
    button_count = 0;
}

static void tablet_event(struct raw_event event)
{
    if (event.type == EV_ABS && event.code <= ABS_Y)
        axes[event.code].raw = (int32_t)event.value;
    else if (event.type == EV_KEY && event.code >= BTN_LEFT &&
               event.code <= BTN_MIDDLE && event.value <= SOLIN_GUI_PRESS) {
        button_events[button_count].button = SOLIN_GUI_BUTTON_PRIMARY + event.code - BTN_LEFT;
        button_events[button_count].value = event.value;
        /* A report with a full posted queue of edges may need room for its SYN. */
        if (++button_count == QUEUE_SIZE)
            publish_pointer();
    } else if (event.type == EV_SYN && event.code == SYN_REPORT)
        /* Commit both axes together and attach that position to button events. */
        publish_pointer();
}

static void poll_device(struct input_device *device, void (*receive)(struct raw_event))
{
    uintptr_t base = device->base;
    if (!base)
        return;
    struct input_queue *queue = &device->eventq;
    unsigned interrupt = REG(base, INT_STATUS) & 3;
    if (interrupt)
        REG(base, INT_ACK) = interrupt;
    uint16_t pending = (uint16_t)(queue->used.index - queue->consumed);
    if ((REG(base, STATUS) & DEVICE_NEEDS_RESET) || pending > QUEUE_SIZE)
        goto failed;
    arch_barrier();
    uint16_t previous = queue->consumed;
    while (pending && event_count <= EVENT_COUNT - POINTER_EVENT_MAX) {
        unsigned slot = queue->consumed % QUEUE_SIZE;
        unsigned id = queue->used.ring[slot].id;
        if (id >= QUEUE_SIZE || queue->used.ring[slot].bytes != sizeof(struct raw_event))
            goto failed;
        receive(device->buffers[id]);
        ++queue->consumed;
        --pending;
        post(queue, id);
    }
    if (previous != queue->consumed) {
        arch_barrier();
        REG(base, NOTIFY) = EVENT_QUEUE;
    }
    return;
failed:
    REG(base, STATUS) |= FAILED;
    device->base = 0;
}

bool gui_input_ready(void)
{
    if (!discovered)
        discover_input();
    if (!event_count) {
        poll_device(&keyboard, keyboard_event);
        poll_device(&tablet, tablet_event);
    }
    return event_count || (!keyboard.base && !tablet.base);
}

int gui_input_next(solin_gui_event_t *event)
{
    if (!gui_input_ready())
        return 0;
    if (!event_count)
        return -1;
    *event = events[head];
    head = (head + 1) % EVENT_COUNT;
    --event_count;
    return 1;
}
