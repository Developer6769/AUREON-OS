# SMP milestone 2: per-CPU run queues

Design for the scheduler's second SMP milestone. It builds on
[SMP_DESIGN.md](SMP_DESIGN.md) (milestone 1: threads on every CPU) and was
written from the code at `f093a4a`, with the numbers below measured on it.

## 1. Existing scheduler design (milestone 1)

`kernel/sched/sched.c`:

- **One thread table**, `threads[16]`, for identity and lifecycle: id,
  name, state (`UNUSED`, `READY`, `SLEEPING`, `BLOCKED`, `DEAD`), stack,
  address space, kill flags, the mutex it waits for.
- **Per-CPU state** (`struct cpu_sched`): `current`, an `idle` thread,
  `quantum_left`, `need_switch`, `active`, a round-robin `cursor`, counters.
- **No run queue.** `pick_next()` scans all 16 slots from the CPU's cursor
  for a `READY` thread that is not running elsewhere (`on_cpu == 0`) and may
  run here (`cpu_allowed`); `wake_sleepers()` scans all 16 for due
  sleepers first. Thread 0 is pinned to CPU 0.
- **One lock**, `sched_lock`, guards all of it and is held across
  `context_switch()`, released by the thread switched to.
- **Ticks:** every CPU's LAPIC timer calls `sched_tick()`; only CPU 0's
  advances the clock. An idle CPU sets `need_switch` at every tick, so it
  looks for work 100 times a second.
- **Interrupt exit:** `sched_irq_exit()` takes `sched_lock` on every
  interrupt, on every CPU, to look at `need_switch`.
- **Wake-ups:** a thread made ready (spawn, `sched_wake`, mutex release)
  sends an IPI to one idle CPU that may run it.
- **Mutexes** have no lock of their own: `sched_lock` guards their state
  and their waiters (threads `BLOCKED` with `waiting_for == m`).

## 2. Locking analysis

Who takes `sched_lock`, and how often (per CPU, at 100 Hz ticks):

| Path | Frequency | Hold time |
|---|---|---|
| `sched_tick()` | every tick, every CPU | a few stores |
| `sched_irq_exit()` | every interrupt, every CPU (ticks, IPIs, devices) | a load, or a full `schedule()` |
| `schedule()` from an idle CPU's tick | every tick on every idle CPU | two 16-slot scans |
| `schedule()` on quantum end, sleep, block, exit, yield | per switch | two scans, a context switch |
| spawn, `sched_wake`, `sched_kill`, `sched_alive`, `sched_list`, mutexes | per call | a scan or less; `reap()` (in spawn and sleep) may free stacks, which sends TLB shootdowns and waits for every CPU |

Lock order (unchanged): `process_lock` → `sched_lock` → heap → vmm → pmm;
`shootdown_lock` under any of them, and every lock wait answers
shootdowns.

Correctness rests on three facts that any new design must keep:

1. A thread's registers are saved before any other CPU can pick it: the
   lock that guards picking is held from the decision to switch until the
   switch is complete.
2. A thread that blocks or sleeps cannot be woken between "I am blocking"
   and "I have switched away" in a way that lets two CPUs run it.
3. A dead thread's stack and address space are freed only after it has
   switched away for good (`on_cpu == 0`, checked under the lock).

## 3. Contention analysis (measured)

`/proc/sched` (new) reports per CPU the switches and busy/idle ticks, and
the lock's acquisitions and how many of them waited (a ticket lock counts
`acquired` and `contended` under itself). QEMU 4 and 8 CPUs, TCG, boot
then idle, then four `spin 5` programs at once:

| CPUs | Phase | Lock taken | Waited | Rate |
|---|---|---|---|---|
| 4 | boot + idle, 26 s | 17 110 | 1 009 (5.9 %) | ~660/s |
| 4 | 4 programs, ~20 s | +19 828 | +946 (4.8 %) | ~990/s |
| 8 | boot + idle, 26 s | 30 307 | 7 641 (25 %) | ~1 170/s |
| 8 | 4 programs, ~20 s | +37 344 | +9 866 (26 %) | ~1 870/s |

