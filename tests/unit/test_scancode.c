/*
 * tests/unit/test_scancode.c - Host tests for drivers/input/scancode.c.
 */
#include "drivers/input/scancode.h"
#include "lib/text/key_codes.h"
#include "unit_test.h"

#include <stddef.h>

/* Feed `count` bytes; return how many events came out, the last in *last. */
static int feed(struct scancode_decoder *d, const uint8_t *bytes, size_t count,
                struct key_event *last)
{
    int events = 0;
    for (size_t i = 0; i < count; i++) {
        struct key_event event;
        if (scancode_decode(d, bytes[i], &event)) {
            events++;
            *last = event;
        }
    }
    return events;
}

/* The character typed by one make code, or -1 if the byte gave no event. */
static int type_key(struct scancode_decoder *d, uint8_t make)
{
    struct key_event event;
    if (!scancode_decode(d, make, &event) || !event.pressed) {
        return -1;
    }
    return (unsigned char)event.character;
}

static void press(struct scancode_decoder *d, uint8_t make)
{
    struct key_event event;
    CHECK_EQ(scancode_decode(d, make, &event), true);
}

static void release(struct scancode_decoder *d, uint8_t make)
{
    struct key_event event;
    CHECK_EQ(scancode_decode(d, (uint8_t)(make | 0x80), &event), true);
    CHECK_EQ(event.pressed, false);
    CHECK_EQ(event.character, 0);
}

static void test_make_and_break(void)
{
    struct scancode_decoder d;
    struct key_event event;
    scancode_decoder_init(&d);

    CHECK_EQ(scancode_decode(&d, 0x1e, &event), true);
    CHECK_EQ(event.key, 0x1e);
    CHECK_EQ(event.pressed, true);
    CHECK_EQ(event.character, 'a');
    CHECK_EQ(event.modifiers, 0);

    CHECK_EQ(scancode_decode(&d, 0x9e, &event), true);
    CHECK_EQ(event.key, 0x1e);
    CHECK_EQ(event.pressed, false);
    CHECK_EQ(event.character, 0);
}

static void test_unshifted_layout(void)
{
    struct scancode_decoder d;
    scancode_decoder_init(&d);
    const char *row_numbers = "1234567890-=";
    for (uint8_t i = 0; i < 12; i++) {
        CHECK_EQ(type_key(&d, (uint8_t)(0x02 + i)), row_numbers[i]);
    }
    const char *row_top = "qwertyuiop[]";
    for (uint8_t i = 0; i < 12; i++) {
        CHECK_EQ(type_key(&d, (uint8_t)(0x10 + i)), row_top[i]);
    }
    const char *row_home = "asdfghjkl;'`";
    for (uint8_t i = 0; i < 12; i++) {
        CHECK_EQ(type_key(&d, (uint8_t)(0x1e + i)), row_home[i]);
    }
    const char *row_bottom = "zxcvbnm,./";
    for (uint8_t i = 0; i < 10; i++) {
        CHECK_EQ(type_key(&d, (uint8_t)(0x2c + i)), row_bottom[i]);
    }
    CHECK_EQ(type_key(&d, 0x2b), '\\');
    CHECK_EQ(type_key(&d, KEY_SPACE), ' ');
    CHECK_EQ(type_key(&d, KEY_ENTER), '\n');
    CHECK_EQ(type_key(&d, KEY_BACKSPACE), '\b');
    CHECK_EQ(type_key(&d, KEY_TAB), '\t');
    CHECK_EQ(type_key(&d, KEY_ESCAPE), 0x1b);
    /* Function keys and modifiers type nothing. */
    CHECK_EQ(type_key(&d, 0x3b), 0); /* F1 */
    CHECK_EQ(type_key(&d, 0x58), 0); /* F12 */
}

