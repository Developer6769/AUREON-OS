/*
 * drivers/input/scancode.c - Decoding PS/2 scancode set 1. See scancode.h.
 */
#include "drivers/input/scancode.h"

#include "lib/text/key_codes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PREFIX_EXTENDED 0xe0u
#define PREFIX_PAUSE    0xe1u
#define BREAK_BIT       0x80u

/* E1 1D 45 E1 9D C5: the bytes after the first E1. */
#define PAUSE_SEQUENCE_REST 5u

/* US layout, set 1 make codes 0x00-0x39, without and with Shift. 0 = no
 * character. */
#define LAYOUT_SIZE 0x3au

static const char layout_plain[LAYOUT_SIZE] = {
    [0x01] = 0x1b, [0x02] = '1',  [0x03] = '2',  [0x04] = '3',  [0x05] = '4',  [0x06] = '5',
    [0x07] = '6',  [0x08] = '7',  [0x09] = '8',  [0x0a] = '9',  [0x0b] = '0',  [0x0c] = '-',
    [0x0d] = '=',  [0x0e] = '\b', [0x0f] = '\t', [0x10] = 'q',  [0x11] = 'w',  [0x12] = 'e',
    [0x13] = 'r',  [0x14] = 't',  [0x15] = 'y',  [0x16] = 'u',  [0x17] = 'i',  [0x18] = 'o',
    [0x19] = 'p',  [0x1a] = '[',  [0x1b] = ']',  [0x1c] = '\n', [0x1e] = 'a',  [0x1f] = 's',
    [0x20] = 'd',  [0x21] = 'f',  [0x22] = 'g',  [0x23] = 'h',  [0x24] = 'j',  [0x25] = 'k',
    [0x26] = 'l',  [0x27] = ';',  [0x28] = '\'', [0x29] = '`',  [0x2b] = '\\', [0x2c] = 'z',
    [0x2d] = 'x',  [0x2e] = 'c',  [0x2f] = 'v',  [0x30] = 'b',  [0x31] = 'n',  [0x32] = 'm',
    [0x33] = ',',  [0x34] = '.',  [0x35] = '/',  [0x37] = '*',  [0x39] = ' ',
};

static const char layout_shifted[LAYOUT_SIZE] = {
    [0x01] = 0x1b, [0x02] = '!',  [0x03] = '@',  [0x04] = '#',  [0x05] = '$', [0x06] = '%',
    [0x07] = '^',  [0x08] = '&',  [0x09] = '*',  [0x0a] = '(',  [0x0b] = ')', [0x0c] = '_',
    [0x0d] = '+',  [0x0e] = '\b', [0x0f] = '\t', [0x10] = 'Q',  [0x11] = 'W', [0x12] = 'E',
    [0x13] = 'R',  [0x14] = 'T',  [0x15] = 'Y',  [0x16] = 'U',  [0x17] = 'I', [0x18] = 'O',
    [0x19] = 'P',  [0x1a] = '{',  [0x1b] = '}',  [0x1c] = '\n', [0x1e] = 'A', [0x1f] = 'S',
    [0x20] = 'D',  [0x21] = 'F',  [0x22] = 'G',  [0x23] = 'H',  [0x24] = 'J', [0x25] = 'K',
    [0x26] = 'L',  [0x27] = ':',  [0x28] = '"',  [0x29] = '~',  [0x2b] = '|', [0x2c] = 'Z',
    [0x2d] = 'X',  [0x2e] = 'C',  [0x2f] = 'V',  [0x30] = 'B',  [0x31] = 'N', [0x32] = 'M',
    [0x33] = '<',  [0x34] = '>',  [0x35] = '?',  [0x37] = '*',  [0x39] = ' ',
};

void scancode_decoder_init(struct scancode_decoder *decoder)
{
    *decoder = (struct scancode_decoder){0};
}

static bool is_letter(char c)
{
    return c >= 'a' && c <= 'z';
}

static uint8_t modifiers_of(const struct scancode_decoder *d)
{
    uint8_t modifiers = 0;
    if (d->left_shift || d->right_shift) {
        modifiers |= KEY_MOD_SHIFT;
    }
    if (d->left_ctrl || d->right_ctrl) {
        modifiers |= KEY_MOD_CTRL;
    }
    if (d->left_alt || d->right_alt) {
        modifiers |= KEY_MOD_ALT;
    }
    if (d->caps_lock) {
        modifiers |= KEY_MOD_CAPS_LOCK;
    }
    return modifiers;
}

/* Update the modifier state for a press or release of `key`. */
static void track_modifiers(struct scancode_decoder *d, uint16_t key, bool pressed)
{
    switch (key) {
    case KEY_LEFT_SHIFT:
        d->left_shift = pressed;
        break;
    case KEY_RIGHT_SHIFT:
        d->right_shift = pressed;
        break;
    case KEY_LEFT_CTRL:
        d->left_ctrl = pressed;
        break;
    case KEY_RIGHT_CTRL:
        d->right_ctrl = pressed;
        break;
    case KEY_LEFT_ALT:
        d->left_alt = pressed;
        break;
    case KEY_RIGHT_ALT:
        d->right_alt = pressed;
        break;
    case KEY_CAPS_LOCK:
        /* A held key repeats its make code with no break in between, so
         * toggle only on the first make after a release. */
        if (pressed && !d->caps_lock_held) {
            d->caps_lock = !d->caps_lock;
        }
        d->caps_lock_held = pressed;
        break;
    default:
        break;
    }
}

