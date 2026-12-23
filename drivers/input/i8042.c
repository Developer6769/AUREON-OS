/*
 * drivers/input/i8042.c - The i8042 PS/2 controller. See i8042.h.
 */
#include "drivers/input/i8042.h"

#include "arch/x86_64/io.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define I8042_DATA    0x60
#define I8042_STATUS  0x64 /* read */
#define I8042_COMMAND 0x64 /* write */

/* Status register bits. */
#define STATUS_OUTPUT_FULL (1u << 0) /* a byte is waiting at 0x60 */
#define STATUS_INPUT_FULL  (1u << 1) /* the controller has not taken our last byte */
#define STATUS_FROM_PORT2  (1u << 5) /* the waiting byte came from port 2 */

/* Controller commands. */
#define CMD_READ_CONFIG   0x20
#define CMD_WRITE_CONFIG  0x60
#define CMD_DISABLE_PORT2 0xa7
#define CMD_DISABLE_PORT1 0xad
#define CMD_ENABLE_PORT1  0xae
#define CMD_ENABLE_PORT2  0xa8
#define CMD_WRITE_PORT2   0xd4 /* the next data byte goes to the mouse */

#define MOUSE_SET_DEFAULTS     0xf6
#define MOUSE_ENABLE_REPORTING 0xf4
#define MOUSE_SET_SAMPLE_RATE  0xf3
#define MOUSE_GET_ID           0xf2
#define MOUSE_ID_WHEEL         3

static bool mouse_enabled;

/* Configuration byte bits. */
#define CONFIG_PORT1_IRQ       (1u << 0)
#define CONFIG_PORT2_IRQ       (1u << 1)
#define CONFIG_PORT1_CLOCK_OFF (1u << 4)
#define CONFIG_PORT2_CLOCK_OFF (1u << 5)
#define CONFIG_TRANSLATION     (1u << 6)

/* Keyboard commands and replies. */
#define KEYBOARD_ENABLE_SCANNING 0xf4
#define KEYBOARD_ACK             0xfa
#define KEYBOARD_RESEND          0xfe
#define KEYBOARD_SEND_ATTEMPTS   3

/*
 * Status polls before giving up. Each poll is an I/O port read, about a
 * microsecond on real hardware, so this is on the order of 100 ms: far
 * longer than a controller or keyboard takes to answer.
 */
#define POLL_LIMIT 100000u

/* Most bytes the controller can hold at once; flushing reads at most this. */
#define FLUSH_LIMIT 32u

static bool wait_input_empty(void)
{
    for (uint32_t i = 0; i < POLL_LIMIT; i++) {
        if ((inb(I8042_STATUS) & STATUS_INPUT_FULL) == 0) {
            return true;
        }
    }
    return false;
}

static bool wait_output_full(void)
{
    for (uint32_t i = 0; i < POLL_LIMIT; i++) {
        if ((inb(I8042_STATUS) & STATUS_OUTPUT_FULL) != 0) {
            return true;
        }
    }
    return false;
}

static bool send_command(uint8_t command)
{
    if (!wait_input_empty()) {
        return false;
    }
    outb(I8042_COMMAND, command);
    return true;
}

static bool send_data(uint8_t value)
{
    if (!wait_input_empty()) {
        return false;
    }
    outb(I8042_DATA, value);
    return true;
}

static bool read_data(uint8_t *value)
{
    if (!wait_output_full()) {
        return false;
    }
    *value = inb(I8042_DATA);
    return true;
}

/* Drop any bytes left over from the firmware or from earlier key presses. */
static void flush_output(void)
{
    for (uint32_t i = 0; i < FLUSH_LIMIT && (inb(I8042_STATUS) & STATUS_OUTPUT_FULL) != 0; i++) {
        (void)inb(I8042_DATA);
    }
}

/* Send a byte to the keyboard and wait for its acknowledge, resending when
 * it asks to. */
static bool send_to_keyboard(uint8_t value)
{
    for (unsigned int attempt = 0; attempt < KEYBOARD_SEND_ATTEMPTS; attempt++) {
        uint8_t reply;
        if (!send_data(value) || !read_data(&reply)) {
            return false;
        }
        if (reply == KEYBOARD_ACK) {
            return true;
        }
        if (reply != KEYBOARD_RESEND) {
            return false;
        }
    }
    return false;
}

/* i8042_init() found a controller. Without one every wait below runs to its
 * limit. */
static bool controller_works;

enum i8042_result i8042_init(void)
{
    /* Stop both devices from sending while the controller is set up. */
    if (!send_command(CMD_DISABLE_PORT1) || !send_command(CMD_DISABLE_PORT2)) {
        return I8042_NO_CONTROLLER;
    }
    flush_output();

