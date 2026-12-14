# AUREON OS

[![CI](https://github.com/Developer6769/AUREON-OS/actions/workflows/ci.yml/badge.svg)](https://github.com/Developer6769/AUREON-OS/actions/workflows/ci.yml)

An experimental 64-bit operating system for x86_64, written from scratch in C17
and assembly. It boots through UEFI using the Limine bootloader and is
developed and tested in QEMU.

## Status

**Milestone 0.1 (first boot) is complete; Milestone 0.2 (CPU foundations) is
in progress.** AUREON OS boots through UEFI firmware and Limine into its own
C kernel, which:

- initializes the COM1 serial port, with a loopback self-test;
- prints its name and version;
- verifies that the bootloader accepted the Limine boot protocol revision it
  requested;
- installs its own GDT (kernel and user segments) and verifies, by reading
  the CPU's segment registers back, that it is in effect;
- installs a TSS with dedicated stacks for the double fault, NMI and machine
  check handlers, and confirms that the CPU accepted it;
- halts the CPU safely.

Serial output from QEMU:

```
AUREON OS 0.1.0-dev
[boot] Limine base revision 6 accepted
[gdt] loaded: cs=0x08 ds=0x10 es=0x10 fs=0x10 gs=0x10 ss=0x10
[tss] loaded: tr=0x28 type=busy
[boot] early initialization complete, halting
```

This is verified automatically on every push: CI runs host-side unit tests,
builds the kernel and boots it in QEMU (see [docs/TESTING.md](docs/TESTING.md)).

### Known limitations

- Tested only in QEMU (q35 + OVMF). Not tested on real hardware.
- UEFI boot only; legacy BIOS boot is not supported.
- No IDT yet: any CPU exception triple-faults and resets the machine. (The
  TSS stacks that the exception handlers will use are already in place.)
- No guard pages around kernel stacks until virtual memory exists.
- Serial output only (COM1, polled); no framebuffer output.

## Quick start

Requires Linux or WSL2 (Ubuntu 24.04). See [docs/BUILDING.md](docs/BUILDING.md)
for the full setup.

```bash
make          # build build/aureon-os.iso (fetches Limine on first run)
make run      # boot in QEMU; serial output appears in the terminal (Ctrl-A X quits)
make test     # boot in QEMU and verify the expected serial output
```

## Source layout

| Path | Contents |
|------|----------|
| `boot/` | Limine bootloader configuration |
| `arch/x86_64/` | Linker script, GDT, TSS, port I/O, CPU control |
| `kernel/` | Kernel entry point and version information |
| `drivers/serial/` | 16550 UART (COM1) driver |
| `lib/` | Freestanding runtime support (`memcpy` and friends, hex formatting) |
| `tests/unit/` | Host-side unit tests |
| `tests/integration/` | QEMU boot test |
| `tools/` | Development scripts |
| `.github/workflows/` | CI pipeline |
| `docs/` | Design and build documentation |

## Documentation

- [Building](docs/BUILDING.md)
- [Boot process](docs/BOOT_PROCESS.md)
- [Descriptor tables and interrupts](docs/INTERRUPTS.md)
- [Testing](docs/TESTING.md)

## Roadmap

| Milestone | Scope | Status |
|-----------|-------|--------|
| 0.1 | First boot, serial output | **Done** |
| 0.2 | GDT, IDT, exception handling | In progress (GDT, TSS done) |
| 0.3 | Physical memory manager | Planned |
| 0.4 | Virtual memory, paging | Planned |
| 0.5 | Kernel heap | Planned |
| 0.6 | Timer, framebuffer, keyboard, PCI | Planned |
| 0.7 | Threads, scheduler, synchronization | Planned |
| 0.8 | User mode, system calls | Planned |
| 0.9 | VFS, initramfs | Planned |
| 0.10 | Init, shell, utilities | Planned |
| 0.11 | Networking, hardening | Planned |
| 1.0 | Experimental release | Planned |

## License

AUREON OS is released under the [MIT License](LICENSE).

Third-party components fetched at build time keep their own licenses:
Limine (BSD-2-Clause) and limine-protocol (0BSD). They are not part of this
repository.
