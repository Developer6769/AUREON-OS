/*
 * kernel/ui/console.c - The serial port and the screen together. See console.h.
 *
 * On screen, each character's color is chosen as it is written: red after
 * console_set_alert(true), green after console_set_prompt(true), otherwise
 * blue for a message's tag (see lib/text/line_style.h) and light gray for the
 * rest. Programs may color text with ANSI "select graphic rendition"
 * sequences (ESC [ n m: 0 resets, 30-37 and 90-97 set the color, 1 makes
 * the next 30-37 bright, 39 is the default color): the screen draws them,
 * the serial port passes them on to its terminal, and output captured for
 * a file leaves them out.
 */
#include "kernel/ui/console.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/smp.h"
#include "arch/x86_64/spinlock.h"
#include "drivers/serial/uart16550.h"
#include "drivers/video/fb_console.h"
#include "kernel/panic.h"
#include "lib/format.h"
#include "lib/text/line_style.h"

#include <stdbool.h>
#include <stddef.h>

static bool alert = false;
static bool prompt = false;
static struct line_styler styler = {.line_start = true, .in_tag = false};

/* While capturing, text goes here instead of out. */
static char *capture_buffer;
static size_t capture_size, capture_used;
static bool capture_overflow;

/* An escape sequence being read: ESC, then '[', parameters, a letter. */
enum escape_state { ESCAPE_NONE, ESCAPE_STARTED, ESCAPE_PARAMETERS };
static enum escape_state escape;
static char escape_text[16];
static size_t escape_length;
static int ansi_color = -1; /* 0-15, or -1 for none */
static bool ansi_bright;
/* The color text goes back to on a reset (the color command): 0-15, or
 * -1 for the console's own. Set with "ESC [ = n m" (16: none), which the
 * console understands and passes on to the serial port. */
static int base_color = -1;

/* Apply "ESC [ params m" (or "ESC [ = n m": the base color). */
static void select_rendition(void)
{
    unsigned int value = 0;
    bool any = false;
    if (escape_length > 2 && escape_text[2] == '=') {
        for (size_t i = 3; i < escape_length && escape_text[i] >= '0' && escape_text[i] <= '9';
             i++) {
            value = value * 10 + (unsigned int)(escape_text[i] - '0');
        }
        base_color = value < 16 ? (int)value : -1;
        ansi_color = base_color;
        ansi_bright = false;
        return;
    }
    for (size_t i = 2; i < escape_length; i++) {
        const char c = escape_text[i];
        if (c >= '0' && c <= '9') {
            value = value * 10 + (unsigned int)(c - '0');
            any = true;
            continue;
        }
        /* ';' or the final 'm': one parameter done ("ESC[m" is 0). */
        if (!any || value == 0) {
            ansi_color = base_color;
            ansi_bright = false;
        } else if (value == 1) {
            ansi_bright = true;
        } else if (value == 22) {
            ansi_bright = false;
        } else if (value >= 30 && value <= 37) {
            ansi_color = (int)(value - 30) + (ansi_bright ? 8 : 0);
        } else if (value >= 90 && value <= 97) {
            ansi_color = (int)(value - 90) + 8;
        } else if (value == 39) {
            ansi_color = base_color;
        }
        value = 0;
        any = false;
    }
}

/* Whether `c` belongs to an escape sequence (and was handled as one). */
static bool in_escape(char c)
{
    if (escape == ESCAPE_NONE && c != 0x1b) {
        return false;
    }
    if (escape == ESCAPE_NONE) {
        escape = ESCAPE_STARTED;
        escape_length = 0;
    } else if (escape == ESCAPE_STARTED) {
        escape = c == '[' ? ESCAPE_PARAMETERS : ESCAPE_NONE;
    }
    if (escape_length < sizeof escape_text) {
        escape_text[escape_length++] = c;
    }
    const bool final = escape == ESCAPE_PARAMETERS && c >= 0x40 && c <= 0x7e && escape_length > 2;
    if (escape == ESCAPE_NONE || final) {
        if (final && c == 'm' && escape_length < sizeof escape_text) {
            select_rendition();
        }
        escape = ESCAPE_NONE;
        /* The terminal gets the sequence; a file does not. */
        if (capture_buffer == NULL) {
            for (size_t i = 0; i < escape_length; i++) {
                uart16550_putc(escape_text[i]);
            }
        }
    }
    return true;
}

