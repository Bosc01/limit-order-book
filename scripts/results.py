#!/usr/bin/env python3
"""Summaries and README tables from the benchmark's JSON runs.

  scripts/results.py summary results/BATCH   medians and spread of one batch
  scripts/results.py readme [--check]        rewrite the generated blocks in
                                             README.md, docs/benchmarks.md
                                             and docs/gateway-profile.md;
                                             --check only reports whether
                                             they are stale

A batch directory holds NAME-I.json runs written by scripts/bench_report.sh,
builds.txt (name, engine, and commit of each entry), and optionally
notes.txt (an entry name, a space, then a description of that entry). A
gateway batch, from scripts/gateway_load.sh, holds gateway.jsonl and
machine.json in place of the NAME-I.json files.
Every number between "BEGIN generated" and "END generated" in those files
comes from these files.
"""
import json
import math
import pathlib
import re
import statistics
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
KINDS = ["all", "limit", "market", "cancel", "modify"]
UNTIMED, TIMED = "untimed_throughput_ops_per_s", "throughput_ops_per_s"


class Entry:
    def __init__(self, name, engine, commit, runs, note):
        self.name, self.engine, self.commit = name, engine, commit
        self.runs, self.note = runs, note

    def values(self, key):
        return [r[key] for r in self.runs]

    def lat(self, kind, field):
        return statistics.median(r["latency"][kind][field] for r in self.runs)

    def allocs_zero(self):
        return sum(1 for r in self.runs if r["heap_allocations"] == 0)


def batch_dir(batch):
    p = pathlib.Path(batch)
    return p if p.is_dir() else ROOT / "results" / batch


def load(batch):
    d = batch_dir(batch)
    notes = {}
    if (d / "notes.txt").exists():
        for line in (d / "notes.txt").read_text().splitlines():
            name, _, text = line.partition(" ")
            if name:
                notes[name] = text.strip()
    entries = []
    for line in (d / "builds.txt").read_text().splitlines():
        name, engine, commit = line.split()
        files = [f for f in d.glob(f"{name}-*.json")
                 if re.fullmatch(rf"{re.escape(name)}-\d+\.json", f.name)]
        files.sort(key=lambda f: int(f.stem.rsplit("-", 1)[1]))
        runs = [json.loads(f.read_text()) for f in files]
        if not runs:
            sys.exit(f"{d}: no runs for entry {name}")
        entries.append(Entry(name, engine, commit, runs, notes.get(name, "")))
    return entries


# Figures are truncated toward zero, never rounded away from it, so a table
# cannot overstate a throughput or a difference.
def down(x, places):
    nudge = 1e-9 if x >= 0 else -1e-9
    return f"{math.trunc(x * 10 ** places + nudge) / 10 ** places:.{places}f}"


def signed(x, places):
    s = down(abs(x), places)
    return s if float(s) == 0 else ("-" if x < 0 else "+") + s


def mops(x):
    return down(x / 1e6, 2 if x < 1e6 else 1)


def med_range(xs):
    return f"{mops(statistics.median(xs))} ({mops(min(xs))} to {mops(max(xs))})"


def delta(base, cand):
    b, c = statistics.median(base.values(UNTIMED)), statistics.median(cand.values(UNTIMED))
    return 100.0 * (c - b) / b


# Conservative on purpose: a change counts only when every run of one side
# beats every run of the other. Overlapping ranges are reported as such.
def verdict(base, cand):
    b, c = base.values(UNTIMED), cand.values(UNTIMED)
    if min(c) > max(b):
        return "faster, ranges do not overlap"
    if max(c) < min(b):
        return "slower, ranges do not overlap"
    return "no clear change, ranges overlap"


# An attempt counts only when its unchanged "before" build ran at the speed
# the baseline batch recorded: a slowed machine moves both builds and hides
# any difference. The check reads only the before entry, never the after.
VALID_BAND = 0.10


def validity(baseline, base):
    ref = statistics.median(baseline.values(UNTIMED))
    off = (statistics.median(base.values(UNTIMED)) - ref) / ref
    return None if abs(off) <= VALID_BAND else f"{100.0 * off:+.0f}% from the baseline"


def loads(entries):
    xs = [r["machine"]["load_average"][0] for e in entries for r in e.runs]
    if min(xs) == max(xs):
        return f"{xs[0]:.2f}"
    return f"{min(xs):.2f} to {max(xs):.2f}"


