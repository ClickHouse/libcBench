#!/usr/bin/env bash
# Fetch pinned sources. LLVM_PROJECT and FREEBSD_SYSROOT explicitly select trusted local inputs.
set -euo pipefail
cd "$(dirname "$0")"
if [ "${FREEBSD_VERSION:-13.4-RELEASE}" != 13.4-RELEASE ]; then
  echo "Only FreeBSD 13.4-RELEASE has pinned checksums and notices." >&2
  exit 1
fi
mkdir -p deps
stage=$(mktemp -d deps/.fetch.XXXXXXXX)
trap 'rm -rf "$stage"' EXIT

# Check cached downloads too. Never install a partial file or extract before verification.
download() {
  local url=$1 file=$2 digest=$3
  if [ ! -f "$file" ]; then
    curl --connect-timeout 30 --proto '=https' -fsSL -o "$stage/download" "$url"
    echo "$digest  $stage/download" | sha256sum -c -
    mv "$stage/download" "$file"
  else
    echo "$digest  $file" | sha256sum -c -
  fi
}

checkout() {
  local name=$1 url=$2 revision=$3
  shift 3
  if [[ ! $revision =~ ^[0-9a-f]{40}$ ]]; then echo "expected full commit ID for $name" >&2; exit 1; fi
  if [ ! -d "deps/$name" ]; then
    git init -q "$stage/$name"
    (
      cd "$stage/$name"
      git config http.followRedirects false
      git remote add origin "$url"
      # Cone mode also checks out files directly in each parent directory.
      # Folly needs the assembly and Arm selectors in folly/ above folly/external/aor.
      git sparse-checkout set --cone "$@"
      git fetch -q --depth=1 --filter=blob:none origin "$revision"
      git checkout -q --detach "$revision"
    )
    mv "$stage/$name" "deps/$name"
  fi
  if [ ! -d "deps/$name/.git" ] || [ "$(git -C "deps/$name" rev-parse HEAD)" != "$revision" ]; then
    echo "Unexpected revision in deps/$name. Move that directory aside and rerun fetch.sh." >&2
    exit 1
  fi
}

download https://musl.libc.org/releases/musl-1.2.6.tar.gz deps/musl-1.2.6.tar.gz \
  d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a
if [ ! -d deps/musl-1.2.6 ]; then
  tar -xzf deps/musl-1.2.6.tar.gz -C "$stage"
  mv "$stage/musl-1.2.6" deps/
fi
download https://downloads.uclibc-ng.org/releases/1.0.60/uClibc-ng-1.0.60.tar.xz deps/uClibc-ng-1.0.60.tar.xz \
  4ff2ca4de4fe47e85b8ce9a62f73e3f05c9bc675de8349fccd0d224574357c44
source ./zig.sh
download "https://ziglang.org/download/$zig_version/$zig_dist.tar.xz" "deps/$zig_dist.tar.xz" "$zig_sha256"

checkout aor https://github.com/ARM-software/optimized-routines.git f67e7daa5457646fad9f75580263dba654c988aa string
checkout stringzilla https://github.com/ashvardanian/StringZilla.git 3cd0f9bcab97912dd36ca4ca4253f1f46b33ef8e include
checkout pg83-str https://github.com/pg83/str.git 5f932e8b7e7fb9117362ed6919510d764b2f25ef dev/opt
checkout folly https://github.com/meta/folly.git 56cde309063399c63f33567e36f43292217869b4 folly/external/aor
checkout bionic https://android.googlesource.com/platform/bionic 731631f300090436d7f5df80d50b6275c8c60a93 \
  libc/arch-x86_64 libc/arch-arm64 libc/arch-x86 libc/private libc/kernel/uapi

# The parent of the commit removing ClickHouse's inline_memcpy.
checkout clickhouse-src https://github.com/ClickHouse/ClickHouse.git "${CH_REV:-34a648135d4cb21414ed222453066c1d3a433211}" \
  base/glibc-compatibility/memcpy utils/memcpy-bench

# Build the runtime dispatchers against the LLVM headers pinned by ClickHouse.
checkout clickhouse-dispatch https://github.com/ClickHouse/ClickHouse.git 54c6a0e137058eff96e0dc27223c95fa6937e9cd \
  contrib/libllvmlibc-cmake/string
ch_llvm=$(git -C deps/clickhouse-dispatch rev-parse HEAD:contrib/llvm-project)
checkout clickhouse-llvm https://github.com/ClickHouse/llvm-project.git "$ch_llvm" libc libcxx/include

if [ -z "${LLVM_PROJECT:-}" ]; then
  # llvmorg-23.1.1
  checkout llvm-project https://github.com/llvm/llvm-project.git 6dfe1677ab8dffbc6ec13d53a1e0215d75147689 \
    cmake libc runtimes llvm/cmake llvm/include llvm/utils libcxx/include third-party
  LLVM_PROJECT=$PWD/deps/llvm-project
fi
LLVM_PROJECT=$(realpath -e "$LLVM_PROJECT")
ln -sfn "$LLVM_PROJECT" deps/llvm-project-src

# SHA-256 values from the 13.4-RELEASE MANIFEST files at https://archive.freebsd.org/old-releases/.
for a in amd64 arm64; do
  dir=deps/fbsd-$a
  if [ "$a" = amd64 ]; then
    plat=amd64
    digest=8e13b0a93daba349b8d28ad246d7beb327659b2ef4fe44d89f447392daec5a7c
  else
    plat=arm64/aarch64
    digest=730f4d4d850fa96263a874340d84a2f0575cb917fc035359ae34823cae56c809
  fi
  mkdir -p "$dir/usr/lib"
  if [ -n "${FREEBSD_SYSROOT:-}" ]; then
    if [ -f "$FREEBSD_SYSROOT/$a/sysroot/usr/lib/libc.a" ]; then
      cp "$FREEBSD_SYSROOT/$a/sysroot/usr/lib/libc.a" "$dir/usr/lib/"
      echo "local sysroot" > "$dir/version"
      continue
    fi
    txz=$FREEBSD_SYSROOT/$a/base.txz
    echo "$digest  $txz" | sha256sum -c -
  else
    txz=$dir/base.txz
    download "https://archive.freebsd.org/old-releases/$plat/13.4-RELEASE/base.txz" "$txz" "$digest"
  fi
  # Replace any libc.a left by the former unverified download path.
  tar -xJf "$txz" -C "$dir" ./usr/lib/libc.a
  echo "13.4-RELEASE" > "$dir/version"
done
echo "deps ready"
