/*
 * kernel/console.c - The serial port and the screen together. See console.h.
 */
#include "kernel/console.h"

#include "drivers/serial/uart16550.h"
#include "drivers/video/fb_console.h"

#include <stdbool.h>
#include <stddef.h>

void console_putc(char c)
{
    uart16550_putc(c);
    fb_console_putc(c);
}

void console_write(const char *str)
{
    if (str == NULL) {
        return;
    }
    for (const char *p = str; *p != '\0'; p++) {
        console_putc(*p);
    }
}

void console_set_alert(bool alert)
{
    fb_console_set_color(alert ? FB_CONSOLE_ALERT : FB_CONSOLE_NORMAL);
}
