#!/usr/bin/env bash
# Build the harness (check, bench) and link it with the implementations in build/$ARCH/lib.
#   CLANG=clang     compiler; must be clang, links with lld
#   ARCH=aarch64    cross-build for another arch (SYSROOT, default /usr/$ARCH-linux-gnu)
#   BUILD_DIR=...   default build/$ARCH
set -euo pipefail
cd "$(dirname "$0")"
ARCH=${ARCH:-$(uname -m)}
CLANG=${CLANG:-clang}
B=${BUILD_DIR:-build/$ARCH}

if [ ! -f "$B/variants.h" ] || [ ! -f "$B/dups.h" ]; then
  echo "no implementations in $B/lib; build them first: ./fetch.sh && ARCH=$ARCH ./build-libs.sh" >&2
  exit 1
fi

TARGET=
if [ "$ARCH" != "$(uname -m)" ]; then
  TARGET="--target=$ARCH-linux-gnu --sysroot=${SYSROOT:-/usr/$ARCH-linux-gnu}"
fi
CFLAGS="$TARGET -O2 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -I$B -Isrc"
# The reference loops and the planted bugs must stay loops; the checker must not call the libc under test.
NO_VEC="-fno-builtin -fno-vectorize -fno-slp-vectorize"
# Load Folly's Arm IFUNC addresses through the GOT so we time the selected routines directly.
IMPL_FLAGS=
if [ "$ARCH" = aarch64 ]; then IMPL_FLAGS=-fPIC; fi

set -x
$CLANG $CFLAGS $NO_VEC      -c src/buggy.c  -o "$B/buggy.o"
$CLANG $CFLAGS $NO_VEC      -c src/simple.c -o "$B/simple.o"
$CLANG $CFLAGS $IMPL_FLAGS  -c src/impls.c  -o "$B/impls.o"
$CLANG $CFLAGS -fno-builtin -c src/check.c  -o "$B/check.o"
$CLANG $CFLAGS              -c src/bench.c  -o "$B/bench.o"
for bin in check bench; do
  # -no-pie: Cosmopolitan's memcpy uses an absolute jump table
  $CLANG $TARGET -fuse-ld=lld -no-pie "$B/$bin.o" "$B/impls.o" "$B/simple.o" "$B/buggy.o" \
    -Wl,--whole-archive "$B"/lib/*.a -Wl,--no-whole-archive -pthread -ldl -lm -o "$B/$bin"
done
{ set +x; } 2>/dev/null
echo "CLANG=$($CLANG --version | head -n 1)" > "$B/harness-cc.txt"
echo "built $B/check $B/bench"
