/*
 * tests/unit/test_hid.c - Host tests for drivers/usb/hid.c, with the kernel's
 * own scancode decoder behind it.
 */
#include "drivers/input/scancode.h"
#include "drivers/usb/hid.h"
#include "lib/text/key_codes.h"

#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

static struct scancode_decoder decoder;
static uint8_t before[HID_REPORT_SIZE];

/* Send a report; the bytes it types, as a string. */
static const char *type(uint8_t modifiers, uint8_t key1, uint8_t key2)
{
    static char typed[HID_SCANCODES_MAX + 1];
    const uint8_t now[HID_REPORT_SIZE] = {modifiers, 0, key1, key2};
    uint8_t codes[HID_SCANCODES_MAX];
    const size_t n = hid_keyboard_scancodes(before, now, codes);
    size_t t = 0;
    for (size_t i = 0; i < n; i++) {
        struct key_event event;
        if (scancode_decode(&decoder, codes[i], &event) && scancode_typed_byte(&event) != 0) {
            typed[t++] = (char)scancode_typed_byte(&event);
        }
    }
    typed[t] = '\0';
    return typed;
}

static void test_keyboard(void)
{
    scancode_decoder_init(&decoder);
    CHECK_EQ(strcmp(type(0, 0x04, 0), "a"), 0);
    CHECK_EQ(strcmp(type(0, 0x04, 0x05), "b"), 0); /* a still held */
    CHECK_EQ(strcmp(type(0, 0x05, 0), ""), 0);
    CHECK_EQ(strcmp(type(0x02, 0x04, 0), "A"), 0); /* left Shift */
    CHECK_EQ(strcmp(type(0x20, 0x1e, 0), "!"), 0); /* right Shift, 1 */
    CHECK_EQ(strcmp(type(0x01, 0x06, 0), "\x03"), 0);
    CHECK_EQ(strcmp(type(0, 0, 0), ""), 0);
    CHECK_EQ(strcmp(type(0, 0x28, 0), "\n"), 0);
    CHECK_EQ((uint8_t)type(0, 0x52, 0)[0], KEY_CODE_UP);
    CHECK_EQ((uint8_t)type(0, 0x4b, 0)[0], KEY_CODE_PAGE_UP);
    CHECK_EQ(strcmp(type(0, 0x38, 0), "/"), 0);

    /* The whole row, in the order of the usage table. */
    static const char row[] = "abcdefghijklmnopqrstuvwxyz1234567890\n\x1b\b\t -=[]\\\\;'`,./";
    for (size_t i = 0; i < sizeof row - 1; i++) {
        const char *typed = type(0, (uint8_t)(4 + i), 0);
        CHECK_EQ(typed[0], row[i]);
        CHECK_EQ(typed[1], '\0');
    }

    /* Too many keys down: nothing changes. */
    type(0, 0x04, 0);
    CHECK_EQ(strcmp(type(0, 1, 1), ""), 0);
    CHECK_EQ(before[2], 0x04);
    /* A held key repeats; a held modifier does not. */
    uint8_t codes[2];
    CHECK_EQ(hid_keyboard_repeat(before, codes), 1);
    CHECK_EQ(codes[0], 0x1e);
    type(0, 0x52, 0);
    CHECK_EQ(hid_keyboard_repeat(before, codes), 2);
    type(0x02, 0, 0);
    CHECK_EQ(hid_keyboard_repeat(before, codes), 0);

    for (unsigned int seed = 0; seed < 20000; seed++) { /* never too many */
        uint8_t now[HID_REPORT_SIZE], out[HID_SCANCODES_MAX];
        srand(seed);
        for (size_t i = 0; i < sizeof now; i++) {
            now[i] = (uint8_t)rand();
        }
        CHECK_EQ(hid_keyboard_scancodes(before, now, out) <= HID_SCANCODES_MAX, 1);
    }
}

/* A keyboard with a mouse in it, and a storage interface between them. */
static const uint8_t good[] = {
    9, 2,    82,   0, 3, 1, 0,    0xa0, 50,                         /* configuration 1 */
    9, 4,    0,    0, 1, 3, 1,    1,    0,                          /* a boot keyboard */
    9, 0x21, 0x11, 1, 0, 1, 0x22, 63,   0,                          /* its HID descriptor */
    7, 5,    0x81, 3, 8, 0, 10,                                     /* */
    9, 4,    1,    0, 2, 8, 6,    0x50, 0,  7, 5, 0x82, 2, 0, 2, 0, /* storage */
    7, 5,    0x03, 2, 0, 2, 0,                                      /* */
    9, 4,    2,    0, 1, 3, 1,    2,    0,  7, 5, 0x84, 3, 4, 0, 7, /* a boot mouse */
};

static void test_find(void)
{
    struct hid_interface found[2];
    uint8_t configuration;
    CHECK_EQ(hid_find(good, sizeof good, found, 2, &configuration), 2);
    CHECK_EQ(configuration, 1);
    CHECK_EQ(found[0].keyboard, 1);
    CHECK_EQ(found[0].endpoint, 1);
    CHECK_EQ(found[0].packet_size, 8);
    CHECK_EQ(found[0].interval, 10);
    CHECK_EQ(found[1].keyboard, 0);
    CHECK_EQ(found[1].interface, 2);
    CHECK_EQ(found[1].endpoint, 4);
    CHECK_EQ(hid_find(good, sizeof good, found, 1, &configuration), 1);
    CHECK_EQ(hid_find(good, 30, found, 2, &configuration), 0); /* cut short */
    CHECK_EQ(hid_find(good, 0, found, 2, &configuration), 0);

    for (unsigned int seed = 0; seed < 20000; seed++) { /* damaged */
        srand(seed);
        const size_t size = (size_t)rand() % (sizeof good + 1);
        uint8_t *copy = malloc(size + 1);
        memcpy(copy + 1, good, size); /* the end is the block's: ASan sees past it */
        for (int n = rand() % 5; n > 0 && size > 0; n--) {
            copy[1 + (size_t)rand() % size] = (uint8_t)rand();
        }
        const size_t n = hid_find(copy + 1, size, found, 2, &configuration);
        CHECK_EQ(n <= 2, 1);
        for (size_t i = 0; i < n; i++) {
            CHECK_EQ(found[i].endpoint >= 1 && found[i].endpoint <= 15, 1);
            CHECK_EQ(found[i].packet_size != 0, 1);
        }
        free(copy);
    }
}

int main(void)
{
    test_keyboard();
    test_find();
    UNIT_TEST_MAIN_END("hid");
}
