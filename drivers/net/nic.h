/*
 * drivers/net/nic.h - The network card, whichever driver has it: an Intel
 * e1000/e1000e (e1000.h) or a virtio-net card (virtio_net.h). The first
 * card whose driver registers it is the one used.
 */
#ifndef AUREON_DRIVERS_NET_NIC_H
#define AUREON_DRIVERS_NET_NIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NIC_FRAME_MAX 1514

/* What a driver does for its card. Frames are whole Ethernet frames without
 * the CRC. Calls from different threads take turns (kernel/net/net.c). */
struct nic {
    const char *driver;
    uint8_t mac[6];
    bool (*link_up)(void);
    bool (*send)(const void *frame, size_t size);
    size_t (*receive)(void *buffer);
    void (*counters)(uint64_t *sent, uint64_t *received, uint64_t *errors);
    bool (*enable_interrupts)(uint8_t apic_id, uint8_t vector);
    void (*interrupt_ack)(void); /* NULL: nothing to do */
};

/* For drivers, once the card runs; logged as `description`. `nic` is kept. */
void nic_register(const struct nic *nic, const char *description);

/* "e1000" or "virtio-net"; "" without a card. */
const char *nic_driver(void);

/* Interrupts for received frames (MSI `vector` to local APIC `apic_id`),
 * if the card and its driver can; nic_interrupt_ack() in the handler. */
bool nic_enable_interrupts(uint8_t apic_id, uint8_t vector);
void nic_interrupt_ack(void);

/* Whether there is a card; its MAC address if so. */
bool nic_present(uint8_t mac[6]);
bool nic_link_up(void);
bool nic_send(const void *frame, size_t size); /* false: no room, no card */
size_t nic_receive(void *buffer);              /* NIC_FRAME_MAX bytes; 0 if none */
void nic_counters(uint64_t *sent, uint64_t *received, uint64_t *errors);

#endif /* AUREON_DRIVERS_NET_NIC_H */
