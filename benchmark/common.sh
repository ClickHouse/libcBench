# Sourced by run-*.sh.
cd "$(dirname "$0")"
HOST_ARCH=$(uname -m)
ARCH=${ARCH:-$HOST_ARCH}
B=${BUILD_DIR:-build/$ARCH}
CROSS=0
if [ "$ARCH" != "$HOST_ARCH" ]; then
  CROSS=1
  export QEMU_LD_PREFIX=${SYSROOT:-/usr/$ARCH-linux-gnu}
fi
TAG=${TAG:-$ARCH-$( [ $CROSS = 1 ] && echo qemu || hostname -s )}
OUT=${OUT:-results/$TAG}
mkdir -p "$OUT"

# Names glibc's internal variants (e.g. __memmove_avx512_unaligned_erms) when its
# libc.so.6 is stripped.
if [ -z "${GLIBC_DEBUGINFO:-}" ] && [ $CROSS = 0 ] && command -v debuginfod-find >/dev/null; then
  libc=$(ldd "$B/bench" 2>/dev/null | awk '/libc\.so/ {print $3}')
  [ -n "$libc" ] && GLIBC_DEBUGINFO=$(timeout 60 debuginfod-find debuginfo "$libc" 2>/dev/null || true)
fi
export GLIBC_DEBUGINFO=${GLIBC_DEBUGINFO:-}

# glibc ISA levels via GLIBC_TUNABLES (x86 only; aarch64 glibc has no hwcap masking
# tunable, so there it is measured as dispatched). Masks verified on glibc 2.44:
#   v3 -> __memmove_avx_unaligned_erms / __memchr_avx2 / ...
#   v2 -> __memmove_ssse3 + sse2 rest;  v1 -> sse2 everywhere
NO_V4="-AVX512F,-AVX512VL,-AVX512BW,-AVX512DQ,-AVX512CD"
NO_V3="$NO_V4,-AVX2,-AVX,-BMI1,-BMI2,-FMA,-F16C,-LZCNT,-MOVBE,-AVX_Fast_Unaligned_Load"
NO_V2="$NO_V3,-SSE4_2,-SSE4_1,-SSSE3,-SSE3,-POPCNT,-CMPXCHG16B"
glibc_levels() { # prints "label mask" lines for levels below what the CPU has
  [ "$ARCH" = x86_64 ] || return 0
  [ $CROSS = 0 ] || return 0
  local f
  f=$(grep -m1 '^flags' /proc/cpuinfo)
  if [[ $f == *avx512bw* && $f == *avx512vl* ]]; then echo "glibc-v3 $NO_V4"; fi
  if [[ $f == *avx2* ]]; then echo "glibc-v2 $NO_V3"; fi
  echo "glibc-v1 $NO_V2"
}

# A masked pass exposes only its glibc label. Keep a user -i filter from
# overriding it and repeating unrelated implementations under the mask.
select_passes() {
  local selected=all arg level mask levels
  while (( $# )); do
    case $1 in
      -i) shift; selected=${1:?missing implementation list} ;;
      -i*) selected=${1#-i} ;;
    esac
    shift
  done
  MAIN_PASS=0
  LEVELS=()
  local -a names
  IFS=, read -ra names <<<"$selected"
  for arg in "${names[@]}"; do
    case "$arg" in glibc-v[123]) ;; *) MAIN_PASS=1 ;; esac
  done
  levels=$(glibc_levels)
  while read -r level mask; do
    if [[ -n $level && ( $selected = all || ,$selected, = *,"$level",* ) ]]; then
      LEVELS+=("$level $mask")
    fi
  done <<<"$levels"
  if (( !MAIN_PASS && !${#LEVELS[@]} )); then
    echo "no matching glibc levels: $selected" >&2
    exit 2
  fi
}

record_env() {
  {
    echo "date: $(date -Is)"
    echo "arch: $ARCH"
    echo "cross: $CROSS"
    echo "kernel: $(uname -r)"
    grep -m1 -E 'model name|CPU part' /proc/cpuinfo
    echo "cpu model (pinned): $(lscpu -e=CPU,MODELNAME 2>/dev/null | awk -v c="${CPU:-0}" '$1 == c { $1 = ""; print substr($0, 2) }')"
    lscpu | grep -E '^(L1d|L2|L3)' || true
    echo "governor: $(cat /sys/devices/system/cpu/cpu${CPU:-0}/cpufreq/scaling_governor 2>/dev/null)"
    echo "boost: $(cat /sys/devices/system/cpu/cpufreq/boost 2>/dev/null)"
    echo "thp: $(cat /sys/kernel/mm/transparent_hugepage/enabled 2>/dev/null)"
    echo "glibc: $(ldd --version 2>/dev/null | head -1)"
    echo "clang: $(tail -n1 "$B/toolchain.txt" 2>/dev/null) (libs), $(sed -n 's/^CLANG=//p' "$B/harness-cc.txt" 2>/dev/null) (harness)"
    [ -f "$B/versions.txt" ] && sed 's/^/libs /' "$B/versions.txt"
    echo "pin: ${CPU:-} threads cpus: ${THREAD_CPUS:-}"
    # Keep Zig CPU flags separate from Clang flags for the same ISA level.
    sed -n 's/^VARIANT(zig, /VARIANT(zig, zig_/; s/^VARIANT([^,]*, \([^,]*\), "\(.*\)")/target \1: \2/p' "$B/variants.h" | sort -u
    (cd "$B" && sha256sum bench check)
    LC_ALL=C sha256sum src/*.[ch] src/wrap/* distributions/*.csv | sha256sum | sed 's/  -$/  sources/'
    "$B/bench" --list 2>/dev/null
  } > "$OUT/env.txt"
}
