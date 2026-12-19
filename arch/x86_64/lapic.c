/*
 * arch/x86_64/lapic.c - The local APIC, in virtual wire mode. See lapic.h.
 */
#include "arch/x86_64/lapic.h"

#include "arch/x86_64/cpu.h"
#include "drivers/timer/pit.h"
#include "kernel/panic.h"
#include "mm/vmm.h"

#include <stdint.h>

/* IA32_APIC_BASE: the LAPIC's physical base and its enable bits. */
#define MSR_APIC_BASE           0x1bu
#define APIC_BASE_X2APIC_ENABLE (1ull << 10)
#define APIC_BASE_GLOBAL_ENABLE (1ull << 11)
#define APIC_BASE_ADDRESS_MASK  0x000ffffffffff000ull

/* Register offsets in the MMIO page. Each register is 32 bits wide, at a
 * 16-byte-aligned offset. */
#define LAPIC_REG_ID            0x020 /* bits 24-31: this LAPIC's id */
#define LAPIC_REG_TPR           0x080 /* task priority */
#define LAPIC_REG_EOI           0x0b0 /* end of interrupt: write 0 */
#define LAPIC_REG_SPURIOUS      0x0f0 /* spurious vector, software enable */
#define LAPIC_REG_LVT_TIMER     0x320
#define LAPIC_REG_LVT_LINT0     0x350
#define LAPIC_REG_LVT_LINT1     0x360
#define LAPIC_REG_LVT_ERROR     0x370
#define LAPIC_REG_TIMER_INITIAL 0x380
#define LAPIC_REG_TIMER_CURRENT 0x390
#define LAPIC_REG_TIMER_DIVIDE  0x3e0 /* 0x3: divide by 16 */
#define LAPIC_REG_ICR_LOW       0x300 /* interrupt command: vector, mode, status */
#define LAPIC_REG_ICR_HIGH      0x310 /* bits 24-31: the destination's LAPIC id */

/* Interrupt command register bits (Intel SDM Vol. 3A, 12.6.1). */
#define ICR_DELIVERY_PENDING (1u << 12) /* send pending: wait before writing */
#define ICR_LEVEL_ASSERT     (1u << 14)
#define ICR_SEND_SPIN_LIMIT  10000000u

/* PAUSEs to wait for a PIT tick before giving up: seconds, on any CPU. */
#define CALIBRATE_SPIN_LIMIT 200000000ull

/* Local vector table entry fields. */
#define LVT_MASKED          (1u << 16)
#define LVT_DELIVERY_NMI    (0x4u << 8)
#define LVT_DELIVERY_EXTINT (0x7u << 8)
#define LVT_TIMER_PERIODIC  (1u << 17)
#define LVT_WRITABLE_BITS   0x0001a7ffu /* mask, trigger, polarity, mode, vector */

#define SPURIOUS_APIC_ENABLE (1u << 8)
#define SPURIOUS_VECTOR      0xffu /* IDT_LAPIC_SPURIOUS_VECTOR: a bare IRETQ */

static uint64_t physical_base;
static volatile uint32_t *registers;

static uint32_t read_register(uint32_t offset)
{
    return registers[offset / sizeof(uint32_t)];
}

static void write_register(uint32_t offset, uint32_t value)
{
    registers[offset / sizeof(uint32_t)] = value;
}

void lapic_init(void)
{
    const uint64_t apic_base = cpu_read_msr(MSR_APIC_BASE);

    if ((apic_base & APIC_BASE_GLOBAL_ENABLE) == 0) {
        panic("lapic_init: the local APIC is disabled");
    }
    if ((apic_base & APIC_BASE_X2APIC_ENABLE) != 0) {
        panic("lapic_init: the local APIC is in x2APIC mode, which is not supported yet");
    }
    physical_base = apic_base & APIC_BASE_ADDRESS_MASK;
    registers = (volatile uint32_t *)(uintptr_t)vmm_map_mmio(physical_base, 1);

    /* Accept interrupts of every priority. */
    write_register(LAPIC_REG_TPR, 0);
    /* Keep the LAPIC's own interrupt sources masked. */
    write_register(LAPIC_REG_LVT_TIMER, LVT_MASKED);
    write_register(LAPIC_REG_LVT_ERROR, LVT_MASKED);
    /* Virtual wire: the PIC's INTR on LINT0 as ExtINT, NMI on LINT1. */
    write_register(LAPIC_REG_LVT_LINT0, LVT_DELIVERY_EXTINT);
    write_register(LAPIC_REG_LVT_LINT1, LVT_DELIVERY_NMI);
    /* Software-enable the LAPIC. */
    write_register(LAPIC_REG_SPURIOUS, SPURIOUS_APIC_ENABLE | SPURIOUS_VECTOR);

    if ((read_register(LAPIC_REG_LVT_LINT0) & LVT_WRITABLE_BITS) != LVT_DELIVERY_EXTINT ||
        (read_register(LAPIC_REG_LVT_LINT1) & LVT_WRITABLE_BITS) != LVT_DELIVERY_NMI ||
        (read_register(LAPIC_REG_SPURIOUS) & SPURIOUS_APIC_ENABLE) == 0) {
        panic("lapic_init: the local APIC did not take virtual wire mode");
    }
}

