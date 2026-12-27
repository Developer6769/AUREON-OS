/*
 * kernel/ui/desktop.h - A graphical desktop over the framebuffer: an aurora
 * wallpaper, a top bar with the clock, icons for the programs and games,
 * and windows that overlap, move and resize (Files, System, Network,
 * Monitor, Tasks, Calendar, Themes). Driven by the keyboard and, where there
 * is one, the mouse. The text console is hidden meanwhile and comes
 * back as it was.
 */
#ifndef AUREON_KERNEL_DESKTOP_H
#define AUREON_KERNEL_DESKTOP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What the desktop needs from the shell that runs it. */
struct desktop_host {
    /* A typed key (KEY_CODE_* for arrows), without waiting. */
    bool (*poll_key)(char *key);
    /* The date and time as text, "" if unknown. */
    void (*clock)(char *text, size_t size);
    /* Run a shell command line on the text console. */
    void (*run)(const char *command);
    /* Edit the file at a full path. Not by a command line: a file's name may
     * hold quotes and pipes, and be another user's choice. */
    void (*edit)(const char *path);
    /* With nothing typed, how many timer ticks to sleep at most before
     * polling again (a key, a byte on the serial port or the mouse wakes
     * it sooner: kernel/sched/waitq.h). */
    uint64_t (*idle_ticks)(void);
};

/* Show the desktop until the user goes back to the shell (Esc or the
 * Terminal icon). False if there is no framebuffer or not enough memory. */
bool desktop_run(const struct desktop_host *host);

#endif /* AUREON_KERNEL_DESKTOP_H */
