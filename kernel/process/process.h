/*
 * kernel/process/process.h - User programs: ELF executables run in ring 3.
 *
 * A process is a thread (kernel/sched/sched.h) with its own address space: the
 * program's segments, at a random address if it is position-independent (all
 * in user/ are) or where its ELF file puts them, and a 64 KiB stack below PROCESS_STACK_TOP, all in
 * the user half; the kernel half is mapped too, but only ring 0 can touch it. Code is never
 * writable, data never executable. The program starts at its entry point with argc in RDI and argv
 * in RSI, and talks to the kernel through system calls (kernel/process/syscall.h). A fault in it
 * ends the process with a report, and the kernel goes on.
 */
#ifndef AUREON_KERNEL_PROCESS_H
#define AUREON_KERNEL_PROCESS_H

#include "kernel/fs/vfs.h"
#include "kernel/sched/sched.h"
#include "lib/fs/path.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PROCESS_STACK_TOP   0x00007ffffffff000ull
#define PROCESS_STACK_PAGES 16
#define PROCESS_ARGS_MAX    3072 /* bytes of argument strings and pointers */
#define PROCESS_ARGC_MAX    31   /* arguments, argv[0] included */
#define PROCESS_ENVC_MAX    32   /* environment strings, NAME=value */
#define PROCESS_MAX         64   /* programs running, or ended and not yet waited for */
#define PROCESS_FILES       16   /* open files per program */
/* Memory from mmap: up to 16 regions a program, each in its own 64 MiB
 * slot from a base a random number of pages (below 2^24) above
 * PROCESS_MMAP_BASE, pages given on first touch; at most 32 MiB of them
 * present at once. The stack's top is likewise a random number of pages
 * (below 2^16) under PROCESS_STACK_TOP. */
#define PROCESS_REGIONS 16
/* Position-independent programs are loaded up to 1 TiB above this, at random:
 * clear of the regions of mmap below it and of the stack. */
#define PROCESS_IMAGE_BASE        0x0000200000000000ull
#define PROCESS_MMAP_BASE         0x0000100000000000ull
#define PROCESS_REGION_SPAN       (64ull << 20)
#define PROCESS_RESIDENT_MAX      8192  /* pages: its image, stack and regions */
#define PROCESS_USER_RESIDENT_MAX 16384 /* pages of all programs of one user, not root */
#define PROCESS_SHARED_MAX        2048  /* pages of one shared region */

struct process_file;

/*
 * Load the ELF executable in `data` (`size` bytes) into a new address space
 * and start it as thread `name`, with arguments argv[0 .. argc - 1] and
 * environment envp[0 .. envc - 1] ("NAME=value" strings). The program finds
 * argc in RDI, argv in RSI, and envp right after argv's NULL. All strings
 * and pointers share PROCESS_ARGS_MAX bytes.
 * Its standard input and output are copies of `in` and `out` (NULL: the
 * console). It also gets the running program's shared region at `shared`, if
 * that is not 0 (process_share()). Returns the thread id; on failure 0, with
 * the reason in *error.
 */
uint32_t process_spawn(const char *name, const void *data, size_t size, size_t argc,
                       char *const argv[], size_t envc, char *const envp[], struct process_file *in,
                       struct process_file *out, uint64_t shared, const char **error);

/* Exit statuses: exit()'s value, or one of these. */
#define PROCESS_STATUS_FAULT     139 /* ended by a CPU exception */
#define PROCESS_STATUS_INTERRUPT 130 /* stopped with Ctrl+C */
#define PROCESS_STATUS_KILLED    137 /* ended by kill */

/* Note how program `id` ended. The status is kept until collected by
 * process_exit_status(), or, once PROCESS_MAX programs are running or
 * ended unwaited, until the oldest unwaited exit is given up for a new
 * program. */
void process_record_exit(uint32_t id, int status);

/* How program `id` ended, which also forgets it; false if it was not a
 * program, is still running, or its status was collected or given up. */
bool process_exit_status(uint32_t id, int *status);

/* End the running process, which was asked to (by Ctrl+C or kill), with
 * the matching status. Called where it holds nothing: on its way back to
 * user mode. */
__attribute__((noreturn)) void process_end_requested(void);

/* The working directory of the running program, from its spawner at
 * spawn; the shell's for a thread that is not a program. */
const char *process_cwd(void);

/* Make canonical `path` the running program's working directory. False if
 * it is too long, or the thread is not a program. */
bool process_set_cwd(const char *path);

/* Whether program `id` was spawned by the running thread, and its exit
 * status is not yet collected. */
bool process_is_child(uint32_t id);

/*
 * An open-file description: what a descriptor is open on, with its mode
 * and offset. dup() and a child's standard input and output share one, so
 * they share its offset (as POSIX has it); it is freed, and its pipe end
 * or socket closed, when the last descriptor on it is closed. A file stays the
 * one that was opened, also when its name is removed (struct vfs_file).
 */
