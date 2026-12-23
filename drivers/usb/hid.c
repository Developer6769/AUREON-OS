/*
 * drivers/usb/hid.c - USB keyboards and mice. See hid.h.
 */
#include "drivers/usb/hid.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DESCRIPTOR_CONFIGURATION 2
#define DESCRIPTOR_INTERFACE     4
#define DESCRIPTOR_ENDPOINT      5

#define CLASS_HID         3
#define SUBCLASS_BOOT     1
#define PROTOCOL_KEYBOARD 1
#define PROTOCOL_MOUSE    2

#define ENDPOINT_IN        0x80
#define ENDPOINT_INTERRUPT 3

#define PREFIX_EXTENDED 0xe0
#define BREAK_BIT       0x80
#define E0(code)        ((code) | 0x80) /* sent after the prefix */

#define USAGE_ROLLOVER      1 /* too many keys down: every key position has it */
#define USAGE_FIRST_KEY     4
#define FIRST_KEY_IN_REPORT 2

size_t hid_find(const uint8_t *d, size_t size, struct hid_interface *out, size_t max,
                uint8_t *configuration)
{
    size_t found = 0;
    bool wanted = false; /* in a boot keyboard's or mouse's interface */
    struct hid_interface current = {0};
    *configuration = 0;
    for (size_t at = 0; size - at >= 2;) {
        const size_t length = d[at];
        if (length < 2 || length > size - at) {
            break; /* a zero length would loop forever */
        }
        const uint8_t *p = d + at;
        if (p[1] == DESCRIPTOR_CONFIGURATION && length >= 9) {
            if (*configuration != 0) {
                break; /* another configuration */
            }
            *configuration = p[5];
        } else if (p[1] == DESCRIPTOR_INTERFACE && length >= 9) {
            /* Alternate setting 0: the one in use from the start. */
            wanted = p[3] == 0 && p[5] == CLASS_HID && p[6] == SUBCLASS_BOOT &&
                     (p[7] == PROTOCOL_KEYBOARD || p[7] == PROTOCOL_MOUSE);
            current.interface = p[2];
            current.keyboard = p[7] == PROTOCOL_KEYBOARD;
        } else if (p[1] == DESCRIPTOR_ENDPOINT && length >= 7 && wanted &&
                   (p[2] & ENDPOINT_IN) != 0 && (p[2] & 0xf) != 0 &&
                   (p[3] & 3) == ENDPOINT_INTERRUPT && found < max) {
            current.endpoint = p[2] & 0xf;
            current.packet_size = (uint16_t)((p[4] | p[5] << 8) & 0x7ff);
            current.interval = p[6];
            if (current.packet_size != 0) {
                out[found++] = current;
                wanted = false; /* one endpoint each */
            }
        }
        at += length;
    }
    return found;
}

/* Set 1 codes by usage, from USAGE_FIRST_KEY. 0: no such key there (Pause,
 * whose sequence nothing here uses). */
static const uint8_t scancodes[] = {
    /* a to z */
    0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19,
    0x10, 0x13, 0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c,
    /* 1 to 0 */
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b,
    /* Enter, Escape, Backspace, Tab, space, - = [ ] \ and its twin ; ' ` , . / */
    0x1c, 0x01, 0x0e, 0x0f, 0x39, 0x0c, 0x0d, 0x1a, 0x1b, 0x2b, 0x2b, 0x27, 0x28, 0x29, 0x33, 0x34,
    0x35,
    /* Caps Lock, F1 to F12 */
    0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,
    /* Print Screen, Scroll Lock, Pause, Insert, Home, Page Up, Delete, End, Page Down */
    E0(0x37), 0x46, 0, E0(0x52), E0(0x47), E0(0x49), E0(0x53), E0(0x4f), E0(0x51),
    /* right, left, down, up */
    E0(0x4d), E0(0x4b), E0(0x50), E0(0x48),
    /* the keypad: Num Lock / * - + Enter, 1 to 9, 0 . */
    0x45, E0(0x35), 0x37, 0x4a, 0x4e, E0(0x1c), 0x4f, 0x50, 0x51, 0x4b, 0x4c, 0x4d, 0x47, 0x48,
    0x49, 0x52, 0x53,
    /* the key beside the left Shift, the menu key */
    0x56, E0(0x5d)};

/* By bit of the report's first byte. */
static const uint8_t modifier_scancodes[8] = {0x1d,     0x2a, 0x38,     E0(0x5b),
                                              E0(0x1d), 0x36, E0(0x38), E0(0x5c)};

static size_t put(uint8_t *out, uint8_t code, bool pressed)
{
    size_t n = 0;
    if (code == 0) {
        return 0;
    }
    if ((code & 0x80) != 0) {
        out[n++] = PREFIX_EXTENDED;
    }
    out[n++] = (uint8_t)((code & 0x7f) | (pressed ? 0 : BREAK_BIT));
    return n;
}

static uint8_t scancode_of(uint8_t usage)
{
    return usage >= USAGE_FIRST_KEY && usage - USAGE_FIRST_KEY < (int)sizeof scancodes
               ? scancodes[usage - USAGE_FIRST_KEY]
               : 0;
}

/* Whether the report holds `usage` before position `end`. */
static bool holds(const uint8_t *report, uint8_t usage, size_t end)
{
    for (size_t i = FIRST_KEY_IN_REPORT; i < end; i++) {
        if (report[i] == usage) {
            return true;
        }
    }
    return false;
}

size_t hid_keyboard_scancodes(uint8_t before[HID_REPORT_SIZE], const uint8_t now[HID_REPORT_SIZE],
                              uint8_t out[HID_SCANCODES_MAX])
{
    if (holds(now, USAGE_ROLLOVER, HID_REPORT_SIZE)) {
        return 0;
    }
    size_t n = 0;
    for (unsigned int bit = 0; bit < 8; bit++) {
        if (((before[0] ^ now[0]) >> bit & 1) != 0) {
            n += put(out + n, modifier_scancodes[bit], (now[0] >> bit & 1) != 0);
        }
    }
    /* What was let go, then what was pressed; a key named twice counts once. */
    for (size_t i = FIRST_KEY_IN_REPORT; i < HID_REPORT_SIZE; i++) {
        if (!holds(now, before[i], HID_REPORT_SIZE) && !holds(before, before[i], i)) {
            n += put(out + n, scancode_of(before[i]), false);
        }
    }
    for (size_t i = FIRST_KEY_IN_REPORT; i < HID_REPORT_SIZE; i++) {
        if (!holds(before, now[i], HID_REPORT_SIZE) && !holds(now, now[i], i)) {
            n += put(out + n, scancode_of(now[i]), true);
        }
    }
    for (size_t i = 0; i < HID_REPORT_SIZE; i++) {
        before[i] = now[i];
    }
    return n;
}

size_t hid_keyboard_repeat(const uint8_t report[HID_REPORT_SIZE], uint8_t out[2])
{
    for (size_t i = HID_REPORT_SIZE; i > FIRST_KEY_IN_REPORT; i--) {
        const uint8_t code = scancode_of(report[i - 1]);
        if (code != 0) {
            return put(out, code, true);
        }
    }
    return 0;
}
