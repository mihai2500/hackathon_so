# Market Data Observer — architecture and delivery plan

## What we must deliver

Observe an already-running process by PID, including all its threads. Implement the six syscall-observer TODOs in C with eBPF and libbpf. Emit one JSON object per second. Collect both roles of each supplied workload over POSIX shared memory, UNIX stream sockets and TCP. Commit the captures in `results/*.json`, explain them in a short `REPORT.md`, and prepare a short presentation. Keep the supplied workloads intact. Separate test workloads are allowed. Use eBPF for metrics it can collect, without consulting `/proc` for those metrics.

The grading weights are 50 points for the observer, 30 for the analysis, 10 for code quality and up to 30 additional points for bonuses. Evaluation uses the submitted evidence and explanation. There is no automatic checker or universal expected syscall count. [Assignment](README.md) · [Metric definitions](observer/README.md)

## What already exists

| Component | Behavior in this checkout | Consequence for the experiment |
|---|---|---|
| `example/` | Working reference source for a TGID-filtered syscall **entry** counter. It atomically increments a shared array slot and prints one-second deltas through a generated libbpf skeleton. | First live check for BTF, permissions and attachment. Its counts can differ from completed-call counts at interval boundaries. |
| `observer/` | Provides the shared stats layout, map declarations, tracepoint sections, PID parser, skeleton load/attach/destroy, sampling loop and JSON printer. The six TODOs currently leave counters at zero. | Complete these existing paths. A successful build or an all-zero file cannot establish that the observer works. |
| `market-data/` | Producers read 100 `SYMBOL PRICE` records from `../updates.txt` and send timestamped packets. Consumers maintain the most recent price per symbol in an application hash table. SHM uses a bounded circular buffer with process-shared mutex/condition variables. Socket producers listen and consumers connect. | SHM can exchange many records between kernel calls. Socket variants send/receive records through the kernel. A short run can finish during observer startup. |
| `cpu-intensive/` | Both roles perform Collatz work. SHM polls a shared control block and uses 50,000 values with batch size 5,000. Socket variants use 10,000 values with batch size 3,000. UNIX batches with `writev/readv`; TCP sends/receives individual values. | Compare per active second and, when coverage permits, per processed value. Total duration also reflects different amounts of computation and batching. |
| `io-intensive/` | The three runner variants read `../updates__10k.txt` (10,000 records). Consumers update the price table, write update and latency information to `updates.log`, and call `fsync` after each record. An extra TCP iovec pair is built under `net-iovec-*`. | The syscall histogram includes persistence and IPC. The iovec pair is a separate optional comparison outside the runner's three IPC choices. |

`run.sh` builds `//...`, enters the variant directory, starts the producer, waits 0.5 s, then starts the consumer. It attaches one observer to the selected PID (consumer by default), redirects its stdout to the role-specific capture, waits for the workloads and allows 1.5 s for a final sample before cleanup. Each role therefore needs its own run. The same combination overwrites its output. The runner tolerates workload wait failures, so check diagnostics, coverage and JSON before accepting a capture.

## Required data path

**Configuration.** The loader opens the generated skeleton, sets `rodata->target_tgid` before load, then loads and attaches the programs. The tracepoints fire system-wide. Filter on the upper 32 bits of `bpf_get_current_pid_tgid()` before doing map work. The lower bits distinguish concurrent threads of the selected process.

| Hook or reader | State and action | Reason |
|---|---|---|
| `tracepoint/raw_syscalls/sys_enter` | Store monotonic `bpf_ktime_get_ns()` in `syscall_start`, a 16,384-entry `BPF_MAP_TYPE_HASH` keyed by full `pid_tgid`. Count a failed update in `start_failures`. | A blocked thread can resume on another CPU. The shared per-thread key still finds the original timestamp. |
| `tracepoint/raw_syscalls/sys_exit` | Look up the start. On a miss, count `unmatched_exits` and skip duration accounting. On a match, copy the timestamp, delete the entry, and add exactly one duration to its bucket. Count matched negative returns in `errors`. | A late attachment can see an exit without its entry. Elapsed syscall time includes execution, blocking and scheduling delay. |
| `tracepoint/sched/sched_process_exit` | Delete any outstanding start for the exiting target thread, including a non-returning exit syscall. An absent key is expected. | Bounds retained state and prevents a reused TID from inheriting an old timestamp. |
| `observer/main.c` every second | Read key 0 of `stats`, a one-element `BPF_MAP_TYPE_PERCPU_ARRAY`. Allocate for all **possible** CPUs. Sum all fields into fresh totals, subtract the previous successful snapshot field by field, then print and flush one line. | CPU-local increments reduce contention. One lookup per interval transfers cumulative values without clearing live counters. |

