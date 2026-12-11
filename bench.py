#!/usr/bin/env python3
"""Măsoară durata totală a unei comenzi Linux pentru 1, 2, 4 și 8 fire."""

import argparse
import shlex
import statistics
import subprocess
import time

import matplotlib

matplotlib.use('Agg')
import matplotlib.pyplot as plt


THREAD_COUNTS = (1, 2, 4, 8)


def mean_seconds(command, repeats):
    samples = []
    for _ in range(repeats):
        start = time.perf_counter()
        subprocess.run(command, stdout=subprocess.DEVNULL, check=True)
        samples.append(time.perf_counter() - start)
    return statistics.mean(samples)


def save_plot(means, speedups):
    fig, (time_ax, speedup_ax) = plt.subplots(1, 2, figsize=(9, 4),
                                              constrained_layout=True)
    for ax, values, label in (
        (time_ax, means, "Timp mediu (s)"),
        (speedup_ax, speedups, "Speedup față de 1 fir (×)"),
    ):
        ax.plot(THREAD_COUNTS, values, marker="o")
        ax.set(xlabel="Număr de fire", ylabel=label, xticks=THREAD_COUNTS)
        ax.set_ylim(bottom=0)
        ax.grid(axis="y", alpha=0.3)
    fig.savefig("benchmark.png", dpi=150)
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog='Exemplu din Windows: wsl python3 bench.py "./app {threads}"',
    )
    parser.add_argument("template", help="Comandă și argumente în sintaxă shlex, cu {threads}.")
    parser.add_argument("--repeats", type=int, default=5, metavar="N",
                        help="Număr de rulări pentru fiecare configurație (implicit 5).")
    args = parser.parse_args()
    if args.repeats < 1:
        parser.error("--repeats trebuie să fie cel puțin 1")
    try:
        template = shlex.split(args.template)
    except ValueError as exc:
        parser.error(f"Șablon invalid ({exc})")
    if not any("{threads}" in arg for arg in template):
        parser.error("șablonul trebuie să conțină {threads}")

    means = []
    for threads in THREAD_COUNTS:
        command = [arg.replace("{threads}", str(threads)) for arg in template]
        try:
            means.append(mean_seconds(command, args.repeats))
        except (OSError, subprocess.CalledProcessError) as exc:
            parser.exit(1, f"Benchmark oprit la {threads} fire ({shlex.join(command)}): {exc}\n")

    speedups = [means[0] / elapsed for elapsed in means]
    print(f"{'Fire':>4}  {'Timp mediu (s)':>14}  {'Speedup':>9}")
    for threads, elapsed, speedup in zip(THREAD_COUNTS, means, speedups):
        print(f"{threads:4d}  {elapsed:14.6f}  {speedup:8.2f}×")
    save_plot(means, speedups)
    print("Grafic salvat în benchmark.png")


if __name__ == "__main__":
    main()
