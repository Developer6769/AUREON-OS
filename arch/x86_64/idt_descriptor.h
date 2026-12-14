/*
 * arch/x86_64/idt_descriptor.h - Encoding of 64-bit IDT gate descriptors.
 *
 * Each of the 256 IDT entries is a 16-byte gate describing the code to run
 * for one interrupt vector:
 *
 *   bits   0-15   handler offset[15:0]
 *   bits  16-31   code segment selector
 *   bits  32-34   IST index (0 = no stack switch, 1-7 = TSS IST stack)
 *   bits  35-39   zero
 *   bits  40-43   gate type (interrupt gate or trap gate)
 *   bit   44      zero
 *   bits  45-46   DPL: lowest privilege allowed to raise it with INT n
 *   bit   47      present
 *   bits  48-63   handler offset[31:16]
 *   bits  64-95   handler offset[63:32]
 *   bits  96-127  reserved, zero
 *
 * Pure computation with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_idt_descriptor.c).
 *
 * Reference: Intel SDM Vol. 3A, section 7.14.1 "64-Bit Mode IDT".
 */
#ifndef AUREON_ARCH_X86_64_IDT_DESCRIPTOR_H
#define AUREON_ARCH_X86_64_IDT_DESCRIPTOR_H

#include <stdint.h>

/*
 * Interrupt gates clear RFLAGS.IF on entry, so no other maskable interrupt
 * can nest inside the handler. Trap gates leave IF unchanged.
 */
#define IDT_GATE_TYPE_INTERRUPT 0xE
#define IDT_GATE_TYPE_TRAP      0xF

#define IDT_GATE_DPL_KERNEL 0
#define IDT_GATE_DPL_USER   3

#define IDT_GATE_IST_NONE 0
#define IDT_GATE_IST_MASK 0x7

struct idt_gate_descriptor {
    uint64_t low;
    uint64_t high;
};

/*
 * Build a present gate for `handler`, entered with code segment `selector`,
 * on IST stack `ist` (0 for none; bits above the 3-bit field are discarded),
 * of `gate_type` (IDT_GATE_TYPE_*), callable by INT n from privilege `dpl`
 * and above (only the low 2 bits are used).
 */
static inline struct idt_gate_descriptor idt_make_gate(uint64_t handler, uint16_t selector,
                                                       uint8_t ist, uint8_t gate_type, uint8_t dpl)
{
    const uint64_t present = 1;
    const uint64_t attributes =
        (present << 7) | ((uint64_t)(dpl & 0x3u) << 5) | (uint64_t)(gate_type & 0xFu);

    const struct idt_gate_descriptor gate = {
        .low = (handler & 0xFFFFu) | ((uint64_t)selector << 16) |
               ((uint64_t)(ist & IDT_GATE_IST_MASK) << 32) | (attributes << 40) |
               (((handler >> 16) & 0xFFFFu) << 48),
        .high = handler >> 32,
    };
    return gate;
}

#endif /* AUREON_ARCH_X86_64_IDT_DESCRIPTOR_H */
