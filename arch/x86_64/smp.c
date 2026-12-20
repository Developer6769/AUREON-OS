/*
 * arch/x86_64/smp.c - The other CPUs. See smp.h.
 */
#include "arch/x86_64/smp.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/gdt.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/lapic.h"
#include "arch/x86_64/paging.h"
#include "arch/x86_64/spinlock.h"
#include "arch/x86_64/tss.h"
#include "kernel/console.h"
#include "kernel/panic.h"
#include "lib/format.h"
#include "lib/string.h"
#include "mm/kheap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#include <limine.h>
#include <stddef.h>

_Static_assert(offsetof(struct smp_cpu, stack_top) == 0, "smp_entry.asm loads it at offset 0");
_Static_assert(offsetof(struct limine_mp_info, extra_argument) == 24,
               "smp_entry.asm reads extra_argument at offset 24");
_Static_assert(TSS_IST_STACK_COUNT == 3, "one ist_tops entry per IST stack");

#define STACK_PAGES 4 /* each AP's kernel stack, and each of its IST stacks */
/* How long the boot CPU waits for the APs: pause loops, not a clock (the
 * timer is not running yet). Seconds on any machine or emulator. */
#define START_SPIN_LIMIT 400000000ull
#define IPI_VECTOR       ((uint8_t)(IDT_IRQ_BASE + IDT_IRQ_SMP))

struct smp_cpu smp_cpus[SMP_CPU_MAX];

/* Read by smp_entry.asm: the page tables the APs switch to. */
uint64_t smp_kernel_cr3;

static uint8_t index_of_lapic[256]; /* 0 (the boot CPU) until smp_start */
static volatile uint32_t online = 1;
static uint64_t boot_cr0, boot_cr4;
static volatile uint32_t stopper; /* the stopping CPU's index + 1; 0: none */

static struct spinlock shootdown_lock = SPINLOCK_INIT("smp: shootdown lock taken twice");
static volatile uint64_t shootdown_address;
static volatile uint64_t shootdowns;

void smp_ap_entry(struct limine_mp_info *info);
__attribute__((noreturn)) void smp_ap_main(struct smp_cpu *self);

static uint64_t read_cr0(void)
{
    uint64_t value;
    __asm__ volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

static void write_cr0(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr0" : : "r"(value) : "memory");
}

unsigned int smp_cpu_index(void)
{
    if (atomic_load_u32(&online) <= 1) {
        return 0; /* no LAPIC read while there is one CPU */
    }
    return index_of_lapic[lapic_id()];
}

unsigned int smp_cpu_count(void)
{
    return atomic_load_u32(&online);
}

static void append(char *buffer, size_t size, size_t *at, const char *text)
{
    for (; *text != '\0' && *at + 1 < size; text++) {
        buffer[(*at)++] = *text;
    }
    buffer[*at] = '\0';
}

void spin_deadlock(const struct spinlock *lock)
{
    static char message[192];
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    size_t at = 0;
    append(message, sizeof message, &at, "spinlock wait over 30e9 TSC cycles (deadlock?): ");
    append(message, sizeof message, &at, lock->name != NULL ? lock->name : "(unnamed)");
    append(message, sizeof message, &at, "; held by CPU ");
    const uint32_t owner = atomic_load_u32(&lock->owner);
    format_dec_u64(number, sizeof number, owner != 0 ? owner - 1 : 0);
    append(message, sizeof message, &at, owner != 0 ? number : "(none recorded)");
    append(message, sizeof message, &at, ", waiting on CPU ");
    format_dec_u64(number, sizeof number, smp_cpu_index());
    append(message, sizeof message, &at, number);
    panic(message);
}

uint64_t smp_shootdown_count(void)
{
    return shootdowns;
}

void smp_poll(void)
{
    if (atomic_load_u32(&online) <= 1) {
        return;
    }
    const unsigned int self = smp_cpu_index();
    const uint32_t stopping = atomic_load_u32(&stopper);
    if (stopping != 0 && stopping != self + 1) {
        cpu_halt_forever();
    }
    struct smp_cpu *cpu = &smp_cpus[self];
    if (atomic_load_u32(&cpu->tlb_pending) != 0) {
        cpu_invlpg(shootdown_address);
        atomic_store_u32(&cpu->tlb_pending, 0);
    }
}

static void ipi_interrupt(struct interrupt_frame *frame)
{
    (void)frame;
    smp_cpus[smp_cpu_index()].ipis++;
    smp_poll(); /* a new piece of work needs nothing more: the CPU woke */
}

void smp_tlb_flush(uint64_t virtual_address)
{
    cpu_invlpg(virtual_address);
    if (atomic_load_u32(&online) <= 1) {
        return;
    }
    /* One shootdown at a time. Waiting here polls, so a CPU that wants
     * this lock still answers the shootdown that holds it. */
    const bool enabled = spin_lock_irqsave(&shootdown_lock);
    const unsigned int self = smp_cpu_index();
    shootdown_address = virtual_address;
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        if (i != self && atomic_load_u32(&smp_cpus[i].online) != 0) {
            atomic_store_u32(&smp_cpus[i].tlb_pending, 1);
            if (!lapic_send_ipi((uint8_t)smp_cpus[i].lapic_id, IPI_VECTOR)) {
                panic("smp: a TLB shootdown IPI was not sent");
            }
        }
    }
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        while (atomic_load_u32(&smp_cpus[i].tlb_pending) != 0) {
            cpu_pause();
        }
    }
    shootdowns++;
    spin_unlock_irqrestore(&shootdown_lock, enabled);
}

