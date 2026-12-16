/*
 * kernel/console.c - The serial port and the screen together. See console.h.
 *
 * On screen, each character's color is chosen as it is written: red after
 * console_set_alert(true), green after console_set_prompt(true), otherwise
 * blue for a message's tag (see lib/line_style.h) and light gray for the
 * rest.
 */
#include "kernel/console.h"

#include "arch/x86_64/cpu.h"
#include "drivers/serial/uart16550.h"
#include "drivers/video/fb_console.h"
#include "lib/format.h"
#include "lib/line_style.h"

#include <stdbool.h>
#include <stddef.h>

static bool alert = false;
static bool prompt = false;
static struct line_styler styler = {.line_start = true, .in_tag = false};

/* While capturing, text goes here instead of out. */
static char *capture_buffer;
static size_t capture_size, capture_used;
static bool capture_overflow;

/* One character; the callers keep other threads out. */
static void put(char c)
{
    if (capture_buffer != NULL) {
        if (capture_used < capture_size) {
            capture_buffer[capture_used++] = c;
        } else {
            capture_overflow = true;
        }
        return;
    }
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

/* Threads share the console: each call's text goes out whole. */
void console_putc(char c)
{
    const bool enabled = cpu_interrupts_save();
    put(c);
    cpu_interrupts_restore(enabled);
}

void console_write(const char *str)
{
    if (str == NULL) {
        return;
    }
    const bool enabled = cpu_interrupts_save();
    for (const char *p = str; *p != '\0'; p++) {
        put(*p);
    }
    cpu_interrupts_restore(enabled);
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

void console_capture_begin(char *buffer, size_t size)
{
    const bool enabled = cpu_interrupts_save();
    capture_buffer = buffer;
    capture_size = size;
    capture_used = 0;
    capture_overflow = false;
    cpu_interrupts_restore(enabled);
}

size_t console_capture_end(bool *overflow)
{
    const bool enabled = cpu_interrupts_save();
    const size_t used = capture_used;
    *overflow = capture_overflow;
    capture_buffer = NULL;
    cpu_interrupts_restore(enabled);
    return used;
}

void console_clear(void)
{
    const bool enabled = cpu_interrupts_save();
    uart16550_write("\x1b[2J\x1b[H");
    fb_console_clear();
    line_styler_init(&styler);
    cpu_interrupts_restore(enabled);
}

void console_move_cursor(uint32_t x, uint32_t y)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    const bool enabled = cpu_interrupts_save();
    uart16550_write("\x1b[");
    format_dec_u64(number, sizeof number, (uint64_t)y + 1);
    uart16550_write(number);
    uart16550_putc(';');
    format_dec_u64(number, sizeof number, (uint64_t)x + 1);
    uart16550_write(number);
    uart16550_putc('H');
    fb_console_move_cursor(x, y);
    cpu_interrupts_restore(enabled);
}

void console_scroll_view(int32_t delta)
{
    fb_console_scroll_view(delta);
}
