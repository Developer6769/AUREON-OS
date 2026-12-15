/*
 * kernel/console.h - Where the shell's text goes: the serial port and, when
 * there is one, the screen.
 *
 * Every character goes to the serial port, exactly as before the screen
 * existed, so the serial log stays the record of a session. When the
 * framebuffer console is up, the same characters are drawn on screen too.
 */
#ifndef AUREON_KERNEL_CONSOLE_H
#define AUREON_KERNEL_CONSOLE_H

/* Write one character. */
void console_putc(char c);

/* Write a NUL-terminated string. */
void console_write(const char *str);

#endif /* AUREON_KERNEL_CONSOLE_H */
