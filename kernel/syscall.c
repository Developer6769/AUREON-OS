/*
 * kernel/syscall.c - System calls. See syscall.h.
 */
#include "kernel/syscall.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "drivers/input/keyboard.h"
#include "drivers/timer/pit.h"
#include "drivers/video/fb_console.h"
#include "kernel/console.h"
#include "kernel/process.h"
#include "kernel/sched.h"
#include "kernel/usercopy.h"
#include "kernel/vfs.h"
#include "lib/path.h"
#include "lib/string.h"
#include "mm/kheap.h"
#include "mm/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static int64_t sys_write(uint64_t buffer, uint64_t length)
{
    if (!user_range(buffer, length, false)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    char chunk[129];
    for (uint64_t done = 0; done < length;) {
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

static int64_t sys_read_key(void)
{
    for (;;) {
        char c;
        cpu_disable_interrupts();
        if (keyboard_read_char(&c)) {
            return (uint8_t)c;
        }
        if (sched_exit_requested()) {
            return -1; /* the dispatcher ends the program */
        }
        sched_sleep(1);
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
    return SYSCALL_ERROR_FILE - (int64_t)error;
}

/* Bytes read_file passes through the kernel at a time. */
#define READ_CHUNK 16384u

/* Read up to `size` bytes of `path` from `offset` into the program's
 * `buffer` (already checked): only what was asked, a chunk at a time,
 * never the whole file into the kernel heap. Bytes read, or an error. */
static int64_t read_to_user(const char *path, uint64_t offset, uint64_t buffer, uint64_t size)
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
        const enum vfs_error error = vfs_read(path, offset + total, chunk, want, &got);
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
    return read_to_user(path, 0, buffer, size);
}

/* Replace `path`, or add to it, with `size` bytes of the program's `data`
 * (already checked). `size`, or an error. */
static int64_t write_from_user(const char *path, uint64_t data, uint64_t size, bool append)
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
    const enum vfs_error error = vfs_write(path, copy, (size_t)size, append);
    kfree(copy);
    return error == VFS_OK ? (int64_t)size : file_error(error);
}

static int64_t sys_write_file(uint64_t path_address, uint64_t data, uint64_t size, bool append)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path) || !user_range(data, size, false)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return write_from_user(path, data, size, append);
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
    char c;
    cpu_disable_interrupts();
    const bool got = keyboard_read_char(&c);
    cpu_enable_interrupts();
    return got ? (uint8_t)c : -1;
}

/* Copy a NULL-ended argv from user memory: strings into `strings`
 * (PROCESS_ARGS_MAX bytes), pointers to them into `argv`. Returns argc, or
 * a negative error. */
