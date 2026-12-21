#!/usr/bin/env python3
"""Charts for results/<tag>/ -> results/<tag>/fig-*.png (needs matplotlib).

One line per library family, using that family's best ISA variant for the bench
(lowest geometric-mean ns over the plotted sizes) -- the full per-variant numbers are
in REPORT.md's tables. Colors are fixed per family across all charts and hosts.
"""
import glob
import math
import os
import sys
from collections import defaultdict

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.ticker import FixedLocator, FuncFormatter, NullLocator  # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from report import family, fmt_size, read_csv, resolve_dups  # noqa: E402

# Validated categorical palette (light), fixed order; color follows the family.
FAMILY_COLOR = {
    "glibc": "#2a78d6", "llvm": "#eb6834", "musl": "#1baf7a", "freebsd": "#eda100",
    "bionic": "#e87ba4", "stringzilla": "#008300", "clickhouse": "#6250d6", "aor": "#e34948",
    "pg83/str": "#007d8a", "folly": "#a05396",
}
INK, INK2, MUTED, GRID, AXIS, SURFACE = "#0b0b0b", "#52514e", "#898781", "#e1e0d9", "#c3c2b7", "#fcfcfb"

plt.rcParams.update({
    "font.family": "sans-serif", "font.size": 10, "axes.edgecolor": AXIS, "axes.labelcolor": INK2,
    "xtick.color": MUTED, "ytick.color": MUTED, "axes.facecolor": SURFACE, "figure.facecolor": SURFACE,
    "axes.grid": True, "grid.color": GRID, "grid.linewidth": 0.6, "axes.spines.top": False,
    "axes.spines.right": False, "legend.frameon": False, "axes.titlecolor": INK, "axes.titlesize": 11,
})


def best_variants(rows, bench, sizes):
    """family -> (impl, {size: row}) choosing the variant with the lowest geomean ns."""
    by = defaultdict(dict)
    for r in rows:
        if r["mode"] == "sweep" and r["bench"] == bench and r["align"] == "aligned" and r["threads"] == "1":
            by[r["impl"]][int(r["size"])] = r
    best = {}
    for impl, pts in by.items():
        fam = family(impl)
        if fam not in FAMILY_COLOR or impl.startswith("glibc-"):
            continue
        common = [s for s in sizes if s in pts and float(pts[s]["ns"]) > 0]
        if len(common) < len(sizes) * 0.8:
            continue
        g = sum(math.log(float(pts[s]["ns"])) for s in common) / len(common)
        if fam not in best or g < best[fam][0]:
            best[fam] = (g, impl, pts)
    return {f: (v[1], v[2]) for f, v in best.items()}


def size_axis(ax, sizes):
    ax.set_xscale("log", base=2)
    ticks = [s for s in sizes if s & (s - 1) == 0][:: max(1, len(sizes) // 9)]
    ax.xaxis.set_major_locator(FixedLocator(ticks))
    ax.xaxis.set_minor_locator(NullLocator())
    ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: fmt_size(int(v))))
    ax.set_xlabel("size (bytes)")


def line_panel(ax, fams, sizes, metric, ylabel, title, log_y=False, labels=True):
    ends = []
    for fam in FAMILY_COLOR:
        if fam not in fams:
            continue
        impl, pts = fams[fam]
        xs = [s for s in sizes if s in pts]
        ys = [float(pts[s][metric]) for s in xs]
        ax.plot(xs, ys, color=FAMILY_COLOR[fam], linewidth=2, marker="o", markersize=3.5,
                markeredgecolor=SURFACE, markeredgewidth=1, label=f"{fam} ({impl})", solid_capstyle="round")
        if xs:
            ends.append((ys[-1], fam))
    size_axis(ax, sizes)
    ax.set_ylabel(ylabel)
    ax.set_title(title, loc="left")
    if log_y:
        ax.set_yscale("log")
        ax.yaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g}"))
    else:
        ax.set_ylim(bottom=0)
    if not (labels and ends):
        return
    # direct labels at line ends, nudged apart in screen space (text in ink, not series color)
    ax.figure.canvas.draw()
    to_px, to_data = ax.transData.transform, ax.transData.inverted().transform
    ends.sort()
    last_px = None
    for y, fam in ends:
        px = to_px((sizes[-1], y))[1]
        if last_px is not None and px < last_px + 11:
            px = last_px + 11
        last_px = px
        ax.annotate(fam, (sizes[-1], y), xytext=(sizes[-1] * 1.15, to_data((0, px))[1]), color=INK2,
                    fontsize=8, va="center", annotation_clip=False)


