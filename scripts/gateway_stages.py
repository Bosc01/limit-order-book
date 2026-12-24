#!/usr/bin/env python3
"""Gateway time by stage, from the folded stacks of a perf recording.

  scripts/gateway_stages.py PERF.folded [CPU.txt]

Each sample goes to the stage of its innermost frame that names one, so a
send made while publishing the feed is feed time, not matching time. Kernel
work done on the way out of a loopback send, including TCP receive
processing for the peer, belongs to that send. Samples in which no frame
names a stage are reported as "other", never spread over the rest. With the
CPU.txt that gateway_profile.sh writes, it also prints CPU time per order:
the gateway's CPU seconds over the orders it answered, times the share.
"""
import collections
import re
import sys

STAGES = [
    ("feed (UDP)", r"udp|icmp|send_datagram|publish_book|on_trade|top_levels|on_cancel|"
                   r"^(__)?(libc_)?send(to|mmsg)$"),
    ("send (TCP)", r"tcp_sendmsg|send_exec|queue_send|flush_outbox|^(__)?(libc_)?send$"),
    ("receive (TCP)", r"tcp_recvmsg|sock_recvmsg|sys_recvfrom|^(__)?(libc_)?recv(from)?$"),
    # Whole names only: pollwake and __napi_poll run inside a send.
    ("wait (poll)", r"^(do_sys_poll|do_poll|do_pollfd|tcp_poll|sock_poll|ep_poll|"
                    r"do_epoll_wait|do_epoll_ctl|\w*sys_p?poll|\w*sys_epoll_\w+|"
                    r"(__)?(libc_)?p?poll|epoll_(p?wait|ctl))$"),
    ("decode", r"FrameBuffer|decode_|peek_type"),
    ("order id map", r"OrderIds"),
    ("matching", r"\blob::|submit_status"),
]
STAGES = [(name, re.compile(rx)) for name, rx in STAGES]


# Template and parameter lists name other stages' types, so drop them.
def bare(frame):
    frame = frame.replace("(anonymous namespace)", "").replace("->", "")
    while True:
        cut = re.sub(r"<[^<>]*>|\([^()]*\)", "", frame)
        if cut == frame:
            return re.sub(r"_\[[ki]\]$", "", frame).strip()
        frame = cut


def stage(frames):
    for frame in reversed(frames):
        name = bare(frame)
        for label, rx in STAGES:
            if rx.search(name):
                return label
    return "other"


def main(folded, cpu=None):
    counts, icmp = collections.Counter(), 0
    for line in open(folded):
        stack, _, n = line.rstrip("\n").rpartition(" ")
        if not stack:
            continue
        frames = stack.split(";")[1:]  # the first field is the process name
        counts[stage(frames)] += int(n)
        icmp += int(n) if any("icmp" in f for f in frames) else 0
    total = sum(counts.values())
    if total == 0:
        sys.exit(f"{folded}: no samples")

    us = None
    if cpu:
        text = open(cpu).read()
        used = re.search(r"gateway_cpu_s user=([\d.]+) sys=([\d.]+)", text)
        orders = int(re.search(r"total_ops=(\d+)", text).group(1))
        us = 1e6 * (float(used.group(1)) + float(used.group(2))) / orders
    print("| stage | samples | share |" + (" CPU us per order |" if us else ""))
    print("|---|--:|--:|" + ("--:|" if us else ""))
    for label in [s for s, _ in STAGES] + ["other"]:
        share = counts[label] / total
        print(f"| {label} | {counts[label]} | {100 * share:.1f}% |"
              + (f" {share * us:.2f} |" if us else ""))
    print(f"| total | {total} | 100.0% |" + (f" {us:.2f} |" if us else ""))
    print(f"\nSamples under ICMP handling, already counted above: {icmp}.")


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    main(*sys.argv[1:])
