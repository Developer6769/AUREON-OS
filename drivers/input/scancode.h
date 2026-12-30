/*
 * drivers/input/scancode.h - Decoding PS/2 scancode set 1 into key events.
 *
 * A PS/2 keyboard reports every key press ("make") and release ("break") as
 * one or more bytes. With the i8042 controller's translation on (see
 * i8042.h), the kernel always receives scancode set 1, whatever the keyboard
 * itself speaks:
 *
 *   - a make code is one byte below 0x80; its break code is the same byte
 *     with bit 7 set (A: 0x1e pressed, 0x9e released);
 *   - keys added after the original PC keyboard (right Ctrl, arrows, keypad
 *     Enter, ...) are prefixed with 0xe0;
 *   - Pause sends E1 1D 45 E1 9D C5 on press and nothing on release.
 *
 * The decoder turns that byte stream into key events, tracks the modifier
 * keys and Caps Lock, and translates printable keys with the US layout.
 *
 * Pure computation with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_scancode.c).
 *
 * Reference: OSDev wiki "PS/2 Keyboard", scancode set 1.
 */
#ifndef AUREON_DRIVERS_INPUT_SCANCODE_H
#define AUREON_DRIVERS_INPUT_SCANCODE_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Key codes: the set 1 make code for keys without a prefix, and the make code
 * plus SCANCODE_EXTENDED for keys with the 0xe0 prefix (Pause, which has no
 * make code, is KEY_PAUSE). So every other key has a distinct code below
 * 0x100, and the "fake shift" codes some keyboards send around extended keys
 * (E0 2A, E0 AA) cannot be mistaken for a real Shift.
 */
#define SCANCODE_EXTENDED 0x80u

#define KEY_ESCAPE       0x01u
#define KEY_BACKSPACE    0x0eu
#define KEY_TAB          0x0fu
#define KEY_ENTER        0x1cu
#define KEY_LEFT_CTRL    0x1du
#define KEY_LEFT_SHIFT   0x2au
#define KEY_RIGHT_SHIFT  0x36u
#define KEY_LEFT_ALT     0x38u
#define KEY_SPACE        0x39u
#define KEY_F4           0x3eu
#define KEY_CAPS_LOCK    0x3au
#define KEY_KEYPAD_ENTER (SCANCODE_EXTENDED | 0x1cu)
#define KEY_RIGHT_CTRL   (SCANCODE_EXTENDED | 0x1du)
#define KEY_RIGHT_ALT    (SCANCODE_EXTENDED | 0x38u)
#define KEY_UP           (SCANCODE_EXTENDED | 0x48u)
#define KEY_LEFT         (SCANCODE_EXTENDED | 0x4bu)
#define KEY_RIGHT        (SCANCODE_EXTENDED | 0x4du)
#define KEY_DOWN         (SCANCODE_EXTENDED | 0x50u)
#define KEY_HOME         (SCANCODE_EXTENDED | 0x47u)
#define KEY_END          (SCANCODE_EXTENDED | 0x4fu)
#define KEY_DELETE       (SCANCODE_EXTENDED | 0x53u)
#define KEY_PAGE_UP      (SCANCODE_EXTENDED | 0x49u)
#define KEY_PAGE_DOWN    (SCANCODE_EXTENDED | 0x51u)
#define KEY_LEFT_SUPER   (SCANCODE_EXTENDED | 0x5bu)
#define KEY_RIGHT_SUPER  (SCANCODE_EXTENDED | 0x5cu)
#define KEY_PAUSE        0x100u /* has no make code of its own */

/* Modifier state, in key_event.modifiers. */
#define KEY_MOD_SHIFT     (1u << 0)
#define KEY_MOD_CTRL      (1u << 1)
#define KEY_MOD_ALT       (1u << 2)
#define KEY_MOD_CAPS_LOCK (1u << 3)

struct key_event {
    uint16_t key;      /* KEY_* or another key code, see above */
    bool pressed;      /* false for a release */
    uint8_t modifiers; /* KEY_MOD_* in effect, after this event */
    /*
     * The character the key types, for presses only: US layout, with Shift
     * and Caps Lock applied, and Ctrl+letter as the control character
     * (Ctrl+C is 0x03). Enter is '\n', Backspace '\b', Tab '\t', Escape
     * 0x1b. 0 for releases and for keys that type nothing.
     */
    char character;
    uint8_t chord; /* KEY_CODE_SUPER... or KEY_CODE_ALT_... (key_codes.h) that it completes, or 0 */
};

struct scancode_decoder {
    uint8_t prefix;          /* 0, or 0xe0 after the extended-key prefix */
    uint8_t pause_remaining; /* bytes of the Pause sequence still to skip */
    bool left_shift, right_shift;
    bool left_ctrl, right_ctrl;
    bool left_alt, right_alt;
    bool super, super_used; /* held; and another key was pressed meanwhile */
    bool switching;         /* Tab was pressed with Alt, which is still held */
    bool caps_lock;         /* toggled state */
    bool caps_lock_held;    /* the key is down: its repeats do not toggle */
};

/* Start with no keys held and Caps Lock off. */
void scancode_decoder_init(struct scancode_decoder *decoder);

/*
 * Feed one byte from the keyboard. Returns true and fills `*event` when the
 * byte completes a key event; returns false for a prefix, for the inside of
 * a Pause sequence, and for controller responses that are not keys (0x00
 * and 0xff errors, 0xfa acknowledge, 0xfe resend, 0xee echo).
 */
bool scancode_decode(struct scancode_decoder *decoder, uint8_t byte, struct key_event *event);

/*
 * The byte to queue for `event`, for a line editor: the character it types,
 * or for a press of an arrow key, Home, End or Delete (the 0xe0 keys, not
 * the keypad's), its KEY_CODE_* from lib/text/key_codes.h; the chord it
 * completes, which can be with a release. 0 for anything else.
 */
uint8_t scancode_typed_byte(const struct key_event *event);

#endif /* AUREON_DRIVERS_INPUT_SCANCODE_H */
