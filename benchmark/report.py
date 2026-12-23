#!/usr/bin/env python3
"""Summarize results/<tag>/{check,bench}*.csv into results/REPORT.md (stdlib only).

  ./report.py [results-dir ...]     default: every dir under results/

Per host: correctness matrix, sweep tables (ns/call for small sizes, GB/s for
large), random-size distribution tables, thread scaling. With several hosts, a
cross-platform table compares the best variant of each library family.
"""
import csv
import glob
import os
import re
import sys
from collections import defaultdict

ROOT = os.path.dirname(os.path.abspath(__file__))
SMALL = [0, 1, 4, 8, 16, 32, 63, 128, 256, 512, 1024]
LARGE = [4096, 16384, 65536, 262144, 1 << 20, 8 << 20, 64 << 20, 256 << 20]
BENCH_ORDER = ["memcpy", "memmove", "memmove-fwd", "memmove-bwd", "memset", "memset0",
               "memcmp", "bcmp", "memchr", "strlen"]


def fmt_size(n):
    n = int(n)
    for s, u in ((30, "G"), (20, "M"), (10, "K")):
        if n >= 1 << s and n % (1 << s) == 0:
            return f"{n >> s}{u}"
    return str(n)


def family(impl):
    return re.sub(r"-(v\d|v8_2|v8|sve2?|mops|native|simd|scalar|mte|nt|sse2)$", "", impl)


def impl_key(impl):
    order = ["ref", "glibc", "musl", "llvm", "zig", "uclibc-ng", "freebsd", "bionic", "aor", "stringzilla",
             "pg83/str", "folly", "clickhouse", "fastmemcpy", "fastmemcpy_avx", "cosmo", "autovec", "rep"]
    f = family(impl)
    lvl = impl[len(f):]
    lvls = ["", "-v1", "-v8", "-v2", "-v8_2", "-v3", "-sve", "-v4", "-sve2", "-mops", "-native"]
    return (order.index(f) if f in order else 99, f, lvls.index(lvl) if lvl in lvls else 50, impl)


def read_csv(paths):
    rows = []
    for p in paths:
        with open(p, newline="") as f:
            rows += list(csv.DictReader(f))
    return rows


def resolve_dups(rows):
    """Rows with mode=dup get a copy of the measurements of the impl they duplicate."""
    by = defaultdict(list)
    for r in rows:
        if r["mode"] != "dup":
            by[(r["threads"], r["impl"], r["bench"])].append(r)
    out = [r for r in rows if r["mode"] != "dup"]
    for r in rows:
        if r["mode"] == "dup":
            for src in by.get((r["threads"], r["dup_of"], r["bench"]), []):
                c = dict(src)
                c["impl"], c["dup_of"] = r["impl"], r["dup_of"]
                out.append(c)
    return out


def table(header, body):
    lines = ["| " + " | ".join(header) + " |", "|" + "|".join("---" for _ in header) + "|"]
    lines += ["| " + " | ".join(str(c) for c in row) + " |" for row in body]
    return "\n".join(lines)


def check_section(d):
    rows = read_csv(sorted(glob.glob(os.path.join(d, "check*.csv"))))
    if not rows:
        return ""
    out = ["### Correctness\n"]
    impls = sorted({r["impl"] for r in rows}, key=impl_key)
    funcs = ["memcpy", "memmove", "memset", "memcmp", "bcmp", "memchr", "strlen"]
    cell = defaultdict(list)
    for r in rows:
        if r["kind"] == "REQ":
            cell[(r["impl"], r["func"])].append(r)
    body = []
    for i in impls:
        line = [i]
        for f in funcs:
            rs = cell.get((i, f))
            if not rs:
                line.append("")
                continue
            bad = [r for r in rs if r["status"] not in ("ok", "SKIP")]
            if not bad and any(r["status"] == "SKIP" for r in rs):
                line.append("partial" if any(r["status"] == "ok" for r in rs) else "skipped")
                continue
            line.append("ok" if not bad else "**" + ", ".join(
                r["test"] + ("" if r["status"] == "FAIL" else " (" + r["status"].lower() + ")") for r in bad) + "**")
        body.append(line)
    out.append("Required behavior (empty = not provided):\n")
    out.append(table(["impl"] + funcs, body))
    info_tests = sorted({(r["func"], r["test"]) for r in rows if r["kind"] == "INFO"},
                        key=lambda t: (funcs.index(t[0]), t[1]))
    status = {(r["impl"], r["func"], r["test"]): r["status"] for r in rows if r["kind"] == "INFO"}
    sym = {"SKIP": "skipped", "ERROR": "error", "ok": "yes", "FAIL": "no", "CRASH": "crash", "TIMEOUT": "timeout"}
    body = [[i] + [sym.get(status.get((i, f, t), ""), "") for f, t in info_tests] for i in impls]
    out.append("\nBeyond the standard (yes = property holds; `crash` on early-stop = reads past the first difference):\n")
    out.append(table(["impl"] + [f"{f}:{t}" for f, t in info_tests], body))
    fails = [r for r in rows if r["kind"] == "REQ" and r["status"] not in ("ok", "SKIP")]
    if fails:
        out.append("\nFirst failing case per required test:\n")
        out += [f"- `{r['impl']}` {r['func']}/{r['test']}: {r['status']} — {r['detail']}" for r in fails]
    return "\n".join(out) + "\n"


