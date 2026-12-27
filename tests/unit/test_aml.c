/*
 * tests/unit/test_aml.c - The AML interpreter (lib/acpi/aml.c), on a small DSDT
 * and on the boot test's battery SSDT (tests/integration/battery_ssdt.py),
 * with the CMOS that the SSDT uses emulated; then both tables mutated and
 * cut short, thousands of times, run under the sanitizers (F9), and tables
 * that nest deeper than the interpreter allows or loop without end.
 */
#include "lib/acpi/aml.h"
#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

/* Generated with battery_ssdt.py's helpers. The DSDT's methods:
 *   BUFS: CreateDWordField (BUF0, 4, DW1), store into it, read a byte back
 *   DIVM (a, b): (a / b) << 8 + a % b
 *   STRC: Concatenate ("AB", "CD")
 *   OSIT: _OSI ("Windows 2015")
 *   SIZE: SizeOf a method's own Package (3 items)
 *   CALL: DIVM (100, 7)
 *   TOIN: ToInteger ("0x1F") */
static const uint8_t dsdt[] = {
    0x44, 0x53, 0x44, 0x54, 0xdb, 0x00, 0x00, 0x00, 0x02, 0xd0, 0x41, 0x55, 0x52, 0x45, 0x4f, 0x4e,
    0x54, 0x45, 0x53, 0x54, 0x20, 0x20, 0x20, 0x20, 0x01, 0x00, 0x00, 0x00, 0x41, 0x55, 0x52, 0x4e,
    0x01, 0x00, 0x00, 0x00, 0x08, 0x42, 0x55, 0x46, 0x30, 0x11, 0x0b, 0x0a, 0x08, 0x01, 0x02, 0x03,
    0x04, 0x05, 0x06, 0x07, 0x08, 0x14, 0x25, 0x42, 0x55, 0x46, 0x53, 0x00, 0x8a, 0x42, 0x55, 0x46,
    0x30, 0x0a, 0x04, 0x44, 0x57, 0x31, 0x5f, 0x70, 0x0c, 0x44, 0x33, 0x22, 0x11, 0x44, 0x57, 0x31,
    0x5f, 0xa4, 0x83, 0x88, 0x42, 0x55, 0x46, 0x30, 0x0a, 0x05, 0x00, 0x14, 0x14, 0x44, 0x49, 0x56,
    0x4d, 0x02, 0x78, 0x68, 0x69, 0x61, 0x60, 0xa4, 0x72, 0x79, 0x60, 0x0a, 0x08, 0x00, 0x61, 0x00,
    0x14, 0x11, 0x53, 0x54, 0x52, 0x43, 0x00, 0xa4, 0x73, 0x0d, 0x41, 0x42, 0x00, 0x0d, 0x43, 0x44,
    0x00, 0x00, 0x14, 0x1e, 0x4f, 0x53, 0x49, 0x54, 0x00, 0xa0, 0x15, 0x5f, 0x4f, 0x53, 0x49, 0x0d,
    0x57, 0x69, 0x6e, 0x64, 0x6f, 0x77, 0x73, 0x20, 0x32, 0x30, 0x31, 0x35, 0x00, 0xa4, 0x01, 0xa4,
    0x00, 0x14, 0x19, 0x53, 0x49, 0x5a, 0x45, 0x00, 0x08, 0x50, 0x4b, 0x47, 0x5f, 0x12, 0x07, 0x03,
    0x01, 0x0a, 0x02, 0x0a, 0x03, 0xa4, 0x87, 0x50, 0x4b, 0x47, 0x5f, 0x14, 0x0f, 0x43, 0x41, 0x4c,
    0x4c, 0x00, 0xa4, 0x44, 0x49, 0x56, 0x4d, 0x0a, 0x64, 0x0a, 0x07, 0x14, 0x0f, 0x54, 0x4f, 0x49,
    0x4e, 0x00, 0xa4, 0x99, 0x0d, 0x30, 0x78, 0x31, 0x46, 0x00, 0x00,
};

