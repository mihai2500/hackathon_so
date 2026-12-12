# eBPF Market Data Observer

This Linux observer follows one to eight explicit processes and their threads. By default, every second it reports completed system calls, negative returns and a five-bucket duration histogram. It also ranks syscall types by elapsed time. The measurements help separate frequent transfers from long waits when a producer and consumer exchange data through shared memory (SHM), UNIX stream sockets or loopback TCP.

Start with the **[benchmark report](REPORT.md)**. The I/O socket producers averaged almost exactly the same number of calls per sample, yet TCP recorded calls in only one interval and UNIX recorded calls in 14. The [activity figure](figures/syscall-activity.png) shows why the timing matters.

| To explore | Open |
|---|---|
| Bonus features and live exercises | [Bonus guide](BONUSES.md) and [team design notes](BONUS_NOTES.md) |
| Architecture, JSON fields and worked examples | [Technical guide](DOCUMENTATION.md) |
| Measurements and caveats | [18 baseline captures](results/), [two separate Bonus #1 runs](results/bonus/) and [figures](figures/) |
| Offline analysis | [Plotting and validation script](tools/plot_results.py) |
| Collector | [Kernel hooks](observer/observer.bpf.c), [map values](observer/observer.h), [loader](observer/main.c) and [aggregation](observer/stats.c) |
| Experiments | [Runner](run.sh), [market data](market-data/), [CPU](cpu-intensive/) and [I/O](io-intensive/) workloads |
| Development | [Reference counter](example/), [unit test](observer/stats_test.c) and [verification history](AI_LOG.md) |

## Reproduce the figures offline

Run from the repository root with Python 3 and Matplotlib. The submitted PNGs used Python 3.12.3 and Matplotlib 3.11.2. On Ubuntu, install `python3-venv` if needed. No BPF privileges or live workloads are needed.

```bash
python3 -m venv "$HOME/.venvs/ebpf-plots"
source "$HOME/.venvs/ebpf-plots/bin/activate"
python3 -m pip install matplotlib==3.11.2
python3 tools/plot_results.py --input results --output figures
```

The last command checks the expected files and rows, prints idle rows and irregular timestamp steps, and writes three PNGs. The script reads newline-delimited JSON. Keep the two SHM bonus files under `bonus/` inside the input directory. An empty file stops validation. A run with zero matched calls has no duration distribution.

## Build and test on Linux

The course reference is **Ubuntu 26.04 on x86-64**. Use a kernel with readable BTF, BPF support and the raw syscall and scheduler tracepoints. Build as an ordinary user. Loading and attaching require tracing privileges. Run the following in a Linux shell from the module root, including when using WSL2.

```bash
sudo apt update
sudo apt install -y build-essential clang llvm bpftool libbpf-dev curl python3-venv bpftrace strace
mkdir -p "$HOME/.local/bin"
curl -fL https://github.com/bazelbuild/bazelisk/releases/download/v1.31.0/bazelisk-linux-amd64 -o "$HOME/.local/bin/bazel"
chmod +x "$HOME/.local/bin/bazel"
export PATH="$HOME/.local/bin:$PATH"

test -r /sys/kernel/btf/vmlinux
clang --version
bpftool version
bazel version
bazel build //example:counter //observer:observer
bazel build //...
bazel test //observer:stats_test
```

Bazelisk reads [`.bazelversion`](.bazelversion) and selects Bazel 9.3.3. [`MODULE.bazel`](MODULE.bazel) pins `rules_cc` 0.2.27 for `ebpf_observer`. The [observer build](observer/BUILD.bazel) generates `vmlinux.h` from the running kernel, compiles the BPF object with Clang and embeds it through a bpftool-generated skeleton. The host program links libbpf. The unit test uses synthetic snapshots and requires no attachment.

## Demonstrate the optional metrics

The [bonus guide](BONUSES.md#assignment-coverage) maps all 22 assignment choices to commands and evidence. The [extended exercise](BONUSES.md#one-demonstration-of-the-extended-metrics) runs a temporary target, handles the WSL2 identity mapping and writes three JSON rows. Use a block-backed temporary directory supporting direct I/O for the disk portion. The [recorded example](experiments/extended.jsonl) can also be inspected offline.

```bash
sudo apt install -y bpftrace strace
./bazel-bin/observer/observer -h
sudo python3 -B observer/experiments.py extended
sudo python3 -B observer/live_test.py
```

The live suite exercises optional kernel probes. Loading a selected probe can fail on a kernel that lacks the corresponding BTF or tracepoint. The default observer invocation does not enable fault, RSS or block-device probes.

## Run one experiment

Run from the extracted project or a checkout. Use a normal Linux user with the prerequisites above. The executable [runner](run.sh) builds the project with Bazelisk and Clang, runs both roles and prints the new directory on stdout.

```bash
trial=$(./run.sh io-intensive shm consumer) && head -n 2 "$trial/io-intensive-shm-consumer.json"
```

Choose `market-data`, `cpu-intensive` or `io-intensive`, then `shm`, `unix` or `net`, then `consumer` (default) or `producer`. Run serially because the supplied programs share IPC names and ports. Each invocation gets a fresh directory under `runs/`. The [submitted evidence](results/README.md) stays in `results/`. A failed capture may leave a `.partial` file. The temporary workload log is discarded.

The [supervisor](tools/capture.py) uses sudo on Linux or the current WSL distribution’s root account through `wsl.exe` when available. It starts the workloads as the invoking user. A temporary bpftrace probe sees a harmless signal-zero check from the selected child and returns the kernel thread group ID (TGID). This matters on WSL2 where a shell PID can identify a different process to eBPF. The supervisor waits for the observer to attach before releasing the producer, then releases the consumer 0.5 seconds later. Each pair has a 180-second timeout. After both exit, another 1.5 seconds allows the last interval to appear.

The original report used an external launcher at exec. The new window includes the launch gate and exec, so a read already in progress at attachment can produce an unmatched exit. Short jobs can have more startup calls than workload calls. See [capture limits](REPORT.md#capture-quality-and-limits). To observe an existing target directly, run `sudo ./bazel-bin/observer/observer 1234` with its kernel TGID and stop with Ctrl-C.

### Regenerate the full dataset

Install Matplotlib as above. The extended experiment needs a block-backed temporary directory with direct I/O support and compatible kernel tracing hooks. Allow several minutes.

```bash
./run.sh --all
```

This runs 18 workload pairs, two extra I/O SHM pairs, five diagnostic experiments, the plot audit and a separate thread-scaling example. It uses the plotting environment above or falls back to Python 3. Set `PLOT_PYTHON` to an absolute interpreter path for another environment. Each new directory is independent. See the [artifact index](results/README.md) for the distinction between the report data and the repeat.

## From a syscall to a JSON row

1. On `sys_enter`, the BPF program filters by TGID and saves the monotonic start time and syscall ID in a hash keyed by process and thread. The same key follows a thread across CPUs.
2. On `sys_exit`, a match contributes one elapsed duration to the exit CPU's histogram and a negative return increments the error counter. The duration includes blocked and descheduled time. Thread exit removes abandoned start records.
3. At each one-second tick the loader sums the cumulative counters across possible CPUs and subtracts the previous snapshot. It also switches per-syscall maps, drains the retired map and ranks up to five types by aggregate duration. These reads can straddle an interval boundary.

[Sample 2 from the I/O SHM consumer bonus run](results/bonus/io-intensive-shm-consumer.json#L2) is one complete output line. The baseline captures predate `top_syscalls`.

```json
{"timestamp":1797067874,"pid":71208,"syscall_count":2227,"syscall_errors":0,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[245,1240,4,738,0],"top_syscalls":[{"name":"fsync","id":74,"count":750,"total_us":965737,"max_us":3570,"errors":0},{"name":"futex","id":202,"count":754,"total_us":16189,"max_us":132,"errors":0},{"name":"write","id":1,"count":755,"total_us":10133,"max_us":127,"errors":0}]}
```

- `timestamp` is the sample time in Unix seconds. `pid` is the requested TGID. The five buckets are **<10 µs, 10–<100 µs, 100 µs–<1 ms, 1–<10 ms, ≥10 ms**, in order. Here 245 + 1,240 + 4 + 738 + 0 = 2,227 matched completions.
- `syscall_errors` counts negative returns among matched calls. `unmatched_exits` counts exits without a start, possible when attaching mid-call. `start_failures` counts failed start-map updates.
- For each ranked type, `count` is the number of completions, `total_us` sums their durations and `max_us` is the longest single call that interval. Here 750 `fsync` calls took 965,737 µs in total. The longest took 3,570 µs. Types outside the top five have unknown contributions.
