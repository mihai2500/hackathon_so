# eBPF Market Data Observer plan

## Deliverables and constraints

Observe a running process and all its threads by PID. Complete TODOs 1–6 in C with eBPF and libbpf, then collect one JSON object per second for both roles of each supplied workload and IPC. Submit the 18 captures in `results/`, a short `REPORT.md` and a short presentation. Use eBPF for every metric it can collect and never read `/proc` for those metrics. Keep the three benchmark trees intact and place any test workloads separately. [Official assignment](ebpf-observer/README.md) · [Observer metric definitions](observer/README.md)

The root is the working Bazel module. The root `README.md` is a project stub, and the bundled assignment README and the supplied brief describe the deliverables. The assignment awards 50 points for the observer, 30 for analysis, 10 for code quality and up to 30 for bonus work. It evaluates captured evidence and the explanation, with no automatic checker or universal expected syscall count. [Local working agreements](AGENTS.md) · [Official grading and evaluation](ebpf-observer/README.md#grading)

## Core architecture and TODOs 1–6

The six core TODOs are implemented on `main`. `observer/BUILD.bazel` generates package-local `vmlinux.h` from kernel BTF, compiles `observer.bpf.c` with the generated header and `observer.h`, then uses bpftool to embed the BPF object in `observer.skel.h`. `main.c` includes `observer.h` and links libbpf. The shared `struct syscall_stats` layout contains five `__u64` histogram slots and three `__u64` counters. The generated skeleton exposes the configuration, programs and maps to the loader. [Bazel build rules](observer/BUILD.bazel) · [Shared header](observer/observer.h)

```text
main.c sets target_tgid → skeleton loads and attaches the BPF programs
sys_enter → syscall_start[pid_tgid] → sys_exit → stats[0] on the exit CPU
sched_process_exit → delete that thread's outstanding syscall_start entry
stats[0] for all possible CPUs → main.c sums → subtracts prior totals → JSON
```

The loader parses the target PID as a TGID, sets `skel->rodata->target_tgid` before `observer_bpf__load()` and attaches the programs with `observer_bpf__attach()`. Each syscall handler filters on the upper 32 bits of `bpf_get_current_pid_tgid()` before doing map work. The lower 32 bits distinguish threads within that process. The entry and exit hooks use the full 64-bit `pid_tgid` key so matching survives CPU migration and concurrent calls in different threads. [BPF skeleton source](observer/observer.bpf.c) · [Loader source](observer/main.c)

| TODO | File and design |
| --- | --- |
| **1. Bucket a duration** | In `observer.bpf.c`, map nanoseconds to unsigned indices 0 through 4 with cutoffs at 10,000, 100,000, 1,000,000 and 10,000,000 ns. Equality moves to the next bucket. Guard the array access with `bucket < SYSCALL_HIST_BUCKETS`. If the verifier cannot prove a variable offset, use fixed-index branches. |
| **2. Save entry time** | At `raw_syscalls/sys_enter`, filter by TGID, take `bpf_ktime_get_ns()` and save the `__u64` value to `syscall_start`, a 16,384-entry hash keyed by `pid_tgid`. On an update failure, look up key `0` in `stats` and increment the current CPU's `start_failures` if the lookup succeeds. |
| **3. Account for syscall exit** | At `raw_syscalls/sys_exit`, look up the start for the same key and check for `NULL`. On a miss, increment `unmatched_exits` through a checked `stats` lookup and return. On a hit, copy the timestamp before deleting the hash entry. Compute elapsed monotonic time and, after checking the `stats` pointer and the bucket index, increment one bucket on the exit CPU. Increment `errors` for matched calls whose typed `ctx->ret` is negative. A late attachment or failed entry update can produce an unmatched exit. |
| **4. Clean up after a thread** | At `sched/sched_process_exit`, filter by TGID and delete only the exiting thread's full key. A missing key is normal. This discards starts for calls such as `exit` or `exit_group` that may never reach the syscall-exit handler and avoids stale state when a thread ID is reused. |
| **5. Compute interval deltas** | In `main.c`, `stats_sub()` subtracts every histogram slot and all three counters in the prior aggregate from a copy of the current aggregate. The first interval uses the skeleton's zero baseline. Save `cur` as `prev` only after a successful read. `print_sample()` derives `syscall_count` from the five delta buckets. |
| **6. Read all CPU slots** | Before TODO 5 runs, `read_totals()` looks up `__u32` key `0` of the `BPF_MAP_TYPE_PERCPU_ARRAY` with `bpf_map__lookup_elem()`. Size the buffer for `libbpf_num_possible_cpus()` times the value stride rounded up to 8 bytes. With Bonus #2 the stats layout is ten 64-bit fields, so `sizeof(struct syscall_stats)` already matches that stride. On success, clear the output total and use `stats_add()` on every possible CPU slot. Propagate a negative lookup error to the loader. |

For every BPF map lookup, check `NULL` before dereferencing, including the per-CPU array lookup for a known key. Initialize keys and values passed to helpers. Keep BPF loops bounded and use the tracepoint context's supplied field types. A successful compile checks C and bytecode generation. `observer_bpf__load()` exercises the verifier, and `observer_bpf__attach()` exercises hook availability. Record failures at the stage where they occur. [Linux BPF verifier](https://docs.kernel.org/bpf/verifier.html) · [libbpf per-CPU map lookup](https://docs.ebpf.io/ebpf-library/libbpf/userspace/bpf_map__lookup_elem/)

The shared hash preserves state across CPU migrations. The per-CPU array avoids a shared counter on the syscall path, while a live user-space read is a best-effort snapshot across CPUs and fields. Read cumulative counters without resetting them. A completed syscall is credited at its exit, and its duration includes time blocked or waiting to run. The single-threaded loader handles `SIGINT` and `SIGTERM` via a stop flag, skips the interrupted final sample and destroys the skeleton before freeing the per-CPU buffer. If a bonus introduces workers, signal shutdown under the appropriate synchronization and join them before releasing their maps or buffers. [Loader source](observer/main.c) · [Linux BPF array semantics](https://docs.kernel.org/bpf/map_array.html)

### Required JSON contract

```json
{"timestamp":1765300000,"pid":1234,"syscall_count":5021,"syscall_errors":0,"unmatched_exits":0,"start_failures":0,"syscall_duration_histogram":[4980,35,6,0,0]}
```

Emit one newline-terminated JSON object each second to stdout. `timestamp` is Unix epoch seconds, `pid` is the requested TGID, and all metric values are nonnegative interval integers. Use exactly the seven keys above in the required mode. Histogram order is `<10 µs`, `10–<100 µs`, `100 µs–<1 ms`, `1–<10 ms`, and `≥10 ms`. Values in the example are illustrative. Diagnostics go to stderr. [Official output example](ebpf-observer/README.md#1-syscall-observer-required) · [JSON printer](observer/main.c)

## Parallel ownership

| Owner | Files and responsibilities | Handoff |
| --- | --- | --- |
| **Teammate A** | Owns `observer/observer.bpf.c`, TODOs 1–4, kernel hook selection and verifier diagnostics. Sole editor of the shared `observer/observer.h` if an agreed bonus requires a change. | Publishes the map names, keys, value layout, units and missing-event semantics. Supplies a live capture showing kernel accounting on an active target. |
| **Teammate B** | Owns `observer/main.c`, TODOs 5–6, JSON verification, capture collection, `REPORT.md`, visualization and the final README. Owns `observer/BUILD.bazel` if build wiring needs an agreed change. | Can validate synthetic per-CPU totals and the JSON contract while A builds the hooks. Sends A exact reproduction commands and relevant stderr or intervals. |

The core uses the existing `observer.h` unchanged, so both teammates can work in separate branches. Agree on any bonus map schema, units, output fields and compatibility before A lands a standalone header change. B integrates once the kernel and loader changes meet the agreed contract. B appends shared `AI_LOG.md` entries using each contributor's verified commands and results. Assign each benchmark combination to one run at a time. [Working agreements](AGENTS.md)

## Milestone 1 — Core observer and exact JSON verification

1. In the course VM, check `bazel version`, `clang --version`, `sudo bpftool version` and `test -r /sys/kernel/btf/vmlinux`. From PowerShell, prefix Linux commands with `wsl`. Run `bazel build //example:counter //observer:observer` and `bazel build //...`. Exercise `sudo ./bazel-bin/example/counter <PID>` on quiet and active targets to verify that the reference hook loads, counts and detaches. Its counter measures syscall entries.
2. Complete TODOs 1–6 on the two branches. Check each histogram threshold at the boundary and one nanosecond below. Verify summation and delta arithmetic with known per-CPU input, including idle slots. Rebuild the affected targets and workspace after integration and check verifier load and tracepoint attachment on the VM.
3. Use a separate controlled target to check a successful call, a known failed syscall, multiple threads, an in-flight call at attach and a thread exiting with outstanding state. Check `start_failures` under a controlled reduced-capacity test or record it as unverified. Run `sudo ./bazel-bin/observer/observer <PID>` on a separate active target so an all-zero stream cannot pass as a working observer. Exercise invalid PID input, interrupt and terminate handling, and repeat attach/detach.
4. Accept when a live capture parses line by line with the exact seven keys, stable target PID, one-second cadence during normal operation and five nonnegative histogram elements summing to `syscall_count`. Validate negative-return accounting on the controlled target, and confirm a quiet interval does not repeat earlier totals. Verify that diagnostics stay on stderr and record observed commands and results in `AI_LOG.md`.

## Milestone 2 — Full benchmark matrix and report draft

Run all 18 combinations serially from the module root, once per role for every cell. The official command is `./run.sh <workload> <ipc> [role]`. With the root script's tracked permissions, use `bash run.sh <workload> <ipc> <role>` in Linux or, for example, `wsl bash run.sh market-data shm consumer` from PowerShell. Use explicit roles to make each capture reproducible. [Runner source](run.sh)

| Workload | IPC arguments | Roles for each IPC | Runs |
| --- | --- | --- | ---: |
| `market-data` | `shm`, `unix`, `net` | `consumer`, `producer` | 6 |
| `cpu-intensive` | `shm`, `unix`, `net` | `consumer`, `producer` | 6 |
| `io-intensive` | `shm`, `unix`, `net` | `consumer`, `producer` | 6 |

The runner starts the producer, waits 0.5 s, then starts the consumer and the observer. It overwrites the corresponding `results/<workload>-<ipc>-<role>.json` and allows 1.5 s for the final sample after waiting for both roles. Inspect stderr and JSON before accepting a capture because the runner can reach its output summary despite child-process failures. Check observed activity and coverage. Short workloads can finish before attachment, and trailing idle intervals can be legitimate. Preserve earlier evidence before repeating a combination. Record capture gaps explicitly and keep supplementary test runs separate from matrix evidence. [Runner source](run.sh)

Commit the 18 runner captures and draft `REPORT.md`. Use observed counts, rates over comparable active windows, per-bucket shares and sample counts to answer which IPC makes the most syscalls for each role, why shared memory differs, and how the CPU and I/O histograms differ. Consider shared-memory fast paths and futex waits, UNIX socket batching and TCP transfers, and the I/O consumers' per-record `fsync`. Disclose that the CPU shared-memory variant uses 50,000 values while the socket variants use 10,000. Treat these code-path explanations as hypotheses until the captures support them. [Market-data shared memory](market-data/shm/producer.c) · [CPU workload batching](cpu-intensive/unix-sock/include/utils.h) · [I/O log writes](io-intensive/net-sock/consumer.c)

## Milestone 3 — Selected bonus features

Keep the seven core JSON keys and their types stable. Append bonus metrics as new keys. For each delivered feature, add the measurement method, example output and interpretation to `REPORT.md`. [Official bonus list](ebpf-observer/README.md#3-additional-tasks--tie-breakers-bonus) · [Metric definitions](observer/README.md)

1. **Per-syscall breakdown and top five by total latency (implemented).** The entry hook records the syscall ID with the thread's timestamp. The exit hook updates count, total duration, maximum duration and errors by ID in a bounded per-CPU hash. IDs outside `0–1023` still contribute to core totals. At each tick the loader switches the active inner map through a map-of-maps, then reads and clears the retired map. Each map starts its next interval empty, so the counts, errors and total duration are deltas from zero and the maximum covers only that interval. The loader sums counts, errors and durations, takes the largest CPU maximum, and appends `top_syscalls` ranked by descending total nanoseconds with ID as the tie-breaker. Each row has `name`, `id`, `count`, `total_us`, `max_us` and `errors`. Durations are truncated to whole microseconds after ranking. Idle intervals emit `[]`. Core totals are read just after the swap, so completions at that boundary can appear in adjacent intervals in the two views. The WSL live check verified that a long call's maximum does not carry into a shorter interval. [BPF map-of-maps](https://docs.ebpf.io/linux/map-type/BPF_MAP_TYPE_ARRAY_OF_MAPS/) · [Verification log](AI_LOG.md)
2. **CPU time, utilization and switch-outs (implemented).** The typed `tp_btf/sched_switch` hook reads the TGIDs of both `prev` and `next` with CO-RE. Each CPU runs one task at a time, so its existing stats slot needs only a signed time balance and a cumulative switch-out counter. Switch-in subtracts monotonic time and switch-out adds it back and increments the counter. A direct target-to-target switch leaves the CPU continuously occupied and counts once. Migration closes a slice on the old CPU and opens another on the destination.

   A negative balance means the target is running because completed time on one CPU is less than the absolute switch-in timestamp. The loader adds the sample time to that balance in its copy only. It sums all slots for cumulative `cpu_time_ms`, differences switch counts for `context_switches`, and computes `cpu_percent` as 100 times the CPU nanosecond delta divided by actual elapsed `CLOCK_MONOTONIC` nanoseconds. Two busy CPUs can yield 200%. Set `OBSERVER_TIMING=1` for raw interval deltas on stderr.

   The loader publishes a monotonic start after attachment. An already-running thread is invisible until its first switch-out, which credits back to that start. A long initial slice can therefore shift time into a later interval or go unseen if it never switches. Later open slices contribute through each sample. Shutdown skips the final incomplete interval. Per-CPU reads are approximate across a switch. If the preceding snapshot slightly overestimated a closing slice, the loader holds the published total until the kernel catches up. The hook measures scheduled wall time, including interrupts during a slice.

   On WSL2, five samples per target gave 0%, 99.83–99.99% and 199.20–199.99% for a sleeper and one and two pinned busy threads. Run `sudo python3 observer/scheduler_demo.py` after building with Python 3 and bpftrace available. The demo resolves the kernel TGID independently and checks JSON against timing diagnostics. Repeat on the course VM. [Measurements and failure checks](AI_LOG.md) · [Definitions](observer/README.md#1-cpu-time)
3. **Observe multiple explicit PIDs.** Capture producer and consumer in the same sampling windows for direct comparison. A uses a bounded TGID-to-slot map and per-target per-CPU stats, preserving thread-level pairing by full `pid_tgid`. B configures targets before attaching and keeps a separate previous snapshot per TGID. In this opt-in mode, emit one row per PID per interval and retain the single-PID invocation and output contract. Verify isolation with one quiet target and one active target, then compare both benchmark roles in one session. Document the lifetime and PID reuse limits of a numeric TGID filter. [Official observer feature options](ebpf-observer/README.md#3-additional-tasks--tie-breakers-bonus)

## Milestone 4 — Plotting and final polish

1. B builds a plotting tool that reads the newline-delimited files in `results/`. Plot syscall rates over time and compare histogram bucket shares by workload, IPC and role. Show active window lengths, label units and handle empty or all-zero captures without inventing a rate or a distribution. Check plots against selected source rows and totals.
2. B finalizes `REPORT.md` and the English root `README.md` with reproducible Bazel and runner commands. Prepare a short presentation that traces one syscall from entry to JSON, explains a producer/consumer comparison and states a measurement limit. A reviews kernel semantics and B reviews figure and capture provenance.
3. Re-run the affected builds and a representative live capture, validate all submitted JSON and `git diff --check`, and review the report, visuals and README against the assignment. Close each milestone with the required 4–6 bullets and a verified `AI_LOG.md` entry.
