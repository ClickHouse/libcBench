#!/usr/bin/env bash
# Run the benchmark on another Linux machine over ssh, keeping every measured
# implementation built here by the same clang (cross-compiled for its arch).
#
#   ./remote.sh run   HOST [options]   build libs here, ship, build harness there, start check+bench
#   ./remote.sh plan  HOST [options]   only print what run would do
#   ./remote.sh status HOST
#   ./remote.sh fetch HOST             copy results/<arch>-<host>/ back (then: ./record.py results/<arch>-<host>)
#
# options (run):
#   --mcpu CPU        add a "native" ISA variant built with -mcpu=CPU (e.g. neoverse-v2, cortex-a76,
#                     apple-m1); default: derived from the host's CPU model where known
#   --cpu N           core to pin single-threaded runs to (default: fastest core, highest number, not 0)
#   --threads LIST    cpus for the thread-scaling pass (default: all cores of the fastest type)
#   --dir PATH        remote checkout (default: libcBench/benchmark under the remote home)
#   --quick           QUICK=1 run-bench (5 ms per point, 3 reps)
#
# The remote needs clang + ld.lld, or nix (then they come from nixpkgs with
# hardening disabled, since flags like -fzero-call-used-regs would change the harness).
# Login shell doesn't matter (everything runs under bash -s).
set -euo pipefail
cd "$(dirname "$0")"
CLANG=${CLANG:-/usr/bin/clang}

cmd=${1:?usage: remote.sh run|status|fetch HOST [options]}
host=${2:?host required}
shift 2
mcpu= cpu= threads= dir=libcBench/benchmark quick=
while [ $# -gt 0 ]; do
  case $1 in
    --mcpu) mcpu=$2; shift 2;;
    --cpu) cpu=$2; shift 2;;
    --threads) threads=$2; shift 2;;
    --dir) dir=$2; shift 2;;
    --quick) quick=1; shift;;
    *) echo "unknown option $1" >&2; exit 2;;
  esac
done

rsh() { ssh -o BatchMode=yes "$host" bash -s; }

info=$(rsh <<'EOF'
echo "arch=$(uname -m)"
echo "name=$(hostname -s)"
echo "nix=$(command -v nix || true)"
echo "cc=$(command -v clang || true) $(command -v ld.lld || true)"
lscpu -e=CPU,MAXMHZ,MODELNAME 2>/dev/null | tail -n +2 | sed 's/^/cpu=/'
EOF
)
arch=$(sed -n 's/^arch=//p' <<<"$info")
name=$(sed -n 's/^name=//p' <<<"$info")
tag=$arch-$name
B=build/$tag

case $cmd in
status)
  rsh <<EOF
cd "$dir" 2>/dev/null || { echo "no checkout at $dir"; exit 1; }
tail -n 1 build/check.log 2>/dev/null
grep -oE '^(\[T=[0-9]+\] [a-z0-9_-]+|== .*)' build/bench.log 2>/dev/null | uniq | tail -n 1
grep -E 'bench-rc' build/bench.log 2>/dev/null || echo running
EOF
  exit;;
fetch)
  mkdir -p "results/$tag"
  scp -q -o BatchMode=yes "$host:$dir/results/$tag/*" "results/$tag/"
  ls "results/$tag"
  echo "now: ./record.py results/$tag && ../generate-results.sh"
  exit;;
run|plan) ;;
*) echo "unknown command $cmd" >&2; exit 2;;
esac

