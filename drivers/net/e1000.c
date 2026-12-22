/*
 * drivers/net/e1000.c - Intel 8257x Ethernet, polled. See e1000.h.
 *
 * Each ring of 32 legacy descriptors fills part of one physical page; each
 * descriptor has its own 2 KiB buffer, two to a page. Interrupts stay
 * masked: the network stack polls.
 */
#include "drivers/net/e1000.h"

#include "drivers/pci/pci.h"
#include "drivers/timer/pit.h"
#include "kernel/console.h"
#include "lib/format.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Registers, as byte offsets into BAR0. */
#define REG_CTRL   0x0000
#define REG_STATUS 0x0008
#define REG_EERD   0x0014
#define REG_ICR    0x00c0 /* interrupt causes; reading clears them */
#define REG_IMS    0x00d0 /* interrupt mask set */
#define REG_IMC    0x00d8
/* Interrupt causes: link change, receive timer, ring running low, overrun. */
#define ICR_LSC    (1u << 2)
#define ICR_RXDMT0 (1u << 4)
#define ICR_RXO    (1u << 6)
#define ICR_RXT0   (1u << 7)
#define REG_RCTL   0x0100
#define REG_TCTL   0x0400
#define REG_TIPG   0x0410
#define REG_RDBAL  0x2800
#define REG_RDBAH  0x2804
#define REG_RDLEN  0x2808
#define REG_RDH    0x2810
#define REG_RDT    0x2818
#define REG_TDBAL  0x3800
#define REG_TDBAH  0x3804
#define REG_TDLEN  0x3808
#define REG_TDH    0x3810
#define REG_TDT    0x3818
#define REG_MTA    0x5200
#define REG_RAL0   0x5400
#define REG_RAH0   0x5404
#define MMIO_PAGES 6 /* registers up to 0x5fff */

#define CTRL_ASDE  (1u << 5)
#define CTRL_SLU   (1u << 6)
#define CTRL_RST   (1u << 26)
#define STATUS_LU  (1u << 1)
#define RCTL_EN    (1u << 1)
#define RCTL_BAM   (1u << 15)
#define RCTL_SECRC (1u << 26)
#define TCTL_EN    (1u << 1)
#define TCTL_PSP   (1u << 3)
#define TCTL_CT    (0x0fu << 4)
#define TCTL_COLD  (0x3fu << 12)
#define RAH_VALID  (1u << 31)

#define DESC_COUNT  32
#define BUFFER_SIZE 2048
#define TX_CMD_EOP  (1u << 0)
#define TX_CMD_IFCS (1u << 1)
#define TX_CMD_RS   (1u << 3)
#define DESC_DD     (1u << 0)
#define RX_EOP      (1u << 1)

struct rx_desc {
    uint64_t address;
    uint16_t length;
    uint16_t checksum;
    uint8_t status;
    uint8_t errors;
    uint16_t special;
};

struct tx_desc {
    uint64_t address;
    uint16_t length;
    uint8_t cso;
    uint8_t command;
    uint8_t status;
    uint8_t css;
    uint16_t special;
};

_Static_assert(sizeof(struct rx_desc) == 16, "rx descriptor size");
_Static_assert(sizeof(struct tx_desc) == 16, "tx descriptor size");

static volatile uint8_t *regs;
static bool running;
static const struct pci_function *card_function;
static uint8_t mac_address[6];
static volatile struct rx_desc *rx_ring;
static volatile struct tx_desc *tx_ring;
static uint8_t *rx_buffers[DESC_COUNT];
static uint8_t *tx_buffers[DESC_COUNT];
static unsigned int rx_next, tx_next;
static uint64_t frames_sent, frames_received, frames_bad;

static uint32_t read_reg(uint32_t offset)
{
    return *(volatile uint32_t *)(volatile void *)(regs + offset);
}

static void write_reg(uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(volatile void *)(regs + offset) = value;
}

/* Wait about `ms` milliseconds (at least one timer tick). */
static void delay(uint64_t ms)
{
    const uint64_t until = pit_ticks() + ms / 10 + 1;
    while (pit_ticks() < until) {
        __asm__ volatile("pause");
    }
}

/* One word of the EEPROM, through EERD (82574 layout: address at bit 2,
 * done at bit 1). */
static bool eeprom_word(unsigned int address, uint16_t *word)
{
    write_reg(REG_EERD, (address << 2) | 1u);
    for (int i = 0; i < 100000; i++) {
        const uint32_t value = read_reg(REG_EERD);
        if ((value & 2u) != 0) {
            *word = (uint16_t)(value >> 16);
            return true;
        }
    }
    return false;
}

