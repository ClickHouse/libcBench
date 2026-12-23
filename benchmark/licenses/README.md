# Third-party notices

libcBench’s own material is under
[CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/).
The full text is in `LICENSE` at the root of the checkout or kit. In an SSH
deployment this is the directory containing `remote.sh`.
The works below retain their own licenses. Keep this directory with the source
and with any compiled implementations you redistribute.

## Included in the repository

- The layout and rankings in `index.html` adapt
  [ClickHouse’s ClickBench](https://github.com/ClickHouse/ClickBench) for libc
  functions, CPU and ISA selection, and correctness results.
  [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/).
- `distributions/*.csv` come from the LLVM Project’s
  [libc benchmarks](https://github.com/llvm/llvm-project/tree/llvmorg-23.1.1/libc/benchmarks/distributions).
  [Apache 2.0 with LLVM exceptions](LLVM.txt).
- `publish.py` adapts `sipHash128` from [Pastila](https://github.com/ClickHouse/pastila/blob/master/pastila.py)
  for use in the results uploader. Copyright 2016-2024 ClickHouse, Inc.
  [Apache 2.0](Apache-2.0.txt).
- `src/impls.c` adapts the [Android Bionic Arm64 dispatch policy](https://android.googlesource.com/platform/bionic/+/731631f300090436d7f5df80d50b6275c8c60a93/libc/arch-arm64/dynamic_function_dispatch.cpp)
  to populate the implementation table at startup. [Android notice](Bionic.txt).

## Compiled implementations

`fetch.sh` pins the inputs. `build-libs.sh` compiles selected routines or extracts
objects from FreeBSD, and `extract.sh` renames symbols. `pack.sh` and `remote.sh`
ship these objects for the target architecture. The host supplies glibc.
For custom revisions or sysroots, check their notices before redistribution.

| Source | Included material and terms |
|---|---|
| [musl 1.2.6](https://musl.libc.org/releases/) | [musl copyright and licenses](musl.txt). AArch64 `memcpy` and `memset` are Copyright (c) 2012-2020, Arm Limited, under the [MIT license](Arm.txt). |
| [LLVM libc](https://github.com/llvm/llvm-project/tree/llvmorg-23.1.1/libc) | [Apache 2.0 with LLVM exceptions](LLVM.txt) |
| [Zig 0.17.1](https://ziglang.org/download/0.17.1/zig-0.17.1.tar.xz) | String and memory routines from `lib/c.zig` and `lib/compiler_rt.zig`. Copyright (c) Zig contributors. [MIT license](Zig.txt). |
| [uClibc-ng 1.0.60](https://downloads.uclibc-ng.org/releases/1.0.60/) | Optimized string routines from the GNU C Library, copyright Free Software Foundation, Inc. [LGPL 2.1 or later](LGPL-2.1.txt). The full upstream source and notices travel with the library as `uclibc-ng.tar.xz` in the kit's build directory. |
| [FreeBSD 13.4](https://cgit.freebsd.org/src/tree/?h=release/13.4.0) | [Notices for selected libc objects](FreeBSD.txt), including the AArch64 Cortex Strings sources |
| [Arm optimized routines](https://github.com/ARM-software/optimized-routines) | AArch64 string routines under the [MIT option](Arm.txt) |
| [Android Bionic](https://android.googlesource.com/platform/bionic/) | [Intel x86-64 routines and Oryon AArch64 routines](Bionic.txt). The Oryon copy routines use the [MIT option](Arm.txt). |
| [StringZilla](https://github.com/ashvardanian/StringZilla/tree/v5.3.2) | Ash Vardanian and contributors. [Apache 2.0](Apache-2.0.txt) |
| [pg83/str](https://github.com/pg83/str/tree/5f932e8b7e7fb9117362ed6919510d764b2f25ef) | x86-64 static library. [MIT license](pg83-str.txt) |
| [Folly](https://github.com/meta/folly/tree/56cde309063399c63f33567e36f43292217869b4/folly) | x86-64 assembly and AArch64 selectors. Copyright (c) Meta Platforms, Inc. and affiliates. Copyright (c) Facebook, Inc. and its affiliates. [Apache 2.0](Apache-2.0.txt). The bundled Arm routines in `external/aor` use the [MIT option](Arm.txt). |
| [ClickHouse](https://github.com/ClickHouse/ClickHouse/tree/54c6a0e137058eff96e0dc27223c95fa6937e9cd/contrib/libllvmlibc-cmake/string) | x86-64 memory and string routines and the earlier [`inline_memcpy`](https://github.com/ClickHouse/ClickHouse/tree/34a648135d4cb21414ed222453066c1d3a433211/base/glibc-compatibility/memcpy). Copyright 2016-2026 ClickHouse, Inc. [Apache 2.0](Apache-2.0.txt). The [LLVM sources and headers](https://github.com/ClickHouse/llvm-project/tree/6037686a65a3e8113181ce6a90a0c92d04a065e6) use [Apache 2.0 with LLVM exceptions](LLVM.txt). |
| [FastMemcpy](https://github.com/skywind3000/FastMemcpy) | SSE and AVX versions from ClickHouse’s `utils/memcpy-bench`. [MIT license](FastMemcpy.txt) |
| [Cosmopolitan](https://github.com/jart/cosmopolitan) | `memcpy_jart.S` from ClickHouse’s `utils/memcpy-bench`. [Copyright and permission notice](Cosmopolitan.txt) |

The kit keeps `libuclibc.a` separate from the harness. `build-libs.sh` selects
the upstream sources, `src/wrap/uclibc.h` supplies the internal macros and
`extract.sh` prefixes symbols with `uclibc_`. To relink with a modified
library, replace `lib/libuclibc.a` in the build directory and rerun `build.sh`.
