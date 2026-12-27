# Timer

Milestone 0.6 gives the kernel a clock: a periodic interrupt, the *tick*,
that later drives preemptive scheduling and timeouts.

| Component | Status |
|-----------|--------|
| PIT rate arithmetic (`drivers/timer/pit_divisor.h`) | **Implemented and unit-tested** |
| PIT channel 0 at 100 Hz on IRQ 0 (`drivers/timer/pit.c`) | **Implemented and verified at boot** |
| Sleeping (`sched_sleep`) and timeouts in ticks (TCP, DHCP, DNS) | **Implemented** |
| LAPIC timer, calibrated against the PIT, as the tick (`arch/x86_64/lapic.c`, `kernel/main.c`) | **Implemented and verified at boot** |
| TSC calibration | Planned |

## The PIT

The 8253/8254 *programmable interval timer* exists on every PC-compatible
machine. Its channel 0 counts down from a 16-bit reload value, the
**divisor**, at a fixed 1.193182 MHz, and raises IRQ 0 each time the count
runs out. Because the input clock is fixed, the PIT needs no calibration,
which makes it the natural first time source.

`pit_init(hz)`:

1. picks the divisor closest to the requested rate (see below);
2. writes the command byte `0x34`: channel 0, low byte then high byte,
   mode 2 (*rate generator*, which reloads the count by itself), binary;
3. writes the divisor's low and high bytes to port `0x40`;
4. registers the IRQ 0 handler, which counts ticks, and so unmasks IRQ 0
   (see [INTERRUPTS.md](INTERRUPTS.md)).

The kernel runs it at **100 Hz**: a 10 ms tick, often enough for
scheduling and rarely enough not to matter under emulation.

## Rate arithmetic

`drivers/timer/pit_divisor.h` holds the arithmetic, with no hardware
access, so the host unit tests can check it:

- **`pit_divisor_for_hz(hz)`** rounds `1193182 / hz` to the nearest
  integer. It returns 0 (refused) for 0 Hz, for rates above the input clock,
  and for rates below about 18.2 Hz, which would need a divisor over 65536.
  For 100 Hz: 11931.82, so **11932**.
- **`pit_tick_nanoseconds(divisor)`** is the real length of a tick, rounded
  to the nearest nanosecond: 11932 / 1193182 s = **10000151 ns**, 0.0015 %
  longer than 10 ms. Code that converts ticks to time must use this, not
  the requested rate.
- **`pit_reload_value(divisor)`** is what the counter is loaded with: 65536
  does not fit in 16 bits and is written as 0, which the PIT reads as 65536.

`tests/unit/test_pit_divisor.c` checks the common rates, the limits on both
ends, tick lengths, and that for every rate from 19 Hz to 20 kHz no
neighbouring divisor would have been closer (59962 checks). Replacing the
rounding with truncating division on purpose made 10015 of them fail.

## Verification at boot

After the bootloader's memory is reclaimed, boot sets up the LAPIC, starts
the PIT, checks that IRQ 0 is the only unmasked PIC line (masks `0xfffe`),
enables interrupts with `STI` and checks `RFLAGS.IF`. Then it waits until
10 ticks have arrived:

```
[pit] channel 0 at 100 Hz: divisor 11932, tick 10000151 ns, IRQ 0 unmasked
[pit] self-test: 10 ticks received with interrupts enabled
```

The wait polls the tick counter with `PAUSE` rather than halting with
`HLT`: if the timer never fires, `HLT` would never return, and the boot
would hang without saying why. Instead the wait gives up after 2³⁴ TSC
cycles (over 5 seconds at 3 GHz) and panics:

```
[panic] KERNEL PANIC: timer self-test: the timer interrupts stopped or never started
```

That is exactly what happened on the first boot of this code, before the
LAPIC's `LINT0` input was unmasked (see [INTERRUPTS.md](INTERRUPTS.md)).
Removing the PIC's end of interrupt on purpose fails the same way: the PIC
then delivers only the first tick.

The fault-injection cases run after the timer has started, but each one
disables interrupts first: a tick arriving on a nearly full stack would
fault somewhere else than the case expects.

## Known limitations

- **Time is counted in ticks** (10 ms); wall-clock time comes from the RTC
  (`drivers/rtc/`), read when asked, not kept in step with the tick.
- **The PIT starts the clock, the LAPIC timer keeps it.** After ACPI, the
  LAPIC timer is measured over 10 PIT ticks (divide by 16) and set,
  periodic, to the same period as the PIT's tick (10000151 ns), on vector
  0x30; then the PIT's IRQ 0 is masked. `pit_ticks()` stays the clock
  everything reads. Measured over only 100 ms, the period can be off by a
  few parts in 10^4; `lapictimer=off` on the command line keeps the PIT.
- **The TSC bound in the self-test assumes the TSC runs.** It is only a
  safety net against a hang; the TSC rate is not measured.
