/*
 * kernel/process.c - User programs. See process.h.
 */
#include "kernel/process.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include "kernel/shell.h"
#include "lib/elf.h"
#include "lib/format.h"
#include "lib/path.h"
#include "lib/string.h"
#include "mm/kheap.h"
#include "mm/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void enter_user_mode(uint64_t rip, uint64_t rsp, uint64_t rdi, uint64_t rsi);

/* What the new thread needs to enter ring 3. */
struct start {
    uint64_t entry;
    uint64_t stack;
    uint64_t argc;
    uint64_t argv;
};

static void run(void *argument)
{
    /* Its address space is already loaded (see schedule()). */
    struct start start = *(struct start *)argument;
    kfree(argument);
    enter_user_mode(start.entry, start.stack, start.argc, start.argv);
}

static void copy(uint8_t *to, const uint8_t *from, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        to[i] = from[i];
    }
}

/* Map and fill one segment's pages. */
static bool load_segment(uint64_t space, const uint8_t *file, const struct elf_segment *segment)
{
    uint64_t flags = 0;
    if ((segment->flags & ELF_PF_W) != 0) {
        flags |= PTE_WRITABLE;
    }
    if ((segment->flags & ELF_PF_X) == 0) {
        flags |= PTE_NO_EXECUTE;
    }
    const uint64_t first = segment->address & ~(uint64_t)(PAGING_PAGE_SIZE - 1);
    const uint64_t end = segment->address + segment->memory_size;
    const uint64_t file_end = segment->address + segment->file_size;
    for (uint64_t page = first; page < end; page += PAGING_PAGE_SIZE) {
        uint8_t *memory = (uint8_t *)(uintptr_t)vmm_space_map_new(space, page, flags);
        if (memory == NULL) {
            return false;
        }
        /* The part of the file's bytes that falls in this page. */
        const uint64_t from = page > segment->address ? page : segment->address;
        const uint64_t to = page + PAGING_PAGE_SIZE < file_end ? page + PAGING_PAGE_SIZE : file_end;
        if (from < to) {
            copy(memory + (from - page), file + segment->file_offset + (from - segment->address),
                 to - from);
        }
    }
    return true;
}

/*
 * Map the stack and put the arguments at its top: the strings, then the
 * argv array (NULL-terminated) below them. Returns the initial RSP, 16-byte
 * aligned, or 0.
 */
static uint64_t build_stack(uint64_t space, size_t argc, char *const argv[], uint64_t *argv_out)
{
    uint8_t *top_page = NULL;
    for (unsigned int i = 0; i < PROCESS_STACK_PAGES; i++) {
        const uint64_t page = PROCESS_STACK_TOP - (uint64_t)(i + 1) * PAGING_PAGE_SIZE;
        uint8_t *memory =
            (uint8_t *)(uintptr_t)vmm_space_map_new(space, page, PTE_WRITABLE | PTE_NO_EXECUTE);
        if (memory == NULL) {
            return 0;
        }
        if (i == 0) {
            top_page = memory;
        }
    }
    /* Everything fits in the top page (PROCESS_ARGS_MAX < 4096). */
    const uint64_t page_base = PROCESS_STACK_TOP - PAGING_PAGE_SIZE;
    uint64_t at = PROCESS_STACK_TOP;
    uint64_t pointers[PROCESS_ARGC_MAX + 1];
    if (argc > PROCESS_ARGC_MAX) {
        return 0; /* process_spawn() refuses these first */
    }
    for (size_t i = argc; i > 0; i--) {
        const char *text = argv[i - 1];
        size_t length = 0;
        while (text[length] != '\0') {
            length++;
        }
        if (PROCESS_STACK_TOP - (at - length - 1) > PROCESS_ARGS_MAX) {
            return 0;
        }
        at -= length + 1;
        copy(top_page + (at - page_base), (const uint8_t *)text, length + 1);
        pointers[i - 1] = at;
    }
    pointers[argc] = 0;
    at &= ~(uint64_t)15;
    at -= ((argc + 1) * 8 + 15) & ~(uint64_t)15;
    copy(top_page + (at - page_base), (const uint8_t *)pointers, (argc + 1) * 8);
    *argv_out = at;
    return at;
}

/* One per program, from its spawn until its exit status is collected.
 * Changed only with interrupts off. */
static struct process {
    uint32_t id;     /* its thread's id; 0: a free slot */
    uint32_t parent; /* the thread that spawned it */
    bool exited;
    int status;
    uint64_t exit_order; /* to give up the oldest unwaited exit first */
    char cwd[PATH_MAX_LENGTH + 1];
    struct process_file files[PROCESS_FILES];
} processes[PROCESS_MAX];
static uint64_t exits_so_far;

static struct process *find(uint32_t id)
{
    for (size_t i = 0; id != 0 && i < PROCESS_MAX; i++) {
        if (processes[i].id == id) {
            return &processes[i];
        }
    }
    return NULL;
}

/* A free slot; else the one whose program ended longest ago unwaited (or
 * whose thread is gone without an exit, which should not happen). NULL if
 * every slot's program is running. Called with interrupts off. */
static struct process *claim(void)
{
    struct process *oldest = NULL;
    for (size_t i = 0; i < PROCESS_MAX; i++) {
        struct process *p = &processes[i];
        if (p->id == 0) {
            return p;
        }
        if (!p->exited && !sched_alive(p->id)) {
            return p;
        }
        if (p->exited && (oldest == NULL || p->exit_order < oldest->exit_order)) {
            oldest = p;
        }
    }
    return oldest;
}

