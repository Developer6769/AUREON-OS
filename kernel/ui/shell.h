/*
 * kernel/ui/shell.h - A minimal interactive shell.
 *
 * Reads lines from the keyboard with the line editor (lib/text/line_editor.h:
 * cursor movement, history with Up and Down, Tab to complete a command
 * name, Ctrl+C to abandon a line), splits them into arguments (see
 * lib/text/args.h) and runs built-in commands.
 * Output goes to the console, serial and screen. Type `help` for the list
 * of commands. Lines are at most LINE_EDITOR_MAX characters.
 */
#ifndef AUREON_KERNEL_SHELL_H
#define AUREON_KERNEL_SHELL_H

#include "drivers/rtc/rtc.h"

#include <stdbool.h>

#define SHELL_ARGS_MAX 16

/* Run the shell forever. Needs the keyboard (keyboard_init() succeeded) and
 * the timer. Sleeps between keys with interrupts enabled. */
__attribute__((noreturn)) void shell_run(void);

/* Run one command line, which is modified in place. */
void shell_execute(char *line);

/* The time in the zone the shell has (command `timezone`), and the zone's short
 * name; false if the clock holds no valid date. */
bool shell_local_time(struct rtc_date *date, const char **abbreviation);

/* The shell's current directory, a canonical path (see lib/fs/path.h). */
const char *shell_cwd(void);

#endif /* AUREON_KERNEL_SHELL_H */
