/*
 * drivers/net/virtio_net.c - virtio network cards, legacy interface. See
 * virtio_net.h.
 *
 * Two virtqueues: 0 receives, 1 transmits. Each takes the size the device
 * says (QEMU: 256) in the legacy layout, in contiguous pages: descriptors,
 * then the available ring, then (from the next page) the used ring. Only
 * BUFFERS descriptors of each are used, each with its own 2 KiB buffer
 * holding the 10-byte virtio header and then the frame.
 */
#include "drivers/net/virtio_net.h"

#include "arch/x86_64/io.h"
#include "drivers/pci/pci.h"
#include "kernel/console.h"
#include "lib/string.h"
#include "mm/pmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Legacy registers, as offsets from the I/O BAR. */
#define REG_DEVICE_FEATURES 0x00
#define REG_GUEST_FEATURES  0x04
#define REG_QUEUE_ADDRESS   0x08 /* page frame number */
#define REG_QUEUE_SIZE      0x0c
#define REG_QUEUE_SELECT    0x0e
#define REG_QUEUE_NOTIFY    0x10
#define REG_STATUS          0x12
#define REG_MAC             0x14 /* the device's configuration, without MSI-X */
#define REG_NET_STATUS      0x1a
/* With MSI-X on, two registers stand at 0x14 and the device's configuration
 * moves up by their 4 bytes. */
#define REG_CONFIG_VECTOR 0x14
#define REG_QUEUE_VECTOR  0x16
#define MSIX_CONFIG_MOVE  4
#define NO_VECTOR         0xffff

#define STATUS_ACKNOWLEDGE 1
#define STATUS_DRIVER      2
#define STATUS_DRIVER_OK   4
#define STATUS_FAILED      128

#define FEATURE_MAC    (1u << 5)
#define FEATURE_STATUS (1u << 16)

#define DESC_WRITE  2 /* the device writes this buffer */
#define HEADER_SIZE 10
#define BUFFERS     32
#define BUFFER_SIZE 2048

#define RX 0
#define TX 1

struct desc {
    uint64_t address;
    uint32_t length;
    uint16_t flags;
    uint16_t next;
};

struct used_elem {
    uint32_t id;
    uint32_t length;
};

struct queue {
    uint16_t size;
    volatile struct desc *desc;
    volatile uint16_t *avail; /* flags, idx, ring[size] */
    volatile uint16_t *used;  /* flags, idx, then used_elem[size] */
    uint16_t last_used;
    uint8_t *buffers[BUFFERS];
    uint64_t buffer_phys[BUFFERS];
};

static uint16_t io;
static bool running;
static bool have_status;
static const struct pci_function *device;
static uint16_t config_move; /* MSIX_CONFIG_MOVE once MSI-X is on */
static uint8_t mac_address[6];
static struct queue queues[2];
static unsigned int tx_next, tx_in_flight;
static uint64_t frames_sent, frames_received, frames_bad;

static void barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static uint64_t align_page(uint64_t n)
{
    return (n + PMM_PAGE_SIZE - 1) & ~(uint64_t)(PMM_PAGE_SIZE - 1);
}

static volatile struct used_elem *used_ring(struct queue *q)
{
    return (volatile struct used_elem *)(volatile void *)(q->used + 2);
}

