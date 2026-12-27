/*
 * lib/text/diff.c - Line differences. See diff.h.
 *
 * The classic table: lcs[i][j] is the longest common subsequence of
 * a[i ..] and b[j ..], filled from the ends, then walked from the start.
 * O(n * m) time and space, plenty for the files a shell compares.
 */
#include "lib/text/diff.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

size_t diff_work_size(size_t n, size_t m)
{
    return (n + 1) * (m + 1) * sizeof(uint32_t);
}

size_t diff_lines(const struct text_line *a, size_t n, const struct text_line *b, size_t m,
                  void *work, struct diff_step *steps)
{
    uint32_t *lcs = work;
    const size_t width = m + 1;
    for (size_t i = n + 1; i-- > 0;) {
        for (size_t j = m + 1; j-- > 0;) {
            uint32_t value = 0;
            if (i < n && j < m) {
                if (text_lines_equal(a[i], b[j], false)) {
                    value = lcs[(i + 1) * width + j + 1] + 1;
                } else {
                    const uint32_t down = lcs[(i + 1) * width + j];
                    const uint32_t right = lcs[i * width + j + 1];
                    value = down > right ? down : right;
                }
            }
            lcs[i * width + j] = value;
        }
    }
    size_t count = 0, i = 0, j = 0;
    while (i < n || j < m) {
        if (i < n && j < m && text_lines_equal(a[i], b[j], false)) {
            steps[count++] = (struct diff_step){DIFF_SAME, i++, j++};
        } else if (j < m && (i == n || lcs[i * width + j + 1] > lcs[(i + 1) * width + j])) {
            /* (On a tie the removal goes first, as diff prints it.) */
            steps[count++] = (struct diff_step){DIFF_ADDED, i, j++};
        } else {
            steps[count++] = (struct diff_step){DIFF_REMOVED, i++, j};
        }
    }
    return count;
}
