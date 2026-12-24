#!/bin/bash
# Checks the bookkeeping of gateway_load.sh, results.py's gateway table, and
# gateway_stages.py. The gateway and client here are stubs that print fixed
# lines, so nothing is measured and no load runs; every figure is made up.
set -eu
cd "$(dirname "$0")/.."
T="$(mktemp -d)"
BATCH="stub-test-$$"
trap 'rm -rf "$T" "results/$BATCH" "results/$BATCH-bad"' EXIT
fail() { echo "FAIL: $1"; exit 1; }

mkdir "$T/bin"
printf '#!/bin/bash\nexit 0\n' > "$T/bin/cmake"
for b in slow quick; do
    mkdir "$T/$b"
    printf 'CMAKE_HOME_DIRECTORY:INTERNAL=%s\nCMAKE_CXX_COMPILER:FILEPATH=c++\n' "$PWD" > "$T/$b/CMakeCache.txt"
    # Python, because bash cannot trap a SIGINT it was started ignoring.
    cat > "$T/$b/gateway" <<STUB
#!/usr/bin/env python3
import os, pathlib, signal, sys, time
t = pathlib.Path("$T")
def bye(*_):
    print(f"gateway: bye (resting orders: {os.environ.get('STUB_RESTING', '0')})", flush=True)
    sys.exit(0)
signal.signal(signal.SIGINT, bye)
with open(t / "order", "a") as f: f.write("$b\\n")
(t / "current").write_text("$b\\n")
(t / "done").unlink(missing_ok=True)
print("gateway: orders on tcp/stub", flush=True)
stop = time.monotonic() + 20
while not (t / "done").exists() and time.monotonic() < stop: time.sleep(0.02)
for i in range(int((t / "done").read_text())):
    print(f"gateway: client {i + 1} disconnected, 3 orders canceled", flush=True)
