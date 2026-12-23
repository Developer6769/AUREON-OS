/*
 * drivers/net/nic.c - The network card, whichever driver has it.
 */
#include "drivers/net/nic.h"

#include "drivers/net/e1000.h"
#include "drivers/net/virtio_net.h"
#include "kernel/console.h"

enum driver { NONE, E1000, VIRTIO };
static enum driver driver;

bool nic_init(void)
{
    if (e1000_init()) {
        driver = E1000;
    } else if (virtio_net_init()) {
        driver = VIRTIO;
    } else {
        console_write("[net] no supported network card\n");
        return false;
    }
    return true;
}

const char *nic_driver(void)
{
    return driver == E1000 ? "e1000" : driver == VIRTIO ? "virtio-net" : "";
}

bool nic_enable_interrupts(uint8_t apic_id, uint8_t vector)
{
    return driver == E1000    ? e1000_enable_interrupts(apic_id, vector)
           : driver == VIRTIO ? virtio_net_enable_interrupts(apic_id, vector)
                              : false;
}

void nic_interrupt_ack(void)
{
    if (driver == E1000) {
        e1000_interrupt_ack();
    }
}

bool nic_present(uint8_t mac[6])
{
    return driver == E1000    ? e1000_present(mac)
           : driver == VIRTIO ? virtio_net_present(mac)
                              : false;
}

bool nic_link_up(void)
{
    return driver == E1000 ? e1000_link_up() : driver == VIRTIO ? virtio_net_link_up() : false;
}

bool nic_send(const void *frame, size_t size)
{
    return driver == E1000    ? e1000_send(frame, size)
           : driver == VIRTIO ? virtio_net_send(frame, size)
                              : false;
}

size_t nic_receive(void *buffer)
{
    return driver == E1000    ? e1000_receive(buffer)
           : driver == VIRTIO ? virtio_net_receive(buffer)
                              : 0;
}

void nic_counters(uint64_t *sent, uint64_t *received, uint64_t *errors)
{
    *sent = *received = *errors = 0;
    if (driver == E1000) {
        e1000_counters(sent, received, errors);
    } else if (driver == VIRTIO) {
        virtio_net_counters(sent, received, errors);
    }
}
