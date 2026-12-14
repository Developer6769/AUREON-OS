# AUREON OS

An experimental 64-bit operating system for x86_64, written from scratch in C17
and assembly. It boots through UEFI using the Limine bootloader and is
developed and tested in QEMU.

## Status

**Pre-alpha. Nothing boots yet.** Work is starting on Milestone 0.1 (first
boot: Limine → C kernel → serial output → safe halt).

This README describes only what actually exists; it is updated as milestones
are completed and verified.

## Roadmap

| Milestone | Scope | Status |
|-----------|-------|--------|
| 0.1 | First boot, serial output | In progress |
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