def summary(batch):
    entries = load(batch)
    r0 = entries[0].runs[0]
    m, b = r0["machine"], r0["build"]
    print(f"{batch_dir(batch)}: {len(entries[0].runs)} runs per entry, seed {r0['seed']}, "
          f"{r0['measured_ops']:,} measured ops after {r0['warmup_ops']:,} warmup")
    print(f"machine: {m['cpu']}, {m['cores']}, {m['os']}")
    print(f"build: {b['compiler']}, {b['build_type']}, flags {b['flags']}")
    print(f"timer resolution: {r0['timer']['resolution_ns']} ns; "
          f"load average at run start: {loads(entries)}")
    print()
    print(f"{'entry':10} {'engine':6} {'commit':14} {'untimed Mops/s':22} "
          f"{'timed Mops/s':22} {'mean':>6} {'p50':>4} {'p99':>4} {'p99.9':>5}  zero-alloc runs")
    for e in entries:
        print(f"{e.name:10} {e.engine:6} {e.commit:14} {med_range(e.values(UNTIMED)):22} "
              f"{med_range(e.values(TIMED)):22} {e.lat('all', 'mean_ns'):6.1f} "
              f"{e.lat('all', 'p50_ns'):4.0f} {e.lat('all', 'p99_ns'):4.0f} "
              f"{e.lat('all', 'p999_ns'):5.0f}  {e.allocs_zero()} of {len(e.runs)}")
    for e in entries[1:]:
        print(f"\n{e.name} against {entries[0].name}: untimed throughput "
              f"{delta(entries[0], e):+.1f}% at the median; {verdict(entries[0], e)}")


# --- README blocks ----------------------------------------------------------

def headline(batch, name):
    e = next(x for x in load(batch) if x.name == name)
    step = max(r["timer"]["resolution_ns"] for r in e.runs)
    return "\n".join([
        "| metric | value |",
        "|---|---|",
        f"| throughput, no per-operation timestamps | "
        f"{mops(statistics.median(e.values(UNTIMED)))}M ops/s |",
        f"| throughput, counter read around every operation | "
        f"{mops(statistics.median(e.values(TIMED)))}M ops/s |",
        f"| mean cost of one engine call, closed loop | {e.lat('all', 'mean_ns'):.1f} ns |",
        f"| p50 / p99 / p99.9, in {step} ns counter steps | "
        f"{e.lat('all', 'p50_ns'):.0f} / {e.lat('all', 'p99_ns'):.0f}"
        f" / {e.lat('all', 'p999_ns'):.0f} ns |",
        f"| heap allocations in the measured region | zero in {e.allocs_zero()} of "
        f"{len(e.runs)} runs |",
        conditions(e),
    ]) + "\n"


# Load average, plus CPU idle where quiet_baseline.sh recorded it.
def conditions(e):
    idle = [r["pre_run"]["cpu_idle_pct"] for r in e.runs
            if r.get("pre_run", {}).get("cpu_idle_pct") is not None]
    if len(idle) < len(e.runs):
        return f"| 1-minute load average when the runs started | {loads([e])} |"
    return (f"| before each run: 1-minute load average, CPU idle | {loads([e])}; "
            f"{down(min(idle), 1)}% to {down(max(idle), 1)}% idle |")


def operations(batch, name):
    entries = load(batch)
    e = next(x for x in entries if x.name == name)
    r0 = e.runs[0]
    m, b = r0["machine"], r0["build"]
    lines = [
        "```",
        f"machine: {m['cpu']}, {m['cores']}, {m['os']}",
        f"build: {b['compiler']}, {b['build_type']}",
        f"flags: {b['flags']}",
        f"timer resolution: {r0['timer']['resolution_ns']} ns",
        "```",
        "",
        "| operation | mean ns | p50 | p99 | p99.9 |",
        "|---|---|---|---|---|",
    ]
    for k in KINDS:
        lines.append(f"| {k} | {e.lat(k, 'mean_ns'):.1f} | {e.lat(k, 'p50_ns'):.0f} | "
                     f"{e.lat(k, 'p99_ns'):.0f} | {e.lat(k, 'p999_ns'):.0f} |")
    u, t = e.values(UNTIMED), e.values(TIMED)
    lines += [
        "",
        f"Throughput, untimed pass: median {mops(statistics.median(u))}M ops/s, "
        f"runs from {mops(min(u))}M to {mops(max(u))}M. With a timestamp around "
        f"every op: median {mops(statistics.median(t))}M, runs from {mops(min(t))}M "
        f"to {mops(max(t))}M. Load average at the start of each run: {loads(entries)}. "
        f"Every run is in `results/{batch}/`, built from commit `{e.commit}`.",
    ]
    return "\n".join(lines) + "\n"


