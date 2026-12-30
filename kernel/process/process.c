/*
 * kernel/process/process.c - User programs. See process.h.
 */
#include "kernel/process/process.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "arch/x86_64/spinlock.h"
#include "kernel/net/net.h"
#include "kernel/net/tcp.h"
#include "kernel/process/pipe.h"
#include "kernel/random.h"
#include "kernel/sched/sched.h"
#include "kernel/ui/console.h"
#include "kernel/ui/screen.h"
#include "kernel/ui/shell.h"
#include "lib/elf.h"
#include "lib/format.h"
#include "lib/fs/path.h"
#include "lib/string.h"
#include "mm/kheap.h"
#include "mm/pmm.h"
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

/* Guards the process table (below). Taken before the scheduler's lock. */
static struct spinlock process_lock = SPINLOCK_INIT("process: lock taken twice on one CPU");

static void run(void *argument)
{
    /* Another CPU may start it while process_spawn() still fills its slot
     * (standard input and output, directory) under process_lock: wait for
     * that, or its first writes would find no slot and go to the console. */
    const bool enabled = spin_lock_irqsave(&process_lock);
    spin_unlock_irqrestore(&process_lock, enabled);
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
/* `base` is added to the address in the file. */
static bool load_segment(uint64_t space, const uint8_t *file, const struct elf_segment *segment,
                         uint64_t base)
{
    uint64_t flags = 0;
    if ((segment->flags & ELF_PF_W) != 0) {
        flags |= PTE_WRITABLE;
    }
    if ((segment->flags & ELF_PF_X) == 0) {
        flags |= PTE_NO_EXECUTE;
    }
    const uint64_t address = base + segment->address;
    const uint64_t first = address & ~(uint64_t)(PAGING_PAGE_SIZE - 1);
    const uint64_t end = address + segment->memory_size;
    const uint64_t file_end = address + segment->file_size;
    for (uint64_t page = first; page < end; page += PAGING_PAGE_SIZE) {
        uint8_t *memory = (uint8_t *)(uintptr_t)vmm_space_map_new(space, page, flags);
        if (memory == NULL) {
            return false;
        }
        /* The part of the file's bytes that falls in this page. */
        const uint64_t from = page > address ? page : address;
        const uint64_t to = page + PAGING_PAGE_SIZE < file_end ? page + PAGING_PAGE_SIZE : file_end;
        if (from < to) {
            copy(memory + (from - page), file + segment->file_offset + (from - address), to - from);
        }
    }
    return true;
}

/*
 * Map the stack and put the arguments at its top: the strings, then the
 * argv array (NULL-terminated) below them. Returns the initial RSP, 16-byte
 * aligned, or 0.
 */
/* Copy `count` strings below `*at` in the top page, their addresses into
 * `pointers`. False if they pass PROCESS_ARGS_MAX. */
static bool push_strings(uint8_t *top_page, uint64_t page_base, uint64_t top, uint64_t *at,
                         size_t count, char *const strings[], uint64_t *pointers)
{
    for (size_t i = count; i > 0; i--) {
        const char *text = strings[i - 1];
        size_t length = 0;
        while (text[length] != '\0') {
            length++;
        }
        if (top - (*at - length - 1) > PROCESS_ARGS_MAX) {
            return false;
        }
        *at -= length + 1;
        copy(top_page + (*at - page_base), (const uint8_t *)text, length + 1);
        pointers[i - 1] = *at;
    }
    return true;
}

static uint64_t build_stack(uint64_t space, uint64_t top, size_t argc, char *const argv[],
                            size_t envc, char *const envp[], uint64_t *argv_out)
{
    uint8_t *top_page = NULL;
    for (unsigned int i = 0; i < PROCESS_STACK_PAGES; i++) {
        const uint64_t page = top - (uint64_t)(i + 1) * PAGING_PAGE_SIZE;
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
    const uint64_t page_base = top - PAGING_PAGE_SIZE;
    uint64_t at = top;
    /* argv, its NULL, envp, its NULL: one array. */
    uint64_t pointers[PROCESS_ARGC_MAX + 1 + PROCESS_ENVC_MAX + 1];
    if (argc > PROCESS_ARGC_MAX || envc > PROCESS_ENVC_MAX) {
        return 0; /* process_spawn() refuses these first */
    }
    if (!push_strings(top_page, page_base, top, &at, envc, envp, pointers + argc + 1) ||
        !push_strings(top_page, page_base, top, &at, argc, argv, pointers)) {
        return 0;
    }
    pointers[argc] = 0;
    pointers[argc + 1 + envc] = 0;
    const size_t words = argc + 1 + envc + 1;
    at &= ~(uint64_t)15;
    at -= (words * 8 + 15) & ~(uint64_t)15;
    if (top - at > PROCESS_ARGS_MAX) {
        return 0;
    }
    copy(top_page + (at - page_base), (const uint8_t *)pointers, words * 8);
    *argv_out = at;
    return at;
}

/* The pages of a shared region. `references`: programs that have it. */
struct shared_memory {
    volatile uint32_t references;
    uint32_t pages;
    uint64_t page[]; /* physical addresses */
};

static void release_shared(struct shared_memory *m)
{
    if (__atomic_sub_fetch(&m->references, 1, __ATOMIC_ACQ_REL) != 0) {
        return;
    }
    for (uint32_t i = 0; i < m->pages; i++) {
        pmm_free_page(m->page[i]);
    }
    kfree(m);
}

/* One per program, from its spawn until its exit status is collected.
 * Changed only under process_lock (taken before the scheduler's). */
static struct process {
    uint32_t id;     /* its thread's id; 0: a free slot */
    uint32_t uid;    /* whose memory it counts as */
    uint32_t parent; /* the thread that spawned it */
    bool exited;
    int status;
    uint32_t denied, children_denied; /* PROCESS_DENY_*: only ever added to */
    uint64_t exit_order;              /* to give up the oldest unwaited exit first */
    char cwd[PATH_MAX_LENGTH + 1];
    struct process_file *files[PROCESS_FILES];     /* NULL: not open */
    struct process_file *std_in, *std_out;         /* NULL: the console */
    uint64_t region_pages[PROCESS_REGIONS];        /* a region's length; 0: free */
    struct shared_memory *shared[PROCESS_REGIONS]; /* NULL: not a shared region */
    bool given;                                    /* region 0 is the spawner's */
    uint64_t resident;                             /* pages present: regions, image and stack */
    uint64_t loading;                              /* those of a child it is starting */
    uint64_t mmap_base;                            /* region 0's address (ASLR) */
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

static void close_all(struct process *p, bool sockets);

/* A free slot; else the one whose program ended longest ago unwaited (or
 * whose thread is gone without an exit, which should not happen). NULL if
 * every slot's program is running. Called under process_lock. */
static struct process *claim(void)
{
    struct process *oldest = NULL;
    for (size_t i = 0; i < PROCESS_MAX; i++) {
        struct process *p = &processes[i];
        if (p->id == 0) {
            return p;
        }
        if (!p->exited && !sched_alive(p->id)) {
            /* shortcut: its files and sockets stay open (closing one may
             * wait, which nothing may under the lock). Every way a program ends
             * goes through process_record_exit(), so this should not
             * happen; if it does, reap such slots from a thread. */
            close_all(p, false);
            return p;
        }
        if (p->exited && (oldest == NULL || p->exit_order < oldest->exit_order)) {
            oldest = p;
        }
    }
    return oldest;
}

bool process_file_readable(const struct process_file *f)
{
    return f->open && (f->mode == PROCESS_FILE_READ || f->mode == PROCESS_FILE_PIPE_READ ||
                       f->mode == PROCESS_FILE_SOCKET);
}

bool process_file_writable(const struct process_file *f)
{
    return f->open && (f->mode == PROCESS_FILE_WRITE || f->mode == PROCESS_FILE_PIPE_WRITE ||
                       f->mode == PROCESS_FILE_SOCKET);
}

bool process_file_is_socket(const struct process_file *f)
{
    return f->open && (f->mode == PROCESS_FILE_SOCKET || f->mode == PROCESS_FILE_LISTENER ||
                       f->mode == PROCESS_FILE_UDP);
}

struct process_file *process_file_hold(struct process_file *f)
{
    __atomic_fetch_add(&f->references, 1, __ATOMIC_RELAXED);
    return f;
}

void process_file_release(struct process_file *f)
{
    if (f == NULL || __atomic_sub_fetch(&f->references, 1, __ATOMIC_ACQ_REL) != 0) {
        return;
    }
    if (f->file.path[0] != '\0') {
        vfs_close(&f->file);
    }
    if (f->pipe != NULL) {
        pipe_release(f->pipe, f->mode == PROCESS_FILE_PIPE_WRITE);
    }
    if (process_file_is_socket(f)) {
        /* tcp_close() takes the network's lock and may wait for the
         * peer's acknowledgment: with interrupts on. */
        const bool enabled = cpu_interrupts_save();
        cpu_enable_interrupts();
        if (f->mode == PROCESS_FILE_UDP) {
            net_udp_close((uint16_t)f->socket);
        } else {
            tcp_close(f->socket);
        }
        cpu_interrupts_restore(enabled);
    }
    kfree(f);
}

/* Close everything a program has open: its pipes' other ends then see the
 * end, or a broken pipe. */
static void close_all(struct process *p, bool may_wait)
{
    struct process_file **const standard[] = {&p->std_in, &p->std_out};
    for (size_t i = 0; i < PROCESS_FILES + 2; i++) {
        struct process_file **f = i < PROCESS_FILES ? &p->files[i] : standard[i - PROCESS_FILES];
        if (may_wait || (*f != NULL && (*f)->pipe != NULL)) {
            process_file_release(*f);
        }
        *f = NULL;
    }
}

static void give_back(struct process *p, size_t slot);

void process_record_exit(uint32_t id, int status)
{
    /* First close what it has open: only its own thread touches its
     * files, and a socket may wait for its peer, which needs interrupts. */
    struct process *mine = find(id);
    if (mine != NULL && !mine->exited) {
        close_all(mine, true);
        screen_give(id);
        for (size_t slot = 0; slot < PROCESS_REGIONS; slot++) {
            if (mine->shared[slot] != NULL) {
                give_back(mine, slot);
            }
        }
    }
    const bool enabled = spin_lock_irqsave(&process_lock);
    struct process *p = find(id);
    if (p != NULL && !p->exited) {
        p->exited = true;
        p->status = status;
        p->exit_order = ++exits_so_far;
    }
    spin_unlock_irqrestore(&process_lock, enabled);
}

struct process_file *process_stdin(void)
{
    struct process *p = find(sched_current_id());
    return p != NULL ? p->std_in : NULL;
}

struct process_file *process_stdout(void)
{
    struct process *p = find(sched_current_id());
    return p != NULL ? p->std_out : NULL;
}

bool process_exit_status(uint32_t id, int *status)
{
    const bool enabled = spin_lock_irqsave(&process_lock);
    struct process *p = find(id);
    const bool found = p != NULL && p->exited;
    if (found) {
        *status = p->status;
        p->id = 0; /* collected: the slot is free */
    }
    spin_unlock_irqrestore(&process_lock, enabled);
    return found;
}

static uint32_t front;

uint32_t process_set_front(uint32_t id)
{
    return __atomic_exchange_n(&front, id, __ATOMIC_ACQ_REL);
}

bool process_in_front(void)
{
    uint32_t in_front;
    while ((in_front = __atomic_load_n(&front, __ATOMIC_ACQUIRE)) == PROCESS_NOT_YET) {
        sched_sleep(1); /* it may be this one, running before the shell knows */
    }
    const bool enabled = spin_lock_irqsave(&process_lock);
    const struct process *p = find(sched_current_id());
    /* Ids only grow, so this ends. */
    while (p != NULL && !p->exited && p->id != in_front) {
        p = p->parent < p->id ? find(p->parent) : NULL;
    }
    const bool found = p != NULL && !p->exited;
    spin_unlock_irqrestore(&process_lock, enabled);
    return found;
}

bool process_is_child(uint32_t id)
{
    const bool enabled = spin_lock_irqsave(&process_lock);
    const struct process *p = find(id);
    const bool child = p != NULL && p->parent == sched_current_id();
    spin_unlock_irqrestore(&process_lock, enabled);
    return child;
}

void process_restrict(uint32_t own, uint32_t children)
{
    struct process *p = find(sched_current_id());
    if (p != NULL) {
        p->denied |= own;
        p->children_denied |= children;
    }
}

bool process_denied(uint32_t right)
{
    const struct process *p = find(sched_current_id());
    return p != NULL && (p->denied & right) != 0;
}

const char *process_cwd(void)
{
    const struct process *p = find(sched_current_id());
    return p != NULL ? p->cwd : shell_cwd();
}

/* ASLR: a random whole number of pages, below 2^bits of them. */
static uint64_t random_page_offset(unsigned int bits)
{
    return (random_u64() & ((1ull << bits) - 1)) * PAGING_PAGE_SIZE;
}

/* Room for `pages` more in programs of user `uid`? Under process_lock. */
static bool user_has_room(uint32_t uid, uint64_t pages)
{
    uint64_t used = 0;
    for (size_t i = 0; uid != 0 && i < PROCESS_MAX; i++) {
        const struct process *p = &processes[i];
        if (p->id != 0 && !p->exited && p->uid == uid) {
            used += p->resident + p->loading;
        }
    }
    return used + pages <= PROCESS_USER_RESIDENT_MAX;
}

/* The pages a program starts with: its segments' and its stack. */
static uint64_t image_pages(const struct elf_image *image)
{
    uint64_t pages = PROCESS_STACK_PAGES;
    for (size_t i = 0; i < image->segment_count; i++) {
        const struct elf_segment *s = &image->segments[i];
        pages += (s->address % PAGING_PAGE_SIZE + s->memory_size + PAGING_PAGE_SIZE - 1) /
                 PAGING_PAGE_SIZE;
    }
    return pages;
}

/* Set aside `pages` of the running user's share for a program about to be
 * loaded, until the spawner's `loading` is 0 again. */
static bool reserve_image(uint64_t pages)
{
    const bool enabled = spin_lock_irqsave(&process_lock);
    struct process *spawner = find(sched_current_id()); /* NULL: the kernel's shell */
    const bool ok = pages <= PROCESS_RESIDENT_MAX && user_has_room(sched_current_uid(), pages);
    if (ok && spawner != NULL) {
        spawner->loading = pages;
    }
    spin_unlock_irqrestore(&process_lock, enabled);
    return ok;
}

uint32_t process_spawn(const char *name, const void *data, size_t size, size_t argc,
                       char *const argv[], size_t envc, char *const envp[], struct process_file *in,
                       struct process_file *out, uint64_t shared, const char **error)
{
    if (argc > PROCESS_ARGC_MAX || envc > PROCESS_ENVC_MAX) {
        /* The program is told argc: never a count larger than argv. */
        *error = argc > PROCESS_ARGC_MAX ? "too many arguments" : "too many environment strings";
        return 0;
    }
    struct elf_image image;
    const enum elf_result result = elf_parse(data, size, &image);
    if (result != ELF_OK) {
        *error = elf_result_name(result);
        return 0;
    }
    struct process *spawner = find(sched_current_id());
    struct shared_memory *const memory =
        shared != 0 ? spawner->shared[(shared - spawner->mmap_base) / PROCESS_REGION_SPAN] : NULL;
    const uint64_t pages = image_pages(&image) + (memory != NULL ? memory->pages : 0);
    if (!reserve_image(pages)) {
        *error = "the program needs more memory than it may have";
        return 0;
    }
    *error = "out of memory";
    const uint64_t space = vmm_space_create();
    if (space == 0) {
        if (spawner != NULL) {
            spawner->loading = 0;
        }
        return 0;
    }
    struct start *start = kmalloc(sizeof *start);
    bool ok = start != NULL;
    const uint64_t base = image.movable ? PROCESS_IMAGE_BASE + random_page_offset(28) : 0;
    for (size_t i = 0; ok && i < image.segment_count; i++) {
        ok = load_segment(space, data, &image.segments[i], base);
    }
    const uint64_t mmap_base = PROCESS_MMAP_BASE + random_page_offset(24);
    for (uint32_t i = 0; ok && memory != NULL && i < memory->pages; i++) {
        ok = vmm_space_map_shared(space, mmap_base + i * PAGING_PAGE_SIZE, memory->page[i]);
    }
    if (ok) {
        start->entry = base + image.entry;
        start->argc = argc;
        start->stack = build_stack(space, PROCESS_STACK_TOP - random_page_offset(16), argc, argv,
                                   envc, envp, &start->argv);
        if (start->stack == 0) {
            ok = false;
            *error = "arguments too long, or out of memory";
        }
    }
    uint32_t id = 0;
    if (ok) {
        /* Under the lock: the program cannot exit before its slot carries
         * its id. */
        const bool enabled = spin_lock_irqsave(&process_lock);
        struct process *p = claim();
        if (p == NULL) {
            *error = "too many programs";
        } else {
            const char *cwd = process_cwd();                         /* the spawner's */
            const struct process *parent = find(sched_current_id()); /* NULL: the kernel */
            const uint32_t denied =
                parent != NULL && parent != p ? parent->denied | parent->children_denied : 0;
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
                    p->files[f] = NULL;
                }
                /* The child shares the descriptions: one offset. */
                p->std_in = in != NULL ? process_file_hold(in) : NULL;
                p->std_out = out != NULL ? process_file_hold(out) : NULL;
                for (size_t r = 0; r < PROCESS_REGIONS; r++) {
                    p->region_pages[r] = 0;
                    p->shared[r] = NULL;
                }
                p->given = memory != NULL;
                if (memory != NULL) {
                    __atomic_fetch_add(&memory->references, 1, __ATOMIC_RELAXED);
                    p->region_pages[0] = memory->pages;
                    p->shared[0] = memory;
                }
                p->resident = pages;
                p->loading = 0;
                p->mmap_base = mmap_base;
                p->id = id;
                p->uid = sched_current_uid();
                p->parent = sched_current_id();
                p->exited = false;
                p->denied = p->children_denied = denied;
            }
        }
        if (spawner != NULL) {
            spawner->loading = 0; /* counted as the child's from here on */
        }
        spin_unlock_irqrestore(&process_lock, enabled);
    } else if (spawner != NULL) {
        spawner->loading = 0;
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
    char at[FORMAT_HEX_U64_BUFFER_SIZE], touched[FORMAT_HEX_U64_BUFFER_SIZE];
    format_hex_u64(at, sizeof at, rip, 16);
    format_hex_u64(touched, sizeof touched, address, 16);
    const bool page = vector == 14;
    const char *const parts[] = {"[process] ",
                                 sched_current_name(),
                                 ": ",
                                 fault_name(vector),
                                 " at rip=",
                                 at,
                                 page ? ", address " : "",
                                 page ? touched : "",
                                 "; process ended\n"};
    /* One write: programs on several CPUs may fault at once. */
    char line[192];
    size_t used = 0;
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        for (const char *c = parts[i]; *c != '\0' && used + 1 < sizeof line; c++) {
            line[used++] = *c;
        }
    }
    line[used] = '\0';
    console_write(line);
    process_record_exit(sched_current_id(), PROCESS_STATUS_FAULT);
    sched_exit();
}

/* ---- Memory regions (mmap) ------------------------------------------------ */

#define PAGE_SIZE 4096ull

static uint64_t region_start(const struct process *p, size_t slot)
{
    return p->mmap_base + slot * PROCESS_REGION_SPAN;
}

/* A free region, or PROCESS_REGIONS. */
static size_t free_region(const struct process *p)
{
    size_t slot = 0;
    while (slot < PROCESS_REGIONS && p->region_pages[slot] != 0) {
        slot++;
    }
    return slot;
}

uint64_t process_mmap(uint64_t length)
{
    struct process *p = find(sched_current_id());
    if (p == NULL || length == 0 || length > PROCESS_REGION_SPAN) {
        return 0;
    }
    const size_t slot = free_region(p);
    if (slot == PROCESS_REGIONS) {
        return 0;
    }
    p->region_pages[slot] = (length + PAGE_SIZE - 1) / PAGE_SIZE;
    return region_start(p, slot);
}

/* Unmap region `slot` of the running program `p`, and free what is its alone. */
static void give_back(struct process *p, size_t slot)
{
    const uint64_t space = sched_current_space();
    for (uint64_t i = 0; i < p->region_pages[slot]; i++) {
        if (vmm_space_unmap_free(space, region_start(p, slot) + i * PAGE_SIZE)) {
            p->resident--;
        }
    }
    p->region_pages[slot] = 0;
    if (p->shared[slot] != NULL) {
        release_shared(p->shared[slot]); /* mapped here no more */
        p->shared[slot] = NULL;
        p->given = p->given && slot != 0;
    }
}

static bool count_pages(struct process *p, uint64_t pages);

uint64_t process_share(uint64_t length)
{
    struct process *p = find(sched_current_id());
    if (p == NULL || length == 0 || length > PROCESS_SHARED_MAX * PAGE_SIZE) {
        return 0;
    }
    const uint32_t pages = (uint32_t)((length + PAGE_SIZE - 1) / PAGE_SIZE);
    const size_t slot = free_region(p);
    struct shared_memory *m =
        slot < PROCESS_REGIONS ? kmalloc(sizeof *m + pages * sizeof m->page[0]) : NULL;
    if (m == NULL) {
        return 0;
    }
    if (!count_pages(p, pages)) {
        kfree(m);
        return 0;
    }
    m->references = 1;
    m->pages = 0;
    bool ok = true;
    while (ok && m->pages < pages) {
        const uint64_t page = pmm_alloc_page();
        ok = page != PMM_NO_PAGE;
        if (ok) {
            memset(pmm_physical_to_virtual(page), 0, PAGE_SIZE);
            ok = vmm_space_map_shared(sched_current_space(),
                                      region_start(p, slot) + m->pages * PAGE_SIZE, page);
            m->page[m->pages++] = page; /* freed with the others, mapped or not */
        }
    }
    p->shared[slot] = m;
    p->region_pages[slot] = m->pages;
    if (!ok) {
        const uint64_t before = p->resident;
        give_back(p, slot);
        p->resident = before - pages; /* those that were never mapped too */
        return 0;
    }
    return region_start(p, slot);
}

/* The slot of the region that starts at `address`, or PROCESS_REGIONS. */
static size_t region_at(const struct process *p, uint64_t address)
{
    if (p == NULL || address < p->mmap_base ||
        (address - p->mmap_base) % PROCESS_REGION_SPAN != 0 ||
        address >= region_start(p, PROCESS_REGIONS)) {
        return PROCESS_REGIONS;
    }
    return (address - p->mmap_base) / PROCESS_REGION_SPAN;
}

bool process_is_shared(uint64_t address)
{
    const struct process *p = find(sched_current_id());
    const size_t slot = region_at(p, address);
    return slot < PROCESS_REGIONS && p->shared[slot] != NULL;
}

uint64_t process_shared(uint64_t *length)
{
    const struct process *p = find(sched_current_id());
    if (p == NULL || !p->given) {
        return 0;
    }
    *length = p->region_pages[0] * PAGE_SIZE;
    return region_start(p, 0);
}

bool process_munmap(uint64_t address, uint64_t length)
{
    struct process *p = find(sched_current_id());
    const size_t slot = region_at(p, address);
    if (slot == PROCESS_REGIONS || p->region_pages[slot] == 0 ||
        (length + PAGE_SIZE - 1) / PAGE_SIZE != p->region_pages[slot]) {
        return false;
    }
    give_back(p, slot);
    return true;
}

/* Count `pages` more as the program's, unless that is over its limit or
 * its user's. Under the lock, so that two programs cannot both take a user's
 * last page. */
static bool count_pages(struct process *p, uint64_t pages)
{
    const bool enabled = spin_lock_irqsave(&process_lock);
    const bool ok = p->resident + pages <= PROCESS_RESIDENT_MAX && user_has_room(p->uid, pages);
    if (ok) {
        p->resident += pages;
    }
    spin_unlock_irqrestore(&process_lock, enabled);
    return ok;
}

bool process_demand_page(uint64_t address)
{
    struct process *p = find(sched_current_id());
    if (p == NULL || address < p->mmap_base || address >= region_start(p, PROCESS_REGIONS)) {
        return false;
    }
    const uint64_t slot = (address - p->mmap_base) / PROCESS_REGION_SPAN;
    const uint64_t page = address & ~(PAGE_SIZE - 1);
    if (page >= region_start(p, slot) + p->region_pages[slot] * PAGE_SIZE) {
        return false; /* past the region's end, or a free slot */
    }
    if (!count_pages(p, 1)) {
        return false;
    }
    if (vmm_space_map_new(sched_current_space(), page, PTE_WRITABLE | PTE_NO_EXECUTE) == 0) {
        p->resident--;
        return false; /* no memory left: the program faults */
    }
    return true;
}

struct process_file *process_file(int64_t fd)
{
    struct process *p = find(sched_current_id());
    return p != NULL && fd >= 0 && fd < PROCESS_FILES ? p->files[fd] : NULL;
}

int64_t process_file_new(void)
{
    struct process *p = find(sched_current_id());
    for (int64_t fd = 0; p != NULL && fd < PROCESS_FILES; fd++) {
        if (p->files[fd] == NULL) {
            return fd;
        }
    }
    return -1;
}

bool process_file_close_fd(int64_t fd)
{
    struct process *p = find(sched_current_id());
    if (p == NULL || fd < 0 || fd >= PROCESS_FILES || p->files[fd] == NULL) {
        return false;
    }
    struct process_file *f = p->files[fd];
    p->files[fd] = NULL;
    process_file_release(f);
    return true;
}

struct process_file *process_file_install(int64_t fd)
{
    struct process *p = find(sched_current_id());
    if (p == NULL || fd < 0 || fd >= PROCESS_FILES || p->files[fd] != NULL) {
        return NULL;
    }
    struct process_file *f = kzalloc(sizeof *f);
    if (f == NULL) {
        return NULL;
    }
    f->open = true;
    f->references = 1;
    f->lock = (struct mutex)MUTEX_INIT("open file");
    p->files[fd] = f;
    return f;
}

void process_file_share(int64_t fd, struct process_file *f)
{
    struct process *p = find(sched_current_id());
    if (p != NULL && fd >= 0 && fd < PROCESS_FILES && p->files[fd] == NULL) {
        p->files[fd] = process_file_hold(f);
    }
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
