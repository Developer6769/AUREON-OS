/*
 * kernel/process/syscall.c - System calls. See syscall.h.
 */
#include "kernel/process/syscall.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "arch/x86_64/smp.h"
#include "drivers/input/keyboard.h"
#include "drivers/timer/pit.h"
#include "drivers/video/fb_console.h"
#include "drivers/video/framebuffer.h"
#include "kernel/fs/vfs.h"
#include "kernel/net/net.h"
#include "kernel/net/tcp.h"
#include "kernel/power/power.h"
#include "kernel/process/pipe.h"
#include "kernel/process/process.h"
#include "kernel/process/usercopy.h"
#include "kernel/process/users.h"
#include "kernel/sched/sched.h"
#include "kernel/sched/waitq.h"
#include "kernel/ui/console.h"
#include "kernel/ui/screen.h"
#include "lib/fs/path.h"
#include "lib/net/dns.h"
#include "lib/string.h"
#include "mm/kheap.h"
#include "mm/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static int64_t write_to(struct process_file *f, uint64_t data, uint64_t size);

static int64_t sys_write(uint64_t buffer, uint64_t length)
{
    if (!user_range(buffer, length, false)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    struct process_file *out = process_stdout();
    if (out != NULL) {
        return write_to(out, buffer, length);
    }
    char chunk[129];
    for (uint64_t done = 0; done < length && !sched_exit_requested();) {
        const size_t n =
            length - done < sizeof chunk - 1 ? (size_t)(length - done) : sizeof chunk - 1;
        if (!copy_from_user(chunk, buffer + done, n)) {
            return SYSCALL_ERROR_BAD_ADDRESS;
        }
        done += n;
        size_t kept = 0;
        for (size_t i = 0; i < n; i++) {
            if (chunk[i] != '\0') {
                chunk[kept++] = chunk[i];
            }
        }
        chunk[kept] = '\0';
        console_write(chunk);
    }
    return (int64_t)length;
}

static int64_t read_from(struct process_file *f, uint64_t buffer, uint64_t size);
static int64_t file_error(enum vfs_error error);

/* One byte of a redirected standard input, into kernel memory: 1, 0 at
 * its end, or an error. */
static int64_t stdin_byte(struct process_file *in, uint8_t *byte)
{
    if (in->mode == PROCESS_FILE_PIPE_READ) {
        const int64_t got = pipe_read(in->pipe, byte, 1);
        return got == PIPE_STOPPED ? -1 : got;
    }
    size_t got = 0;
    mutex_lock(&in->lock);
    const enum vfs_error error = vfs_file_read(&in->file, in->offset, byte, 1, &got);
    in->offset += error == VFS_OK ? got : 0;
    mutex_unlock(&in->lock);
    if (error != VFS_OK) {
        return file_error(error);
    }
    return (int64_t)got;
}

static int64_t sys_read_key(void)
{
    struct process_file *in = process_stdin();
    if (in != NULL) {
        uint8_t byte;
        return stdin_byte(in, &byte) == 1 ? byte : -1; /* -1 at its end */
    }
    for (;;) {
        char c;
        if (!process_in_front()) {
            return -1; /* the keys are someone else's: as at the input's end */
        }
        wait_prepare(&input_wait);
        const bool got = keyboard_read_char(&c);
        if (got || sched_exit_requested()) {
            wait_finish(&input_wait);
            return got ? (uint8_t)c : -1; /* -1: the dispatcher ends the program */
        }
        wait_sleep(WAIT_FOREVER);
    }
}

/* A NUL-terminated path from user memory, made canonical against the
 * program's own directory. False if unreadable or too long. */
static bool user_path(uint64_t address, char out[PATH_MAX_LENGTH + 1])
{
    char typed[PATH_MAX_LENGTH + 1];
    return copy_string_from_user(typed, address, sizeof typed) &&
           path_resolve(process_cwd(), typed, out, PATH_MAX_LENGTH + 1);
}

static int64_t file_error(enum vfs_error error)
{
    return error == VFS_DENIED ? SYSCALL_ERROR_DENIED : SYSCALL_ERROR_FILE - (int64_t)error;
}

/* Bytes read_file passes through the kernel at a time. */
#define READ_CHUNK 16384u

/* Read up to `size` bytes of `file` from `offset` into the program's
 * `buffer` (already checked): only what was asked, a chunk at a time,
 * never the whole file into the kernel heap. Bytes read, or an error. */
static int64_t read_to_user(const struct vfs_file *file, uint64_t offset, uint64_t buffer,
                            uint64_t size)
{
    uint8_t *chunk = kmalloc(READ_CHUNK);
    if (chunk == NULL) {
        return file_error(VFS_NO_MEMORY);
    }
    uint64_t total = 0;
    int64_t result = 0;
    for (;;) {
        const size_t want = size - total < READ_CHUNK ? (size_t)(size - total) : READ_CHUNK;
        size_t got = 0;
        const enum vfs_error error = vfs_file_read(file, offset + total, chunk, want, &got);
        if (error != VFS_OK) {
            result = file_error(error);
            break;
        }
        if (!copy_to_user(buffer + total, chunk, got)) {
            result = SYSCALL_ERROR_BAD_ADDRESS;
            break;
        }
        total += got;
        if (got < want || total == size) {
            result = (int64_t)total; /* the end of the file, or the buffer full */
            break;
        }
    }
    kfree(chunk);
    return result;
}

static int64_t sys_read_file(uint64_t path_address, uint64_t buffer, uint64_t size)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path) || !user_range(buffer, size, true)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    struct vfs_file file;
    const enum vfs_error error = vfs_open(&file, path, VFS_OPEN_READ);
    if (error != VFS_OK) {
        return file_error(error);
    }
    const int64_t got = read_to_user(&file, 0, buffer, size);
    vfs_close(&file);
    return got;
}

/* Add `size` bytes of the program's `data` (already checked) to open `file`; or
 * if that is NULL replace `path`, or add to it. `size`, or an error. */
static int64_t write_from_user(const struct vfs_file *file, const char *path, uint64_t data,
                               uint64_t size, bool append)
{
    /* The file system gets a kernel copy, never the program's memory. */
    void *copy = kmalloc(size == 0 ? 1 : (size_t)size);
    if (copy == NULL) {
        return file_error(VFS_NO_MEMORY);
    }
    if (!copy_from_user(copy, data, (size_t)size)) {
        kfree(copy);
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    const enum vfs_error error = file != NULL ? vfs_file_append(file, copy, (size_t)size)
                                              : vfs_write(path, copy, (size_t)size, append);
    kfree(copy);
    return error == VFS_OK ? (int64_t)size : file_error(error);
}

static int64_t sys_write_file(uint64_t path_address, uint64_t data, uint64_t size, bool append)
{
    if (process_denied(PROCESS_DENY_WRITE)) {
        return SYSCALL_ERROR_DENIED;
    }
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path) || !user_range(data, size, false)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return write_from_user(NULL, path, data, size, append);
}