static void test_shift(void)
{
    struct scancode_decoder d;
    scancode_decoder_init(&d);
    const char *shifted_numbers = "!@#$%^&*()_+";

    press(&d, KEY_LEFT_SHIFT);
    for (uint8_t i = 0; i < 12; i++) {
        CHECK_EQ(type_key(&d, (uint8_t)(0x02 + i)), shifted_numbers[i]);
    }
    CHECK_EQ(type_key(&d, 0x1e), 'A');
    CHECK_EQ(type_key(&d, 0x33), '<');
    CHECK_EQ(type_key(&d, 0x28), '"');
    release(&d, KEY_LEFT_SHIFT);
    CHECK_EQ(type_key(&d, 0x1e), 'a');

    /* Either Shift works, and releasing one keeps the other in effect. */
    press(&d, KEY_LEFT_SHIFT);
    press(&d, KEY_RIGHT_SHIFT);
    release(&d, KEY_LEFT_SHIFT);
    CHECK_EQ(type_key(&d, 0x1e), 'A');
    release(&d, KEY_RIGHT_SHIFT);
    CHECK_EQ(type_key(&d, 0x1e), 'a');
}

static void test_caps_lock(void)
{
    struct scancode_decoder d;
    struct key_event event;
    scancode_decoder_init(&d);

    press(&d, KEY_CAPS_LOCK);
    release(&d, KEY_CAPS_LOCK);
    CHECK_EQ(type_key(&d, 0x1e), 'A');
    /* Letters only: digits are not shifted. */
    CHECK_EQ(type_key(&d, 0x02), '1');
    /* Shift inverts Caps Lock for letters. */
    press(&d, KEY_LEFT_SHIFT);
    CHECK_EQ(type_key(&d, 0x1e), 'a');
    CHECK_EQ(type_key(&d, 0x02), '!');
    release(&d, KEY_LEFT_SHIFT);
    CHECK_EQ(scancode_decode(&d, 0x1e, &event), true);
    CHECK_EQ(event.modifiers, KEY_MOD_CAPS_LOCK);

    /* Held down, the key repeats its make code: it toggles once, not once per
     * make (two makes, so toggling on each would end where it started). */
    press(&d, KEY_CAPS_LOCK);
    press(&d, KEY_CAPS_LOCK);
    release(&d, KEY_CAPS_LOCK);
    CHECK_EQ(type_key(&d, 0x1e), 'a');
}

static void test_ctrl_and_alt(void)
{
    struct scancode_decoder d;
    struct key_event event;
    scancode_decoder_init(&d);

    press(&d, KEY_LEFT_CTRL);
    CHECK_EQ(type_key(&d, 0x2e), 0x03); /* Ctrl+C */
    CHECK_EQ(type_key(&d, 0x1e), 0x01); /* Ctrl+A */
    CHECK_EQ(type_key(&d, 0x2c), 0x1a); /* Ctrl+Z */
    CHECK_EQ(type_key(&d, 0x02), 0);    /* Ctrl+1 types nothing */
    release(&d, KEY_LEFT_CTRL);
    CHECK_EQ(type_key(&d, 0x2e), 'c');

    /* Right Ctrl is E0 1D. */
    const uint8_t right_ctrl[] = {0xe0, 0x1d};
    CHECK_EQ(feed(&d, right_ctrl, 2, &event), 1);
    CHECK_EQ(event.key, KEY_RIGHT_CTRL);
    CHECK_EQ(event.modifiers, KEY_MOD_CTRL);
    CHECK_EQ(type_key(&d, 0x2e), 0x03);
    const uint8_t right_ctrl_up[] = {0xe0, 0x9d};
    CHECK_EQ(feed(&d, right_ctrl_up, 2, &event), 1);
    CHECK_EQ(event.modifiers, 0);

    press(&d, KEY_LEFT_ALT);
    CHECK_EQ(scancode_decode(&d, 0x1e, &event), true);
    CHECK_EQ(event.modifiers, KEY_MOD_ALT);
    CHECK_EQ(event.character, 'a');
    release(&d, KEY_LEFT_ALT);
}