bool lapic_init_ap(void)
{
    const uint64_t apic_base = cpu_read_msr(MSR_APIC_BASE);
    if ((apic_base & APIC_BASE_GLOBAL_ENABLE) == 0 || (apic_base & APIC_BASE_X2APIC_ENABLE) != 0 ||
        (apic_base & APIC_BASE_ADDRESS_MASK) != physical_base) {
        return false; /* not at the address the boot CPU mapped */
    }
    write_register(LAPIC_REG_TPR, 0);
    write_register(LAPIC_REG_LVT_TIMER, LVT_MASKED);
    write_register(LAPIC_REG_LVT_ERROR, LVT_MASKED);
    /* Only the boot CPU takes the PIC's ExtINT; NMIs reach every CPU. */
    write_register(LAPIC_REG_LVT_LINT0, LVT_MASKED | LVT_DELIVERY_EXTINT);
    write_register(LAPIC_REG_LVT_LINT1, LVT_DELIVERY_NMI);
    write_register(LAPIC_REG_SPURIOUS, SPURIOUS_APIC_ENABLE | SPURIOUS_VECTOR);
    return (read_register(LAPIC_REG_SPURIOUS) & SPURIOUS_APIC_ENABLE) != 0;
}

bool lapic_send_ipi(uint8_t destination, uint8_t vector)
{
    if (registers == 0) {
        return false;
    }
    /* One command at a time: the previous one must have gone out. */
    for (uint32_t i = 0; (read_register(LAPIC_REG_ICR_LOW) & ICR_DELIVERY_PENDING) != 0; i++) {
        if (i == ICR_SEND_SPIN_LIMIT) {
            return false;
        }
        cpu_pause();
    }
    write_register(LAPIC_REG_ICR_HIGH, (uint32_t)destination << 24);
    /* Writing the low half sends it: fixed delivery, physical destination. */
    write_register(LAPIC_REG_ICR_LOW, ICR_LEVEL_ASSERT | vector);
    return true;
}

uint64_t lapic_physical_base(void)
{
    return physical_base;
}

uint64_t lapic_virtual_base(void)
{
    return (uint64_t)(uintptr_t)registers;
}

uint8_t lapic_id(void)
{
    return (uint8_t)(read_register(LAPIC_REG_ID) >> 24);
}

void lapic_end_of_interrupt(void)
{
    write_register(LAPIC_REG_EOI, 0);
}

void lapic_mask_lint0(void)
{
    write_register(LAPIC_REG_LVT_LINT0, LVT_MASKED | LVT_DELIVERY_EXTINT);
}

uint64_t lapic_timer_calibrate(unsigned int pit_ticks_to_wait)
{
    if (pit_ticks_to_wait == 0) {
        return 0;
    }
    /* Counts down whether its interrupt is masked or not. */
    write_register(LAPIC_REG_LVT_TIMER, LVT_MASKED);
    write_register(LAPIC_REG_TIMER_DIVIDE, 0x3);
    /* Start on a tick edge, so the measured time is whole ticks. */
    const uint64_t start = pit_ticks();
    for (uint64_t spins = 0; pit_ticks() == start; spins++) {
        if (spins == CALIBRATE_SPIN_LIMIT) {
            return 0; /* the PIT does not tick: no interrupts? */
        }
        cpu_pause();
    }
    write_register(LAPIC_REG_TIMER_INITIAL, 0xffffffffu);
    const uint64_t first = pit_ticks();
    while (pit_ticks() - first < pit_ticks_to_wait) {
        cpu_pause();
    }
    const uint32_t left = read_register(LAPIC_REG_TIMER_CURRENT);
    write_register(LAPIC_REG_TIMER_INITIAL, 0); /* stop it */
    const uint64_t counted = 0xffffffffull - left;
    const uint64_t elapsed_ns = pit_ticks_to_wait * pit_tick_length_ns();
    return counted * 1000000000ull / elapsed_ns;
}

void lapic_timer_start_periodic(uint8_t vector, uint32_t initial_count)
{
    write_register(LAPIC_REG_TIMER_DIVIDE, 0x3); /* by 16, as calibrated */
    write_register(LAPIC_REG_LVT_TIMER, LVT_TIMER_PERIODIC | vector);
    write_register(LAPIC_REG_TIMER_INITIAL, initial_count); /* starts it */
}
