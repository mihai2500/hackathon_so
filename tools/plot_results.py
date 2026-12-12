#!/usr/bin/env python3
"""Validate the observer matrix and draw three figures without running benchmarks."""

import argparse
import json
from collections import Counter
from itertools import product
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import Patch
from matplotlib.ticker import MaxNLocator, StrMethodFormatter

WORKLOADS = ("market-data", "cpu-intensive", "io-intensive")
IPCS = {"shm": "SHM", "unix": "UNIX", "net": "TCP"}
ROLES = ("producer", "consumer")
HIST = "syscall_duration_histogram"
COUNTERS = ("syscall_count", "syscall_errors", "unmatched_exits", "start_failures")
BUCKETS = ("<10 µs", "10–<100 µs", "100 µs–<1 ms", "1–<10 ms", "≥10 ms")
INK, BLUE, TEAL, ORANGE = "#162e46", "#255da1", "#087e78", "#ca5312"
COLORS = (BLUE, "#65c3ca", "#d9dfea", "#f38c32", "#982d56")


def natural(n):
    return type(n) is int and n >= 0


def validate(row, bonus):
    fields = ("timestamp", "pid", *COUNTERS)
    if (not isinstance(row, dict) or not all(natural(row.get(k)) for k in fields)
            or not row["pid"]):
        raise ValueError("expected a positive PID and nonnegative integer fields")
    bins = row.get(HIST)
    if not isinstance(bins, list) or len(bins) != 5 or not all(map(natural, bins)):
        raise ValueError("expected five nonnegative integer buckets")
    if sum(bins) != row["syscall_count"]:
        raise ValueError("bucket sum differs from syscall_count")
    if not bonus and "top_syscalls" not in row:
        return
    top = row.get("top_syscalls")
    if not isinstance(top, list) or len(top) > 5:
        raise ValueError("expected at most five top_syscalls entries")
    for item in top:
        keys = ("id", "count", "errors", "total_us", "max_us")
        if (not isinstance(item, dict) or not isinstance(item.get("name"), str)
                or not item["name"].strip() or not all(natural(item.get(k)) for k in keys)
                or item["max_us"] > item["total_us"] or item["errors"] > item["count"]):
            raise ValueError("invalid top_syscalls entry")
    if any(a["total_us"] < b["total_us"] for a, b in zip(top, top[1:])):
        raise ValueError("top_syscalls out of order")


def read_capture(path, bonus=False):
    rows = []
    with path.open(encoding="utf-8") as stream:
        for line_no, line in enumerate(stream, 1):
            try:
                row = json.loads(line)
                validate(row, bonus)
                if rows and row["pid"] != rows[0]["pid"]:
                    raise ValueError("PID changed")
            except ValueError as exc:
                raise ValueError(f"{path}:{line_no}: {exc}") from exc
            rows.append(row)
    if not rows:
        raise ValueError(f"{path}: empty capture, no measured distribution")
    idle = [i for i, r in enumerate(rows, 1) if not r["syscall_count"]]
    steps = [(i, b["timestamp"] - a["timestamp"])
             for i, (a, b) in enumerate(zip(rows, rows[1:]), 2)
             if b["timestamp"] - a["timestamp"] != 1]
    total = sum(r["syscall_count"] for r in rows)
    print(f"{path}: {total:,} calls / {len(rows)} samples, idle rows {idle}, "
          f"irregular steps (row, seconds) {steps}")
    if bonus:
        leaders = Counter(r["top_syscalls"][0]["name"] if r["top_syscalls"] else "unreported"
                          for r in rows if r["syscall_count"])
        print("  Leaders in active samples:", dict(leaders))
    return rows


def shares(rows):
    counts = [sum(column) for column in zip(*(row[HIST] for row in rows))]
    total = sum(counts)
    return [100 * n / total for n in counts] if total else None


def canvas(title, height):
    fig = plt.figure(figsize=(12, height))
    fig.suptitle(title, x=0.035, y=0.96, ha="left", fontsize=21, weight="bold")
    return fig


def activity(data):
    fig = canvas("I/O-intensive   /   Calls over time", 8.6)
    panels = fig.subplots(3, 1, sharex=True)
    fig.subplots_adjust(left=.13, right=.965, bottom=.105, top=.82, hspace=.82)
    runs = [("net", "producer", BLUE), ("unix", "producer", TEAL),
            ("shm", "consumer", ORANGE)]
    for ax, (ipc, role, color) in zip(panels, runs):
        rows = data["io-intensive", ipc, role]
        times = [r["timestamp"] - rows[0]["timestamp"] for r in rows]
        calls = [r["syscall_count"] for r in rows]
        for a, b in zip(times, times[1:]):
            if b - a > 1:
                ax.axvspan(a + .5, b - .5, color="#e2e8ef")
                ax.text((a + b) / 2, .5, "Gap", ha="center", transform=ax.get_xaxis_transform())
        ax.vlines(times, 0, calls, lw=3, color=color)
        ax.scatter(times, calls, s=60, color=color, zorder=3)
        peak = max(calls)
        ax.set_ylim(-.09 * (peak or 1), 1.22 * (peak or 1))
        ax.set_title(f"{IPCS[ipc]} {role}", loc="left", color=color, weight="bold")
        active = sum(c > 0 for c in calls)
        ax.set_title(f"{active} of {len(rows)} active    ·    Peak {peak:,}    ·    "
                     f"Mean {sum(calls) / len(rows):,.2f}", loc="right", fontsize=13)
        ax.yaxis.set_major_locator(MaxNLocator(3, integer=True))
        ax.yaxis.set_major_formatter(StrMethodFormatter("{x:,.0f}"))
        ax.grid(axis="y")
    panels[-1].xaxis.set_major_locator(MaxNLocator(12, integer=True))
    panels[-1].set_xlabel("Seconds since each run’s first sample")
    fig.supylabel("Matched calls per nominal one-second sample", x=.02, fontsize=14)
    fig.text(.035, .875, "Separate runs and y-scales. Dots at zero are idle samples. "
             "Shading marks missing timestamps.", fontsize=12)
    return fig


