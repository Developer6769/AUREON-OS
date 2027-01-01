/*
 * lib/office/rich.c - Text with a look. See rich.h.
 */
#include "lib/office/rich.h"

#define NOT_KEPT "Not opened: Writer would lose its code, tables, quotes or inner lists."

/* In a log, after the `removed` characters and their looks. */
struct change {
    size_t from, inserted, removed, cursor;
    unsigned int step;
};

static void copy_bytes(void *to, const void *from, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        ((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
    }
}

/* Within `bytes`, which may overlap. */
static void move_bytes(uint8_t *bytes, size_t to, size_t from, size_t n)
{
    if (to < from) {
        for (size_t i = 0; i < n; i++) {
            bytes[to + i] = bytes[from + i];
        }
    } else if (to > from) {
        while (n-- > 0) {
            bytes[to + n] = bytes[from + n];
        }
    }
}

size_t rich_start(const struct rich *r, size_t at)
{
    while (at > 0 && r->text[at - 1] != '\n') {
        at--;
    }
    return at;
}

size_t rich_end(const struct rich *r, size_t at)
{
    while (at + 1 < r->size && r->text[at] != '\n') {
        at++;
    }
    return at;
}

enum rich_kind rich_kind(const struct rich *r, size_t at)
{
    return (enum rich_kind)r->look[rich_end(r, at)];
}

void rich_begin(struct rich *r)
{
    r->step = ++r->last_step;
}

/* ---- Changes -------------------------------------------------------------------- */

static bool change(struct rich *r, struct rich_log *log, size_t from, size_t to, const char *text,
                   const uint8_t *look, size_t n)
{
    const size_t removed = to - from;
    if (from > to || to > r->size || n > RICH_MAX - (r->size - removed) ||
        (to == r->size && (n > 0 ? text[n - 1] != '\n' : from == 0 || r->text[from - 1] != '\n'))) {
        return false;
    }
    const struct change c = {from, n, removed, r->cursor, r->step};
    if (log->used + 2 * removed + sizeof c > RICH_LOG) {
        log->used = 0; /* shortcut: what is older cannot be taken back any more */
    }
    copy_bytes(log->bytes + log->used, r->text + from, removed);
    copy_bytes(log->bytes + log->used + removed, r->look + from, removed);
    copy_bytes(log->bytes + log->used + 2 * removed, &c, sizeof c);
    log->used += 2 * removed + sizeof c;

    move_bytes((uint8_t *)r->text, from + n, to, r->size - to);
    move_bytes(r->look, from + n, to, r->size - to);
    copy_bytes(r->text + from, text, n);
    copy_bytes(r->look + from, look, n);
    r->size = r->size - removed + n;
    r->modified = true;
    return true;
}

static bool go_back(struct rich *r, struct rich_log *from, struct rich_log *to)
{
    if (from->used == 0) {
        return false;
    }
    struct change c;
    copy_bytes(&c, from->bytes + from->used - sizeof c, sizeof c);
    const unsigned int step = c.step, now = r->step;
    r->step = step;
    while (from->used > 0) {
        copy_bytes(&c, from->bytes + from->used - sizeof c, sizeof c);
        if (c.step != step) {
            break;
        }
        from->used -= sizeof c + 2 * c.removed;
        const uint8_t *was = from->bytes + from->used;
        (void)change(r, to, c.from, c.from + c.inserted, (const char *)was, was + c.removed,
                     c.removed);
        r->cursor = c.cursor < r->size ? c.cursor : r->size - 1;
    }
    r->step = now;
    return true;
}

bool rich_undo(struct rich *r)
{
    return go_back(r, &r->undo, &r->redo);
}

bool rich_redo(struct rich *r)
{
    return go_back(r, &r->redo, &r->undo);
}

bool rich_splice(struct rich *r, size_t from, size_t to, const char *text, const uint8_t *look,
                 size_t n)
{
    if (!change(r, &r->undo, from, to, text, look, n)) {
        return false;
    }
    r->redo.used = 0;
    r->cursor = r->cursor < r->size ? r->cursor : r->size - 1;
    return true;
}

static void set_end(struct rich *r, size_t end, enum rich_kind kind)
{
    const uint8_t look = (uint8_t)kind;
    if (r->look[end] != look) {
        (void)rich_splice(r, end, end + 1, "\n", &look, 1);
    }
}

bool rich_put(struct rich *r, size_t from, size_t to, const char *text, const uint8_t *look,
              size_t n, unsigned int bits)
{
    char part[256];
    uint8_t looks[sizeof part];
    const enum rich_kind kind = rich_kind(r, from);
    const bool joins = from > rich_start(r, from) && rich_end(r, from) < to;
    if (to >= r->size || from > to || n > RICH_MAX - (r->size - (to - from)) ||
        !rich_splice(r, from, to, "", looks, 0)) {
        return false;
    }
    if (joins) {
        set_end(r, rich_end(r, from), kind);
    }
    for (size_t i = 0; i < n;) {
        size_t count = 0;
        for (; i < n && count < sizeof part; i++) {
            const char c = text[i] == '\t' ? ' ' : text[i];
            if (c == '\0' || c == '\r') {
                continue;
            }
            part[count] = c;
            looks[count++] = look != NULL ? look[i] : (uint8_t)(c == '\n' ? kind : bits);
        }
        (void)rich_splice(r, from, from, part, looks, count);
        from += count;
    }
    r->cursor = from;
    return true;
}

bool rich_enter(struct rich *r)
{
    const size_t at = r->cursor, start = rich_start(r, at), end = rich_end(r, at);
    const enum rich_kind kind = rich_kind(r, at);
    const bool heading = kind >= RICH_H1 && kind <= RICH_H3;
    if (start == end && !heading && kind != RICH_PLAIN) {
        set_end(r, end, RICH_PLAIN);
        return true;
    }
    const uint8_t look = heading && at == start ? RICH_PLAIN : (uint8_t)kind;
    if (!rich_put(r, at, at, "\n", &look, 1, 0)) {
        return false;
    }
    if (heading && at > start) {
        set_end(r, end + 1, RICH_PLAIN);
    }
    return true;
}

bool rich_has(const struct rich *r, size_t from, size_t to, unsigned int bit)
{
    for (; from < to; from++) {
        if (r->text[from] != '\n' && (r->look[from] & bit) == 0) {
            return false;
        }
    }
    return true;
}

void rich_toggle(struct rich *r, size_t from, size_t to, unsigned int bit)
{
    char part[256];
    uint8_t looks[sizeof part];
    const bool has = rich_has(r, from, to, bit);
    while (from < to) {
        size_t n = 0;
        for (; from + n < to && n < sizeof part; n++) {
            const unsigned int look = r->look[from + n];
            part[n] = r->text[from + n];
            looks[n] = (uint8_t)(part[n] == '\n' ? look : has ? look & ~bit : look | bit);
        }
        (void)rich_splice(r, from, from + n, part, looks, n);
        from += n;
    }
}

void rich_set_kind(struct rich *r, size_t from, size_t to, enum rich_kind kind)
{
    bool all = true;
    for (size_t end = rich_end(r, from);; end = rich_end(r, end + 1)) {
        all = all && r->look[end] == kind;
        if (end >= to || end + 1 >= r->size) {
            break;
        }
    }
    for (size_t end = rich_end(r, from);; end = rich_end(r, end + 1)) {
        set_end(r, end, all ? RICH_PLAIN : kind);
        if (end >= to || end + 1 >= r->size) {
            break;
        }
    }
}

/* ---- Looking at it --------------------------------------------------------------- */

static char small(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

size_t rich_find(const struct rich *r, size_t from, const char *word)
{
    for (size_t i = 1; i <= r->size && word[0] != '\0'; i++) {
        const size_t at = (from + i) % r->size;
        size_t n = 0;
        while (word[n] != '\0' && at + n < r->size && small(r->text[at + n]) == small(word[n])) {
            n++;
        }
        if (word[n] == '\0') {
            return at;
        }
    }
    return r->size;
}

size_t rich_row(const struct rich *r, size_t start, long room,
                int (*advance)(char c, unsigned int look, enum rich_kind kind, int size), int size)
{
    const enum rich_kind kind = rich_kind(r, start);
    size_t word = start; /* where the last one begins */
    long width = 0;
    for (size_t i = start;; i++) {
        if (r->text[i] == '\n') {
            return i + 1;
        }
        width += advance(r->text[i], r->look[i], kind, size);
        if (r->text[i] == ' ') {
            word = i + 1; /* spaces may stand past the end */
        } else if (width > room && i > start) {
            return word > start ? word : i;
        }
    }
}

/* ---- The file --------------------------------------------------------------------- */

static bool is_mark(char c)
{
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') ||
           (c >= '{' && c <= '~');
}

/* Whether `word` is at `text`, before `end`. */
static bool is_at(const char *text, const char *end, const char *word)
{
    while (*word != '\0' && text < end && *text == *word) {
        text++;
        word++;
    }
    return *word == '\0';
}

/* Whether a mark at `at` can end something: not after a space, and not if a
 * backslash makes it a letter. */
static bool can_end(const char *begin, const char *at)
{
    const char *first = at;
    while (*at == '*' && first > begin && first[-1] == '*') {
        first--;
    }
    size_t slashes = 0;
    while (slashes < (size_t)(first - begin) && first[-1 - (ptrdiff_t)slashes] == '\\') {
        slashes++;
    }
    return slashes % 2 == 1 ? at > first : first > begin && first[-1] != ' ';
}

/* The last place where `word` can end something; NULL if there is none. */
static const char *last_of(const char *text, const char *end, const char *word)
{
    for (const char *at = end; at > text;) {
        if (is_at(--at, end, word) && can_end(text, at)) {
            return at;
        }
    }
    return NULL;
}

/* Add a paragraph, from Markdown. False if there is no room. */
static bool add_paragraph(struct rich *r, const char *text, size_t length, enum rich_kind kind)
{
    const char *const begin = text, *const end = text + length;
    const char *const last_bold = last_of(text, end, "**"),
                      *const last_star = last_of(text, end, "*"),
                      *const last_line = last_of(text, end, "</u>");
    unsigned int look = 0;
    while (text < end) {
        char c = *text;
        if (c == '*') {
            const int stars = is_at(text, end, "**") ? 2 : 1;
            const unsigned int bit = stars == 2 ? RICH_BOLD : RICH_ITALIC;
            const char *const last = stars == 2 ? last_bold : last_star;
            if ((look & bit) != 0 ? text > begin && text[-1] != ' '
                                  : last >= text + stars && text[stars] != ' ') {
                look ^= bit;
                text += stars;
                continue;
            }
            if (stars == 2) { /* both are stars */
                if (r->size + 2 >= RICH_MAX) {
                    return false;
                }
                r->text[r->size] = '*';
                r->look[r->size++] = (uint8_t)look;
                text++;
            }
        } else if (c == '<' && is_at(text, end, "<u>") && last_line > text) {
            look |= RICH_UNDERLINE;
            text += 3;
            continue;
        } else if (c == '<' && (look & RICH_UNDERLINE) != 0 && is_at(text, end, "</u>")) {
            look &= ~RICH_UNDERLINE;
            text += 4;
            continue;
        } else if (c == '\\' && text + 1 < end && is_mark(text[1])) {
            c = *++text;
        } else if (is_at(text, end, "&#32;")) {
            c = ' ';
            text += 4;
        }
        if (r->size + 1 >= RICH_MAX) {
            return false;
        }
        r->text[r->size] = c;
        r->look[r->size++] = (uint8_t)look;
        text++;
    }
    if (r->size >= RICH_MAX) {
        return false;
    }
    r->text[r->size] = '\n';
    r->look[r->size++] = (uint8_t)kind;
    return true;
}

/* How long the mark of a list or a heading is, with its space; 0: none. */
static size_t mark_at(const char *line, size_t length, enum rich_kind *kind, bool inside)
{
    size_t n = 0;
    if (length == 0) {
        return 0;
    }
    if (line[0] == '#') {
        while (n < length && line[n] == '#') {
            n++;
        }
        *kind = n <= 3 ? (enum rich_kind)(RICH_H1 + n - 1) : RICH_PLAIN;
    } else if (line[0] == '-' || line[0] == '+' || line[0] == '*') {
        n = 1;
        *kind = RICH_BULLET;
    } else {
        while (n < length && n < 9 && line[n] >= '0' && line[n] <= '9') {
            n++;
        }
        /* In a paragraph, a year at the start of a line begins no list. */
        if (n == 0 || n == length || (line[n] != '.' && line[n] != ')') ||
            (inside && (n != 1 || line[0] != '1'))) {
            return 0;
        }
        n++;
        *kind = RICH_NUMBER;
    }
    return n == length ? n : line[n] == ' ' ? n + 1 : 0;
}

static bool only(const char *line, size_t length, char c)
{
    while (length > 0 && line[length - 1] == ' ') {
        length--;
    }
    for (size_t i = 0; i < length; i++) {
        if (line[i] != c) {
            return false;
        }
    }
    return length > 0;
}

static const char *read_lines(struct rich *r, const char *data, size_t size)
{
    static const char too_long[] = "Not opened: it is over 262144 characters.";
    char *const raw = (char *)r->redo.bytes; /* the paragraph so far: nothing else is in there */
    size_t n = 0;
    enum rich_kind kind = RICH_PLAIN;
    bool open = false; /* there is one */
    for (size_t at = 0; at < size;) {
        const char *line = data + at;
        size_t length = 0, indent = 0;
        while (at < size && data[at] != '\n') {
            at++;
            length++;
        }
        at++;
        length -= length > 0 && line[length - 1] == '\r';
        size_t spaces = 0;
        while (spaces < length && (line[spaces] == ' ' || line[spaces] == '\t')) {
            indent += line[spaces++] == ' ' ? 1 : 4;
        }
        line += spaces;
        length -= spaces;
        for (size_t i = 0; i < length; i++) {
            if (line[i] == '\\') {
                i++;
            } else if (line[i] == '`') {
                return NOT_KEPT;
            }
        }
        const bool text = open && kind == RICH_PLAIN;
        if (length > 0 && (line[0] == '|' || line[0] == '>' || is_at(line, line + length, "~~~") ||
                           (only(line, length, '*') && length > 2) || (!open && indent >= 4) ||
                           (text && (only(line, length, '=') || only(line, length, '-'))))) {
            return NOT_KEPT;
        }
        enum rich_kind next = RICH_PLAIN;
        const size_t mark = mark_at(line, length, &next, text);
        if (mark > 0 && (next == RICH_PLAIN || (indent > 0 && next > RICH_H3))) {
            return NOT_KEPT;
        }
        const bool empty = length == 4 && is_at(line, line + length, "<br>");
        const bool breaks = n >= 2 && raw[n - 1] == ' ' && raw[n - 2] == ' '; /* the line before */
        if (open && (length == 0 || mark > 0 || empty || breaks)) {
            while (length > 0 && mark == 0 && !empty && n > 0 && raw[n - 1] == ' ') {
                n--;
            }
            if (!add_paragraph(r, raw, n, kind)) {
                return too_long;
            }
            open = false;
        }
        if (length == 0) {
            continue;
        }
        if (empty) {
            if (!add_paragraph(r, "", 0, RICH_PLAIN)) {
                return too_long;
            }
            continue;
        }
        if (open) {
            raw[n++] = ' ';
        } else {
            open = true;
            n = 0;
            kind = mark > 0 ? next : RICH_PLAIN;
        }
        size_t i = mark < length ? mark : length;
        while (mark > 0 && i < length && line[i] == ' ') {
            i++;
        }
        if (n + length >= RICH_LOG) {
            return too_long;
        }
        for (; i < length; i++) {
            raw[n++] = line[i] == '\t' ? ' ' : line[i];
        }
        if (mark > 0 && kind <= RICH_H3) { /* a heading is one line */
            if (!add_paragraph(r, raw, n, kind)) {
                return too_long;
            }
            open = false;
        }
    }
    if ((open || r->size == 0) && !add_paragraph(r, raw, open ? n : 0, open ? kind : RICH_PLAIN)) {
        return too_long;
    }
    return NULL;
}

const char *rich_read(struct rich *r, const char *data, size_t size)
{
    r->size = r->cursor = r->undo.used = r->redo.used = 0;
    r->step = r->last_step = 0;
    const char *problem = read_lines(r, data, size);
    if (problem != NULL) {
        r->size = 1;
        r->text[0] = '\n';
        r->look[0] = RICH_PLAIN;
    }
    r->modified = false;
    return problem;
}

struct out {
    char *to;
    size_t room, size;
};

static void add(struct out *out, const char *text)
{
    for (; *text != '\0'; text++, out->size++) {
        if (out->size < out->room) {
            out->to[out->size] = *text;
        }
    }
}

static void add_char(struct out *out, char c)
{
    const char text[2] = {c, '\0'};
    add(out, text);
}

/* From one look to the next, so that the marks are around each other. */
static void add_marks(struct out *out, unsigned int from, unsigned int to)
{
    const unsigned int ends = from & ~to, begins = to & ~from;
    add(out, (ends & RICH_UNDERLINE) != 0 ? "</u>" : "");
    add(out, (ends & RICH_ITALIC) != 0 ? "*" : "");
    add(out, (ends & RICH_BOLD) != 0 ? "**" : "");
    add(out, (begins & RICH_BOLD) != 0 ? "**" : "");
    add(out, (begins & RICH_ITALIC) != 0 ? "*" : "");
    add(out, (begins & RICH_UNDERLINE) != 0 ? "<u>" : "");
}

static void write_paragraph(const struct rich *r, struct out *out, size_t start, size_t end)
{
    const char *const text = r->text, *const stop = text + end;
    unsigned int look = 0;
    size_t dot = start; /* of "1." at the start, which is no list */
    while (dot < end && text[dot] >= '0' && text[dot] <= '9') {
        dot++;
    }
    for (size_t i = start; i < end; i++) {
        const char c = text[i], *const after = text + i + 1;
        const bool alone = after == stop || *after == ' ';
        unsigned int next = r->look[i];
        if (c == ' ') { /* marks stand at letters: a space is as both its neighbors are */
            size_t k = i;
            while (k < end && text[k] == ' ') {
                k++;
            }
            next = look & (k < end ? r->look[k] : 0);
        }
        add_marks(out, look, next);
        look = next;
        if (c == ' ' && i == start) {
            add(out, "&#32;");
            continue;
        }
        if (c == '\\' || c == '*' || c == '`' ||
            (c == '<' && (is_at(after, stop, "u>") || is_at(after, stop, "/u>") ||
                          is_at(after, stop, "br>"))) ||
            (c == '&' && is_at(after, stop, "#32;")) ||
            (i == start &&
             (c == '#' || c == '>' || c == '|' || c == '~' || ((c == '-' || c == '+') && alone))) ||
            (i == dot && i > start && (c == '.' || c == ')') && alone)) {
            add_char(out, '\\');
        }
        add_char(out, c);
    }
    add_marks(out, look, 0);
}

size_t rich_write(const struct rich *r, char *out, size_t room)
{
    static const char *const marks[] = {"", "# ", "## ", "### ", "- ", ""};
    struct out to = {out, room, 0};
    unsigned int number = 0;
    enum rich_kind before = RICH_PLAIN;
    if (r->size == 1 && r->look[0] == RICH_PLAIN) {
        return 0;
    }
    for (size_t start = 0, end; start < r->size; start = end + 1) {
        end = rich_end(r, start);
        const enum rich_kind kind = (enum rich_kind)r->look[end];
        if (start > 0 && (kind != before || kind < RICH_BULLET)) {
            add(&to, "\n"); /* an empty line between, but not in a list */
        }
        number = kind == RICH_NUMBER ? number + 1 : 0;
        if (kind == RICH_NUMBER) {
            char digits[12];
            size_t n = sizeof digits;
            digits[--n] = '\0';
            for (unsigned int left = number; left > 0; left /= 10) {
                digits[--n] = (char)('0' + left % 10);
            }
            add(&to, digits + n);
            add(&to, ". ");
        }
        add(&to, marks[kind]);
        if (start == end && kind == RICH_PLAIN) {
            add(&to, "<br>");
        }
        write_paragraph(r, &to, start, end);
        add(&to, "\n");
        before = kind;
    }
    return to.size;
}
