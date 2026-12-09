#include "arch.h"
#include "audio.h"
#include "audio_abi.h"
#include "solin.h"
#include "user_abi.h"
#include <stdbool.h>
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
    FEATURE_VERSION_1 = 1, NO_INTERRUPT = 1, TX_QUEUE = 1,
    QUEUE_SIZE = 2,
};

struct packet {
    /* Each PCM2 record carries a frame count and guest monotonic timestamps.
       Zero frames is a flush. Keeping it on the TX queue preserves ordering. */
    uint32_t magic, frames;
    uint64_t submitted_ms, presentation_ms;
    int16_t samples[SOLIN_AUDIO_MAX_FRAMES * SOLIN_AUDIO_CHANNELS];
};

static _Alignas(16) struct { uint64_t address; uint32_t bytes; uint16_t flags, next; } desc[QUEUE_SIZE];
static struct { uint16_t flags, index, ring[QUEUE_SIZE]; } avail;
static volatile struct {
    uint16_t flags, index;
    struct { uint32_t id, bytes; } ring[QUEUE_SIZE];
} used;
static struct packet packets[QUEUE_SIZE];
static uint16_t produced;
static unsigned owner;
static uintptr_t base;
static bool ready;
#define REG(offset) (*(volatile uint32_t *)(base + (offset)))

static void set_address(unsigned reg, uintptr_t address)
{
    REG(reg) = (uint32_t)address;
    REG(reg + 4) = (uint32_t)(address >> 32);
}

void audio_init(void)
{
    /* QEMU's single-port virtio console is the dedicated GUI audio chardev.
       With MULTIPORT unnegotiated, port zero uses queue one to transmit. */
    for (base = 0x0a000000; base < 0x0a004000; base += 0x200)
        if (REG(MAGIC) == 0x74726976 && REG(VERSION) == 2 && REG(DEVICE) == 3)
            break;
    if (base == 0x0a004000)
        return;
    REG(STATUS) = 0;
    uint64_t start = timer_ticks();
    while (REG(STATUS))
        if (timer_ticks() - start >= timer_frequency())
            return;
    REG(STATUS) = ACKNOWLEDGE;
    REG(STATUS) = ACKNOWLEDGE | DRIVER;
    REG(FEATURE_SEL) = 1;
    if (!(REG(FEATURES) & FEATURE_VERSION_1)) {
        REG(STATUS) |= FAILED;
        return;
    }
    REG(DRIVER_SEL) = 0;
    REG(DRIVER_FEATURES) = 0;
    REG(DRIVER_SEL) = 1;
    REG(DRIVER_FEATURES) = FEATURE_VERSION_1;
    REG(STATUS) |= FEATURES_OK;
    REG(QUEUE_SEL) = TX_QUEUE;
    if (!(REG(STATUS) & FEATURES_OK) || REG(QUEUE_READY) || REG(QUEUE_MAX) < QUEUE_SIZE) {
        REG(STATUS) |= FAILED;
        return;
    }
    avail.flags = NO_INTERRUPT;
    REG(QUEUE_NUM) = QUEUE_SIZE;
    set_address(DESC_ADDR, (uintptr_t)desc);
    set_address(AVAIL_ADDR, (uintptr_t)&avail);
    set_address(USED_ADDR, (uintptr_t)&used);
    arch_barrier();
    REG(QUEUE_READY) = 1;
    REG(STATUS) |= DRIVER_OK;
    ready = true;
}

static bool available(void)
{
    return ready && !(REG(STATUS) & DEVICE_NEEDS_RESET);
}

static void submit(const int16_t *samples, unsigned frames, uint64_t presentation_ms)
{
    unsigned slot = produced % QUEUE_SIZE;
    struct packet *packet = &packets[slot];
    unsigned bytes = frames * SOLIN_AUDIO_CHANNELS * sizeof(*samples);
    packet->magic = 0x324d4350;
    packet->frames = frames;
    packet->submitted_ms = uptime_millis();
    packet->presentation_ms = presentation_ms;
    if (bytes)
        memcpy(packet->samples, samples, bytes);
    desc[slot].address = (uintptr_t)packet;
    desc[slot].bytes = offsetof(struct packet, samples) + bytes;
    avail.ring[slot] = slot;
    REG(INT_ACK) = REG(INT_STATUS) & 3;
    arch_barrier();
    avail.index = ++produced;
    arch_barrier();
    REG(NOTIFY) = TX_QUEUE;
}

long audio_status(unsigned pid)
{
    if (!available())
        return SOLIN_FILE_IO;
    return owner && owner != pid ? SOLIN_FILE_BUSY : 0;
}

long audio_write(unsigned pid, const int16_t *samples, unsigned frames, uint64_t presentation_ms)
{
    long result = audio_status(pid);
    if (result)
        return result;
    /* Reserve the second slot for reset even when a write is in flight. */
    if (used.index != produced)
        return 0;
    arch_barrier();
    owner = pid;
    submit(samples, frames, presentation_ms);
    return frames;
}

long audio_reset(unsigned pid)
{
    if (owner != pid)
        return owner ? SOLIN_FILE_BUSY : 0;
    owner = 0;
    if (!available())
        return SOLIN_FILE_IO;
    submit(NULL, 0, 0);
    return 0;
}