def latency(data):
    fig = canvas("Syscall duration   /   Share of matched calls", 7.6)
    panels = fig.subplots(1, 2)
    fig.subplots_adjust(left=.145, right=.895, bottom=.125, top=.74, wspace=.65)
    fig.legend([Patch(color=c) for c in COLORS], BUCKETS, loc="upper center",
               bbox_to_anchor=(.5, .89), ncol=5, frameon=False, columnspacing=1.3)
    for ax, role in zip(panels, ROLES):
        ax.set_title(role.capitalize(), loc="left", weight="bold")
        ax.text(1.05, 1.023, "≥1 ms", transform=ax.transAxes, weight="bold", color=ORANGE)
        labels = []
        for y, (work, ipc) in enumerate(product(WORKLOADS[1:], IPCS)):
            label = "CPU" if work == "cpu-intensive" else "I/O"
            labels.append(f"{label}  ·  {IPCS[ipc]}")
            pct = shares(data[work, ipc, role])
            if not pct:
                ax.text(1, y, "No matched calls", va="center")
                continue
            left = 0
            for value, color in zip(pct, COLORS):
                ax.barh(y, value, left=left, color=color, height=.65)
                left += value
            ax.text(105, y, f"{sum(pct[3:]):.2f}%", color=INK, va="center", weight="bold")
        ax.axhline(2.5, color="#becbd7", lw=1)
        ax.set(yticks=range(6), yticklabels=labels, ylim=(5.6, -.6), xlim=(0, 100),
               xticks=[0, 25, 50, 75, 100], xlabel="Share of calls (%)")
        ax.grid(axis="x")
    return fig


def attribution(bonus):
    fig = canvas("I/O shared memory   /   Time by syscall type", 6.7)
    fig.text(.035, .855, "Second sample of each run    ·    Ranked by total elapsed time",
             fontsize=14)
    panels = fig.subplots(2, 1, sharex=True)
    fig.subplots_adjust(left=.15, right=.69, bottom=.15, top=.73, hspace=.62)
    for role, ax, color in zip(ROLES, panels, (BLUE, TEAL)):
        rows = bonus[role]
        top = rows[1]["top_syscalls"] if len(rows) >= 2 else []
        ax.set_title(role.capitalize(), loc="left", color=color, weight="bold")
        for x, label in ((1.24, "Total (µs)"), (1.49, "Calls")):
            ax.text(x, 1.04, label, ha="right", transform=ax.transAxes, weight="bold")
        if not top:
            ax.text(.05, .5, "No data for sample 2", transform=ax.transAxes)
        for y, item in enumerate(top):
            # A dot keeps sub-pixel durations visible on the common linear scale.
            ax.hlines(y, 0, item["total_us"], color=color, lw=5)
            ax.scatter(item["total_us"], y, color=color, s=90, zorder=3, clip_on=False)
            for x, key in ((1.24, "total_us"), (1.49, "count")):
                ax.text(x, y, f"{item[key]:,}", transform=ax.get_yaxis_transform(),
                        va="center", ha="right", weight="bold" if y == 0 else "normal")
        ax.set(yticks=range(len(top)), yticklabels=[s["name"] for s in top],
               ylim=(max(len(top), 1) - .5, -.5))
        ax.grid(axis="x")
    panels[-1].set_xlim(left=0)
    panels[-1].xaxis.set_major_formatter(StrMethodFormatter("{x:,.0f}"))
    panels[-1].set_xlabel("Total elapsed time (µs)")
    return fig


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, default=Path("results"))
    parser.add_argument("--output", type=Path, default=Path("figures"))
    args = parser.parse_args()
    try:
        base = {key: read_capture(args.input / ("-".join(key) + ".json"))
                for key in product(WORKLOADS, IPCS, ROLES)}
        bonus = {role: read_capture(args.input / "bonus" / f"io-intensive-shm-{role}.json", True)
                 for role in ROLES}
        args.output.mkdir(parents=True, exist_ok=True)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    rows = [r for run in base.values() for r in run]
    print(f"Baseline: {len(rows)} rows", {k: sum(r[k] for r in rows) for k in COUNTERS})
    plt.rcParams.update({"font.size": 13, "text.color": INK, "axes.labelcolor": INK,
                         "axes.titlepad": 10, "axes.axisbelow": True, "grid.color": "#dfe6ed",
                         "xtick.color": INK, "ytick.color": INK, "xtick.major.size": 0,
                         "ytick.major.size": 0, "xtick.major.pad": 8, "ytick.major.pad": 8,
                         **{f"axes.spines.{side}": False for side in ("left", "right", "top", "bottom")}})
    for name, plot, captures in [("syscall-activity", activity, base),
                                 ("latency-distribution", latency, base),
                                 ("syscall-attribution", attribution, bonus)]:
        fig = plot(captures)
        fig.savefig(args.output / f"{name}.png", dpi=160, bbox_inches="tight", pad_inches=.3)
        plt.close(fig)


if __name__ == "__main__":
    main()