static bool read_mac(void)
{
    const uint32_t high = read_reg(REG_RAH0);
    if ((high & RAH_VALID) != 0) {
        const uint32_t low = read_reg(REG_RAL0);
        for (int i = 0; i < 4; i++) {
            mac_address[i] = (uint8_t)(low >> (8 * i));
        }
        mac_address[4] = (uint8_t)high;
        mac_address[5] = (uint8_t)(high >> 8);
        return true;
    }
    for (unsigned int i = 0; i < 3; i++) {
        uint16_t word;
        if (!eeprom_word(i, &word)) {
            return false;
        }
        mac_address[2 * i] = (uint8_t)word;
        mac_address[2 * i + 1] = (uint8_t)(word >> 8);
    }
    write_reg(REG_RAL0, (uint32_t)mac_address[0] | (uint32_t)mac_address[1] << 8 |
                            (uint32_t)mac_address[2] << 16 | (uint32_t)mac_address[3] << 24);
    write_reg(REG_RAH0, (uint32_t)mac_address[4] | (uint32_t)mac_address[5] << 8 | RAH_VALID);
    return true;
}

/* A ring page and its buffers, two to a page. */
static bool alloc_ring(void **ring, uint64_t *ring_phys, uint8_t *buffers[DESC_COUNT],
                       uint64_t buffer_phys[DESC_COUNT])
{
    *ring_phys = pmm_alloc_page();
    if (*ring_phys == PMM_NO_PAGE) {
        return false;
    }
    *ring = pmm_physical_to_virtual(*ring_phys);
    uint8_t *bytes = *ring;
    for (size_t i = 0; i < PMM_PAGE_SIZE; i++) {
        bytes[i] = 0;
    }
    for (unsigned int i = 0; i < DESC_COUNT; i += 2) {
        const uint64_t page = pmm_alloc_page();
        if (page == PMM_NO_PAGE) {
            return false;
        }
        for (unsigned int k = 0; k < 2; k++) {
            buffer_phys[i + k] = page + k * BUFFER_SIZE;
            buffers[i + k] = (uint8_t *)pmm_physical_to_virtual(page) + k * BUFFER_SIZE;
        }
    }
    return true;
}

static const struct pci_function *find_card(void)
{
    static const uint16_t devices[] = {
        0x100e, /* 82540EM, QEMU's -device e1000 */
        0x100f, /* 82545EM */
        0x10d3, /* 82574L, QEMU's -device e1000e and the q35 default */
    };
    for (size_t i = 0; i < pci_function_count(); i++) {
        const struct pci_function *f = pci_function_at(i);
        for (size_t k = 0; k < sizeof devices / sizeof devices[0]; k++) {
            if (f->vendor_id == 0x8086 && f->device_id == devices[k]) {
                return f;
            }
        }
    }
    return NULL;
}

bool e1000_init(void)
{
    const struct pci_function *card = find_card();
    if (card == NULL) {
        return false; /* nic_init() says so if no driver has a card */
    }
    card_function = card;
    const uint32_t bar = pci_read32(card, PCI_REG_BAR(0));
    if ((bar & 1) != 0 || (bar & ~0xfu) == 0) {
        console_write("[net] BAR0 is not a memory BAR\n");
        return false;
    }
    pci_write32(card, PCI_REG_COMMAND,
                (pci_read32(card, PCI_REG_COMMAND) & 0xffffu) | PCI_COMMAND_MEMORY |
                    PCI_COMMAND_BUS_MASTER | PCI_COMMAND_NO_INTERRUPTS);
    regs = (volatile uint8_t *)(uintptr_t)vmm_map_mmio(bar & ~0xfffu, MMIO_PAGES);

    /* Reset, then mask every interrupt. */
    write_reg(REG_IMC, 0xffffffffu);
    write_reg(REG_CTRL, read_reg(REG_CTRL) | CTRL_RST);
    delay(20);
    for (int i = 0; i < 1000 && (read_reg(REG_CTRL) & CTRL_RST) != 0; i++) {
        delay(1);
    }
    write_reg(REG_IMC, 0xffffffffu);
    write_reg(REG_CTRL, (read_reg(REG_CTRL) | CTRL_SLU | CTRL_ASDE) & ~CTRL_RST);
    if (!read_mac()) {
        console_write("[net] cannot read the MAC address\n");
        return false;
    }
    for (uint32_t i = 0; i < 128; i++) {
        write_reg(REG_MTA + 4 * i, 0);
    }

    void *ring;
    uint64_t ring_phys;
    uint64_t buffer_phys[DESC_COUNT];
    if (!alloc_ring(&ring, &ring_phys, rx_buffers, buffer_phys)) {
        console_write("[net] out of memory\n");
        return false;
    }
    rx_ring = ring;
    for (unsigned int i = 0; i < DESC_COUNT; i++) {
        rx_ring[i].address = buffer_phys[i];
        rx_ring[i].status = 0;
    }
    write_reg(REG_RDBAL, (uint32_t)ring_phys);
    write_reg(REG_RDBAH, (uint32_t)(ring_phys >> 32));
    write_reg(REG_RDLEN, DESC_COUNT * sizeof(struct rx_desc));
    write_reg(REG_RDH, 0);
    write_reg(REG_RDT, DESC_COUNT - 1);
    rx_next = 0;
    write_reg(REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC); /* 2 KiB buffers */

    if (!alloc_ring(&ring, &ring_phys, tx_buffers, buffer_phys)) {
        console_write("[net] out of memory\n");
        return false;
    }
    tx_ring = ring;
    for (unsigned int i = 0; i < DESC_COUNT; i++) {
        tx_ring[i].address = buffer_phys[i];
        tx_ring[i].status = DESC_DD; /* free */
    }
    write_reg(REG_TDBAL, (uint32_t)ring_phys);
    write_reg(REG_TDBAH, (uint32_t)(ring_phys >> 32));
    write_reg(REG_TDLEN, DESC_COUNT * sizeof(struct tx_desc));
    write_reg(REG_TDH, 0);
    write_reg(REG_TDT, 0);
    tx_next = 0;
    write_reg(REG_TIPG, 0x0060200a);
    write_reg(REG_TCTL, TCTL_EN | TCTL_PSP | TCTL_CT | TCTL_COLD);
    running = true;

    /* Give the link a moment to come up. */
    for (int i = 0; i < 50 && !e1000_link_up(); i++) {
        delay(10);
    }
    char text[24];
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 6; i++) {
        text[3 * i] = hex[mac_address[i] >> 4];
        text[3 * i + 1] = hex[mac_address[i] & 15];
        text[3 * i + 2] = i < 5 ? ':' : '\0';
    }
    char description[PCI_DESCRIPTION_SIZE];
    pci_describe(card, description, sizeof description);
    console_write("[net] ");
    console_write(description);
    console_write(", MAC ");
    console_write(text);
    console_write(e1000_link_up() ? ", link up\n" : ", link down\n");
    return true;
}

