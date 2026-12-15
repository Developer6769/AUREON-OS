/*
 * kernel/shell.h - A minimal interactive shell.
 *
 * Reads lines from the keyboard, echoing what is typed to the serial port,
 * splits them into arguments (see lib/args.h) and runs built-in commands.
 * Output goes to the serial port. Type `help` for the list of commands.
 *
 * Line editing: printable characters are added and echoed, Backspace
 * deletes the last one, Enter runs the line, Ctrl+C abandons it. Lines are
 * at most SHELL_LINE_MAX characters; further characters are ignored.
 */
#ifndef AUREON_KERNEL_SHELL_H
#define AUREON_KERNEL_SHELL_H

#define SHELL_LINE_MAX 120
#define SHELL_ARGS_MAX 16

/* Run the shell forever. Needs the keyboard (keyboard_init() succeeded) and
 * the timer. Sleeps between keys with interrupts enabled. */
__attribute__((noreturn)) void shell_run(void);

/* Run one command line, which is modified in place. */
void shell_execute(char *line);

#endif /* AUREON_KERNEL_SHELL_H */
