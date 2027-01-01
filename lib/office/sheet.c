/*
 * lib/office/sheet.c - See lib/office/sheet.h.
 */
#include "lib/office/sheet.h"

#define NESTED_MAX 12 /* brackets in brackets: a program's stack is 64 KiB */

/* A cell's `state` in sheet_calculate(). */
enum { NEW, WAITING, DONE };

struct parser {
    struct sheet *sheet;
    const char *at;
    int nested;
    int needs; /* a cell that has to be worked out first; -1: none */
    bool bad;  /* it is no formula */
};

static struct sheet_value expression(struct parser *p);

static struct sheet_value number_value(struct decimal number)
{
    return (struct sheet_value){.kind = SHEET_NUMBER, .number = number};
}

static struct sheet_value error_value(const char *name)
{
    return (struct sheet_value){.kind = SHEET_ERROR, .text = name};
}

static struct sheet_value bad(struct parser *p)
{
    p->bad = true;
    return error_value("#ERROR!");
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool is_letter(char c)
{
    return upper(c) >= 'A' && upper(c) <= 'Z';
}

static void skip_spaces(struct parser *p)
{
    while (*p->at == ' ') {
        p->at++;
    }
}

/* Whether `c` comes next, which is taken then. */
static bool take(struct parser *p, char c)
{
    skip_spaces(p);
    if (*p->at != c) {
        return false;
    }
    p->at++;
    return true;
}

/* A cell's name at `text`, and how long it is; 0: there is none. The row and
 * column may be outside of the sheet. */
struct reference {
    int row, column;
    bool fixed_row, fixed_column;
};

static size_t read_reference(const char *text, struct reference *r)
{
    const char *at = text;
    r->fixed_column = *at == '$';
    at += r->fixed_column;
    if (!is_letter(*at)) {
        return 0;
    }
    r->column = 0;
    for (; is_letter(*at); at++) {
        r->column = r->column > SHEET_COLUMNS ? r->column : r->column * 26 + upper(*at) - 'A' + 1;
    }
    r->column--;
    r->fixed_row = *at == '$';
    at += r->fixed_row;
    if (!is_digit(*at)) {
        return 0;
    }
    r->row = 0;
    for (; is_digit(*at); at++) {
        r->row = r->row > SHEET_ROWS ? r->row : r->row * 10 + *at - '0';
    }
    r->row--;
    return is_letter(*at) || *at == '(' || *at == '$' ? 0 : (size_t)(at - text);
}

static bool in_sheet(const struct reference *r)
{
    return r->row >= 0 && r->row < SHEET_ROWS && r->column >= 0 && r->column < SHEET_COLUMNS;
}

/* A text that is no formula. */
static struct sheet_value plain_value(const char *text)
{
    struct decimal number;
    size_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    if (length == 0) {
        return (struct sheet_value){.kind = SHEET_EMPTY, .text = ""};
    }
    return decimal_parse(text, &number) == length && !number.wrong
               ? number_value(number)
               : (struct sheet_value){.kind = SHEET_WORDS, .text = text, .length = length};
}

static struct sheet_value cell_value(struct parser *p, int row, int column)
{
    struct sheet_cell *cell = &p->sheet->cells[row][column];
    if (cell->state != DONE && cell->text[0] != '=') {
        cell->value = plain_value(cell->text);
        cell->state = DONE;
    }
    if (cell->state != DONE && p->needs < 0) {
        p->needs = row * SHEET_COLUMNS + column;
    }
    return cell->value;
}

/* What SUM and its like gather. */
struct gathered {
    struct decimal sum, least, most;
    int count;
    struct sheet_value error; /* the first one; else it is SHEET_EMPTY */
};

static void gather(struct gathered *g, struct sheet_value v)
{
    if (v.kind == SHEET_ERROR && g->error.kind != SHEET_ERROR) {
        g->error = v;
    }
    if (v.kind != SHEET_NUMBER) {
        return; /* words and empty cells do not count */
    }
    g->least = g->count == 0 || decimal_compare(v.number, g->least) < 0 ? v.number : g->least;
    g->most = g->count == 0 || decimal_compare(v.number, g->most) > 0 ? v.number : g->most;
    g->sum = decimal_add(g->sum, v.number);
    g->count++;
}

/* The range at `text`, in order; how long it is, 0: there is none. */
static size_t read_range(const char *text, struct sheet_range *r, bool *inside)
{
    struct reference from, to;
    const size_t first = read_reference(text, &from);
    const size_t second =
        first == 0 || text[first] != ':' ? 0 : read_reference(text + first + 1, &to);
    if (second == 0) {
        return 0;
    }
    *inside = in_sheet(&from) && in_sheet(&to);
    *r = (struct sheet_range){
        from.row < to.row ? from.row : to.row, from.column < to.column ? from.column : to.column,
        from.row < to.row ? to.row : from.row, from.column < to.column ? to.column : from.column};
    return first + 1 + second;
}

/* The next value of a function: a range, or any expression. */
static void gather_next(struct parser *p, struct gathered *g)
{
    struct reference from;
    struct sheet_range r;
    bool inside;
    skip_spaces(p);
    const size_t first = read_reference(p->at, &from);
    if (first == 0 || p->at[first] != ':') {
        gather(g, expression(p));
        return;
    }
    const size_t length = read_range(p->at, &r, &inside);
    if (length == 0) {
        (void)bad(p);
        return;
    }
    p->at += length;
    if (!inside) {
        gather(g, error_value("#REF!"));
        return;
    }
    for (int row = r.top; row <= r.bottom && row < p->sheet->rows; row++) {
        for (int column = r.left; column <= r.right; column++) {
            gather(g, cell_value(p, row, column));
        }
    }
}

static struct sheet_value checked(struct decimal number)
{
    return number.wrong ? error_value("#NUM!") : number_value(number);
}

/* An empty cell is 0. Words are an error. */
static struct sheet_value as_number(struct sheet_value v)
{
    return v.kind == SHEET_EMPTY   ? number_value(decimal_from(0))
           : v.kind == SHEET_WORDS ? error_value("#VALUE!")
                                   : v;
}

static struct sheet_value divide(struct decimal a, struct decimal b)
{
    return b.digits == 0 ? error_value("#DIV/0!") : checked(decimal_divide(a, b));
}

/* A whole number up to `most`, either sign; false if it is none. */
static bool whole(struct decimal d, int most, int *out)
{
    int64_t value = d.digits;
    if (d.power < 0 || d.power > 6) {
        return false;
    }
    for (int i = 0; i < d.power; i++) {
        value *= 10;
        if (value > most || value < -most) {
            return false;
        }
    }
    *out = (int)value;
    return value <= most && value >= -most;
}

static struct sheet_value power(struct decimal base, struct decimal exponent)
{
    int times;
    if (decimal_compare(exponent, (struct decimal){.digits = 5, .power = -1}) == 0) {
        return checked(decimal_root(base));
    }
    if (!whole(exponent, 10000, &times)) {
        return error_value("#NUM!"); /* shortcut: no logarithms, until someone needs 2^0.3 */
    }
    if (times < 0 && base.digits == 0) {
        return error_value("#DIV/0!");
    }
    struct decimal result = decimal_from(1);
    for (int left = times < 0 ? -times : times; left > 0; left /= 2) {
        result = left % 2 != 0 ? decimal_multiply(result, base) : result;
        base = left > 1 ? decimal_multiply(base, base) : base;
    }
    return checked(times < 0 ? decimal_divide(decimal_from(1), result) : result);
}

/* The function whose name of `length` letters is at `name`, after its '('. */
static struct sheet_value call(struct parser *p, const char *name, size_t length)
{
    static const struct {
        const char *name;
        int least, most; /* values; 0: any number of them, and ranges */
    } functions[] = {{"SUM", 0, 0},   {"AVERAGE", 0, 0}, {"MIN", 0, 0},       {"MAX", 0, 0},
                     {"COUNT", 0, 0}, {"ROUND", 1, 2},   {"ABS", 1, 1},       {"SQRT", 1, 1},
                     {"IF", 2, 3},    {"CHART", 0, 0},   {"LINECHART", 0, 0}, {"PIECHART", 0, 0}};
    enum { SUM, AVERAGE, MIN, MAX, COUNT, ROUND, ABS, SQRT, IF, CHART, LINECHART, PIECHART, NONE };
    struct gathered g = {.sum = decimal_from(0), .error = {.kind = SHEET_EMPTY}};
    struct sheet_value values[3] = {{.kind = SHEET_EMPTY, .text = ""},
                                    {.kind = SHEET_EMPTY, .text = ""},
                                    {.kind = SHEET_EMPTY, .text = ""}};
    int which = 0, count = 0;
    for (; which < NONE; which++) {
        size_t i = 0;
        while (i < length && functions[which].name[i] == upper(name[i])) {
            i++;
        }
        if (i == length && functions[which].name[i] == '\0') {
            break;
        }
    }
    if (which == NONE) {
        p->bad = true;
        return error_value("#NAME?");
    }
    do {
        if (functions[which].most == 0) {
            gather_next(p, &g);
        } else if (count == functions[which].most) {
            return bad(p);
        } else {
            values[count] = expression(p);
        }
        count++;
    } while (!p->bad && take(p, ','));
    if (p->bad || !take(p, ')') || count < functions[which].least) {
        return bad(p);
    }
    if (which >= CHART) { /* what is wrong in its cells is only left out */
        const char *shown = which == CHART       ? "Column chart"
                            : which == LINECHART ? "Line chart"
                                                 : "Pie chart";
        return count != 1 ? bad(p) : plain_value(shown);
    }
    if (which < ROUND) {
        return which == COUNT                ? number_value(decimal_from(g.count))
               : g.error.kind == SHEET_ERROR ? g.error
               : which == SUM                ? checked(g.sum)
               : which == AVERAGE            ? divide(g.sum, decimal_from(g.count))
               : g.count == 0                ? number_value(decimal_from(0))
                                             : number_value(which == MIN ? g.least : g.most);
    }
    const struct sheet_value first = as_number(values[0]), second = as_number(values[1]);
    if (first.kind == SHEET_ERROR) {
        return first;
    }
    int places = 0;
    switch (which) {
    case IF:
        return first.number.digits != 0 ? values[1]
               : count == 3             ? values[2]
                                        : number_value(decimal_from(0));
    case ABS:
        return first.number.digits < 0
                   ? number_value(decimal_subtract(decimal_from(0), first.number))
                   : first;
    case SQRT:
        return checked(decimal_root(first.number));
    default:
        if (second.kind == SHEET_ERROR) {
            return second;
        }
        return whole(second.number, 300, &places) ? checked(decimal_round(first.number, places))
                                                  : error_value("#NUM!");
    }
}

static struct sheet_value primary(struct parser *p)
{
    struct reference r;
    struct decimal number;
    if (take(p, '(')) {
        const struct sheet_value v = expression(p);
        return take(p, ')') ? v : bad(p);
    }
    if (take(p, '"')) {
        const char *start = p->at;
        while (*p->at != '\0' && *p->at != '"') {
            p->at++;
        }
        const size_t length = (size_t)(p->at - start);
        return take(p, '"')
                   ? (struct sheet_value){.kind = SHEET_WORDS, .text = start, .length = length}
                   : bad(p);
    }
    const size_t named = read_reference(p->at, &r);
    if (named != 0) {
        p->at += named;
        return in_sheet(&r) ? cell_value(p, r.row, r.column) : error_value("#REF!");
    }
    if (is_letter(*p->at)) {
        const char *name = p->at;
        while (is_letter(*p->at)) {
            p->at++;
        }
        const size_t length = (size_t)(p->at - name);
        if (take(p, '(')) {
            return call(p, name, length);
        }
        p->bad = true;
        return error_value("#NAME?");
    }
    if (p->at[0] == '#' && p->at[1] == 'R') { /* sheet_shift() left the sheet */
        p->at += sizeof "#REF!" - 1;
        return error_value("#REF!");
    }
    const size_t length = is_digit(*p->at) || *p->at == '.' ? decimal_parse(p->at, &number) : 0;
    p->at += length;
    return length == 0 ? bad(p) : checked(number);
}

/* a op b, for numbers; the first error of the two otherwise. */
static struct sheet_value combine(struct sheet_value a, char op, struct sheet_value b)
{
    a = as_number(a);
    b = as_number(b);
    if (a.kind == SHEET_ERROR || b.kind == SHEET_ERROR) {
        return a.kind == SHEET_ERROR ? a : b;
    }
    return op == '+'   ? checked(decimal_add(a.number, b.number))
           : op == '-' ? checked(decimal_subtract(a.number, b.number))
           : op == '*' ? checked(decimal_multiply(a.number, b.number))
           : op == '/' ? divide(a.number, b.number)
                       : power(a.number, b.number);
}

/* With its % and ^ after it; ^ goes from the left, as in other spreadsheets. */
static struct sheet_value raised(struct parser *p)
{
    int minus = 0;
    while (*p->at == ' ' || *p->at == '-' || *p->at == '+') {
        minus ^= *p->at++ == '-';
    }
    struct sheet_value v = primary(p);
    /* The sign is the number's: -2^2 is 4, as there. */
    v = minus ? combine(number_value(decimal_from(0)), '-', v) : v;
    while (!p->bad) {
        if (take(p, '%')) {
            v = combine(v, '/', number_value(decimal_from(100)));
        } else if (take(p, '^')) {
            int negative = 0;
            while (*p->at == ' ' || *p->at == '-' || *p->at == '+') {
                negative ^= *p->at++ == '-';
            }
            const struct sheet_value by = primary(p);
            v = combine(v, '^', negative ? combine(number_value(decimal_from(0)), '-', by) : by);
        } else {
            break;
        }
    }
    return v;
}

static struct sheet_value product(struct parser *p)
{
    struct sheet_value v = raised(p);
    for (;;) {
        const char op = take(p, '*') ? '*' : take(p, '/') ? '/' : '\0';
        if (op == '\0' || p->bad) {
            return v;
        }
        v = combine(v, op, raised(p));
    }
}

static struct sheet_value total(struct parser *p)
{
    struct sheet_value v = product(p);
    for (;;) {
        const char op = take(p, '+') ? '+' : take(p, '-') ? '-' : '\0';
        if (op == '\0' || p->bad) {
            return v;
        }
        v = combine(v, op, product(p));
    }
}

/* -1, 0 or 1. Words come after numbers; capital letters are as small ones. */
static int compare(struct sheet_value a, struct sheet_value b)
{
    const bool words = a.kind == SHEET_WORDS || b.kind == SHEET_WORDS;
    if (!words) {
        return decimal_compare(as_number(a).number, as_number(b).number);
    }
    if (a.kind == SHEET_NUMBER || b.kind == SHEET_NUMBER) {
        return a.kind == SHEET_NUMBER ? -1 : 1;
    }
    for (size_t i = 0;; i++) {
        const int left = i < a.length ? (unsigned char)upper(a.text[i]) : -1;
        const int right = i < b.length ? (unsigned char)upper(b.text[i]) : -1;
        if (left != right || left < 0) {
            return left < right ? -1 : left > right;
        }
    }
}

static struct sheet_value expression(struct parser *p)
{
    if (++p->nested > NESTED_MAX) {
        return bad(p);
    }
    struct sheet_value v = total(p);
    for (;;) {
        bool less = take(p, '<');
        const bool more = take(p, '>'); /* after '<' it is "<>" */
        const bool equal = !(less && more) && take(p, '=');
        if ((!less && !more && !equal) || p->bad) {
            break;
        }
        const struct sheet_value other = total(p);
        if (v.kind == SHEET_ERROR || other.kind == SHEET_ERROR) {
            v = v.kind == SHEET_ERROR ? v : other;
            continue;
        }
        const int order = compare(v, other);
        v = number_value(
            decimal_from((less && order < 0) || (more && order > 0) || (equal && order == 0)));
    }
    p->nested--;
    return v;
}

/* Work out one cell. -1, or another one that has to be done first. */
static int calculate(struct sheet *s, struct sheet_cell *cell)
{
    struct parser p = {.sheet = s, .at = cell->text + 1, .needs = -1};
    struct sheet_value v = expression(&p);
    skip_spaces(&p);
    if (!p.bad && *p.at != '\0') {
        v = bad(&p);
    }
    if (p.needs >= 0 && !p.bad) {
        return p.needs;
    }
    /* A formula that only names an empty cell shows 0, as others do. */
    cell->value = p.bad && v.kind != SHEET_ERROR ? error_value("#ERROR!")
                  : v.kind == SHEET_EMPTY        ? number_value(decimal_from(0))
                                                 : v;
    cell->state = DONE;
    return -1;
}

void sheet_calculate(struct sheet *s)
{
    for (int row = 0; row < s->rows; row++) {
        for (int column = 0; column < SHEET_COLUMNS; column++) {
            s->cells[row][column].state = NEW;
        }
    }
    /* A cell waits for the ones it names on a stack of its own, not on the
     * program's: a chain of them can be as long as the sheet. */
    for (int first = 0; first < s->rows * SHEET_COLUMNS; first++) {
        int count = 0;
        s->waiting[count++] = (uint16_t)first;
        while (count > 0) {
            struct sheet_cell *cell = &s->cells[0][0] + s->waiting[count - 1];
            if (cell->state == DONE || cell->text[0] != '=') {
                if (cell->state != DONE) {
                    cell->value = plain_value(cell->text);
                    cell->state = DONE;
                }
                count--;
                continue;
            }
            cell->state = WAITING;
            const int needs = calculate(s, cell);
            if (needs < 0) {
                count--;
            } else if (s->cells[needs / SHEET_COLUMNS][needs % SHEET_COLUMNS].state == WAITING) {
                cell->value = error_value("#LOOP!"); /* which waits for this one */
                cell->state = DONE;
                count--;
            } else {
                s->waiting[count++] = (uint16_t)needs;
            }
        }
    }
}

bool sheet_set(struct sheet *s, int row, int column, const char *text, size_t length)
{
    struct sheet_cell *cell = &s->cells[row][column];
    if (length >= SHEET_TEXT) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        cell->text[i] = (unsigned char)text[i] < ' ' ? ' ' : text[i];
    }
    cell->text[length] = '\0';
    cell->state = NEW;
    cell->value = (struct sheet_value){.kind = SHEET_EMPTY, .text = ""};
    s->rows = length > 0 && row >= s->rows ? row + 1 : s->rows;
    for (; s->rows > 0; s->rows--) {
        for (int i = 0; i < SHEET_COLUMNS; i++) {
            if (s->cells[s->rows - 1][i].text[0] != '\0') {
                return true;
            }
        }
    }
    return true;
}