static const uint8_t battery_ssdt[] = {
    0x53, 0x53, 0x44, 0x54, 0x3f, 0x01, 0x00, 0x00, 0x02, 0x55, 0x41, 0x55, 0x52, 0x45, 0x4f, 0x4e,
    0x42, 0x41, 0x54, 0x54, 0x45, 0x52, 0x59, 0x20, 0x01, 0x00, 0x00, 0x00, 0x41, 0x55, 0x52, 0x4e,
    0x01, 0x00, 0x00, 0x00, 0x10, 0x4a, 0x11, 0x5c, 0x5f, 0x53, 0x42, 0x5f, 0x5b, 0x82, 0x48, 0x0d,
    0x42, 0x41, 0x54, 0x30, 0x08, 0x5f, 0x48, 0x49, 0x44, 0x0c, 0x41, 0xd0, 0x0c, 0x0a, 0x08, 0x5f,
    0x55, 0x49, 0x44, 0x01, 0x5b, 0x80, 0x43, 0x4d, 0x53, 0x5f, 0x01, 0x0a, 0x70, 0x0a, 0x02, 0x5b,
    0x81, 0x10, 0x43, 0x4d, 0x53, 0x5f, 0x01, 0x43, 0x49, 0x44, 0x58, 0x08, 0x43, 0x44, 0x41, 0x54,
    0x08, 0x5b, 0x86, 0x12, 0x43, 0x49, 0x44, 0x58, 0x43, 0x44, 0x41, 0x54, 0x01, 0x00, 0x40, 0x27,
    0x43, 0x48, 0x52, 0x47, 0x08, 0x08, 0x50, 0x42, 0x53, 0x54, 0x12, 0x06, 0x04, 0x00, 0x00, 0x00,
    0x00, 0x14, 0x09, 0x5f, 0x53, 0x54, 0x41, 0x00, 0xa4, 0x0a, 0x1f, 0x14, 0x35, 0x5f, 0x42, 0x49,
    0x46, 0x00, 0xa4, 0x12, 0x2d, 0x0d, 0x01, 0x0b, 0x88, 0x13, 0x0b, 0xc0, 0x12, 0x01, 0x0b, 0x5c,
    0x2b, 0x0b, 0xe0, 0x01, 0x0a, 0x64, 0x0a, 0x0a, 0x0a, 0x0a, 0x0d, 0x41, 0x55, 0x52, 0x45, 0x4f,
    0x4e, 0x00, 0x0d, 0x31, 0x00, 0x0d, 0x4c, 0x49, 0x4f, 0x4e, 0x00, 0x0d, 0x51, 0x45, 0x4d, 0x55,
    0x00, 0x14, 0x44, 0x04, 0x5f, 0x42, 0x53, 0x54, 0x00, 0x70, 0x00, 0x60, 0xa2, 0x07, 0x95, 0x60,
    0x0a, 0x3e, 0x75, 0x60, 0x70, 0x60, 0x43, 0x48, 0x52, 0x47, 0x70, 0x0a, 0x02, 0x88, 0x50, 0x42,
    0x53, 0x54, 0x00, 0x00, 0x70, 0x77, 0x43, 0x48, 0x52, 0x47, 0x0a, 0x30, 0x00, 0x88, 0x50, 0x42,
    0x53, 0x54, 0x0a, 0x02, 0x00, 0x70, 0x0b, 0x5c, 0x2b, 0x88, 0x50, 0x42, 0x53, 0x54, 0x0a, 0x03,
    0x00, 0xa4, 0x50, 0x42, 0x53, 0x54, 0x5b, 0x82, 0x37, 0x41, 0x44, 0x50, 0x30, 0x08, 0x5f, 0x48,
    0x49, 0x44, 0x0d, 0x41, 0x43, 0x50, 0x49, 0x30, 0x30, 0x30, 0x33, 0x00, 0x14, 0x22, 0x5f, 0x50,
    0x53, 0x52, 0x00, 0xa0, 0x19, 0x93, 0x83, 0x88, 0x5c, 0x2f, 0x03, 0x5f, 0x53, 0x42, 0x5f, 0x42,
    0x41, 0x54, 0x30, 0x5f, 0x42, 0x53, 0x54, 0x00, 0x00, 0x0a, 0x02, 0xa4, 0x01, 0xa4, 0x00,
};

