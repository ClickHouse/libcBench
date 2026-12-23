# Take a libcBench measurement

When asked for a measurement, follow this procedure through to a local JSON
record. Work in `benchmark/` in one Bash session. A complete run takes about
1–2 hours, sometimes longer. Monitor it through completion. Keep the sources
and supplied library binaries unchanged. For development see `../README.md`.

## 1. Check the host

Use an idle, native **Linux x86_64 or aarch64** host with glibc. A container,
VM or emulator can troubleshoot the build, but its timings are unsuitable for
a physical CPU comparison. If that is the only environment available, report
the limitation. Keep any diagnostic runs local and separate.

```bash
uname -sm
getconf GNU_LIBC_VERSION
free -h
uptime
taskset -pc $$
lscpu
lscpu -e=CPU,CORE,NODE,MAXMHZ,MODELNAME
```

Choose from the allowed, online CPUs. For `CPU` use a fast physical core,
preferably the highest numbered performance core, avoiding CPU 0 if possible.
Use `MAXMHZ` and the model names to distinguish core types. For `THREAD_CPUS`
take one logical CPU per physical core of that same type, up to 16 on one
NUMA node. If the extended `lscpu` columns are unavailable, use `lscpu -e`
and check the topology in `/sys/devices/system/cpu/`. Reserve at least
2 GiB of available RAM plus 0.3 GiB per selected core. Reduce the thread
count if needed. Leave `THREAD_CPUS` empty for a single-core machine.

Replace the two example CPU choices below. Use a fresh directory for every
attempt so old CSV files cannot enter a new record.

```bash
set -euo pipefail
export LC_ALL=C
export CPU=7 THREAD_CPUS=4-7
export ARCH=$(uname -m)
unset BUILD_DIR FORCE QUICK THREADS GLIBC_LABEL GLIBC_TUNABLES CHECK_SELFTEST
B=build/$ARCH
mkdir -p build results
OUT=$(mktemp -d "results/$ARCH-run.XXXXXXXX")
export OUT
echo "$OUT"
taskset -c "$CPU" true
if [[ -n $THREAD_CPUS ]]; then taskset -c "$THREAD_CPUS" true; fi
ulimit -c 0
```

## 2. Build

Both workflows need Bash, Python 3, `taskset`, `nm`, glibc development
headers, Clang and LLD. For a source checkout also provide Git, curl, CA
certificates, GNU coreutils, tar, gzip, xz, Make, CMake, Ninja, C++ headers
and the LLVM tools (`llvm-ar`, `llvm-ranlib`, `llvm-objcopy`, `llvm-readelf`).
A tested toolchain is Clang/LLVM 23 and CMake 3.28. Put the matching LLVM
`bin` directory first on `PATH` if the distribution uses versioned names.
`fetch.sh` downloads the pinned Zig compiler for the Linux build host.
An unpacked kit already contains the compiled routines and needs no Zig toolchain.
Building pg83/str from source for x86_64 requires Python 3.10 or newer.
On Nix, clear `NIX_HARDENING_ENABLE` to avoid compiler wrapper flags.

- **Source checkout** (the parent contains `index.html`). Start with a
  clean checkout on this CPU. Use the pinned sources and a local native
  build. If there are old build or dependency directories, use a fresh
  checkout so local files and older artifacts are preserved.
- **Unpacked kit** from `pack.sh`. Use the supplied
  `lib/*.a` and matching headers. Do not fetch or rebuild the libraries.
  If they are missing, check the kit architecture and report the mismatch.

```bash
clang --version
ld.lld --version
nm --version
if [[ -f ../index.html ]]; then
  unset LLVM_PROJECT FREEBSD_SYSROOT FREEBSD_VERSION CH_REV ONLY_VARIANTS EXTRA_VARIANTS NATIVE_FLAGS
  ./fetch.sh > "$OUT/fetch.log" 2>&1
  CLANG=clang CLANGXX=clang++ ./build-libs.sh > "$OUT/libs.log" 2>&1
fi
test -s "$B/variants.h"
test -s "$B/dups.h"
cat "$B/toolchain.txt" "$B/versions.txt"
CLANG=clang ./build.sh > "$OUT/build.log" 2>&1
"$B/check" --selftest > "$OUT/selftest.log" 2>&1
cat "$OUT/selftest.log"
"$B/bench" --list
```

Require a zero exit and `selftest passed: every planted bug detected`.
Unavailable ISA variants are expected. Unknown glibc symbol names (`?`) are
fine. If available, export `GLIBC_DEBUGINFO` pointing to the matching
`libc.so.6` debug file. The scripts can also use `debuginfod-find`.

## 3. Run correctness, then performance

