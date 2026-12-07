#include "arch.h"
#include "display.h"
#include "solin.h"
#include <string.h>

/* Modern VirtIO MMIO control queue. Every request completes synchronously. */
enum {
    MMIO_FIRST = 0x0a000000, MMIO_END = 0x0a004000, MMIO_STEP = 0x200,
    MAGIC = 0x00, VERSION = 0x04, DEVICE = 0x08, FEATURES = 0x10, FEATURE_SEL = 0x14,
    DRIVER_FEATURES = 0x20, DRIVER_SEL = 0x24, QUEUE_SEL = 0x30, QUEUE_MAX = 0x34,
    QUEUE_NUM = 0x38, QUEUE_READY = 0x44, NOTIFY = 0x50, INT_STATUS = 0x60,
    INT_ACK = 0x64, STATUS = 0x70, DESC_ADDR = 0x80, AVAIL_ADDR = 0x90, USED_ADDR = 0xa0,
    STATUS_ACK = 1, STATUS_DRIVER = 2, STATUS_DRIVER_OK = 4, STATUS_FEATURES_OK = 8,
    STATUS_FAILED = 128,
    CONTROL_QUEUE = 0, QUEUE_SIZE = 8, NEXT = 1, DEVICE_WRITES = 2, NO_INTERRUPT = 1,
    GPU_DEVICE = 16, RESOURCE = 1, SCANOUT = 0, B8G8R8X8_UNORM = 2,
    RESOURCE_CREATE_2D = 0x101, SET_SCANOUT = 0x103, RESOURCE_FLUSH = 0x104,
    TRANSFER_TO_HOST_2D = 0x105, RESOURCE_ATTACH_BACKING = 0x106, OK_NODATA = 0x1100,
};

struct descriptor { uint64_t address; uint32_t bytes; uint16_t flags, next; };
struct gpu_header { uint32_t type, flags; uint64_t fence; uint32_t context, reserved; };
struct gpu_rect { uint32_t x, y, width, height; };
struct gpu_create { struct gpu_header header; uint32_t id, format, width, height; };
struct gpu_backing {
    struct gpu_header header;
    uint32_t id, entries;
    uint64_t address;
    uint32_t length, padding;
};
struct gpu_scanout { struct gpu_header header; struct gpu_rect rect; uint32_t output, id; };
struct gpu_transfer {
    struct gpu_header header;
    struct gpu_rect rect;
    uint64_t offset;
    uint32_t id, padding;
};
struct gpu_flush { struct gpu_header header; struct gpu_rect rect; uint32_t id, padding; };

static uintptr_t base;
static bool ready;
#define REG(offset) (*(volatile uint32_t *)(base + (offset)))

static _Alignas(16) struct descriptor desc[QUEUE_SIZE];
static struct { uint16_t flags, index, ring[QUEUE_SIZE]; } avail;
static volatile struct {
    uint16_t flags, index;
    struct { uint32_t id, bytes; } ring[QUEUE_SIZE];
} used;
static union {
    struct gpu_create create;
    struct gpu_backing backing;
    struct gpu_scanout scanout;
    struct gpu_transfer transfer;
    struct gpu_flush flush;
} request;
static volatile struct gpu_header response;
static uint32_t (*backing)[SOLIN_DISPLAY_WIDTH];
static const size_t backing_bytes = SOLIN_DISPLAY_HEIGHT * SOLIN_DISPLAY_WIDTH * sizeof(uint32_t);

static void set_address(unsigned reg, uintptr_t address)
{
    REG(reg) = (uint32_t)address;
    REG(reg + 4) = (uint32_t)(address >> 32);
}

static void fail(void)
{
    ready = false;
    REG(STATUS) |= STATUS_FAILED;
}

static bool configure_queue(void)
{
    REG(STATUS) = 0;
    uint64_t start = timer_ticks();
    while (REG(STATUS))
        if (timer_ticks() - start > timer_frequency())
            return false;
    REG(STATUS) = STATUS_ACK;
    REG(STATUS) = STATUS_ACK | STATUS_DRIVER;
    REG(FEATURE_SEL) = 1;
    if (!(REG(FEATURES) & 1))
        return false;
    REG(DRIVER_SEL) = 0;
    REG(DRIVER_FEATURES) = 0;
    REG(DRIVER_SEL) = 1;
    REG(DRIVER_FEATURES) = 1; /* VIRTIO_F_VERSION_1 */
    REG(STATUS) |= STATUS_FEATURES_OK;
    if (!(REG(STATUS) & STATUS_FEATURES_OK))
        return false;

    REG(QUEUE_SEL) = CONTROL_QUEUE;
    if (REG(QUEUE_READY) || REG(QUEUE_MAX) < QUEUE_SIZE)
        return false;
    REG(QUEUE_NUM) = QUEUE_SIZE;
    set_address(DESC_ADDR, (uintptr_t)desc);
    set_address(AVAIL_ADDR, (uintptr_t)&avail);
    set_address(USED_ADDR, (uintptr_t)&used);
    avail.flags = NO_INTERRUPT;
    arch_barrier();
    REG(QUEUE_READY) = 1;
    REG(STATUS) |= STATUS_DRIVER_OK;
    return true;
}