**Output contract.** `timestamp` is wall-clock epoch seconds and `pid` is the requested TGID. `syscall_count` is the sum of five matched-completion buckets. `syscall_errors`, `unmatched_exits`, `start_failures` and `syscall_duration_histogram` are interval deltas. The ordered buckets are **<10 µs, 10–<100 µs, 100 µs–<1 ms, 1–<10 ms, ≥10 ms**. Compare integer nanoseconds directly. A call crossing a sample boundary belongs to its exit interval.

**Verifier and sampling tradeoffs.** Null-check map lookups, bound the bucket index to 0–4, and finish using map pointers before deleting entries. A fixed-size hash exposes capacity failures through a counter. LRU eviction would silently break some entry/exit pairs. Each CPU writes its own stats slot. A live read can span updates on different CPUs or fields, so interpret small boundary discrepancies over adjacent intervals. Keep the baseline collector single-threaded. Per-event copies, kernel debug printing and a user-space lock on every syscall would add overhead without serving the required aggregate output. [Kernel per-CPU array semantics](https://docs.kernel.org/bpf/map_array.html)

## Two-person ownership

| Owner | Files and decisions | Handoff |
|---|---|---|
| A — kernel eBPF | `observer/observer.bpf.c`, TODOs 1–4, hook availability and verifier diagnostics. Own edits to `observer/observer.h` if an agreed extension needs them. | Publish field names, units, map keys and treatment of missing entries. Supply a live capture with observed errors or latency buckets. |
| B — user space and analysis | `observer/main.c`, TODOs 5–6, JSON validation, runner experiments, `results/`, `REPORT.md`, final README and presentation. Own BUILD edits if a new test target is needed. | Exercise aggregation on synthetic per-CPU snapshots before A's hooks are ready. Feed unexpected intervals and exact reproductions back to A. |

Use the existing header as the contract for the required work. Agree on bonus schema changes before A edits it. B integrates shared documentation, including each teammate's verified feature entry in `AI_LOG.md`. This lets both branches progress without concurrent edits to the same header, build file or log.

## Milestones and acceptance checks

1. **Prove the toolchain and a minimal hook.** In the course VM, check Bazel 9.3.3, Clang, bpftool, readable kernel BTF and tracing privileges. Run `bazel build //example:counter //observer:observer`, then `bazel build //...`. Run `sudo ./bazel-bin/example/counter <PID>` on a long-lived quiet target and an active target. Accept when the active target yields positive entry deltas and both sessions detach on Ctrl-C. Record actual commands and kernel version.
2. **Implement and join the two sides.** A completes bucket selection, enter/exit pairing and thread-exit cleanup. B completes per-CPU summation and delta calculation using the existing output schema. Build the observer and run it against a known active PID. Accept when the seven fields parse, the histogram has five bins summing to the count, and a quiet interval does not repeat the previous interval's totals.
3. **Harden the measurements.** Test exact thresholds at 10,000, 100,000, 1,000,000 and 10,000,000 ns, plus one nanosecond below each. Test synthetic two-CPU snapshots including idle CPUs. Use separate small test targets for a known failed syscall, concurrent threads, an in-flight call at attach, and thread exit. Check invalid PID input, missing privileges, SIGINT/SIGTERM, cleanup and evidence of map saturation under a controlled reduced-capacity test. Treat PID exit/reuse and startup gaps as observation limits. Confirm that diagnostics stay on stderr.
4. **Collect the required matrix.** In the module root, use `bash run.sh <workload> <ipc> <role>` for all 3 workloads × 3 IPCs (`shm`, `unix`, `net`) × 2 roles. From PowerShell use the `wsl` prefix. Start with `wsl bash run.sh io-intensive net consumer`. Run serially because paths, ports and output names are reused. Validate all 18 captures as newline-delimited JSON, including PID consistency, timestamps, histogram sums and coverage while the target was active. A trailing idle sample can be legitimate. For short runs, record missed coverage and repeat; keep any supplementary longer-lived test separately labeled. Preserve original runs before repeating a combination.
5. **Explain and present.** Commit the 18 validated files. In `REPORT.md`, identify which IPC makes the most syscalls for each role, explain SHM behavior, and compare the CPU and I/O histogram distributions. Show counts, rates over comparable observed windows, bucket shares and sample counts. Tie explanations to concrete paths such as socket batching, condition waits, computation or `fsync`. Distinguish hypotheses from measurements and disclose unequal inputs or partial coverage. Present one update's path, one observed interval and one limitation.
6. **Add a measured bonus after the required evidence is complete.** Start with per-syscall attribution and observer overhead. Select further extensions below according to time and available hooks. For each delivered bonus, record what it does, how it was measured, an example output and what that example shows in `REPORT.md`.

## Bonus architecture in priority order

- **Explain I/O and quantify cost.** Extend the start value with syscall ID and, for selected I/O calls, the FD. Aggregate bounded per-syscall counts and successful return bytes, including short reads/writes. Track errors and `fsync` latency separately. File descriptors can be reused, so label FD-level attribution with its scope. Compare repeated runs of the same workload with and without observation, with identical data, startup order, redirection and VM settings. Measure elapsed workload time separately from the runner's fixed sleeps.
- **Explain time away from the CPU.** Use `sched_switch` for CPU time and switch-outs, `sched_wakeup[_new]` and switch-in for runnable delay, and `sched_migrate_task` for migrations. Track timestamps per target TID across CPUs. Resolve the event's subject (previous, next or woken task), since the current task at wakeup may be the waker. Use typed scheduler hooks with task/TGID information where supported. Split the blocked segment before wakeup from the runnable segment after it, and include runnable preemption. Derive CPU percent from interval CPU time and monotonic elapsed time. Multiple active threads can exceed 100%.
- **Export individual evidence selectively.** For slow syscalls or thread lifecycle, emit small, versioned records on a bounded `BPF_MAP_TYPE_RINGBUF`. Filter before reserving, submit or discard every reservation, and count drops. B drains records while preserving the one-second summary deadline and sends detailed events to a separate stream. Keep aggregates available under ring pressure. [Kernel ring buffer semantics](https://docs.kernel.org/bpf/ringbuf.html)
- **Lower-priority investigations.** For block latency, correlate issue/completion by request identity and account for reissues. Attribute to the target only with a proven origin. For faults, distinguish minor/major only where the hook exposes the classification. Prefer available tracepoints; a kprobe/kretprobe fallback depends on the VM's function signatures and needs a separate validation. RSS is a snapshot. Slow stacks, top-N calls, multi-PID tracking, alerting, plotting, extra workloads and application-latency correlations are optional follow-ups. Gate each on a question the required captures cannot answer.


## Engineering, testing and logging rules

- **Environment commands:** Run commands directly inside the Ubuntu 26.04 VM (`bazel build //example:counter //observer:observer`, `bazel build //...`, `bash run.sh ...`). Prefix commands with `wsl` only when invoking them from Windows PowerShell/CMD.
- **Code quality and test workloads:** Keep `market-data/`, `cpu-intensive/`, and `io-intensive/` untouched. Any separate C test workload added for Milestone 3 must follow `.clang-format` and `utils.h` conventions (`DIE` on fatal syscall failures, `log_msg` for diagnostics on `stderr`).
- **Stream discipline and cleanup:** Emit metric JSON strictly on `stdout` (flushed every second) and all diagnostics on `stderr`. In eBPF, filter by target TGID first, check every `bpf_map_lookup_elem` result for `NULL` before dereferencing, copy needed values before `bpf_map_delete_elem`, and keep histogram bucket indices bounded (`0`–`4`).
- **Post-task explanation:** After every implemented task, provide 4–6 bullet points covering what changed, why, the tradeoffs, and how data travels between kernel and user space.
- **AI_LOG.md format:** Append one English entry per completed and tested feature using the exact structure below:

  ```markdown
  ### [Feature Name]

  **Problem & Design Thinking:** [Problem, design choice and tradeoff.]

  **How AI Was Used:** [Prompt or role, generated work, and who adjusted or verified it.]

  **Verification:** [Exact commands, results and any checks still pending.]