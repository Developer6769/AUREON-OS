/*
 * user/lib/chart_view.h - A chart of a sheet's cells: columns, lines or a pie.
 */
#ifndef AUREON_USER_CHART_VIEW_H
#define AUREON_USER_CHART_VIEW_H

#include "app.h"
#include "lib/office/chart.h"

/* Into `r`. What the pointer is at shows its numbers beside the series' names. */
void chart_view_draw(struct app *a, const struct sheet *s, enum sheet_chart kind,
                     const struct sheet_range *of, struct rectangle r, bool chosen);

#endif /* AUREON_USER_CHART_VIEW_H */