# Fastest core type: highest MAXMHZ; pin to its highest-numbered core (core 0 takes IRQs).
cpus=$(sed -n 's/^cpu=//p' <<<"$info")
top=$(awk '{print $2}' <<<"$cpus" | sort -g | tail -n 1)
fast=$(awk -v t="$top" '$2 == t {print $1}' <<<"$cpus")
model=$(awk -v t="$top" '$2 == t {$1 = $2 = ""; print substr($0, 3); exit}' <<<"$cpus")
[ -n "$cpu" ] || cpu=$(tail -n 1 <<<"$fast")
[ -n "$threads" ] || threads=$(paste -sd, <<<"$fast")
if [ -z "$mcpu" ]; then
  case $model in
    *Neoverse-V2*) mcpu=neoverse-v2;; *Neoverse-V1*) mcpu=neoverse-v1;; *Neoverse-N2*) mcpu=neoverse-n2;;
    *Neoverse-N1*) mcpu=neoverse-n1;; *Neoverse-V3*) mcpu=neoverse-v3;; *Cortex-A76*) mcpu=cortex-a76;;
    *Cortex-A72*) mcpu=cortex-a72;; *Firestorm*|*Icestorm*) mcpu=apple-m1;; *Avalanche*|*Blizzard*) mcpu=apple-m2;;
    *Ampere-1*) mcpu=ampere1;; *Oryon*) mcpu=oryon-1;;
    *) [ "$arch" = "$(uname -m)" ] || echo "note: unknown CPU '$model'; no native variant (pass --mcpu)" >&2;;
  esac
fi
echo "== $host: $tag, '$model', pin cpu $cpu, threads on $threads, native=${mcpu:-none}"
[ "$cmd" = plan ] && exit 0

# 1. implementations, cross-built here with the same clang as every other machine
native=
if [ -n "$mcpu" ]; then
  if [ "$arch" = x86_64 ]; then native="-march=$mcpu"; else native="-mcpu=$mcpu"; fi
fi
mkdir -p build
echo "== building libs into $B"
ARCH=$arch BUILD_DIR=$B CLANG=$CLANG NATIVE_FLAGS="$native" ./build-libs.sh > "build/$tag-libs.log" 2>&1 \
  || { tail -n 20 "build/$tag-libs.log"; exit 1; }

# 2. ship
echo "== copying to $host:$dir"
tar -czhf - AGENTS.md ./*.sh ./*.py src distributions licenses \
  "$B/lib" "$B/variants.h" "$B/dups.h" "$B/toolchain.txt" "$B/versions.txt" "$B/uclibc-ng.tar.xz" -C .. LICENSE \
  | ssh -o BatchMode=yes "$host" "bash -c 'mkdir -p \"$dir\" && tar -xzf - -C \"$dir\"'"

# 3. harness build there, 4. start check + bench detached
q=; [ -n "$quick" ] && q="QUICK=1"
rsh <<EOF
set -e
cd "$dir"
if command -v clang >/dev/null && command -v ld.lld >/dev/null; then
  WRAP() { "\$@"; }
elif command -v nix >/dev/null; then
  export NIX_HARDENING_ENABLE=
  WRAP() { nix shell nixpkgs#llvmPackages_21.clang nixpkgs#llvmPackages_21.lld nixpkgs#binutils -c "\$@"; }
else
  echo "remote has neither clang+ld.lld nor nix" >&2; exit 1
fi
WRAP env BUILD_DIR=$B CLANG=clang ./build.sh
WRAP $B/check --selftest > /dev/null 2>&1 || { echo "selftest failed on remote" >&2; exit 1; }
mkdir -p build
cat > build/run.sh <<'RUN'
export BUILD_DIR=$B
./run-check.sh > build/check.log 2>&1
rc=\$?
echo check-rc=\$rc >> build/check.log
if (( \$rc > 1 )); then echo "checker failed, bench-rc=skipped" > build/bench.log; exit \$rc; fi
CPU=$cpu THREAD_CPUS=$threads $q ./run-bench.sh > build/bench.log 2>&1; echo bench-rc=\$? >> build/bench.log
RUN
if command -v nix >/dev/null && ! command -v nm >/dev/null; then
  setsid nohup nix shell nixpkgs#binutils -c bash build/run.sh > build/nohup.log 2>&1 < /dev/null &
else
  setsid nohup bash build/run.sh > build/nohup.log 2>&1 < /dev/null &
fi
echo "started; check + bench take ~1-1.5 h"
EOF
echo "follow with: ./remote.sh status $host   then: ./remote.sh fetch $host"
