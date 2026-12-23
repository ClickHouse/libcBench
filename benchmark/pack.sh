#!/usr/bin/env bash
# Pack what another Linux host needs to run the benchmark without a checkout of this
# repository (the built implementations, harness sources, scripts, AGENTS.md) into
# dist/libcBench-<arch>.tar.gz. It unpacks to libcBench/benchmark/.
#   ARCH=aarch64 (default)   uses build/$ARCH/lib, built by ./build-libs.sh
set -euo pipefail
cd "$(dirname "$0")"
ARCH=${ARCH:-aarch64}
B=build/$ARCH
for f in "$B/variants.h" "$B/dups.h" "$B/toolchain.txt" "$B/versions.txt" "$B/uclibc-ng.tar.xz"; do
  [ -f "$f" ] || { echo "missing $f; run: ./fetch.sh && ARCH=$ARCH CLANG=/usr/bin/clang ./build-libs.sh" >&2; exit 1; }
done
stage=$(mktemp -d); trap 'rm -rf "$stage"' EXIT
d=$stage/libcBench/benchmark
mkdir -p "$d/$B"
cp -r AGENTS.md ./*.sh ./*.py src distributions licenses "$d/"
cp -r "$B/lib" "$B/toolchain.txt" "$B/versions.txt" "$B/uclibc-ng.tar.xz" "$d/$B/"
# The build host's native ISA may be unsupported on the recipient.
sed '/, native,/d' "$B/variants.h" > "$d/$B/variants.h"
sed '/-native"/d' "$B/dups.h" > "$d/$B/dups.h"
cp ../LICENSE ../README.md ../AGENTS.md "$stage/libcBench/"
mkdir -p dist
out=dist/libcBench-$ARCH.tar.gz
tar -czf "$out" -C "$stage" --owner=0 --group=0 --exclude=__pycache__ --exclude='*_native.a' libcBench
echo "$out: $(du -h "$out" | cut -f1), $(tar -tzf "$out" | wc -l) files"
