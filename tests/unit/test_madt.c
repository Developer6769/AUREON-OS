/*
 * tests/unit/test_madt.c - Host tests for lib/acpi/madt.c, with a mutation fuzz
 * loop: the table comes from firmware and must never be read out of bounds
 * (the unit tests run under AddressSanitizer).
 */
#include "lib/acpi/madt.h"

#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

static size_t put(uint8_t *t, size_t at, const uint8_t *entry, size_t size)
{
    memcpy(t + at, entry, size);
    return at + size;
}

static void finish(uint8_t *t, size_t length)
{
    t[4] = (uint8_t)length;
    t[5] = (uint8_t)(length >> 8);
    t[6] = t[7] = 0;
    t[9] = 0;
    uint8_t sum = 0;
    for (size_t i = 0; i < length; i++) {
        sum = (uint8_t)(sum + t[i]);
    }
    t[9] = (uint8_t)-sum;
}

/* What QEMU's q35 machine gives with two CPUs. */
static size_t make_table(uint8_t *t)
{
    memset(t, 0, 512);
    memcpy(t, "APIC", 4);
    t[36] = 0x00, t[37] = 0x00, t[38] = 0xe0, t[39] = 0xfe; /* 0xfee00000 */
    t[40] = MADT_FLAG_PCAT_COMPAT;
    size_t n = 44;
    const uint8_t cpu0[] = {0, 8, 0, 0, 1, 0, 0, 0};
    const uint8_t cpu1[] = {0, 8, 1, 1, 1, 0, 0, 0};
    const uint8_t ioapic[] = {1, 12, 0, 0, 0x00, 0x00, 0xc0, 0xfe, 0, 0, 0, 0};
    const uint8_t timer[] = {2, 10, 0, 0, 2, 0, 0, 0, 0, 0};                /* IRQ 0 -> GSI 2 */
    const uint8_t sci[] = {2, 10, 0, 9, 9, 0, 0, 0, 0x0d, 0};               /* level, high */
    const uint8_t nmi[] = {4, 6, 0xff, 0, 0, 1};                            /* skipped */
    const uint8_t x2[] = {9, 16, 0, 0, 7, 0, 0, 0, 2, 0, 0, 0, 5, 0, 0, 0}; /* online-capable */
    n = put(t, n, cpu0, sizeof cpu0);
    n = put(t, n, cpu1, sizeof cpu1);
    n = put(t, n, ioapic, sizeof ioapic);
    n = put(t, n, timer, sizeof timer);
    n = put(t, n, sci, sizeof sci);
    n = put(t, n, nmi, sizeof nmi);
    n = put(t, n, x2, sizeof x2);
    finish(t, n);
    return n;
}

int main(void)
{
    uint8_t t[512];
    struct madt_info info;
    const size_t length = make_table(t);

    CHECK_EQ(madt_parse(t, length, &info), true);
    CHECK_EQ(info.lapic_address, 0xfee00000u);
    CHECK_EQ(info.flags, MADT_FLAG_PCAT_COMPAT);
    CHECK_EQ(info.cpu_count, 3);
    CHECK_EQ(info.cpus[1].apic_id, 1);
    CHECK_EQ(info.cpus[1].enabled, true);
    CHECK_EQ(info.cpus[2].apic_id, 7);
    CHECK_EQ(info.cpus[2].processor_uid, 5);
    CHECK_EQ(info.cpus[2].enabled, false);
    CHECK_EQ(info.cpus[2].online_capable, true);
    CHECK_EQ(info.ioapic_count, 1);
    CHECK_EQ(info.ioapics[0].address, 0xfec00000u);
    CHECK_EQ(info.ioapics[0].gsi_base, 0);
    CHECK_EQ(info.override_count, 2);
    CHECK_EQ(info.dropped, 0);
    uint16_t flags;
    CHECK_EQ(madt_irq_to_gsi(&info, 0, &flags), 2);
    CHECK_EQ(flags, 0);
    CHECK_EQ(madt_irq_to_gsi(&info, 9, &flags), 9);
    CHECK_EQ(flags, 0x0d);
    CHECK_EQ(madt_irq_to_gsi(&info, 1, &flags), 1);

    /* Refused: wrong signature, bad checksum, a length past the buffer,
     * a length below the header. */
    uint8_t bad[512];
    memcpy(bad, t, sizeof bad);
    bad[0] = 'X';
    CHECK_EQ(madt_parse(bad, length, &info), false);
    memcpy(bad, t, sizeof bad);
    bad[50] ^= 1;
    CHECK_EQ(madt_parse(bad, length, &info), false);
    CHECK_EQ(madt_parse(t, length - 1, &info), false);
    memcpy(bad, t, sizeof bad);
    finish(bad, 40);
    CHECK_EQ(madt_parse(bad, sizeof bad, &info), false);

    /* A zero-length entry would loop forever; an entry running past the
     * end, or too short for its type, is malformed. */
    memcpy(bad, t, sizeof bad);
    bad[45] = 0;
    finish(bad, length);
    CHECK_EQ(madt_parse(bad, length, &info), false);
    memcpy(bad, t, sizeof bad);
    bad[45] = 200;
    finish(bad, length);
    CHECK_EQ(madt_parse(bad, length, &info), false);
    memcpy(bad, t, sizeof bad);
    bad[45] = 4; /* a local APIC entry needs 8 */
    finish(bad, length);
    CHECK_EQ(madt_parse(bad, length, &info), false);

    /* More CPUs than kept: counted, not written past the array. */
    uint8_t big[44 + 8 * (MADT_MAX_CPUS + 3)];
    memset(big, 0, sizeof big);
    memcpy(big, "APIC", 4);
    size_t n = 44;
    for (int i = 0; i < MADT_MAX_CPUS + 3; i++) {
        const uint8_t cpu[] = {0, 8, (uint8_t)i, (uint8_t)i, 1, 0, 0, 0};
        n = put(big, n, cpu, sizeof cpu);
    }
    finish(big, n);
    CHECK_EQ(madt_parse(big, n, &info), true);
    CHECK_EQ(info.cpu_count, MADT_MAX_CPUS);
    CHECK_EQ(info.dropped, 3);

    /* Fuzz: random mutations with a valid checksum, and every truncation.
     * Each must parse or be refused, never read outside the table (ASan). */
    srand(1);
    for (int round = 0; round < 20000; round++) {
        uint8_t *m = malloc(length);
        memcpy(m, t, length);
        const int changes = 1 + rand() % 4;
        for (int c = 0; c < changes; c++) {
            m[44 + (size_t)rand() % (length - 44)] = (uint8_t)rand();
        }
        finish(m, length);
        (void)madt_parse(m, length, &info);
        CHECK_EQ(info.cpu_count <= MADT_MAX_CPUS, true);
        free(m);
    }
    for (size_t cut = 0; cut < length; cut++) {
        uint8_t *m = malloc(cut + 1);
        memcpy(m, t, cut);
        if (cut >= 10) {
            finish(m, cut);
        }
        const bool ok = madt_parse(m, cut, &info);
        if (cut < 44) {
            CHECK_EQ(ok, false);
        }
        free(m);
    }

    UNIT_TEST_MAIN_END("madt");
}
