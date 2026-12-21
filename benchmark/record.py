#!/usr/bin/env python3
"""Turn a raw results directory into the result record that the web page reads.

  ./record.py results/<arch>-<host> [name]

Writes ../results/<name>.json and prints its path; afterwards run ../generate-results.sh.
The name defaults to <arch>-<cpu>, e.g. aarch64-neoverse-v2. The host name is not used
and does not end up in the record.

A record is one JSON object:

  machine   the record's name, same as the file name
  arch,cpu  shown on the page as "<arch>, <cpu>"
  date, kernel, glibc, clang
            when and on what the run was made, and the compilers that built the
            implementations and the harness (from env.txt)
  libraries source revisions and versions used to build the implementations
  targets   compiler flags by ISA label
  run       CPU pinning, machine settings and timing parameters when available
  sha256    digests of the binaries and the source and distribution files
  impls     [{"name": "musl-v3", "dup": {...}, "variant": {...}}, ...]
            dup:     bench -> implementation whose machine code is byte-identical; the
                     numbers are that implementation's, it was not measured again
            variant: bench -> the internal function glibc dispatched to
            measurement (optional): metadata from a separate run of this
                     implementation on the same CPU model and test points.
                     Use its library versions and digests for these rows.
  points    what was measured:
            {"bench", "mode": "sweep", "threads", "align", "size"}   fixed size per call
            {"bench", "mode": "dist", "threads", "dist", "window"}   random sizes
  results   [impl, point, ns, cycles, instructions, GB/s], impl and point being indexes
            into the two lists above; a value that was not measured is null
  checks    [impl name, function, test, "REQ" | "INFO", status, detail, checks, fails]
            older records omit the last two fields
"""
import glob
import json
import os
import re
import sys

from report import BENCH_ORDER, read_csv, resolve_dups

ROOT = os.path.dirname(os.path.abspath(__file__))

ARM_PARTS = {"0xd03": "Cortex-A53", "0xd05": "Cortex-A55", "0xd08": "Cortex-A72", "0xd0b": "Cortex-A76",
             "0xd0c": "Neoverse-N1", "0xd40": "Neoverse-V1", "0xd49": "Neoverse-N2", "0xd4f": "Neoverse-V2",
             "0xd8e": "Neoverse-N3", "0xd84": "Neoverse-V3", "0x022": "Icestorm-M1", "0x023": "Firestorm-M1"}


def machine_info(d):
    """arch and CPU model from the directory name and env.txt, plus when and on what it ran."""
    tag = os.path.basename(d.rstrip("/"))
    info = {"arch": tag.split("-")[0], "cpu": ""}
    run = {}
    part = ""
    env = os.path.join(d, "env.txt")
    for line in open(env).read().splitlines() if os.path.exists(env) else []:
        m = re.fullmatch(r"arch: (x86_64|aarch64)", line)
        if m:
            info["arch"] = m.group(1)
        m = re.fullmatch(r"pin: (\d+) threads cpus: ([0-9,-]*)", line)
        if m:
            run.update(cpu=int(m.group(1)), thread_cpus=m.group(2))
        m = re.fullmatch(r"(governor|boost|thp|L1d cache|L2 cache|L3 cache):\s*(\S.*)", line)
        if m:
            run[m.group(1)] = m.group(2)
        m = re.fullmatch(r"target (\w+): (.+)", line)
        if m:
            info.setdefault("targets", {})[m.group(1)] = m.group(2)
        m = re.fullmatch(r"([0-9a-f]{64})  (bench|check|sources)", line)
        if m:
            info.setdefault("sha256", {})[m.group(2)] = m.group(1)
        m = re.match(r"cpu model \(pinned\):\s*(\S.*)", line)
        if m and m.group(1).strip() != "-":
            info["cpu"] = m.group(1).strip()
        m = re.match(r"(model name|CPU part)\s*:\s*(.*)", line)
        if m and not part:
            part = ARM_PARTS.get(m.group(2).strip(), m.group(2).strip())
        m = re.match(r"date: (\d{4}-\d\d-\d\d)", line)
        if m:
            info["date"] = m.group(1)
        m = re.match(r"kernel: (.+)", line)
        if m:
            info["kernel"] = m.group(1)
        m = re.match(r"glibc: (.+)", line)
        if m:
            info["glibc"] = m.group(1)
        m = re.match(r"clang: (.+)", line)
        if m:
            info["clang"] = m.group(1).strip()
        m = re.match(r"libs ([^:]+): (.+)", line)
        if m:
            info.setdefault("libraries", {})[m.group(1)] = m.group(2)
    if run:
        info["run"] = run
    cpu = info["cpu"] or part
    cpu = re.sub(r"\s+\d+-Core Processor", "", cpu).replace("AMD ", "").replace("Intel(R) ", "")
    if tag.endswith("-qemu"):
        cpu = "qemu-user"
    info["cpu"] = cpu
    return info