enum process_file_mode {
    PROCESS_FILE_READ,
    PROCESS_FILE_WRITE,
    PROCESS_FILE_DIRECTORY,
    PROCESS_FILE_PIPE_READ,
    PROCESS_FILE_PIPE_WRITE,
    PROCESS_FILE_SOCKET,   /* a TCP connection (kernel/net/tcp.h) */
    PROCESS_FILE_LISTENER, /* a TCP port listened on */
    PROCESS_FILE_UDP,      /* a UDP port held (kernel/net/net.h) */
};
struct pipe;
struct process_file {
    bool open; /* always, while a descriptor holds it */
    enum process_file_mode mode;
    uint64_t offset; /* where the next read starts; a directory's next entry */
    struct pipe *pipe;
    int socket;                   /* the TCP connection or listener's number, or the UDP port */
    uint64_t read_ms;             /* how long a read of the connection waits; 0: no limit */
    struct vfs_file file;         /* open if it is a file or directory */
    volatile uint32_t references; /* descriptors on it, in every process */
    struct mutex lock;            /* held while its offset is read and moved */
};

/* Whether `f` can be read from, or written to (a file or a pipe's end). */
bool process_file_readable(const struct process_file *f);
bool process_file_writable(const struct process_file *f);

/* Whether `f` is a TCP connection or listener or a UDP port: those have one descriptor
 * only (no dup, not passed to a child). */
bool process_file_is_socket(const struct process_file *f);

/* One more descriptor on `f` (another process's, for a child); `f`. */
struct process_file *process_file_hold(struct process_file *f);

/* One descriptor on `f` fewer: the last one frees it, closing its pipe
 * end or socket. */
void process_file_release(struct process_file *f);

/* Close descriptor `fd` of the running program; false if not open. */
bool process_file_close_fd(int64_t fd);

/* Put a new description, mode and the rest zero, in free descriptor `fd`
 * of the running program: the description, or NULL (no memory). */
struct process_file *process_file_install(int64_t fd);

/* Descriptor `fd` (free) of the running program shares `f`. */
void process_file_share(int64_t fd, struct process_file *f);

/* The running program's standard input and output: an open file or pipe
 * end, or NULL for the console (also for kernel threads). */
struct process_file *process_stdin(void);
struct process_file *process_stdout(void);

/*
 * The program in front: the one the shell waits for. It and what it started,
 * as long as every program between them runs, get the keys typed and may
 * take the screen; what is left of it in the background afterwards, or was
 * started there, gets neither.
 */
#define PROCESS_NOT_YET UINT32_MAX /* about to be started: its id is not known */
/* Set it (0: none); what was set before. */
uint32_t process_set_front(uint32_t id);
/* Whether the running program is in front. May sleep. */
bool process_in_front(void);

/*
 * Rights a program can be without. It gives them up itself, or its parent
 * did for its children; nothing gives one back, and every program it starts
 * is without them too. What it already has open stays usable, so it can be
 * handed a file or a pipe to write to and nothing else.
 */
#define PROCESS_DENY_WRITE   1u  /* change files: open to write, write, remove, mkdir */
#define PROCESS_DENY_NETWORK 2u  /* connect, listen, udp_open, lookup */
#define PROCESS_DENY_SPAWN   4u  /* start programs */
#define PROCESS_DENY_ROOT    8u  /* root's files and its way past permissions: as any user */
#define PROCESS_DENY_SCREEN  16u /* take the screen, and with it the keys and the mouse */
#define PROCESS_DENY_ALL     31u

/* Take rights from the running program and from its later children. */
void process_restrict(uint32_t own, uint32_t children);

/* Whether the running program is without this right. */
bool process_denied(uint32_t right);

/* The running program's open file `fd`, or NULL. Only the program itself
 * touches its files, so no lock is needed. */
struct process_file *process_file(int64_t fd);

/* The lowest free descriptor of the running program, or -1. */
int64_t process_file_new(void);

/* Reserve `length` bytes (rounded up to pages, at most a region's span)
 * of zeroed memory for the running program: its address, or 0. */
uint64_t process_mmap(uint64_t length);

/*
 * Shared memory: a region whose pages are there from the start (zeroed, at most
 * PROCESS_SHARED_MAX) and which the program can hand to programs it starts.
 * It has no name: nobody else can get at it. Each program that has it is
 * charged for all of it; it is freed when the last one gives it back or ends.
 */
/* A new region of `length` bytes: its address, or 0. */
uint64_t process_share(uint64_t length);

/* Whether the running program has a shared region that starts at `address`. */
bool process_is_shared(uint64_t address);

/* The region the running program was started with, and its length in bytes; 0
 * if there was none, or it was given back. */
uint64_t process_shared(uint64_t *length);

/* Give back a whole region from process_mmap() or process_share(): its pages
 * are freed.
 * False if [address, address + length) is not one region. */
bool process_munmap(uint64_t address, uint64_t length);

/* A not-present page of the running program at `address` was touched (or
 * a system call is about to touch it): if it lies in one of its regions,
 * give it a zeroed page and return true. Interrupts off, or from the
 * program's own thread. */
bool process_demand_page(uint64_t address);

/* Called for an exception in ring 3: report it and end the process. */
__attribute__((noreturn)) void process_fault(uint64_t vector, uint64_t rip, uint64_t address);

#endif /* AUREON_KERNEL_PROCESS_H */