static void test_extended_keys(void)
{
    struct scancode_decoder d;
    struct key_event event;
    scancode_decoder_init(&d);

    /* The prefix alone gives no event. */
    CHECK_EQ(scancode_decode(&d, 0xe0, &event), false);
    CHECK_EQ(scancode_decode(&d, 0x48, &event), true);
    CHECK_EQ(event.key, KEY_UP);
    CHECK_EQ(event.pressed, true);
    CHECK_EQ(event.character, 0);
    const uint8_t up_released[] = {0xe0, 0xc8};
    CHECK_EQ(feed(&d, up_released, 2, &event), 1);
    CHECK_EQ(event.key, KEY_UP);
    CHECK_EQ(event.pressed, false);

    /* The prefix applies to one key only. */
    CHECK_EQ(scancode_decode(&d, 0x48, &event), true);
    CHECK_EQ(event.key, 0x48); /* keypad 8 */

    const uint8_t keypad_enter[] = {0xe0, 0x1c};
    CHECK_EQ(feed(&d, keypad_enter, 2, &event), 1);
    CHECK_EQ(event.key, KEY_KEYPAD_ENTER);
    CHECK_EQ(event.character, '\n');
    const uint8_t keypad_slash[] = {0xe0, 0x35};
    CHECK_EQ(feed(&d, keypad_slash, 2, &event), 1);
    CHECK_EQ(event.character, '/');
    CHECK_EQ(type_key(&d, 0x37), '*');
    CHECK_EQ(type_key(&d, 0x4a), '-');
    CHECK_EQ(type_key(&d, 0x4e), '+');
}

static void test_fake_shift_is_not_shift(void)
{
    /* Print Screen: E0 2A E0 37 pressed, E0 B7 E0 AA released. The E0 2A
     * must not count as Left Shift. */
    struct scancode_decoder d;
    struct key_event event;
    scancode_decoder_init(&d);

    const uint8_t print_screen[] = {0xe0, 0x2a, 0xe0, 0x37};
    CHECK_EQ(feed(&d, print_screen, 4, &event), 2);
    CHECK_EQ(event.modifiers, 0);
    CHECK_EQ(type_key(&d, 0x1e), 'a');
    const uint8_t print_screen_up[] = {0xe0, 0xb7, 0xe0, 0xaa};
    CHECK_EQ(feed(&d, print_screen_up, 4, &event), 2);
    CHECK_EQ(event.modifiers, 0);

    /* And a real Shift held across it stays held. */
    press(&d, KEY_LEFT_SHIFT);
    CHECK_EQ(feed(&d, print_screen_up, 4, &event), 2);
    CHECK_EQ(type_key(&d, 0x1e), 'A');
}

static void test_pause(void)
{
    struct scancode_decoder d;
    struct key_event event;
    scancode_decoder_init(&d);

    const uint8_t pause[] = {0xe1, 0x1d, 0x45, 0xe1, 0x9d, 0xc5};
    for (size_t i = 0; i + 1 < sizeof pause; i++) {
        CHECK_EQ(scancode_decode(&d, pause[i], &event), false);
    }
    CHECK_EQ(scancode_decode(&d, pause[5], &event), true);
    CHECK_EQ(event.key, KEY_PAUSE);
    CHECK_EQ(event.pressed, true);
    /* Its 1D inside the sequence did not press Ctrl. */
    CHECK_EQ(event.modifiers, 0);
    CHECK_EQ(type_key(&d, 0x1e), 'a');
}

