/*
 * drivers/timer/pit_divisor.h - Rate arithmetic for the 8253/8254 PIT.
 *
 * The PIT counts down from a 16-bit reload value (the divisor) at a fixed
 * 1.193182 MHz and raises IRQ 0 each time the count runs out. A divisor of
 * 0 means 65536, so the slowest rate is about 18.2 Hz.
 *
 * Pure computation with no hardware access, also compiled into the host-side
 * unit tests (tests/unit/test_pit_divisor.c).
 */
#ifndef AUREON_DRIVERS_TIMER_PIT_DIVISOR_H
#define AUREON_DRIVERS_TIMER_PIT_DIVISOR_H

#include <stdint.h>

/* The PIT's input clock: a third of the NTSC color burst, 14.31818 MHz / 12. */
#define PIT_INPUT_HZ 1193182u

#define PIT_DIVISOR_MIN 1u
#define PIT_DIVISOR_MAX 65536u

#define PIT_NANOSECONDS_PER_SECOND 1000000000ull

/*
 * The divisor whose rate is closest to `hz`, or 0 if no divisor gives a rate
 * within one step of it: `hz` is 0, or slower than PIT_INPUT_HZ / 65536
 * rounds to, or faster than PIT_INPUT_HZ.
 */
static inline uint32_t pit_divisor_for_hz(uint32_t hz)
{
    if (hz == 0 || hz > PIT_INPUT_HZ) {
        return 0;
    }
    /* Round to nearest: (input + hz / 2) / hz, in 64 bits so it cannot wrap. */
    const uint64_t divisor = ((uint64_t)PIT_INPUT_HZ + hz / 2) / hz;
    if (divisor > PIT_DIVISOR_MAX) {
        return 0;
    }
    return (uint32_t)divisor;
}

/* The length of one tick with `divisor` (1 to 65536), in nanoseconds,
 * rounded to nearest. */
static inline uint64_t pit_tick_nanoseconds(uint32_t divisor)
{
    return ((uint64_t)divisor * PIT_NANOSECONDS_PER_SECOND + PIT_INPUT_HZ / 2) / PIT_INPUT_HZ;
}

/* The value to load into the counter: the low 16 bits (65536 becomes 0). */
static inline uint16_t pit_reload_value(uint32_t divisor)
{
    return (uint16_t)divisor;
}

#endif /* AUREON_DRIVERS_TIMER_PIT_DIVISOR_H */
