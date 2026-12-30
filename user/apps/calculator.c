/*
 * user/apps/calculator.c - The calculator: numbers with 15 digits, one step after
 * the other as on a pocket calculator (2 + 3 * 4 is 20).
 *
 *   calculator [keys]   with keys, as 1.5*3= , it prints what they lead to
 */
#include "app.h"
#include "lib/number/decimal.h"
#include "lib/text/key_codes.h"

#define COLUMNS 4
#define ROWS    6

static struct decimal left, shown; /* the number before the operator; the one seen */
static char operator_waiting;      /* 0: none */
static char typed[24];             /* the number being typed; empty: `shown` is seen */
static struct decimal repeated;    /* what = does once more */
static char repeated_operator;
static char history[80];

static struct decimal combine(struct decimal a, char operator_used, struct decimal b)
{
    return operator_used == '+'   ? decimal_add(a, b)
           : operator_used == '-' ? decimal_subtract(a, b)
           : operator_used == '*' ? decimal_multiply(a, b)
                                  : decimal_divide(a, b);
}

/* What was typed becomes the number seen. */
static void take_typed(void)
{
    if (typed[0] != '\0') {
        (void)decimal_parse(typed, &shown);
        typed[0] = '\0';
    }
}

static void write_history(struct decimal a, char operator_used, const struct decimal *b)
{
    char number[DECIMAL_TEXT_SIZE];
    const char *end = history + sizeof history;
    const char sign[] = {' ', operator_used, ' ', '\0'};
    decimal_format(a, number);
    char *at = app_add(history, end, number);
    at = app_add(at, end, sign);
    if (b != NULL) {
        decimal_format(*b, number);
        at = app_add(at, end, number);
        app_add(at, end, " =");
    }
}

static void clear(void)
{
    left = shown = decimal_from(0);
    operator_waiting = repeated_operator = 0;
    typed[0] = history[0] = '\0';
}

/* A key: a digit, a point, an operator, or c clear, e clear this number, n change
 * its sign, % r (root) q (square) i (1/x), '\b', '='. */
static void press(char c)
{
    const size_t length = strlen(typed);
    const int was_typing = length > 0;
    if ((c >= '0' && c <= '9') || c == '.') {
        if (shown.wrong && !was_typing) {
            clear();
        }
        if (length + 1 > 17 || (c == '.' && strchr(typed, '.') != NULL)) {
            return;
        }
        if (operator_waiting == 0 && !was_typing) {
            history[0] = '\0';
        }
        const int alone = strcmp(typed, "0") == 0 && c != '.'; /* no 0 in front */
        size_t at = alone ? 0 : length;
        if (c == '.' && length == 0) {
            typed[at++] = '0';
        }
        typed[at++] = c;
        typed[at] = '\0';
        return;
    }
    if (c == '\b') {
        if (was_typing) {
            typed[length - 1] = '\0';
            if (length == 1 || strcmp(typed, "-") == 0) {
                typed[0] = '\0';
                shown = decimal_from(0);
            }
        }
        return;
    }
    if (c == 'c') {
        clear();
        return;
    }
    if (c == 'e') {
        typed[0] = '\0';
        shown = decimal_from(0);
        return;
    }
    if (c == 'n' && was_typing) { /* still being typed */
        const int negative = typed[0] == '-';
        if (negative) {
            for (size_t i = 0; i < length; i++) {
                typed[i] = typed[i + 1];
            }
        } else {
            for (size_t i = length + 1; i > 0; i--) {
                typed[i] = typed[i - 1];
            }
            typed[0] = '-';
        }
        return;
    }
    static int new_number; /* `shown` was made since the operator */
    take_typed();
    new_number = new_number || was_typing;
    switch (c) {
    case 'n':
        shown = decimal_subtract(decimal_from(0), shown);
        new_number = 1;
        return;
    case 'r':
        shown = decimal_root(shown);
        new_number = 1;
        return;
    case 'q':
        shown = decimal_multiply(shown, shown);
        new_number = 1;
        return;
    case 'i':
        shown = decimal_divide(decimal_from(1), shown);
        new_number = 1;
        return;
    case '%': /* 50 + 10 % is 50 + 5; 50 * 10 % is 50 * 0.1 */
        shown = decimal_divide(shown, decimal_from(100));
        if (operator_waiting == '+' || operator_waiting == '-') {
            shown = decimal_multiply(shown, left);
        }
        new_number = 1;
        return;
    case '=':
        if (operator_waiting != 0) {
            repeated = shown;
            repeated_operator = operator_waiting;
        } else {
            left = shown;
        }
        if (repeated_operator != 0) {
            write_history(left, repeated_operator, &repeated);
            shown = combine(left, repeated_operator, repeated);
        }
        operator_waiting = 0;
        new_number = 0;
        return;
    default: /* an operator; pressed after another, it takes its place */
        if (operator_waiting != 0 && new_number) {
            shown = combine(left, operator_waiting, shown);
        }
        left = shown;
        operator_waiting = c;
        repeated_operator = 0;
        write_history(left, c, NULL);
        new_number = 0;
        return;
    }
}

