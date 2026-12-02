#include "arch.h"
#include "ipv4.h"
#include "net_abi.h"
#include "netdev.h"
#include "solin.h"
#include <string.h>

enum {
    MAGIC = 0, VERSION = 4, DEVICE = 8, FEATURES = 0x10, FEATURE_SEL = 0x14,
    DRIVER_FEATURES = 0x20, DRIVER_SEL = 0x24, QUEUE_SEL = 0x30,
    QUEUE_MAX = 0x34, QUEUE_NUM = 0x38, QUEUE_READY = 0x44, NOTIFY = 0x50,
    INT_STATUS = 0x60, INT_ACK = 0x64, STATUS = 0x70, DESC_ADDR = 0x80,
    AVAIL_ADDR = 0x90, USED_ADDR = 0xa0, CONFIG_GENERATION = 0xfc, CONFIG = 0x100
};
enum {
    ACKNOWLEDGE = 1, DRIVER = 2, DRIVER_OK = 4, FEATURES_OK = 8,
    DEVICE_NEEDS_RESET = 64, FAILED = 128,
    FEATURE_MAC = 1 << 5, FEATURE_VERSION_1 = 1,
    NO_INTERRUPT = 1, DEVICE_WRITES = 2
};
enum {
    RX_QUEUE = 0, TX_QUEUE = 1, QUEUE_SIZE = 32, VIRTIO_HEADER = 12,
    MIN_WIRE_FRAME = 60, HELLO_ETHERTYPE = 0x88b5, HELLO_BACKLOG = 256
};

struct descriptor {
    uint64_t address;
    uint32_t bytes;
    uint16_t flags, next;
};

struct queue {
    _Alignas(16) struct descriptor desc[QUEUE_SIZE];
    struct { uint16_t flags, index, ring[QUEUE_SIZE]; } avail;
    _Alignas(4) volatile struct {
        uint16_t flags, index;
        struct { uint32_t id, bytes; } ring[QUEUE_SIZE];
    } used;
    uint16_t consumed;
};

struct packet {
    uint8_t header[VIRTIO_HEADER];
    uint8_t frame[SOLIN_ETH_FRAME_MAX];
};

/* The kernel identity map gives these resident buffers their DMA addresses. */
static struct queue rx, tx;
static struct packet rx_packets[QUEUE_SIZE], tx_packets[QUEUE_SIZE];
static uint32_t tx_busy;
static struct solin_netdev_stats counters;
static uintptr_t base;
static unsigned pending_hello;
#define REG(offset) (*(volatile uint32_t *)(base + (offset)))

static void set_address(unsigned reg, uintptr_t address)
{
    REG(reg) = (uint32_t)address;
    REG(reg + 4) = (uint32_t)(address >> 32);
}

static void fail(void)
{
    counters.ready = false;
    REG(STATUS) |= FAILED;
}

static bool setup_queue(unsigned number, struct queue *queue)
{
    REG(QUEUE_SEL) = number;
    if (REG(QUEUE_READY) || REG(QUEUE_MAX) < QUEUE_SIZE)
        return false;
    REG(QUEUE_NUM) = QUEUE_SIZE;
    set_address(DESC_ADDR, (uintptr_t)queue->desc);
    set_address(AVAIL_ADDR, (uintptr_t)&queue->avail);
    set_address(USED_ADDR, (uintptr_t)&queue->used);
    queue->avail.flags = NO_INTERRUPT;
    arch_barrier();
    REG(QUEUE_READY) = 1;
    return true;
}

static bool read_mac(void)
{
    const volatile uint8_t *config = (const volatile uint8_t *)(base + CONFIG);
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        uint32_t generation = REG(CONFIG_GENERATION);
        arch_barrier();
        for (unsigned i = 0; i < sizeof(counters.mac); ++i)
            counters.mac[i] = config[i];
        arch_barrier();
        if (generation == REG(CONFIG_GENERATION))
            return true;
    }
    return false;
}