def attempts(baseline_batch, *batches):
    baseline = load(baseline_batch)[0]
    lines = [
        "| batch | change | before, Mops/s | after, Mops/s | median | "
        "load | verdict |",
        "|---|---|---|---|---|---|---|",
    ]
    for batch in batches:
        entries = load(batch)
        base, cand = entries[0], entries[-1]
        bad = validity(baseline, base)
        lines.append(
            f"| `{batch}` | {cand.note} | {med_range(base.values(UNTIMED))} | "
            f"{med_range(cand.values(UNTIMED))} | {signed(delta(base, cand), 1)}% | "
            f"{loads(entries)} | "
            f"{f'not valid: before build ran {bad}' if bad else verdict(base, cand)} |")
    return "\n".join(lines) + "\n"


def against(prev, e):
    clear = not verdict(prev, e).startswith("no clear")
    return f"{signed(delta(prev, e), 1)}%" + ("" if clear else ", ranges overlap")


def progression(batch):
    entries = load(batch)
    lines = [
        "| engine | change | untimed Mops/s | against previous | timed Mops/s | "
        "mean ns | p50 | p90 | p99 | p99.9 | allocs per op | load |",
        "|---|---|---|---|---|---|---|---|---|---|---|---|",
    ]
    prev = None
    for e in entries:
        allocs = statistics.median(e.values("heap_allocations")) / e.runs[0]["measured_ops"]
        lines.append(
            f"| {e.name} | {e.note} | {med_range(e.values(UNTIMED))} | "
            f"{'' if prev is None else against(prev, e)} | "
            f"{mops(statistics.median(e.values(TIMED)))} | {e.lat('all', 'mean_ns'):.1f} | "
            f"{e.lat('all', 'p50_ns'):.0f} | {e.lat('all', 'p90_ns'):.0f} | "
            f"{e.lat('all', 'p99_ns'):.0f} | {e.lat('all', 'p999_ns'):.0f} | {math.ceil(allocs * 1000 - 1e-9) / 1000:.3f} | "
            f"{loads([e])} |")
        prev = e
    return "\n".join(lines) + "\n"


# --- gateway load batches ---------------------------------------------------

def gateway_load(batch):
    d = batch_dir(batch)
    rows = [json.loads(x) for x in (d / "gateway.jsonl").read_text().splitlines()]
    if not rows or any(r["resting_after"] != 0 for r in rows):
        sys.exit(f"{d}: no runs, or orders left resting after a disconnect")
    notes = {}
    if (d / "notes.txt").exists():
        for line in (d / "notes.txt").read_text().splitlines():
            name, _, text = line.partition(" ")
            notes[name] = text.strip()
    builds = [line.split() for line in (d / "builds.txt").read_text().splitlines()]
    return rows, builds, notes, json.loads((d / "machine.json").read_text())


# Closed loop is judged on orders/s; open loop, where the rate is fixed, on
# p99 from the scheduled send time. A p99 of null fell among orders never
# answered, which is slower than any number.
def gateway_values(rows, name, point):
    loop, clients, rate = point
    key = "ops_per_s" if loop == "closed" else "p99_us"
    xs = [r[key] for r in rows
          if (r["entry"], r["loop"], r["clients"], r.get("rate")) == (name, loop, clients, rate)]
    return [math.inf if x is None else x for x in xs]


def gateway_range(loop, xs):
    def show(x):
        return ("unanswered" if x == math.inf else f"{x:,.0f}" if loop == "closed"
                else f"{x:,.1f} us")
    return f"{show(statistics.median(xs))} ({show(min(xs))} to {show(max(xs))})"


# The change in the median, in percent of the build before. None where a
# median fell among orders never answered.
def gateway_change(b, c):
    b, c = statistics.median(b), statistics.median(c)
    return None if math.inf in (b, c) else 100 * (c - b) / b


# noise is the change measured between two builds of one commit at the same
# load. A change no larger than that is not called a difference.
def gateway_verdict(loop, b, c, noise=None):
    change = gateway_change(b, c)
    if None not in (noise, change) and abs(change) <= abs(noise):
        return "within noise"
    if loop == "open":
        b, c = [-x for x in b], [-x for x in c]
    if min(c) > max(b):
        return "better"
    if max(c) < min(b):
        return "worse"
    return "ranges overlap"


