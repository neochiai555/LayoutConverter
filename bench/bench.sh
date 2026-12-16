#!/usr/bin/env bash
# Multi-GB benchmark: generate a valid CNAB 240 file of SIZE bytes, convert it to each
# format, then verify each output by re-reading it (all layout checks: trailer totals,
# counts, numbering, check digits; plus SQL checks for SQLite) while rebuilding the CNAB
# file and comparing it byte for byte with the original, all streaming.
# Fails if any step errors or any process peaks at >= LIMIT_MB of memory.
#
#   bash bench/bench.sh                 # SIZE=2G
#   SIZE=5G FORMATS="json sqlite" bash bench/bench.sh
#   KEEP=1 keeps the intermediate files; DIR=... chooses the work directory.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CNABC="${CNABC:-$ROOT/build/cnabc}"
[ -x "$CNABC" ] || CNABC="$CNABC.exe"
LAYOUT="${LAYOUT:-$ROOT/layouts/cnab240-wide.lay}"
SIZE="${SIZE:-2G}"
FORMATS="${FORMATS:-json xml sqlite}"
DIR="${DIR:-$ROOT/build/bench}"
LIMIT_MB="${LIMIT_MB:-1024}"
KEEP="${KEEP:-0}"

mkdir -p "$DIR"
SRC="$DIR/bench.rem"
RESULTS="$DIR/results.txt"
: > "$RESULTS"
fail=0

field() { sed -n "s/.*\"$1\":\([0-9.e+-]*\).*/\1/p" <<<"$2"; }

record() {  # step stats-json
    local peak secs mbps
    peak=$(field peak_memory_bytes "$2")
    secs=$(field seconds "$2")
    mbps=$(field mb_per_second "$2")
    local peak_mb=$((peak / 1048576))
    local status=ok
    if [ "$peak_mb" -ge "$LIMIT_MB" ]; then status="OVER LIMIT"; fail=1; fi
    printf "%-28s %10.1f s %10s MB/s   peak %6d MiB   %s\n" "$1" "$secs" "${mbps:-   -}" "$peak_mb" "$status" | tee -a "$RESULTS"
}

echo "== cnabc benchmark: size $SIZE, layout $(basename "$LAYOUT"), formats: $FORMATS" | tee -a "$RESULTS"
s=$("$CNABC" generate -l "$LAYOUT" -o "$SRC" --target-bytes "$SIZE" --inner-min 800 --inner-max 1200 --seed 2026 --stats)
record "generate cnab" "$s"
echo "   file: $(wc -c < "$SRC") bytes" | tee -a "$RESULTS"

s=$("$CNABC" verify -l "$LAYOUT" "$SRC" --stats 2>"$DIR/verify-src.log") || { cat "$DIR/verify-src.log"; fail=1; }
record "validate cnab (all checks)" "$s"

for f in $FORMATS; do
    ext="$f"; [ "$f" = sqlite ] && ext=db
    out="$DIR/bench.$ext"
    rm -f "$out"
    s=$("$CNABC" convert -l "$LAYOUT" -i "$SRC" -o "$out" --stats 2>"$DIR/convert-$f.log") || { cat "$DIR/convert-$f.log"; fail=1; continue; }
    record "cnab -> $f" "$s"
    echo "   output: $(wc -c < "$out") bytes" | tee -a "$RESULTS"
    s=$("$CNABC" verify -l "$LAYOUT" "$out" --against "$SRC" --stats 2>"$DIR/verify-$f.log") || { cat "$DIR/verify-$f.log"; fail=1; continue; }
    record "$f -> cnab + verify + cmp" "$s"
    grep -E "VERIFY|identical|differ" "$DIR/verify-$f.log" | sed 's/^/   /' | tee -a "$RESULTS"
    [ "$KEEP" = 1 ] || rm -f "$out"
done
[ "$KEEP" = 1 ] || rm -f "$SRC"

if [ "$fail" = 0 ]; then echo "BENCHMARK PASSED (all peaks < ${LIMIT_MB} MiB, all round trips identical)" | tee -a "$RESULTS"
else echo "BENCHMARK FAILED" | tee -a "$RESULTS"; exit 1; fi