static bool submit(unsigned bytes)
{
    uint16_t index = avail.index;
    unsigned slot = index % QUEUE_SIZE;
    response.type = 0;
    desc[0] = (struct descriptor){(uintptr_t)&request, bytes, NEXT, 1};
    desc[1] = (struct descriptor){(uintptr_t)&response, sizeof(response), DEVICE_WRITES, 0};
    avail.ring[slot] = 0;
    arch_barrier();
    avail.index = (uint16_t)(index + 1);
    arch_barrier();
    REG(NOTIFY) = CONTROL_QUEUE;
    uint64_t start = timer_ticks();
    while (used.index == index)
        if (timer_ticks() - start > timer_frequency())
            return false;
    arch_barrier();
    REG(INT_ACK) = REG(INT_STATUS) & 3;
    return used.index == (uint16_t)(index + 1) && used.ring[slot].id == 0 &&
           used.ring[slot].bytes == sizeof(response) && response.type == OK_NODATA;
}

static bool flush(struct gpu_rect rect)
{
    uint64_t offset = ((uint64_t)rect.y * SOLIN_DISPLAY_WIDTH + rect.x) * sizeof(uint32_t);
    request.transfer = (struct gpu_transfer){.header = {.type = TRANSFER_TO_HOST_2D}, .rect = rect,
                                            .offset = offset, .id = RESOURCE};
    if (!submit(sizeof(request.transfer)))
        return false;
    request.flush = (struct gpu_flush){.header = {.type = RESOURCE_FLUSH}, .rect = rect, .id = RESOURCE};
    return submit(sizeof(request.flush));
}

static bool configure_scanout(void)
{
    const struct gpu_rect screen = {0, 0, SOLIN_DISPLAY_WIDTH, SOLIN_DISPLAY_HEIGHT};
    request.create = (struct gpu_create){.header = {.type = RESOURCE_CREATE_2D}, .id = RESOURCE,
                                         .format = B8G8R8X8_UNORM, .width = screen.width,
                                         .height = screen.height};
    if (!submit(sizeof(request.create)))
        return false;
    request.backing = (struct gpu_backing){.header = {.type = RESOURCE_ATTACH_BACKING},
                                           .id = RESOURCE, .entries = 1,
                                           .address = (uintptr_t)backing, .length = backing_bytes};
    if (!submit(sizeof(request.backing)))
        return false;
    request.scanout = (struct gpu_scanout){.header = {.type = SET_SCANOUT}, .rect = screen,
                                           .output = SCANOUT, .id = RESOURCE};
    return submit(sizeof(request.scanout)) && flush(screen);
}

void display_init(void)
{
    for (base = MMIO_FIRST; base < MMIO_END; base += MMIO_STEP) {
        if (REG(MAGIC) != 0x74726976 || REG(VERSION) != 2 || REG(DEVICE) != GPU_DEVICE)
            continue;
        backing = user_display_backing(backing_bytes);
        if (backing)
            memset(backing, 0, backing_bytes);
        if (backing && configure_queue() && configure_scanout())
            ready = true;
        else {
            fail();
            console_print("Display unavailable.\n");
        }
        break;
    }
}

int display_dimensions(struct solin_display_size *out)
{
    if (!ready)
        return SOLIN_DISPLAY_UNAVAILABLE;
    *out = (struct solin_display_size){SOLIN_DISPLAY_WIDTH, SOLIN_DISPLAY_HEIGHT};
    return 0;
}

int display_draw(unsigned x, unsigned y, unsigned width, unsigned height,
                 const uint32_t *pixels, unsigned stride)
{
    if (!ready)
        return SOLIN_DISPLAY_UNAVAILABLE;
    for (unsigned row = 0; row < height; ++row)
        memcpy(&backing[y + row][x], (const unsigned char *)pixels + (size_t)row * stride * sizeof(*pixels),
               width * sizeof(*pixels));
    if (!flush((struct gpu_rect){x, y, width, height})) {
        fail();
        return SOLIN_DISPLAY_IO;
    }
    return 0;
}
