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
#define KEY_CODE_SUPER     0x89 /* the key with the logo, left or right */

#endif /* AUREON_LIB_KEY_CODES_H */
