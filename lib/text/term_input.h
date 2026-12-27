/*
 * lib/text/term_input.h - Turning what a terminal sends over a serial line into
 * the keys the shell reads (lib/text/key_codes.h).
 *
 * Enter arrives as CR (or LF, or CR LF), Backspace as DEL or BS, and the
 * editing keys as VT100/xterm escape sequences (ESC [ A, ESC [ 3 ~,
 * ESC O H, ...). A lone ESC is a key too: it is held until the next byte
 * shows it does not start a sequence, or until term_input_idle() says no
 * byte followed.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_term_input.c).
 */
#ifndef AUREON_LIB_TERM_INPUT_H
#define AUREON_LIB_TERM_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#define TERM_INPUT_ESC 0x1b

struct term_input {
    uint8_t state;
    uint8_t parameter;
    bool last_was_cr;
    bool pending; /* a key held back (below) */
    char pending_key;
};

void term_input_init(struct term_input *input);

/* Feed one byte; true with a key in *key if one is complete. Call
 * term_input_take() after each true to collect a second key if any. */
bool term_input_feed(struct term_input *input, uint8_t byte, char *key);

/* A key left over from the last feed (an ESC followed by a plain
 * character gives both). */
bool term_input_take(struct term_input *input, char *key);

/* No byte arrived for a while: a held ESC is a key on its own. */
bool term_input_idle(struct term_input *input, char *key);

#endif /* AUREON_LIB_TERM_INPUT_H */
