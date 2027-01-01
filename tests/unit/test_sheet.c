/*
 * tests/unit/test_sheet.c - Host tests for lib/office/sheet.c.
 */
#include "lib/office/sheet.h"
#include "unit_test.h"

#include <stdlib.h>
#include <string.h>

static struct sheet s;

static bool reads(const char *file)
{
    return sheet_read(&s, file, strlen(file));
}

static void put(int row, int column, const char *text)
{
    CHECK_EQ(sheet_set(&s, row, column, text, strlen(text)), true);
}

static bool shows(int row, int column, const char *expected)
{
    char out[SHEET_TEXT];
    sheet_show(&s, row, column, out);
    if (strcmp(out, expected) != 0) {
        printf("  shows \"%s\", expected \"%s\"\n", out, expected);
    }
    return strcmp(out, expected) == 0;
}

/* Z1000 is out of the way of what the formulas name. */
static bool gives(const char *formula, const char *expected)
{
    put(SHEET_ROWS - 1, 25, formula);
    sheet_calculate(&s);
    const bool right = shows(SHEET_ROWS - 1, 25, expected);
    put(SHEET_ROWS - 1, 25, "");
    return right;
}

static void test_formulas(void)
{
    (void)reads("1,2.50,word\n3,,\"a, \"\"b\"\"\"\n");
    CHECK_EQ(s.rows, 2);
    CHECK_EQ(shows(0, 1, "2.50"), true); /* as typed */
    CHECK_EQ(shows(1, 2, "a, \"b\""), true);
    CHECK_EQ(gives("=0.1+0.2", "0.3"), true);
    CHECK_EQ(gives("= 2 + 3 * 4 ", "14"), true);
    CHECK_EQ(gives("=(2+3)*4", "20"), true);
    CHECK_EQ(gives("=2^10-1", "1023"), true);
    CHECK_EQ(gives("=2^-1", "0.5"), true);
    CHECK_EQ(gives("=9^0.5", "3"), true);
    CHECK_EQ(gives("=-2^2", "4"), true);
    CHECK_EQ(gives("=1-2-3", "-4"), true);
    CHECK_EQ(gives("=3--2", "5"), true);
    CHECK_EQ(gives("=200*10%", "20"), true);
    CHECK_EQ(gives("=a1+$B$1", "3.5"), true);
    CHECK_EQ(gives("=SUM(A1:C2)", "6.5"), true); /* words are left out */
    CHECK_EQ(gives("=SUM(B2:A1, 10, A1)", "17.5"), true);
    CHECK_EQ(gives("=average(A1:A2)", "2"), true);
    CHECK_EQ(gives("=MIN(A1:B2)&", "#ERROR!"), true);
    CHECK_EQ(gives("=MAX(A1:B2)-MIN(A1:B2)", "2"), true);
    CHECK_EQ(gives("=COUNT(A1:C9)", "3"), true);
    CHECK_EQ(gives("=ROUND(2/3,2)", "0.67"), true);
    CHECK_EQ(gives("=ABS(-3)+SQRT(16)", "7"), true);
    CHECK_EQ(gives("=IF(A1<A2,\"less\",\"more\")", "less"), true);
    CHECK_EQ(gives("=IF(A1>=A2,1)", "0"), true);
    CHECK_EQ(gives("=IF(C1=\"WORD\",C1,0)", "word"), true);
    CHECK_EQ(gives("=(1<>1)+(1<>2)+(2<=2)+(1>2)", "2"), true);
    CHECK_EQ(gives("=B2", "0"), true); /* empty */
    CHECK_EQ(gives("=1/B2", "#DIV/0!"), true);
    CHECK_EQ(gives("=AVERAGE(B2)", "#DIV/0!"), true);
    CHECK_EQ(gives("=SQRT(-1)", "#NUM!"), true);
    CHECK_EQ(gives("=C1+1", "#VALUE!"), true);
    CHECK_EQ(gives("=AA1", "#REF!"), true);
    CHECK_EQ(gives("=A1001", "#REF!"), true);
    CHECK_EQ(gives("=A0", "#REF!"), true);
    CHECK_EQ(gives("=NOTHING(1)", "#NAME?"), true);
    CHECK_EQ(gives("=nothing", "#NAME?"), true);
    CHECK_EQ(gives("=", "#ERROR!"), true);
    CHECK_EQ(gives("=1 2", "#ERROR!"), true);
    CHECK_EQ(gives("=\"open", "#ERROR!"), true);
    CHECK_EQ(gives("=ROUND(1,2,3)", "#ERROR!"), true);
    CHECK_EQ(gives("=SUM(A1:)", "#ERROR!"), true);
    CHECK_EQ(gives("=((((((((((((((((1))))))))))))))))", "#ERROR!"), true); /* too deep */
    CHECK_EQ(gives("=Z1000", "#LOOP!"), true);
}

static void test_order(void)
{
    (void)reads("");
    CHECK_EQ(s.rows, 0);
    /* Each cell names the one below: the longest chain there is. */
    for (int row = 0; row < SHEET_ROWS - 1; row++) {
        char text[24];
        snprintf(text, sizeof text, "=A%d+1", row + 2);
        put(row, 0, text);
    }
    put(SHEET_ROWS - 1, 0, "1");
    sheet_calculate(&s);
    CHECK_EQ(shows(0, 0, "1000"), true);
    put(SHEET_ROWS - 1, 0, "=A1"); /* now it is a ring */
    sheet_calculate(&s);
    CHECK_EQ(shows(0, 0, "#LOOP!"), true);
    CHECK_EQ(shows(500, 0, "#LOOP!"), true);
    (void)reads("=B1,=SUM(A2:A3),\n4\n=A2*2\n");
    CHECK_EQ(shows(0, 0, "12"), true);
}