static uint8_t cmos[128];
static uint8_t cmos_index;

static uint64_t host_read(uint8_t space, uint32_t pci, uint64_t address, unsigned int bits)
{
    (void)pci;
    (void)bits;
    if (space == AML_SPACE_IO && address == 0x70) {
        return cmos_index;
    }
    if (space == AML_SPACE_IO && address == 0x71) {
        return cmos[cmos_index & 0x7f];
    }
    return 0;
}

static void host_write(uint8_t space, uint32_t pci, uint64_t address, unsigned int bits,
                       uint64_t value)
{
    (void)pci;
    (void)bits;
    if (space == AML_SPACE_IO && address == 0x70) {
        cmos_index = (uint8_t)value;
    } else if (space == AML_SPACE_IO && address == 0x71) {
        cmos[cmos_index & 0x7f] = (uint8_t)value;
    }
}

static bool count_batteries(struct aml_node *device, void *context);

/* For the fuzz loop: every block on a list, so that all of a namespace is
 * freed before the next aml_init() and the leak checker stays quiet. */
struct tracked {
    struct tracked *prev, *next;
    uint64_t pad; /* keeps what follows 16-byte aligned */
};
static struct tracked tracked_list = {&tracked_list, &tracked_list, 0};

static void *tracked_alloc(size_t size)
{
    struct tracked *t = calloc(1, sizeof *t + size);
    if (t == NULL) {
        return NULL;
    }
    t->next = tracked_list.next;
    t->prev = &tracked_list;
    tracked_list.next->prev = t;
    tracked_list.next = t;
    return t + 1;
}

static void tracked_free(void *pointer)
{
    if (pointer == NULL) {
        return;
    }
    struct tracked *t = (struct tracked *)pointer - 1;
    t->prev->next = t->next;
    t->next->prev = t->prev;
    free(t);
}

static void tracked_free_all(void)
{
    while (tracked_list.next != &tracked_list) {
        tracked_free(tracked_list.next + 1);
    }
}

static const struct aml_host host = {tracked_alloc, tracked_free, host_read, host_write,
                                     NULL,          NULL,         NULL};

static uint64_t slept_ms;

static void count_sleep(uint64_t ms)
{
    slept_ms += ms;
}

static const struct aml_host fuzz_host = {tracked_alloc, tracked_free, host_read, host_write,
                                          count_sleep,   NULL,         NULL};

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;

