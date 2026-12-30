/*
 * kernel/process/syscall.h - The system calls user programs make with INT 0x80.
 *
 * The call number goes in RAX and up to three arguments in RDI, RSI and
 * RDX; the result comes back in RAX (negative on error). Every other
 * register is preserved. Pointers are checked: a buffer must lie in user
 * pages the program may access (writable, where the kernel writes it).
 * This is the whole interface; user/lib/aureon.h wraps it for C programs.
 */
#ifndef AUREON_KERNEL_SYSCALL_H
#define AUREON_KERNEL_SYSCALL_H

#include "arch/x86_64/interrupt_frame.h"

#define SYS_EXIT     0 /* exit(status): end the program */
#define SYS_WRITE    1 /* write(buffer, length): print; returns length */
#define SYS_READ_KEY 2 /* read_key(): wait for a key; returns it */
#define SYS_SLEEP    3 /* sleep(milliseconds) */
#define SYS_TIME     4 /* time(): milliseconds since boot */
#define SYS_GETPID   5 /* getpid(): the thread id */
#define SYS_YIELD    6 /* yield(): let other threads run */
/* Files: paths are absolute, or relative to the program's directory (its
 * spawner's when it started).
 * Errors are SYSCALL_ERROR_FILE - (enum vfs_error). */
#define SYS_READ_FILE   7  /* read_file(path, buffer, size): bytes read */
#define SYS_WRITE_FILE  8  /* write_file(path, data, size): replace a file */
#define SYS_APPEND_FILE 9  /* append_file(path, data, size): add to a file */
#define SYS_LIST        10 /* list(path, buffer, size): "name\n" or "dir/\n" lines */
/* The screen. */
#define SYS_POLL_KEY    11 /* poll_key(): a key, or -1 if none is waiting */
#define SYS_CLEAR       12 /* clear(): clear the screen */
#define SYS_MOVE_CURSOR 13 /* move_cursor(x, y): from 0, 0 at the top left */
#define SYS_SCREEN_SIZE 14 /* screen_size(): columns << 16 | rows */
/* Programs. */
#define SYS_SPAWN 15 /* spawn(path, argv, envp): start a child program; its id */
#define SYS_WAIT  16 /* wait(id): wait for a child to end; its exit status & 0xff */
/* Open files (see docs/SYSCALL_ABI.md). */
#define SYS_OPEN     17 /* open(path, mode): a descriptor; 0 read, 1 write, 2 append */
#define SYS_CLOSE    18 /* close(fd) */
#define SYS_READ     19 /* read(fd, buffer, size): bytes read, 0 at the end */
#define SYS_WRITE_FD 20 /* write_fd(fd, data, size): added to the file's end */
#define SYS_SEEK     21 /* seek(fd, offset): where the next read starts */
#define SYS_CHDIR    22 /* chdir(path): the program's own working directory */
#define SYS_GETCWD   23 /* getcwd(buffer, size): its length */
#define SYS_STAT     24 /* stat(path, out): out[0] size, out[1] 1 if a directory */
#define SYS_DUP      25 /* dup(fd): a second descriptor for the same open file */
#define SYS_READDIR  26 /* readdir(fd, buffer, size): next entry's name ("dir/"), 0 at the end */
#define SYS_WRITE_AT 27 /* write_at(fd, data, size): at the offset seek set, over what is there */
#define SYS_SPAWN_IO 28 /* spawn_io(path, argv, io): spawn with an environment and stdin/out */
#define SYS_PIPE     29 /* pipe(fds): fds[0] reads what fds[1] writes */
#define SYS_KILL     30 /* kill(id): end a child program */
#define SYS_READ_IN  31 /* read_in(buffer, size): from standard input; 0 at its end */
#define SYS_REMOVE   32 /* remove(path): a file, or an empty directory */
#define SYS_MKDIR    33 /* mkdir(path) */
#define SYS_MMAP     34 /* mmap(length): zeroed memory, its pages given on first touch */
#define SYS_MUNMAP   35 /* munmap(address, length): give a whole mmap region back */
#define SYS_CONNECT  36 /* connect(host, port): a TCP connection, as a descriptor */
#define SYS_LISTEN   37 /* listen(port): a descriptor to accept connections on */
#define SYS_ACCEPT   38 /* accept(fd, read_ms): the next connection to a listened port */
/* Give up rights (PROCESS_DENY_*, process.h) for good: restrict(own,
 * children) for the program itself, and for every program it starts. */
