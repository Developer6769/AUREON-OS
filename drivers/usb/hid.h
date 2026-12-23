/*
 * drivers/usb/hid.h - USB keyboards and mice: finding them in a device's
 * descriptors, and turning a keyboard's reports into the scancodes that a
 * PS/2 keyboard would send, so that one decoder (drivers/input/scancode.h)
 * serves both.
 *
 * Only the "boot protocol", which every keyboard and mouse a PC's firmware
 * can use speaks: a fixed 8-byte report from a keyboard, 3 bytes or more from
 * a mouse. What a device sends is not trusted. Pure computation, also
 * compiled into the host-side unit tests (tests/unit/test_hid.c).
 *
 * References: USB 2.0 chapter 9; HID 1.11 appendix B; HID usage tables, page 7.
 */
#ifndef AUREON_DRIVERS_USB_HID_H
#define AUREON_DRIVERS_USB_HID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HID_REPORT_SIZE 8
/* The most bytes hid_keyboard_scancodes() writes: 8 modifiers, 6 keys let go
 * and 6 pressed, 2 bytes each. */
#define HID_SCANCODES_MAX 40

struct hid_interface {
    bool keyboard; /* else a mouse */
    uint8_t interface;
    uint8_t endpoint; /* its number, 1-15; it is an interrupt IN endpoint */
    uint16_t packet_size;
    uint8_t interval;
};

/* The boot keyboards and mice in a configuration descriptor (with all that
 * follows it, `size` bytes as read), at most `max`; their number. The
 * configuration's own value goes into `*configuration`. */
size_t hid_find(const uint8_t *descriptors, size_t size, struct hid_interface *out, size_t max,
                uint8_t *configuration);

/* The set 1 scancodes for what changed between two keyboard reports, into
 * `out`; their number. A report that says too many keys are down gives none
 * and leaves `before` as it is; otherwise `before` becomes `now`. */
size_t hid_keyboard_scancodes(uint8_t before[HID_REPORT_SIZE], const uint8_t now[HID_REPORT_SIZE],
                              uint8_t out[HID_SCANCODES_MAX]);

/* The scancodes of the last key in the report again, as a held key repeats;
 * 0 if none but modifiers is down. */
size_t hid_keyboard_repeat(const uint8_t report[HID_REPORT_SIZE], uint8_t out[2]);

#endif /* AUREON_DRIVERS_USB_HID_H */
