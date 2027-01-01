/*
 * tests/unit/test_chart.c - Host tests for lib/office/chart.c.
 */
#include "lib/office/chart.h"
#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

static struct sheet s;

static struct chart reads(const char *file, int bottom, int right)
{
    const struct sheet_range all = {0, 0, bottom, right};
    CHECK_EQ(sheet_read(&s, file, strlen(file)), true);
    return chart_read(&s, &all);
}

static bool is(struct decimal d, const char *text)
{
    char out[DECIMAL_TEXT_SIZE];
    decimal_format(d, out);
    if (strcmp(out, text) != 0) {
        printf("  %s, expected %s\n", out, text);
    }
    return strcmp(out, text) == 0;
}

static void check_scale(const char *file, bool zero, const char *low, const char *step,
                        const char *high)
{
    const struct chart c = reads(file, 9, 0);
    const struct chart_scale scale = chart_scale(&s, &c, zero);
    CHECK_EQ(is(scale.low, low) && is(scale.step, step) && is(scale.high, high), true);
    CHECK_EQ(chart_place(&scale, scale.low, 100), 0);
    CHECK_EQ(chart_place(&scale, scale.high, 100), 100);
}

int main(void)
{
    struct chart c = reads("Month,Sales,Costs\nMay,3,2\nJune,,x\n", 9, 2);
    CHECK_EQ(c.named && c.labeled, true);
    CHECK_EQ(c.numbers.top, 1);
    CHECK_EQ(c.numbers.left, 1);
    CHECK_EQ(c.numbers.bottom, 2); /* not the empty rows after them */
    CHECK_EQ(c.count, 2);
    c = reads(",Sales\n2025,3\n2026,4\n", 2, 1); /* years are names if the corner is empty */
    CHECK_EQ(c.named && c.labeled, true);
    c = reads("1,2\n3,4\n", 1, 1);
    CHECK_EQ(c.named || c.labeled, false);
    CHECK_EQ(c.count, 4);
    c = reads("Sales\n3\n4\n", 2, 0);
    CHECK_EQ(c.named, true);
    CHECK_EQ(c.numbers.top, 1);
    c = reads("1,2,3,4,5,6,7,8\n", 0, 7);
    CHECK_EQ(c.left_out, 2);
    CHECK_EQ(c.count, 6);
    CHECK_EQ(reads("", 9, 9).count, 0);
    CHECK_EQ(reads("a,b\nc,d\n", 1, 1).count, 0);

    check_scale("3\n17\n", true, "0", "5", "20");
    check_scale("1003\n1017\n", false, "1000", "5", "1020");
    check_scale("-3\n8\n", true, "-5", "5", "10");
    check_scale("0.1\n0.3\n", true, "0", "0.1", "0.3");
    check_scale("7\n7\n", false, "0", "2", "8");
    check_scale("-7\n", false, "-8", "2", "0");
    check_scale("0\n", true, "0", "0.5", "1");
    CHECK_EQ(chart_part(decimal_from(1), decimal_from(3), 360), 120);
    CHECK_EQ(chart_part(decimal_from(1), decimal_from(0), 360), 0);

    /* Every number is between the ends, from very small to very large ones. */
    srand(1);
    for (int round = 0; round < 20000; round++) {
        char file[100];
        size_t n = 0;
        for (int i = 0; i < 3; i++) {
            n += (size_t)snprintf(file + n, sizeof file - n, "%de%d\n", rand() % 2000001 - 1000000,
                                  rand() % (round % 2 == 0 ? 3 : 250) * (rand() % 2 == 0 ? 1 : -1));
        }
        c = reads(file, 2, 0);
        const struct chart_scale scale = chart_scale(&s, &c, rand() % 2 == 0);
        CHECK_EQ(scale.steps >= 1 && scale.steps <= 8, true);
        for (int i = 0; i < 3; i++) {
            const struct decimal v = s.cells[i][0].value.number;
            CHECK_EQ(decimal_compare(v, scale.low) >= 0 && decimal_compare(v, scale.high) <= 0,
                     true);
            const int at = chart_place(&scale, v, 200);
            CHECK_EQ(at >= 0 && at <= 200, true);
        }
    }
    UNIT_TEST_MAIN_END("chart");
}
