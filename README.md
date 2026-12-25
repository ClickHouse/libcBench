# [libcBench](https://libcbench.clickhouse.com/)

[https://libcbench.clickhouse.com/](https://libcbench.clickhouse.com/)

How fast, and how correct, are `memcpy`, `memmove`, `memset`, `memcmp`, `bcmp`, `memchr` and
`strlen` in different C libraries?

libcBench measures them in glibc, musl, llvm-libc, Zig, uClibc-ng, FreeBSD libc, bionic, ARM
optimized-routines, StringZilla, pg83/str, Folly, ClickHouse and other implementations
on x86_64 and aarch64. It also tests each implementation against the edge cases of
the C standard.

Open `index.html` locally with `data.generated.js` in the same directory
for an interactive comparison adapted from
[ClickBench](https://github.com/ClickHouse/ClickBench).

The [results](results/) from 2026-12-21 through 2026-12-23 cover six Linux systems.
The Arm runs used Cortex-A76, Apple M1 performance cores, Neoverse-N1 and
Neoverse-V2. The x86-64 runs used Ryzen 9 9950X3D and Xeon 6975P-C.
The Neoverse-V2 and Xeon runs used EC2 instances. Cycle and instruction
counts were unavailable on Neoverse-N1 and Xeon.

We measured pg83/str and ClickHouse's runtime dispatchers separately on both
x86-64 systems, and Folly, uClibc-ng and Zig on all six systems. We kept the same
CPU selection, timing settings and test points for each supported function.
The separate Xeon runs used fresh EC2 instances of the same type with the same
Ubuntu image.

On Cortex-A76 we warmed up the core with a `memcpy` sweep of the library
under test before the Folly, uClibc-ng and Zig runs. For Folly we ran
`-i aor-simd,folly` to check the two implementations on the same buffers.
We kept the original AOR results.

## What is compared

| Name | What it is | x86_64 | aarch64 |
|---|---|---|---|
| `glibc` | The machine's own glibc, as its ifunc resolver dispatches. The page shows which internal function was picked (`__memmove_avx512_unaligned_erms`, ...). | yes, also restricted to lower ISA levels: `glibc-v3`, `-v2`, `-v1` | yes, as dispatched |
| `musl-<isa>` | musl 1.2.6 | v1 – v4, native | v8, v8.2, sve, sve2, mops, native |
| `llvm-<isa>` | llvm-libc | same | same |
| `zig-<isa>` | [Zig 0.17.1](https://ziglang.org/download/0.17.1/zig-0.17.1.tar.xz) with the LLVM backend and `ReleaseFast`. Zig's libc supplies `memchr` and its compiler runtime supplies the other six routines. | v1 – v4 | v8, v8.2, sve, sve2, mops |
| `uclibc-ng` | [uClibc-ng 1.0.60](https://uclibc-ng.org/), one fixed build per architecture. Functions without assembly use the optimized generic C code compiled with `-Os`. The SUSv3 option makes `bcmp` an alias of `memcmp`. | Assembly for `memcpy`, `memset` and `strlen` | Assembly for `memcpy` and `memset` |
| `freebsd` | The objects of FreeBSD 13.4 `libc.a` | yes | yes |
| `bionic` | Android's libc: Intel's assembly on x86_64, its own dispatch over ARM optimized-routines on aarch64 | yes | yes |
| `aor`, `aor-*` | ARM optimized-routines: generic, `-simd`, `-scalar`, `-mte`, `-sve`, `-sve2`, `-mops`, and `-nt` (bionic's non-temporal variant for Oryon) | | yes |
| `stringzilla-<isa>` | StringZilla | yes | yes |
| `pg83/str` | [pg83/str](https://github.com/pg83/str) built with its own compiler, `strcc.py`. The library selects kernels at startup. | yes | |
| `folly` | [Folly](https://github.com/meta/folly) `memcpy`, `memmove` and `memset` | AVX2 required. The copy and move routines share an entry point. | Folly's ifunc resolvers select from its bundled Arm optimized routines. |
| `clickhouse` | [ClickHouse](https://github.com/ClickHouse/ClickHouse/tree/54c6a0e137058eff96e0dc27223c95fa6937e9cd/contrib/libllvmlibc-cmake/string) `memcpy`, `memmove`, `memset`, `memchr` and `strlen` | x86-64-v3 with runtime AVX-512 dispatch | |
| `clickhouse-<isa>` | ClickHouse's former `inline_memcpy` compiled at each ISA level | yes | |
| `fastmemcpy-<isa>`, `fastmemcpy_avx-<isa>` | skywind3000/FastMemcpy | yes | |
| `cosmo` | The `memcpy` of Cosmopolitan libc | yes | |
| `autovec-<isa>` | Plain byte loops, left to clang's vectorizer | yes | yes |
| `rep` | `rep movsb` and `rep stosb` | yes | |
| `ref` | Plain byte loops, not vectorized; the oracle of the correctness tests | yes | yes |

For implementations built with Clang, each ISA level corresponds to a set of `-march` flags.
`v1` – `v4` are the x86-64 microarchitecture levels,
`v8` and `v8.2` are Armv8-A and Armv8.2-A, `sve`, `sve2` and `mops` add those extensions, and
`native` is the measured machine itself. The page spells the first two groups out as
`x86_64-v1` and `armv8`. An implementation is skipped on a CPU that cannot run it.

Zig chooses vector widths at compile time. We set `-mcpu` for each portable
ISA level and record the flags under `zig_<isa>` in `targets`. The
`linux-musl` target enables Zig's own `memchr` export. The build takes only
the seven routines from the Zig objects, without linking musl. We use
`-fno-builtin` to prevent LLVM from turning the copy loop into a recursive
call to `memcpy`.

## How it is measured

The harness uses the host’s glibc. For the other libraries, the build extracts the
implementations, prefixes their symbols, and links them into one binary. An object that still
refers to an outside symbol is refused, so nothing can silently fall back to the host's glibc.
Every function is called through a function pointer, so that each library pays the same call
overhead. On Arm the harness stores the resolved Bionic and Folly function
pointers before timing starts.

On AArch64, Folly bundles a snapshot of Arm optimized-routines (AOR).
Its AdvSIMD `memcpy` and `memmove` match `aor-simd` byte for byte in these
builds. Its SVE copies and its AdvSIMD and SVE fills differ from the
standalone AOR versions. We verified the resolved function addresses
before timing all four Arm runs. Cortex-A76, Apple M1 and Neoverse-N1
selected AdvSIMD for all three functions. Neoverse-V2 selected SVE.

The benchmark runs pinned to one core and reports nanoseconds per call and, where the kernel
allows `perf_event_open`, core cycles and instructions per call. There are three kinds of
tests:

- **Fixed size.** One size per measurement, from 0 bytes to 256 MiB, with aligned and
  misaligned buffers. `memmove` is measured on disjoint buffers and on buffers that overlap
  forward and backward. `memset` uses both a non-zero byte and zero. `memcmp` and
  `bcmp` compare equal buffers. `memchr` finds a match at the end.
- **Random sizes.** The size of each call is drawn from a distribution, so that the branch
  predictor sees a mix of sizes. Each thread repeats its own deterministic 8,192-call
  sequence, drawn from a Google fleet distribution shipped with llvm-libc or a synthetic
  uniform or log-uniform distribution. Calls land at random offsets inside a 32 KiB, 1 MiB
  or 64 MiB address window. The actual cache footprint depends on the sampled accesses.
  A window smaller than the distribution’s largest size is skipped.
- **Threads.** The same work on several pinned threads at once, each with its own buffers.
  An implementation that wins on one thread often stops mattering once the memory bus is
  saturated. Time per call is averaged across workers. Hardware counters sample
  worker zero. Aggregate GB/s divides the sum of all workers’ bytes by elapsed wall
  time from the first start to the last finish. The harness reports the median of
  repeated runs.

Some ISA variants of a library compile to the same machine code: musl's x86_64 `memcpy` is
written in assembly and ignores `-march`. The benchmark reuses results only when the
matching implementation is selected and available. Objects with relocations in code
or read-only data are measured independently. The page hides known duplicates by default.

## Correctness

Every (implementation, function, test) runs in its own process, with the buffers placed
between inaccessible guard pages, so a crash or an out-of-bounds access is attributed to one
test. The checker protects the source mapping of disjoint copy tests against writes.
`check --selftest` requires the reference to pass and each planted defect to trigger
its expected failure. A test with zero checks is marked `SKIP`. An empty selection,
timeout or infrastructure error causes the checker to exit with status 2.

Required checks cover the ISO C functions and the zero/nonzero contract of `bcmp`.

- all 64 × 64 source and destination alignment pairs through 160 bytes for disjoint
  copies in the full suite, then sampled alignments and sizes up to 4 MiB, larger
  cases from 32 to 300 MiB, and optional cases above 4 GiB
- no write outside the destination and no read outside the source, including buffers that
  end or begin at a guard page
- `memmove` at every overlap distance through 160 bytes, then at sampled distances
- conversion of the `c` argument of `memset` and `memchr` to `unsigned char`
- `memcmp` comparing bytes as unsigned and using the first difference to determine the sign
- `memchr` behaving as if it read the bytes one by one (C11 7.24.5.1p2), so `n` may exceed
  the object when the match is inside it
- `strlen` on strings with bytes above 127.

The page also reports optional behavior including
`memcpy(p, p, n)`, `memcpy` on overlapping buffers, a null pointer with `n == 0`, `memcmp` not
reading past the first difference, and `memcmp` returning the difference of the bytes.

## Reading the page

[Compare glibc and musl `memcpy` at 16 KiB and 32 KiB](https://libcbench.clickhouse.com/guide/)
for a worked example with links to the aligned and misaligned tests.

Pick the architecture, the CPUs, libraries, ISA levels, one function, sizes and the metric. Each implementation
gets a bar showing the geometric mean of `(value + c) / (best + c)` over the selected
points. The best value comes from the selected implementations with complete coverage.
The offset `c` is 0.1 ns, 0.5 cycles or 0.5 instructions. A score of ×1.00 means fastest
everywhere before rounding. An implementation that lacks a selected point (a machine with four cores when 16 threads are
selected) is listed as not ranked instead of being penalized. Below the bars are the table of every test
point and the correctness matrix.

- Right-click a filter or hold Shift, Ctrl or Command while clicking to select only that value.
  Hover over a library, CPU, architecture or ISA level to highlight its rows and columns.
- **Best result per library** shows the top-ranked implementation of each library across
  the selected machines and ISA levels. The scores and their baselines stay the same.
- Use the checkboxes in **Detailed Comparison** to include individual test points in the
  ranking. Unchecked points stay visible. The header checkbox sets all displayed points.
- Click a bar's date (or the measured value for a single point) to open its result record.
  Use **Copy link** to share a comparison and the browser's Back and Forward buttons to
  revisit previous selections.

## Add your machine

Point an agent at [AGENTS.md](AGENTS.md) on an idle x86_64 or aarch64 Linux
machine with glibc. The [full procedure](benchmark/AGENTS.md) covers toolchain setup,
CPU selection, checking, measurement and exporting one JSON file. It works with a
fresh checkout or an unpacked kit. A checkout builds the libraries locally.

From `benchmark/` the main steps for a source build are `./fetch.sh`,
`./build-libs.sh`, `./build.sh` and `build/$(uname -m)/check --selftest`.
Use `python3 test.py` for a local regression check. For measurements, run
`./run-check.sh` and `./run-bench.sh` with the same fresh `OUT` directory and
the CPU selection described in the procedure. Verify the checker output before
timing. `./record.py "$OUT"` writes the machine record under `../results/`.
Run `../generate-results.sh` to refresh the page. A contribution should include
the new record, without raw logs or host names.

`fetch.sh` pins Git commits and checks the SHA-256 digests of the musl,
Zig, uClibc-ng and FreeBSD archives, including cached downloads. The Zig archive
includes the compiler for the Linux build host. Use a fresh checkout
when migrating from older builds, or move old `deps/` and `build/` aside. `LLVM_PROJECT` and
`FREEBSD_SYSROOT` explicitly select trusted local sources or libraries.
`CH_REV` selects the full ClickHouse commit ID for `inline_memcpy` and the
sources in `utils/memcpy-bench`. The runtime dispatchers use a separate
ClickHouse revision and its pinned LLVM headers. Different compilers, revisions or
target flags can change the machine code.
Each record includes the date, kernel, glibc, library and harness compiler
versions, library revisions, target flags, CPU selection, thread counts, timing
settings, and SHA-256 digests of the binaries and benchmark inputs. The record
omits the hostname.

When an implementation was measured separately, its `measurement` field
holds the metadata for that run.

To compare machines with the same compiled implementations, use one of these workflows.

- `ARCH=$(uname -m) ./pack.sh` creates a portable archive for the selected architecture.
  It omits the build host’s `native` variants. Transfer it to the target, unpack in
  a fresh directory, and follow the included `benchmark/AGENTS.md`.
- `./remote.sh run HOST` builds the implementations locally, cross-compiling if needed,
  ships them over SSH and starts the run there. Use `./remote.sh fetch HOST` for the results.

`ARCH=aarch64` cross-builds from x86_64, and `ARCH=aarch64 ./run-check.sh` then runs the
correctness tests under qemu-user; performance needs real hardware.

Both programs take options to run a part of the work, for example
`build/aarch64/bench -i glibc,llvm-v8 -f memcpy -m sweep --sizes 16,256,4K` or
`build/aarch64/check --quick`. Each prints its options when given one it does not know.
`QUICK=1 ./run-bench.sh` makes a short, less precise run.

On x86_64, building pg83/str from source requires Python 3.10 or newer.
To measure a single library, use a fresh `OUT` directory and the same CPU
selection as the original run. For example, run `./run-check.sh -i folly`,
review the checks, then run `./run-bench.sh -i folly`. Use `-i pg83/str` for
pg83/str, `-i uclibc-ng` for uClibc-ng or the
[Zig filters](benchmark/AGENTS.md#3-run-correctness-then-performance) for all
Zig ISA levels. This keeps the usual timing settings
and includes thread scaling when `THREAD_CPUS` is set.

## Repository layout

| Path | Contents |
|---|---|
| `index.html` | The page. Layout only, no data. |
| `results/<machine>.json` | The result records, one per machine. The format is described at the top of `benchmark/record.py`. |
| `data.generated.js` | All records in one file, which the page loads. Made by `generate-results.sh`. |
| `benchmark/` | The scripts that build and run the benchmark. |
| `benchmark/src/` | The harness: `check.c`, `bench.c`, and the table of implementations in `impls.c`. |
| `benchmark/distributions/` | The size distributions for the random-size tests, from llvm-libc. |

## Caveats

- Calling through a function pointer removes the differences that libraries have in real
  programs: a call into glibc goes through the PLT, while llvm-libc's `memcpy` can be inlined.
- `memcmp` and `bcmp` are measured on equal buffers, which is their worst case.
- StringZilla is wrapped from its own API (`sz_copy`, `sz_find_byte`, ...), and it has no
  `strlen`. `sz_find_byte` may read past the match, which its own contract allows, since it
  takes the real length of the buffer. Presented as `memchr` it therefore fails the test of
  the sequential-read rule.
- glibc on aarch64 cannot be restricted to a lower ISA level from user space, so it is
  measured only as dispatched.

## License

libcBench’s own material is under [CC BY-NC-SA 4.0](LICENSE).
See [third-party notices](benchmark/licenses/README.md) for ClickBench, the LLVM
distributions, Pastila code, Bionic dispatch and the libraries in compiled kits.
