#!/bin/bash
# Runs the replay end to end on the synthetic day from tests/itch_synth.hpp
# and checks the counts in the JSON it writes. No market data.
#   scripts/itch_synthetic.sh [build-dir]
set -eu
cd "$(dirname "$0")/.."
BUILD="${1:-build}"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
"$BUILD/itch_synth" "$TMP/day.gz"
printf 'SYNA\nSYNB\n' > "$TMP/symbols.txt"
"$BUILD/itch_replay" "$TMP/day.gz" --symbols "$TMP/symbols.txt" --out "$TMP" --log "$TMP/log.csv"
python3 - "$TMP" <<'PY'
import json, sys
d = json.load(open(sys.argv[1] + "/SYNA.json"))
c = d["executions"]["continuous"]
assert (c["checked"], c["agreed"], sum(c["disagreed"].values())) == (12, 6, 6), c
assert d["executions"]["opening_cross"]["checked"] == 2, d["executions"]
assert d["orders"]["outside_band"] == 1 and d["orders"]["crossed_on_arrival"] == 2, d["orders"]
assert len(d["examples"]) == 6, d["examples"]
assert json.load(open(sys.argv[1] + "/SYNB.json"))["executions"]["continuous"]["checked"] == 0
assert len(open(sys.argv[1] + "/log.csv").readlines()) == 7
print("synthetic replay ok")
PY
# A cut file must fail.
head -c 300 "$TMP/day.gz" > "$TMP/cut.gz"
if "$BUILD/itch_replay" "$TMP/cut.gz" --symbols "$TMP/symbols.txt" --out "$TMP" 2> "$TMP/err"; then
    echo "a truncated file was accepted"; exit 1
fi
cat "$TMP/err"
