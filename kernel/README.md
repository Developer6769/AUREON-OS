# kernel/

What the kernel does once the CPU is set up (`arch/`) and memory is managed
(`mm/`). Start with `main.c`: it brings everything up, in order.

| Path | Contents |
|------|----------|
| `main.c`, `cmdline.c`, `panic.c`, `random.c`, `selftest.c`, `version.h` | Start-up, boot options, panics, random numbers, the faults the tests cause, the version |
| `sched/` | Threads: the scheduler, and wait queues to sleep on |
| `process/` | Programs: processes, system calls, copying to and from their memory, pipes, user accounts, the programs built into the image |
| `fs/` | Files: the VFS, `/proc`, `/dev`, the files there at boot, block devices |
| `net/` | The network stack: ARP to UDP and the services in `net.c`, TCP in `tcp.c` |
| `power/` | ACPI, battery, shutdown and reboot |
| `ui/` | The kernel shell, console, text editor and desktop, and who has the screen |

A system call goes from `process/syscall.c` to the part that does the work.
The parsers and formats these use, with no hardware in them, are in
[`lib/`](../lib/).