/* Set up queue `index`: its rings, and BUFFERS buffers. */
static bool setup_queue(unsigned int index)
{
    struct queue *q = &queues[index];
    outw((uint16_t)(io + REG_QUEUE_SELECT), (uint16_t)index);
    q->size = inw((uint16_t)(io + REG_QUEUE_SIZE));
    if (q->size < BUFFERS) {
        return false;
    }
    const uint64_t avail_end = 16u * q->size + 6u + 2u * q->size;
    const uint64_t bytes = align_page(avail_end) + align_page(6u + 8u * q->size);
    const uint64_t pages = bytes / PMM_PAGE_SIZE;
    const uint64_t phys = pmm_alloc_pages(pages);
    if (phys == PMM_NO_PAGE) {
        return false;
    }
    uint8_t *base = pmm_physical_to_virtual(phys);
    for (uint64_t i = 0; i < bytes; i++) {
        base[i] = 0;
    }
    q->desc = (volatile struct desc *)(volatile void *)base;
    q->avail = (volatile uint16_t *)(volatile void *)(base + 16u * q->size);
    q->used = (volatile uint16_t *)(volatile void *)(base + align_page(avail_end));
    for (unsigned int i = 0; i < BUFFERS; i += 2) {
        const uint64_t page = pmm_alloc_page();
        if (page == PMM_NO_PAGE) {
            return false;
        }
        for (unsigned int k = 0; k < 2; k++) {
            q->buffer_phys[i + k] = page + k * BUFFER_SIZE;
            q->buffers[i + k] = (uint8_t *)pmm_physical_to_virtual(page) + k * BUFFER_SIZE;
        }
    }
    for (unsigned int i = 0; i < BUFFERS; i++) {
        q->desc[i].address = q->buffer_phys[i];
        q->desc[i].length = BUFFER_SIZE;
        q->desc[i].flags = index == RX ? DESC_WRITE : 0;
        q->desc[i].next = 0;
    }
    outl((uint16_t)(io + REG_QUEUE_ADDRESS), (uint32_t)(phys / PMM_PAGE_SIZE));
    return true;
}

static const struct pci_function *find_card(void)
{
    for (size_t i = 0; i < pci_function_count(); i++) {
        const struct pci_function *f = pci_function_at(i);
        /* 0x1000: the transitional network device, with the legacy
         * interface. */
        if (f->vendor_id == 0x1af4 && f->device_id == 0x1000) {
            return f;
        }
    }
    return NULL;
}

static void fail(const char *why)
{
    outb((uint16_t)(io + REG_STATUS), STATUS_FAILED);
    console_write("[net] virtio-net: ");
    console_write(why);
    console_putc('\n');
}

bool virtio_net_init(void)
{
    const struct pci_function *card = find_card();
    if (card == NULL) {
        return false;
    }
    const uint32_t bar = pci_read32(card, PCI_REG_BAR(0));
    if ((bar & 1) == 0) {
        console_write("[net] virtio-net: BAR0 is not an I/O BAR\n");
        return false;
    }
    device = card;
    io = (uint16_t)(bar & ~3u);
    pci_write32(card, PCI_REG_COMMAND,
                (pci_read32(card, PCI_REG_COMMAND) & 0xffffu) | PCI_COMMAND_IO |
                    PCI_COMMAND_BUS_MASTER | PCI_COMMAND_NO_INTERRUPTS);

    outb((uint16_t)(io + REG_STATUS), 0); /* reset */
    outb((uint16_t)(io + REG_STATUS), STATUS_ACKNOWLEDGE);
    outb((uint16_t)(io + REG_STATUS), STATUS_ACKNOWLEDGE | STATUS_DRIVER);
    const uint32_t offered = inl((uint16_t)(io + REG_DEVICE_FEATURES));
    const uint32_t wanted = offered & (FEATURE_MAC | FEATURE_STATUS);
    outl((uint16_t)(io + REG_GUEST_FEATURES), wanted);
    if ((wanted & FEATURE_MAC) == 0) {
        fail("the device has no MAC address");
        return false;
    }
    have_status = (wanted & FEATURE_STATUS) != 0;
    for (unsigned int i = 0; i < 6; i++) {
        mac_address[i] = inb((uint16_t)(io + REG_MAC + i));
    }
    if (!setup_queue(RX) || !setup_queue(TX)) {
        fail("cannot set up its queues");
        return false;
    }
    /* Every receive buffer to the device. */
    struct queue *rx = &queues[RX];
    for (unsigned int i = 0; i < BUFFERS; i++) {
        rx->avail[2 + i] = (uint16_t)i;
    }
    barrier();
    rx->avail[1] = BUFFERS;
    outb((uint16_t)(io + REG_STATUS), STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_DRIVER_OK);
    barrier();
    outw((uint16_t)(io + REG_QUEUE_NOTIFY), RX);
    running = true;

    static const char hex[] = "0123456789abcdef";
    char text[18];
    for (int i = 0; i < 6; i++) {
        text[3 * i] = hex[mac_address[i] >> 4];
        text[3 * i + 1] = hex[mac_address[i] & 15];
        text[3 * i + 2] = i < 5 ? ':' : '\0';
    }
    char description[PCI_DESCRIPTION_SIZE];
    pci_describe(card, description, sizeof description);
    console_write("[net] ");
    console_write(description);
    console_write(" (virtio-net), MAC ");
    console_write(text);
    console_write(virtio_net_link_up() ? ", link up\n" : ", link down\n");
    return true;
}