void smp_stop_others(void)
{
    if (atomic_load_u32(&online) <= 1) {
        return;
    }
    const unsigned int self = smp_cpu_index();
    if (!atomic_compare_exchange_u32(&stopper, 0, self + 1)) {
        return; /* another CPU is already stopping everyone */
    }
    /* A CPU with interrupts off sees `stopper` when it next polls. */
    for (unsigned int i = 0; i < SMP_CPU_MAX; i++) {
        if (i != self && atomic_load_u32(&smp_cpus[i].online) != 0) {
            lapic_send_ipi((uint8_t)smp_cpus[i].lapic_id, IPI_VECTOR);
        }
    }
}

bool smp_run(unsigned int cpu, void (*work)(void *argument), void *argument)
{
    if (cpu == 0 || cpu >= SMP_CPU_MAX || work == NULL) {
        return false;
    }
    struct smp_cpu *c = &smp_cpus[cpu];
    if (atomic_load_u32(&c->online) == 0 || __atomic_load_n(&c->work, __ATOMIC_ACQUIRE) != NULL) {
        return false;
    }
    c->work_argument = argument;
    __atomic_store_n(&c->work, work, __ATOMIC_RELEASE);
    return lapic_send_ipi((uint8_t)c->lapic_id, IPI_VECTOR);
}

bool smp_wake(unsigned int cpu)
{
    if (cpu >= SMP_CPU_MAX || atomic_load_u32(&smp_cpus[cpu].online) == 0) {
        return false;
    }
    return lapic_send_ipi((uint8_t)smp_cpus[cpu].lapic_id, IPI_VECTOR);
}

void smp_wait(unsigned int cpu)
{
    if (cpu == 0 || cpu >= SMP_CPU_MAX) {
        return;
    }
    while (__atomic_load_n(&smp_cpus[cpu].work, __ATOMIC_ACQUIRE) != NULL) {
        smp_poll();
        cpu_pause();
    }
}

__attribute__((noreturn)) void smp_ap_main(struct smp_cpu *self)
{
    /* The boot CPU's protections: write protection, SMEP, SMAP. */
    write_cr0(boot_cr0);
    cpu_write_cr4(boot_cr4);
    gdt_load_this_cpu();
    tss_init_cpu(self->index, self->stack_top, self->ist_tops);
    idt_load_this_cpu();
    if (!lapic_init_ap()) {
        cpu_halt_forever(); /* never counted online: the boot CPU says so */
    }
    __atomic_store_n(&self->online, 1, __ATOMIC_RELEASE);
    atomic_fetch_add_u32(&online, 1);
    for (;;) {
        cpu_disable_interrupts();
        void (*work)(void *) = __atomic_load_n(&self->work, __ATOMIC_ACQUIRE);
        if (work == NULL) {
            cpu_enable_interrupts_and_wait(); /* an IPI wakes it */
            continue;
        }
        cpu_enable_interrupts();
        work(self->work_argument);
        __atomic_store_n(&self->work, NULL, __ATOMIC_RELEASE);
    }
}

static uint64_t stack_top(void)
{
    const uint64_t bottom = vmm_alloc_pages(STACK_PAGES);
    if (bottom == 0) {
        panic("smp: no memory for an application processor's stacks");
    }
    return bottom + STACK_PAGES * PAGING_PAGE_SIZE;
}

static void write_dec(uint64_t value)
{
    char number[FORMAT_DEC_U64_BUFFER_SIZE];
    format_dec_u64(number, sizeof number, value);
    console_write(number);
}

