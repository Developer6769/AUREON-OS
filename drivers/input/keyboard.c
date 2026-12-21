/*
 * drivers/input/keyboard.c - The PS/2 keyboard. See keyboard.h.
 */
#include "drivers/input/keyboard.h"

#include "arch/x86_64/interrupt_frame.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/spinlock.h"
#include "drivers/input/i8042.h"
#include "drivers/input/scancode.h"
#include "kernel/waitq.h"
#include "lib/ring_buffer.h"

#include <stdbool.h>
#include <stdint.h>

/* Bytes the handler reads per interrupt at most. Each IRQ normally brings
 * one; the bound keeps a misbehaving controller from holding the CPU. */
#define BYTES_PER_IRQ 16u

static struct scancode_decoder decoder;
static struct ring_buffer typed;
/* The IRQ handler is the queue's one producer; readers, on any CPU, take
 * turns as its consumer. */
static struct spinlock reader_lock = SPINLOCK_INIT("keyboard: reader lock taken twice");
static volatile uint64_t event_count = 0;
static volatile bool interrupt_requested;
static volatile bool catching; /* Ctrl+C is an interrupt, not a key */

static void keyboard_irq_handler(struct interrupt_frame *frame)
{
    (void)frame;
    uint8_t byte;

    for (unsigned int i = 0; i < BYTES_PER_IRQ && i8042_read_keyboard_byte(&byte); i++) {
        struct key_event event;
        if (!scancode_decode(&decoder, byte, &event)) {
            continue;
        }
        event_count = event_count + 1;
        const uint8_t typed_byte = scancode_typed_byte(&event);
        if (typed_byte == KEYBOARD_CTRL_C && catching) {
            interrupt_requested = true; /* for the shell, not the queue */
        } else if (typed_byte != 0) {
            (void)ring_buffer_put(&typed, typed_byte);
        }
    }
    wait_wake_all(&input_wait);
}

enum i8042_result keyboard_init(void)
{
    scancode_decoder_init(&decoder);
    ring_buffer_init(&typed);

    const enum i8042_result result = i8042_init();
    if (result == I8042_OK) {
        irq_register(I8042_KEYBOARD_IRQ, keyboard_irq_handler);
    }
    return result;
}

bool keyboard_read_char(char *c)
{
    uint8_t byte;
    const bool enabled = spin_lock_irqsave(&reader_lock);
    const bool got = ring_buffer_get(&typed, &byte);
    spin_unlock_irqrestore(&reader_lock, enabled);
    if (got) {
        *c = (char)byte;
    }
    return got;
}

void keyboard_catch_interrupt(bool catch)
{
    catching = catch;
    interrupt_requested = false;
}

bool keyboard_take_interrupt(void)
{
    const bool requested = interrupt_requested;
    interrupt_requested = false;
    return requested;
}

uint64_t keyboard_event_count(void)
{
    return event_count;
}

uint32_t keyboard_dropped_count(void)
{
    return typed.dropped;
}
