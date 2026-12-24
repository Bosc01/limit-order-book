#!/bin/bash
# Replays one NASDAQ ITCH 5.0 file and writes results/itch/SYMBOL.json for
# each symbol in itch/symbols.txt. The data file stays outside the
# repository and is never downloaded here. The checksum published by NASDAQ
# must sit next to it as DATA.md5sum, and it must match.
#   scripts/itch_replay.sh /path/to/12302019.NASDAQ_ITCH50.gz [log.csv]
# Files: https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH
set -eu
[ $# -ge 1 ] || { sed -n '2,8p' "$0"; exit 2; }
DATA="$1"
LOG="${2:-}"
cd "$(dirname "$0")/.."

# The results name the commit that produced them, so it must be the code
# that ran.
[ -z "$(git status --porcelain -- itch include CMakeLists.txt)" ] \
    || { echo "commit the replay sources first"; exit 1; }
COMMIT="$(git rev-parse --short HEAD)"

WANT="$(grep -oiE '[0-9a-f]{32}' "$DATA.md5sum" | head -1 | tr 'A-F' 'a-f')"
GOT="$(openssl md5 -r "$DATA" | cut -d' ' -f1)"
[ -n "$WANT" ] && [ "$WANT" = "$GOT" ] \
    || { echo "checksum mismatch: published '$WANT', file '$GOT'"; exit 1; }

cmake -B build -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build build --target itch_replay -j 4 > /dev/null
mkdir -p results/itch
./build/itch_replay "$DATA" --symbols itch/symbols.txt --out results/itch \
    --md5 "$GOT" --commit "$COMMIT" ${LOG:+--log "$LOG"}
