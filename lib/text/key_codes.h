/*
 * lib/text/key_codes.h - One-byte codes for keys that type no character.
 *
 * The keyboard queue carries bytes: ASCII characters (0x00-0x7f), and these
 * codes, 0x80 and up, for the editing keys a line editor understands. They
 * mean nothing to the serial port or the screen, so they are never printed.
 */
#ifndef AUREON_LIB_KEY_CODES_H
#define AUREON_LIB_KEY_CODES_H

#define KEY_CODE_UP        0x80
#define KEY_CODE_DOWN      0x81
#define KEY_CODE_LEFT      0x82
#define KEY_CODE_RIGHT     0x83
#define KEY_CODE_HOME      0x84
#define KEY_CODE_END       0x85
#define KEY_CODE_DELETE    0x86
#define KEY_CODE_PAGE_UP   0x87
#define KEY_CODE_PAGE_DOWN 0x88
/* Keys that act on windows. Super is the key with the logo. */
#define KEY_CODE_SUPER        0x89 /* alone: pressed and released */
#define KEY_CODE_SUPER_UP     0x8a /* with an arrow, in the order of the arrows above */
#define KEY_CODE_SUPER_DOWN   0x8b
#define KEY_CODE_SUPER_LEFT   0x8c
#define KEY_CODE_SUPER_RIGHT  0x8d
#define KEY_CODE_ALT_TAB      0x8e
#define KEY_CODE_ALT_TAB_BACK 0x8f /* with Shift */
#define KEY_CODE_ALT_TAB_END  0x90 /* Alt released after them */
#define KEY_CODE_ALT_F4       0x91
/* The editing keys with Shift, in the order of 0x80 to 0x88 above. */
#define KEY_CODE_SHIFT      0x92
#define KEY_CODE_SHIFT_LAST 0x9a
#define KEY_CODE_SUPER_A    0xa0 /* and the other letters after it, to 0xb9 */

#endif /* AUREON_LIB_KEY_CODES_H */
