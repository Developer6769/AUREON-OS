/*
 * drivers/net/nic.h - The network card, whichever driver has it: an Intel
 * e1000/e1000e (e1000.h) or a virtio-net card (virtio_net.h).
 */
#ifndef AUREON_DRIVERS_NET_NIC_H
#define AUREON_DRIVERS_NET_NIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NIC_FRAME_MAX 1514

/* Find and start a card: the first supported one. */
bool nic_init(void);

/* "e1000" or "virtio-net"; "" without a card. */
const char *nic_driver(void);

/* Interrupts for received frames (MSI `vector` to local APIC `apic_id`),
 * if the card and its driver can; nic_interrupt_ack() in the handler. */
bool nic_enable_interrupts(uint8_t apic_id, uint8_t vector);
void nic_interrupt_ack(void);

bool nic_present(uint8_t mac[6]);
bool nic_link_up(void);
bool nic_send(const void *frame, size_t size);
size_t nic_receive(void *buffer); /* NIC_FRAME_MAX bytes; 0 if none */
void nic_counters(uint64_t *sent, uint64_t *received, uint64_t *errors);

#endif /* AUREON_DRIVERS_NET_NIC_H */