time.sleep(20)
STUB
done
# Quick doubles closed-loop throughput. In open loop slow never answers its
# slowest orders, so its p99 is "none".
cat > "$T/slow/order_client" <<STUB
#!/bin/bash
[ "\$(cat "$T/current")" = slow ] && { v=1000; p=none; } || { v=2000; p=50.5; }
case " \$* " in
*" --rate "*) echo "open: clients=\$2 rate=100 ops_per_s=100 p50_us=9.5 p99_us=\$p total_ops=100" ;;
*)            echo "load: clients=\$2 ops_per_s=\$v p50_us=9.5 p99_us=20.5 total_ops=100" ;;
esac
echo "\$2" > "$T/done.tmp"; mv "$T/done.tmp" "$T/done"
STUB
chmod +x "$T"/bin/cmake "$T"/*/gateway "$T/slow/order_client"
printf '#!/bin/bash\necho '"'"'{"cpu_idle_pct": 97.5, "load_average_1m": 1.5, "power_source": "AC Power"}'"'"'\n' > "$T/pre"
chmod +x "$T/pre"
export PRE_RUN="$T/pre"
export PYTHONDONTWRITEBYTECODE=1 PATH="$T/bin:$PATH" RUNS=2 CLIENTS="1 8" RATES=100

scripts/gateway_load.sh "$BATCH" "before=$T/slow" "after=$T/quick" > "$T/out" || { cat "$T/out"; fail "load script"; }
[ "$(wc -l < "results/$BATCH/gateway.jsonl")" -eq 12 ] || fail "expected 12 runs"
[ "$(head -4 "$T/order" | xargs)" = "slow quick quick slow" ] || fail "runs are not interleaved"
echo "after A stub change." > "results/$BATCH/notes.txt"
table() { python3 -c 'import sys; sys.path.insert(0, "scripts"); import results; print(results.gateway(sys.argv[1]))' "$1"; }
table "$BATCH" > "$T/table"
grep -qF "| A stub change. | 8 clients, orders/s | 1,000 (1,000 to 1,000) | 2,000 (2,000 to 2,000) | +100.0% | better |" "$T/table" || { cat "$T/table"; fail "closed-loop row"; }
grep -qF "| 100 orders/s offered, p99 | unanswered (unanswered to unanswered) | 50.5 us (50.5 us to 50.5 us) | none | better |" "$T/table" || { cat "$T/table"; fail "open-loop row"; }
grep -qF "\`$BATCH\`: meets the rule" "$T/table" || fail "keep rule"
grep -qF "0 in all 12 runs" "$T/table" || fail "disconnect line"
grep -qF "CPU idle 97.5% to 97.5%, load average 1.50 to 1.50, AC Power" "$T/table" || fail "machine state before each run"
# The same batch as its own noise: no change is larger than the noise.
python3 -c 'import sys; sys.path.insert(0, "scripts"); import results; print(results.gateway(*sys.argv[1:]))' \
    "noise=$BATCH" "$BATCH" > "$T/noise"
[ "$(grep -c "| +100.0% | within noise |" "$T/noise")" -eq 2 ] || { cat "$T/noise"; fail "noise limit"; }
# One slow run among the changed runs is enough to lose the rule.
python3 - "results/$BATCH/gateway.jsonl" <<'PY'
import json, sys
rows = [json.loads(x) for x in open(sys.argv[1])]
next(r for r in rows if r["entry"] == "after" and r["clients"] == 8)["ops_per_s"] = 1000
open(sys.argv[1], "w").write("".join(json.dumps(r) + "\n" for r in rows))
PY
table "$BATCH" | grep -qF "does not meet the rule" || fail "overlapping ranges passed the rule"

if STUB_RESTING=1 scripts/gateway_load.sh "$BATCH-bad" "before=$T/slow" > "$T/out"; then
    fail "an order left resting did not fail the load script"
fi
grep -q "1 orders left resting" "$T/out" || { cat "$T/out"; fail "wrong failure"; }

# One sample per line, each a case the classifier has to get right.
cat > "$T/folded" <<'STACKS'
gateway;main;recv;__arm64_sys_recvfrom;tcp_recvmsg 1
gateway;main;(anonymous namespace)::flush_outbox(lobnet::Connection&);send;tcp_sendmsg;tcp_write_xmit;__napi_poll;tcp_v4_rcv;pollwake 2
gateway;main;send;el0_svc 1
gateway;main;bool lobnet::FrameBuffer::feed<main::{lambda(unsigned char const*, unsigned long)#1}>(unsigned char const*, unsigned long);__memcpy 4
gateway;main;lobnet::handle_frame(lob::OrderBookT<lobnet::FeedPublisher>&, lobnet::FeedPublisher&);lob::OrderBookT<lobnet::FeedPublisher>::submit_limit(unsigned long) 5
gateway;main;lobnet::handle_frame(lob::OrderBookT<lobnet::FeedPublisher>&);lob::OrderBookT<lobnet::FeedPublisher>::match();lobnet::FeedPublisher::on_trade(unsigned long);sendto;udp_sendmsg;icmp_send 6
gateway;main;lobnet::handle_frame(lob::OrderBookT<lobnet::FeedPublisher>&);lobnet::OrderIds::rest(unsigned long);std::map<int, int>::operator[](int const&) 7
gateway;main;poll;__arm64_sys_ppoll;do_sys_poll;tcp_poll 8
gateway;main;lobnet::handle_frame(lob::OrderBookT<lobnet::FeedPublisher>&, lobnet::FeedPublisher&) 9
STACKS
printf 'open: total_ops=100\ngateway_cpu_s user=0.01 sys=0.03\n' > "$T/cpu"
scripts/gateway_stages.py "$T/folded" "$T/cpu" > "$T/stages"
for want in "receive (TCP) | 1" "send (TCP) | 3" "decode | 4" "matching | 5" "feed (UDP) | 6" \
            "order id map | 7" "wait (poll) | 8" "other | 9" "total | 43 | 100.0% | 400.00"; do
    grep -qF "| $want |" "$T/stages" || { cat "$T/stages"; fail "stage row: $want"; }
done
grep -q "ICMP handling, already counted above: 6" "$T/stages" || fail "ICMP count"
echo "GATEWAY SCRIPT TESTS PASSED"
