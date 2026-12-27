/*
 * lib/text/line_style.c - Which characters of console output are a line's tag.
 * See line_style.h.
 */
#include "lib/text/line_style.h"

#include <stdbool.h>

void line_styler_init(struct line_styler *styler)
{
    styler->line_start = true;
    styler->in_tag = false;
}

enum line_style line_styler_next(struct line_styler *styler, char c)
{
    if (c == '\n') {
        line_styler_init(styler);
        return LINE_STYLE_TEXT;
    }
    if (c == '\b' || c == '\r') {
        return LINE_STYLE_TEXT;
    }
    if (styler->line_start) {
        styler->line_start = false;
        styler->in_tag = (c == '[');
        return styler->in_tag ? LINE_STYLE_TAG : LINE_STYLE_TEXT;
    }
    if (styler->in_tag) {
        if (c == ']') {
            styler->in_tag = false;
        }
        return LINE_STYLE_TAG;
    }
    return LINE_STYLE_TEXT;
}
