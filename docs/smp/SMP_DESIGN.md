# SMP scheduling design

How threads come to run on every CPU, in milestones that are each built
and tested before the next. Written from the code at `0ac878c`; the
current state is in the last section.

## Starting point (read from the code)

- `arch/x86_64/smp.c` starts the APs. Each has its own stack, IST stacks,
  TSS (`cpu_tss[]`), GDT TSS slot and LAPIC, and idles with interrupts on,
  running only work handed to it by `smp_run()` (the boot self-test). The
  LAPIC timer is masked on the APs.
- `kernel/sched/sched.c` has one thread table (`threads[16]`), one `current`,
  one `quantum_left`, one `need_switch`, and `sched_lock`, a ticket
  spinlock taken with interrupts off. The lock is **handed over across
  `context_switch()`**: the thread that switches away holds it, the thread
  switched to lets go of it. `sched_irq_exit()` returns at once on an AP.
- When nothing is ready, `schedule()` lets go of the lock and halts **on
  the stack of the thread that is switching away**, then looks again.
- System calls enter by `INT 0x80`, so the kernel stack comes from the
  running CPU's TSS `rsp0`. `tss_set_kernel_stack()` only ever writes the
  boot CPU's TSS.
- Per-CPU data is found by LAPIC id (`smp_cpu_index()`), never by GS.
- A program has one thread. Its address space is loaded only while that
  thread runs: switching to a kernel thread loads the kernel's CR3 (no lazy
  TLB), and nothing uses PCIDs or global user pages, so a CR3 load drops
  every user translation of the previous program.
- User programs are built with `-mno-sse -mno-80387`; the kernel saves no
  FPU/SSE state, so none needs to move between CPUs.
- Shared kernel state already has locks: heap, vmm, pmm, pipes, process
  table, console, keyboard, mouse, random (spinlocks); network stack and
  VFS tree (mutexes). Lock order: process → sched → heap → vmm → pmm.
- Thread 0 (the kernel shell, the desktop) waits for keys with
  `sti; hlt` loops, relying on keyboard IRQs reaching the CPU it runs on;
  the I/O APIC sends every device IRQ to the boot CPU.

## Milestone 1 (this change): threads and programs on every CPU

Kept: one thread table and one `sched_lock` (a big lock). Changed:

1. **Per-CPU scheduler state.** `struct cpu_sched` per CPU: `current`,
   `idle`, `quantum_left`, `need_switch`, `active`, `switches_in`. Every
   read of "the running thread" disables interrupts around
   `smp_cpu_index()` and the load, so a thread cannot migrate between the
   two.
2. **A thread runs on at most one CPU.** `thread.on_cpu` (CPU index + 1,
   0 when not running) is set for the thread switched to and cleared for
   the one switched from, both under `sched_lock`; `pick_next()` skips
   threads running elsewhere. Because the lock is held until the switch is
   complete, no CPU can pick a thread whose registers are still being
   saved.
3. **An idle thread per CPU.** `schedule()` no longer halts on the
   switching thread's stack: if nothing else is ready it switches to its
   CPU's idle thread, which halts with interrupts on. This closes the
   window in which another CPU could reap (free the stack and address
   space of) a thread that had just exited but whose stack was still in
   use. On the APs the idle thread is the AP's own start-up context; the
   boot CPU's gets a stack like any thread.
4. **Affinity.** `thread.cpu_allowed` (any CPU, or one). Thread 0 is pinned
   to CPU 0 (its `hlt` loops wait for IRQs that go to CPU 0);
   `sched_spawn_on()` pins a new thread. Everything else may migrate: it
   runs wherever a CPU picks it next.
5. **Ticks on every CPU.** Once the boot CPU's LAPIC timer is in use, each
   AP starts its own LAPIC timer at the same count, on the same vector.
   The handler advances the system clock only on CPU 0; on an AP it only
   charges the tick to that CPU's thread. An idle CPU looks for work at
   every tick. With `lapictimer=off` (PIT tick) the APs do not run threads
   and the boot log says so: behaviour on one CPU is unchanged.
6. **Cross-CPU wakeups.** When a thread becomes ready (spawn, `sched_wake`,
   mutex release), an idle CPU allowed to run it is told: its
   `need_switch` is set and it gets an IPI (vector 0x33, already routed to
   `irq_dispatch()`, which calls `sched_irq_exit()`).
7. **Per-CPU kernel stack for ring 3.** `tss_set_kernel_stack()` writes the
   running CPU's TSS.
8. **User-page TLB.** `vmm` records the root each CPU has loaded. Unmapping
   a user page flushes it on every CPU only if another CPU has that space
   loaded, else locally; destroying a space another CPU has loaded panics.
   With one thread per program the remote case cannot happen today; the
   check makes it safe when threads per process arrive.
9. **`panic()`** takes its flag with an atomic exchange, so two CPUs that
   panic at once do not both print and stop each other.

Not in milestone 1: per-CPU run queues (the global table is searched
under the global lock, fine for 16 threads on 4 CPUs), device interrupts
spread over CPUs (all stay on CPU 0), load balancing beyond "an idle CPU
takes the next ready thread".

### Tests

- `sched_smp_self_test()` at boot with more than one CPU (`make test-smp`):
  one thread pinned to each CPU and four unpinned ones, all at once, each
  allocating and freeing heap memory and pages, yielding and sleeping, and
  each starting and waiting for a short-lived child thread. Checks: every
  pinned thread ran only on its CPU, every CPU ran threads, a counter
  under a spinlock lost no increment, every thread and child ended, and
  the heap's allocation count came back. Logs how many unpinned threads
  migrated.
- The `make test-smp` session runs four busy programs at once and reads
  `/proc/cpuinfo`, which now counts, per CPU, thread switches and system
  calls from programs: every AP must show system calls, i.e. ring 3 ran
  there.
- Unchanged and still required: `make test` (one CPU), `make test-faults`,
  `make test-fallback` (PIT tick: APs absent), unit tests.

## Lock order (unchanged, now relied on across CPUs)

`process_lock` → `sched_lock` → heap → vmm → pmm. `smp_tlb_flush()`'s
`shootdown_lock` may be taken under any of them; every lock wait polls for
shootdowns (`smp_poll()`), so a CPU spinning for a lock still answers one.
IPIs are sent with `sched_lock` held; sending takes no lock.

## Later milestones

2. Per-CPU run queues, each with its own lock; the thread table keeps
   identity and lifecycle. Work stealing by idle CPUs. **Done:** see
   [SMP_MILESTONE_2.md](SMP_MILESTONE_2.md).
3. Device interrupts spread over CPUs (I/O APIC destinations, MSI
   address), with the keyboard kept on the CPU that runs thread 0 or
   thread 0's waits turned into sleeps.
4. Threads per process, which makes the remote user-page shootdown path
   live, and then needs a test of it.

## State

Milestone 1 is implemented and tested in QEMU (4 CPUs); not on hardware.

A bug it brought out, fixed with it: `process_spawn()` started a program's
thread and only then, under `process_lock`, filled its slot (standard
input and output, directory). On one CPU the thread could not run before
that; on several, another CPU started it at once, and its first writes
found no slot and went to the console (`echo four cpus | wc` printed
`four` on the screen). A program's thread now takes and lets go of
`process_lock` before anything else; the `test-smp` pipeline step catches
the bug.
