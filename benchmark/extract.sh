#!/usr/bin/env bash
# Usage: extract.sh PREFIX OUT.a OBJ...
# Prefixes every global symbol defined in OBJ... (and all references to them)
# with PREFIX_, so several libcs can be linked into one binary. Fails if any
# object still references an external symbol we don't know about, since that
# would silently resolve to the host glibc.
set -euo pipefail
prefix=$1 out=$2; shift 2
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT

nm --defined-only -g "$@" 2>/dev/null | awk 'NF==3 {print $3}' | sort -u > "$tmp/defs"
# Wrapper TUs name their entry points bench_<func>: those become <prefix>_<func>.
awk -v p="$prefix" '{n = $1; sub(/^bench_/, "", n); print $1, p "_" n}' "$tmp/defs" > "$tmp/map"

i=0
for o in "$@"; do
  llvm-objcopy --redefine-syms="$tmp/map" "$o" "$tmp/$i.o"
  i=$((i+1))
done

nm -u "$tmp"/*.o | awk 'NF==2 {print $2}' | sort -u \
  | grep -v -x -f <(awk '{print $2}' "$tmp/map") \
  | grep -v -x -e _GLOBAL_OFFSET_TABLE_ > "$tmp/undef" || true
if [ -s "$tmp/undef" ]; then
  echo "extract.sh: $prefix: unresolved external symbols:" >&2
  cat "$tmp/undef" >&2
  exit 1
fi
rm -f "$out"
llvm-ar rcs "$out" "$tmp"/*.o
