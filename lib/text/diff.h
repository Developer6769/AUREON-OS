/*
 * lib/text/diff.h - The differences between two lists of lines: a shortest
 * edit script, from a longest common subsequence.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_diff.c).
 */
#ifndef AUREON_LIB_DIFF_H
#define AUREON_LIB_DIFF_H

#include "lib/text/text_tools.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum diff_kind {
    DIFF_SAME,    /* in both */
    DIFF_REMOVED, /* only in the first */
    DIFF_ADDED,   /* only in the second */
};

struct diff_step {
    enum diff_kind kind;
    size_t a, b; /* the line's index in the first and the second list */
};

/* Bytes of work space diff_lines() needs for n and m lines. */
size_t diff_work_size(size_t n, size_t m);

/*
 * The steps that turn a[0 .. n) into b[0 .. m), in order, into
 * steps[0 .. n + m): returns how many. `work` has diff_work_size(n, m)
 * bytes. As few lines removed and added as possible.
 */
size_t diff_lines(const struct text_line *a, size_t n, const struct text_line *b, size_t m,
                  void *work, struct diff_step *steps);

#endif /* AUREON_LIB_DIFF_H */