static void test_controller_responses_are_ignored(void)
{
    struct scancode_decoder d;
    struct key_event event;
    scancode_decoder_init(&d);

    const uint8_t responses[] = {0x00, 0xff, 0xfa, 0xfe, 0xee};
    for (size_t i = 0; i < sizeof responses; i++) {
        CHECK_EQ(scancode_decode(&d, responses[i], &event), false);
    }
    /* A response also cancels a pending prefix. */
    CHECK_EQ(scancode_decode(&d, 0xe0, &event), false);
    CHECK_EQ(scancode_decode(&d, 0xfa, &event), false);
    CHECK_EQ(scancode_decode(&d, 0x48, &event), true);
    CHECK_EQ(event.key, 0x48);
}

static void test_every_byte_is_safe(void)
{
    /* Every possible byte, after every possible prefix state, decodes
     * without reading outside the tables (ASan would abort). */
    for (unsigned int prefix = 0; prefix < 3; prefix++) {
        for (unsigned int byte = 0; byte < 256; byte++) {
            struct scancode_decoder d;
            struct key_event event;
            scancode_decoder_init(&d);
            d.left_shift = (byte & 1) != 0;
            d.caps_lock = (byte & 2) != 0;
            if (prefix == 1) {
                (void)scancode_decode(&d, 0xe0, &event);
            } else if (prefix == 2) {
                press(&d, KEY_LEFT_CTRL);
            }
            if (scancode_decode(&d, (uint8_t)byte, &event)) {
                /* Releases never type a character. */
                CHECK_EQ(event.pressed || event.character == 0, true);
            }
        }
    }
}

/* The byte one extended key queues when pressed, and 0 on release. */
static void check_extended_typed_byte(struct scancode_decoder *d, uint8_t make, uint8_t expected)
{
    struct key_event event;
    const uint8_t press_bytes[] = {0xe0, make};
    CHECK_EQ(feed(d, press_bytes, 2, &event), 1);
    CHECK_EQ(scancode_typed_byte(&event), expected);
    const uint8_t release_bytes[] = {0xe0, (uint8_t)(make | 0x80)};
    CHECK_EQ(feed(d, release_bytes, 2, &event), 1);
    CHECK_EQ(scancode_typed_byte(&event), 0);
}

static void test_typed_bytes(void)
{
    struct scancode_decoder d;
    struct key_event event;
    scancode_decoder_init(&d);

    check_extended_typed_byte(&d, 0x48, KEY_CODE_UP);
    check_extended_typed_byte(&d, 0x50, KEY_CODE_DOWN);
    check_extended_typed_byte(&d, 0x4b, KEY_CODE_LEFT);
    check_extended_typed_byte(&d, 0x4d, KEY_CODE_RIGHT);
    check_extended_typed_byte(&d, 0x47, KEY_CODE_HOME);
    check_extended_typed_byte(&d, 0x4f, KEY_CODE_END);
    check_extended_typed_byte(&d, 0x53, KEY_CODE_DELETE);
    check_extended_typed_byte(&d, 0x49, KEY_CODE_PAGE_UP);
    check_extended_typed_byte(&d, 0x51, KEY_CODE_PAGE_DOWN);

    /* Without the prefix these are keypad digits, which type nothing. */
    const uint8_t keypad[] = {0x48, 0x50, 0x4b, 0x4d, 0x47, 0x4f, 0x53};
    for (size_t i = 0; i < sizeof keypad; i++) {
        CHECK_EQ(scancode_decode(&d, keypad[i], &event), true);
        CHECK_EQ(scancode_typed_byte(&event), 0);
    }

    /* Characters pass through, and no character byte is a key code. */
    CHECK_EQ(scancode_decode(&d, 0x1e, &event), true); /* a */
    CHECK_EQ(scancode_typed_byte(&event), 'a');
    CHECK_EQ(scancode_decode(&d, 0x0e, &event), true); /* Backspace */
    CHECK_EQ(scancode_typed_byte(&event), '\b');
    CHECK_EQ(scancode_decode(&d, 0x9e, &event), true); /* a released */
    CHECK_EQ(scancode_typed_byte(&event), 0);
    for (unsigned int byte = 0; byte < 0x100; byte++) {
        struct scancode_decoder fresh;
        scancode_decoder_init(&fresh);
        if (scancode_decode(&fresh, (uint8_t)byte, &event)) {
            CHECK_EQ(scancode_typed_byte(&event) < 0x80, true);
        }
    }
}

