# Testing

This document describes the tests that exist today and how to run them.
Test categories that do not exist yet are listed as planned.

## Summary

| Check | Command | Runs in CI | Status |
|-------|---------|------------|--------|
| Formatting | `make check-format` | Yes | Implemented |
| Build (warnings are errors) | `make` | Yes | Implemented |
| QEMU boot test | `make test` | Yes | Implemented |
| Host-side unit tests | — | — | Planned (first target: `lib/string.c`) |
| Regression tests | — | — | Planned (added with the first fixed bug) |

## Formatting

`make check-format` runs `clang-format --dry-run --Werror` over every kernel
source and header, using the style in `.clang-format`. `make format`
applies the style in place.

## Build

The kernel is compiled with `-Wall -Wextra -Werror` and additional warnings
(see `WARNINGS` in the `Makefile`), so any compiler warning in
project-owned code fails the build. Third-party headers are included with
`-isystem` so their warnings are not reported.

## QEMU boot test

`tests/integration/boot_test.py`, run by `make test`.

The test boots `build/aureon-os.iso` in QEMU (q35 machine, 256 MiB, OVMF
UEFI firmware) with no display and COM1 connected to a pipe, then checks:

1. **Expected output, in order, within 30 seconds:**
   ```
   AUREON OS <version>
   [boot] Limine base revision 6 accepted
   [boot] early initialization complete, halting
   ```
   The name and version are read from `kernel/version.h`, so the test never
   falls out of sync with the kernel.
2. **No fatal errors:** any line containing `FATAL` or `PANIC` fails the
   test immediately.
3. **The kernel stays halted:** after the last line, the VM must still be
   running 2 seconds later. QEMU runs with `-no-reboot`, so a CPU reset,
   such as the triple fault caused by an exception with no IDT, makes QEMU
   exit and the test fail.

The captured serial output is printed and saved to
`build/boot_test_serial.log`. In CI, it is uploaded as part of the
`aureon-os-boot` artifact, together with the ISO and kernel ELF.

Exit status: `0` pass, `1` test failure, `2` setup error (for example, a
missing ISO or firmware file).

### How the test itself was validated

Before it ever ran against the real kernel, the harness was run against a
fake QEMU that prints scripted output. That confirmed that a normal boot
passes and that each failure mode is reported distinctly: a `FATAL` line,
an early VM exit after the last line, a hang (timeout), and a missing
input file.

## Continuous integration

`.github/workflows/ci.yml` runs on every push to `main`, on pull requests,
and on manual dispatch. It uses `ubuntu-24.04`, the same distribution as the
WSL2 development environment, and runs the formatting check, the build and
the boot test, in that order.
