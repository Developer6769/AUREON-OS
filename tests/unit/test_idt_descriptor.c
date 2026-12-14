/*
 * tests/unit/test_idt_descriptor.c - Host tests for IDT gate encoding.
 *
 * Expected values are derived by hand from the bit layout documented in
 * arch/x86_64/idt_descriptor.h.
 */
#include "arch/x86_64/idt_descriptor.h"
#include "unit_test.h"

static void test_kernel_interrupt_gate_with_ist(void)
{
    /* Handler 0xffffffff80001234, selector 0x08, IST 1, interrupt gate, DPL 0:
     * low  = offset[31:16]=0x8000 | attr 0x8E | IST 1 | selector 0x0008 | offset[15:0]=0x1234
     * high = offset[63:32] */
    const struct idt_gate_descriptor gate =
        idt_make_gate(0xffffffff80001234ull, 0x08, 1, IDT_GATE_TYPE_INTERRUPT, IDT_GATE_DPL_KERNEL);

    CHECK_EQ(gate.low, 0x80008E0100081234ull);
    CHECK_EQ(gate.high, 0x00000000ffffffffull);
}

static void test_user_trap_gate_every_offset_byte(void)
{
    /* Distinct bytes show each part of the offset lands in its own field.
     * attr = present 0x80 | DPL 3 0x60 | trap 0xF = 0xEF. */
    const struct idt_gate_descriptor gate =
        idt_make_gate(0x1122334455667788ull, 0x08, 0, IDT_GATE_TYPE_TRAP, IDT_GATE_DPL_USER);

    CHECK_EQ(gate.low, 0x5566EF0000087788ull);
    CHECK_EQ(gate.high, 0x0000000011223344ull);
}

static void test_oversized_fields_are_truncated(void)
{
    /* IST 9 does not fit 3 bits (keeps 1); DPL 7 keeps 3; type 0x1E keeps 0xE.
     * None may leak into the neighbouring zero bits. */
    const struct idt_gate_descriptor gate = idt_make_gate(0, 0, 9, 0x1E, 7);

    CHECK_EQ(gate.low, 0x0000EE0100000000ull);
    CHECK_EQ(gate.high, 0);
}

int main(void)
{
    test_kernel_interrupt_gate_with_ist();
    test_user_trap_gate_every_offset_byte();
    test_oversized_fields_are_truncated();
    UNIT_TEST_MAIN_END("idt_descriptor");
}