static void publish(struct queue *queue, unsigned id)
{
    uint16_t index = queue->avail.index;
    queue->avail.ring[index % QUEUE_SIZE] = id;
    arch_barrier();
    queue->avail.index = (uint16_t)(index + 1);
}

static void notify(unsigned number)
{
    arch_barrier();
    REG(NOTIFY) = number;
}

bool netdev_init(void)
{
    /* QEMU virt exposes 32 transports, 0x200 bytes apart. */
    for (base = 0x0a000000; base < 0x0a004000; base += 0x200)
        if (REG(MAGIC) == 0x74726976 && REG(VERSION) == 2 && REG(DEVICE) == 1)
            break;
    if (base == 0x0a004000)
        return false;

    counters.present = true;
    REG(STATUS) = 0;
    uint64_t start = timer_ticks();
    while (REG(STATUS))
        if (timer_ticks() - start >= timer_frequency())
            return false;
    REG(STATUS) = ACKNOWLEDGE;
    REG(STATUS) = ACKNOWLEDGE | DRIVER;
    REG(FEATURE_SEL) = 0;
    bool has_mac = (REG(FEATURES) & FEATURE_MAC) != 0;
    REG(FEATURE_SEL) = 1;
    if (!has_mac || !(REG(FEATURES) & FEATURE_VERSION_1)) {
        fail();
        return false;
    }
    REG(DRIVER_SEL) = 0;
    REG(DRIVER_FEATURES) = FEATURE_MAC;
    REG(DRIVER_SEL) = 1;
    REG(DRIVER_FEATURES) = FEATURE_VERSION_1;
    REG(STATUS) |= FEATURES_OK;
    if (!(REG(STATUS) & FEATURES_OK) || !read_mac() ||
        !setup_queue(RX_QUEUE, &rx) || !setup_queue(TX_QUEUE, &tx)) {
        fail();
        return false;
    }

    for (unsigned id = 0; id < QUEUE_SIZE; ++id) {
        rx.desc[id] = (struct descriptor){
            (uintptr_t)&rx_packets[id], sizeof(rx_packets[id]), DEVICE_WRITES, 0
        };
        publish(&rx, id);
    }
    arch_barrier();
    REG(STATUS) |= DRIVER_OK;
    notify(RX_QUEUE);
    counters.ready = true;
    return true;
}

bool netdev_present(void)
{
    return counters.present;
}

bool netdev_mac(uint8_t mac[6])
{
    if (!counters.ready)
        return false;
    memcpy(mac, counters.mac, sizeof(counters.mac));
    return true;
}

static int device_error(void)
{
    return counters.present ? SOLIN_NET_IO : SOLIN_NET_NO_DEVICE;
}

static int reap_tx(void)
{
    if (REG(STATUS) & DEVICE_NEEDS_RESET) {
        ++counters.tx_errors;
        fail();
        return SOLIN_NET_IO;
    }
    while (tx.used.index != tx.consumed) {
        arch_barrier();
        unsigned slot = tx.consumed++ % QUEUE_SIZE;
        unsigned id = tx.used.ring[slot].id;
        if (id >= QUEUE_SIZE || !(tx_busy & (1u << id))) {
            ++counters.tx_errors;
            fail();
            return SOLIN_NET_IO;
        }
        tx_busy &= ~(1u << id);
        ++counters.tx_packets;
        counters.tx_bytes += tx.desc[id].bytes - VIRTIO_HEADER;
    }
    return 0;
}

void netdev_stats(struct solin_netdev_stats *stats)
{
    if (counters.ready)
        reap_tx();
    *stats = counters;
}