static void page(struct app *a)
{
    static const struct {
        const char *label;
        char key;
    } keys[ROWS * COLUMNS] = {
        {"%", '%'},    {"CE", 'e'}, {"C", 'c'},   {"Back", '\b'}, {"1/x", 'i'}, {"x^2", 'q'},
        {"Root", 'r'}, {"/", '/'},  {"7", '7'},   {"8", '8'},     {"9", '9'},   {"*", '*'},
        {"4", '4'},    {"5", '5'},  {"6", '6'},   {"-", '-'},     {"1", '1'},   {"2", '2'},
        {"3", '3'},    {"+", '+'},  {"+/-", 'n'}, {"0", '0'},     {".", '.'},   {"=", '='},
    };
    const int key = a->key;
    if ((key >= '0' && key <= '9') || (key > 0 && key < 127 && strchr("+-*/%.=\b", key) != NULL)) {
        press((char)key);
    } else if (key == '\n' || key == '\r') {
        press('=');
    } else if (key == ',') {
        press('.');
    } else if (key == 27) {
        press('c');
    } else if (key == KEY_CODE_DELETE) {
        press('e');
    }
    if (key == APP_KEY_PASTE) {
        const char *copied;
        const size_t size = app_copied(a, &copied);
        press('e'); /* a number takes the place of the one seen */
        for (size_t i = 0; i < size && i < 24; i++) {
            if ((copied[i] >= '0' && copied[i] <= '9') || copied[i] == '.') {
                press(copied[i]);
            }
        }
        if (size > 0 && copied[0] == '-') {
            press('n');
        }
    }
    const int top = 116, gap = 4;
    const int w = (a->width - 16 - gap * (COLUMNS - 1)) / COLUMNS;
    const int h = (a->height - top - 8 - gap * (ROWS - 1)) / ROWS;
    for (int i = 0; i < ROWS * COLUMNS; i++) {
        const struct rectangle r = {8 + i % COLUMNS * (w + gap), top + i / COLUMNS * (h + gap), w,
                                    h};
        if (app_button(a, r, keys[i].label, keys[i].key == '=' ? APP_ACCENT : APP_BUTTON)) {
            press(keys[i].key);
        }
    }
    char text[DECIMAL_TEXT_SIZE];
    decimal_format(shown, text);
    const char *seen = typed[0] != '\0' ? typed : text;
    if (key == APP_KEY_COPY) {
        (void)app_copy(a, seen, strlen(seen));
    }
    static const struct text_style huge = {&font_ui, 40 * 64};
    const struct text_style style =
        canvas_text_width(huge, seen) > a->width - 40 ? app_large : huge;
    app_text(a, app_plain, a->width - 20 - canvas_text_width(app_plain, history), 16, a->width,
             history, a->colors->dim);
    app_text(a, style, a->width - 20 - canvas_text_width(style, seen), 44, a->width, seen,
             a->colors->text);
}

int main(int argc, char **argv)
{
    clear();
    if (argc > 1) {
        char text[DECIMAL_TEXT_SIZE];
        for (const char *c = argv[1]; *c != '\0'; c++) {
            if (strchr("0123456789.+-*/%=cenrqi", *c) == NULL) {
                print("calculator: the keys are 0-9 . + - * / % = and c e n r q i\n");
                return 2;
            }
            press(*c);
        }
        take_typed();
        decimal_format(shown, text);
        print(text);
        print("\n");
        return 0;
    }
    return app_run("Calculator", page);
}
