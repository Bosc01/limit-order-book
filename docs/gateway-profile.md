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

## What happened

Measured on 24 December 2026, all in the same virtual machine. Every run is
saved and in the table, and the load was synthetic.

| change | prediction | outcome |
|---|---|---|
| batch the writes per poll cycle | no clear change | did not help: worse at four load points |
| `sendmmsg` for the feed | a small gain, a few percent | helped: better at every closed-loop count |
| skip the second `recvfrom` | a small gain, 4% at most | not kept: better at 8 and 128 clients, within noise at 32 |
| `epoll` in place of `poll` | no clear change up to 32 clients | not kept: within noise at 32 and 128, worse at 50,000 orders/s offered |

Only `sendmmsg` helped, so there was nothing to combine, and it is the only
one on this branch. The others stay on their own branches.

* **The noise at 32 clients is the weak point.** Another program became busy
  during the noise batch. Its first two runs at 32 clients started with the
  Mac more than 90% idle but with load averages of 15.29 and 14.50, left over
  from that burst, and one of them is the slowest run in the table. I kept
  both, so the noise there is 6.4%. The gain from `sendmmsg` at 32 clients,
  6.5%, is only just above it.
* **The short read may be a real gain that this noise hides.** At 32 clients
  every one of its runs beat every run of the unchanged gateway, but by less
  than the noise. By the rule written beforehand, that is no measurable
  difference. I did not repeat the noise batch to get a smaller limit.
* The open-loop p99 did not measurably improve with any change.

