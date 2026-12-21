#!/usr/bin/env bash
# Correctness run: every implementation, then glibc at lower ISA levels.
#   ARCH=aarch64 ./run-check.sh     runs the cross build under qemu-user
#   extra args go to build/$ARCH/check (e.g. --quick, --huge, -i musl-v1)
set -euo pipefail
source "$(dirname "$0")/common.sh"
select_passes "$@"
record_env
echo "== check $ARCH -> $OUT"
rc=0
# Exit 1 means a required check failed. Preserve infrastructure errors.
run_checks() {
  local status=0
  "$B/check" "$@" 2>> "$OUT/check.stderr" || status=$?
  if (( status > 1 )); then
    cat "$OUT/check.stderr" >&2
    exit "$status"
  fi
  if (( status == 1 )); then rc=1; fi
}
: > "$OUT/check.stderr"
if (( MAIN_PASS )); then
  run_checks "$@" -o "$OUT/check.csv" > "$OUT/check.txt"
  cat "$OUT/check.txt"
fi
for pass in "${LEVELS[@]}"; do
  read -r label mask <<<"$pass"
  echo "== $label (GLIBC_TUNABLES=glibc.cpu.hwcaps=...)"
  GLIBC_TUNABLES=glibc.cpu.hwcaps=$mask GLIBC_LABEL=$label \
    run_checks "$@" -i "$label" -o "$OUT/check-$label.csv" > "$OUT/check-$label.txt"
  sed -n '/^REQUIRED/,/^$/p' "$OUT/check-$label.txt" | tail -n +3
done
echo "csv: $OUT/check*.csv   failures/crash details: $OUT/check.stderr"
exit $rc