bool e1000_enable_interrupts(uint8_t apic_id, uint8_t vector)
{
    if (!running || !pci_enable_msi(card_function, apic_id, vector)) {
        return false; /* the 82540EM has no MSI */
    }
    (void)read_reg(REG_ICR);
    write_reg(REG_IMS, ICR_LSC | ICR_RXDMT0 | ICR_RXO | ICR_RXT0);
    return true;
}

void e1000_interrupt_ack(void)
{
    (void)read_reg(REG_ICR);
}

bool e1000_present(uint8_t mac[6])
{
    if (running) {
        for (int i = 0; i < 6; i++) {
            mac[i] = mac_address[i];
        }
    }
    return running;
}

bool e1000_link_up(void)
{
    return running && (read_reg(REG_STATUS) & STATUS_LU) != 0;
}

bool e1000_send(const void *frame, size_t size)
{
    if (!running || size == 0 || size > E1000_FRAME_MAX) {
        return false;
    }
    volatile struct tx_desc *d = &tx_ring[tx_next];
    if ((d->status & DESC_DD) == 0) {
        return false; /* the card has not sent the frame here yet */
    }
    memcpy(tx_buffers[tx_next], frame, size);
    if (size < 60) {
        /* The minimum frame: padded with zeros, not with what an earlier
         * frame left in the buffer. */
        memset(tx_buffers[tx_next] + size, 0, 60 - size);
    }
    d->length = (uint16_t)(size < 60 ? 60 : size);
    for (size_t i = size; i < 60; i++) {
        tx_buffers[tx_next][i] = 0;
    }
    d->command = TX_CMD_EOP | TX_CMD_IFCS | TX_CMD_RS;
    d->status = 0;
    tx_next = (tx_next + 1) % DESC_COUNT;
    __asm__ volatile("" ::: "memory");
    write_reg(REG_TDT, tx_next);
    frames_sent++;
    return true;
}

size_t e1000_receive(void *buffer)
{
    if (!running) {
        return 0;
    }
    for (;;) {
        volatile struct rx_desc *d = &rx_ring[rx_next];
        if ((d->status & DESC_DD) == 0) {
            return 0;
        }
        __asm__ volatile("" ::: "memory");
        size_t size = d->length;
        const bool good =
            (d->status & RX_EOP) != 0 && d->errors == 0 && size > 0 && size <= E1000_FRAME_MAX;
        if (good) {
            memcpy(buffer, rx_buffers[rx_next], size);
        }
        d->status = 0;
        const unsigned int done = rx_next;
        rx_next = (rx_next + 1) % DESC_COUNT;
        write_reg(REG_RDT, done); /* hand the descriptor back */
        if (good) {
            frames_received++;
            return size;
        }
        frames_bad++;
    }
}

void e1000_counters(uint64_t *sent, uint64_t *received, uint64_t *errors)
{
    *sent = frames_sent;
    *received = frames_received;
    *errors = frames_bad;
}