void sheet_show(const struct sheet *s, int row, int column, char out[SHEET_TEXT])
{
    const struct sheet_cell *cell = &s->cells[row][column];
    const struct sheet_value *v = &cell->value;
    const char *text = cell->text;
    size_t length = SHEET_TEXT - 1;
    if (text[0] == '=') {
        if (v->kind == SHEET_NUMBER) {
            decimal_format(v->number, out);
            return;
        }
        text = v->text == NULL ? "" : v->text;
        length = v->kind == SHEET_WORDS ? v->length : length;
    }
    size_t i = 0;
    for (; i < length && text[i] != '\0'; i++) {
        out[i] = text[i];
    }
    out[i] = '\0';
}

enum sheet_chart sheet_chart(const struct sheet *s, int row, int column, struct sheet_range *of)
{
    static const char *const names[] = {"", "=CHART(", "=LINECHART(", "=PIECHART("};
    const struct sheet_cell *cell = &s->cells[row][column];
    if (cell->text[0] != '=' || cell->value.kind != SHEET_WORDS) {
        return SHEET_NO_CHART;
    }
    for (int kind = SHEET_COLUMN_CHART; kind <= SHEET_PIE_CHART; kind++) {
        size_t n = 0;
        bool inside;
        while (names[kind][n] != '\0' && upper(cell->text[n]) == names[kind][n]) {
            n++;
        }
        const size_t length = names[kind][n] == '\0' ? read_range(cell->text + n, of, &inside) : 0;
        if (length > 0 && inside && cell->text[n + length] == ')' &&
            cell->text[n + length + 1] == '\0') {
            return (enum sheet_chart)kind;
        }
    }
    return SHEET_NO_CHART;
}

