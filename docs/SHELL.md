# Shell

Boot ends in a small interactive shell: it reads lines from the PS/2
keyboard (see [KEYBOARD.md](hardware/KEYBOARD.md)), runs built-in commands, and
writes to the serial port and the screen (see
[FRAMEBUFFER.md](hardware/FRAMEBUFFER.md)). It runs in the kernel, with no processes
or system calls yet, so it is a tool for looking at the kernel rather than
an environment for programs. The user-mode shell comes with Milestone 0.10.

| Component | Status |
|-----------|--------|
| Argument splitting with quotes (`lib/text/args.c`) | **Implemented and unit-tested** |
| Line editing, history and Tab completion (`lib/text/line_editor.c`) | **Implemented and unit-tested** |
| Command table (`kernel/ui/shell.c`) | **Implemented and verified by a typed session in QEMU** |

## Using it

Run `make run-gui` and type into the QEMU window; the output appears there
and in the terminal. (With `make run` there is no window, and what you type
goes to the serial port, which the kernel does not read.)

```
[shell] AUREON OS shell; type 'help' for commands
aureon> help
  help            list the commands
  echo [text ...] print the arguments
  version         print the kernel version
  uptime          time since the timer started
  mem             physical memory and heap use
  stats           interrupt and keyboard counters
  pci             list the PCI devices found at boot
  cpu             the processor: vendor, model, features
  date            the date and time from the CMOS clock
  history         the lines typed so far
  clear           clear the screen
  about           about this system
  reboot          restart the computer
  shutdown        power the computer off
aureon> echo "a  b"   c
a  b c
aureon> uptime
up 8.61 s (861 timer ticks)
aureon> mem
physical: 254896 KiB free of 261072 KiB tracked
heap: 0 allocations, 0 bytes used of 64 KiB
aureon> stats
timer ticks: 1013
key events: 143
keys dropped: 0
spurious IRQs: 0
```

