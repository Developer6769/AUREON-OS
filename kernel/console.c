/*
 * kernel/console.c - The serial port and the screen together. See console.h.
 */
#include "kernel/console.h"

#include "drivers/serial/uart16550.h"
#include "drivers/video/fb_console.h"

void console_putc(char c)
{
    uart16550_putc(c);
    fb_console_putc(c);
}

void console_write(const char *str)
{
    for (const char *p = str; *p != '\0'; p++) {
        console_putc(*p);
    }
}