<!-- BEGIN generated: gateway noise=gateway-noise-2026-12-24 gateway-batch-writes-2026-12-24 gateway-sendmmsg-2026-12-24 gateway-short-read-2026-12-24 gateway-event-loop-2026-12-24 -->
| batch | change | load | before | after | change in median | verdict |
|---|---|---|---|---|--:|---|
| `gateway-noise-2026-12-24` | The same commit, built twice. | 1 clients, orders/s | 41,295 (40,968 to 42,901) | 41,580 (40,639 to 44,096) | +0.7% | same code |
| `gateway-noise-2026-12-24` | The same commit, built twice. | 8 clients, orders/s | 152,427 (151,207 to 152,690) | 152,919 (142,952 to 153,340) | +0.3% | same code |
| `gateway-noise-2026-12-24` | The same commit, built twice. | 32 clients, orders/s | 143,644 (37,220 to 156,226) | 152,901 (136,701 to 157,642) | +6.4% | same code |
| `gateway-noise-2026-12-24` | The same commit, built twice. | 128 clients, orders/s | 151,971 (151,644 to 153,405) | 153,805 (152,210 to 154,933) | +1.2% | same code |
| `gateway-noise-2026-12-24` | The same commit, built twice. | 50,000 orders/s offered, p99 | 143.3 us (138.6 us to 1,996.9 us) | 140.3 us (137.8 us to 141.5 us) | -2.1% | same code |
| `gateway-noise-2026-12-24` | The same commit, built twice. | 80,000 orders/s offered, p99 | 109.0 us (108.2 us to 137.6 us) | 112.6 us (109.5 us to 161.5 us) | +3.3% | same code |
| `gateway-noise-2026-12-24` | The same commit, built twice. | 100,000 orders/s offered, p99 | 269.2 us (211.9 us to 279.4 us) | 246.2 us (214.8 us to 283.2 us) | -8.5% | same code |
| `gateway-batch-writes-2026-12-24` | All of a poll cycle's reports sent in one pass. | 1 clients, orders/s | 40,745 (40,310 to 42,191) | 40,329 (39,568 to 40,785) | -1.0% | ranges overlap |
| `gateway-batch-writes-2026-12-24` | All of a poll cycle's reports sent in one pass. | 8 clients, orders/s | 152,408 (152,084 to 152,835) | 151,073 (150,622 to 151,149) | -0.9% | worse |
| `gateway-batch-writes-2026-12-24` | All of a poll cycle's reports sent in one pass. | 32 clients, orders/s | 156,353 (155,416 to 157,472) | 150,212 (150,047 to 150,626) | -3.9% | within noise |
| `gateway-batch-writes-2026-12-24` | All of a poll cycle's reports sent in one pass. | 128 clients, orders/s | 152,587 (151,420 to 153,990) | 149,391 (147,005 to 149,593) | -2.1% | worse |
| `gateway-batch-writes-2026-12-24` | All of a poll cycle's reports sent in one pass. | 50,000 orders/s offered, p99 | 139.9 us (136.9 us to 142.4 us) | 143.9 us (143.1 us to 144.2 us) | +2.9% | worse |
| `gateway-batch-writes-2026-12-24` | All of a poll cycle's reports sent in one pass. | 80,000 orders/s offered, p99 | 108.9 us (108.7 us to 109.6 us) | 114.6 us (113.5 us to 120.2 us) | +5.2% | worse |
| `gateway-batch-writes-2026-12-24` | All of a poll cycle's reports sent in one pass. | 100,000 orders/s offered, p99 | 196.7 us (167.1 us to 219.2 us) | 179.4 us (162.7 us to 209.4 us) | -8.8% | ranges overlap |
| `gateway-sendmmsg-2026-12-24` | Feed datagrams queued and sent once per poll cycle with sendmmsg. | 1 clients, orders/s | 40,603 (40,230 to 41,197) | 42,096 (41,900 to 42,315) | +3.7% | better |
| `gateway-sendmmsg-2026-12-24` | Feed datagrams queued and sent once per poll cycle with sendmmsg. | 8 clients, orders/s | 152,682 (152,301 to 153,016) | 158,605 (157,935 to 159,972) | +3.9% | better |
| `gateway-sendmmsg-2026-12-24` | Feed datagrams queued and sent once per poll cycle with sendmmsg. | 32 clients, orders/s | 157,006 (156,578 to 157,159) | 167,273 (166,687 to 168,168) | +6.5% | better |
| `gateway-sendmmsg-2026-12-24` | Feed datagrams queued and sent once per poll cycle with sendmmsg. | 128 clients, orders/s | 151,569 (150,419 to 153,674) | 161,547 (161,471 to 163,260) | +6.6% | better |
| `gateway-sendmmsg-2026-12-24` | Feed datagrams queued and sent once per poll cycle with sendmmsg. | 50,000 orders/s offered, p99 | 139.4 us (139.0 us to 142.3 us) | 137.5 us (133.7 us to 138.2 us) | -1.4% | within noise |
| `gateway-sendmmsg-2026-12-24` | Feed datagrams queued and sent once per poll cycle with sendmmsg. | 80,000 orders/s offered, p99 | 110.3 us (108.5 us to 126.5 us) | 105.5 us (104.1 us to 109.7 us) | -4.4% | ranges overlap |
| `gateway-sendmmsg-2026-12-24` | Feed datagrams queued and sent once per poll cycle with sendmmsg. | 100,000 orders/s offered, p99 | 175.8 us (152.1 us to 220.3 us) | 143.5 us (132.3 us to 246.1 us) | -18.4% | ranges overlap |
| `gateway-short-read-2026-12-24` | No second recv after a short read. | 1 clients, orders/s | 40,966 (40,734 to 41,264) | 42,102 (40,102 to 43,256) | +2.8% | ranges overlap |
| `gateway-short-read-2026-12-24` | No second recv after a short read. | 8 clients, orders/s | 152,658 (152,027 to 152,980) | 155,960 (154,747 to 156,960) | +2.2% | better |
| `gateway-short-read-2026-12-24` | No second recv after a short read. | 32 clients, orders/s | 156,913 (156,356 to 157,521) | 161,060 (159,674 to 161,888) | +2.6% | within noise |
| `gateway-short-read-2026-12-24` | No second recv after a short read. | 128 clients, orders/s | 153,090 (152,164 to 154,152) | 157,119 (155,154 to 158,619) | +2.6% | better |
| `gateway-short-read-2026-12-24` | No second recv after a short read. | 50,000 orders/s offered, p99 | 139.9 us (139.2 us to 141.5 us) | 139.1 us (137.6 us to 140.2 us) | -0.6% | within noise |
| `gateway-short-read-2026-12-24` | No second recv after a short read. | 80,000 orders/s offered, p99 | 110.0 us (108.1 us to 110.6 us) | 109.4 us (107.2 us to 205.9 us) | -0.5% | within noise |
| `gateway-short-read-2026-12-24` | No second recv after a short read. | 100,000 orders/s offered, p99 | 232.3 us (222.0 us to 242.1 us) | 217.3 us (191.0 us to 745.2 us) | -6.5% | within noise |
| `gateway-event-loop-2026-12-24` | epoll in place of poll. | 1 clients, orders/s | 40,641 (39,726 to 42,526) | 41,496 (41,039 to 44,900) | +2.1% | ranges overlap |
| `gateway-event-loop-2026-12-24` | epoll in place of poll. | 8 clients, orders/s | 152,477 (151,081 to 153,139) | 153,373 (153,274 to 153,705) | +0.6% | better |
| `gateway-event-loop-2026-12-24` | epoll in place of poll. | 32 clients, orders/s | 155,566 (154,623 to 157,416) | 156,012 (154,907 to 157,833) | +0.3% | within noise |
| `gateway-event-loop-2026-12-24` | epoll in place of poll. | 128 clients, orders/s | 153,598 (152,962 to 153,947) | 154,284 (153,898 to 154,641) | +0.4% | within noise |
| `gateway-event-loop-2026-12-24` | epoll in place of poll. | 50,000 orders/s offered, p99 | 140.4 us (138.3 us to 140.9 us) | 144.4 us (141.9 us to 144.9 us) | +2.8% | worse |
| `gateway-event-loop-2026-12-24` | epoll in place of poll. | 80,000 orders/s offered, p99 | 109.2 us (108.3 us to 144.0 us) | 109.6 us (109.1 us to 110.4 us) | +0.4% | within noise |
| `gateway-event-loop-2026-12-24` | epoll in place of poll. | 100,000 orders/s offered, p99 | 229.5 us (164.2 us to 273.4 us) | 154.6 us (142.2 us to 265.5 us) | -32.6% | ranges overlap |