/* The bytes that `count` scancode bytes queue, one after the other. */
static void check_typed(const uint8_t *bytes, size_t count, const uint8_t *expected, size_t length)
{
    struct scancode_decoder d;
    struct key_event event;
    size_t n = 0;
    scancode_decoder_init(&d);
    for (size_t i = 0; i < count; i++) {
        const uint8_t typed =
            scancode_decode(&d, bytes[i], &event) ? scancode_typed_byte(&event) : 0;
        if (typed != 0) {
            CHECK_EQ(typed, n < length ? expected[n] : 0);
            n++;
        }
    }
    CHECK_EQ(n, length);
}
#define CHECK_TYPED(bytes, expected) check_typed(bytes, sizeof(bytes), expected, sizeof(expected))

static void test_chords(void)
{
    /* Super alone counts when released, however long it was held; twice. */
    const uint8_t alone[] = {0xe0, 0x5b, 0xe0, 0x5b, 0xe0, 0xdb, 0xe0, 0x5c, 0xe0, 0xdc};
    const uint8_t alone_typed[] = {KEY_CODE_SUPER, KEY_CODE_SUPER};
    CHECK_TYPED(alone, alone_typed);
    /* With other keys it is theirs: Left, E, Z; then an E of its own. */
    const uint8_t with[] = {0xe0, 0x5b, 0xe0, 0x4b, 0xe0, 0xcb, 0x12,
                            0x92, 0x2c, 0xac, 0xe0, 0xdb, 0x12, 0x92};
    const uint8_t with_typed[] = {KEY_CODE_SUPER_LEFT, KEY_CODE_SUPER_A + 4, KEY_CODE_SUPER_A + 25,
                                  'e'};
    CHECK_TYPED(with, with_typed);
    /* Alt+Tab twice, back once with Shift, Alt released; Tab alone after. */
    const uint8_t tabs[] = {0x38, 0x0f, 0x8f, 0x0f, 0x8f, 0x2a, 0x0f, 0x8f, 0xaa, 0xb8, 0x0f, 0x8f};
    const uint8_t tabs_typed[] = {KEY_CODE_ALT_TAB, KEY_CODE_ALT_TAB, KEY_CODE_ALT_TAB_BACK,
                                  KEY_CODE_ALT_TAB_END, '\t'};
    CHECK_TYPED(tabs, tabs_typed);
    /* Alt+F4; Alt alone, and F4 alone, are nothing. */
    const uint8_t close[] = {0x38, 0x3e, 0xbe, 0xb8, 0x38, 0xb8, 0x3e, 0xbe};
    const uint8_t close_typed[] = {KEY_CODE_ALT_F4};
    CHECK_TYPED(close, close_typed);
    /* The arrows and Page Down with Shift, then without. */
    const uint8_t selecting[] = {0x2a, 0xe0, 0x4b, 0xe0, 0xcb, 0xe0, 0x51,
                                 0xe0, 0xd1, 0xaa, 0xe0, 0x4b, 0xe0, 0xcb};
    const uint8_t selecting_typed[] = {KEY_CODE_SHIFT + 2, KEY_CODE_SHIFT_LAST, KEY_CODE_LEFT};
    CHECK_TYPED(selecting, selecting_typed);
}

int main(void)
{
    test_make_and_break();
    test_unshifted_layout();
    test_shift();
    test_caps_lock();
    test_ctrl_and_alt();
    test_extended_keys();
    test_fake_shift_is_not_shift();
    test_pause();
    test_controller_responses_are_ignored();
    test_every_byte_is_safe();
    test_typed_bytes();
    test_chords();
    UNIT_TEST_MAIN_END("scancode");
}