static int64_t user_argv(uint64_t address, char *strings, char *argv[PROCESS_ARGC_MAX])
{
    size_t argc = 0, used = 0;
    for (;; argc++) {
        uint64_t pointer;
        if (!copy_from_user(&pointer, address + argc * sizeof pointer, sizeof pointer)) {
            return SYSCALL_ERROR_BAD_ADDRESS;
        }
        if (pointer == 0) {
            return argc == 0 ? SYSCALL_ERROR_ARGUMENTS : (int64_t)argc;
        }
        if (argc == PROCESS_ARGC_MAX || used == PROCESS_ARGS_MAX) {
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

static int64_t sys_spawn(uint64_t path_address, uint64_t argv_address)
{
    char path[PATH_MAX_LENGTH + 1];
    if (!user_path(path_address, path)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    char *strings = kmalloc(PROCESS_ARGS_MAX);
    if (strings == NULL) {
        return SYSCALL_ERROR_CANNOT_RUN;
    }
    char *argv[PROCESS_ARGC_MAX];
    int64_t result = user_argv(argv_address, strings, argv);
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
            const uint32_t id = process_spawn(name, data, size, (size_t)result, argv, &why);
            kfree(data);
            result = id != 0 ? (int64_t)id : SYSCALL_ERROR_CANNOT_RUN;
        }
    }
    kfree(strings);
    return result;
}

static int64_t sys_wait(uint64_t id)
{
    if (id == 0 || id > UINT32_MAX || !process_is_child((uint32_t)id)) {
        return SYSCALL_ERROR_NOT_CHILD;
    }
    while (sched_alive((uint32_t)id)) {
        if (sched_exit_requested()) {
            return -1; /* the dispatcher ends the program */
        }
        sched_sleep(1);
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
    const int64_t fd = process_file_new();
    if (fd < 0) {
        return SYSCALL_ERROR_NO_FD;
    }
    struct vfs_stat st;
    enum vfs_error error = vfs_stat(path, &st);
    if (mode == OPEN_DIRECTORY) {
        if (error != VFS_OK || !st.directory) {
            return file_error(error != VFS_OK ? error : VFS_NOT_DIRECTORY);
        }
        struct process_file *dir = process_file_slot(fd);
        dir->mode = PROCESS_FILE_DIRECTORY;
        dir->offset = 0;
        memcpy(dir->path, path, sizeof dir->path);
        dir->open = true;
        return fd;
    }
    if (error == VFS_OK && st.directory) {
        return file_error(VFS_IS_DIRECTORY);
    }
    if (mode == OPEN_READ && error != VFS_OK) {
        return file_error(error);
    }
    if (mode == OPEN_WRITE || (mode == OPEN_APPEND && error == VFS_NOT_FOUND)) {
        error = vfs_write(path, "", 0, false);
        if (error != VFS_OK) {
            return file_error(error);
        }
    }
    struct process_file *file = process_file_slot(fd);
    file->mode = mode == OPEN_READ ? PROCESS_FILE_READ : PROCESS_FILE_WRITE;
    file->offset = 0;
    memcpy(file->path, path, sizeof file->path);
    file->open = true;
    return fd;
}

static int64_t sys_close(uint64_t fd)
{
    struct process_file *file = process_file((int64_t)fd);
    if (file == NULL) {
        return SYSCALL_ERROR_BAD_FD;
    }
    file->open = false;
    return 0;
}

static int64_t sys_read(uint64_t fd, uint64_t buffer, uint64_t size)
{
    struct process_file *file = process_file((int64_t)fd);
    if (file == NULL || file->mode != PROCESS_FILE_READ) {
        return SYSCALL_ERROR_BAD_FD;
    }
    if (!user_range(buffer, size, true)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    const int64_t got = read_to_user(file->path, file->offset, buffer, size);
    if (got > 0) {
        file->offset += (uint64_t)got;
    }
    return got;
}

static int64_t sys_write_fd(uint64_t fd, uint64_t data, uint64_t size)
{
    struct process_file *file = process_file((int64_t)fd);
    if (file == NULL || file->mode != PROCESS_FILE_WRITE) {
        return SYSCALL_ERROR_BAD_FD;
    }
    if (!user_range(data, size, false)) {
        return SYSCALL_ERROR_BAD_ADDRESS;
    }
    return write_from_user(file->path, data, size, true);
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
    const enum vfs_error error = vfs_write_at(file->path, file->offset, copy, (size_t)size);
    kfree(copy);
    if (error != VFS_OK) {
        return file_error(error);
    }
    file->offset += size;
    return (int64_t)size;
}

static int64_t sys_seek(uint64_t fd, uint64_t offset)
{
    struct process_file *file = process_file((int64_t)fd);
    if (file == NULL || file->mode == PROCESS_FILE_DIRECTORY || offset > INT64_MAX) {
        return SYSCALL_ERROR_BAD_FD;
    }
    file->offset = offset;
    return (int64_t)offset;
}

/* A copy of open file `fd` in the lowest free descriptor. Files are kept
 * by path, so the copy's read offset is its own from here on. */
static int64_t sys_dup(uint64_t fd)
{
    const struct process_file *file = process_file((int64_t)fd);
    if (file == NULL) {
        return SYSCALL_ERROR_BAD_FD;
    }
    const int64_t copy = process_file_new();
    if (copy < 0) {
        return SYSCALL_ERROR_NO_FD;
    }
    *process_file_slot(copy) = *file;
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
    e->wanted = dir->offset;
    const enum vfs_error error = vfs_list(dir->path, find_nth, e);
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
    const enum vfs_error error = vfs_stat(path, &st);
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

static uint64_t milliseconds(void)
{
    return pit_ticks() * (pit_tick_length_ns() / 1000u) / 1000u;
}

void syscall_dispatch(struct interrupt_frame *frame)
{
    int64_t result = 0;
    if ((frame->cs & 3) != 3) {
        frame->rax = (uint64_t)SYSCALL_ERROR_BAD_CALL; /* only from user mode */
        return;
    }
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
        sched_sleep(tick_ms == 0 ? frame->rdi : (frame->rdi + tick_ms - 1) / tick_ms);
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
        console_clear();
        break;
    case SYS_MOVE_CURSOR:
        console_move_cursor((uint32_t)frame->rdi, (uint32_t)frame->rsi);
        break;
    case SYS_SCREEN_SIZE:
        result = sys_screen_size();
        break;
    case SYS_SPAWN:
        result = sys_spawn(frame->rdi, frame->rsi);
        break;
    case SYS_WAIT:
        result = sys_wait(frame->rdi);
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
    default:
        result = SYSCALL_ERROR_BAD_CALL;
        break;
    }
    frame->rax = (uint64_t)result;
    if (sched_exit_requested()) {
        process_end_requested(); /* Ctrl+C or kill: before returning to it */
    }
}
