#!/bin/bash
# Where the gateway's time goes, Linux only. Three passes over the same load,
# each against a fresh gateway, so no tool disturbs another's figures:
#   cpu     no profiler: CPU seconds used by the gateway and by the client,
#           over the whole run, which shows which of the two is saturated
#   perf    timer samples with call stacks: flame graph and time by stage
#   strace  system call counts; strace slows the gateway, so use the counts
#           per order and never the times
# Writes results/NAME/: cpu.txt, perf.folded, flame.svg, stages.md, strace.txt
#   FLAMEGRAPH_DIR=~/FlameGraph scripts/gateway_profile.sh NAME [BUILD_DIR]
# CLIENTS (32), RATE (unset: closed loop), WARMUP (1) and DURATION (10) set
# the load. FEED=1 runs a feed subscriber; without one every datagram goes to
# a closed port. PERF and STRACE set the commands, for example "sudo perf".
set -eu
[ $# -ge 1 ] || { sed -n 2,15p "$0"; exit 1; }
[ "$(uname -s)" = Linux ] || { echo "needs Linux: perf, strace, and /proc"; exit 1; }
NAME="$1"; BUILD="${2:-build}"
CLIENTS="${CLIENTS:-32}"; RATE="${RATE:-}"; FEED="${FEED:-0}"
WARMUP="${WARMUP:-1}"; DURATION="${DURATION:-10}"
PERF="${PERF:-perf}"; STRACE="${STRACE:-strace}"
PORT=9141; UDP_PORT=9142
FG="${FLAMEGRAPH_DIR:?set it to a checkout of github.com/brendangregg/FlameGraph}"
[ -f "$FG/stackcollapse-perf.pl" ] || { echo "no stackcollapse-perf.pl in $FG"; exit 1; }
cd "$(cd "$(dirname "$0")/.." && pwd)"
OUT="results/$NAME"
[ ! -e "$OUT" ] || { echo "$OUT already exists; choose a new name"; exit 1; }
cmake --build "$BUILD" --target gateway order_client feed_client > /dev/null
mkdir -p "$OUT"
TMP="$(mktemp -d)"
GW_PID=""; FEED_PID=""; TOOL_PID=""
trap 'kill $GW_PID $FEED_PID 2>/dev/null || true; rm -rf "$TMP"' EXIT

args=(--clients "$CLIENTS" --warmup "$WARMUP" --seconds "$DURATION" --seed 42 --port "$PORT")
[ -z "$RATE" ] || args+=(--rate "$RATE")

start() {
    if [ "$FEED" = 1 ]; then
        "$BUILD/feed_client" --port "$UDP_PORT" --summary-every 0 > "$TMP/feed.log" 2>&1 &
        FEED_PID=$!
    fi
    "$BUILD/gateway" --port "$PORT" --udp-port "$UDP_PORT" > "$TMP/gateway.log" 2>&1 &
    GW_PID=$!
    sleep 0.5
    kill -0 "$GW_PID"
}
stop() {
    kill -INT "$GW_PID"; wait "$GW_PID"; GW_PID=""
    if [ -n "$TOOL_PID" ]; then wait "$TOOL_PID" || true; TOOL_PID=""; fi
    if [ -n "$FEED_PID" ]; then kill -INT "$FEED_PID"; wait "$FEED_PID"; FEED_PID=""; fi
}

# --- cpu ---
start
TIMEFORMAT='client_cpu_s user=%U sys=%S elapsed=%R'
{ time "$BUILD/order_client" "${args[@]}" > "$TMP/client.txt"; } 2> "$TMP/time.txt"
gw="$(awk -v hz="$(getconf CLK_TCK)" '{ sub(/^.*\) /, ""); printf "user=%.2f sys=%.2f", $12 / hz, $13 / hz }' "/proc/$GW_PID/stat")"
stop
{
    echo "commit $(git rev-parse --short HEAD), $(uname -srm), $(getconf _NPROCESSORS_ONLN) logical CPUs, virtualization $(systemd-detect-virt 2>/dev/null || true), feed subscriber: $FEED"
    cat "$TMP/client.txt"
    echo "gateway_cpu_s $gw"
    cat "$TMP/time.txt"
} | tee "$OUT/cpu.txt"

# --- perf: sampling starts after the warmup and ends before the load does ---
start
"$BUILD/order_client" "${args[@]}" > "$TMP/client.txt" &
CLIENT_PID=$!
sleep "$WARMUP"
$PERF record -q -e cpu-clock -F 999 --call-graph dwarf -p "$GW_PID" -o "$TMP/perf.data" \
    -- sleep "$(awk -v d="$DURATION" 'BEGIN { print d * 0.8 }')"
wait "$CLIENT_PID"
stop
# No period field, so the folded stacks count samples and not nanoseconds.
$PERF script -F comm,pid,tid,time,event,ip,sym,dso -i "$TMP/perf.data" 2> /dev/null | "$FG/stackcollapse-perf.pl" > "$OUT/perf.folded"
"$FG/flamegraph.pl" --title "gateway, $NAME" "$OUT/perf.folded" > "$OUT/flame.svg"
python3 scripts/gateway_stages.py "$OUT/perf.folded" "$OUT/cpu.txt" | tee "$OUT/stages.md"

# --- strace ---
start
$STRACE -c -o "$TMP/strace.txt" -p "$GW_PID" 2> /dev/null &
TOOL_PID=$!
sleep 1
"$BUILD/order_client" "${args[@]}" > "$TMP/client.txt"
stop
{ cat "$TMP/client.txt"; cat "$TMP/strace.txt"; } > "$OUT/strace.txt"
python3 - "$OUT/strace.txt" <<'PY' | tee -a "$OUT/strace.txt"
import re, sys
text = open(sys.argv[1]).read()
orders = int(re.search(r"total_ops=(\d+)", text).group(1))
print(f"\nper order, over {orders} orders:")
for line in text.splitlines():
    f = line.split()
    if len(f) >= 5 and re.fullmatch(r"[\d.]+", f[0]) and f[3].isdigit() and f[-1] != "total":
        print(f"  {f[-1]:12} {int(f[3]) / orders:.3f}")
PY
echo "wrote $OUT"