    uint8_t config;
    if (!send_command(CMD_READ_CONFIG) || !read_data(&config)) {
        return I8042_NO_CONTROLLER;
    }
    config |= CONFIG_PORT1_IRQ | CONFIG_TRANSLATION | CONFIG_PORT2_CLOCK_OFF;
    config &= (uint8_t) ~(CONFIG_PORT2_IRQ | CONFIG_PORT1_CLOCK_OFF);
    if (!send_command(CMD_WRITE_CONFIG) || !send_data(config)) {
        return I8042_NO_CONTROLLER;
    }

    uint8_t check;
    if (!send_command(CMD_READ_CONFIG) || !read_data(&check)) {
        return I8042_NO_CONTROLLER;
    }
    if (check != config) {
        return I8042_CONFIG_NOT_TAKEN;
    }
    controller_works = true; /* with or without a keyboard on it */

    if (!send_command(CMD_ENABLE_PORT1)) {
        return I8042_NO_CONTROLLER;
    }
    if (!send_to_keyboard(KEYBOARD_ENABLE_SCANNING)) {
        return I8042_KEYBOARD_NO_ACK;
    }
    return I8042_OK;
}

const char *i8042_result_name(enum i8042_result result)
{
    switch (result) {
    case I8042_OK:
        return "ok";
    case I8042_NO_CONTROLLER:
        return "no PS/2 controller answered";
    case I8042_CONFIG_NOT_TAKEN:
        return "the PS/2 controller did not take its configuration";
    case I8042_KEYBOARD_NO_ACK:
        return "no PS/2 keyboard acknowledged";
    }
    return "unknown result";
}

bool i8042_read_keyboard_byte(uint8_t *byte)
{
    const uint8_t status = inb(I8042_STATUS);
    if ((status & STATUS_OUTPUT_FULL) == 0) {
        return false;
    }
    if ((status & STATUS_FROM_PORT2) != 0) {
        if (!mouse_enabled) {
            (void)inb(I8042_DATA); /* nothing wants it */
        }
        return false; /* the mouse's: left for its handler */
    }
    *byte = inb(I8042_DATA);
    return true;
}

bool i8042_read_mouse_byte(uint8_t *byte)
{
    const uint8_t status = inb(I8042_STATUS);
    if ((status & STATUS_OUTPUT_FULL) == 0 || (status & STATUS_FROM_PORT2) == 0) {
        return false;
    }
    *byte = inb(I8042_DATA);
    return true;
}

/* Send a byte to the mouse and take its acknowledgement. */
static bool send_to_mouse(uint8_t value)
{
    for (unsigned int attempt = 0; attempt < KEYBOARD_SEND_ATTEMPTS; attempt++) {
        uint8_t reply;
        if (!send_command(CMD_WRITE_PORT2) || !send_data(value) || !read_data(&reply)) {
            return false;
        }
        if (reply == KEYBOARD_ACK) {
            return true;
        }
        if (reply != KEYBOARD_RESEND) {
            return false;
        }
    }
    return false;
}

/* A mouse with a wheel says so (and sends a fourth byte from then on) once
 * the sample rate is set to 200, 100 and 80 in a row: the IntelliMouse
 * way. Any other mouse just takes the three rates. */
static bool find_wheel(void)
{
    static const uint8_t rates[] = {200, 100, 80};
    for (size_t i = 0; i < sizeof rates; i++) {
        if (!send_to_mouse(MOUSE_SET_SAMPLE_RATE) || !send_to_mouse(rates[i])) {
            return false;
        }
    }
    uint8_t id;
    return send_to_mouse(MOUSE_GET_ID) && read_data(&id) && id == MOUSE_ID_WHEEL;
}

bool i8042_enable_mouse(bool *wheel)
{
    if (mouse_enabled) {
        return true;
    }
    if (!controller_works) {
        return false;
    }
    /* Quiet while the second port is set up; the keyboard's IRQ must not
     * take the replies meant for here. */
    if (!send_command(CMD_DISABLE_PORT1) || !send_command(CMD_ENABLE_PORT2)) {
        return false;
    }
    flush_output();
    uint8_t config;
    bool ok = send_command(CMD_READ_CONFIG) && read_data(&config);
    if (ok) {
        config &= (uint8_t)~CONFIG_PORT2_CLOCK_OFF;
        config |= CONFIG_PORT2_IRQ;
        ok = send_command(CMD_WRITE_CONFIG) && send_data(config) &&
             send_to_mouse(MOUSE_SET_DEFAULTS);
        *wheel = ok && find_wheel();
        ok = ok && send_to_mouse(MOUSE_ENABLE_REPORTING);
    }
    flush_output();
    (void)send_command(CMD_ENABLE_PORT1);
    mouse_enabled = ok;
    return ok;
}