int netdev_send(const void *frame, unsigned bytes)
{
    if (!counters.ready)
        return device_error();
    if (bytes < SOLIN_ETH_HEADER)
        return SOLIN_NET_INVALID;
    if (bytes > SOLIN_ETH_FRAME_MAX)
        return SOLIN_NET_TOO_BIG;
    int status = reap_tx();
    if (status < 0)
        return status;
    if (tx_busy == UINT32_MAX)
        return SOLIN_NET_AGAIN;

    unsigned id = 0;
    while (tx_busy & (1u << id))
        ++id;
    struct packet *packet = &tx_packets[id];
    unsigned wire_bytes = bytes < MIN_WIRE_FRAME ? MIN_WIRE_FRAME : bytes;
    memcpy(packet->frame, frame, bytes);
    memset(packet->frame + bytes, 0, wire_bytes - bytes);
    tx.desc[id] = (struct descriptor){
        (uintptr_t)packet, VIRTIO_HEADER + wire_bytes, 0, 0
    };
    tx_busy |= 1u << id;
    publish(&tx, id);
    notify(TX_QUEUE);
    return (int)bytes;
}

static bool is_hello(const uint8_t *frame, unsigned bytes)
{
    if (bytes < SOLIN_ETH_HEADER + SOLIN_ETHER_HELLO_SIZE ||
        frame[12] != HELLO_ETHERTYPE >> 8 ||
        frame[13] != (HELLO_ETHERTYPE & 0xff))
        return false;
    const char message[] = SOLIN_ETHER_HELLO;
    for (unsigned i = 0; i < SOLIN_ETHER_HELLO_SIZE; ++i)
        if (frame[SOLIN_ETH_HEADER + i] != (uint8_t)message[i])
            return false;
    return true;
}

void netdev_poll(void)
{
    if (!counters.ready || reap_tx() < 0)
        return;
    unsigned processed = 0;
    while (processed < QUEUE_SIZE && rx.used.index != rx.consumed) {
        arch_barrier();
        unsigned slot = rx.consumed++ % QUEUE_SIZE;
        unsigned id = rx.used.ring[slot].id;
        unsigned length = rx.used.ring[slot].bytes;
        if (id >= QUEUE_SIZE) {
            ++counters.rx_dropped;
            fail();
            return;
        }
        ++processed;
        const uint8_t *frame = rx_packets[id].frame;
        if (length < VIRTIO_HEADER + SOLIN_ETH_HEADER ||
            length > sizeof(rx_packets[id])) {
            ++counters.rx_dropped;
        } else {
            unsigned bytes = length - VIRTIO_HEADER;
            ++counters.rx_packets;
            counters.rx_bytes += bytes;
            if (is_hello(frame, bytes)) {
                if (pending_hello < HELLO_BACKLOG)
                    ++pending_hello;
                else
                    ++counters.rx_dropped;
            } else if (!ipv4_receive(frame, bytes)) {
                ++counters.rx_dropped;
            }
        }
        if (!counters.ready)
            return;
        publish(&rx, id);
    }
    if (processed)
        notify(RX_QUEUE);
    REG(INT_ACK) = REG(INT_STATUS) & 3;
}

int ether_hello_send(void)
{
    uint8_t frame[SOLIN_ETH_HEADER + SOLIN_ETHER_HELLO_SIZE];
    if (!netdev_mac(frame + 6))
        return device_error();
    memset(frame, 0xff, 6);
    frame[12] = HELLO_ETHERTYPE >> 8;
    frame[13] = HELLO_ETHERTYPE & 0xff;
    memcpy(frame + SOLIN_ETH_HEADER, SOLIN_ETHER_HELLO, SOLIN_ETHER_HELLO_SIZE);
    int sent = netdev_send(frame, sizeof(frame));
    return sent < 0 ? sent : (int)SOLIN_ETHER_HELLO_SIZE;
}

int ether_hello_receive(char *message, unsigned capacity)
{
    if (capacity < SOLIN_ETHER_HELLO_SIZE)
        return SOLIN_NET_TOO_BIG;
    netdev_poll();
    if (!pending_hello)
        return counters.ready ? 0 : device_error();
    --pending_hello;
    memcpy(message, SOLIN_ETHER_HELLO, SOLIN_ETHER_HELLO_SIZE);
    return SOLIN_ETHER_HELLO_SIZE;
}
