#include "gpu_stream.h"
#include "arch.h"
#include "fd_abi.h"
#include "process_abi.h"
#include "user_abi.h"
#include <string.h>

/* The GUI launcher maps this private exchange at the end of guest RAM.
 * Each process owns two single-producer/single-consumer byte rings. The
 * unprivileged ABI exposes byte copies, never the mapping or other slots. */
enum { RING = 131072, HEADER = 64, FIRST = 4096, CHANNEL_COUNT = 11, MAGIC = 0x31555047 };
enum { COMPOSITOR = 1u << 30, SERIAL_MASK = COMPOSITOR - 1 };
struct channel {
    volatile uint32_t generation, ack, tx_write, tx_read, rx_write, rx_read;
    uint8_t padding[HEADER - 6 * sizeof(uint32_t)];
    uint8_t tx[RING], rx[RING];
};
_Static_assert(FIRST + CHANNEL_COUNT * sizeof(struct channel) <= GPU_MAILBOX_BYTES, "GPU channels");
static struct channel *channels;
static struct channel *owned[SOLIN_PROCESS_MAX];
static uint32_t serial;

void gpu_stream_init(uintptr_t base)
{
    volatile uint32_t *description = (volatile uint32_t *)base;
    if (description[0] != MAGIC || description[1] != RING || description[2] != CHANNEL_COUNT)
        return;
    channels = (struct channel *)(base + FIRST);
    /* QEMU may preserve RAM across a warm reboot. Invalidate previous
       sessions before assigning slots to processes in the new kernel. */
    for (unsigned i = 0; i < CHANNEL_COUNT; ++i) {
        uint32_t previous = channels[i].ack & SERIAL_MASK;
        uint32_t generation = channels[i].generation & SERIAL_MASK;
        if (previous > serial)
            serial = previous;
        if (generation > serial)
            serial = generation;
        channels[i].generation = 0;
    }
    arch_barrier();
}

size_t gpu_stream_reserved(void)
{
    return channels ? GPU_MAILBOX_BYTES : 0;
}

void gpu_stream_release(unsigned slot)
{
    if (owned[slot]) {
        arch_barrier();
        owned[slot]->generation = 0;
        owned[slot] = NULL;
    }
}

uint32_t gpu_stream_session(unsigned slot, bool compositor)
{
    struct channel *c = owned[slot];
    if (!c)
        return 0;
    uint32_t generation = c->generation;
    return !!(generation & COMPOSITOR) == compositor && c->ack == generation ? generation : 0;
}

bool gpu_stream_alive(uint32_t session)
{
    if (!channels || !session)
        return false;
    for (unsigned i = 0; i < CHANNEL_COUNT; ++i)
        if (channels[i].generation == session)
            return channels[i].ack == session;
    return false;
}

long gpu_stream_io(unsigned slot, unsigned op, void *data, size_t count)
{
    if (!channels)
        return -1;
    struct channel *c = owned[slot];
    if (op == 0 || op == 4) {
        if (c)
            return -1;
        unsigned i = 0;
        while (i < CHANNEL_COUNT && channels[i].generation)
            ++i;
        if (i == CHANNEL_COUNT)
            return -1;
        owned[slot] = c = &channels[i];
        serial = serial % SERIAL_MASK + 1;
        c->tx_write = c->rx_read = 0;
        arch_barrier();
        c->generation = serial | (op == 4 ? COMPOSITOR : 0);
        return 0;
    }
    if (op == 3) {
        gpu_stream_release(slot);
        return 0;
    }
    if ((op != 1 && op != 2) || !c)
        return -1;
    uint32_t ack = c->ack;
    if (ack == (c->generation | 0x80000000u))
        return -1;
    if (ack != c->generation)
        return SOLIN_FD_WOULD_BLOCK;
    uint32_t pos = op == 1 ? c->tx_write : c->rx_read;
    uint32_t used = op == 1 ? pos - c->tx_read : c->rx_write - pos;
    arch_barrier();
    if (used > RING)
        return -1;
    size_t available = op == 1 ? RING - used : used;
    if (!available)
        return SOLIN_FD_WOULD_BLOCK;
    if (count > available)
        count = available;
    unsigned offset = pos % RING;
    if (count > RING - offset)
        count = RING - offset;
    if (op == 1)
        memcpy(c->tx + offset, data, count);
    else
        memcpy(data, c->rx + offset, count);
    arch_barrier();
    if (op == 1)
        c->tx_write = pos + count;
    else
        c->rx_read = pos + count;
    return count;
}
