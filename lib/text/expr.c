/*
 * lib/text/expr.c - Integer expressions. See expr.h.
 *
 * Precedence climbing over the text, with no tokens stored: each level
 * reads its operands from the level above and loops over its operators.
 */
#include "lib/text/expr.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_DEPTH 64

struct parser {
    const char *text;
    size_t at;
    enum expr_error error;
    size_t error_at;
    unsigned int depth;
};

static void fail(struct parser *p, enum expr_error error)
{
    if (p->error == EXPR_OK) {
        p->error = error;
        p->error_at = p->at;
    }
}

static void skip_spaces(struct parser *p)
{
    while (p->text[p->at] == ' ' || p->text[p->at] == '\t') {
        p->at++;
    }
}

/* Whether the operator `op` comes next (and not as part of a longer one in
 * `not_followed_by`); if so, steps over it. */
static bool accept(struct parser *p, const char *op, const char *not_followed_by)
{
    skip_spaces(p);
    size_t n = 0;
    while (op[n] != '\0') {
        if (p->text[p->at + n] != op[n]) {
            return false;
        }
        n++;
    }
    const char next = p->text[p->at + n];
    for (const char *c = not_followed_by; *c != '\0'; c++) {
        if (next == *c) {
            return false;
        }
    }
    p->at += n;
    return true;
}

static int digit_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return 99;
}

static uint64_t number(struct parser *p)
{
    const char *t = p->text;
    if (t[p->at] == '\'') { /* a character: 'A' */
        if (t[p->at + 1] == '\0' || t[p->at + 2] != '\'') {
            fail(p, EXPR_SYNTAX);
            return 0;
        }
        const uint64_t value = (unsigned char)t[p->at + 1];
        p->at += 3;
        return value;
    }
    unsigned int base = 10;
    if (t[p->at] == '0' && (t[p->at + 1] | 0x20) == 'x') {
        base = 16;
    } else if (t[p->at] == '0' && (t[p->at + 1] | 0x20) == 'b') {
        base = 2;
    } else if (t[p->at] == '0' && (t[p->at + 1] | 0x20) == 'o') {
        base = 8;
    }
    if (base != 10) {
        p->at += 2;
    }
    const size_t start = p->at;
    uint64_t value = 0;
    while (digit_value(t[p->at]) < (int)base || t[p->at] == '_') {
        if (t[p->at] != '_') {
            const uint64_t digit = (uint64_t)digit_value(t[p->at]);
            if (value > (UINT64_MAX - digit) / base) {
                fail(p, EXPR_NUMBER_TOO_LARGE);
                return 0;
            }
            value = value * base + digit;
        }
        p->at++;
    }
    /* "0x" with no digits, or "12abc": not a number. */
    if (p->at == start || digit_value(t[p->at]) < 36 || (t[p->at] | 0x20) == 'x') {
        fail(p, EXPR_SYNTAX);
    }
    return value;
}

static uint64_t binary(struct parser *p, int level);

static uint64_t unary(struct parser *p)
{
    if (++p->depth > MAX_DEPTH) {
        fail(p, EXPR_TOO_DEEP);
        return 0;
    }
    uint64_t value = 0;
    skip_spaces(p);
    const char c = p->text[p->at];
    if (c == '-' || c == '+' || c == '~' || c == '!') {
        p->at++;
        const uint64_t operand = unary(p);
        value = c == '-' ? 0 - operand : c == '+' ? operand : c == '~' ? ~operand : operand == 0;
    } else if (c == '(') {
        const size_t open = p->at++;
        value = binary(p, 0);
        skip_spaces(p);
        if (p->text[p->at] == ')') {
            p->at++;
        } else if (p->error == EXPR_OK) {
            p->at = open;
            fail(p, EXPR_UNBALANCED);
        }
    } else if ((c >= '0' && c <= '9') || c == '\'') {
        value = number(p);
    } else {
        fail(p, c == ')' ? EXPR_UNBALANCED : EXPR_SYNTAX);
    }
    p->depth--;
    return value;
}

enum op {
    OP_NONE,
    OP_OR_ELSE,
    OP_AND_ALSO,
    OP_OR,
    OP_XOR,
    OP_AND,
    OP_EQ,
    OP_NE,
    OP_LT,
    OP_LE,
    OP_GT,
    OP_GE,
    OP_SHL,
    OP_SHR,
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_MOD,
};

#define LEVELS 10

