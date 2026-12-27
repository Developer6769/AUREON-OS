/*
 * drivers/timer/pit.c - The 8253/8254 programmable interval timer. See pit.h.
 */
#include "drivers/timer/pit.h"

#include "arch/x86_64/interrupt_frame.h"
#include "arch/x86_64/io.h"
#include "arch/x86_64/irq.h"
#include "drivers/timer/pit_divisor.h"
#include "kernel/panic.h"
#include "kernel/sched/sched.h"

#include <stdint.h>

#define PIT_CHANNEL0_DATA 0x40
#define PIT_CHANNEL2_DATA 0x42
#define PIT_COMMAND       0x43

/* Channel 2, low byte then high byte, mode 3 (a square wave), binary. */
#define PIT_CMD_CHANNEL2_LOHI_SQUARE 0xb6
/* Port 0x61: bit 0 opens channel 2's gate, bit 1 connects it to the speaker. */
#define SPEAKER_PORT 0x61
#define SPEAKER_ON   0x03

/*
 * Command byte: channel 0 (bits 7-6 = 00), access low byte then high byte
 * (bits 5-4 = 11), mode 2 "rate generator" (bits 3-1 = 010), binary
 * counting (bit 0 = 0). Mode 2 reloads the counter automatically, so the
 * interrupts keep coming at a steady rate.
 */
#define PIT_CMD_CHANNEL0_LOHI_RATE 0x34

#define PIT_IRQ 0

static volatile uint64_t ticks = 0;
static uint32_t divisor_in_use = 0;

void pit_count_tick(void)
{
    ticks++;
    sched_tick();
}

static void pit_irq_handler(struct interrupt_frame *frame)
{
    (void)frame;
    pit_count_tick();
}

void pit_init(uint32_t hz)
{
    if (divisor_in_use != 0) {
        panic("pit_init: called twice");
    }
    const uint32_t divisor = pit_divisor_for_hz(hz);
    if (divisor == 0) {
        panic("pit_init: rate out of range");
    }
    divisor_in_use = divisor;

    const uint16_t reload = pit_reload_value(divisor);
    outb(PIT_COMMAND, PIT_CMD_CHANNEL0_LOHI_RATE);
    outb(PIT_CHANNEL0_DATA, (uint8_t)(reload & 0xff));
    outb(PIT_CHANNEL0_DATA, (uint8_t)(reload >> 8));

    irq_register(PIT_IRQ, pit_irq_handler);
}

uint64_t pit_ticks(void)
{
    /* One aligned 64-bit load: atomic with respect to the IRQ handler. */
    return ticks;
}

uint32_t pit_divisor(void)
{
    return divisor_in_use;
}

uint64_t pit_tick_length_ns(void)
{
    return divisor_in_use == 0 ? 0 : pit_tick_nanoseconds(divisor_in_use);
}

void pit_speaker_tone(uint32_t hz)
{
    const uint32_t divisor = pit_divisor_for_hz(hz);
    if (divisor == 0) {
        pit_speaker_off();
        return;
    }
    const uint16_t reload = (uint16_t)(divisor == PIT_DIVISOR_MAX ? 0 : divisor);
    outb(PIT_COMMAND, PIT_CMD_CHANNEL2_LOHI_SQUARE);
    outb(PIT_CHANNEL2_DATA, (uint8_t)(reload & 0xff));
    outb(PIT_CHANNEL2_DATA, (uint8_t)(reload >> 8));
    outb(SPEAKER_PORT, (uint8_t)(inb(SPEAKER_PORT) | SPEAKER_ON));
}

void pit_speaker_off(void)
{
    outb(SPEAKER_PORT, (uint8_t)(inb(SPEAKER_PORT) & ~SPEAKER_ON));
}

void pit_stop_interrupts(void)
{
    irq_mask(PIT_IRQ);
}