struct listing {
    uint64_t out; /* in the program's memory */
    size_t size, used;
};

static void add_entry(void *context, const char *name, bool directory, uint64_t size)
{
    (void)size;
    struct listing *l = context;
    const size_t name_length = strlen(name);
    const char *end = directory ? "/\n" : "\n";
    const size_t end_length = directory ? 2 : 1;
    if (l->used + name_length + end_length > l->size ||
        !copy_to_user(l->out + l->used, name, name_length) ||
        !copy_to_user(l->out + l->used + name_length, end, end_length)) {
        l->used = l->size; /* no room: stop at a whole line */
        return;
    }
    l->used += name_length + end_length;
}

static int64_t sys_list(uint64_t path_address, uint64_t buffer, uint64_t size)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path) || !user_range(buffer, size, true)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    struct listing l = {buffer, (size_t)size, 0};
    const enum vfs_error error = vfs_list(path, add_entry, &l);
    return error == VFS_OK ? (int64_t)l.used : file_error(error);
}

static int64_t sys_poll_key(void)
{
    struct process_file *in = process_stdin();
    if (in != NULL && in->mode == PROCESS_FILE_PIPE_READ) {
        uint8_t byte;
        bool end;
        return pipe_poll(in->pipe, &byte, &end) ? byte : -1;
    }
    if (in != NULL) {
        uint8_t byte;
        return stdin_byte(in, &byte) == 1 ? byte : -1;
    }
    if (!process_in_front()) {
        return -1;
    }
    char c;
    cpu_disable_interrupts();
    const bool got = keyboard_read_char(&c);
    cpu_enable_interrupts();
    return got ? (uint8_t)c : -1;
}

/* Copy a NULL-ended array of strings from user memory: strings into
 * `strings` (PROCESS_ARGS_MAX bytes, from *used on), pointers to them into
 * `argv` (at most `max`). Returns the count, or a negative error; an empty
 * array only if `empty_ok`. */
static int64_t user_strings(uint64_t address, char *strings, size_t *used_so_far, char *argv[],
                            size_t max, bool empty_ok)
{
    size_t argc = 0, used = *used_so_far;
    for (;; argc++) {
        uint64_t pointer;
        if (!copy_from_user(&pointer, address + argc * sizeof pointer, sizeof pointer)) {
            return SYSCALL_ERROR_BAD_ADDRESS;
        }
        if (pointer == 0) {
            *used_so_far = used;
            return argc == 0 && !empty_ok ? SYSCALL_ERROR_ARGUMENTS : (int64_t)argc;
        }
        if (argc == max || used == PROCESS_ARGS_MAX) {
            return SYSCALL_ERROR_ARGUMENTS;
        }
        if (!copy_string_from_user(strings + used, pointer, PROCESS_ARGS_MAX - used)) {
            /* Unreadable, or longer than what is left: tell which. */
            return user_range(pointer, 1, false) ? SYSCALL_ERROR_ARGUMENTS
                                                 : SYSCALL_ERROR_BAD_ADDRESS;
        }
        argv[argc] = strings + used;
        used += strlen(strings + used) + 1;
    }
}

/* What spawn_io() is given, in the program's memory. */
struct spawn_io {
    uint64_t envp;   /* NULL-ended "NAME=value" strings, or 0: none */
    int64_t in_fd;   /* the child's standard input: a descriptor of ours, or -1: ours */
    int64_t out_fd;  /* the same for its standard output */
    uint64_t shared; /* spawn_shared() only: one of our shared regions, for the child too */
};

/* The child's standard input or output from descriptor `fd` (-1: the
 * caller's own; NULL for the console). False if `fd` is not open the
 * right way. */
static bool child_stdio(int64_t fd, bool output, struct process_file **out)
{
    if (fd == -1) {
        *out = output ? process_stdout() : process_stdin();
        return true;
    }
    struct process_file *f = process_file(fd);
    if (f == NULL || process_file_is_socket(f) ||
        (output ? !process_file_writable(f) : !process_file_readable(f))) {
        return false;
    }
    *out = f;
    return true;
}

static int64_t spawn(uint64_t path_address, uint64_t argv_address, uint64_t envp_address,
                     struct process_file *in, struct process_file *out, uint64_t shared);

/* `sharing`: the structure goes on with the address of a shared region. */
static int64_t sys_spawn_io(uint64_t path_address, uint64_t argv_address, uint64_t io_address,
                            bool sharing)
{
    struct spawn_io io = {0};
    if (!copy_from_user(&io, io_address, sharing ? sizeof io : offsetof(struct spawn_io, shared))) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    struct process_file *in, *out;
    if (!child_stdio(io.in_fd, false, &in) || !child_stdio(io.out_fd, true, &out)) {
        return SYSCALL_ERROR_BAD_FD;
    }
    if (sharing && !process_is_shared(io.shared)) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    return spawn(path_address, argv_address, io.envp, in, out, io.shared);
}

/* spawn(path, argv, envp): the child gets the caller's standard input and
 * output. */
static int64_t sys_spawn(uint64_t path_address, uint64_t argv_address, uint64_t envp_address)
{
    return spawn(path_address, argv_address, envp_address, process_stdin(), process_stdout(), 0);
}

static int64_t spawn(uint64_t path_address, uint64_t argv_address, uint64_t envp_address,
                     struct process_file *in, struct process_file *out, uint64_t shared)
{
    if (process_denied(PROCESS_DENY_SPAWN)) {
        return SYSCALL_ERROR_DENIED;
    }
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    char *strings = kmalloc(PROCESS_ARGS_MAX);
    if (strings == NULL) {
        return SYSCALL_ERROR_CANNOT_RUN;
    }
    char *argv[PROCESS_ARGC_MAX];
    char *envp[PROCESS_ENVC_MAX];
    size_t used = 0;
    int64_t envc = 0;
    int64_t result = user_strings(argv_address, strings, &used, argv, PROCESS_ARGC_MAX, false);
    if (result > 0 && envp_address != 0) { /* 0: an empty environment */
        envc = user_strings(envp_address, strings, &used, envp, PROCESS_ENVC_MAX, true);
        result = envc < 0 ? envc : result;
    }
    struct vfs_stat st;
    if (result > 0) {
        const enum vfs_error error = vfs_stat(path, &st);
        if (error != VFS_OK || st.directory) {
            result = file_error(error != VFS_OK ? error : VFS_IS_DIRECTORY);
        }
    }
    if (result > 0) {
        void *data;
        size_t size;
        const enum vfs_error error = vfs_read_all(path, &data, &size);
        if (error != VFS_OK) {
            result = file_error(error);
        } else {
            const char *name = path; /* the thread is named after the file */
            for (const char *c = path; *c != '\0'; c++) {
                if (*c == '/' && c[1] != '\0') {
                    name = c + 1;
                }
            }
            const char *why;
            const uint32_t id = process_spawn(name, data, size, (size_t)result, argv, (size_t)envc,
                                              envp, in, out, shared, &why);
            kfree(data);
            result = id != 0 ? (int64_t)id : SYSCALL_ERROR_CANNOT_RUN;
        }
    }
    kfree(strings);
    return result;
}

