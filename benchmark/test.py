"""Run with python3 test.py after a native Linux build. No results are published."""
import csv
import os
from pathlib import Path
import re
import resource
import shutil
import subprocess
import tempfile
import unittest

import record

ROOT = Path(__file__).resolve().parent
BUILD = ROOT / "build" / os.uname().machine
CPUS = sorted(os.sched_getaffinity(0))


class HarnessTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir=BUILD)
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name)

    def invoke(self, binary, *args, status=0, output="test.csv", threads=1):
        path = self.out / output
        cmd = [BUILD / binary, *args, "-o", path]
        if binary == "bench":
            mask = ",".join(map(str, CPUS[:threads]))
            cmd = ["taskset", "-c", mask, *cmd, "--threads", str(threads), "--min-time", "1", "--reps", "1"]
        proc = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
        self.assertEqual(proc.returncode, status, proc.stdout + proc.stderr)
        if not status:
            with path.open(newline="") as f:
                return list(csv.DictReader(f))

    def test_checker(self):
        self.invoke("check", "--selftest")
        rows = self.invoke("check", "--quick", "-i", "ref")
        self.assertEqual(sum(r["status"] == "SKIP" for r in rows if r["kind"] == "REQ"), 7)
        for r in rows:
            if r["kind"] == "REQ":
                self.assertEqual(r["status"], "ok" if int(r["checks"]) else "SKIP")
        self.invoke("check", "-i", "missing", status=2)
        self.invoke("check", "--quick", "-t", "copy-large", "-i", "ref", status=2)

    def test_zig(self):
        listing = subprocess.check_output([BUILD / "bench", "--list"], text=True)
        names = [s.split()[0] for s in listing.splitlines() if s.startswith("zig-") and "unavailable" not in s]
        self.assertTrue(names)
        # Multi-megabyte copies catch LLVM folding the copy loop into a recursive call.
        checks = self.invoke("check", "-i", ",".join(names), "-f", "memcpy", "-t", "copy")
        self.assertCountEqual([(r["impl"], r["status"]) for r in checks], [(name, "ok") for name in names])
        rows = self.invoke("bench", "-m", "sweep", "-i", ",".join(names), "--sizes", "256", "--align", "aligned")
        self.assertCountEqual([(r["impl"], r["bench"]) for r in rows],
                              [(name, bench) for name in names for bench in record.BENCH_ORDER])

    def test_uclibc_ng(self):
        rows = self.invoke("bench", "-m", "sweep", "-i", "uclibc-ng", "--sizes", "256", "--align", "aligned")
        self.assertEqual({r["impl"] for r in rows}, {"uclibc-ng"})
        self.assertCountEqual([r["bench"] for r in rows], record.BENCH_ORDER)

    @unittest.skipUnless(os.uname().machine == "x86_64", "pg83/str requires x86-64")
    def test_pg83_str(self):
        rows = self.invoke("bench", "-m", "sweep", "-i", "pg83/str", "--sizes", "64", "--align", "aligned")
        self.assertEqual({r["impl"] for r in rows}, {"pg83/str"})
        self.assertCountEqual([r["bench"] for r in rows], record.BENCH_ORDER)

    @unittest.skipUnless(os.uname().machine == "x86_64", "ClickHouse dispatch requires x86-64")
    def test_clickhouse(self):
        listing = subprocess.check_output([BUILD / "bench", "--list"], text=True)
        line, = [s for s in listing.splitlines() if s.split()[:1] == ["clickhouse"]]
        if "unavailable" in line:
            self.invoke("bench", "-m", "sweep", "-i", "clickhouse", "--sizes", "256", status=2)
            return
        rows = self.invoke("bench", "-m", "sweep", "-i", "clickhouse", "--sizes", "256", "--align", "aligned")
        self.assertEqual({r["impl"] for r in rows}, {"clickhouse"})
        self.assertCountEqual([r["bench"] for r in rows],
                              ["memcpy", "memmove", "memmove-fwd", "memmove-bwd", "memset", "memset0", "memchr", "strlen"])

    def test_folly(self):
        listing = subprocess.check_output([BUILD / "bench", "--list"], text=True)
        line, = [s for s in listing.splitlines() if s.split()[:1] == ["folly"]]
        if "unavailable" in line:
            self.assertEqual(os.uname().machine, "x86_64")
            self.invoke("bench", "-m", "sweep", "-i", "folly", "--sizes", "64", status=2)
            return
        rows = self.invoke("bench", "-m", "sweep", "-i", "folly", "--sizes", "256", "--align", "aligned")
        self.assertEqual({r["impl"] for r in rows}, {"folly"})
        self.assertCountEqual([r["bench"] for r in rows],
                              ["memcpy", "memmove", "memmove-fwd", "memmove-bwd", "memset", "memset0"])
        if os.uname().machine == "aarch64":
            # A static pointer to a PLT stub shows up as a weak function instead of an IFUNC.
            symbols = subprocess.check_output(["nm", "--defined-only", BUILD / "bench"], text=True)
            for func in ("memcpy", "memmove", "memset"):
                self.assertRegex(symbols, rf"(?m)^[0-9a-f]+ i folly_{func}$")

    @unittest.skipUnless(shutil.which("clang"), "requires clang")
    def test_selftest_rejects_setup_failure(self):
        # A failed mprotect must never count as a successful planted guard fault.
        lib = self.out / "deny.so"
        subprocess.run(["clang", "-x", "c", "-shared", "-fPIC", "-", "-o", lib], check=True,
                       input=b"int mprotect(void *a, unsigned long len, int flags) { return -1; }")
        proc = subprocess.run([BUILD / "check", "--selftest"], cwd=ROOT, capture_output=True,
                              env={**os.environ, "LD_PRELOAD": str(lib)})
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn(b"got ERROR", proc.stderr)

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("clang", "llvm-ar", "llvm-readelf")),
                         "requires the library build tools")
    def test_relocations(self):
        # Same branch bytes, different helper targets.
        (self.out / "lib").mkdir()
        obj = self.out / "0.o"
        variants = self.out / "variants.h"
        for variant in ("v1", "v2"):
            code = f"extern void helper_{variant}(void); void bench_memcpy(void) {{ helper_{variant}(); }}"
            subprocess.run(["clang", "-x", "c", "-O2", "-ffunction-sections", "-c", "-", "-o", obj],
                           input=code.encode(), check=True)
            subprocess.run(["llvm-ar", "rcs", self.out / "lib" / f"libdemo_{variant}.a", obj], check=True)
            with variants.open("a") as out:
                print(f'VARIANT(demo, {variant}, "test")', file=out)
        env = {**os.environ, "BUILD_DIR": str(self.out.relative_to(ROOT))}
        subprocess.run(["./dedupe.sh"], cwd=ROOT, check=True, env=env)
        self.assertNotIn("DUP(", (self.out / "dups.h").read_text())
        with variants.open("a") as out:
            print('VARIANT(demo, v2, "repeat")', file=out)
        proc = subprocess.run(["./dedupe.sh"], cwd=ROOT, capture_output=True, env=env)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn(b"duplicate variant", proc.stderr)

    def test_selected_duplicate(self):
        listing = subprocess.check_output([BUILD / "bench", "--list"], text=True)
        available = {line.split()[0] for line in listing.splitlines() if line and "unavailable" not in line}
        for alias, func, target in re.findall(r'DUP\("([^"]+)", "([^"]+)", "([^"]+)"\)', (BUILD / "dups.h").read_text()):
            if {alias, target} <= available:
                args = ["-m", "sweep", "-f", func, "--sizes", "64", "--align", "aligned"]
                row, = self.invoke("bench", *args, "-i", alias)
                self.assertEqual((row["impl"], row["mode"]), (alias, "sweep"))
                rows = self.invoke("bench", *args, "-i", alias + "," + target)
                self.assertEqual({r["impl"]: r["dup_of"] for r in rows}, {alias: target, target: ""})
                return
        self.skipTest("build has no usable duplicate pair")

    @unittest.skipUnless(len(CPUS) >= 2, "requires two allowed CPUs")
    def test_bandwidth(self):
        row, = self.invoke("bench", "-m", "dist", "-i", "glibc", "-f", "memcpy",
                           "--dists", "MemcpyGoogleQ", threads=2)
        # Byte totals for the two deterministic 8192-call plans. Both CSV
        # operands are rounded to the closest 0.001.
        wall, gbps = float(row["wall_ns"]), float(row["gbps_total"])
        self.assertAlmostEqual(wall * gbps, (174267 + 163176) / 8192, delta=0.0005 * (wall + gbps + 1))

    def test_record(self):
        args = ["-m", "sweep", "-f", "memcpy", "-i", "glibc", "--align", "aligned"]
        main, = self.invoke("bench", *args, "--sizes", "32", output="bench.csv")
        self.invoke("bench", *args, "--sizes", "32,64", output="bench-threads.csv")
        rec = record.build(str(self.out))
        self.assertEqual([p["size"] for p in rec["points"]], [32, 64])
        self.assertEqual(len(rec["results"]), 2)
        self.assertEqual(rec["run"], {"reps": 1, "min_time_ms": 1, "threads": [1]})
        self.assertEqual(rec["results"][0][2], float(main["ns"]))
        self.invoke("bench", *args, "--sizes", "32,32", output="bench.csv")
        with self.assertRaisesRegex(ValueError, "duplicate measurement"):
            record.build(str(self.out))


if __name__ == "__main__":
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    unittest.main()
