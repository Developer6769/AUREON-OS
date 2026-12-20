# Scheduler measurements

Numbers from `/proc/sched` and `/proc/cpuinfo`, taken in QEMU (TCG, q35,
OVMF) on 2, 4 and 8 virtual CPUs, at commit `8a61df1` and after the change
in section 4. QEMU's TCG emulates the CPUs, so times are QEMU's, not a
real machine's; counts and ratios are what to compare. Nothing here is a
claim about real hardware.

## 1. Method

Each run boots (which runs the SMP self-tests and the seeded stress test,
seed 1, 150 rounds), then:

1. `cat /proc/sched` (phase 1: boot and stress),
2. `sh -c "spin 5 &; ... ; wait"` with one busy program per CPU, five
   seconds each,
3. `cat /proc/sched` again (phase 2), `grep cpu /proc/cpuinfo`.

What is measured, and where it comes from:

| Metric | Source |
|---|---|
| Lock contention | Every ticket lock counts acquisitions and acquisitions that had to wait (`lib/spinlock.h`); `/proc/sched` shows each run queue lock and the thread table's lock |
| Context switches | Per CPU, switches to a thread other than idle |
| Migrations and work stealing | Per CPU, threads stolen from other queues. A thread changes CPU only by being stolen, so steals are the migrations |
| Workload distribution | Per CPU, timer ticks busy and idle; system calls from programs per CPU |
| Scheduling latency | Per CPU, from a thread becoming ready (spawned, woken, unblocked, preempted) to running: average and maximum, in microseconds (TSC, rate measured against the PIT since boot). A sleeper is counted from when its CPU noticed it due, so up to one tick of its wake-up is not included |

The script: boot with `drive.py` (QEMU with a monitor socket, typing the
commands), then read the serial log.

## 2. Results at `8a61df1`

Thread table lock (`sched_lock`), after phase 1:

| CPUs | Taken | Waited | Waited / taken |
|---|---|---|---|
| 2 | 1 552 | 147 | 9 % |
| 4 | 1 554 | 329 | 21 % |
| 8 | 1 507 | 636 | 42 % |

Run queue locks: waits under 1 % of acquisitions on every CPU in every
run (for example 4 CPUs, phase 2: 8/6 087, 11/572, 13/453, 9/410).

Per CPU, 4 CPUs, phase 2 (switches, busy and idle ticks, steals, latency
average and maximum):

| CPU | Switches | Busy | Idle | Steals | Latency avg | Latency max |
|---|---|---|---|---|---|---|
| 0 | 574 | 4 145 | 185 | 45 | 768 µs | 50.1 ms |
| 1 | 187 | 124 | 4 050 | 33 | 288 µs | 7.1 ms |
| 2 | 125 | 118 | 4 056 | 32 | 499 µs | 6.9 ms |
| 3 | 95 | 115 | 4 059 | 27 | 391 µs | 4.0 ms |

System calls from the busy programs spread evenly: on 8 CPUs, 38 679 to
45 116 per CPU; on 4 CPUs, 70 574 to 90 445.

## 3. Findings

1. **The thread table lock is the contended lock, and it gets worse with
   CPUs** (9 % → 42 % waits). Two causes, found by changing one thing at a
   time:
   - every `sched_sleep()` took it to run `reap()`, even with nothing to
     reap. Taking it only when a thread has ended or been killed cut
     acquisitions by about 20 % but hardly changed waits (4 CPUs: 405, 8
     CPUs: 492), so the count was not the problem;
   - `reap()` freed dead threads' stacks and address spaces **while holding
     it**. Freeing a stack unmaps kernel pages, which sends a TLB shootdown
     and waits for every other CPU to answer: the more CPUs, the longer the
     hold. Moving the freeing out of the lock (section 4) is what cut the
     waits.
2. **Run queue locks are not contended** (under 1 %): the per-CPU queues
   of milestone 2 did their job.
3. **CPU 0 is busy almost all the time** (4 145 of 4 330 ticks), and its
   latency maximum is one whole quantum (50 ms, five 10 ms ticks): thread
   0, the kernel shell, waits for the keyboard by halting in its own
   context, so it counts as running, and a thread made ready on CPU 0
   waits for the end of its slice unless another CPU steals it. Not
   changed here: thread 0's waits should become sleeps woken by the
   keyboard interrupt (audit finding A10).
4. **Stealing balances the load**: with one busy program per CPU every CPU
   ended with a share of the system calls within about 20 % of the others,
   from threads that all started on the least loaded CPU at the time.
5. **Latency elsewhere is a few hundred microseconds on average**, with
   maxima of 4 to 23 ms: a thread made ready while another runs waits for
   a steal (an idle CPU's next tick) or for the end of a slice.

## 4. The change, and after

`reap()` now moves a dead thread's stack and address space to a list and
marks its slot free; callers free the list after letting go of the lock
(`free_reaped()`), and `sched_sleep()` reaps only when something may need
it (`reap_wanted`).

| CPUs | Waited / taken before | After | Waits before → after |
|---|---|---|---|
| 2 | 147 / 1 552 (9 %) | 94 / 1 863 (5 %) | −36 % |
| 4 | 329 / 1 554 (21 %) | 257 / 1 904 (13 %) | −22 % |
| 8 | 636 / 1 507 (42 %) | 328 / 1 866 (18 %) | −48 % |

The lock is taken more often (`free_reaped()` takes it briefly per freed
thread), but held for much less time. One run per configuration; the
numbers move by some tens between runs.

## 5. Left

- What waits for the table lock now: `sched_alive()` polled by
  `sched_wait()` and the tests' `wait_ended()` every tick, `sched_wake()`'s
  lookup by id, and spawning. A wait queue for thread exit (audit A10)
  would remove the polling.
- Thread 0 holding CPU 0 while it waits for the keyboard (finding 3).
- No measurement of hold times: only acquisitions and waits are counted.