/* The next operator, if it binds at `level` (0 loosest); stepped over. */
static enum op next_op(struct parser *p, int level)
{
    switch (level) {
    case 0:
        return accept(p, "||", "") ? OP_OR_ELSE : OP_NONE;
    case 1:
        return accept(p, "&&", "") ? OP_AND_ALSO : OP_NONE;
    case 2:
        return accept(p, "|", "|") ? OP_OR : OP_NONE;
    case 3:
        return accept(p, "^", "") ? OP_XOR : OP_NONE;
    case 4:
        return accept(p, "&", "&") ? OP_AND : OP_NONE;
    case 5:
        return accept(p, "==", "") ? OP_EQ : accept(p, "!=", "") ? OP_NE : OP_NONE;
    case 6:
        return accept(p, "<=", "")   ? OP_LE
               : accept(p, ">=", "") ? OP_GE
               : accept(p, "<", "<") ? OP_LT
               : accept(p, ">", ">") ? OP_GT
                                     : OP_NONE;
    case 7:
        return accept(p, "<<", "") ? OP_SHL : accept(p, ">>", "") ? OP_SHR : OP_NONE;
    case 8:
        return accept(p, "+", "") ? OP_ADD : accept(p, "-", "") ? OP_SUB : OP_NONE;
    default:
        return accept(p, "*", "")   ? OP_MUL
               : accept(p, "/", "") ? OP_DIV
               : accept(p, "%", "") ? OP_MOD
                                    : OP_NONE;
    }
}

static uint64_t apply(struct parser *p, enum op op, uint64_t a, uint64_t b, size_t at)
{
    const int64_t sa = (int64_t)a, sb = (int64_t)b;
    switch (op) {
    case OP_OR_ELSE:
        return a != 0 || b != 0;
    case OP_AND_ALSO:
        return a != 0 && b != 0;
    case OP_OR:
        return a | b;
    case OP_XOR:
        return a ^ b;
    case OP_AND:
        return a & b;
    case OP_EQ:
        return a == b;
    case OP_NE:
        return a != b;
    case OP_LT:
        return sa < sb;
    case OP_LE:
        return sa <= sb;
    case OP_GT:
        return sa > sb;
    case OP_GE:
        return sa >= sb;
    case OP_SHL:
        return b >= 64 ? 0 : a << b;
    case OP_SHR: /* arithmetic, like signed C on every compiler that matters */
        return b >= 64 ? (sa < 0 ? UINT64_MAX : 0) : (uint64_t)(sa >> b);
    case OP_ADD:
        return a + b;
    case OP_SUB:
        return a - b;
    case OP_MUL:
        return a * b;
    case OP_DIV:
    case OP_MOD:
        if (b == 0 || (sa == INT64_MIN && sb == -1)) {
            const size_t here = p->at;
            p->at = at;
            fail(p, EXPR_DIVIDE_BY_ZERO);
            p->at = here;
            return 0;
        }
        return op == OP_DIV ? (uint64_t)(sa / sb) : (uint64_t)(sa % sb);
    case OP_NONE:
        break;
    }
    return 0;
}

static uint64_t binary(struct parser *p, int level)
{
    if (level == LEVELS) {
        return unary(p);
    }
    uint64_t value = binary(p, level + 1);
    for (;;) {
        skip_spaces(p);
        const size_t at = p->at;
        const enum op op = next_op(p, level);
        if (op == OP_NONE || p->error != EXPR_OK) {
            return value;
        }
        value = apply(p, op, value, binary(p, level + 1), at);
    }
}

struct expr_result expr_evaluate(const char *text)
{
    struct parser p = {text, 0, EXPR_OK, 0, 0};
    const uint64_t value = binary(&p, 0);
    skip_spaces(&p);
    if (p.error == EXPR_OK && text[p.at] != '\0') {
        fail(&p, text[p.at] == ')' ? EXPR_UNBALANCED : EXPR_SYNTAX);
    }
    if (p.error != EXPR_OK) {
        return (struct expr_result){p.error, 0, p.error_at};
    }
    return (struct expr_result){EXPR_OK, (int64_t)value, 0};
}

const char *expr_error_name(enum expr_error error)
{
    switch (error) {
    case EXPR_OK:
        return "no error";
    case EXPR_SYNTAX:
        return "syntax error";
    case EXPR_UNBALANCED:
        return "unbalanced parenthesis";
    case EXPR_NUMBER_TOO_LARGE:
        return "number too large";
    case EXPR_DIVIDE_BY_ZERO:
        return "division by zero";
    case EXPR_TOO_DEEP:
        return "nested too deeply";
    }
    return "error";
}
