/*
 * drivers/input/i8042.h - The i8042 PS/2 controller.
 *
 * PC keyboards (and mice) talk to the CPU through the i8042 controller, or
 * through chipset logic that imitates it, as QEMU's q35 does. It has two
 * ports: port 1 for the keyboard, on IRQ 1, and port 2 for a mouse, on
 * IRQ 12. Two I/O ports reach it:
 *
 *   0x60  data: bytes from the device, and bytes to the device or to the
 *         controller after a command
 *   0x64  read: status; write: a controller command
 *
 * i8042_init() takes the controller from whatever state the firmware left
 * it in to: port 1 enabled with its interrupt on, port 2 disabled, and
 * translation on, so the keyboard's bytes always arrive as scancode set 1
 * (see scancode.h). It then tells the keyboard to start sending key
 * presses, and checks it acknowledges.
 *
 * Every wait for the controller is bounded: a missing or stuck controller
 * makes the call fail instead of hanging the kernel.
 *
 * Reference: OSDev wiki "8042 PS/2 Controller" and "PS/2 Keyboard".
 */
#ifndef AUREON_DRIVERS_INPUT_I8042_H
#define AUREON_DRIVERS_INPUT_I8042_H

#include <stdbool.h>
#include <stdint.h>

#define I8042_KEYBOARD_IRQ 1

enum i8042_result {
    I8042_OK,
    I8042_NO_CONTROLLER,    /* the controller never answered a command */
    I8042_CONFIG_NOT_TAKEN, /* the configuration read back differs */
    I8042_KEYBOARD_NO_ACK,  /* the keyboard did not acknowledge, or no keyboard */
};

/* Configure the controller and enable the keyboard, as described above.
 * Run with IRQ 1 masked. */
enum i8042_result i8042_init(void);

/* A short description of a result, for the boot log. */
const char *i8042_result_name(enum i8042_result result);

/*
 * If the controller holds a byte from the keyboard, read it into `*byte`
 * and return true. A byte from port 2 (the mouse) is left for the mouse's
 * handler (or, with no mouse enabled, read and discarded), and false is
 * returned. Meant for the IRQ 1 handler.
 */
bool i8042_read_keyboard_byte(uint8_t *byte);

/* Turn on the mouse on the second port, reporting on IRQ 12. False if
 * there is none. Once is enough; again does nothing. *wheel: it has one,
 * and its packets are 4 bytes. */
bool i8042_enable_mouse(bool *wheel);

/* A waiting byte from the mouse, without waiting. */
bool i8042_read_mouse_byte(uint8_t *byte);

#define I8042_MOUSE_IRQ 12

#endif /* AUREON_DRIVERS_INPUT_I8042_H */
