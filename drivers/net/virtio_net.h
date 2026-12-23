/*
 * drivers/net/virtio_net.h - virtio network cards (QEMU's -device
 * virtio-net-pci, also used by many cloud machines), through the legacy
 * virtio interface on I/O ports. Polled, like the e1000 driver.
 */
#ifndef AUREON_DRIVERS_NET_VIRTIO_NET_H
#define AUREON_DRIVERS_NET_VIRTIO_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VIRTIO_NET_FRAME_MAX 1514

/* Find and start the card. False (with a log line) if it cannot be used;
 * quietly false if there is none. */
bool virtio_net_init(void);
bool virtio_net_present(uint8_t mac[6]);
bool virtio_net_link_up(void);

/* Received frames raise `vector` on local APIC `apic_id`, by MSI-X. False
 * without it: the card has to be polled. */
bool virtio_net_enable_interrupts(uint8_t apic_id, uint8_t vector);

/* Send one Ethernet frame (without its CRC). */
bool virtio_net_send(const void *frame, size_t size);

/* A received frame's size, copied into `buffer` (VIRTIO_NET_FRAME_MAX
 * bytes); 0 if none is waiting. */
size_t virtio_net_receive(void *buffer);

void virtio_net_counters(uint64_t *sent, uint64_t *received, uint64_t *errors);

#endif /* AUREON_DRIVERS_NET_VIRTIO_NET_H */
