# Running libcBench on this machine and sending the results back

This is the procedure for when you are asked to **run the benchmark** on an **aarch64 Linux**
host. For any other work on the repository, read `../README.md` instead.

The package measures `memcpy memmove memset memcmp bcmp memchr strlen` from glibc (this
host's), musl, llvm-libc, FreeBSD, bionic, ARM optimized-routines, StringZilla and a few
others, and checks their edge-case correctness. The goal is one results directory, published
to pastila.nl, whose URL you report back.

The implementations come **already compiled** in the archive you were given
(`build/aarch64/lib/*.a`; `build/aarch64/toolchain.txt` names the compiler): the same
binaries as on every other machine in the comparison. You only build a small harness and
run it. All commands below are run from this directory (`benchmark/`).

The compiled implementations are not in the git repository. If `build/aarch64/lib/` is
missing, you have a plain checkout instead of the archive made by `pack.sh`. Stop and ask
for the archive, or for permission to build the implementations on this machine with
`./fetch.sh && CLANG=clang ./build-libs.sh` (see `../README.md`); in that case say in your
report that the machine measured its own build, and with which clang.

## Rules

- **Do not rebuild the implementations** that came with the archive (`./build-libs.sh`,
  `./fetch.sh`): that would change the code under test and make this machine incomparable
  to the others.
- **Do not edit** `src/`, the scripts or `build/aarch64/lib/`. If something fails, stop
  and report it (step 7) instead of patching around it.
- Build the harness with **clang** (never gcc) and link with **lld**.
- Benchmarks must run **pinned** (`run-bench.sh` uses `taskset`) on an **otherwise idle**
  machine: don't run builds, tests, or anything heavy while it runs, and don't run two
  benchmarks at once.
- Nothing is sent anywhere except the final pastila.nl upload in step 6.

## 1. Check the machine

```sh
uname -sm                      # must print: Linux aarch64
nproc; free -g; uptime         # free RAM >= 2 GiB + 0.3 GiB per THREAD_CPUS core; load ~0
lscpu -e=CPU,MAXMHZ,MODELNAME  # core types, for step 4
cat /proc/sys/kernel/perf_event_paranoid   # <= 2 gives cycle/instruction counts (optional)
```

If `uname -sm` prints anything else (macOS, x86_64), stop: this procedure does not apply.
If the load average is not near 0, find out what is running and ask before continuing.

## 2. Get clang and lld

Check: `clang --version && ld.lld --version && nm --version`. If missing, install them with
the system package manager, for example:

- Debian/Ubuntu: `sudo apt-get install -y clang lld binutils`
- Fedora/RHEL/Amazon Linux: `sudo dnf install -y clang lld binutils`
- Arch: `sudo pacman -S --needed clang lld binutils`
- NixOS / nix available: don't install; prefix the commands in steps 3–5 with
  `NIX_HARDENING_ENABLE= nix shell nixpkgs#llvmPackages_21.clang nixpkgs#llvmPackages_21.lld nixpkgs#binutils -c`
  and also `export NIX_HARDENING_ENABLE=` (nix's compiler wrapper otherwise adds hardening
  flags such as `-fzero-call-used-regs` that distort timings).

If you can't install packages (no sudo), stop and report that.

## 3. Build the harness

```sh
CLANG=clang ./build.sh
build/aarch64/check --selftest | tail -n 1      # must print: selftest passed: every planted bug detected
build/aarch64/bench --list                      # lists implementations; "unavailable" ones are skipped
```

Any compiler error or a failing selftest: stop and report (step 7).

The `glibc` line of `bench --list` ends with the internal functions glibc dispatches to on
this CPU (`__memcpy_generic`, ...). If it shows `? ? ? ...`, the host's `libc.so.6` is
stripped; the results are still valid, but please name the variants if you can. They are
found automatically with `debuginfod-find` when the distribution's debuginfod server has
this glibc, or from the distribution's debug package:

```sh
sudo apt-get install -y libc6-dbg        # Debian/Ubuntu; glibc-debuginfo on Fedora/RHEL
id=$(readelf -n "$(ldd build/aarch64/bench | awk '/libc\.so/ {print $3}')" | sed -n 's/.*Build ID: //p')
export GLIBC_DEBUGINFO=/usr/lib/debug/.build-id/${id:0:2}/${id:2}.debug
build/aarch64/bench --list | grep '^glibc'      # now shows names; keep the variable exported for step 5
```

## 4. Pick the CPUs

From `lscpu -e=CPU,MAXMHZ,MODELNAME`:

- `CPU` = one core of the **fastest** core type (highest MAXMHZ), preferably the
  highest-numbered such core and **not CPU 0** (it takes interrupts). On big.LITTLE parts
  (Apple M-series, phones, some Arm SoCs) this means a big core.
- `THREAD_CPUS` = all cores of that same fastest type, comma-separated or a range
  (e.g. `4-7`). On servers with many identical cores, use up to 16 cores of one NUMA node
  (`lscpu | grep NUMA`), e.g. `0-15`.
- If MAXMHZ is `-` for every CPU (virtual machines, most cloud instances), the cores are of
  one type: take the highest-numbered one as `CPU`.

## 5. Run (≈ 1–2 hours total)

Use a detached session so a dropped connection doesn't kill it:

```sh
CPU=<cpu> THREAD_CPUS=<list>
setsid nohup bash -c "./run-check.sh > build/check.log 2>&1; echo check-rc=\$? >> build/check.log; \
  CPU=$CPU THREAD_CPUS=$THREAD_CPUS ./run-bench.sh > build/bench.log 2>&1; echo bench-rc=\$? >> build/bench.log" \
  > build/nohup.log 2>&1 < /dev/null &
```

(With nix, put the `nix shell ... -c` prefix in front of `bash -c`; binutils provides `nm`,
used to name glibc's internal variants.)

Follow progress with `tail -n 3 build/check.log build/bench.log`. Done when
`build/bench.log` ends with `bench-rc=0`.

What to expect:

- `check-rc=1` is **normal**: StringZilla's memchr is expected to fail the `beyond-match`
  test (it reads past a match at the end of a buffer, which C11 forbids for memchr). Look at
  `results/aarch64-<host>/check.txt`; any **other** failure in the "REQUIRED behavior" table
  is a real finding — include it in your report.
- `note: perf_event_open unavailable` is fine (cycles are just not reported).
- `warning: not pinned` must **not** appear; if it does, the CPU choice is wrong.
- SVE / SVE2 / MOPS variants are skipped automatically on CPUs without those features.

## 6. Publish

```sh
python3 publish.py
```

This uploads `results/aarch64-<host>/` (CSVs and text logs only: timings, test results,
hostname, CPU model, kernel/glibc versions) to pastila.nl and prints a URL. With the
`cryptography` Python module installed the paste is encrypted and the key is only in the
URL's `#...` part; without it, the paste is unencrypted (it says so) — that's acceptable
for this data. The hostname is used only to tell uploads apart; it is not published on the
results page.

## 7. Report back

Reply with:

1. The pastila URL from step 6 (complete, including everything after `#`).
2. One line: hostname, CPU model (`lscpu`), core count, pinned `CPU` and `THREAD_CPUS`.
3. Anything unexpected: REQUIRED failures other than StringZilla memchr, crashes, errors,
   a load average that wasn't ~0 during the run, or steps you couldn't complete and why.

If you had to stop early, still publish whatever `results/aarch64-<host>/` contains and say
which step failed, with the last lines of `build/check.log` / `build/bench.log` or the
compiler output.

The person who receives the URL adds the machine to the results page with
`./publish.py get '<URL>'`, `./record.py results/aarch64-<host>` and `../generate-results.sh`.
