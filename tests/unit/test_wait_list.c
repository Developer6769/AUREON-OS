/*
 * tests/unit/test_wait_list.c - The wait queues' list of waiting threads
 * (lib/wait_list.h): order, removal from the middle, adding twice, a full
 * list, taking one and taking all, and a long random run checked against a
 * plain model.
 */
#include "lib/wait_list.h"
#include "unit_test.h"

#include <stdlib.h>

int main(void)
{
    struct wait_list l = WAIT_LIST_INIT;
    uint32_t id = 0, all[WAIT_LIST_CAPACITY];
    CHECK_EQ(!wait_list_take_first(&l, &id), 1); /* nobody waits */
    CHECK_EQ(wait_list_take_all(&l, all), 0);

    /* Oldest first; taking one out of the middle keeps the order. */
    CHECK_EQ(wait_list_add(&l, 5), 1);
    CHECK_EQ(wait_list_add(&l, 7), 1);
    CHECK_EQ(wait_list_add(&l, 9), 1);
    CHECK_EQ(wait_list_add(&l, 7), 1); /* already there: not listed twice */
    CHECK_EQ(l.count, 3);
    CHECK_EQ(wait_list_remove(&l, 7), 1);
    CHECK_EQ(!wait_list_remove(&l, 7), 1); /* gone */
    CHECK_EQ(wait_list_take_first(&l, &id), 1);
    CHECK_EQ(id, 5);
    CHECK_EQ(wait_list_take_first(&l, &id), 1);
    CHECK_EQ(id, 9);
    CHECK_EQ(!wait_list_take_first(&l, &id), 1);

    /* Full: refused, nothing overwritten; taking all empties it in order. */
    for (uint32_t i = 0; i < WAIT_LIST_CAPACITY; i++) {
        CHECK_EQ(wait_list_add(&l, 100 + i), 1);
    }
    CHECK_EQ(!wait_list_add(&l, 999), 1);
    CHECK_EQ(wait_list_add(&l, 100), 1); /* listed already: still fine when full */
    CHECK_EQ(wait_list_take_all(&l, all), WAIT_LIST_CAPACITY);
    for (uint32_t i = 0; i < WAIT_LIST_CAPACITY; i++) {
        CHECK_EQ(all[i], 100 + i);
    }
    CHECK_EQ(l.count, 0);
    CHECK_EQ(wait_list_add(&l, 999), 1); /* room again */
    CHECK_EQ(wait_list_remove(&l, 999), 1);

    /* Random adds, removes and takes against a model: an array of flags
     * and an order counter per id. */
    srand(12345);
    enum { IDS = 24 };
    long order[IDS]; /* 0: not listed; else when it was added */
    for (int i = 0; i < IDS; i++) {
        order[i] = 0;
    }
    long clock = 0;
    for (int step = 0; step < 200000; step++) {
        const uint32_t who = (uint32_t)(rand() % IDS);
        int listed = 0;
        for (int i = 0; i < IDS; i++) {
            listed += order[i] != 0;
        }
        switch (rand() % 4) {
        case 0: {
            const bool ok = wait_list_add(&l, who);
            const bool expect = order[who] != 0 || listed < (int)WAIT_LIST_CAPACITY;
            CHECK_EQ(ok, expect);
            if (ok && order[who] == 0) {
                order[who] = ++clock;
            }
            break;
        }
        case 1:
            CHECK_EQ(wait_list_remove(&l, who), order[who] != 0);
            order[who] = 0;
            break;
        case 2: {
            int oldest = -1;
            for (int i = 0; i < IDS; i++) {
                if (order[i] != 0 && (oldest < 0 || order[i] < order[oldest])) {
                    oldest = i;
                }
            }
            CHECK_EQ(wait_list_take_first(&l, &id), oldest >= 0);
            if (oldest >= 0) {
                CHECK_EQ(id, (uint32_t)oldest);
                order[oldest] = 0;
            }
            break;
        }
        default:
            if (rand() % 50 == 0) { /* now and then, everyone */
                const uint32_t n = wait_list_take_all(&l, all);
                CHECK_EQ(n, (uint32_t)listed);
                for (uint32_t i = 1; i < n; i++) {
                    CHECK_EQ(order[all[i - 1]] < order[all[i]], 1);
                }
                for (int i = 0; i < IDS; i++) {
                    order[i] = 0;
                }
            }
            break;
        }
        CHECK_EQ(l.count <= WAIT_LIST_CAPACITY, 1);
    }
    UNIT_TEST_MAIN_END("wait_list");
}
