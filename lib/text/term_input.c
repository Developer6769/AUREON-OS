/*
 * lib/text/term_input.c - Terminal bytes to shell keys. See term_input.h.
 */
#include "lib/text/term_input.h"

#include "lib/text/key_codes.h"

#include <stdbool.h>
#include <stdint.h>

enum {
    PLAIN,
    AFTER_ESC, /* ESC */
    AFTER_CSI, /* ESC [ , digits maybe */
    AFTER_SS3, /* ESC O */
};

void term_input_init(struct term_input *input)
{
    *input = (struct term_input){.state = PLAIN};
}

static bool emit(char value, char *key)
{
    *key = value;
    return true;
}

/* The key for ESC [ <parameter> ~. */
static bool tilde_key(uint8_t parameter, char *key)
{
    switch (parameter) {
    case 1:
    case 7:
        return emit((char)KEY_CODE_HOME, key);
    case 3:
        return emit((char)KEY_CODE_DELETE, key);
    case 4:
    case 8:
        return emit((char)KEY_CODE_END, key);
    case 5:
        return emit((char)KEY_CODE_PAGE_UP, key);
    case 6:
        return emit((char)KEY_CODE_PAGE_DOWN, key);
    default:
        return false; /* Insert, function keys: nothing */
    }
}

/* The key for a final letter of ESC [ x or ESC O x. */
static bool letter_key(uint8_t letter, char *key)
{
    switch (letter) {
    case 'A':
        return emit((char)KEY_CODE_UP, key);
    case 'B':
        return emit((char)KEY_CODE_DOWN, key);
    case 'C':
        return emit((char)KEY_CODE_RIGHT, key);
    case 'D':
        return emit((char)KEY_CODE_LEFT, key);
    case 'H':
        return emit((char)KEY_CODE_HOME, key);
    case 'F':
        return emit((char)KEY_CODE_END, key);
    default:
        return false;
    }
}

static bool plain(struct term_input *input, uint8_t byte, char *key)
{
    const bool after_cr = input->last_was_cr;
    input->last_was_cr = byte == '\r';
    switch (byte) {
    case '\r':
        return emit('\n', key);
    case '\n':
        return after_cr ? false : emit('\n', key); /* the LF of CR LF */
    case 0x7f:
    case '\b':
        return emit('\b', key);
    case TERM_INPUT_ESC:
        input->state = AFTER_ESC;
        return false;
    default:
        if (byte >= 0x80) {
            return false; /* not ASCII: no key */
        }
        return emit((char)byte, key);
    }
}

bool term_input_feed(struct term_input *input, uint8_t byte, char *key)
{
    switch (input->state) {
    case AFTER_ESC:
        if (byte == '[') {
            input->state = AFTER_CSI;
            input->parameter = 0;
            return false;
        }
        if (byte == 'O') {
            input->state = AFTER_SS3;
            return false;
        }
        /* The ESC was a key of its own; then this byte. */
        input->state = PLAIN;
        if (byte == TERM_INPUT_ESC) {
            input->state = AFTER_ESC;
            return emit(TERM_INPUT_ESC, key);
        }
        if (plain(input, byte, &input->pending_key)) {
            input->pending = true;
        }
        return emit(TERM_INPUT_ESC, key);
    case AFTER_CSI:
        if (byte >= '0' && byte <= '9') {
            input->parameter = (uint8_t)(input->parameter * 10 + (byte - '0'));
            return false;
        }
        if (byte == ';') {
            return false; /* modifiers: ignored */
        }
        input->state = PLAIN;
        if (byte == '~') {
            return tilde_key(input->parameter, key);
        }
        return letter_key(byte, key);
    case AFTER_SS3:
        input->state = PLAIN;
        return letter_key(byte, key);
    default:
        return plain(input, byte, key);
    }
}

bool term_input_take(struct term_input *input, char *key)
{
    if (!input->pending) {
        return false;
    }
    input->pending = false;
    return emit(input->pending_key, key);
}

bool term_input_idle(struct term_input *input, char *key)
{
    if (input->state != AFTER_ESC) {
        return false;
    }
    input->state = PLAIN;
    return emit(TERM_INPUT_ESC, key);
}
