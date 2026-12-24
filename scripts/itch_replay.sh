#!/bin/bash
# Replays one NASDAQ ITCH 5.0 file and writes results/itch/SYMBOL.json for
# each symbol in itch/symbols.txt. The data file stays outside the
# repository and is never downloaded here. If the checksum published by
# NASDAQ sits next to it as DATA.md5sum it must match. In December 2026 the
# server listed those files and answered 404 for them, so without one the
# results record the MD5 as not checked. The gzip CRC is always checked.
#   scripts/itch_replay.sh /path/to/12302019.NASDAQ_ITCH50.gz [log.csv]
# Files: https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH
set -eu
[ $# -ge 1 ] || { sed -n '2,10p' "$0"; exit 2; }
DATA="$1"
LOG="${2:-}"
cd "$(dirname "$0")/.."

# The results name the commit that produced them, so it must be the code
# that ran.
[ -z "$(git status --porcelain -- itch include CMakeLists.txt)" ] \
    || { echo "commit the replay sources first"; exit 1; }
COMMIT="$(git rev-parse --short HEAD)"

GOT="$(openssl md5 -r "$DATA" | cut -d' ' -f1)"
CHECK="published checksum not available"
if [ -e "$DATA.md5sum" ]; then
    WANT="$(grep -oiE '[0-9a-f]{32}' "$DATA.md5sum" | head -1 | tr 'A-F' 'a-f')"
    [ "$WANT" = "$GOT" ] \
        || { echo "checksum mismatch: published '$WANT', file '$GOT'"; exit 1; }
    CHECK="matches the published checksum"
fi

cmake -B build -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build build --target itch_replay -j 4 > /dev/null
mkdir -p results/itch
./build/itch_replay "$DATA" --symbols itch/symbols.txt --out results/itch \
    --md5 "$GOT" --md5-check "$CHECK" --commit "$COMMIT" ${LOG:+--log "$LOG"}
