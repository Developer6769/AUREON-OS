# System call ABI

How a ring 3 program calls the kernel. The numbers are stable: a number is
never reused for another call, and new calls take the next free number.
The source of truth is `kernel/process/syscall.h`; `user/lib/aureon.h` mirrors it for
programs.

## Calling convention

`int 0x80` with the call number in RAX and up to three arguments in RDI,
RSI and RDX. The result comes back in RAX; every other register is kept.
A call from ring 0 is refused with `-1`.

Pointers are checked before use: every byte must lie in the calling
program's user pages (writable ones for a buffer the kernel fills), or the
call fails with `-2` and touches nothing. Paths are NUL-terminated, at most
255 bytes, absolute or relative to the program's own working directory: its
spawner's when it started, then wherever its own `chdir` moves it.

## Calls

| # | Call | Arguments | Result |
|---|---|---|---|
| 0 | `exit` | status | does not return |
| 1 | `write` | buffer, length | prints to the console; `length` |
| 2 | `read_key` | | waits for a key; the key |
| 3 | `sleep` | milliseconds | 0 |
| 4 | `time` | | milliseconds since boot |
| 5 | `getpid` | | the program's id |
| 6 | `yield` | | 0 |
| 7 | `read_file` | path, buffer, size | bytes read from the file's start (at most `size`) |
| 8 | `write_file` | path, data, size | replaces the file (made if missing); `size` |
| 9 | `append_file` | path, data, size | adds to the file's end; `size` |
| 10 | `list` | path, buffer, size | a directory as `name\n` and `dir/\n` lines; bytes written |
| 11 | `poll_key` | | a key, or -1 if none is waiting |
| 12 | `clear` | | 0: the screen is cleared; -12 for a background program |
| 13 | `move_cursor` | x, y | 0; -12 for a background program |
| 14 | `screen_size` | | `columns << 16 \| rows` |
| 15 | `spawn` | path, argv, envp | starts the program file as a child, with environment `envp` (0: none) and the caller's standard input and output; its id |
| 16 | `wait` | id, ms | waits for a child to end; its exit status, 0 to 255. With `ms` not 0 it waits at most that long: -13 if the child still runs |
| 17 | `open` | path, mode | a descriptor: mode 0 read, 1 write (made if missing, emptied), 2 append (made if missing), 3 a directory (for `readdir`) |
| 18 | `close` | fd | 0 |
| 19 | `read` | fd, buffer, size | bytes read from where the last read ended; 0 at the end |
| 20 | `write_fd` | fd, data, size | adds to the file's end; `size` |
| 21 | `seek` | fd, offset | sets where the next `read` or `write_at` starts; `offset` |
| 22 | `chdir` | path | makes a directory the program's working directory; 0 |
| 23 | `getcwd` | buffer, size | the working directory and its NUL; its length |
| 24 | `stat` | path, out | two 64-bit words into `out`: the size, and 1 for a directory (0 for a file); 0 |
| 25 | `dup` | fd | a second descriptor (the lowest free) on the same open file: the two share one offset (a read or `seek` through either moves it for both); closing one leaves the other open |
| 26 | `readdir` | fd, buffer, size | a directory's next entry: its name (`dir/` for a directory) and NUL; its length, 0 after the last; -3 if it does not fit (the entry is kept) |
| 27 | `write_at` | fd, data, size | writes at the descriptor's offset over what is there, growing the file (a gap reads as zeros, up to 16 MiB); the offset moves past it; `size` |
| 28 | `spawn_io` | path, argv, io | like `spawn`; `io` points at `{envp, in_fd, out_fd}`: the child's standard input and output are copies of the caller's descriptors `in_fd` and `out_fd` (-1: the caller's own); its id |
| 29 | `pipe` | fds | two descriptors into the program's `fds[2]` (64-bit words): `fds[0]` reads what `fds[1]` writes; 0 |
| 30 | `kill` | id | ends a child program (it exits with 137); 0 |
| 31 | `read_in` | buffer, size | from standard input: a redirected file or pipe, or the keyboard (waits for a key, then takes the others waiting); bytes read, 0 at its end |
| 32 | `remove` | path | removes a file or an empty directory; 0 |
| 33 | `mkdir` | path | makes a directory; 0 |
| 34 | `mmap` | length | reserves `length` bytes (up to 64 MiB, rounded up to pages) of zeroed, writable, non-executable memory, each page given on first touch; its address; -3 for a bad length, -9 if the program has 16 regions already |
| 35 | `munmap` | address, length | gives back a whole region from `mmap` (the same length), freeing its pages; 0, or -3 if that is not one region |
| 36 | `connect` | host, port | a TCP connection to `host` (a name, looked up with DNS, or a dotted address); a descriptor for `read`, `write_fd` and `close`; -10 or -11 |
| 37 | `listen` | port | listens on TCP `port`; a descriptor for `accept` and `close`; -10 if the port is taken |
| 38 | `accept` | fd, read ms | waits for the next connection to the listened port; its descriptor. A `read` of it that gets nothing for `read ms` fails with -10 (0: it waits on) |
| 39 | `restrict` | own, children | gives up rights for good, for the program itself and for every program it starts: 1 changing files (`write_file`, `append_file`, `open` to write or append, `remove`, `mkdir`), 2 the network (`connect`, `listen`, `lookup`, `udp_open`, `ping`), 4 starting programs (`spawn`, `spawn_io`), 8 for a program of root's, the files that not every user may use (it is checked as a user who owns nothing), 16 taking the screen (`screen`); what is open stays usable; -3 for any other bit |
| 40 | `chmod` | path, mode | sets the permission bits (octal, at most 07777); -12 unless the caller owns it or is root; -118 on the disk, /proc and /dev, where they are fixed |
| 41 | `getuser` | name | the user id the program runs as (0: root); its name, padded with NULs, into 16 bytes unless `name` is 0 |
| 42 | `lookup` | name | the IPv4 address of a host (10.0.2.15 is 0x0a00020f); -10 if there is none |
| 43 | `udp_open` | port | holds a UDP port (0: any free one); a descriptor for `udp_send`, `udp_receive` and `close`; -10 if it is taken, is the DHCP client's (68), or programs hold 8 already |
| 44 | `udp_send` | fd, datagram | sends `size` bytes (at most 1472) to `address` and `port`; the size, or -10 |
| 45 | `udp_receive` | fd, datagram | waits at most `timeout_ms` (0: no limit) for a datagram, puts it in `data` (what is beyond `size` is dropped) and its sender in `address` and `port`; its size, or -10 |
| 46 | `ping` | echo | sends an ICMP echo request and waits for its reply; 0, or -10 if none came (or 8 are waited for already) |
| 47 | `timeout` | fd, ms | a `read` of connection `fd` that gets nothing for `ms` fails with -10 (0: it waits on); 0 |
| 48 | `screen` | size, keys | takes the whole screen; with `keys` 0 Ctrl+C ends the program, with 1 it is a key (3) for `event`, but ends it if pressed again before that was read, with 2 it is only ever a key (a locked screen); who has it can call again to change that; its width and height, two 64-bit words. -13 while something else has it. 0 as the address gives it back, and so does the program's end. -12 for a program that is not in front: the one the shell waits for, or started by it with every program between them still running |
| 49 | `draw` | picture | copies pixels to the screen; -12 without the screen, -3 if they would not all lie on it |
| 50 | `event` | event | waits for a key, the mouse or a pipe; 1, or 0 after the time; -12 without the screen |
| 51 | `ready` | fds | which of the pipe ends in the bits `fds` (bit n: descriptor n) would not make a `read`, or the `write_fd` of one byte, wait, in the same bits; -6 if one is not a pipe |
| 52 | `share` | length | a new region of zeroed memory, at most 8 MiB, that `spawn_shared` can hand on; its address. All its pages are there from the start and count for each program that has it; `munmap` gives it back; -9 without room, -3 for a bad length |
| 53 | `shared` | length | the address of the region the program was started with, its length into a 64-bit word; -3 if there is none (any more) |
| 54 | `spawn_shared` | path, argv, io | as `spawn_io`, with a fourth word in `io`: one of the caller's own shared regions, which the program then has too; -3 if it is not one |
| 55 | `power` | restart | turns the machine off, or restarts it if `restart` is not 0; -12 without the screen: only what the person at the machine is looking at may |
| 56 | `password` | text | 1 if it is the password of the user the program runs as, 0 a second later if not; with 0 as the address, whether there is one; -12 without the screen |

A picture is six 64-bit words: `pixels` (0x00RRGGBB, 32 bits each, row by
row), `stride` (pixels from one row to the next), `x`, `y`, `width`,
`height`. An event is eight: `timeout_ms` (0: do not wait) and `fds` (read
ends of pipes, as in `ready`) go in; `key` (-1: none), the pointer's `x` and
`y`, `buttons` held (1 left, 2 right, 4 middle), `clicks` of the left button
since the last event and `wheel` notches come out. The framebuffer is not
mapped into programs: one that has lost the screen can then draw nothing on
it, and the kernel alone knows its pixel format.

An echo is five 64-bit words: `address`, `sequence` and `timeout_ms` (at
most 10000) go in; `rtt_ms` and `ttl` come out.

A datagram is five 64-bit words: `address`, `port`, `data` (a pointer),
`size`, `timeout_ms`. Up to 4 that arrive between two `udp_receive` calls
are kept; more are dropped.

`spawn`: `argv` is a NULL-ended array of string pointers, `argv[0]`
included, at most 31 strings; `envp` a NULL-ended array of `NAME=value`
strings, at most 32; argument and environment strings and their pointers
share 3072 bytes. The child gets its own address space and the caller's
working directory. It starts with argc in RDI and argv in RSI; envp
follows argv's NULL on its stack (`user/lib/crt0.c` sets `environ`).

Standard input and output: each program has one of each, apart from its
16 descriptors: the console, a file, or a pipe's end. `write` writes to
standard output and `read_key`, `poll_key` and `read_in` read standard
input (`read_key` and `poll_key` return -1 at its end). The keyboard is at
its end for a program that is not in front (see `screen`). A child gets the
caller's, or with `spawn_io` any of the caller's descriptors.

Sockets: `read` waits for data and returns 0 once the peer has closed
and everything is read; `write_fd` returns once the peer has acknowledged
the data. A socket has one descriptor: `dup` and passing it to a child
are refused (-6). `close`, or the program's end, closes the connection.

Pipes: 4096 bytes. A read waits for data and returns 0 once no write end
is open; a write waits for room and fails with -8 once no read end is
open. Only standard input and output pass to a child, never other
descriptors, so a pipe's reader sees the end when its writers exit.

Open files: each program has 16 descriptors, all closed at its start (none
is inherited); its standard input and output may be a parent's
descriptors (`spawn_io`). Descriptors point to open-file descriptions, as
in POSIX: `dup` and a child's standard input and output share the
original's, so they share its offset (a child reading its standard input
moves the parent's offset too). A description is freed, and its pipe end
or socket closed, when the last descriptor on it is closed. It stays
on the file that was opened: in memory, a file removed while open can be
read and written until it is closed; on the disk it is "not found" (-101)
from then on. Either way it never reaches a new file of the same name.
Permissions are checked when a file is opened. `write_fd` adds to the end, `write_at`
writes at the offset. Everything a program has open is closed when it ends,
however it ends.

`wait`: only the program that spawned a child can wait for it, and only
once: the status is collected and forgotten. A status is otherwise kept
until 64 programs are running or ended unwaited; then the oldest unwaited
one is given up for a new program. A program that faults ends with 139,
one stopped with Ctrl+C with 130, one killed with 137.

## Errors

| Value | Meaning |
|---|---|
| -1 | no such call, or called from ring 0 |
| -2 | a pointer outside the program's pages |
| -3 | `spawn`: no `argv[0]`, or too many or too long arguments; `open`: a bad mode; `getcwd`: the buffer too small |
| -4 | `spawn`: not an ELF file, or no memory or program slot |
| -5 | `wait`: not a child of the caller, or already waited for |
| -6 | not an open descriptor, or one opened the other way (`read` on a file opened to write, `read` on a directory, `readdir` on a file) |
| -7 | `open`, `pipe`, `dup`: all 16 descriptors in use |
| -8 | a write to a pipe that no one reads |
| -9 | `mmap`: all 16 regions in use |
| -10 | network: none, no such host, timed out, or the port is in use |
| -11 | connection refused, or reset by the peer |
| -12 | not allowed: a right given up with `restrict`, or the file's permissions |
| -13 | `screen`: something else has the screen, or there is none |
| -101 | no such file or directory |
| -102 | already exists |
| -103 | not a directory |
| -104 | is a directory |
| -100 - n | another file error: `enum vfs_error` value `n` in `kernel/fs/vfs.h` |

## Not there yet

`fork`/`exec`, signals beyond `kill` and file-backed `mmap`; see
[ROADMAP.md](ROADMAP.md). A file on the disk cannot be read after its name is
removed, even while open ([VFS_DESIGN.md](io/VFS_DESIGN.md)).