Readings:

- The rate grows with the number of CPUs, not with the work: an idle CPU
  takes the lock twice per tick (`sched_tick`, then `schedule()` from
  `sched_irq_exit`), plus once per other interrupt.
- Waits go from 5 % to 25 % between 4 and 8 CPUs, with the system idle:
  the idle CPUs contend with each other for nothing.
- Busy CPUs hardly touch the lock (a quantum is 5 ticks).

(QEMU's TCG runs the virtual CPUs in turn, so these are counts and ratios,
not timings; they are not a claim about hardware.)

## 4. Proposed architecture

Two steps, each a commit of its own, built and tested before the next.

### Step A: take the global lock off the per-tick paths

- `sched_tick()` takes no lock: everything it touches (`current->ticks`,
  `quantum_left`, the CPU's counters, `need_switch`) belongs to this CPU,
  and interrupts are off.
- `sched_irq_exit()` reads this CPU's `need_switch` first and takes the
  lock only if it is set. A setter on another CPU writes it under the lock
  and then sends an IPI, whose own interrupt exit sees it.
- An idle CPU sets `need_switch` at a tick only if there may be work: a
  global count of ready threads not running (`ready_count`, changed under
  the lock, read without it) is above zero, or the earliest sleeper's wake
  tick (`next_wake`, the same) has come. Waking a thread already sends an
  IPI to an idle CPU, so nothing waits longer than before.

Expected effect: an idle CPU takes the lock only when there is something
to do. Measured after the change, in the same runs.

### Step B: per-CPU run queues, work stealing, placement

- **Run queue per CPU** (`struct run_queue`): its own spinlock, a FIFO of
  ready threads that are not running (linked through the thread), its
  length, and the CPU's sleepers. `pick_next()` takes the head of its own
  queue: no scan of the table.
- **A thread's home CPU** (`thread.cpu`): the queue it is on, or will be
  put on when it becomes ready. Its state changes under that queue's lock.
  It changes only while the thread is not running and with both queues'
  locks held.
- **Switching** holds only the CPU's own queue lock across
  `context_switch()` (fact 1, per CPU). The thread switched away from goes
  to the back of the same queue if still ready.
- **Blocking and sleeping** set the state under the own queue lock, which
  is then held through the switch, so a waker (which takes the sleeper's
  queue lock) waits until the switch is complete (fact 2).
- **Mutexes** get a spinlock of their own for their state; the waiters'
  states change under their queue locks (order: mutex, then queue).
- **Work stealing:** a CPU whose queue is empty, before going idle, tries
  the longest other queue with a *try-lock* (no lock order to break) and
  moves the first thread there that may run on it. Pinned threads are
  never moved.
- **Placement:** a new or woken thread goes to an idle CPU allowed to run
  it, else the shortest allowed queue, else its home; the target is told
  with an IPI if it is idle.
- **The thread table** keeps identity and lifecycle under `sched_lock`
  (now the table lock): spawn's slot, `find`, `reap`, `list`, kill flags.
  Order: process → table → mutex → queues (by CPU index) → heap → vmm →
  pmm. `reap()` frees a dead thread once its queue lock shows it is not
  running (fact 3).
- **Statistics:** per CPU, queue length, steals, threads placed on it, and
  each queue lock's acquisitions and waits, in `/proc/sched`.

Not in this milestone: priorities, sleeping in a timer wheel, tickless
idle, NUMA. With 16 threads a FIFO per CPU is enough.

## 5. Migration strategy

1. Statistics and `/proc/sched` (no behaviour change); measure.
2. Step A; measure; all tests.
3. Step B in one change to `kernel/sched/sched.c` (the queue is either the
   source of truth or not; a half-way state would need both), keeping
   every exported function's contract (`sched.h`), so nothing outside the
   scheduler changes. All tests, the new ones included.
4. Documentation: ARCHITECTURE, SMP_DESIGN, this file's results.

## 6. Test plan

- Existing: unit tests (the spinlock test now also checks the counters),
  `make test` (one CPU), `make test-fallback` (APs idle), `make
  test-faults`, `make test-smp` (4 CPUs: the SMP self-test, four programs
  at once, system calls from programs on every CPU).
- New `make test-smp8`: the same session on 8 CPUs.
- The SMP self-test grows with Step B: more free threads than CPUs, so
  queues fill and stealing must happen; it checks that every thread ended,
  no locked increment was lost, pinned threads never moved, heap memory
  came back, and reports steals and migrations.
- A cross-CPU process and memory stress in the session: several programs
  that allocate (`memtest` alone after a concurrent load) and spawn
  (`sh` pipelines) at once.
- Mutation checks on the key properties: stealing a pinned thread, and
  waking a thread without its queue lock, must each make a test fail.

## 7. Risks and rollback

| Risk | Mitigation |
|---|---|
| A lost wake-up (a thread blocked for good) | Facts 1-3 above, kept by holding the queue lock through the switch; the self-test's blocking and sleeping threads would hang, and its 30 s deadline panics |
| Two CPUs running one thread | `on_cpu` checked under the queue lock at every pick; the pinned-thread check in the self-test; a panic if a picked thread is already running |
| Deadlock from lock order | One documented order; stealing only with a try-lock; the existing "lock taken twice on one CPU" panic |
| Starvation of pinned threads behind long queues | FIFO per queue, quantum preemption unchanged |
| Single-CPU behaviour changes | `make test` and `make test-fallback` unchanged and required |

Rollback: each step is one commit; `git revert` of step B returns to step
A's global list with nothing else to undo, since `sched.h` does not
change.

## 8. Results

**Step A** (same runs as section 3):

| CPUs | Phase | Lock taken | Waited | Before |
|---|---|---|---|---|
| 4 | boot + idle | 3 273 | 234 (7 %) | 17 110 / 1 009 |
| 4 | 4 programs | +2 955 | +32 (1 %) | +19 828 / +946 |
| 8 | boot + idle | 3 403 | 344 (10 %) | 30 307 / 7 641 |
| 8 | 4 programs | +3 290 | +21 (0.6 %) | +37 344 / +9 866 |

Lock acquisitions fall 5-11 times, and waits under load 30-450 times; the
count no longer grows with idle CPUs. Also in step A: a preempted thread
that is still ready is offered to an idle CPU at once (`kick`), as a woken
one already was. All tests pass (format, 47 unit suites, `test`,
`test-fallback`, `test-smp`, 22 fault boots).

**Step B** (per-CPU run queues), as built, and where it differs from
section 4:

- A thread's queue is its `cpu` field (its home), and a CPU picks by
  scanning the 16 slots for its own ready threads. With 16 threads a list
  would save nothing; the lock split is what counts. (shortcut: a scan of
  the table, until `SCHED_MAX_THREADS` grows past a few dozen.)
- Mutexes share one `mutexes_lock` rather than a lock each: it is never
  held across a switch, so it is short.
- Placement: a new free thread goes to the active CPU with the fewest
  ready threads; a woken one stays home, and `kick()` tells its home CPU
  if idle, else another idle CPU, which steals it.
- `/proc/sched` shows per CPU: switches, busy and idle ticks, steals,
  threads queued, and the queue lock's acquisitions and waits; then the
  table lock's.

Measured, the same `spin 5` load (six programs):

| CPUs | Queue locks: waits / taken | Table lock: waits / taken | Steals |
|---|---|---|---|
| 4 | 5 / 5 085 | 48 / 730 | 28 |
| 8 | 5 / 5 468 | 84 / 984 | 57 |

The self-test reports 13-22 steals on 4 CPUs. Mutation check: letting
`steal()` take pinned threads panics the SMP self-test ("placement
failure") at boot.
