/*
 * kernel/process.c - User programs. See process.h.
 */
#include "kernel/process.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "kernel/console.h"
#include "kernel/sched.h"
#include "lib/elf.h"
#include "lib/format.h"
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

/* The last few exits, oldest overwritten first. */
#define EXIT_RECORDS 32
static struct {
    uint32_t id; /* 0: unused */
    int status;
} exits[EXIT_RECORDS];
static size_t next_exit;

void process_record_exit(uint32_t id, int status)
{
    const bool enabled = cpu_interrupts_save();
    for (size_t i = 0; i < EXIT_RECORDS; i++) {
        if (exits[i].id == id) {
            exits[i].status = status;
            cpu_interrupts_restore(enabled);
            return;
        }
    }
    exits[next_exit].id = id;
    exits[next_exit].status = status;
    next_exit = (next_exit + 1) % EXIT_RECORDS;
    cpu_interrupts_restore(enabled);
}

bool process_exit_status(uint32_t id, int *status)
{
    for (size_t i = 0; i < EXIT_RECORDS; i++) {
        if (exits[i].id == id && id != 0) {
            *status = exits[i].status;
            return true;
        }
    }
    return false;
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
        id = sched_spawn_in(space, name, run, start);
        if (id == 0) {
            *error = "too many threads";
        }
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
