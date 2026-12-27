/*
 * drivers/net/nic.c - The network card, whichever driver has it.
 */
#include "drivers/net/nic.h"

#include "kernel/ui/console.h"
#include "lib/string.h"

static const struct nic *card;

void nic_register(const struct nic *nic, const char *description)
{
    static const char hex[] = "0123456789abcdef";
    char text[18];
    for (int i = 0; i < 6; i++) {
        text[3 * i] = hex[nic->mac[i] >> 4];
        text[3 * i + 1] = hex[nic->mac[i] & 15];
        text[3 * i + 2] = i < 5 ? ':' : '\0';
    }
    card = nic;
    console_write("[net] ");
    console_write(description);
    console_write(", MAC ");
    console_write(text);
    console_write(nic->link_up() ? ", link up\n" : ", link down\n");
}

const char *nic_driver(void)
{
    return card != NULL ? card->driver : "";
}

bool nic_enable_interrupts(uint8_t apic_id, uint8_t vector)
{
    return card != NULL && card->enable_interrupts(apic_id, vector);
}

void nic_interrupt_ack(void)
{
    if (card != NULL && card->interrupt_ack != NULL) {
        card->interrupt_ack();
    }
}

bool nic_present(uint8_t mac[6])
{
    if (card != NULL) {
        memcpy(mac, card->mac, 6);
    }
    return card != NULL;
}

bool nic_link_up(void)
{
    return card != NULL && card->link_up();
}

bool nic_send(const void *frame, size_t size)
{
    return card != NULL && size != 0 && size <= NIC_FRAME_MAX && card->send(frame, size);
}

size_t nic_receive(void *buffer)
{
    return card != NULL ? card->receive(buffer) : 0;
}

void nic_counters(uint64_t *sent, uint64_t *received, uint64_t *errors)
{
    *sent = *received = *errors = 0;
    if (card != NULL) {
        card->counters(sent, received, errors);
    }
}