/* The character a press of `key` types with `modifiers`, or 0. */
static char character_for(uint16_t key, uint8_t modifiers)
{
    if (key == KEY_KEYPAD_ENTER) {
        return '\n';
    }
    if (key == (SCANCODE_EXTENDED | 0x35u)) {
        return '/'; /* keypad / */
    }
    if (key == 0x4au) {
        return '-'; /* keypad - */
    }
    if (key == 0x4eu) {
        return '+'; /* keypad + */
    }
    if (key >= LAYOUT_SIZE) {
        return 0;
    }
    const char plain = layout_plain[key];
    if ((modifiers & KEY_MOD_CTRL) != 0) {
        /* Ctrl+letter is the control character: Ctrl+A is 0x01. */
        return is_letter(plain) ? (char)(plain - 'a' + 1) : 0;
    }
    bool shifted = (modifiers & KEY_MOD_SHIFT) != 0;
    if (is_letter(plain) && (modifiers & KEY_MOD_CAPS_LOCK) != 0) {
        /* Caps Lock inverts Shift, for letters only. */
        shifted = !shifted;
    }
    return shifted ? layout_shifted[key] : plain;
}

/* The chord that a press or release of `key` completes, or 0. */
static uint8_t chord_for(struct scancode_decoder *d, uint16_t key, bool pressed, uint8_t modifiers)
{
    if (key == KEY_LEFT_SUPER || key == KEY_RIGHT_SUPER) {
        const bool alone = d->super && !d->super_used;
        d->super_used = d->super_used && d->super; /* a held key repeats its press */
        d->super = pressed;
        return !pressed && alone ? KEY_CODE_SUPER : 0;
    }
    const bool alt = (modifiers & KEY_MOD_ALT) != 0;
    if (d->switching && !alt) {
        d->switching = false;
        return KEY_CODE_ALT_TAB_END;
    }
    if (!pressed) {
        return 0;
    }
    if (d->super) {
        d->super_used = true;
        switch (key) {
        case KEY_UP:
            return KEY_CODE_SUPER_UP;
        case KEY_DOWN:
            return KEY_CODE_SUPER_DOWN;
        case KEY_LEFT:
            return KEY_CODE_SUPER_LEFT;
        case KEY_RIGHT:
            return KEY_CODE_SUPER_RIGHT;
        default:
            return key < LAYOUT_SIZE && is_letter(layout_plain[key])
                       ? (uint8_t)(KEY_CODE_SUPER_A + (layout_plain[key] - 'a'))
                       : 0;
        }
    }
    if (alt && key == KEY_TAB) {
        d->switching = true;
        return (modifiers & KEY_MOD_SHIFT) != 0 ? KEY_CODE_ALT_TAB_BACK : KEY_CODE_ALT_TAB;
    }
    return alt && key == KEY_F4 ? KEY_CODE_ALT_F4 : 0;
}

bool scancode_decode(struct scancode_decoder *decoder, uint8_t byte, struct key_event *event)
{
    if (decoder->pause_remaining > 0) {
        decoder->pause_remaining--;
        if (decoder->pause_remaining > 0) {
            return false;
        }
        *event = (struct key_event){
            .key = KEY_PAUSE,
            .pressed = true,
            .modifiers = modifiers_of(decoder),
            .character = 0,
        };
        return true;
    }

    switch (byte) {
    case 0x00: /* key detection error or buffer overrun */
    case 0xff:
    case 0xfa: /* acknowledge */
    case 0xfe: /* resend */
    case 0xee: /* echo */
        decoder->prefix = 0;
        return false;
    case PREFIX_EXTENDED:
        decoder->prefix = PREFIX_EXTENDED;
        return false;
    case PREFIX_PAUSE:
        decoder->prefix = 0;
        decoder->pause_remaining = PAUSE_SEQUENCE_REST;
        return false;
    default:
        break;
    }

    const bool pressed = (byte & BREAK_BIT) == 0;
    uint16_t key = byte & (uint8_t)~BREAK_BIT;
    if (decoder->prefix == PREFIX_EXTENDED) {
        key |= SCANCODE_EXTENDED;
    }
    decoder->prefix = 0;

    track_modifiers(decoder, key, pressed);
    const uint8_t modifiers = modifiers_of(decoder);
    const uint8_t chord = chord_for(decoder, key, pressed, modifiers);
    *event = (struct key_event){
        .key = key,
        .pressed = pressed,
        .modifiers = modifiers,
        .character = pressed && chord == 0 ? character_for(key, modifiers) : 0,
        .chord = chord,
    };
    return true;
}

uint8_t scancode_typed_byte(const struct key_event *event)
{
    if (event->chord != 0 || !event->pressed) {
        return event->chord;
    }
    const uint8_t shift =
        (event->modifiers & KEY_MOD_SHIFT) != 0 ? KEY_CODE_SHIFT - KEY_CODE_UP : 0;
    switch (event->key) {
    case KEY_UP:
        return KEY_CODE_UP + shift;
    case KEY_DOWN:
        return KEY_CODE_DOWN + shift;
    case KEY_LEFT:
        return KEY_CODE_LEFT + shift;
    case KEY_RIGHT:
        return KEY_CODE_RIGHT + shift;
    case KEY_HOME:
        return KEY_CODE_HOME + shift;
    case KEY_END:
        return KEY_CODE_END + shift;
    case KEY_DELETE:
        return KEY_CODE_DELETE + shift;
    case KEY_PAGE_UP:
        return KEY_CODE_PAGE_UP + shift;
    case KEY_PAGE_DOWN:
        return KEY_CODE_PAGE_DOWN + shift;
    default:
        return (uint8_t)event->character;
    }
}
