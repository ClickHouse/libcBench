#!/usr/bin/env bash
# Correctness run: every implementation, then glibc at lower ISA levels.
#   ARCH=aarch64 ./run-check.sh     runs the cross build under qemu-user
#   extra args go to build/$ARCH/check (e.g. --quick, --huge, -i musl-v1)
set -euo pipefail
source "$(dirname "$0")/common.sh"
record_env
echo "== check $ARCH -> $OUT"
rc=0
"$B/check" -o "$OUT/check.csv" "$@" > "$OUT/check.txt" 2> "$OUT/check.stderr" || rc=$?
cat "$OUT/check.txt"
while read -r label mask; do
  echo "== $label (GLIBC_TUNABLES=glibc.cpu.hwcaps=...)"
  GLIBC_TUNABLES=glibc.cpu.hwcaps=$mask GLIBC_LABEL=$label \
    "$B/check" -i "$label" -o "$OUT/check-$label.csv" "$@" > "$OUT/check-$label.txt" 2>> "$OUT/check.stderr" || rc=$?
  sed -n '/^REQUIRED/,/^$/p' "$OUT/check-$label.txt" | tail -n +3
done < <(glibc_levels)
echo "csv: $OUT/check*.csv   failures/crash details: $OUT/check.stderr"
exit $rc