def sweep_figure(rows, bench, tag, out):
    small = [1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096]
    large = [4096, 16384, 65536, 262144, 1 << 20, 4 << 20, 16 << 20, 64 << 20, 256 << 20]
    fs = best_variants(rows, bench, small)
    fl = best_variants(rows, bench, large)
    if not fs and not fl:
        return None
    fig, axes = plt.subplots(1, 2, figsize=(12, 4.4))
    line_panel(axes[0], fs, small, "ns", "ns per call, log scale (lower is better)", f"{bench}: small sizes",
               log_y=True)
    line_panel(axes[1], fl, large, "gbps_per_thread", "GB/s (higher is better)", f"{bench}: bandwidth",
               labels=False)
    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc="lower center", ncol=4, fontsize=8, bbox_to_anchor=(0.5, -0.02))
    fig.suptitle(f"{tag} — 1 thread, aligned, hot buffers; best ISA variant per library", x=0.01,
                 ha="left", color=INK2, fontsize=9)
    fig.tight_layout(rect=(0, 0.1, 0.97, 0.95))
    path = os.path.join(out, f"fig-{bench}.png")
    fig.savefig(path, dpi=130)
    plt.close(fig)
    return path


def thread_figure(d, tag):
    rows = resolve_dups(read_csv(glob.glob(os.path.join(d, "bench-threads.csv"))))
    if not rows:
        return None
    sizes = [1 << 20, 64 << 20]
    fig, axes = plt.subplots(1, len(sizes), figsize=(12, 4.2))
    for ax, size in zip(axes, sizes):
        by = defaultdict(dict)
        for r in rows:
            if r["mode"] == "sweep" and r["bench"] == "memcpy" and int(r["size"]) == size:
                by[r["impl"]][int(r["threads"])] = float(r["gbps_total"])
        best = {}
        for impl, pts in by.items():
            fam = family(impl)
            if fam in FAMILY_COLOR and not impl.startswith("glibc-") and pts:
                top = max(pts.values())
                if fam not in best or top > best[fam][0]:
                    best[fam] = (top, impl, pts)
        for fam in FAMILY_COLOR:
            if fam not in best:
                continue
            _, impl, pts = best[fam]
            xs = sorted(pts)
            ax.plot(xs, [pts[x] for x in xs], color=FAMILY_COLOR[fam], linewidth=2, marker="o",
                    markersize=4, markeredgecolor=SURFACE, label=f"{fam} ({impl})")
        ax.set_xscale("log", base=2)
        ts = sorted({t for p in by.values() for t in p})
        ax.xaxis.set_major_locator(FixedLocator(ts))
        ax.xaxis.set_minor_locator(NullLocator())
        ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: str(int(v))))
        ax.set_xlabel("threads (each pinned, private buffers)")
        ax.set_ylabel("aggregate GB/s")
        ax.set_ylim(bottom=0)
        ax.set_title(f"memcpy {fmt_size(size)} per call", loc="left")
    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc="lower center", ncol=4, fontsize=8, bbox_to_anchor=(0.5, -0.02))
    fig.suptitle(f"{tag} — thread scaling", x=0.01, ha="left", color=INK2, fontsize=9)
    fig.tight_layout(rect=(0, 0.1, 1, 0.95))
    path = os.path.join(d, "fig-threads.png")
    fig.savefig(path, dpi=130)
    plt.close(fig)
    return path


def main():
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "results")
    dirs = sys.argv[1:] or sorted(d for d in glob.glob(os.path.join(root, "*")) if os.path.isdir(d))
    for d in dirs:
        tag = os.path.basename(d.rstrip("/"))
        paths = [p for p in glob.glob(os.path.join(d, "bench*.csv")) if not p.endswith("bench-threads.csv")]
        rows = resolve_dups(read_csv(paths))
        for b in ("memcpy", "memmove-bwd", "memset", "memcmp", "memchr", "strlen"):
            p = sweep_figure(rows, b, tag, d) if rows else None
            if p:
                print(p)
        p = thread_figure(d, tag)
        if p:
            print(p)


if __name__ == "__main__":
    main()
