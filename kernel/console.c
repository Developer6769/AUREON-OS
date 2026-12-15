/*
 * kernel/console.c - The serial port and the screen together. See console.h.
 *
 * On screen, each character's color is chosen as it is written: red after
 * console_set_alert(true), green after console_set_prompt(true), otherwise
 * blue for a message's tag (see lib/line_style.h) and light gray for the
 * rest.
 */
#include "kernel/console.h"

#include "drivers/serial/uart16550.h"
#include "drivers/video/fb_console.h"
#include "lib/line_style.h"

#include <stdbool.h>
#include <stddef.h>

static bool alert = false;
static bool prompt = false;
static struct line_styler styler = {.line_start = true, .in_tag = false};

void console_putc(char c)
{
    const enum line_style style = line_styler_next(&styler, c);
    enum fb_console_color color = FB_CONSOLE_NORMAL;
    if (alert) {
        color = FB_CONSOLE_ALERT;
    } else if (prompt) {
        color = FB_CONSOLE_PROMPT;
    } else if (style == LINE_STYLE_TAG) {
        color = FB_CONSOLE_TAG;
    }
    fb_console_set_color(color);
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

static void set_resting_color(void)
{
    /* The color the cursor shows until the next character. */
    fb_console_set_color(alert ? FB_CONSOLE_ALERT : prompt ? FB_CONSOLE_PROMPT : FB_CONSOLE_NORMAL);
}

void console_set_alert(bool on)
{
    alert = on;
    set_resting_color();
}

void console_set_prompt(bool on)
{
    prompt = on;
    set_resting_color();
}

void console_clear(void)
{
    uart16550_write("\x1b[2J\x1b[H");
    fb_console_clear();
    line_styler_init(&styler);
}

void console_scroll_view(int32_t delta)
{
    fb_console_scroll_view(delta);
}
