#!/bin/bash
# One batch of gateway load runs, every run kept:
#   results/BATCH/gateway.jsonl  one line per run, as the client printed it
#   results/BATCH/builds.txt     name, "gateway", and commit of each entry
#   results/BATCH/machine.json   machine, compiler, settings, start time
# Each entry is NAME=BUILD_DIR. Each load point runs RUNS times per entry,
# interleaved (A B, then B A, ...), always against a fresh gateway:
#   closed loop at each count in CLIENTS, one order in flight per client
#   open loop at each rate in RATES (orders/s in total) over OPEN_CLIENTS
# One client build drives every entry: CLIENT, or the first entry's. After
# the clients disconnect the gateway must report zero resting orders, having
# canceled each connection's orders as it dropped; any other count fails the
# script. No feed subscriber runs. Add results/BATCH/notes.txt (an entry
# name, a space, a description) to name the change in the README table.
#   scripts/gateway_load.sh gateway-base before=build
#   scripts/gateway_load.sh gateway-try-x before=../old/build after=build
# RUNS (5), WARMUP (1), DURATION (5), CLIENTS, RATES and OPEN_CLIENTS
# override the defaults. In a VM, set HOST_NOTE to describe the host.
# PRE_RUN is a command run before each run; the JSON object it prints is
# saved with that run as "pre_run", for machine state the VM cannot see.
set -eu
[ $# -ge 2 ] || { sed -n 2,21p "$0"; exit 1; }
BATCH="$1"; shift
RUNS="${RUNS:-5}"
export WARMUP="${WARMUP:-1}" DURATION="${DURATION:-5}"
CLIENTS="${CLIENTS-1 8 32 128}"
RATES="${RATES-25000 40000 60000}"
OPEN_CLIENTS="${OPEN_CLIENTS:-32}"
SEED=42
PORT=9131
UDP_PORT=9132
DIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$DIR"
OUT="results/$BATCH"
[ ! -e "$OUT" ] || { echo "$OUT already exists; choose a new batch name"; exit 1; }
TMP="$(mktemp -d)"
GW_PID=""
trap 'if [ -n "$GW_PID" ]; then kill $GW_PID 2>/dev/null; fi; rm -rf "$TMP"' EXIT

names=(); builds=()
for e in "$@"; do
    build="${e#*=}"
    cmake --build "$build" --target gateway order_client > /dev/null
    names+=("${e%%=*}"); builds+=("$build")
done
CLIENT="${CLIENT:-${builds[0]}/order_client}"

# Waits up to 10 s for at least $3 lines matching $2 in gateway log $1.
wait_for() {
    for _ in $(seq 100); do
        [ "$(grep -c -- "$2" "$1")" -ge "$3" ] && return 0
        sleep 0.1
    done
    echo "FAIL: gateway log never showed $3 line(s) matching '$2'"
    cat "$1"
    exit 1
}

mkdir -p "$OUT"
for i in "${!names[@]}"; do
    src="$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "${builds[$i]}/CMakeCache.txt")"
    commit="$(git -C "$src" rev-parse --short HEAD)"
    git -C "$src" diff --quiet HEAD -- . ':!results' || commit="$commit-dirty"
    echo "${names[$i]} gateway $commit" >> "$OUT/builds.txt"
done
CXX="$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "${builds[0]}/CMakeCache.txt")"
CPU="$( (lscpu 2>/dev/null | sed -n 's/^Model name: *//p'
         sysctl -n machdep.cpu.brand_string 2>/dev/null
         lscpu 2>/dev/null | sed -n 's/^Vendor ID: *//p') | grep -v '^-$' | head -1)"
CPU="$CPU" VIRT="$(systemd-detect-virt 2>/dev/null; true)" \
CORES="$(getconf _NPROCESSORS_ONLN)" KERNEL="$(uname -srm)" \
COMPILER="$("$CXX" --version | head -1)" HOST_NOTE="${HOST_NOTE:-}" \
python3 - > "$OUT/machine.json" <<'PY'
import datetime, json, os
e = os.environ
print(json.dumps({
    "started_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    "cpu": e["CPU"] or None, "logical_cpus": int(e["CORES"]), "kernel": e["KERNEL"],
    "virtualization": e["VIRT"] or None, "host": e["HOST_NOTE"] or None,
    "compiler": e["COMPILER"], "warmup_s": float(e["WARMUP"]),
    "duration_s": float(e["DURATION"])}, indent=2))
PY

# One run: $1 entry index, $2 run, $3 loop, $4 clients, $5 rate (open only).
run_one() {
    local log="$TMP/gateway.log" name="${names[$1]}" load line canceled resting pre=""
    local args=(--clients "$4" --warmup "$WARMUP" --seconds "$DURATION" --seed "$SEED" --port "$PORT")
    [ "$3" = closed ] || args+=(--rate "$5")
    [ -z "${PRE_RUN:-}" ] || pre="$($PRE_RUN)"
    load="$(uptime | sed 's/.*load average[s]*: *//; s/[, ].*//')"
    : > "$log" # exists before the background gateway's redirect runs
    "${builds[$1]}/gateway" --port "$PORT" --udp-port "$UDP_PORT" > "$log" 2>&1 &
    GW_PID=$!
    wait_for "$log" "orders on" 1
    line="$("$CLIENT" "${args[@]}")"
    wait_for "$log" "disconnected," "$4"
    kill -INT "$GW_PID"
    wait "$GW_PID"
    GW_PID=""
    canceled="$(awk '/disconnected,/ { s += $5 } END { print s + 0 }' "$log")"
    resting="$(sed -n 's/.*resting orders: \([0-9]*\)).*/\1/p' "$log")"
    echo "$name run $2 of $RUNS: $line canceled=$canceled resting_after=$resting"
    [ "$resting" = 0 ] || { echo "FAIL: $resting orders left resting after disconnect"; cat "$log"; exit 1; }
    [ "$canceled" -gt 0 ] || { echo "FAIL: nothing rested at disconnect, so the check proved nothing"; exit 1; }
    python3 - "$name" "$2" "$3" "$load" "$canceled" "$resting" "$line" "$pre" \
        >> "$OUT/gateway.jsonl" <<'PY'
import json, sys
name, run, loop, load, canceled, resting, line, pre = sys.argv[1:]
row = {"entry": name, "run": int(run), "loop": loop, "load_average_1m": float(load),
       "canceled_on_disconnect": int(canceled), "resting_after": int(resting)}
for field in line.split()[1:]:
    key, _, value = field.partition("=")
    row[key] = None if value == "none" else float(value) if "." in value else int(value)
if pre:
    row["pre_run"] = json.loads(pre)
print(json.dumps(row))
PY
}

# One load point: $1 loop, $2 clients, $3 rate.
point() {
    local r i idx
    for r in $(seq 1 "$RUNS"); do
        idx=("${!names[@]}")
        if [ $((r % 2)) -eq 0 ]; then
            idx=()
            for ((i = ${#names[@]} - 1; i >= 0; i--)); do idx+=("$i"); done
        fi
        for i in "${idx[@]}"; do run_one "$i" "$r" "$1" "$2" "$3"; done
    done
}
for n in $CLIENTS; do point closed "$n" 0; done
for rate in $RATES; do point open "$OPEN_CLIENTS" "$rate"; done

echo
echo "wrote $OUT"
