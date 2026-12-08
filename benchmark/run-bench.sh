#!/usr/bin/env bash
# Performance run, always pinned with taskset.
#   CPU=2                 core for single-threaded runs (default 2; avoid 0, it takes IRQs)
#   THREAD_CPUS=0-7       if set, also run the thread-scaling pass on these CPUs
#   THREADS=1,2,4,8       thread counts for that pass (default 1,2,4,..,#cpus)
#   QUICK=1               shorter measurements (min-time 5 ms, 3 reps)
#   extra args go to build/$ARCH/bench (e.g. -i glibc,llvm-v4 -f memcpy -m sweep)
set -euo pipefail
source "$(dirname "$0")/common.sh"
if [ $CROSS = 1 ] && [ -z "${FORCE:-}" ]; then
  echo "refusing to benchmark under emulation (ARCH=$ARCH on $HOST_ARCH); run on real hardware or set FORCE=1" >&2
  exit 1
fi
CPU=${CPU:-2}
T=()
[ -n "${QUICK:-}" ] && T=(--min-time 5 --reps 3)
record_env
DIST=(--dist-dir distributions)

echo "== bench $ARCH on CPU $CPU -> $OUT/bench.csv"
taskset -c "$CPU" "$B/bench" "${DIST[@]}" "${T[@]}" --window 32K,1M,64M -o "$OUT/bench.csv" "$@"

while read -r label mask; do
  echo "== $label on CPU $CPU"
  taskset -c "$CPU" env GLIBC_TUNABLES=glibc.cpu.hwcaps=$mask GLIBC_LABEL=$label \
    "$B/bench" "${DIST[@]}" "${T[@]}" --window 32K,1M,64M -i "$label" -o "$OUT/bench-$label.csv" "$@"
done < <(glibc_levels)

if [ -n "${THREAD_CPUS:-}" ]; then
  n=$(taskset -c "$THREAD_CPUS" nproc)
  if [ -z "${THREADS:-}" ]; then
    THREADS=1; t=2
    while [ $t -le "$n" ]; do THREADS=$THREADS,$t; t=$((t * 2)); done
    [[ ",$THREADS," == *",$n,"* ]] || THREADS=$THREADS,$n
  fi
  echo "== thread scaling $THREADS on CPUs $THREAD_CPUS -> $OUT/bench-threads.csv"
  taskset -c "$THREAD_CPUS" "$B/bench" "${DIST[@]}" "${T[@]}" --threads "$THREADS" \
    --sizes 4K,64K,1M,8M,64M --align aligned --window 32K,64M -o "$OUT/bench-threads.csv" "$@"
fi
echo "done: $OUT"
