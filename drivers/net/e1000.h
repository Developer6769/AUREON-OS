/*
 * drivers/net/e1000.h - Intel 8257x gigabit Ethernet (e1000 and e1000e,
 * such as QEMU's q35 default, the 82574L), polled, with legacy descriptors.
 *
 * Frames are whole Ethernet frames without the CRC, at most
 * E1000_FRAME_MAX bytes. Calls from different threads must take turns
 * (kernel/net.c does).
 */
#ifndef AUREON_DRIVERS_NET_E1000_H
#define AUREON_DRIVERS_NET_E1000_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define E1000_FRAME_MAX 1514

/* Find, reset and start the first supported card, logging what it finds. */
bool e1000_init(void);

/* Whether a card is running; its MAC address if so. */
/* Signal received frames and link changes with MSI `vector` to local APIC
 * `apic_id`; false if the card cannot (then it is only polled). */
bool e1000_enable_interrupts(uint8_t apic_id, uint8_t vector);

/* In the interrupt handler: read (and so clear) the causes. */
void e1000_interrupt_ack(void);

bool e1000_present(uint8_t mac[6]);

bool e1000_link_up(void);

/* Queue a frame to send; false if the card has no room (or is missing). */
bool e1000_send(const void *frame, size_t size);

/* Copy the next received frame into `buffer` (E1000_FRAME_MAX bytes);
 * its size, or 0 if none has arrived. */
size_t e1000_receive(void *buffer);

/* Frames sent and received, and received frames dropped for errors. */
void e1000_counters(uint64_t *sent, uint64_t *received, uint64_t *errors);

#endif /* AUREON_DRIVERS_NET_E1000_H */