# Each batch compares its first entry with its last. A change meets the rule
# when every run beats every run of the build before it at each closed-loop
# point of 8 clients or more, where throughput levels off, and no point of
# either kind is worse by the same test. An argument noise=BATCH names a batch
# of one commit against itself, which sets the smallest change called real.
def gateway(*batches):
    table = [
        "| batch | change | load | before | after | change in median | verdict |",
        "|---|---|---|---|---|--:|---|",
    ]
    conditions, rules, total = [], [], 0
    noise = {}
    for batch in batches:
        is_noise = batch.startswith("noise=")
        batch = batch.removeprefix("noise=")
        rows, builds, notes, m = gateway_load(batch)
        total += len(rows)
        before, after = builds[0][0], builds[-1][0]
        points = list(dict.fromkeys((r["loop"], r["clients"], r.get("rate")) for r in rows))
        verdicts = {}
        for point in points:
            loop, clients, rate = point
            b = gateway_values(rows, before, point)
            what = (f"{clients} clients, orders/s" if loop == "closed" else
                    f"{rate:,} orders/s offered, p99")
            cells = ["", "", ""]
            if before != after:
                c = gateway_values(rows, after, point)
                change = gateway_change(b, c)
                if is_noise:
                    noise[point] = change
                    verdict = "same code"
                else:
                    verdict = verdicts[point] = gateway_verdict(loop, b, c, noise.get(point))
                cells = [gateway_range(loop, c),
                         "none" if change is None else f"{change:+.1f}%", verdict]
            table.append(f"| `{batch}` | {notes.get(after, '')} | {what} | "
                         f"{gateway_range(loop, b)} | {' | '.join(cells)} |")
        if verdicts:
            plateau = [v for (loop, n, _), v in verdicts.items() if loop == "closed" and n >= 8]
            met = (plateau and all(v == "better" for v in plateau)
                   and "worse" not in verdicts.values())
            rules.append(f"* `{batch}`: {'meets' if met else 'does not meet'} the rule for "
                         "keeping a change.")
        where = (f"virtual machine ({m['virtualization']})"
                 if m["virtualization"] not in (None, "none") else
                 "virtualization not detected")
        host = f"; host: {m['host']}" if m["host"] else ""
        loads_1m = [r["load_average_1m"] for r in rows]
        commits = ", ".join(f"{name} `{commit}`" for name, _, commit in builds)
        conditions.append(
            f"* `{batch}`: {commits}; {m['cpu'] or 'unknown CPU'}, {m['logical_cpus']} logical "
            f"CPUs, {m['kernel']}, {where}{host}; {m['duration_s']:g} s per run after "
            f"{m['warmup_s']:g} s warmup; load average {min(loads_1m):.2f} to {max(loads_1m):.2f}.")
        pre = [r["pre_run"] for r in rows if "pre_run" in r]
        if pre:
            idle = [p["cpu_idle_pct"] for p in pre]
            load = [p["load_average_1m"] for p in pre]
            conditions[-1] += (f" Host before each run: CPU idle {min(idle):.1f}% to {max(idle):.1f}%, "
                               f"load average {min(load):.2f} to {max(load):.2f}, "
                               f"{', '.join(sorted({p['power_source'] for p in pre}))}.")
    return "\n".join(table + [""] + rules + conditions + [
        f"* Resting orders after disconnect: 0 in all {total} runs."]) + "\n"


BLOCKS = {"headline": headline, "operations": operations, "gateway": gateway,
          "attempts": attempts, "progression": progression}
BLOCK = re.compile(r"(<!-- BEGIN generated: (?P<args>[^>]*?) -->\n)(?P<body>.*?)"
                   r"(<!-- END generated -->)", re.S)


DOCS = ["README.md", "docs/benchmarks.md", "docs/gateway-profile.md"]


def readme(check):
    def fill(m):
        kind, *args = m.group("args").split()
        return m.group(1) + BLOCKS[kind](*args) + m.group(4)

    stale = False
    for doc in DOCS:
        path = ROOT / doc
        old = path.read_text()
        new = BLOCK.sub(fill, old)
        if new == old:
            print(f"{doc}: generated blocks match results/")
        elif check:
            print(f"{doc}: stale against results/; run scripts/results.py readme")
            stale = True
        else:
            path.write_text(new)
            print(f"{doc}: generated blocks rewritten")
    if stale:
        sys.exit(1)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "summary":
        summary(sys.argv[2])
    elif len(sys.argv) in (2, 3) and sys.argv[1] == "readme":
        readme(sys.argv[2:] == ["--check"])
    else:
        sys.exit(__doc__)