static int64_t sys_wait(uint64_t id, uint64_t ms)
{
    if (id == 0 || id > UINT32_MAX || !process_is_child((uint32_t)id)) {
        return SYSCALL_ERROR_NOT_CHILD;
    }
    if (ms > UINT32_MAX) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    const uint64_t ticks =
        ms == 0 ? WAIT_FOREVER : (ms * 1000000u + pit_tick_length_ns() - 1) / pit_tick_length_ns();
    if (!sched_wait_end((uint32_t)id, ticks)) {
        /* Asked to end: the dispatcher ends the program. */
        return sched_exit_requested() ? -1 : SYSCALL_ERROR_BUSY;
    }
    int status;
    return process_exit_status((uint32_t)id, &status) ? status & 0xff : SYSCALL_ERROR_NOT_CHILD;
}

#define OPEN_READ      0
#define OPEN_WRITE     1 /* made if missing, emptied */
#define OPEN_APPEND    2 /* made if missing, kept */
#define OPEN_DIRECTORY 3 /* a directory, for readdir */

static int64_t sys_open(uint64_t path_address, uint64_t mode)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    if (mode > OPEN_DIRECTORY) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    if ((mode == OPEN_WRITE || mode == OPEN_APPEND) && process_denied(PROCESS_DENY_WRITE)) {
        return SYSCALL_ERROR_DENIED;
    }
    const int64_t fd = process_file_new();
    if (fd < 0) {
        return SYSCALL_ERROR_NO_FD;
    }
    static const enum vfs_open_mode modes[] = {VFS_OPEN_READ, VFS_OPEN_WRITE, VFS_OPEN_APPEND,
                                               VFS_OPEN_DIRECTORY};
    struct process_file *file = process_file_install(fd);
    if (file == NULL) {
        return file_error(VFS_NO_MEMORY);
    }
    file->mode = mode == OPEN_READ        ? PROCESS_FILE_READ
                 : mode == OPEN_DIRECTORY ? PROCESS_FILE_DIRECTORY
                                          : PROCESS_FILE_WRITE;
    const enum vfs_error error = vfs_open(&file->file, path, modes[mode]);
    if (error != VFS_OK) {
        process_file_close_fd(fd);
        return file_error(error);
    }
    return fd;
}

static int64_t sys_close(uint64_t fd)
{
    return process_file_close_fd((int64_t)fd) ? 0 : SYSCALL_ERROR_BAD_FD;
}

/* Bytes through a pipe or a socket, a chunk at a time. */
#define PIPE_CHUNK 512u

static int64_t network_error(int tcp_error)
{
    return tcp_error == TCP_RESET ? SYSCALL_ERROR_REFUSED : SYSCALL_ERROR_NETWORK;
}

/* A new descriptor on TCP connection or listener `socket`; on no free
 * descriptor the socket is closed. */
static int64_t socket_fd(int socket, enum process_file_mode mode)
{
    const int64_t fd = process_file_new();
    if (fd < 0) {
        tcp_close(socket);
        return SYSCALL_ERROR_NO_FD;
    }
    struct process_file *f = process_file_install(fd);
    if (f == NULL) {
        tcp_close(socket);
        return file_error(VFS_NO_MEMORY);
    }
    f->mode = mode;
    f->socket = socket;
    return fd;
}

static uint64_t milliseconds(void)
{
    return pit_ticks() * (pit_tick_length_ns() / 1000u) / 1000u;
}