def number(x):
    try:
        v = float(x)
        return None if v != v else round(v, 4)
    except (TypeError, ValueError):
        return None


def point_order(p):
    return (BENCH_ORDER.index(p["bench"]) if p["bench"] in BENCH_ORDER else 99, p["threads"],
            0 if p["mode"] == "sweep" else 1, p.get("align", ""), p.get("size", 0),
            p.get("dist", ""), p.get("window", ""))


def build(d):
    rec = machine_info(d)
    impls, points, results = [], [], []
    impl_idx, point_idx = {}, {}
    # Resolve aliases inside their own pass. The thread scaling CSV also contains a
    # one-thread baseline on its first CPU. Prefer the dedicated single-core run.
    paths = glob.glob(os.path.join(d, "bench*.csv"))
    scaling = os.path.join(d, "bench-threads.csv")
    direct = set()
    seen = set()
    timings = set()
    for path in sorted(paths, key=lambda p: (p == scaling, p)):
        for r in resolve_dups(read_csv([path])):
            if r["mode"] not in ("sweep", "dist") or not r["ns"]:
                continue
            if r.get("reps"):
                timings.add((int(r["reps"]), float(r["min_time_ms"])))
            point = {"bench": r["bench"], "mode": r["mode"], "threads": int(r["threads"])}
            if r["mode"] == "sweep":
                point.update(align=r["align"], size=int(r["size"]))
            else:
                point.update(dist=r["size"], window=r["window"])
            key = json.dumps(point, sort_keys=True)
            if key not in point_idx:
                point_idx[key] = len(points)
                points.append(point)
            identity = (r["impl"], point_idx[key])
            if path == scaling and r["threads"] == "1" and identity in direct:
                continue
            if os.path.basename(path) == "bench.csv":
                direct.add(identity)
            if identity in seen:
                raise ValueError(f"duplicate measurement for {r['impl']} at {point}")
            seen.add(identity)
            if r["impl"] not in impl_idx:
                impl_idx[r["impl"]] = len(impls)
                impls.append({"name": r["impl"], "dup": {}, "variant": {}})
            impl = impls[impl_idx[r["impl"]]]
            if r.get("dup_of"):
                impl["dup"][r["bench"]] = r["dup_of"]
            if r.get("variant"):
                impl["variant"][r["bench"]] = r["variant"]
            results.append([impl_idx[r["impl"]], point_idx[key], number(r["ns"]), number(r["cycles"]),
                            number(r["instructions"]), number(r["gbps_total"])])

    if len(timings) > 1:
        raise ValueError(f"inconsistent measurement settings: {timings}")
    if timings:
        reps, ms = timings.pop()
        rec.setdefault("run", {}).update(reps=reps, min_time_ms=ms, threads=sorted({p["threads"] for p in points}))
    order = sorted(range(len(points)), key=lambda i: point_order(points[i]))
    remap = {old: new for new, old in enumerate(order)}
    points = [points[i] for i in order]
    for r in results:
        r[1] = remap[r[1]]
    checks = [[r["impl"], r["func"], r["test"], r["kind"], r["status"], r["detail"],
               int(r["checks"]), int(r["fails"])]
              for r in read_csv(sorted(glob.glob(os.path.join(d, "check*.csv"))))]
    rec.update(impls=impls, points=points, results=results, checks=checks)
    return rec


def write(rec, path):
    """One list item per line, so that a record diffs well."""
    def one(x):
        return json.dumps(x, separators=(",", ":"), ensure_ascii=False)
    lists = ("impls", "points", "results", "checks")
    parts = [f"{one(k)}:{one(v)}" for k, v in rec.items() if k not in lists]
    parts += [f"{one(k)}:[\n" + ",\n".join(one(x) for x in rec[k]) + "\n]" for k in lists]
    with open(path, "w") as f:
        f.write("{\n" + ",\n".join(parts) + "\n}\n")


def main():
    if len(sys.argv) not in (2, 3) or sys.argv[1].startswith("-"):
        sys.exit(__doc__)
    rec = build(sys.argv[1])
    if not rec["results"] and not rec["checks"]:
        sys.exit(f"{sys.argv[1]}: no bench*.csv or check*.csv with results")
    if len(sys.argv) == 3:
        name = sys.argv[2]
    else:
        if not rec["cpu"]:
            sys.exit("could not tell the CPU model from env.txt; pass a name, e.g. ./record.py DIR aarch64-neoverse-v2")
        name = rec["arch"] + "-" + re.sub(r"[^a-z0-9]+", "-", rec["cpu"].lower()).strip("-")
    rec = {"machine": name, **rec}
    path = os.path.normpath(os.path.join(ROOT, "..", "results", name + ".json"))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    write(rec, path)
    print(path, f"{os.path.getsize(path) / 1e6:.1f} MB,", len(rec["impls"]), "impls,", len(rec["points"]), "points,",
          len(rec["checks"]), "checks")


if __name__ == "__main__":
    main()
