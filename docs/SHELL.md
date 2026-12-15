# Shell

Boot ends in a small interactive shell: it reads lines from the PS/2
keyboard (see [KEYBOARD.md](KEYBOARD.md)), runs built-in commands, and
writes to the serial port and the screen (see
[FRAMEBUFFER.md](FRAMEBUFFER.md)). It runs in the kernel, with no processes
or system calls yet, so it is a tool for looking at the kernel rather than
an environment for programs. The user-mode shell comes with Milestone 0.10.

| Component | Status |
|-----------|--------|
| Argument splitting with quotes (`lib/args.c`) | **Implemented and unit-tested** |
| Line editing, command table (`kernel/shell.c`) | **Implemented and verified by a typed session in QEMU** |
| History, Tab completion, cursor movement | Planned |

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

| Command | Output |
|---------|--------|
| `help` | The commands, with their arguments and a summary |
| `echo [text ...]` | The arguments, separated by one space |
| `version` | `AUREON OS 0.1.0-dev` |
| `uptime` | Time since the timer started, to 1/100 s, from the tick count and the PIT's real tick length (10000151 ns, see [TIMER.md](TIMER.md)) |
| `mem` | Free and tracked physical memory, and the heap's live allocations, bytes in use and size. "Tracked" includes the reserved holes below the top of RAM |
| `stats` | Timer ticks, key events (presses and releases), keys dropped because the keyboard queue was full, spurious IRQs |

Commands that take no arguments refuse them (`uptime: too many arguments`);
an unknown name gives `unknown command: <name> (type 'help' for a list)`.

## Line editing

- Printable characters are added to the line and echoed.
- **Backspace** deletes the last character and erases it on the terminal
  with backspace, space, backspace.
- **Enter** runs the line; an empty line runs nothing.
- **Ctrl+C** abandons the line, printing `^C`.
- Lines are at most 120 characters; more are ignored. Other control
  characters are ignored.

Between keys the CPU sleeps with `sti; hlt`, checking the keyboard queue
with interrupts disabled first, so no key can be missed (see
[KEYBOARD.md](KEYBOARD.md)).

## Arguments (`lib/args.c`)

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

`make test` types a whole session into the shell through the QEMU monitor
and checks every line of output:

| Typed | Checks |
|-------|--------|
| `help` | All six lines, exactly |
| `echo Hellp`, Backspace, `o, World!` | Shift, a shifted digit, punctuation, the Backspace correction |
| `echo "a  b"   c` | Quoting keeps two spaces; separators collapse |
| `version`, `uptime`, `mem`, `stats` | Each output's format; no keys dropped |
| `uptime now` | `uptime: too many arguments` |
| `reboot` | The unknown-command message |
| `echo "oops` | `error: unterminated quote` |
| `version`, Ctrl+C | `^C`, and nothing runs |
| Enter, then `echo done` | An empty line runs nothing |
| `help`, Enter, `echo scrolled` | Enough output to scroll the screen by one row |

The test matches each line as a terminal would show it, applying the
backspaces. Removing the argument-count check on purpose made the test fail
waiting for `uptime: too many arguments`.

After the session the test takes a screenshot and reads the text on it. It
must be the same as the serial output, with the cursor right after the last
prompt (see [FRAMEBUFFER.md](FRAMEBUFFER.md)).

## Known limitations

- **No history, completion or cursor movement.** Arrow keys do nothing.
- **Built-in commands only.** There is nothing else to run until there are
  user processes.
