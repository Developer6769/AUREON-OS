/*
 * lib/office/chart.h - What a chart of some cells has: its names, its series and the
 * scale beside it. Each column of numbers is a series; words in the first row are the
 * series' names, and words in the first column (or an empty corner) make that the names
 * of the rows.
 *
 * Pure computation, also compiled into the host-side unit tests
 * (tests/unit/test_chart.c).
 */
#ifndef AUREON_LIB_CHART_H
#define AUREON_LIB_CHART_H

#include "lib/office/sheet.h"

#define CHART_SERIES 6 /* that are told apart by color: more are not shown */

struct chart {
    struct sheet_range numbers; /* without the names; its columns are the series */
    bool named, labeled;        /* the row above and the column to the left are names */
    int left_out;               /* series */
    int count;                  /* of numbers */
};

struct chart_scale {
    struct decimal low, high, step; /* lines at low, low + step, ... high */
    int steps;
};

struct chart chart_read(const struct sheet *s, const struct sheet_range *of);

/* A scale with round numbers for all of them, with 0 if `zero`. */
struct chart_scale chart_scale(const struct sheet *s, const struct chart *c, bool zero);

/* How far up `value` is, of `room`. */
int chart_place(const struct chart_scale *scale, struct decimal value, int room);

/* What part of `whole` it is, of `room`; neither is negative. */
int chart_part(struct decimal value, struct decimal whole, int room);

#endif /* AUREON_LIB_CHART_H */
