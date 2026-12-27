/*
 * kernel/ui/console.h - Where the kernel's text goes: the serial port and, when
 * there is one, the screen.
 *
 * Every character goes to the serial port, so the serial log stays the full
 * record of a boot. Once the framebuffer console is up (see
 * drivers/video/fb_console.h), the same characters are drawn on screen too:
 * the boot log from then on, the shell, and any fatal error report.
 */
#ifndef AUREON_KERNEL_CONSOLE_H
#define AUREON_KERNEL_CONSOLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Write one character. */
void console_putc(char c);

/* Write a NUL-terminated string. NULL writes nothing. */
void console_write(const char *str);

/*
 * Draw the text written from now on in red (alert) or the normal color.
 * Exception reports and panics use it, so a fatal error stands out on
 * screen. It changes nothing on the serial port.
 */
void console_set_alert(bool alert);

/*
 * Draw the text written from now on in the prompt color, or (false) as
 * normal. Normal text still gets its tag, such as "[pci]", in the tag
 * color. Alert overrides both. Nothing changes on the serial port.
 */
void console_set_prompt(bool prompt);

/*
 * Clear the screen and put the cursor at its top left. The serial port gets
 * the ANSI sequence that does the same on a terminal, ESC [2J ESC [H.
 */
void console_clear(void);

/* Back to the default text color, as after "ESC [ 0 m": for a program
 * that ended in the middle of a colored stretch. */
void console_reset_color(void);

/* The base color (0-15), or -1 for the console's own; the color command
 * sets it by writing "ESC [ = n m". */
int console_base_color(void);

/*
 * Until console_capture_end(), keep the text written (by any thread) in
 * `buffer` instead of showing it; past `size` bytes it is dropped. Returns
 * the bytes kept, and whether any were dropped. Clearing the screen and
 * moving the cursor still act on the screen.
 */
void console_capture_begin(char *buffer, size_t size);
size_t console_capture_end(bool *overflow);

/*
 * Put the cursor at column x, row y, from 0 (clamped to the screen). The
 * serial port gets the ANSI sequence ESC [ y+1 ; x+1 H.
 */
void console_move_cursor(uint32_t x, uint32_t y);

/* Move the screen's view `delta` rows back into what scrolled off the top
 * (positive) or forward (negative). Writing returns it to the bottom. */
void console_scroll_view(int32_t delta);

#endif /* AUREON_KERNEL_CONSOLE_H */
