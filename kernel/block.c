#include "block.h"
#include "solin.h"

/* Modern virtio-mmio split queue. Solin has one CPU and issues one request
   at a time. The identity map gives DMA buffers matching physical addresses. */
enum { QUEUE_SIZE = 8, NEXT = 1, DEVICE_WRITES = 2 };
enum {
    MAGIC = 0, VERSION = 4, DEVICE = 8, FEATURES = 0x10, FEATURE_SEL = 0x14,
    DRIVER_FEATURES = 0x20, DRIVER_SEL = 0x24, QUEUE_SEL = 0x30,
    QUEUE_MAX = 0x34, QUEUE_NUM = 0x38, QUEUE_READY = 0x44, NOTIFY = 0x50,
    INT_STATUS = 0x60, INT_ACK = 0x64, STATUS = 0x70,
    DESC_ADDR = 0x80, AVAIL_ADDR = 0x90, USED_ADDR = 0xa0, CAPACITY = 0x100
};
static uintptr_t base;
#define REG(offset) (*(volatile uint32_t *)(base + (offset)))

struct descriptor { uint64_t address; uint32_t bytes; uint16_t flags, next; };
static _Alignas(16) struct descriptor desc[QUEUE_SIZE];
static struct { uint16_t flags, index, ring[QUEUE_SIZE]; } avail;
static volatile struct {
    uint16_t flags, index;
    struct { uint32_t id, bytes; } ring[QUEUE_SIZE];
} used;
static struct { uint32_t type, reserved; uint64_t sector; } request;
static volatile uint8_t result;
static bool ready;

static void barrier(void)
{
    __asm__ volatile ("dmb sy" ::: "memory");
}

static void set_address(unsigned reg, uintptr_t address)
{
    REG(reg) = (uint32_t)address;
    REG(reg + 4) = (uint32_t)(address >> 32);
}

bool block_init(unsigned sectors_needed)
{
    /* QEMU virt exposes 32 transports, 0x200 bytes apart. */
    for (base = 0x0a000000; base < 0x0a004000; base += 0x200)
        if (REG(MAGIC) == 0x74726976 && REG(VERSION) == 2 && REG(DEVICE) == 2)
            break;
    if (base == 0x0a004000)
        return false;
    REG(STATUS) = 0;
    uint64_t start = timer_ticks();
    while (REG(STATUS))
        if (timer_ticks() - start > timer_frequency())
            return false;
    REG(STATUS) = 1; /* ACKNOWLEDGE */
    REG(STATUS) = 3; /* DRIVER */
    REG(FEATURE_SEL) = 0;
    if (REG(FEATURES) & (1u << 5)) /* Read-only block device. */
        return false;
    REG(FEATURE_SEL) = 1;
    if (!(REG(FEATURES) & 1))
        return false;
    REG(DRIVER_SEL) = 0;
    REG(DRIVER_FEATURES) = 0;
    REG(DRIVER_SEL) = 1;
    REG(DRIVER_FEATURES) = 1; /* VIRTIO_F_VERSION_1 */
    REG(STATUS) = 11;
    if (!(REG(STATUS) & 8))
        return false;
    REG(QUEUE_SEL) = 0;
    if (REG(QUEUE_READY) || REG(QUEUE_MAX) < QUEUE_SIZE)
        return false;
    if (!REG(CAPACITY + 4) && REG(CAPACITY) < sectors_needed)
        return false;
    REG(QUEUE_NUM) = QUEUE_SIZE;
    set_address(DESC_ADDR, (uintptr_t)desc);
    set_address(AVAIL_ADDR, (uintptr_t)&avail);
    set_address(USED_ADDR, (uintptr_t)&used);
    avail.flags = 1; /* Poll completions. */
    barrier();
    REG(QUEUE_READY) = 1;
    REG(STATUS) = 15; /* DRIVER_OK */
    ready = true;
    return true;
}

bool block_transfer(bool write, unsigned sector, void *buffer, unsigned bytes)
{
    if (!ready)
        return false;
    request.type = write ? 1 : 0;
    request.sector = sector;
    result = 0xff;
    desc[0] = (struct descriptor){(uintptr_t)&request, sizeof(request), NEXT, 1};
    desc[1] = (struct descriptor){(uintptr_t)buffer, bytes, write ? NEXT : NEXT | DEVICE_WRITES, 2};
    desc[2] = (struct descriptor){(uintptr_t)&result, 1, DEVICE_WRITES, 0};
    uint16_t index = avail.index;
    avail.ring[index % QUEUE_SIZE] = 0;
    barrier();
    avail.index = (uint16_t)(index + 1);
    barrier();
    REG(NOTIFY) = 0;
    uint64_t start = timer_ticks();
    while (used.index == index) {
        if (timer_ticks() - start > 2 * timer_frequency()) {
            ready = false;
            return false;
        }
    }
    barrier();
    REG(INT_ACK) = REG(INT_STATUS) & 3;
    return used.ring[index % QUEUE_SIZE].id == 0 && result == 0;
}
