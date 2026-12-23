/*
 * drivers/timer/pit.h - The 8253/8254 programmable interval timer.
 *
 * Channel 0 of the PIT is wired to IRQ 0. Programmed as a rate generator, it
 * interrupts at a fixed rate; each interrupt is one tick of the kernel's
 * clock. It is the first source of time the kernel has: the PIT exists on
 * every PC-compatible machine and needs no calibration, because its input
 * clock is fixed (see pit_divisor.h).
 *
 * Reference: Intel 82C54 datasheet; OSDev wiki "Programmable Interval Timer".
 */
#ifndef AUREON_DRIVERS_TIMER_PIT_H
#define AUREON_DRIVERS_TIMER_PIT_H

#include <stdint.h>

/*
 * Program channel 0 to interrupt at the rate closest to `hz` and register
 * the IRQ 0 handler, which unmasks the line. Ticks start once interrupts are
 * enabled. Panics if `hz` is out of range (see pit_divisor_for_hz()) or if
 * called twice.
 */
void pit_init(uint32_t hz);

/* Ticks since interrupts were enabled after pit_init(): the system's
 * clock, whichever timer drives it. */
uint64_t pit_ticks(void);

/* Count one tick, and tell the scheduler: from the PIT's own IRQ, or from
 * another timer (the LAPIC's) set to the same period, which then calls
 * pit_stop_interrupts() so that ticks are not counted twice. */
void pit_count_tick(void);
void pit_stop_interrupts(void);

/* The divisor in use, and the length of one tick in nanoseconds. */
uint32_t pit_divisor(void);
uint64_t pit_tick_length_ns(void);

/* The PC speaker, which channel 2 drives: a square wave of `hz` (silence
 * for a frequency the PIT cannot make), and off. */
void pit_speaker_tone(uint32_t hz);
void pit_speaker_off(void);

#endif /* AUREON_DRIVERS_TIMER_PIT_H */