Accounts: `passwd` gives root a password, `adduser alice` makes a user,
`login alice` becomes her (root needs no password for that) and `logout`
asks for the next one. The prompt is then `alice@aureon> `, and `$HOME` is
`/disk/home/alice`, or `/home/alice` without a FAT disk. `ls -l` shows owners
and permissions, `chmod 600 file` and root's `chown alice file` change them.
See [SECURITY.md](SECURITY.md#users-and-files). To go back to a machine
without passwords, root removes `/disk/etc/accounts` and restarts.

| Command | Output |
|---------|--------|
| `help` | The commands, with their arguments and a summary |
| `echo [text ...]` | The arguments, separated by one space |
| `version` | `AUREON OS 0.1.0-dev` |
| `uptime` | Time since the timer started, to 1/100 s, from the tick count and the PIT's real tick length (10000151 ns, see [TIMER.md](hardware/TIMER.md)) |
| `mem` | Free and tracked physical memory, and the heap's live allocations, bytes in use and size. "Tracked" includes the reserved holes below the top of RAM |
| `stats` | Timer ticks, key events (presses and releases), keys dropped because the keyboard queue was full, spurious IRQs |
| `pci` | The PCI functions found at boot: `bus:device.function vendor:device class` (see [PCI.md](hardware/PCI.md)) |
| `cpu` | The CPU's vendor and brand string, family, model and stepping, and which well-known features it has (from CPUID; `arch/x86_64/cpuid_decode.c`, unit-tested) |
| `date` | The date and time from the CMOS real-time clock, as `YYYY-MM-DD hh:mm:ss`. QEMU starts it at the host's time in UTC (`drivers/rtc/`, decoding unit-tested) |
| `history` | The lines in the history, oldest first, numbered |
| `clear` | Clears the screen and its scrollback; sends `ESC [2J ESC [H` to the serial port, which clears a terminal too |
| `about` | The OS's name and version, CPU, memory, screen, PCI device count and uptime |
| `reboot` | Restarts: the keyboard controller's reset line, then port 0xcf9, then a triple fault (`kernel/power/power.c`) |
| `shutdown` | Powers off with the ACPI sleep-state-5 write that QEMU, Bochs and VirtualBox accept; on other machines it says it could not and halts |

Commands that take no arguments refuse them (`uptime: too many arguments`);
an unknown name gives `unknown command: <name> (type 'help' for a list)`.

## Line editing (`lib/text/line_editor.c`)

| Key | Effect |
|-----|--------|
| Printable characters | Inserted at the cursor |
| Backspace | Deletes the character before the cursor |
| Delete | Deletes the character at the cursor |
| Left, Right | Move the cursor |
| Home or Ctrl+A, End or Ctrl+E | To the start or end of the line |
| Up, Down | Step through the 16 most recent lines, newest first; Down past the newest returns to the line being typed |
| Enter | Runs the whole line, wherever the cursor is; an empty line runs nothing |
| Ctrl+C | Abandons the line, printing `^C` |
| Tab | Completes the command name: see below |
| PageUp, PageDown | Move the screen's view half a screen back through earlier output, or forward; the next output returns it to the bottom. The last 500 rows that scrolled off are kept; `clear` empties them |
| Mouse wheel | At the prompt, 3 rows back or forward a notch, like PageUp and PageDown (a PS/2 mouse, or the vmmouse of QEMU and VMware; not USB mice yet). `help` ends with a reminder of both |

Lines are at most 120 characters; more are ignored, as are other control
characters. A line joins the history when Enter runs it, unless it is empty
or the same as the newest entry; an abandoned line does not.

Tab completes the first word, the command name, when the cursor is at its
end. With one matching command it completes the name and adds a space. With
several it extends the word to what they all start with, and if that adds
nothing it lists them on a line of their own, then draws the prompt and the
line again. On an empty line it lists every command:

```
aureon>
help  echo  version  uptime  mem  stats  pci  cpu  date  history  clear  about  reboot  shutdown
aureon> upt
```

Most names are unique from their first letter; `h` (help, history), `c`
(cpu, clear) and `s` (stats, shutdown) need a second.

The keyboard driver queues the editing keys as one-byte codes from 0x80 up
(`lib/text/key_codes.h`), next to the ASCII characters (see
[KEYBOARD.md](hardware/KEYBOARD.md)). The editor keeps the terminal showing the line
with only printable characters, `\b` (cursor left, no erase) and `\n`. After
an insertion or deletion it redraws from there to the end of the line,
blanks what was left over, and moves back. So it works the same on the
screen and on a serial terminal.

`tests/unit/test_line_editor.c` sends the editor's output to a simulated
terminal with those rules. After every key it checks that the terminal row
is exactly the line, with only blanks after it, and that the cursors match.
It covers each key, the length limit, history order, the 16-entry limit,
skipped repeats and the kept draft, completion (one match, several, a word
that starts another, no match, the cursor mid-word, the length limit), and
200000 random keys under the sanitizers. Not redrawing after an insertion
caused 43367 failures; not blanking leftover characters caused 187620; not
adding the space after a completion caused 11; not drawing the prompt again
after a listing caused 55250.

Between keys the shell sleeps on the `input_wait` queue
(`kernel/sched/waitq.h`), listed there before it checks the keyboard, so a key
that comes between the check and the sleep wakes it; its CPU runs other
threads meanwhile.

## Arguments (`lib/text/args.c`)

`args_split()` splits the line in place: arguments are separated by spaces
and tabs, and double quotes group text, spaces included, into one argument
and are removed. `echo "a  b"c` gives `echo` and `a  bc`; `""` is an empty
argument. There is no escape character. An unterminated quote, or more than
16 arguments, is an error the shell reports (`error: unterminated quote`).

`tests/unit/test_args.c` (103 checks) covers blank lines, separators, quotes
in every position, empty arguments, both errors, and zero room for
arguments. Every input is a heap copy of exactly its length, so reading past
the end aborts under AddressSanitizer. Two deliberate bugs were caught:
always stepping past the character that ended an argument (AddressSanitizer
reported a heap buffer overflow, because at the end of the line that is the
terminating NUL), and treating quotes as ordinary characters (20 failures).

## Verification

`make test` types a whole session, in four parts, into the shell through the
QEMU monitor and checks every line of output:

| Typed | Checks |
|-------|--------|
| `help` | All seven lines, exactly |
| `echo Hellp`, Backspace, `o, World!` | Shift, a shifted digit, punctuation, the Backspace correction |
| `echo "a  b"   c` | Quoting keeps two spaces; separators collapse |
| `version`, `uptime`, `mem`, `stats` | Each output's format; no keys dropped |
| `uptime now` | `uptime: too many arguments` |
| `launch` | The unknown-command message |
| `echo "oops` | `error: unterminated quote` |
| `version`, Ctrl+C | `^C`, and nothing runs |
| Enter, then `echo done` | An empty line runs nothing |
| Up, Enter | The last line runs again |
| `echo wrld`, Left three times, `o`, End, `!` | Insertion in the middle: `echo world!` |
| Up twice, Home, Delete four times, `echo all` | A recalled line rewritten at its start: `echo all done` |
| Tab on an empty line, `upt`, Tab | All seven commands listed, then `uptime` completed |
| `v`, Tab | `version` completed |
| `p`, Tab | `pci` completed; the six q35 functions listed |
| `help`, Enter, `echo scrolled` | More output, so the screen has scrolled well past the boot log |

The test matches each line as a terminal shows it: a backspace moves the
cursor left and characters overwrite what is there. Removing the
argument-count check on purpose made the test fail waiting for
`uptime: too many arguments`; making the keyboard drop the editing keys made
it fail at the Up step.

After the session the test takes a screenshot and reads the text on it. It
must be the same as the serial output, with the cursor right after the last
prompt (see [FRAMEBUFFER.md](hardware/FRAMEBUFFER.md)).

## Known limitations

- **Completion for command names only.** Tab does nothing in arguments.
- **Wrapped lines on serial.** On screen, Left and Backspace work back across
  a line longer than the screen is wide. On a serial terminal `\b` usually
  stops at the left edge, so editing a wrapped line there can look wrong.
- **History lasts until reboot.** It is kept in memory only.
- **Built-in commands first.** A name that is a built-in command runs the
  built-in, even where `/bin` has a program of the same name (`ls`, `cat`,
  `echo` and others); `/bin/ls` runs the program.

## The shell in user space (`user/system/sh.c`)

`sh` (or `/sbin/init`, which starts it) is a second shell, a ring 3
program. It reads lines from standard input and runs programs from `/bin`
and `/sbin`:

- `a | b | c` (up to 8), `< file`, `> file`, `>> file`, `&` at the end,
  `;` between commands, `&&` and `||`, `'single'` and `"double"` quotes, `$NAME`,
  `${NAME}`, `$?`;
- `NAME=value` sets a variable; every variable goes into the environment of
  the programs it starts (it starts with its own environment);
- `*`, `?` and `[a-z]` in the last part of a path stand for the files that match
  (unless the word has quotes), `~` for the home directory;
- built in: `cd [folder|-]`, `pwd`, `exit [n]`, `set`, `unset`, `export`,
  `wait [id]`, `jobs`, `kill id`, `history`, `clear`, `source file`, `help`.

`sh -c "line"` runs one line, `sh file [words]` a file's lines, with the words as
`$1` to `$9` (no `if` or loops). Lines are typed as in the kernel shell: arrows,
Home, End, the last 16 lines with Up, and Tab for commands and paths. The prompt
shows the directory.

In a terminal of `desk`, Ctrl+C ends the program that runs and what is left of the
line (`$?` is 130). Without `desk`, Ctrl+C ends `sh`, not the program `sh` waits
for, which keeps running (`kill` it from `sh`, or `kill` in the kernel shell).
