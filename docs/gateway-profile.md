# Why the gateway levels off

Written before any change to the gateway. The profiles are of commit
`93cb3c7` and `a5718ab`, whose gateway code is the same as `49192f7`.

## Conditions

Ubuntu 24.04 (Linux 6.8, aarch64) in a Lima virtual machine with 8 vCPUs on
an Apple M5, not real Linux hardware. The Mac was on battery and not idle:
other programs were running, and how busy they kept it was not saved. The VM exposes
no hardware counters, so `perf` samples on a timer (`cpu-clock`, 999 Hz). A
timer cannot fire while the kernel has interrupts off. That time is charged
to the instruction that turns them back on, so read the kernel's wakeup cost
below as a region and not as one function.

Everything is in `results/gateway-profile-2026-12-23/`, made by
`scripts/gateway_profile.sh` with a 1 s warmup and a 4 s window. Each has a
flame graph (`flame.svg`), its folded stacks, CPU time, and system call
counts. CPU time comes from a pass with no profiler attached.

## Is the client the limit?

No. The load is closed loop, with one order in flight per client, so this
had to be checked first.

| load | gateway CPU, cores | all clients' CPU, cores | orders/s |
|---|--:|--:|--:|
| 8 clients | 0.99 | 0.75 | 134,381 |
| 32 clients | 0.97 | 0.82 | 110,872 |
| 32 clients, feed subscriber running | 0.98 | 0.78 | 93,033 |

The gateway is one thread and it is using its whole core, while the clients
together use less than one of the other seven. Throughput levels off because
each order costs the gateway 7.35 to 11.75 us of CPU, and one thread cannot
exceed the inverse of that however many clients wait.

These rates are more than double those in `results/gateway_load.md`, from
the same VM configuration in October. I have not found out why, so nothing
here is compared with that file.

## Where the time goes

Share of samples and CPU time per order:

| stage | 8 clients | 32 clients | 32 clients, subscriber |
|---|--:|--:|--:|
| receive (TCP) | 8.0%, 0.59 us | 8.0%, 0.69 us | 7.2%, 0.85 us |
| decode | 0.1%, 0.01 us | 0.1%, 0.01 us | 0.0%, 0.00 us |
| order id map | 4.8%, 0.36 us | 5.7%, 0.49 us | 5.2%, 0.61 us |
| matching | 0.6%, 0.05 us | 1.2%, 0.10 us | 0.8%, 0.09 us |
| feed (UDP) | 25.4%, 1.87 us | 26.2%, 2.28 us | 33.8%, 3.97 us |
| send (TCP) | 56.5%, 4.15 us | 55.7%, 4.84 us | 50.6%, 5.94 us |
| wait (poll) | 2.2%, 0.16 us | 1.0%, 0.09 us | 0.9%, 0.11 us |
| other | 2.2%, 0.16 us | 2.1%, 0.19 us | 1.6%, 0.18 us |

System calls per order, from `strace -c` at 32 clients: 2.31 `sendto`, 2.00
`recvfrom`, 0.03 `ppoll`. One `sendto` is the exec report. The other 1.31
are feed datagrams: a book snapshot for every order and one per trade.

* **Waking the client is the largest single cost.** Over loopback the TCP
  send runs the receiver's side of the stack as well, and 36.0% of all
  samples at 32 clients are in the scheduler waking the client thread that
  was blocked on that report. With a subscriber, waking it for feed
  datagrams takes another 14.7%. In a VM a wakeup may also involve the
  hypervisor, so this share may be smaller on real hardware.
* **The feed is second**, at about a quarter of the time. With no subscriber,
  each datagram goes to a closed port and the kernel builds an ICMP error for
  it: 218 of the 3,117 samples, 7.0%. The load test does pay for that, but a
  subscriber costs more than it saves.
* **The second `recvfrom` of each order returns nothing.** The loop reads
  until the kernel says EAGAIN.
* **The engine is not the limit.** Matching is about 1%. The gateway's map
  from client ids to engine ids costs several times as much as matching.

## Hypothesis

The plateau is the CPU cost of about 4.3 socket calls per order on one
thread, most of it inside two sends. Only a change that removes send work or
wakeups can move it far. Predictions, one per planned change:

1. **Batch the writes per poll cycle: no clear change.** The gateway already
   sends each connection's reports once per cycle, and a closed-loop client
   has one report per cycle. Moving all sends to the end of the cycle
   reorders them and removes none.
2. **`sendmmsg` for the feed: a small gain, a few percent.** It saves entries
   to the kernel, but each datagram still crosses the whole UDP stack.
3. **Skip the second `recvfrom` after a short read: a small gain, 4% at
   most**, about half of the receive stage.
4. **`epoll`: no clear change up to 32 clients**, where `poll` is 1.0% to
   2.2% of the time. It could show at 128, which was not profiled.

The rule for keeping a change is the one this repo already uses: every run
must beat every run of the version before it. Here that must hold at 8, 32,
and 128 clients, and no load point may be worse by the same test. The
open-loop rates are 50,000, 80,000, and 100,000 orders/s, fixed now.

## How each change is judged

Written on 24 December 2026, before any of the runs it covers.

* Each batch alternates two builds, 5 runs each at 1, 8, 32 and 128
  closed-loop clients, then at 50,000, 80,000 and 100,000 orders/s offered
  by 32 clients. Runs last 5 s after a 1 s warmup, against a fresh gateway.
  One build of the client drives every version.
* A batch starts only when the Mac is on AC power, at least 90% idle, with a
  1-minute load average of at most 3: the limits of
  `scripts/quiet_baseline.sh`. CPU idle, load average, and power source are
  saved before every run. A later run waits until the Mac is 90% idle again,
  but its load average is only recorded, since the batch itself raises it.
* The first batch is the unchanged gateway against itself. The gap between
  its two medians at a load point is the noise there. A change in the median
  no larger than that is reported as no measurable difference.
* A larger change counts as better or worse only if the two ranges do not
  overlap: every run of one build beats every run of the other.
* A change helped if it is better at 8, 32 and 128 clients and worse at no
  load point. Only changes that helped are combined.