def sweep_tables(rows, bench, align="aligned"):
    pts = defaultdict(dict)
    for r in rows:
        if r["mode"] == "sweep" and r["bench"] == bench and r["align"] == align and r["threads"] == "1":
            pts[r["impl"]][int(r["size"])] = r
    if not pts:
        return ""
    impls = sorted(pts, key=impl_key)
    base = "glibc" if "glibc" in pts else None
    out = []
    for title, sizes, metric in (("ns/call", SMALL, "ns"), ("GB/s", LARGE, "gbps_per_thread")):
        sizes = [s for s in sizes if any(s in pts[i] for i in impls)]
        if not sizes:
            continue
        body = []
        for i in impls:
            line = [i + (" =" + pts[i][sizes[0]]["dup_of"] if pts[i].get(sizes[0], {}).get("dup_of") else "")]
            for s in sizes:
                r = pts[i].get(s)
                if not r:
                    line.append("")
                    continue
                v = float(r[metric])
                txt = f"{v:.2f}" if metric == "ns" else f"{v:.1f}"
                if base and s in pts[base] and i != base:
                    b = float(pts[base][s][metric])
                    if b > 0 and v > 0:
                        rel = (b / v) if metric == "ns" else (v / b)
                        if rel >= 1.15:
                            txt = f"**{txt}**"
                        elif rel <= 0.87:
                            txt = f"_{txt}_"
                line.append(txt)
            body.append(line)
        out.append(f"\n{bench}, {align}, {title} (bold ≥15% better than glibc, italic ≥15% worse):\n")
        out.append(table(["impl"] + [fmt_size(s) for s in sizes], body))
    return "\n".join(out) + "\n"


def dist_tables(rows, bench):
    pts = defaultdict(dict)
    cols = []
    for r in rows:
        if r["mode"] == "dist" and r["bench"] == bench and r["threads"] == "1":
            k = (r["size"], r["window"])
            pts[r["impl"]][k] = r
            if k not in cols:
                cols.append(k)
    if not pts:
        return ""
    impls = sorted(pts, key=impl_key)
    body = []
    for i in impls:
        line = [i]
        best = {k: min(float(pts[j][k]["ns"]) for j in impls if k in pts[j]) for k in cols}
        for k in cols:
            r = pts[i].get(k)
            if not r:
                line.append("")
                continue
            v = float(r["ns"])
            line.append(f"**{v:.2f}**" if v <= best[k] * 1.02 else f"{v:.2f}")
        body.append(line)
    return (f"\n{bench}, random sizes, ns/call (bold = within 2% of best):\n\n"
            + table(["impl"] + [f"{d} @{w}" for d, w in cols], body) + "\n")


def thread_tables(d):
    rows = resolve_dups(read_csv(glob.glob(os.path.join(d, "bench-threads.csv"))))
    if not rows:
        return ""
    out = ["### Thread scaling (aggregate GB/s)\n"]
    for bench in BENCH_ORDER:
        pts = defaultdict(dict)
        cols = []
        for r in rows:
            if r["bench"] != bench or r["mode"] == "dup":
                continue
            if r["mode"] == "sweep":
                k = (r["threads"], fmt_size(r["size"]))
            else:
                k = (r["threads"], r["size"] + "@" + r["window"])
            pts[r["impl"]][k] = r
            if k not in cols:
                cols.append(k)
        if not pts:
            continue
        cols.sort(key=lambda k: (k[1], int(k[0])))
        impls = sorted(pts, key=impl_key)
        body = [[i] + [f"{float(pts[i][k]['gbps_total']):.0f}" if k in pts[i] else "" for k in cols] for i in impls]
        out.append(f"\n{bench}:\n")
        out.append(table(["impl"] + [f"{s} T={t}" for t, s in cols], body))
    return "\n".join(out) + "\n"