/* The address of the host whose name is at `name_address`: 0, or an error. */
static int64_t host_lookup(uint64_t name_address, net_ip *ip)
{
    char host[PATH_MAX_LENGTH + 1];
    if (!copy_string_from_user(host, name_address, sizeof host)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return net_lookup(host, 0, DNS_PORT, ip) == NET_LOOKUP_FOUND ? 0 : SYSCALL_ERROR_NETWORK;
}

static int64_t sys_connect(uint64_t host_address, uint64_t port)
{
    if (process_denied(PROCESS_DENY_NETWORK)) {
        return SYSCALL_ERROR_DENIED;
    }
    if (port == 0 || port > 65535) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    if (process_file_new() < 0) {
        return SYSCALL_ERROR_NO_FD;
    }
    net_ip ip;
    const int64_t error = host_lookup(host_address, &ip);
    if (error != 0) {
        return error;
    }
    const int socket = tcp_connect(ip, (uint16_t)port, 5000);
    return socket < 0 ? network_error(socket) : socket_fd(socket, PROCESS_FILE_SOCKET);
}

static int64_t sys_lookup(uint64_t name_address)
{
    if (process_denied(PROCESS_DENY_NETWORK)) {
        return SYSCALL_ERROR_DENIED;
    }
    net_ip ip;
    const int64_t error = host_lookup(name_address, &ip);
    return error != 0 ? error : (int64_t)ip;
}

static int64_t sys_udp_open(uint64_t port)
{
    if (process_denied(PROCESS_DENY_NETWORK)) {
        return SYSCALL_ERROR_DENIED;
    }
    if (port > 65535) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    const int64_t fd = process_file_new();
    if (fd < 0) {
        return SYSCALL_ERROR_NO_FD;
    }
    const uint16_t held = net_udp_open((uint16_t)port);
    if (held == 0) {
        return SYSCALL_ERROR_NETWORK;
    }
    struct process_file *f = process_file_install(fd);
    if (f == NULL) {
        net_udp_close(held);
        return file_error(VFS_NO_MEMORY);
    }
    f->mode = PROCESS_FILE_UDP;
    f->socket = held;
    return fd;
}

/* A program's `struct datagram` (user/lib/aureon.h). */
struct user_datagram {
    uint64_t address; /* the other side's: to send to, or received from */
    uint64_t port;
    uint64_t data;
    uint64_t size;       /* to send, or room for what is received */
    uint64_t timeout_ms; /* to receive; 0: no limit */
};

#define UDP_DATA_MAX 1472u

/* Descriptor `fd`'s UDP port, with the datagram at `address` read in, or
 * NULL and *error. */
static struct process_file *udp_arguments(uint64_t fd, uint64_t address, struct user_datagram *d,
                                          int64_t *error)
{
    struct process_file *f = process_file((int64_t)fd);
    if (f == NULL || f->mode != PROCESS_FILE_UDP) {
        *error = SYSCALL_ERROR_BAD_FD;
        return NULL;
    }
    if (!copy_from_user(d, address, sizeof *d)) {
        *error = SYSCALL_ERROR_BAD_ADDRESS;
        return NULL;
    }
    return f;
}

static int64_t sys_udp_send(uint64_t fd, uint64_t address)
{
    struct user_datagram d;
    int64_t error;
    const struct process_file *f = udp_arguments(fd, address, &d, &error);
    if (f == NULL) {
        return error;
    }
    if (d.address > UINT32_MAX || d.port == 0 || d.port > 65535 || d.size > UDP_DATA_MAX) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    uint8_t data[UDP_DATA_MAX];
    if (!copy_from_user(data, d.data, d.size)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return net_udp_send((net_ip)d.address, (uint16_t)f->socket, (uint16_t)d.port, data, d.size)
               ? (int64_t)d.size
               : SYSCALL_ERROR_NETWORK;
}

static int64_t sys_udp_receive(uint64_t fd, uint64_t address)
{
    struct user_datagram d;
    int64_t error;
    const struct process_file *f = udp_arguments(fd, address, &d, &error);
    if (f == NULL) {
        return error;
    }
    uint8_t data[UDP_DATA_MAX];
    const size_t room = d.size < sizeof data ? (size_t)d.size : sizeof data;
    /* Checked before waiting, so that nothing is taken and then lost. */
    if (!user_range(d.data, room, true) || !user_range(address, sizeof d, true)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    const uint64_t start = milliseconds();
    net_ip from;
    uint16_t from_port;
    long got;
    /* Short waits, so that a program asked to end does. */
    while ((got = net_udp_receive_open((uint16_t)f->socket, data, room, 100, &from, &from_port)) <
           0) {
        if (sched_exit_requested()) {
            return -1; /* the dispatcher ends the program */
        }
        if (d.timeout_ms != 0 && milliseconds() - start >= d.timeout_ms) {
            return SYSCALL_ERROR_NETWORK;
        }
    }
    d.address = from;
    d.port = from_port;
    return copy_to_user(d.data, data, (size_t)got) && copy_to_user(address, &d, sizeof d)
               ? got
               : SYSCALL_ERROR_BAD_ADDRESS;
}

/* A program's `struct echo` (user/lib/aureon.h). */
struct user_echo {
    uint64_t address, sequence, timeout_ms; /* in */
    uint64_t rtt_ms, ttl;                   /* out */
};

#define PING_TIMEOUT_MAX 10000u

static int64_t sys_ping(uint64_t address)
{
    if (process_denied(PROCESS_DENY_NETWORK)) {
        return SYSCALL_ERROR_DENIED;
    }
    struct user_echo e;
    if (!user_range(address, sizeof e, true) || !copy_from_user(&e, address, sizeof e)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    if (e.address > UINT32_MAX || e.sequence > 65535 || e.timeout_ms > PING_TIMEOUT_MAX) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    uint8_t ttl;
    if (!net_ping((net_ip)e.address, (uint16_t)e.sequence, e.timeout_ms, &e.rtt_ms, &ttl)) {
        return SYSCALL_ERROR_NETWORK;
    }
    e.ttl = ttl;
    return copy_to_user(address, &e, sizeof e) ? 0 : SYSCALL_ERROR_BAD_ADDRESS;
}

static int64_t sys_timeout(uint64_t fd, uint64_t ms)
{
    struct process_file *f = process_file((int64_t)fd);
    if (f == NULL || f->mode != PROCESS_FILE_SOCKET) {
        return SYSCALL_ERROR_BAD_FD;
    }
    f->read_ms = ms;
    return 0;
}

static int64_t sys_listen(uint64_t port)
{
    if (process_denied(PROCESS_DENY_NETWORK)) {
        return SYSCALL_ERROR_DENIED;
    }
    if (port == 0 || port > 65535) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    if (process_file_new() < 0) {
        return SYSCALL_ERROR_NO_FD;
    }
    const int listener = tcp_listen((uint16_t)port);
    return listener < 0 ? network_error(listener) : socket_fd(listener, PROCESS_FILE_LISTENER);
}

static int64_t sys_accept(uint64_t fd, uint64_t read_ms)
{
    const struct process_file *f = process_file((int64_t)fd);
    if (f == NULL || f->mode != PROCESS_FILE_LISTENER) {
        return SYSCALL_ERROR_BAD_FD;
    }
    if (process_file_new() < 0) {
        return SYSCALL_ERROR_NO_FD;
    }
    int socket;
    while ((socket = tcp_accept(f->socket, 100)) == TCP_TIMEOUT) {
        if (sched_exit_requested()) {
            return -1; /* the dispatcher ends the program */
        }
    }
    if (socket < 0) {
        return network_error(socket);
    }
    const int64_t accepted = socket_fd(socket, PROCESS_FILE_SOCKET);
    if (accepted >= 0) {
        process_file(accepted)->read_ms = read_ms;
    }
    return accepted;
}

/* Read from a readable file or pipe end into the program's `buffer`
 * (already checked). */
static int64_t read_from(struct process_file *f, uint64_t buffer, uint64_t size)
{
    if (f->mode == PROCESS_FILE_PIPE_READ) {
        uint8_t chunk[PIPE_CHUNK];
        const int64_t got = pipe_read(f->pipe, chunk, size < sizeof chunk ? size : sizeof chunk);
        if (got == PIPE_STOPPED) {
            return -1; /* the dispatcher ends the program */
        }
        return copy_to_user(buffer, chunk, (size_t)got) ? got : SYSCALL_ERROR_BAD_ADDRESS;
    }
    if (f->mode == PROCESS_FILE_SOCKET) {
        uint8_t chunk[PIPE_CHUNK];
        long got;
        const uint64_t start = milliseconds();
        /* Short waits, so that a program asked to end does. */
        while ((got = tcp_receive(f->socket, chunk, size < sizeof chunk ? size : sizeof chunk,
                                  100)) == TCP_TIMEOUT) {
            if (sched_exit_requested()) {
                return -1; /* the dispatcher ends the program */
            }
            if (f->read_ms != 0 && milliseconds() - start >= f->read_ms) {
                break;
            }
        }
        if (got < 0) {
            return network_error((int)got);
        }
        return copy_to_user(buffer, chunk, (size_t)got) ? got : SYSCALL_ERROR_BAD_ADDRESS;
    }
    mutex_lock(&f->lock);
    const int64_t got = read_to_user(&f->file, f->offset, buffer, size);
    if (got > 0) {
        f->offset += (uint64_t)got;
    }
    mutex_unlock(&f->lock);
    return got;
}

/* Write the program's `data` (already checked) to a writable file (at its
 * end) or pipe end. */
static int64_t write_to(struct process_file *f, uint64_t data, uint64_t size)
{
    if (f->mode == PROCESS_FILE_SOCKET) {
        uint8_t chunk[PIPE_CHUNK];
        for (uint64_t done = 0; done < size && !sched_exit_requested();) {
            const size_t n = size - done < sizeof chunk ? (size_t)(size - done) : sizeof chunk;
            if (!copy_from_user(chunk, data + done, n)) {
                return SYSCALL_ERROR_BAD_ADDRESS;
            }
            const int sent = tcp_send(f->socket, chunk, n, 10000);
            if (sent != TCP_OK) {
                return done > 0 ? (int64_t)done : network_error(sent);
            }
            done += n;
        }
        return (int64_t)size;
    }
    if (f->mode != PROCESS_FILE_PIPE_WRITE) {
        return write_from_user(&f->file, NULL, data, size, true);
    }
    uint8_t chunk[PIPE_CHUNK];
    uint64_t done = 0;
    while (done < size) {
        const size_t n = size - done < sizeof chunk ? (size_t)(size - done) : sizeof chunk;
        if (!copy_from_user(chunk, data + done, n)) {
            return SYSCALL_ERROR_BAD_ADDRESS;
        }
        const int64_t put = pipe_write(f->pipe, chunk, n);
        if (put < 0) {
            return done > 0 ? (int64_t)done : put == PIPE_BROKEN ? SYSCALL_ERROR_BROKEN_PIPE : -1;
        }
        done += (uint64_t)put;
        if ((size_t)put < n) {
            break; /* the last reader left part way */
        }
    }
    return (int64_t)done;
}

static int64_t sys_read(uint64_t fd, uint64_t buffer, uint64_t size)
{
    struct process_file *file = process_file((int64_t)fd);
    if (file == NULL || !process_file_readable(file)) {
        return SYSCALL_ERROR_BAD_FD;
    }
    if (!user_range(buffer, size, true)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return read_from(file, buffer, size);
}

static int64_t sys_write_fd(uint64_t fd, uint64_t data, uint64_t size)
{
    struct process_file *file = process_file((int64_t)fd);
    if (file == NULL || !process_file_writable(file)) {
        return SYSCALL_ERROR_BAD_FD;
    }
    if (!user_range(data, size, false)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return write_to(file, data, size);
}

/* From standard input: a redirected one, or keys typed (waits for one,
 * then takes what else is waiting). 0 at its end. */
static int64_t sys_read_in(uint64_t buffer, uint64_t size)
{
    if (!user_range(buffer, size, true)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    if (size == 0) {
        return 0;
    }
    struct process_file *in = process_stdin();
    if (in != NULL) {
        return read_from(in, buffer, size);
    }
    char keys[64];
    size_t n = 0;
    const int64_t first = sys_read_key();
    if (first < 0) { /* asked to end while waiting, or not in front */
        return sched_exit_requested() ? -1 : 0;
    }
    keys[n++] = (char)first;
    while (n < size && n < sizeof keys) {
        const int64_t more = sys_poll_key();
        if (more < 0) {
            break;
        }
        keys[n++] = (char)more;
    }
    return copy_to_user(buffer, keys, n) ? (int64_t)n : SYSCALL_ERROR_BAD_ADDRESS;
}

/* fds[0] reads what fds[1] writes, into the program's two 64-bit words. */
static int64_t sys_pipe(uint64_t out)
{
    if (!user_range(out, 16, true)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    const int64_t read_fd = process_file_new();
    if (read_fd < 0) {
        return SYSCALL_ERROR_NO_FD;
    }
    struct process_file *r = process_file_install(read_fd); /* holds the slot */
    if (r == NULL) {
        return file_error(VFS_NO_MEMORY);
    }
    const int64_t write_fd = process_file_new();
    struct process_file *w = write_fd >= 0 ? process_file_install(write_fd) : NULL;
    struct pipe *p = w != NULL ? pipe_create() : NULL;
    const int64_t fds[2] = {read_fd, write_fd};
    if (p == NULL || !copy_to_user(out, fds, sizeof fds)) {
        if (p != NULL) {
            pipe_release(p, false);
            pipe_release(p, true);
        }
        process_file_close_fd(read_fd); /* no pipe yet: nothing else to close */
        if (w != NULL) {
            process_file_close_fd(write_fd);
        }
        return write_fd < 0 ? SYSCALL_ERROR_NO_FD
               : p == NULL  ? file_error(VFS_NO_MEMORY)
                            : SYSCALL_ERROR_BAD_ADDRESS;
    }
    r->mode = PROCESS_FILE_PIPE_READ;
    r->pipe = p;
    w->mode = PROCESS_FILE_PIPE_WRITE;
    w->pipe = p;
    return 0;
}

static int64_t sys_remove(uint64_t path_address)
{
    if (process_denied(PROCESS_DENY_WRITE)) {
        return SYSCALL_ERROR_DENIED;
    }
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    const enum vfs_error error = vfs_remove(path, process_cwd());
    return error == VFS_OK ? 0 : file_error(error);
}

static int64_t sys_mmap(uint64_t length)
{
    if (length == 0 || length > PROCESS_REGION_SPAN) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    const uint64_t address = process_mmap(length);
    return address != 0 ? (int64_t)address : SYSCALL_ERROR_NO_MEMORY;
}

static int64_t sys_share(uint64_t length)
{
    if (length == 0 || length > PROCESS_SHARED_MAX * PAGING_PAGE_SIZE) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    const uint64_t address = process_share(length);
    return address != 0 ? (int64_t)address : SYSCALL_ERROR_NO_MEMORY;
}

static int64_t sys_shared(uint64_t out)
{
    uint64_t length;
    const uint64_t address = process_shared(&length);
    if (address == 0) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    return copy_to_user(out, &length, sizeof length) ? (int64_t)address : SYSCALL_ERROR_BAD_ADDRESS;
}

static int64_t sys_munmap(uint64_t address, uint64_t length)
{
    return process_munmap(address, length) ? 0 : SYSCALL_ERROR_ARGUMENTS;
}

static int64_t sys_mkdir(uint64_t path_address)
{
    if (process_denied(PROCESS_DENY_WRITE)) {
        return SYSCALL_ERROR_DENIED;
    }
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    const enum vfs_error error = vfs_mkdir(path);
    return error == VFS_OK ? 0 : file_error(error);
}

static int64_t sys_chmod(uint64_t path_address, uint64_t mode)
{
    if (process_denied(PROCESS_DENY_WRITE)) {
        return SYSCALL_ERROR_DENIED;
    }
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    if (mode > 07777) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    const enum vfs_error error = vfs_chmod(path, (uint16_t)mode);
    return error == VFS_OK ? 0 : file_error(error);
}

static int64_t sys_getuser(uint64_t name_address)
{
    const uint32_t uid = sched_current_uid();
    char name[ACCOUNT_NAME_MAX + 1];
    users_name(uid, name);
    if (name_address != 0 && (!user_range(name_address, sizeof name, true) ||
                              !copy_to_user(name_address, name, sizeof name))) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return uid;
}

/* Only for the program that has the screen, one guess at a time: others are not
 * asked for it by the person at the machine. */
static int64_t sys_password(uint64_t text)
{
    char password[USERS_PASSWORD_MAX + 1];
    if (!screen_mine()) {
        return SYSCALL_ERROR_DENIED;
    }
    if (text == 0) {
        return users_have_password();
    }
    if (!copy_string_from_user(password, text, sizeof password)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    const bool right = users_check_password(password);
    memset(password, 0, sizeof password);
    return right;
}

/* End child `id` (see sched_kill()): it exits with status 137. */
static int64_t sys_kill(uint64_t id)
{
    if (id == 0 || id > UINT32_MAX || !process_is_child((uint32_t)id)) {
        return SYSCALL_ERROR_NOT_CHILD;
    }
    return sched_kill((uint32_t)id) ? 0 : SYSCALL_ERROR_NOT_CHILD;
}

/* At the descriptor's offset (see seek), over what is there; the offset
 * moves past what was written. */
static int64_t sys_write_at(uint64_t fd, uint64_t data, uint64_t size)
{
    struct process_file *file = process_file((int64_t)fd);
    if (file == NULL || file->mode != PROCESS_FILE_WRITE) {
        return SYSCALL_ERROR_BAD_FD;
    }
    if (!user_range(data, size, false)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    if (size > VFS_WRITE_AT_MAX) {
        return file_error(VFS_TOO_BIG);
    }
    void *copy = kmalloc(size == 0 ? 1 : (size_t)size);
    if (copy == NULL) {
        return file_error(VFS_NO_MEMORY);
    }
    if (!copy_from_user(copy, data, (size_t)size)) {
        kfree(copy);
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    mutex_lock(&file->lock);
    const enum vfs_error error = vfs_file_write_at(&file->file, file->offset, copy, (size_t)size);
    file->offset += error == VFS_OK ? size : 0;
    mutex_unlock(&file->lock);
    kfree(copy);
    if (error != VFS_OK) {
        return file_error(error);
    }
    return (int64_t)size;
}

static int64_t sys_seek(uint64_t fd, uint64_t offset)
{
    struct process_file *file = process_file((int64_t)fd);
    if (file == NULL || (file->mode != PROCESS_FILE_READ && file->mode != PROCESS_FILE_WRITE) ||
        offset > INT64_MAX) {
        return SYSCALL_ERROR_BAD_FD;
    }
    mutex_lock(&file->lock);
    file->offset = offset;
    mutex_unlock(&file->lock);
    return (int64_t)offset;
}

/* Another descriptor, the lowest free one, on open file `fd`'s
 * description: the two share one offset. */
static int64_t sys_dup(uint64_t fd)
{
    const struct process_file *file = process_file((int64_t)fd);
    if (file == NULL || process_file_is_socket(file)) {
        return SYSCALL_ERROR_BAD_FD; /* a socket has one descriptor */
    }
    const int64_t copy = process_file_new();
    if (copy < 0) {
        return SYSCALL_ERROR_NO_FD;
    }
    process_file_share(copy, (struct process_file *)file);
    return copy;
}

struct nth_entry {
    uint64_t wanted, seen;
    bool found, directory;
    char name[PATH_MAX_LENGTH + 2]; /* and a '/' */
};

static void find_nth(void *context, const char *name, bool directory, uint64_t size)
{
    (void)size;
    struct nth_entry *e = context;
    if (e->seen++ != e->wanted) {
        return;
    }
    size_t n = 0;
    for (; name[n] != '\0' && n < PATH_MAX_LENGTH; n++) {
        e->name[n] = name[n];
    }
    if (directory) {
        e->name[n++] = '/';
    }
    e->name[n] = '\0';
    e->found = true;
}

/* The directory's next entry into `buffer`: its name with its NUL, and a
 * '/' after a directory's. Its length; 0 after the last; -3 (and the entry
 * kept for the next call) if it does not fit. */
static int64_t sys_readdir(uint64_t fd, uint64_t buffer, uint64_t size)
{
    struct process_file *dir = process_file((int64_t)fd);
    if (dir == NULL || dir->mode != PROCESS_FILE_DIRECTORY) {
        return SYSCALL_ERROR_BAD_FD;
    }
    struct nth_entry *e = kzalloc(sizeof *e);
    if (e == NULL) {
        return file_error(VFS_NO_MEMORY);
    }
    mutex_lock(&dir->lock);
    e->wanted = dir->offset;
    const enum vfs_error error = vfs_file_list(&dir->file, find_nth, e);
    int64_t result = 0;
    if (error != VFS_OK) {
        result = file_error(error);
    } else if (e->found) {
        const size_t length = strlen(e->name);
        if (size < length + 1) {
            result = SYSCALL_ERROR_ARGUMENTS;
        } else if (!user_range(buffer, length + 1, true) ||
                   !copy_to_user(buffer, e->name, length + 1)) {
            result = SYSCALL_ERROR_BAD_ADDRESS;
        } else {
            dir->offset++;
            result = (int64_t)length;
        }
    }
    mutex_unlock(&dir->lock);
    kfree(e);
    return result;
}

static int64_t sys_chdir(uint64_t path_address)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    struct vfs_stat st;
    enum vfs_error error = vfs_stat(path, &st);
    if (error == VFS_OK && st.directory) {
        error = vfs_access(path, VFS_SEARCH);
    }
    if (error != VFS_OK || !st.directory) {
        return file_error(error != VFS_OK ? error : VFS_NOT_DIRECTORY);
    }
    return process_set_cwd(path) ? 0 : SYSCALL_ERROR_ARGUMENTS;
}

/* The working directory and its NUL into `buffer`; -3 if it does not fit. */
static int64_t sys_getcwd(uint64_t buffer, uint64_t size)
{
    const char *cwd = process_cwd();
    const size_t length = strlen(cwd);
    if (size < length + 1) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    if (!user_range(buffer, length + 1, true) || !copy_to_user(buffer, cwd, length + 1)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return (int64_t)length;
}

/* Two 64-bit words into the program's `out`: the size, and 1 for a
 * directory (0 for a file). */
static int64_t sys_stat(uint64_t path_address, uint64_t out)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path) || !user_range(out, 16, true)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    struct vfs_stat st;
    const enum vfs_error error = vfs_stat(path, &st);
    if (error != VFS_OK) {
        return file_error(error);
    }
    const uint64_t words[2] = {st.size, st.directory ? 1 : 0};
    return copy_to_user(out, words, sizeof words) ? 0 : SYSCALL_ERROR_BAD_ADDRESS;
}

static int64_t sys_screen_size(void)
{
    uint64_t columns = fb_console_columns(), rows = fb_console_rows();
    if (columns == 0 || rows == 0) {
        columns = 80; /* serial only: a terminal's usual size */
        rows = 24;
    }
    return (int64_t)(columns << 16 | rows);
}

static int64_t sys_screen(uint64_t out, uint64_t keys)
{
    if (out == 0) {
        screen_give(sched_current_id());
        return 0;
    }
    if (keys > KEYBOARD_INTERRUPT_NEVER) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    if (!user_range(out, 16, true)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    if (process_denied(PROCESS_DENY_SCREEN) || !process_in_front()) {
        return SYSCALL_ERROR_DENIED;
    }
    if (!screen_mine() && !screen_take()) {
        return SYSCALL_ERROR_BUSY;
    }
    if (!process_in_front()) { /* no longer, and the shell looked before it was taken */
        screen_give(sched_current_id());
        return SYSCALL_ERROR_DENIED;
    }
    if (!screen_begin()) {
        return SYSCALL_ERROR_DENIED;
    }
    keyboard_set_interrupt((enum keyboard_interrupt)keys);
    screen_end();
    const struct framebuffer_info *fb = framebuffer_get();
    const uint64_t size[2] = {fb->width, fb->height};
    return copy_to_user(out, size, sizeof size) ? 0 : SYSCALL_ERROR_BAD_ADDRESS;
}

/* As user/lib/aureon.h has them: 64-bit words. */
struct user_picture {
    uint64_t pixels, stride; /* 0x00RRGGBB, row by row; pixels from a row to the next */
    uint64_t x, y, width, height;
};

static int64_t sys_draw(uint64_t address)
{
    struct user_picture p;
    if (!copy_from_user(&p, address, sizeof p)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    if (!screen_mine()) {
        return SYSCALL_ERROR_DENIED;
    }
    const struct framebuffer_info *fb = framebuffer_get();
    if (p.x > fb->width || p.width > fb->width - p.x || p.y > fb->height ||
        p.height > fb->height - p.y || p.stride < p.width || p.stride > UINT32_MAX) {
        return SYSCALL_ERROR_ARGUMENTS;
    }
    if (p.pixels >= UINT64_MAX / 2) { /* so that no row's address wraps around */
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return screen_draw(p.pixels, p.stride, (uint32_t)p.x, (uint32_t)p.y, (uint32_t)p.width,
                       (uint32_t)p.height)
               ? 0
               : SYSCALL_ERROR_BAD_ADDRESS;
}

/* Which of the descriptors in the bits `fds` are pipes that would not make
 * a read, or the write of a byte, wait; or an error if one is no pipe. */
static int64_t ready_pipes(uint64_t fds)
{
    int64_t ready = 0;
    for (int64_t fd = 0; fd < 64; fd++) {
        if ((fds & 1ull << fd) == 0) {
            continue;
        }
        const struct process_file *f = process_file(fd);
        if (f == NULL ||
            (f->mode != PROCESS_FILE_PIPE_READ && f->mode != PROCESS_FILE_PIPE_WRITE)) {
            return SYSCALL_ERROR_BAD_FD;
        }
        const bool now =
            f->mode == PROCESS_FILE_PIPE_READ ? pipe_readable(f->pipe) : pipe_writable(f->pipe);
        ready |= now ? (int64_t)1 << fd : 0;
    }
    return ready;
}

struct user_event {
    uint64_t timeout_ms, fds; /* in: 0: do not wait; pipes read from, a bit each */
    int64_t key;              /* out: -1: none */
    uint64_t x, y, buttons, clicks;
    int64_t wheel;
};

static int64_t sys_event(uint64_t address)
{
    struct user_event e;
    if (!user_range(address, sizeof e, true) || !copy_from_user(&e, address, sizeof e)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    if (!screen_mine()) {
        return SYSCALL_ERROR_DENIED;
    }
    if (ready_pipes(e.fds) < 0) {
        return SYSCALL_ERROR_BAD_FD;
    }
    for (int64_t fd = 0; fd < PROCESS_FILES; fd++) {
        if ((e.fds & 1ull << fd) != 0 && process_file(fd)->mode != PROCESS_FILE_PIPE_READ) {
            return SYSCALL_ERROR_BAD_FD;
        }
    }
    const uint64_t tick_ms = pit_tick_length_ns() / 1000000u;
    const uint64_t start = pit_ticks();
    const uint64_t limit =
        tick_ms == 0 ? e.timeout_ms : e.timeout_ms / tick_ms + (e.timeout_ms % tick_ms != 0);
    struct screen_mouse mouse;
    char key = 0;
    bool mine, typed = false, happened = false;
    for (;;) {
        wait_prepare(&input_wait); /* before the checks: kernel/sched/waitq.h */
        for (int64_t fd = 0; fd < PROCESS_FILES; fd++) {
            if ((e.fds & 1ull << fd) != 0) {
                wait_prepare(pipe_read_queue(process_file(fd)->pipe));
            }
        }
        mine = screen_begin();
        if (!mine) { /* taken away: the keys are not for this one */
            break;
        }
        const bool used = screen_mouse_take(&mouse);
        typed = keyboard_read_key(&key);
        screen_end();
        happened = typed || used || ready_pipes(e.fds) != 0;
        const uint64_t waited = pit_ticks() - start;
        if (happened || waited >= limit || sched_exit_requested()) {
            break;
        }
        wait_sleep(limit - waited);
    }
    for (int64_t fd = 0; fd < PROCESS_FILES; fd++) {
        if ((e.fds & 1ull << fd) != 0) {
            wait_finish(pipe_read_queue(process_file(fd)->pipe));
        }
    }
    wait_finish(&input_wait);
    if (!mine) {
        return SYSCALL_ERROR_DENIED;
    }
    e.key = typed ? (uint8_t)key : -1;
    e.x = mouse.x;
    e.y = mouse.y;
    e.buttons = mouse.buttons;
    e.clicks = mouse.clicks;
    e.wheel = mouse.wheel;
    return copy_to_user(address, &e, sizeof e) ? happened : SYSCALL_ERROR_BAD_ADDRESS;
}

void syscall_dispatch(struct interrupt_frame *frame)
{
    int64_t result = 0;
    if ((frame->cs & 3) != 3) {
        frame->rax = (uint64_t)SYSCALL_ERROR_BAD_CALL; /* only from user mode */
        return;
    }
    const bool enabled = cpu_interrupts_save(); /* counted on the CPU it came in on */
    __atomic_fetch_add(&smp_cpus[smp_cpu_index()].user_calls, 1, __ATOMIC_RELAXED);
    cpu_interrupts_restore(enabled);
    switch (frame->rax) {
    case SYS_EXIT:
        process_record_exit(sched_current_id(), (int)(int32_t)frame->rdi);
        sched_exit();
    case SYS_WRITE:
        result = sys_write(frame->rdi, frame->rsi);
        break;
    case SYS_READ_KEY:
        result = sys_read_key();
        break;
    case SYS_SLEEP: {
        const uint64_t tick_ms = pit_tick_length_ns() / 1000000u;
        /* Rounded up, without wrapping for a huge time. */
        sched_sleep(tick_ms == 0 ? frame->rdi : frame->rdi / tick_ms + (frame->rdi % tick_ms != 0));
        break;
    }
    case SYS_TIME:
        result = (int64_t)milliseconds();
        break;
    case SYS_GETPID:
        result = sched_current_id();
        break;
    case SYS_YIELD:
        sched_yield();
        break;
    case SYS_READ_FILE:
        result = sys_read_file(frame->rdi, frame->rsi, frame->rdx);
        break;
    case SYS_WRITE_FILE:
    case SYS_APPEND_FILE:
        result = sys_write_file(frame->rdi, frame->rsi, frame->rdx, frame->rax == SYS_APPEND_FILE);
        break;
    case SYS_LIST:
        result = sys_list(frame->rdi, frame->rsi, frame->rdx);
        break;
    case SYS_POLL_KEY:
        result = sys_poll_key();
        break;
    case SYS_CLEAR:
    case SYS_MOVE_CURSOR:
        /* A background program may add lines, not touch what others wrote. */
        if (!process_in_front()) {
            result = SYSCALL_ERROR_DENIED;
        } else if (frame->rax == SYS_CLEAR) {
            console_clear();
        } else {
            console_move_cursor((uint32_t)frame->rdi, (uint32_t)frame->rsi);
        }
        break;
    case SYS_SCREEN_SIZE:
        result = sys_screen_size();
        break;
    case SYS_SPAWN:
        result = sys_spawn(frame->rdi, frame->rsi, frame->rdx);
        break;
    case SYS_WAIT:
        result = sys_wait(frame->rdi, frame->rsi);
        break;
    case SYS_OPEN:
        result = sys_open(frame->rdi, frame->rsi);
        break;
    case SYS_CLOSE:
        result = sys_close(frame->rdi);
        break;
    case SYS_READ:
        result = sys_read(frame->rdi, frame->rsi, frame->rdx);
        break;
    case SYS_WRITE_FD:
        result = sys_write_fd(frame->rdi, frame->rsi, frame->rdx);
        break;
    case SYS_SEEK:
        result = sys_seek(frame->rdi, frame->rsi);
        break;
    case SYS_CHDIR:
        result = sys_chdir(frame->rdi);
        break;
    case SYS_GETCWD:
        result = sys_getcwd(frame->rdi, frame->rsi);
        break;
    case SYS_STAT:
        result = sys_stat(frame->rdi, frame->rsi);
        break;
    case SYS_DUP:
        result = sys_dup(frame->rdi);
        break;
    case SYS_READDIR:
        result = sys_readdir(frame->rdi, frame->rsi, frame->rdx);
        break;
    case SYS_WRITE_AT:
        result = sys_write_at(frame->rdi, frame->rsi, frame->rdx);
        break;
    case SYS_SPAWN_IO:
        result = sys_spawn_io(frame->rdi, frame->rsi, frame->rdx, false);
        break;
    case SYS_PIPE:
        result = sys_pipe(frame->rdi);
        break;
    case SYS_KILL:
        result = sys_kill(frame->rdi);
        break;
    case SYS_READ_IN:
        result = sys_read_in(frame->rdi, frame->rsi);
        break;
    case SYS_REMOVE:
        result = sys_remove(frame->rdi);
        break;
    case SYS_MKDIR:
        result = sys_mkdir(frame->rdi);
        break;
    case SYS_MMAP:
        result = sys_mmap(frame->rdi);
        break;
    case SYS_MUNMAP:
        result = sys_munmap(frame->rdi, frame->rsi);
        break;
    case SYS_CONNECT:
        result = sys_connect(frame->rdi, frame->rsi);
        break;
    case SYS_LISTEN:
        result = sys_listen(frame->rdi);
        break;
    case SYS_ACCEPT:
        result = sys_accept(frame->rdi, frame->rsi);
        break;
    case SYS_CHMOD:
        result = sys_chmod(frame->rdi, frame->rsi);
        break;
    case SYS_LOOKUP:
        result = sys_lookup(frame->rdi);
        break;
    case SYS_UDP_OPEN:
        result = sys_udp_open(frame->rdi);
        break;
    case SYS_UDP_SEND:
        result = sys_udp_send(frame->rdi, frame->rsi);
        break;
    case SYS_UDP_RECEIVE:
        result = sys_udp_receive(frame->rdi, frame->rsi);
        break;
    case SYS_PING:
        result = sys_ping(frame->rdi);
        break;
    case SYS_TIMEOUT:
        result = sys_timeout(frame->rdi, frame->rsi);
        break;
    case SYS_SCREEN:
        result = sys_screen(frame->rdi, frame->rsi);
        break;
    case SYS_DRAW:
        result = sys_draw(frame->rdi);
        break;
    case SYS_EVENT:
        result = sys_event(frame->rdi);
        break;
    case SYS_SHARE:
        result = sys_share(frame->rdi);
        break;
    case SYS_SHARED:
        result = sys_shared(frame->rdi);
        break;
    case SYS_SPAWN_SHARED:
        result = sys_spawn_io(frame->rdi, frame->rsi, frame->rdx, true);
        break;
    case SYS_POWER:
        /* Who has the screen is who sits at the machine, and could type
         * `shutdown` in the shell. */
        if (!screen_mine()) {
            result = SYSCALL_ERROR_DENIED;
            break;
        }
        console_write(frame->rdi != 0 ? "[power] restarting\n" : "[power] powering off\n");
        if (frame->rdi != 0) {
            power_restart();
        }
        power_off();
    case SYS_PASSWORD:
        result = sys_password(frame->rdi);
        break;
    case SYS_READY:
        result = ready_pipes(frame->rdi);
        break;
    case SYS_GETUSER:
        result = sys_getuser(frame->rdi);
        break;
    case SYS_RESTRICT:
        if (((frame->rdi | frame->rsi) & ~(uint64_t)PROCESS_DENY_ALL) != 0) {
            result = SYSCALL_ERROR_ARGUMENTS; /* a right this kernel does not know */
        } else {
            process_restrict((uint32_t)frame->rdi, (uint32_t)frame->rsi);
        }
        break;
    default:
        result = SYSCALL_ERROR_BAD_CALL;
        break;
    }
    frame->rax = (uint64_t)result;
    if (sched_exit_requested()) {
        process_end_requested(); /* Ctrl+C or kill: before returning to it */
    }
}
