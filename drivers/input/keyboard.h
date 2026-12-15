/*
 * drivers/input/keyboard.h - The PS/2 keyboard.
 *
 * The IRQ 1 handler reads each byte from the i8042 controller, decodes it
 * (see scancode.h), and queues the character of every key press that types
 * one. Readers take characters from that queue; nothing waits inside the
 * interrupt handler.
 */
#ifndef AUREON_DRIVERS_INPUT_KEYBOARD_H
#define AUREON_DRIVERS_INPUT_KEYBOARD_H

#include "drivers/input/i8042.h"

#include <stdbool.h>
#include <stdint.h>

/*
 * Set up the controller and the keyboard, then register the IRQ 1 handler,
 * which unmasks the line. Returns the controller's result; on anything but
 * I8042_OK the handler is not registered and the keyboard is unused. Run
 * once, after the PIC and IRQ dispatch are set up.
 */
enum i8042_result keyboard_init(void);

/* Take the oldest typed character into `*c`. Returns false if none is
 * queued. Never blocks. */
bool keyboard_read_char(char *c);

/* Key events (presses and releases) decoded since boot. */
uint64_t keyboard_event_count(void);

/* Characters lost because the queue was full. */
uint32_t keyboard_dropped_count(void);

#endif /* AUREON_DRIVERS_INPUT_KEYBOARD_H */