bool smp_start(const struct limine_mp_response *mp)
{
    if (mp == NULL || mp->cpu_count <= 1) {
        console_write("[smp] 1 CPU: the bootloader reported no others\n");
        return true;
    }
    irq_register(IDT_IRQ_SMP, ipi_interrupt);
    smp_kernel_cr3 = cpu_read_cr3();
    boot_cr0 = read_cr0();
    boot_cr4 = cpu_read_cr4();
    smp_cpus[0].lapic_id = mp->bsp_lapic_id;
    smp_cpus[0].online = 1;
    unsigned int count = 1;
    uint64_t skipped = 0;
    for (uint64_t i = 0; i < mp->cpu_count; i++) {
        struct limine_mp_info *info = mp->cpus[i];
        if (info->lapic_id == mp->bsp_lapic_id) {
            continue;
        }
        if (count == SMP_CPU_MAX || info->lapic_id > 0xff) {
            skipped++; /* stays parked in the bootloader's memory */
            continue;
        }
        struct smp_cpu *cpu = &smp_cpus[count];
        cpu->index = count;
        cpu->lapic_id = info->lapic_id;
        cpu->stack_top = stack_top();
        for (unsigned int s = 0; s < TSS_IST_STACK_COUNT; s++) {
            cpu->ist_tops[s] = stack_top();
        }
        index_of_lapic[info->lapic_id] = (uint8_t)count;
        info->extra_argument = (uint64_t)(uintptr_t)cpu;
        /* The parked CPU jumps as soon as it sees this. */
        __atomic_store_n(&info->goto_address, smp_ap_entry, __ATOMIC_SEQ_CST);
        count++;
    }
    for (uint64_t spin = 0; atomic_load_u32(&online) < count && spin < START_SPIN_LIMIT; spin++) {
        cpu_pause();
    }
    const unsigned int up = atomic_load_u32(&online);
    console_write("[smp] ");
    write_dec(up);
    console_write(" CPUs online (LAPIC ids");
    for (unsigned int i = 0; i < count; i++) {
        if (atomic_load_u32(&smp_cpus[i].online) != 0) {
            console_write(" ");
            write_dec(smp_cpus[i].lapic_id);
        }
    }
    console_write("); the others idle until given work\n");
    if (up < count || skipped != 0) {
        console_write("[smp] ");
        write_dec(count - up + skipped);
        console_write(" CPU(s) not started: the bootloader's memory is kept\n");
        return false;
    }
    return true;
}

/* ---- Self-test ------------------------------------------------------------- */

#define STRESS_ROUNDS  3000
#define STRESS_MAX     3000 /* bytes per allocation, at most */
#define OLD_PAGE_VALUE 0x01d0001d0001d000ull
#define NEW_PAGE_VALUE 0x0e0e0e0e0e0e0e0eull

static struct spinlock stress_lock = SPINLOCK_INIT("smp: stress lock taken twice");
static uint64_t stress_counter; /* plain: only stress_lock keeps it right */
static volatile uint32_t stress_failures;

static void stress(void *argument)
{
    uint32_t seed = (uint32_t)(uintptr_t)argument * 2654435761u + 1;
    for (int round = 0; round < STRESS_ROUNDS; round++) {
        seed = seed * 1103515245u + 12345u;
        const size_t size = 16 + (seed >> 8) % STRESS_MAX;
        const uint8_t mark = (uint8_t)(seed >> 16);
        uint8_t *bytes = kmalloc(size);
        const uint64_t page = pmm_alloc_page();
        if (bytes == NULL || page == 0) {
            atomic_fetch_add_u32(&stress_failures, 1);
        }
        if (bytes != NULL) {
            memset(bytes, mark, size);
        }
        const bool enabled = spin_lock_irqsave(&stress_lock);
        stress_counter++;
        spin_unlock_irqrestore(&stress_lock, enabled);
        if (bytes != NULL) {
            for (size_t i = 0; i < size; i++) {
                if (bytes[i] != mark) { /* another CPU wrote into this block */
                    atomic_fetch_add_u32(&stress_failures, 1);
                    break;
                }
            }
            kfree(bytes);
        }
        if (page != 0) {
            pmm_free_page(page);
        }
    }
}

static volatile uint64_t *tlb_page;
static volatile uint32_t tlb_ready, tlb_go;
static volatile uint64_t tlb_seen[SMP_CPU_MAX];

