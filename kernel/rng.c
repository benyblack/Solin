#include "arch.h"
#include "rng.h"
#include "solin.h"
#include "user_abi.h"
#include <string.h>

enum {
    MAGIC = 0, VERSION = 4, DEVICE = 8, FEATURES = 0x10, FEATURE_SEL = 0x14,
    DRIVER_FEATURES = 0x20, DRIVER_SEL = 0x24, QUEUE_SEL = 0x30,
    QUEUE_MAX = 0x34, QUEUE_NUM = 0x38, QUEUE_READY = 0x44, NOTIFY = 0x50,
    INT_STATUS = 0x60, INT_ACK = 0x64, STATUS = 0x70, DESC_ADDR = 0x80,
    AVAIL_ADDR = 0x90, USED_ADDR = 0xa0
};
enum {
    ACKNOWLEDGE = 1, DRIVER = 2, DRIVER_OK = 4, FEATURES_OK = 8,
    DEVICE_NEEDS_RESET = 64, FAILED = 128,
    FEATURE_VERSION_1 = 1, NO_INTERRUPT = 1, DEVICE_WRITES = 2
};

/* One writable descriptor in a split queue. Only the kernel owns DMA memory. */
static _Alignas(16) struct { uint64_t address; uint32_t bytes; uint16_t flags, next; } desc;
static struct { uint16_t flags, index, ring[1]; } avail;
static volatile struct {
    uint16_t flags, index;
    struct { uint32_t id, bytes; } ring[1];
} used;
static uint8_t bytes[RNG_READ_MAX];
static unsigned cursor, remaining;
static uint16_t consumed;
static uintptr_t base;
static bool ready;
#define REG(offset) (*(volatile uint32_t *)(base + (offset)))

static void set_address(unsigned reg, uintptr_t address)
{
    REG(reg) = (uint32_t)address;
    REG(reg + 4) = (uint32_t)(address >> 32);
}

static void post_buffer(void)
{
    arch_barrier();
    ++avail.index;
    arch_barrier();
    REG(NOTIFY) = 0;
}

static bool fail(void)
{
    ready = false;
    REG(STATUS) |= FAILED;
    return false;
}

bool rng_init(void)
{
    /* QEMU virt exposes 32 transports, 0x200 bytes apart. Device 4 is entropy. */
    for (base = 0x0a000000; base < 0x0a004000; base += 0x200)
        if (REG(MAGIC) == 0x74726976 && REG(VERSION) == 2 && REG(DEVICE) == 4)
            break;
    if (base == 0x0a004000)
        return false;
    REG(STATUS) = 0;
    uint64_t start = timer_ticks();
    while (REG(STATUS))
        if (timer_ticks() - start >= timer_frequency())
            return false;
    REG(STATUS) = ACKNOWLEDGE;
    REG(STATUS) = ACKNOWLEDGE | DRIVER;
    REG(FEATURE_SEL) = 1;
    if (!(REG(FEATURES) & FEATURE_VERSION_1))
        return fail();
    REG(DRIVER_SEL) = 0;
    REG(DRIVER_FEATURES) = 0;
    REG(DRIVER_SEL) = 1;
    REG(DRIVER_FEATURES) = FEATURE_VERSION_1;
    REG(STATUS) |= FEATURES_OK;
    REG(QUEUE_SEL) = 0;
    if (!(REG(STATUS) & FEATURES_OK) || REG(QUEUE_READY) || !REG(QUEUE_MAX))
        return fail();

    desc.address = (uintptr_t)bytes;
    desc.bytes = sizeof(bytes);
    desc.flags = DEVICE_WRITES;
    avail.flags = NO_INTERRUPT;
    REG(QUEUE_NUM) = 1;
    set_address(DESC_ADDR, (uintptr_t)&desc);
    set_address(AVAIL_ADDR, (uintptr_t)&avail);
    set_address(USED_ADDR, (uintptr_t)&used);
    arch_barrier();
    REG(QUEUE_READY) = 1;
    REG(STATUS) |= DRIVER_OK;
    post_buffer();
    ready = true;
    return true;
}

long rng_read(void *out, size_t count, bool nonblocking)
{
    if (!count)
        return 0;
    if (!ready)
        return SOLIN_FILE_IO;
    if (!remaining) {
        uint64_t start = timer_ticks();
        while (used.index == consumed) {
            if ((REG(STATUS) & DEVICE_NEEDS_RESET) ||
                timer_ticks() - start >= 2 * timer_frequency()) {
                fail();
                return SOLIN_FILE_IO;
            }
            if (nonblocking)
                return SOLIN_NET_AGAIN;
        }
        arch_barrier();
        REG(INT_ACK) = REG(INT_STATUS) & 3;
        unsigned count_read = used.ring[0].bytes;
        if ((uint16_t)(used.index - consumed) != 1 || used.ring[0].id != 0 ||
            !count_read || count_read > sizeof(bytes)) {
            fail();
            return SOLIN_FILE_IO;
        }
        ++consumed;
        cursor = 0;
        remaining = count_read;
    }

    if (count > remaining)
        count = remaining;
    memcpy(out, bytes + cursor, count);
    cursor += count;
    remaining -= count;
    if (!remaining)
        post_buffer();
    return count;
}
