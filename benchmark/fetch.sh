#!/usr/bin/env bash
# Fetch third-party sources into deps/. Idempotent.
#   LLVM_PROJECT=/path/to/llvm-project   (default: ~/src/llvm-project, cloned if missing)
#   FREEBSD_SYSROOT=/path/to/freebsd-sysroot  (optional; dir with amd64/ and arm64/)
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p deps

clone() { # url dir [branch]
  [ -d "deps/$2/.git" ] && return
  git clone -q --depth 1 ${3:+--branch "$3"} "$1" "deps/$2"
}

clone https://git.musl-libc.org/git/musl musl v1.2.6
clone https://github.com/ARM-software/optimized-routines aor
clone https://github.com/ashvardanian/StringZilla stringzilla v5.3.2

# ClickHouse's former inline_memcpy (removed in a3400f3ee71) and the contenders from
# utils/memcpy-bench (FastMemcpy, Cosmopolitan's memcpy), as of that commit's parent.
CH_REV=${CH_REV:-34a648135d4cb21414ed222453066c1d3a433211}
if [ ! -f deps/clickhouse/REVISION ]; then
  mkdir -p deps/clickhouse
  raw=https://raw.githubusercontent.com/ClickHouse/ClickHouse/$CH_REV
  curl -fsSL -o deps/clickhouse/memcpy.h "$raw/base/glibc-compatibility/memcpy/memcpy.h"
  for f in FastMemcpy.h FastMemcpy_Avx.h memcpy_jart.S; do
    curl -fsSL -o "deps/clickhouse/$f" "$raw/utils/memcpy-bench/$f"
  done
  echo "$CH_REV" > deps/clickhouse/REVISION
fi

if [ ! -d deps/bionic/.git ]; then
  git clone -q --depth 1 --filter=blob:none --sparse https://android.googlesource.com/platform/bionic deps/bionic
  git -C deps/bionic sparse-checkout set libc/arch-x86_64 libc/arch-arm64 libc/arch-x86 libc/private libc/kernel/uapi
fi

LLVM_PROJECT=${LLVM_PROJECT:-$HOME/src/llvm-project}
if [ ! -d "$LLVM_PROJECT/libc" ]; then
  LLVM_PROJECT=$PWD/deps/llvm-project
  clone https://github.com/llvm/llvm-project llvm-project
fi
ln -sfn "$LLVM_PROJECT" deps/llvm-project-src

# FreeBSD libc.a: from a local sysroot if given, else from the release base.txz.
FREEBSD_VERSION=${FREEBSD_VERSION:-13.4-RELEASE}
for a in amd64 arm64; do
  out=deps/fbsd-$a/usr/lib/libc.a
  [ -f "$out" ] && continue
  mkdir -p "deps/fbsd-$a"
  if [ -n "${FREEBSD_SYSROOT:-}" ] && [ -f "$FREEBSD_SYSROOT/$a/sysroot/usr/lib/libc.a" ]; then
    mkdir -p "deps/fbsd-$a/usr/lib"
    cp "$FREEBSD_SYSROOT/$a/sysroot/usr/lib/libc.a" "$out"
  else
    txz=${FREEBSD_SYSROOT:+$FREEBSD_SYSROOT/$a/base.txz}
    if [ -z "$txz" ] || [ ! -f "$txz" ]; then
      txz=deps/fbsd-$a/base.txz
      plat=$a; [ $a = arm64 ] && plat=arm64/aarch64
      # a release moves to the archive when it reaches its end of life
      curl -fsSL -o "$txz" "https://download.freebsd.org/releases/$plat/$FREEBSD_VERSION/base.txz" ||
        curl -fsSL -o "$txz" "http://ftp-archive.freebsd.org/pub/FreeBSD-Archive/old-releases/$plat/$FREEBSD_VERSION/base.txz"
    fi
    tar -xJf "$txz" -C "deps/fbsd-$a" ./usr/lib/libc.a ./usr/include/sys/param.h 2>/dev/null
  fi
done
echo "deps ready"