static void test_shift(void)
{
    char out[SHEET_TEXT], long_text[SHEET_TEXT];
    CHECK_EQ(sheet_shift("=A1+$B$2+C$3+$D4", 2, 1, out), true);
    CHECK_EQ(strcmp(out, "=B3+$B$2+D$3+$D6"), 0);
    CHECK_EQ(sheet_shift("=SUM(A1:A9)&\"A1\"", 1, 0, out), true);
    CHECK_EQ(strcmp(out, "=SUM(A2:A10)&\"A1\""), 0);
    CHECK_EQ(sheet_shift("=A1*2", -1, 0, out), true);
    CHECK_EQ(strcmp(out, "=#REF!*2"), 0);
    CHECK_EQ(gives(out, "#REF!"), true);
    CHECK_EQ(sheet_shift("A1", 5, 5, out), true);
    CHECK_EQ(strcmp(out, "A1"), 0);
    memset(long_text, '1', sizeof long_text);
    memcpy(long_text, "=A9+", 4);
    long_text[SHEET_TEXT - 1] = '\0';
    CHECK_EQ(sheet_shift(long_text, 0, 0, out), true);
    CHECK_EQ(sheet_shift(long_text, 1, 0, out), false); /* A10 is one longer */
}

static void test_file(void)
{
    static const char file[] = "a,,\"1,5\"\n\n\" x\",\"=IF(A1=\"\"a\"\",1,2)\"\n";
    char out[sizeof file];
    CHECK_EQ(sheet_read(&s, file, sizeof file - 1), true);
    CHECK_EQ(shows(2, 1, "1"), true);
    CHECK_EQ(sheet_write(&s, out, sizeof out), sizeof file - 1);
    CHECK_EQ(memcmp(out, file, sizeof file - 1), 0);
    CHECK_EQ(sheet_write(&s, NULL, 0), sizeof file - 1);
    CHECK_EQ(reads("1,2\r\n3"), true); /* no end of the last line */
    CHECK_EQ(shows(0, 1, "2"), true);
    CHECK_EQ(shows(1, 0, "3"), true);
    CHECK_EQ(reads(",,,,,,,,,,,,,,,,,,,,,,,,,,x"), false);
    CHECK_EQ(s.rows, 0);
    CHECK_EQ(reads("\"a\nb\""), false);
    CHECK_EQ(reads("\"a"), false);
    char text[SHEET_TEXT];
    memset(text, 'x', sizeof text);
    CHECK_EQ(sheet_read(&s, text, SHEET_TEXT), false);
    CHECK_EQ(sheet_read(&s, text, SHEET_TEXT - 1), true);
    CHECK_EQ(sheet_set(&s, 0, 0, text, SHEET_TEXT), false);
}

/* Any bytes: no crash, and what was read is written and read the same. */
static void test_noise(void)
{
    static const char from[] = "=A1B2:(),\"$+-*/^%<>.9 \nSUMIF#R";
    static char data[400], first[4000], second[4000];
    srand(1);
    for (int round = 0; round < 20000; round++) {
        const size_t size = (size_t)rand() % sizeof data;
        for (size_t i = 0; i < size; i++) {
            data[i] = from[(size_t)rand() % (sizeof from - 1)];
        }
        if (!sheet_read(&s, data, size)) {
            continue;
        }
        const size_t length = sheet_write(&s, first, sizeof first);
        CHECK_EQ(length <= sizeof first, true);
        CHECK_EQ(sheet_read(&s, first, length), true);
        CHECK_EQ(sheet_write(&s, second, sizeof second), length);
        CHECK_EQ(memcmp(first, second, length), 0);
    }
}

static bool charts(const char *formula, enum sheet_chart kind)
{
    struct sheet_range r = {0, 0, 0, 0};
    put(9, 9, formula);
    sheet_calculate(&s);
    return sheet_chart(&s, 9, 9, &r) == kind &&
           (kind == SHEET_NO_CHART || (r.top == 0 && r.left == 0 && r.bottom == 4 && r.right == 1));
}

static void test_chart(void)
{
    (void)reads("a,1\nb,=1/0\n");
    CHECK_EQ(charts("=CHART(A1:B5)", SHEET_COLUMN_CHART), true);
    CHECK_EQ(shows(9, 9, "Column chart"), true);
    CHECK_EQ(charts("=linechart($B$5:A1)", SHEET_LINE_CHART), true);
    CHECK_EQ(charts("=PIECHART(A1:B5)", SHEET_PIE_CHART), true);
    CHECK_EQ(charts("=CHART(A1)", SHEET_NO_CHART), true);
    CHECK_EQ(charts("=CHART(A1:B5,A1:B5)", SHEET_NO_CHART), true);
    CHECK_EQ(charts("=CHART(A1:AA5)", SHEET_NO_CHART), true);
    CHECK_EQ(charts("=CHART(A1:J10)", SHEET_NO_CHART), true); /* itself in it */
    CHECK_EQ(shows(9, 9, "#LOOP!"), true);
    CHECK_EQ(charts("CHART(A1:B5)", SHEET_NO_CHART), true);
}

int main(void)
{
    test_chart();
    test_formulas();
    test_order();
    test_shift();
    test_file();
    test_noise();
    UNIT_TEST_MAIN_END("sheet");
}