static uint64_t rng(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

/* Load a copy of `table` (exactly its length, so that the address
 * sanitizer sees any read past it) mutated at random, and run everything
 * in it. Only crashes and sanitizer reports fail. */
static void fuzz_once(const uint8_t *table, size_t length)
{
    size_t n = length;
    switch (rng() % 4) {
    case 0: /* cut short */
        n = (size_t)(rng() % (length + 1));
        break;
    case 1: /* the length field too */
        break;
    default:
        break;
    }
    uint8_t *copy = malloc(n ? n : 1);
    memcpy(copy, table, n);
    const unsigned int flips = 1 + (unsigned int)(rng() % 6);
    for (unsigned int i = 0; i < flips && n > 36; i++) {
        const size_t at = 36 + (size_t)(rng() % (n - 36));
        copy[at] = (rng() % 3 == 0) ? (uint8_t)rng() : (uint8_t)(copy[at] ^ (1u << (rng() % 8)));
    }
    aml_init(&fuzz_host);
    aml_load_table(copy, n);
    static const char *const methods[] = {
        "\\BUFS", "\\CALL",          "\\OSIT",          "\\SIZE",          "\\TOIN",
        "\\STRC", "\\_SB.BAT0._STA", "\\_SB.BAT0._BIF", "\\_SB.BAT0._BST", "\\_SB.ADP0._PSR"};
    struct aml_value v;
    for (size_t i = 0; i < sizeof methods / sizeof methods[0]; i++) {
        aml_eval(NULL, methods[i], NULL, 0, &v);
        aml_release();
    }
    struct aml_value args[2] = {{.type = AML_INTEGER, .integer = rng()},
                                {.type = AML_INTEGER, .integer = rng() % 4}};
    aml_eval(NULL, "\\DIVM", args, 2, &v); /* dividing by 0 included */
    aml_release();
    int batteries = 0;
    aml_for_each_device(count_batteries, &batteries);
    aml_initialize_devices();
    aml_release();
    free(copy);
    tracked_free_all();
}

/* A table header followed by `body`. */
static uint8_t *make_table(const uint8_t *body, size_t body_length, size_t *length)
{
    *length = 36 + body_length;
    uint8_t *t = calloc(1, *length);
    memcpy(t, "SSDT", 4);
    t[4] = (uint8_t)*length;
    t[5] = (uint8_t)(*length >> 8);
    t[6] = (uint8_t)(*length >> 16);
    t[8] = 2;
    memcpy(t + 36, body, body_length);
    return t;
}

/* Method NEST: Return (Add (Add (Add (... 1 ..., 1), 1), 1)), `levels` deep:
 * more than the interpreter nests must fail, not run off the stack. */
static bool run_nested(unsigned int levels)
{
    const size_t code_length = 1 + 2 * (size_t)levels + 1 + 3 * (size_t)levels;
    uint8_t *code = malloc(code_length);
    size_t at = 0;
    code[at++] = 0xa4; /* Return */
    for (unsigned int i = 0; i < levels; i++) {
        code[at++] = 0x72; /* Add */
    }
    code[at++] = 0x01; /* One */
    for (unsigned int i = 0; i < levels; i++) {
        code[at++] = 0x01; /* One */
        code[at++] = 0x00; /* no target */
    }
    /* Method (NEST) { code }: 0x14, a 4-byte PkgLength, the name, flags. */
    const size_t method_length = 4 + 4 + 1 + at;
    const size_t body_length = 1 + method_length;
    uint8_t *body = malloc(body_length);
    body[0] = 0x14;
    body[1] = (uint8_t)(0xc0 | (method_length & 0x0f));
    body[2] = (uint8_t)(method_length >> 4);
    body[3] = (uint8_t)(method_length >> 12);
    body[4] = (uint8_t)(method_length >> 20);
    memcpy(body + 5, "NEST", 4);
    body[9] = 0x00;
    memcpy(body + 10, code, at);
    size_t length;
    uint8_t *table = make_table(body, body_length, &length);
    aml_init(&fuzz_host);
    aml_load_table(table, length);
    uint64_t v = 0;
    const bool ok = aml_eval_integer(NULL, "\\NEST", &v) && v == levels + 1;
    aml_release();
    free(table);
    free(body);
    free(code);
    tracked_free_all();
    return ok;
}

/* Method LOOP: While (One) { While (One) { Sleep (1000) } }: ends, by
 * the budget, rather than looping 200000 squared times or sleeping for
 * days. */
static bool run_endless(void)
{
    static const uint8_t body[] = {
        0x14, 0x13, 'L',  'O',  'O',  'P', 0x00, /* Method (LOOP) */
        0xa2, 0x0c, 0x01,                        /* While (One) */
        0xa2, 0x08, 0x01,                        /* While (One) */
        0x5b, 0x22, 0x0b, 0xe8, 0x03,            /* Sleep (1000) */
        0xa3, 0xa3,                              /* Noop Noop */
    };
    size_t length;
    uint8_t *table = make_table(body, sizeof body, &length);
    aml_init(&fuzz_host);
    aml_load_table(table, length);
    slept_ms = 0;
    struct aml_value v;
    const bool ok = aml_find(NULL, "\\LOOP") != NULL && !aml_eval(NULL, "\\LOOP", NULL, 0, &v);
    aml_release();
    free(table);
    tracked_free_all();
    return ok && slept_ms <= 5000;
}

static uint64_t integer(const char *path)
{
    uint64_t v = 0xdead;
    CHECK_EQ(aml_eval_integer(NULL, path, &v), true);
    return v;
}

static bool count_batteries(struct aml_node *device, void *context)
{
    if (aml_device_is(device, "PNP0C0A")) {
        ++*(int *)context;
    }
    return true;
}

/* Name (X, DerefOf (RefOf (Zero))): a reference to no object is refused, not
 * followed to address 0. */
static bool null_reference_refused(void)
{
    static const uint8_t body[] = {0x08, 'X', '_', '_', '_', 0x83, 0x71, 0x00};
    size_t length;
    uint8_t *table = make_table(body, sizeof body, &length);
    aml_init(&fuzz_host);
    const bool loaded = aml_load_table(table, length);
    free(table);
    tracked_free_all();
    return !loaded;
}

int main(void)
{
    aml_init(&host);
    CHECK_EQ(aml_load_table(dsdt, sizeof dsdt), true);
    CHECK_EQ(aml_load_table(battery_ssdt, sizeof battery_ssdt), true);

    CHECK_EQ(integer("\\BUFS"), 0x33);
    CHECK_EQ(integer("\\CALL"), 0xe02);
    CHECK_EQ(integer("\\OSIT"), 1);
    CHECK_EQ(integer("\\SIZE"), 3);
    CHECK_EQ(integer("\\SIZE"), 3); /* its Name, made again */
    CHECK_EQ(integer("\\TOIN"), 0x1f);
    struct aml_value args[2] = {{.type = AML_INTEGER, .integer = 50},
                                {.type = AML_INTEGER, .integer = 8}};
    struct aml_value v;
    CHECK_EQ(aml_eval(NULL, "\\DIVM", args, 2, &v), true);
    CHECK_EQ(v.integer, (6 << 8) + 2);
    CHECK_EQ(aml_eval(NULL, "\\STRC", NULL, 0, &v), true);
    CHECK_EQ(v.type, AML_STRING);
    CHECK_EQ(memcmp(v.bytes, "ABCD", 5), 0);
    CHECK_EQ(aml_find(NULL, "\\NONE") == NULL, true);
    aml_release();

    /* The battery. */
    int batteries = 0;
    aml_for_each_device(count_batteries, &batteries);
    CHECK_EQ(batteries, 1);
    struct aml_node *battery = aml_find(NULL, "\\_SB.BAT0");
    CHECK_EQ(battery != NULL, true);
    char path[32];
    aml_path(battery, path, sizeof path);
    CHECK_EQ(strcmp(path, "\\_SB_.BAT0"), 0);
    CHECK_EQ(aml_find(battery, "_INI") == NULL, true); /* not searched for above */
    CHECK_EQ(aml_eval(battery, "_BST", NULL, 0, &v), true);
    CHECK_EQ(v.type, AML_PACKAGE);
    CHECK_EQ(v.length, 4);
    uint64_t n;
    CHECK_EQ(aml_integer(&v.items[0], &n) && n == 2, true);
    CHECK_EQ(aml_integer(&v.items[2], &n) && n == 62 * 48, true);
    CHECK_EQ(cmos[0x4e], 62); /* written through the IndexField */
    CHECK_EQ(aml_eval(battery, "_BIF", NULL, 0, &v), true);
    CHECK_EQ(v.length, 13);
    CHECK_EQ(aml_integer(&v.items[2], &n) && n == 4800, true);
    CHECK_EQ(v.items[12].type, AML_STRING);
    cmos[0x4e] = 0;
    CHECK_EQ(integer("\\_SB.ADP0._PSR"), 1);
    aml_release();
    tracked_free_all();

    /* Malformed firmware (F9). */
    CHECK_EQ(run_nested(10), true);
    CHECK_EQ(run_nested(5000), false);
    CHECK_EQ(run_nested(100), false);
    CHECK_EQ(run_nested(40), true);
    CHECK_EQ(run_nested(62), true);
    CHECK_EQ(run_endless(), true);
    CHECK_EQ(null_reference_refused(), true);
    for (unsigned int i = 0; i < 3000; i++) {
        fuzz_once(dsdt, sizeof dsdt);
        fuzz_once(battery_ssdt, sizeof battery_ssdt);
    }
    CHECK_EQ(run_nested(10), true); /* still works after all that */

    UNIT_TEST_MAIN_END("aml");
}