bool virtio_net_present(uint8_t mac[6])
{
    if (running) {
        for (int i = 0; i < 6; i++) {
            mac[i] = mac_address[i];
        }
    }
    return running;
}

bool virtio_net_link_up(void)
{
    if (!running) {
        return false;
    }
    return !have_status || (inw((uint16_t)(io + REG_NET_STATUS + config_move)) & 1) != 0;
}

/* Queue `index`'s events by MSI-X entry `entry`, or none for NO_VECTOR. */
static bool set_queue_vector(uint16_t index, uint16_t entry)
{
    outw((uint16_t)(io + REG_QUEUE_SELECT), index);
    outw((uint16_t)(io + REG_QUEUE_VECTOR), entry);
    return inw((uint16_t)(io + REG_QUEUE_VECTOR)) == entry;
}

bool virtio_net_enable_interrupts(uint8_t apic_id, uint8_t vector)
{
    if (!running || !pci_enable_msix(device, apic_id, vector)) {
        return false;
    }
    config_move = MSIX_CONFIG_MOVE;
    outw((uint16_t)(io + REG_CONFIG_VECTOR), NO_VECTOR);
    /* Sent buffers are taken back at the next send: no interrupt for them. */
    set_queue_vector(TX, NO_VECTOR);
    return set_queue_vector(RX, 0);
}

bool virtio_net_send(const void *frame, size_t size)
{
    if (!running || size == 0 || size > VIRTIO_NET_FRAME_MAX) {
        return false;
    }
    struct queue *tx = &queues[TX];
    /* Take back the buffers the device has finished with. */
    while (tx->last_used != tx->used[1]) {
        tx->last_used++;
        tx_in_flight--;
    }
    if (tx_in_flight == BUFFERS) {
        return false;
    }
    const unsigned int d = tx_next;
    tx_next = (tx_next + 1) % BUFFERS;
    uint8_t *buffer = tx->buffers[d];
    memset(buffer, 0, HEADER_SIZE); /* no checksum offload, no segmentation */
    memcpy(buffer + HEADER_SIZE, frame, size);
    tx->desc[d].length = (uint32_t)(HEADER_SIZE + size);
    const uint16_t index = tx->avail[1];
    tx->avail[2 + index % tx->size] = (uint16_t)d;
    barrier();
    tx->avail[1] = (uint16_t)(index + 1);
    tx_in_flight++;
    barrier();
    outw((uint16_t)(io + REG_QUEUE_NOTIFY), TX);
    frames_sent++;
    return true;
}

size_t virtio_net_receive(void *buffer)
{
    if (!running) {
        return 0;
    }
    struct queue *rx = &queues[RX];
    for (;;) {
        if (rx->last_used == rx->used[1]) {
            return 0;
        }
        barrier();
        const volatile struct used_elem *e = &used_ring(rx)[rx->last_used % rx->size];
        const uint32_t id = e->id;
        const uint32_t length = e->length;
        rx->last_used++;
        size_t size = 0;
        const bool good =
            id < BUFFERS && length > HEADER_SIZE && length - HEADER_SIZE <= VIRTIO_NET_FRAME_MAX;
        if (good) {
            size = length - HEADER_SIZE;
            memcpy(buffer, rx->buffers[id] + HEADER_SIZE, size);
        }
        if (id < BUFFERS) { /* the buffer back to the device */
            const uint16_t index = rx->avail[1];
            rx->avail[2 + index % rx->size] = (uint16_t)id;
            barrier();
            rx->avail[1] = (uint16_t)(index + 1);
            barrier();
            outw((uint16_t)(io + REG_QUEUE_NOTIFY), RX);
        }
        if (good) {
            frames_received++;
            return size;
        }
        frames_bad++;
    }
}

void virtio_net_counters(uint64_t *sent, uint64_t *received, uint64_t *errors)
{
    *sent = frames_sent;
    *received = frames_received;
    *errors = frames_bad;
}
