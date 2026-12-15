/*
 * tests/unit/test_pit_divisor.c - Host tests for drivers/timer/pit_divisor.h.
 */
#include "drivers/timer/pit_divisor.h"
#include "unit_test.h"

static void test_common_rates(void)
{
    /* 1193182 / 100 = 11931.82, rounds up. */
    CHECK_EQ(pit_divisor_for_hz(100), 11932);
    /* 1193182 / 1000 = 1193.182, rounds down. */
    CHECK_EQ(pit_divisor_for_hz(1000), 1193);
    CHECK_EQ(pit_divisor_for_hz(PIT_INPUT_HZ), 1);
    /* Half the input clock rounds to exactly 2. */
    CHECK_EQ(pit_divisor_for_hz(PIT_INPUT_HZ / 2), 2);
}

static void test_out_of_range_rates(void)
{
    CHECK_EQ(pit_divisor_for_hz(0), 0);
    CHECK_EQ(pit_divisor_for_hz(PIT_INPUT_HZ + 1), 0);
    CHECK_EQ(pit_divisor_for_hz(UINT32_MAX), 0);
    /* 1193182 / 18 = 66287: no 16-bit divisor is that slow. */
    CHECK_EQ(pit_divisor_for_hz(18), 0);
    /* 1193182 / 19 = 62799.05: in range. */
    CHECK_EQ(pit_divisor_for_hz(19), 62799);
}

static void test_rounding_is_to_nearest(void)
{
    /* The divisor is input / hz rounded to nearest: no neighbouring divisor
     * d +- 1 is closer to it, i.e. has a smaller |input - d * hz|. */
    for (uint32_t hz = 19; hz <= 20000; hz++) {
        const uint32_t d = pit_divisor_for_hz(hz);
        CHECK_EQ(d >= PIT_DIVISOR_MIN && d <= PIT_DIVISOR_MAX, 1);
        const int64_t input = PIT_INPUT_HZ;
        const int64_t err = input - (int64_t)d * hz;
        const int64_t err_up = input - (int64_t)(d + 1) * hz;
        const int64_t err_down = input - (int64_t)(d - 1) * hz;
        const int64_t abs_err = err < 0 ? -err : err;
        const int64_t abs_up = err_up < 0 ? -err_up : err_up;
        const int64_t abs_down = err_down < 0 ? -err_down : err_down;
        /* Rounding the quotient to nearest minimises |input - d*hz|. */
        CHECK_EQ(abs_err <= abs_up, 1);
        if (d > 1) {
            CHECK_EQ(abs_err <= abs_down, 1);
        }
    }
}

static void test_tick_length(void)
{
    /* 11932 / 1193182 s = 10000150.857 ns. */
    CHECK_EQ(pit_tick_nanoseconds(11932), 10000151);
    /* 1 / 1193182 s = 838.095 ns. */
    CHECK_EQ(pit_tick_nanoseconds(1), 838);
    /* 65536 / 1193182 s = 54925401.154 ns. */
    CHECK_EQ(pit_tick_nanoseconds(65536), 54925401);
}

static void test_reload_value(void)
{
    CHECK_EQ(pit_reload_value(11932), 11932);
    CHECK_EQ(pit_reload_value(1), 1);
    CHECK_EQ(pit_reload_value(65535), 65535);
    /* The counter cannot hold 65536; it is written as 0. */
    CHECK_EQ(pit_reload_value(65536), 0);
}

int main(void)
{
    test_common_rates();
    test_out_of_range_rates();
    test_rounding_is_to_nearest();
    test_tick_length();
    test_reload_value();
    UNIT_TEST_MAIN_END("pit_divisor");
}
