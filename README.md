# eBPF Market Data Observer

This Linux observer follows one to eight explicit processes and their threads. By default, every second it reports completed system calls, negative returns and a five-bucket duration histogram. It also ranks syscall types by elapsed time. The measurements help separate frequent transfers from long waits when a producer and consumer exchange data through shared memory (SHM), UNIX stream sockets or loopback TCP.

Start with the **[benchmark report](REPORT.md)**. The I/O socket producers averaged almost exactly the same number of calls per sample, yet TCP recorded calls in only one interval and UNIX recorded calls in 14. The [activity figure](figures/syscall-activity.png) shows why the timing matters.

| To explore | Open |
|---|---|
| Bonus features and live exercises | [Bonus guide](BONUSES.md) |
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
sudo apt install -y build-essential clang llvm bpftool libbpf-dev curl python3-venv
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

The runner writes directly to `results/<workload>-<ipc>-<role>.json` and **overwrites that filename**. Use a disposable copy of the committed tree to preserve the evidence. The script is tracked without an executable bit, so invoke it with Bash.

```bash
trial=$(mktemp -d)
git archive HEAD | tar -x -C "$trial"
(
  cd "$trial" || exit 1
  sudo -v && bash run.sh io-intensive shm consumer || exit 1
  head -n 2 results/io-intensive-shm-consumer.json
)
```

Choose `market-data`, `cpu-intensive` or `io-intensive`, then `shm`, `unix` or `net`, then `consumer` (default) or `producer`. Run serially. Each invocation starts both processes, gives the producer a 0.5 s head start and observes only the selected role. The runner waits another 1.5 s after both finish. Inspect stderr and the JSON, since the runner can print a sample count after a child fails.

For an already running process, replace `1234` with its kernel thread group ID (TGID) and run `sudo ./bazel-bin/observer/observer 1234`. Stop with Ctrl-C. JSON goes to stdout and diagnostics to stderr.

**WSL2 caveat.** The submitted captures came from Ubuntu 24.04 under WSL2. A shell PID can differ from the kernel TGID that the BPF filter compares. The runner passes the shell PID. A successful attach message confirms that the hooks are active, but the wrong ID can produce zeros or match another process. Check the identity and look for activity from a known busy target. A short job can also finish before attachment. The submitted runs used an external bpftrace probe to identify kernel TGIDs at exec and held the selected role until attachment. That setup is outside the stock runner. See [capture limits](REPORT.md#capture-quality-and-limits) before comparing a fresh run.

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