void process_record_exit(uint32_t id, int status)
{
    const bool enabled = cpu_interrupts_save();
    struct process *p = find(id);
    if (p != NULL && !p->exited) {
        p->exited = true;
        p->status = status;
        p->exit_order = ++exits_so_far;
    }
    cpu_interrupts_restore(enabled);
}

bool process_exit_status(uint32_t id, int *status)
{
    const bool enabled = cpu_interrupts_save();
    struct process *p = find(id);
    const bool found = p != NULL && p->exited;
    if (found) {
        *status = p->status;
        p->id = 0; /* collected: the slot is free */
    }
    cpu_interrupts_restore(enabled);
    return found;
}

bool process_is_child(uint32_t id)
{
    const bool enabled = cpu_interrupts_save();
    const struct process *p = find(id);
    const bool child = p != NULL && p->parent == sched_current_id();
    cpu_interrupts_restore(enabled);
    return child;
}

const char *process_cwd(void)
{
    const struct process *p = find(sched_current_id());
    return p != NULL ? p->cwd : shell_cwd();
}

uint32_t process_spawn(const char *name, const void *data, size_t size, size_t argc,
                       char *const argv[], const char **error)
{
    if (argc > PROCESS_ARGC_MAX) {
        /* The program is told argc: never a count larger than argv. */
        *error = "too many arguments";
        return 0;
    }
    struct elf_image image;
    const enum elf_result result = elf_parse(data, size, &image);
    if (result != ELF_OK) {
        *error = elf_result_name(result);
        return 0;
    }
    *error = "out of memory";
    const uint64_t space = vmm_space_create();
    if (space == 0) {
        return 0;
    }
    struct start *start = kmalloc(sizeof *start);
    bool ok = start != NULL;
    for (size_t i = 0; ok && i < image.segment_count; i++) {
        ok = load_segment(space, data, &image.segments[i]);
    }
    if (ok) {
        start->entry = image.entry;
        start->argc = argc;
        start->stack = build_stack(space, argc, argv, &start->argv);
        if (start->stack == 0) {
            ok = false;
            *error = "arguments too long, or out of memory";
        }
    }
    uint32_t id = 0;
    if (ok) {
        /* Interrupts off: the program cannot run, and exit, before its
         * slot carries its id. */
        const bool enabled = cpu_interrupts_save();
        struct process *p = claim();
        if (p == NULL) {
            *error = "too many programs";
        } else {
            const char *cwd = process_cwd(); /* the spawner's */
            id = sched_spawn_in(space, name, run, start);
            if (id == 0) {
                *error = "too many threads";
            } else {
                size_t n = 0;
                for (; cwd[n] != '\0' && n < PATH_MAX_LENGTH; n++) {
                    p->cwd[n] = cwd[n];
                }
                p->cwd[n] = '\0';
                for (size_t f = 0; f < PROCESS_FILES; f++) {
                    p->files[f].open = false;
                }
                p->id = id;
                p->parent = sched_current_id();
                p->exited = false;
            }
        }
        cpu_interrupts_restore(enabled);
    }
    if (id == 0) {
        kfree(start);
        vmm_space_destroy(space);
    }
    return id;
}

static const char *fault_name(uint64_t vector)
{
    switch (vector) {
    case 0:
        return "divide error";
    case 6:
        return "invalid instruction";
    case 13:
        return "general protection fault";
    case 14:
        return "page fault";
    default:
        return "CPU exception";
    }
}

__attribute__((noreturn)) void process_end_requested(void)
{
    process_record_exit(sched_current_id(),
                        sched_current_killed() ? PROCESS_STATUS_KILLED : PROCESS_STATUS_INTERRUPT);
    sched_exit();
}

__attribute__((noreturn)) void process_fault(uint64_t vector, uint64_t rip, uint64_t address)
{
    char hex[FORMAT_HEX_U64_BUFFER_SIZE];
    console_write("[process] ");
    console_write(sched_current_name());
    console_write(": ");
    console_write(fault_name(vector));
    format_hex_u64(hex, sizeof hex, rip, 16);
    console_write(" at rip=");
    console_write(hex);
    if (vector == 14) {
        format_hex_u64(hex, sizeof hex, address, 16);
        console_write(", address ");
        console_write(hex);
    }
    console_write("; process ended\n");
    process_record_exit(sched_current_id(), PROCESS_STATUS_FAULT);
    sched_exit();
}

struct process_file *process_file(int64_t fd)
{
    struct process *p = find(sched_current_id());
    if (p == NULL || fd < 0 || fd >= PROCESS_FILES || !p->files[fd].open) {
        return NULL;
    }
    return &p->files[fd];
}

int64_t process_file_new(void)
{
    struct process *p = find(sched_current_id());
    for (int64_t fd = 0; p != NULL && fd < PROCESS_FILES; fd++) {
        if (!p->files[fd].open) {
            return fd;
        }
    }
    return -1;
}

struct process_file *process_file_slot(int64_t fd)
{
    struct process *p = find(sched_current_id());
    return p != NULL && fd >= 0 && fd < PROCESS_FILES ? &p->files[fd] : NULL;
}

bool process_set_cwd(const char *path)
{
    struct process *p = find(sched_current_id());
    size_t n = 0;
    while (path[n] != '\0') {
        if (++n > PATH_MAX_LENGTH) {
            return false;
        }
    }
    if (p == NULL) {
        return false;
    }
    memcpy(p->cwd, path, n + 1);
    return true;
}