/* One character; the callers keep other threads out. */
static void put(char c)
{
    if (in_escape(c)) {
        return;
    }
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
    } else if (ansi_color >= 0) {
        color = (enum fb_console_color)(FB_CONSOLE_ANSI + ansi_color);
    } else if (style == LINE_STYLE_TAG) {
        color = FB_CONSOLE_TAG;
    }
    fb_console_set_color(color);
    uart16550_putc(c);
    fb_console_putc(c);
}

/*
 * Threads and CPUs share the console: each call's text goes out whole.
 * Two writers go on without the lock: a panic (it stops the other CPUs),
 * and an exception that struck this CPU inside the console, such as a
 * fault in the framebuffer, whose report must still get out; the writer
 * it interrupted cannot go on meanwhile.
 */
static struct spinlock console_lock = SPINLOCK_INIT("console: lock taken twice on one CPU");

#define HELD_INTERRUPTS 1u /* interrupts were on */
#define HELD_LOCK       2u /* this call took the lock */

static unsigned int lock(void)
{
    const unsigned int held = cpu_interrupts_save() ? HELD_INTERRUPTS : 0;
    if (panic_running() || atomic_load_u32(&console_lock.owner) == smp_cpu_index() + 1) {
        return held;
    }
    spin_lock_irqs_off(&console_lock);
    return held | HELD_LOCK;
}

static void unlock(unsigned int held)
{
    if ((held & HELD_LOCK) != 0) {
        spin_unlock_irqs_off(&console_lock);
    }
    cpu_interrupts_restore((held & HELD_INTERRUPTS) != 0);
}
void console_putc(char c)
{
    const unsigned int held = lock();
    put(c);
    unlock(held);
}

void console_write(const char *str)
{
    if (str == NULL) {
        return;
    }
    const unsigned int held = lock();
    for (const char *p = str; *p != '\0'; p++) {
        put(*p);
    }
    unlock(held);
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
    const unsigned int held = lock();
    capture_buffer = buffer;
    capture_size = size;
    capture_used = 0;
    capture_overflow = false;
    unlock(held);
}

size_t console_capture_end(bool *overflow)
{
    const unsigned int held = lock();
    const size_t used = capture_used;
    *overflow = capture_overflow;
    capture_buffer = NULL;
    unlock(held);
    return used;
}

int console_base_color(void)
{
    return base_color;
}

void console_reset_color(void)
{
    const unsigned int held = lock();
    if (ansi_color != base_color || ansi_bright) {
        uart16550_write("\x1b[0m");
    }
    ansi_color = base_color;
    ansi_bright = false;
    unlock(held);
}

void console_clear(void)
{
    const unsigned int held = lock();
    ansi_color = base_color; /* a clean slate, in the chosen color */
    ansi_bright = false;
    uart16550_write("\x1b[2J\x1b[H");
    fb_console_clear();
    line_styler_init(&styler);
    unlock(held);
}

void console_move_cursor(uint32_t x, uint32_t y)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    const unsigned int held = lock();
    uart16550_write("\x1b[");
    format_dec_u64(number, sizeof number, (uint64_t)y + 1);
    uart16550_write(number);
    uart16550_putc(';');
    format_dec_u64(number, sizeof number, (uint64_t)x + 1);
    uart16550_write(number);
    uart16550_putc('H');
    fb_console_move_cursor(x, y);
    unlock(held);
}

void console_scroll_view(int32_t delta)
{
    fb_console_scroll_view(delta);
}
