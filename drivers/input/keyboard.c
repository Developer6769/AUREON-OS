/*
 * drivers/input/keyboard.c - The PS/2 keyboard. See keyboard.h.
 */
#include "drivers/input/keyboard.h"

#include "arch/x86_64/interrupt_frame.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/spinlock.h"
#include "drivers/input/i8042.h"
#include "drivers/input/scancode.h"
#include "kernel/sched/waitq.h"
#include "lib/ring_buffer.h"
#include "lib/text/key_codes.h"

#include <stdbool.h>
#include <stdint.h>

/* Bytes the handler reads per interrupt at most. Each IRQ normally brings
 * one; the bound keeps a misbehaving controller from holding the CPU. */
#define BYTES_PER_IRQ 16u

static struct scancode_decoder decoder, usb_decoder;
static struct ring_buffer typed;
/* The queue has one producer at a time, the IRQ handler or a USB keyboard's
 * thread; readers, on any CPU, take turns as its consumer. */
static struct spinlock producer_lock = SPINLOCK_INIT("keyboard: producer lock taken twice");
static struct spinlock reader_lock = SPINLOCK_INIT("keyboard: reader lock taken twice");
static volatile uint64_t event_count = 0;
static volatile bool interrupt_requested;
static volatile bool catching; /* Ctrl+C is an interrupt, not a key */
static volatile enum keyboard_interrupt interrupt_means;
static volatile bool interrupt_unread; /* one is in the queue */

static void take_scancode(struct scancode_decoder *from, uint8_t byte)
{
    const bool enabled = spin_lock_irqsave(&producer_lock);
    struct key_event event;
    if (scancode_decode(from, byte, &event)) {
        event_count = event_count + 1;
        const uint8_t typed_byte = scancode_typed_byte(&event);
        const bool ends = interrupt_means == KEYBOARD_INTERRUPT_ENDS ||
                          (interrupt_means == KEYBOARD_INTERRUPT_IS_KEY && interrupt_unread);
        if (typed_byte == KEYBOARD_CTRL_C && catching && ends) {
            interrupt_requested = true; /* for the shell, not the queue */
        } else if (typed_byte != 0) {
            interrupt_unread = interrupt_unread || typed_byte == KEYBOARD_CTRL_C;
            (void)ring_buffer_put(&typed, typed_byte);
        }
    }
    spin_unlock_irqrestore(&producer_lock, enabled);
}

static void keyboard_irq_handler(struct interrupt_frame *frame)
{
    (void)frame;
    uint8_t byte;

    for (unsigned int i = 0; i < BYTES_PER_IRQ && i8042_read_keyboard_byte(&byte); i++) {
        take_scancode(&decoder, byte);
    }
    wait_wake_all(&input_wait);
}

void keyboard_feed(uint8_t scancode)
{
    take_scancode(&usb_decoder, scancode);
    wait_wake_all(&input_wait);
}

enum i8042_result keyboard_init(void)
{
    scancode_decoder_init(&decoder);
    scancode_decoder_init(&usb_decoder);
    ring_buffer_init(&typed);

    const enum i8042_result result = i8042_init();
    if (result == I8042_OK) {
        irq_register(I8042_KEYBOARD_IRQ, keyboard_irq_handler);
    }
    return result;
}

bool keyboard_read_key(char *c)
{
    uint8_t byte;
    const bool enabled = spin_lock_irqsave(&reader_lock);
    const bool got = ring_buffer_get(&typed, &byte);
    spin_unlock_irqrestore(&reader_lock, enabled);
    if (got) {
        *c = (char)byte;
        if (byte == KEYBOARD_CTRL_C) {
            interrupt_unread = false;
        }
    }
    return got;
}

bool keyboard_read_char(char *c)
{
    const bool got = keyboard_read_key(c);
    const uint8_t byte = got ? (uint8_t)*c : 0;
    if (byte >= KEY_CODE_SHIFT && byte <= KEY_CODE_SHIFT_LAST) {
        *c = (char)(byte - KEY_CODE_SHIFT + KEY_CODE_UP);
    }
    return got;
}

void keyboard_set_interrupt(enum keyboard_interrupt means)
{
    interrupt_means = means;
    interrupt_unread = false;
}

bool keyboard_interrupt_locked(void)
{
    return interrupt_means == KEYBOARD_INTERRUPT_NEVER;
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