static void tlb_reader(void *argument)
{
    const unsigned int index = (unsigned int)(uintptr_t)argument;
    tlb_seen[index] = *tlb_page; /* the translation is now in this TLB */
    atomic_fetch_add_u32(&tlb_ready, 1);
    while (atomic_load_u32(&tlb_go) == 0) {
        cpu_pause();
    }
    tlb_seen[index] = *tlb_page;
}

static void stress_test(unsigned int cpus)
{
    const struct kheap_stats before = kheap_stats();
    const uint64_t free_before = pmm_free_page_count();
    for (unsigned int i = 1; i < cpus; i++) {
        if (!smp_run(i, stress, (void *)(uintptr_t)i)) {
            panic("smp: an AP did not take its work");
        }
    }
    stress((void *)0); /* the boot CPU too, at the same time */
    for (unsigned int i = 1; i < cpus; i++) {
        smp_wait(i);
    }
    const struct kheap_stats after = kheap_stats();
    if (stress_failures != 0 || stress_counter != (uint64_t)cpus * STRESS_ROUNDS ||
        after.allocation_count != before.allocation_count ||
        after.used_bytes != before.used_bytes) {
        panic("smp: allocations from every CPU at once went wrong");
    }
    /* The heap may have grown by whole chunks; nothing else stays taken. */
    const uint64_t heap_growth = (after.chunk_bytes - before.chunk_bytes) / PAGING_PAGE_SIZE;
    if (free_before - pmm_free_page_count() > heap_growth) {
        panic("smp: pages were lost while every CPU allocated at once");
    }
    console_write("[smp] stress: ");
    write_dec(cpus);
    console_write(" CPUs x ");
    write_dec(STRESS_ROUNDS);
    console_write(" rounds of kmalloc, kfree and page allocation; ");
    write_dec(stress_counter);
    console_write(" locked increments, none lost\n");
}

static void tlb_test(unsigned int cpus)
{
    const uint64_t old_va = vmm_alloc_pages(1);
    const uint64_t new_va = vmm_alloc_pages(1);
    uint64_t old_page = 0, new_page = 0, flags = 0;
    if (old_va == 0 || new_va == 0 || !vmm_translate(new_va, &new_page, &flags)) {
        panic("smp: no memory for the TLB test");
    }
    *(volatile uint64_t *)old_va = OLD_PAGE_VALUE;
    *(volatile uint64_t *)new_va = NEW_PAGE_VALUE;
    tlb_page = (volatile uint64_t *)old_va;
    for (unsigned int i = 1; i < cpus; i++) {
        smp_run(i, tlb_reader, (void *)(uintptr_t)i);
    }
    while (atomic_load_u32(&tlb_ready) < cpus - 1) {
        cpu_pause();
    }
    /* Every AP has the old translation cached. Remap the page under them:
     * the unmap shoots it down, so they must read the new page. */
    const uint64_t shootdowns_before = shootdowns;
    vmm_unmap_page(old_va, &old_page);
    vmm_map_page(old_va, new_page, PTE_WRITABLE | PTE_NO_EXECUTE);
    atomic_store_u32(&tlb_go, 1);
    unsigned int fresh = 0;
    for (unsigned int i = 1; i < cpus; i++) {
        smp_wait(i);
        fresh += tlb_seen[i] == NEW_PAGE_VALUE;
    }
    const uint64_t used = shootdowns - shootdowns_before;
    /* Put the old page back where vmm_free_pages expects it. */
    uint64_t unused;
    vmm_unmap_page(old_va, &unused);
    vmm_map_page(old_va, old_page, PTE_WRITABLE | PTE_NO_EXECUTE);
    vmm_free_pages(old_va, 1);
    vmm_free_pages(new_va, 1);
    console_write("[smp] TLB shootdown: ");
    write_dec(fresh);
    console_write(" of ");
    write_dec(cpus - 1);
    console_write(" other CPUs read the remapped page (");
    write_dec(used);
    console_write(" shootdown)\n");
    if (fresh != cpus - 1) {
        panic("smp: a CPU kept a stale translation after a TLB shootdown");
    }
}

void smp_self_test(void)
{
    const unsigned int cpus = smp_cpu_count();
    if (cpus <= 1) {
        return;
    }
    /* The tests give work to CPUs 1 to cpus - 1: all must have started. */
    for (unsigned int i = 1; i < cpus; i++) {
        if (atomic_load_u32(&smp_cpus[i].online) == 0) {
            console_write("[smp] self-test skipped: not every CPU started\n");
            return;
        }
    }
    stress_test(cpus);
    tlb_test(cpus);
}