Use a persistent shell such as `tmux` for remote hosts. Keep the machine
idle throughout the timed run. Do not run builds or other tests alongside it.
By default run every implementation. If asked to measure only a new
implementation, use the same CPU selection and timing settings as the
existing record. Set `filter=(-i folly)` below for Folly on AArch64 or
x86_64 with AVX2, or `filter=(-i pg83/str)` for pg83/str on x86_64.
For Zig use `filter=(-i zig-v1,zig-v2,zig-v3,zig-v4)` on x86_64 or
`filter=(-i zig-v8,zig-v8_2,zig-sve,zig-sve2,zig-mops)` on AArch64.
The harness skips unsupported ISA levels.
Use the same filter for both commands. Omit `--quick`, `QUICK` and `--huge`.

```bash
filter=()
rc=0
./run-check.sh "${filter[@]}" > "$OUT/check.log" 2>&1 || rc=$?
echo "check exit $rc"
cat "$OUT/check.stderr"
if (( rc > 1 )); then exit "$rc"; fi
python3 - "$OUT" <<'PY'
import csv, pathlib, sys
rows = []
for p in pathlib.Path(sys.argv[1]).glob("check*.csv"):
    with p.open(newline="") as f:
        rows.extend(csv.DictReader(f))
required = [r for r in rows if r["kind"] == "REQ"]
if not required:
    sys.exit("missing correctness data")
for r in required:
    if r["status"] == "ok" and int(r["checks"]) > 0:
        continue
    if (r["impl"].startswith("stringzilla-") and r["func"] == "memchr"
            and r["test"] == "beyond-match" and r["status"] in ("FAIL", "CRASH")):
        continue
    sys.exit(f"unexpected required result {r}")
print(len(required), "required cases reviewed")
PY
./run-bench.sh "${filter[@]}" > "$OUT/bench.log" 2>&1
tail -n 5 "$OUT/bench.log"
```

Exit 1 from the checker means a required case failed. StringZilla’s byte
search assumes a valid full span, so its `memchr` adapter can fail the
early-match case. Optional `INFO` failures describe behavior outside the
required contract. Investigate any other required failure or infrastructure
error before timing. A failed self-test, timeout, pinning error, nonzero
benchmark exit or incomplete run invalidates the run. Missing
`perf_event_open` access only disables hardware counters. Leave system
security settings alone.

## 4. Verify and return the record

Inspect `$OUT/env.txt` for the CPU, pinning, compilers and library versions.
Use a short, descriptive name such as `aarch64-neoverse-v2`. Replace the
example below with the actual architecture and CPU. If the path exists,
choose a distinct name to preserve the earlier record.
For a filtered run, add a suffix such as `-pg83-str` to the name. Return
the separate record with its own build digests and leave the original intact.

```bash
name=aarch64-neoverse-v2
test ! -e "../results/$name.json"
./record.py "$OUT" "$name"
python3 - "../results/$name.json" <<'PY'
import json, os, sys
with open(sys.argv[1]) as f:
    r = json.load(f)
assert r["arch"] == os.uname().machine and r["cpu"] and r["libraries"]
assert r["checks"] and r["impls"] and r["results"]
assert all(r.get(k) for k in ("date", "kernel", "glibc", "clang", "targets", "sha256"))
assert r["run"]["cpu"] == int(os.environ["CPU"])
assert r["run"]["reps"] == 5 and r["run"]["min_time_ms"] == 20
assert {p["mode"] for p in r["points"]} == {"sweep", "dist"}
threads = sorted({p["threads"] for p in r["points"]})
assert threads[0] == 1 and (not os.environ["THREAD_CPUS"] or threads[-1] > 1)
print(r["cpu"], threads, len(r["points"]), "points,", len(r["results"]), "results")
PY
```

Return the absolute JSON and raw directory paths, CPU model, selected CPUs,
thread counts, build source (kit or local), compiler versions, any missing
counters and unexpected findings. If blocked, report the failed command and
relevant log excerpt. Keep incomplete runs local.

Use CPU models for names. Omit hostnames, addresses, SSH users and local
paths from repository files. Leave the raw logs on the measurement machine.
Return the JSON directly. Do not upload measurements to Pastila. The link in
`README.md` is for a rendered comparison made separately.

If the user requests adding results to the page, review the record first.
For a filtered run on an existing machine, compare the CPU model, kernel,
toolchain, pinning, timing settings and test points with the original.
Compare only the functions the new implementation supports. When they match,
append the new implementation to the machine record. Keep the filtered run's
metadata under `impls[].measurement`. In each new result row, update the
implementation index and map the point index to the matching point in the
original record. Append the new checks.
Preserve all previous rows. Keep the standalone filtered record outside
the checkout's `results/` directory so the machine appears once.
Regenerate the bundle with `../generate-results.sh`.
