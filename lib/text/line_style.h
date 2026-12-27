/*
 * lib/text/line_style.h - Which characters of console output are a line's tag.
 *
 * Kernel messages start with a tag naming their subsystem, as in
 * "[pci] 6 functions found". The console draws the tag in its own color.
 * A styler is fed every character written and says whether it is part of
 * a tag: a '[' at the start of a line begins one, and it runs through the
 * next ']' or to the end of the line. Backspaces and carriage returns do
 * not change the state.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_line_style.c).
 */
#ifndef AUREON_LIB_LINE_STYLE_H
#define AUREON_LIB_LINE_STYLE_H

#include <stdbool.h>

enum line_style {
    LINE_STYLE_TEXT,
    LINE_STYLE_TAG,
};

struct line_styler {
    bool line_start; /* nothing written on this line yet */
    bool in_tag;
};

/* Start at the beginning of a line. */
void line_styler_init(struct line_styler *styler);

/* The style of `c`, the next character written. */
enum line_style line_styler_next(struct line_styler *styler, char c);

#endif /* AUREON_LIB_LINE_STYLE_H */