* `gateway-batch-writes-2026-12-24`: does not meet the rule for keeping a change.
* `gateway-sendmmsg-2026-12-24`: meets the rule for keeping a change.
* `gateway-short-read-2026-12-24`: does not meet the rule for keeping a change.
* `gateway-event-loop-2026-12-24`: does not meet the rule for keeping a change.
* `gateway-noise-2026-12-24`: a `ffb2b56`, b `ffb2b56`; Apple, 8 logical CPUs, Linux 6.8.0-142-generic aarch64, virtual machine (apple); host: Apple M5, macOS 27.2.1, Lima 2.2.1 VM with 8 vCPUs and 4 GiB; 5 s per run after 1 s warmup; load average 0.10 to 3.27. Host before each run: CPU idle 90.1% to 95.8%, load average 2.26 to 15.29, AC Power.
* `gateway-batch-writes-2026-12-24`: before `ffb2b56`, batch-writes `3f9b9b7`; Apple, 8 logical CPUs, Linux 6.8.0-142-generic aarch64, virtual machine (apple); host: Apple M5, macOS 27.2.1, Lima 2.2.1 VM with 8 vCPUs and 4 GiB; 5 s per run after 1 s warmup; load average 0.41 to 4.10. Host before each run: CPU idle 90.3% to 95.4%, load average 1.63 to 4.28, AC Power.
* `gateway-sendmmsg-2026-12-24`: before `ffb2b56`, sendmmsg `a7461d9`; Apple, 8 logical CPUs, Linux 6.8.0-142-generic aarch64, virtual machine (apple); host: Apple M5, macOS 27.2.1, Lima 2.2.1 VM with 8 vCPUs and 4 GiB; 5 s per run after 1 s warmup; load average 0.01 to 3.35. Host before each run: CPU idle 90.8% to 95.9%, load average 2.00 to 3.82, AC Power.
* `gateway-short-read-2026-12-24`: before `ffb2b56`, short-read `ad1d404`; Apple, 8 logical CPUs, Linux 6.8.0-142-generic aarch64, virtual machine (apple); host: Apple M5, macOS 27.2.1, Lima 2.2.1 VM with 8 vCPUs and 4 GiB; 5 s per run after 1 s warmup; load average 1.20 to 3.72. Host before each run: CPU idle 90.6% to 95.6%, load average 2.30 to 4.31, AC Power.
* `gateway-event-loop-2026-12-24`: before `ffb2b56`, event-loop `e0a8f77`; Apple, 8 logical CPUs, Linux 6.8.0-142-generic aarch64, virtual machine (apple); host: Apple M5, macOS 27.2.1, Lima 2.2.1 VM with 8 vCPUs and 4 GiB; 5 s per run after 1 s warmup; load average 0.81 to 3.36. Host before each run: CPU idle 91.5% to 95.7%, load average 2.35 to 4.50, AC Power.
* Resting orders after disconnect: 0 in all 350 runs.
<!-- END generated -->

An earlier noise batch, `results/gateway-noise-2026-12-23/`, ran while the
Mac was busy. It is kept, and nothing here is judged by it.