void sheet_name(int row, int column, char out[8])
{
    char digits[4];
    int count = 0;
    size_t at = 0;
    out[at++] = (char)('A' + column);
    for (int left = row + 1; left > 0 && count < 4; left /= 10) {
        digits[count++] = (char)('0' + left % 10);
    }
    while (count > 0) {
        out[at++] = digits[--count];
    }
    out[at] = '\0';
}

bool sheet_shift(const char *text, int rows, int columns, char out[SHEET_TEXT])
{
    size_t length = 0;
    bool quoted = false, in_word = false;
    const bool formula = text[0] == '=';
    while (*text != '\0') {
        struct reference r;
        char piece[12] = {*text, '\0'};
        const size_t named =
            formula && !quoted && !in_word && *text != '"' ? read_reference(text, &r) : 0;
        if (named != 0) {
            r.row += r.fixed_row ? 0 : rows;
            r.column += r.fixed_column ? 0 : columns;
            char name[8];
            size_t at = 0;
            if (in_sheet(&r)) {
                sheet_name(r.row, r.column, name);
                piece[at] = '$';
                at += r.fixed_column;
                piece[at++] = name[0];
                piece[at] = '$';
                at += r.fixed_row;
                for (size_t i = 1; name[i] != '\0'; i++) {
                    piece[at++] = name[i];
                }
                piece[at] = '\0';
            } else {
                for (; at < sizeof "#REF!"; at++) {
                    piece[at] = "#REF!"[at];
                }
            }
        }
        quoted = quoted != (named == 0 && *text == '"');
        in_word = named != 0 || is_letter(*text) || is_digit(*text) || *text == '.';
        text += named != 0 ? named : 1;
        for (size_t i = 0; piece[i] != '\0'; i++) {
            if (length + 1 >= SHEET_TEXT) {
                return false;
            }
            out[length++] = piece[i];
        }
    }
    out[length] = '\0';
    return true;
}

