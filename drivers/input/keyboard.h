/*
 * drivers/input/keyboard.h - The PS/2 keyboard.
 *
 * The IRQ 1 handler reads each byte from the i8042 controller, decodes it
 * (see scancode.h), and queues the byte of every key press that types a
 * character or is an editing key (arrows, Home, End, Delete, queued as the
 * codes in lib/text/key_codes.h). Readers take bytes from that queue; nothing
 * waits inside the interrupt handler.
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

/* A set 1 scancode from a USB keyboard (drivers/usb), handled as if it came
 * from the PS/2 one. Works whatever keyboard_init() returned. */
void keyboard_feed(uint8_t scancode);

/* Take the oldest queued byte into `*c`: a character, or a KEY_CODE_* (0x80
 * and up, so negative where char is signed). Returns false if none is
 * queued. Never blocks. An editing key with Shift is the key alone. */
bool keyboard_read_char(char *c);

/* The same, but with KEY_CODE_SHIFT and on for those. */
bool keyboard_read_key(char *c);

#define KEYBOARD_CTRL_C 0x03

/* While catching (for the shell, while it waits for a program), Ctrl+C is
 * not queued for keyboard_read_char() but noted for
 * keyboard_take_interrupt(); otherwise it is an ordinary key. */
void keyboard_catch_interrupt(bool catch);

/* What Ctrl+C is, while catching, for the program that has the screen. */
enum keyboard_interrupt {
    KEYBOARD_INTERRUPT_ENDS,   /* as above */
    KEYBOARD_INTERRUPT_IS_KEY, /* a key; but as above if the last one was not read yet, for a
                                * program that hangs */
    KEYBOARD_INTERRUPT_NEVER,  /* a key whatever happens: the screen is locked */
};
void keyboard_set_interrupt(enum keyboard_interrupt means);
bool keyboard_interrupt_locked(void);

/* Whether Ctrl+C was caught since the last call. */
bool keyboard_take_interrupt(void);

/* Key events (presses and releases) decoded since boot. */
uint64_t keyboard_event_count(void);

/* Characters lost because the queue was full. */
uint32_t keyboard_dropped_count(void);

#endif /* AUREON_DRIVERS_INPUT_KEYBOARD_H */
