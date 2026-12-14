# AUREON OS

An experimental 64-bit operating system for x86_64, written from scratch in C17
and assembly. It boots through UEFI using the Limine bootloader and is
developed and tested in QEMU.

## Status

**Pre-alpha.** Milestone 0.1 (first boot) is drafted but **has not yet been
built or booted**. The source files exist; the first compile and QEMU run are
pending.

Planned behaviour for 0.1: UEFI firmware → Limine → `kmain()`, which brings up
the COM1 serial port, prints its name and version, checks the boot protocol
revision, and halts safely.

This README describes only what actually exists, and is updated as milestones
are completed and verified.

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
| `arch/x86_64/` | Linker script, port I/O, CPU control |
| `kernel/` | Kernel entry point and version information |
| `drivers/serial/` | 16550 UART (COM1) driver |
| `lib/` | Freestanding runtime support (`memcpy` and friends) |
| `tests/integration/` | QEMU boot test |
| `tools/` | Development scripts |
| `docs/` | Design and build documentation |

## Documentation

- [Building](docs/BUILDING.md)
- [Boot process](docs/BOOT_PROCESS.md)

## Roadmap

| Milestone | Scope | Status |
|-----------|-------|--------|
| 0.1 | First boot, serial output | Drafted, unverified |
| 0.2 | GDT, IDT, exception handling | Planned |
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