#define SYS_RESTRICT    39
#define SYS_CHMOD       40 /* chmod(path, mode): the permission bits (kernel/fs/vfs.h) */
#define SYS_GETUSER     41 /* getuser(name): the user id; its name into 16 bytes, unless 0 */
#define SYS_LOOKUP      42 /* lookup(name): its IPv4 address */
#define SYS_UDP_OPEN    43 /* udp_open(port): a descriptor for a UDP port (0: any free one) */
#define SYS_UDP_SEND    44 /* udp_send(fd, datagram): bytes sent */
#define SYS_UDP_RECEIVE 45 /* udp_receive(fd, datagram): bytes received */
#define SYS_PING        46 /* ping(echo): an ICMP echo request, and wait for the reply */
#define SYS_TIMEOUT     47 /* timeout(fd, ms): how long a read of a connection waits */
/* The whole screen, for one program at a time (kernel/ui/screen.h). */
/* screen(size, keys): take it; its width and height. 0: give it back. `keys`,
 * which it can change later, is what Ctrl+C is (enum keyboard_interrupt). */
#define SYS_SCREEN 48
#define SYS_DRAW   49 /* draw(picture): pixels onto it */
#define SYS_EVENT  50 /* event(event): wait for a key, the mouse or a pipe */
#define SYS_READY  51 /* ready(fds): which pipes would not make a read or a byte's write wait */
/* Memory that programs share (kernel/process/process.h). */
#define SYS_SHARE        52 /* share(length): a new shared region's address */
#define SYS_SHARED       53 /* shared(length): the region this program was started with */
#define SYS_SPAWN_SHARED 54 /* spawn_shared(path, argv, io): spawn_io, and hand a region over */

/* The machine. */
#define SYS_POWER 55 /* power(restart): off, or on again; for the program that has the screen */

/* password(text): whether it is the user's own, a second later if not; with 0,
 * whether there is one. For the program that has the screen. */
#define SYS_PASSWORD 56

#define SYSCALL_ERROR_BAD_CALL    (-1)
#define SYSCALL_ERROR_BAD_ADDRESS (-2)
#define SYSCALL_ERROR_ARGUMENTS   (-3)  /* spawn: no argv[0], too many or too long */
#define SYSCALL_ERROR_CANNOT_RUN  (-4)  /* spawn: not an ELF file, or no room */
#define SYSCALL_ERROR_NOT_CHILD   (-5)  /* wait: not a child of the caller, or waited */
#define SYSCALL_ERROR_BAD_FD      (-6)  /* not an open descriptor, or the wrong mode */
#define SYSCALL_ERROR_NO_FD       (-7)  /* open: all descriptors in use */
#define SYSCALL_ERROR_BROKEN_PIPE (-8)  /* write to a pipe that no one reads */
#define SYSCALL_ERROR_NO_MEMORY   (-9)  /* mmap: all 16 regions in use */
#define SYSCALL_ERROR_NETWORK     (-10) /* no network, no such host, timed out, port in use */
#define SYSCALL_ERROR_REFUSED     (-11) /* connect: refused; read/write: reset by the peer */
#define SYSCALL_ERROR_DENIED      (-12) /* a right given up, or the file permissions */
#define SYSCALL_ERROR_BUSY        (-13) /* screen: another has it, or there is none */
#define SYSCALL_ERROR_FILE        (-100)

/* Handle the system call in `frame`, called from interrupt_dispatch(). */
void syscall_dispatch(struct interrupt_frame *frame);

#endif /* AUREON_KERNEL_SYSCALL_H */