def host_section(d):
    tag = os.path.basename(d.rstrip("/"))
    out = [f"## {tag}\n"]
    env = os.path.join(d, "env.txt")
    if os.path.exists(env):
        lines = open(env).read().splitlines()
        keep = [l for l in lines if re.match(r"(date|arch|cross|kernel|model name|CPU part|L1d|L2|L3|governor|boost|thp|glibc:|clang|pin)", l)]
        out.append("```\n" + "\n".join(keep) + "\n```\n")
        glibc = [l for l in lines if l.startswith("glibc ")]
        if glibc:
            out.append("glibc resolved variants (memcpy memmove memset memcmp bcmp memchr strlen):\n```\n"
                       + "\n".join(glibc) + "\n```\n")
    out.append(check_section(d))
    figs = sorted(glob.glob(os.path.join(d, "fig-*.png")))
    if figs:
        out.append("### Charts (`./plots.py`; best ISA variant per library, full numbers in the tables below)\n")
        out += [f"![{os.path.basename(f)}]({tag}/{os.path.basename(f)})\n" for f in figs]
    paths = [p for p in glob.glob(os.path.join(d, "bench*.csv")) if not p.endswith("bench-threads.csv")]
    rows = resolve_dups(read_csv(sorted(paths)))
    if rows:
        out.append("### Fixed-size sweep (1 thread, hot buffers)\n")
        for b in BENCH_ORDER:
            out.append(sweep_tables(rows, b))
        out.append("### Random sizes (1 thread)\n")
        out.append("Google fleet distributions from llvm-libc plus synthetic ones; offsets random in a window "
                   "of the given size; memcpy/memmove alternate direction.\n")
        for b in BENCH_ORDER:
            out.append(dist_tables(rows, b))
    out.append(thread_tables(d))
    return "\n".join(x for x in out if x)


def cross_section(dirs):
    """Best ISA variant per family, per host, for a few representative points."""
    per = {}
    for d in dirs:
        paths = [p for p in glob.glob(os.path.join(d, "bench*.csv")) if not p.endswith("bench-threads.csv")]
        rows = resolve_dups(read_csv(paths))
        if rows:
            per[os.path.basename(d.rstrip("/"))] = rows
    if len(per) < 2:
        return ""
    points = [("memcpy", "sweep", "32"), ("memcpy", "sweep", "1024"), ("memcpy", "sweep", "1048576"),
              ("memcpy", "dist", "MemcpyGoogleA"), ("memset", "dist", "MemsetGoogleA"),
              ("memcmp", "dist", "MemcmpGoogleA"), ("memchr", "sweep", "4096"), ("strlen", "sweep", "4096")]
    out = ["## Cross-platform: best variant per library (ns/call, lower is better)\n"]
    for tag, rows in per.items():
        best = defaultdict(dict)
        for r in rows:
            if r["threads"] != "1":
                continue
            for p in points:
                if r["bench"] == p[0] and r["mode"] == p[1] and r["size"] == p[2] \
                        and r.get("align", "") in ("aligned", "random") \
                        and (r["mode"] == "sweep" or r["window"] == "32K"):
                    f = family(r["impl"])
                    v = float(r["ns"])
                    if p not in best[f] or v < best[f][p][0]:
                        best[f][p] = (v, r["impl"])
        fams = sorted(best, key=lambda f: impl_key(f))
        body = [[f] + [f"{best[f][p][0]:.2f} ({best[f][p][1]})" if p in best[f] else "" for p in points] for f in fams]
        out.append(f"\n{tag}:\n")
        out.append(table(["family"] + [f"{b} {fmt_size(s) if s.isdigit() else s}" for b, _, s in points], body))
    return "\n".join(out) + "\n"


def main():
    dirs = sys.argv[1:] or sorted(d for d in glob.glob(os.path.join(ROOT, "results", "*")) if os.path.isdir(d))
    parts = ["# libc memory function benchmark\n",
             "Generated by `./report.py`. Implementations are called through function pointers "
             "(no PLT, no inlining) so every library pays the same call overhead. "
             "`=X` marks an ISA variant whose code is byte-identical to X (not re-measured).\n"]
    parts.append(cross_section(dirs))
    parts += [host_section(d) for d in dirs]
    path = os.path.join(ROOT, "results", "REPORT.md")
    with open(path, "w") as f:
        f.write("\n".join(p for p in parts if p))
    print(path)


if __name__ == "__main__":
    main()
