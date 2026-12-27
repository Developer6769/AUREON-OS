/*
 * tests/unit/test_dmar.c - Host tests for lib/acpi/dmar.c, on hand-built tables.
 */
#include "lib/acpi/dmar.h"

#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

static uint8_t table[256];
static size_t used;

static void put(uint64_t value, unsigned int bytes)
{
    for (unsigned int i = 0; i < bytes; i++) {
        table[used++] = (uint8_t)(value >> (8 * i));
    }
}

static void finish(void)
{
    table[4] = (uint8_t)used;
    table[5] = (uint8_t)(used >> 8);
    table[9] = 0;
    uint8_t sum = 0;
    for (size_t i = 0; i < used; i++) {
        sum = (uint8_t)(sum + table[i]);
    }
    table[9] = (uint8_t)-sum;
}

/* A graphics unit, the unit for the rest, and one reserved range for a
 * device on bus 0 and one behind a bridge. */
static void build(void)
{
    memset(table, 0, sizeof table);
    memcpy(table, "DMAR", 4);
    used = 48;
    put(0, 2), put(24, 2), put(0, 2), put(0, 2), put(0xfed90000, 8);
    put(1, 1), put(8, 1), put(0, 4), put(2, 1), put(0, 1); /* 00:02.0 */
    put(0, 2), put(16, 2), put(1, 2), put(0, 2), put(0xfed91000, 8);
    put(1, 2), put(42, 2), put(0, 4), put(0x9d000000, 8), put(0x9d01ffff, 8);
    put(1, 1), put(8, 1), put(0, 4), put(0x14, 1), put(0, 1);
    put(1, 1), put(10, 1), put(0, 3), put(3, 1), put(0x1c, 1), put(2, 1), put(5, 1), put(1, 1);
    finish();
}

int main(void)
{
    struct dmar_info info;
    build();
    CHECK_EQ(dmar_parse(table, used, &info), 1);
    CHECK_EQ(info.unit_address, 0xfed91000);
    CHECK_EQ(info.other_units, 1);
    CHECK_EQ(info.reserved_count, 2);
    CHECK_EQ(info.reserved[0].base, 0x9d000000);
    CHECK_EQ(info.reserved[0].limit, 0x9d01ffff);
    CHECK_EQ(info.reserved[0].path_length, 1);
    CHECK_EQ(info.reserved[0].path[0].device, 0x14);
    CHECK_EQ(info.reserved[1].start_bus, 3);
    CHECK_EQ(info.reserved[1].path_length, 2);
    CHECK_EQ(info.reserved[1].path[1].device, 5);
    CHECK_EQ(info.reserved[1].path[1].function, 1);

    table[76] = 0; /* no unit is for the rest: neither of the two will do */
    finish();
    CHECK_EQ(dmar_parse(table, used, &info), 1);
    CHECK_EQ(info.unit_address, 0);
    used = 72; /* but one alone does */
    finish();
    CHECK_EQ(dmar_parse(table, used, &info), 1);
    CHECK_EQ(info.unit_address, 0xfed90000);
    CHECK_EQ(info.other_units, 0);
    build();

    CHECK_EQ(dmar_parse(table, used - 1, &info), 0);
    CHECK_EQ(dmar_parse(table, 47, &info), 0);
    table[60] ^= 1; /* checksum */
    CHECK_EQ(dmar_parse(table, used, &info), 0);
    build();
    table[50] = 0; /* an entry of no length */
    finish();
    CHECK_EQ(dmar_parse(table, used, &info), 0);
    build();
    table[97] = 0; /* a reserved range that ends before it starts */
    table[107] = 0, table[106] = 0, table[105] = 0, table[104] = 0;
    finish();
    CHECK_EQ(dmar_parse(table, used, &info), 0);

    /* Damaged tables with a right checksum: never read out of bounds (the
     * copy is exactly as long as the table, for the address sanitizer). */
    for (unsigned int seed = 0; seed < 20000; seed++) {
        build();
        srand(seed);
        for (int n = rand() % 6 + 1; n > 0; n--) {
            const size_t at = 48 + (size_t)rand() % (used - 48);
            table[at] = (uint8_t)rand();
        }
        finish();
        uint8_t *copy = malloc(used);
        memcpy(copy, table, used);
        if (dmar_parse(copy, used, &info)) {
            CHECK_EQ(info.reserved_count <= DMAR_MAX_RESERVED, 1);
            for (size_t i = 0; i < info.reserved_count; i++) {
                CHECK_EQ(info.reserved[i].path_length <= DMAR_MAX_PATH, 1);
            }
        }
        free(copy);
    }
    UNIT_TEST_MAIN_END("dmar");
}