size_t sheet_write(const struct sheet *s, char *out, size_t room)
{
    size_t size = 0;
#define PUT(c)                                                                                     \
    do {                                                                                           \
        if (size < room) {                                                                         \
            out[size] = (c);                                                                       \
        }                                                                                          \
        size++;                                                                                    \
    } while (0)
    for (int row = 0; row < s->rows; row++) {
        int columns = SHEET_COLUMNS;
        while (columns > 0 && s->cells[row][columns - 1].text[0] == '\0') {
            columns--;
        }
        for (int column = 0; column < columns; column++) {
            const char *text = s->cells[row][column].text;
            bool quotes = text[0] == ' ';
            for (const char *c = text; *c != '\0'; c++) {
                quotes = quotes || *c == ',' || *c == '"' || (*c == ' ' && c[1] == '\0');
            }
            if (column > 0) {
                PUT(',');
            }
            if (quotes) {
                PUT('"');
            }
            for (const char *c = text; *c != '\0'; c++) {
                if (*c == '"') {
                    PUT('"');
                }
                PUT(*c);
            }
            if (quotes) {
                PUT('"');
            }
        }
        PUT('\n');
    }
#undef PUT
    return size;
}

static bool read_cells(struct sheet *s, const char *data, size_t size)
{
    char text[SHEET_TEXT];
    size_t length = 0;
    int row = 0, column = 0;
    bool quoted = false;
    for (size_t i = 0; i <= size; i++) {
        const char c = i < size ? data[i] : '\n';
        if (i == size && (quoted || (length == 0 && column == 0))) {
            return !quoted; /* the last line had its end */
        }
        if (quoted && c == '"' && i + 1 < size && data[i + 1] == '"') {
            i++; /* two are one */
        } else if (c == '"' && (quoted || length == 0)) {
            quoted = !quoted;
            continue;
        } else if (quoted && c == '\n') {
            return false;
        } else if (!quoted && c == '\r' && (i + 1 >= size || data[i + 1] == '\n')) {
            continue;
        } else if (!quoted && (c == ',' || c == '\n')) {
            if (length > 0) {
                if (row >= SHEET_ROWS || column >= SHEET_COLUMNS) {
                    return false;
                }
                (void)sheet_set(s, row, column, text, length);
            }
            length = 0;
            column = c == ',' ? column + 1 : 0;
            row += c == '\n';
            continue;
        }
        if (length + 1 >= SHEET_TEXT) {
            return false;
        }
        text[length++] = c;
    }
    return true;
}

static void clear(struct sheet *s)
{
    for (int row = 0; row < s->rows; row++) {
        for (int column = 0; column < SHEET_COLUMNS; column++) {
            s->cells[row][column] = (struct sheet_cell){0};
        }
    }
    s->rows = 0;
}

bool sheet_read(struct sheet *s, const char *data, size_t size)
{
    clear(s);
    const bool fits = read_cells(s, data, size);
    if (!fits) {
        clear(s);
    }
    sheet_calculate(s);
    return fits;
}
