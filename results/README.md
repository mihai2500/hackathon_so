# Submission evidence

Open the [report](../REPORT.md) for the original experiment and the [bonus notes](../BONUS_NOTES.md) for the design decisions. All captures with one object per line use newline-delimited JSON, including workload files ending in `.json`.

| Evidence | Original measurements | Fresh execution |
|---|---|---|
| 18 workload captures | The 18 JSON files beside this index | [repeat/](repeat/) |
| Two additional I/O SHM runs | [bonus/](bonus/) | [repeat/bonus/](repeat/bonus/) |
| Per-file totals, idle samples and gaps | [audit.txt](audit.txt) | [repeat/audit.txt](repeat/audit.txt) |
| Activity, latency and syscall attribution | [figures/](figures/) | [repeat/figures/](repeat/figures/) |
| Scheduler, bursts, extended metrics, overhead and strace | [experiments/](experiments/) | [repeat/experiments/](repeat/experiments/) |

The original figures were regenerated from the original captures. The copies under [the report's figure paths](../figures/) and [experiment paths](../experiments/) preserve its links. Count these measurements once.

## What changed in the repeat

| Matrix only | Samples | Matched calls | Negative returns | Unmatched exits | Failed start inserts |
|---|---:|---:|---:|---:|---:|
| Original | 170 | 151,441 | 45 | 0 | 0 |
| Repeat | 170 | 151,554 | 42 | 18 | 0 |

All 18 unmatched exits occurred in the first sample, one per file. Each matched call contributes exactly one histogram entry. The two extra SHM runs are excluded from both rows.

The repeat ran under Ubuntu 24.04 on WSL2 with the integrated observer and Clang-optimized workloads. Each file represents a separate execution. The observer saw the selected process before it executed the workload binary. The launch gate can contribute early calls and an unmatched exit from a read that began before attachment. The last sample may be idle. Compare within each dataset. Do not combine the two matrices or treat their differences as a controlled performance comparison.

The optional [thread timings](repeat/experiments/thread-times.txt) and [scaling plot](repeat/figures/thread-scaling.png) come from [bench.py](../bench.py). The [synthetic target](../tools/thread_work.py) distributes 16 identical PBKDF2 jobs across 1, 2, 4 and 8 worker threads. Each point averages five full process runs including interpreter startup. Speedup divides the one-thread mean by the measured mean. This exercise runs independently of eBPF and the supplied IPC workloads.

## Verification

Run the following from the project root to verify the submitted files and independently render the report figures in a temporary directory. The [setup guide](../README.md#reproduce-the-figures-offline) covers Matplotlib.

```bash
(cd results && sha256sum -c SHA256SUMS)
plots=$(mktemp -d)
python3 tools/plot_results.py --input results --output "$plots"
diff -qr results/figures "$plots"
```

PNG bytes can depend on the plotting environment. Use [the live runner](../README.md#regenerate-the-full-dataset) to create another dataset under `runs/`. The submitted captures and checksums remain untouched.
