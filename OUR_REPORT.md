# The eBPF Observer - Implementation by Adelin-Alexandru Nita and Mihai-Ioan Oprea

Our program follows a process and its threads. It counts completed system calls, records errors, and measures how long each call takes. Once a second, it writes one JSON row. The durations go into five buckets, from under 10 microseconds to 10 milliseconds or more.

## How the data moves

The kernel sees syscall and scheduler events. The eBPF programs handle those events and update BPF maps. The user-space program reads the maps, works out what changed since the previous sample, and writes the JSON.

```text
syscall enters or exits
        -> eBPF records data in kernel maps
        -> main.c reads and combines the maps
        -> the difference becomes a JSON sample
```

A syscall is matched by thread ID, so it can start on one CPU and finish on another. Its duration includes time spent waiting or blocked, not just time executing on a CPU.

## The experiments

We ran three workloads with three communication methods and two roles, producer and consumer. That gives us 18 workload combinations. We kept the captures and extra experiments separate, then used them to make graphs and discuss what the observer saw.

## Where to find things

| File or directory | What it is for |
|---|---|
| [`observer/main.c`](observer/main.c) | The user-space controller. It configures and attaches the observer, reads BPF maps, calculates interval values, and writes JSON. It does not time syscalls itself. |
| [`observer/observer.bpf.c`](observer/observer.bpf.c) | The kernel-side eBPF programs. They observe syscalls and scheduler events, update maps, and send selected events to user space. |
| [`observer/observer.h`](observer/observer.h) | Data structures shared by the kernel and user-space sides. |
| [`observer/stats.c`](observer/stats.c) and [`observer/stats.h`](observer/stats.h) | Helpers that sum per-CPU values, calculate interval differences, rank syscalls, and format JSON. |
| [`observer/stats_test.c`](observer/stats_test.c) | Unit tests for the aggregation and JSON helpers. |
| [`observer/BUILD.bazel`](observer/BUILD.bazel) | Builds the BPF object, generates the libbpf skeleton, and builds the observer and its statistics tests. |
| [`example/`](example/) | A small syscall counter that shows the basic path from a kernel BPF program to a user-space reader. |
| [`run.sh`](run.sh) | Builds the project and starts one benchmark capture or the full run. |
| [`results/`](results/), [`experiments/`](experiments/), and [`figures/`](figures/) | Hold the benchmark captures, extra experiment output, and graphs. |

The producer and consumer programs are in [`market-data/`](market-data/), [`cpu-intensive/`](cpu-intensive/), and [`io-intensive/`](io-intensive/). Each workload has shared-memory, UNIX-socket, and TCP versions.

## The Python files

These scripts help us run, check, and explain the experiments. They are support tools; the observer's kernel programs and loader are written in C.

| File | What it does |
|---|---|
| [`bench.py`](bench.py) | Runs a command with 1, 2, 4, and 8 threads, repeats each run, and reports average time and speedup. It also saves a graph. |
| [`tools/thread_work.py`](tools/thread_work.py) | Supplies the fixed PBKDF2 workload used by `bench.py`, so each thread-count run has the same amount of work. |
| [`tools/capture.py`](tools/capture.py) | Starts the producer and consumer, finds the target's kernel TGID, waits for the observer to attach, then releases the workload and checks the JSON samples. |
| [`tools/plot_results.py`](tools/plot_results.py) | Reads the captured JSON lines, checks their fields and histogram totals, reports idle rows and timestamp gaps, and creates the plots. |
| [`observer/experiments.py`](observer/experiments.py) | Runs the four controlled experiments: compare counts with `strace`, measure observer overhead, test message bursts, and combine several optional metrics in one target. |
| [`observer/live_test.py`](observer/live_test.py) | Runs short controlled targets and checks observer options and live metrics, including migrations, faults, RSS, stacks, I/O, block latency, and slow calls. |
| [`observer/scheduler_demo.py`](observer/scheduler_demo.py) | Compares a sleeping process with one or two busy threads, resolves their kernel TGIDs, and checks CPU-time and utilization samples. |

## A few fields in `main.c`

The `target` structure keeps the state for one process:

- `pid` is the process ID being observed; `skel` is the libbpf interface to its BPF programs and maps.
- `ring` reads individual events from the kernel; `sink` handles them in user space.
- `active` and `idle` are the two maps alternated for per-syscall statistics.
- `prev` and `previous_ns` hold the previous counters and their sample time.
- `previous_io` holds the previous cumulative I/O counts for each file descriptor.
- `by_id` holds the optional full breakdown by syscall number.

## Concepts worth knowing

- **eBPF and tracepoints:** eBPF programs run in the kernel when events such as syscall entry, syscall exit, or a scheduler switch occur.
- **TGID and TID:** TGID identifies the process; TID identifies one thread in it. We filter by TGID and use the TID to match a syscall's entry and exit.
- **BPF maps:** These are kernel data structures that eBPF updates and user space reads. Per-CPU maps give each CPU its own counters, which the loader adds together.
- **Cumulative counters and intervals:** The kernel keeps cumulative values. Subtracting the previous sample gives the current interval without resetting a map while the kernel may be writing to it.
- **Monotonic time:** This clock measures elapsed time without jumping when the system clock changes. The syscall duration includes waiting and blocking.
- **Histograms:** We count how many calls fall into each duration range instead of keeping every duration in the main JSON sample.
- **Ring buffer:** This is the kernel-to-user-space path for individual records, such as thread events and selected syscall events. It is separate from the periodic summary.
- **Skeleton:** libbpf generates this C interface from the compiled BPF object; `main.c` uses it to load programs, attach them, and access maps.

## The bonuses

The assignment gives 22 optional choices. Some add metrics to the observer; others are settings, diagnostics, or experiments. We did not measure the runtime cost of every bonus separately. The notes below describe their likely cost from the implementation; Bonus 18 is the only one with a measured overhead percentage.

### Metrics and event features

1. **CPU time and utilization.** We used `sched_switch` to open and close a running-time slice on each CPU. The loader adds completed and still-open slices, then divides the CPU-time change by the actual elapsed time. Per-CPU counters avoid a shared counter lock, but the scheduler hook still runs on context switches; we did not isolate its cost. **Code:** [`on_sched_switch`](./observer/observer.bpf.c#L497), [`scheduler_switch`](./observer/observer.h#L56), and [`stats_sum`](./observer/stats.c#L104). **Demo:** [`scheduler_demo.py`](./observer/scheduler_demo.py).
2. **Context switches and migrations.** Switch-outs are counted in the same scheduler hook; `sched_migrate_task` counts migrations. This reuses the scheduler accounting, with one extra hook for migrations. A migration count says where threads moved, not whether that movement slowed them down. **Code:** [`on_sched_switch`](./observer/observer.bpf.c#L497) and [`on_migration`](./observer/observer.bpf.c#L552). **Test:** [`live_test.py`](./observer/live_test.py#L77).
3. **Runnable delay.** Wakeup and preemption events save when a thread becomes ready; the next switch-in closes the wait. A bounded per-thread map keeps the timestamps. This adds map work on scheduling events, and waits already in progress when observation starts cannot be recovered. **Code:** [`record_ready`](./observer/observer.bpf.c#L221), [`on_wakeup`](./observer/observer.bpf.c#L237), and [`on_sched_switch`](./observer/observer.bpf.c#L497). **Test:** [`live_test.py`](./observer/live_test.py#L169).
4. **Off-CPU time.** We record when a thread switches out and when it runs again. Wakeups separate the blocked part from the runnable-but-waiting part. It reuses the scheduler timing state, but it cannot tell us which lock, device, or other resource caused a block. **Code:** [`on_sched_switch`](./observer/observer.bpf.c#L497). **Test:** [`live_test.py`](./observer/live_test.py#L169).
5. **Page faults.** Optional `handle_mm_fault` entry and exit probes compare the thread's minor and major fault counters and time the accounted handler. The `-F` option enables the probes; the extra work occurs on faults, and retries or missing map entries can make some timings unavailable. **Code:** [`fault_enter`](./observer/observer.bpf.c#L164) and [`fault_exit`](./observer/observer.bpf.c#L183). **Test:** [`live_test.py`](./observer/live_test.py#L194).
6. **Resident memory.** With `-R`, a BPF task iterator reads the process's resident page counters once per sample. It is a snapshot, not a cumulative count. The iterator scans the task list, so its work grows with the number of tasks on the machine; the RSS value is also approximate. **Code:** [`rss_snapshot`](./observer/observer.bpf.c#L105) and [`read_rss`](./observer/main.c#L312). **Test:** [`live_test.py`](./observer/live_test.py#L212).
7. **File, socket, and pipe I/O.** With `-I`, syscall entry saves the descriptor and syscall type; exit uses the return value for byte counts and updates per-CPU totals. We group up to 64 descriptors; extra activity remains in process totals but is ungrouped. The added map work applies to selected I/O calls. **Code:** [`record_io`](./observer/observer.bpf.c#L331), [`read_descriptors`](./observer/main.c#L215), and [`io_update`](./observer/stats.c#L59). **Test:** [`live_test.py`](./observer/live_test.py#L250).
8. **Block I/O latency.** With `-B`, block issue and completion probes time requests for a selected device. Maps correlate request pointers and cautiously attribute single-bio requests to the target. This is opt-in and uses extra maps; merged requests and unrelated device traffic limit attribution. **Code:** [`on_bio_queue`](./observer/observer.bpf.c#L587), [`on_issue`](./observer/observer.bpf.c#L613), [`on_requeue`](./observer/observer.bpf.c#L642), and [`on_complete`](./observer/observer.bpf.c#L657). **Test:** [`live_test.py`](./observer/live_test.py#L315).
9. **Thread lifecycle.** Fork and exit events become `thread_start` and `thread_exit` records in the event stream. This only produces records when event streaming is enabled. The records use ring-buffer space, so drops must be checked. **Code:** [`on_thread_start`](./observer/observer.bpf.c#L469), [`on_thread_exit`](./observer/observer.bpf.c#L480), and [`write_event`](./observer/main.c#L101).
10. **Per-syscall breakdown.** The observer keeps counts, total time, maximum time, and errors by syscall ID in alternating per-CPU maps. The top five are shown in summaries; `-p` adds the full tracked list. The extra map lookup happens on each completed syscall, and IDs outside the fixed table are not included in that breakdown. **Code:** [`record_syscall`](./observer/observer.bpf.c#L250), [`read_syscall_top`](./observer/main.c#L164), and [`stats_top_add`](./observer/stats.c#L235).
11. **Slowest individual calls.** With `-n`, completed syscalls are streamed and user space keeps the requested top 1–16 calls per sample. This is useful for finding spikes that an average hides, but it adds an event for each completion and can fill the ring. **Code:** [`emit_event`](./observer/observer.bpf.c#L282), [`write_event`](./observer/main.c#L101), and [`slow_add`](./observer/stats.c#L217). **Test:** [`live_test.py`](./observer/live_test.py#L347).
12. **User-space stacks.** With `-s`, `-a`, and `-e`, the kernel captures up to 16 user instruction addresses for calls above the threshold. Stack capture is more work than a counter update, so it is limited to slow calls; the addresses need symbols to identify source functions. **Code:** [`emit_stack`](./observer/observer.bpf.c#L389) and [`write_stack`](./observer/main.c#L81). **Test:** [`live_test.py`](./observer/live_test.py#L229).
13. **Multiple processes.** One invocation can observe up to eight distinct TGIDs. Each gets its own BPF skeleton, maps, and previous sample, which keeps the counts separate. Memory use grows with the number of targets, and samples are read one target at a time. **Code:** [`MAX_TARGETS` and `struct target`](./observer/main.c#L190), plus the target setup in [`attach_target`](./observer/main.c#L239).
14. **Diagnostic levels.** `-q` suppresses the routine startup message, `-v` prints timing details, and `-l` sends diagnostics to a file. These are user-space options, not extra kernel metrics; writing a log still adds ordinary file I/O. **Code:** option parsing and logging in [`main`](./observer/main.c#L453).
15. **Capture settings.** `-i`, `-d`, and `-o` select the interval, duration, and output file. The loader sleeps to monotonic deadlines. Longer intervals mean fewer reads and writes, but can hide short bursts; the baseline plotter expects one-second samples. **Code:** option parsing and the sampling loop in [`main`](./observer/main.c#L453).
16. **Individual events.** `-e` enables a 1 MiB ring buffer for syscall and thread records. This gives more detail than interval totals, but each record takes space and processing time; `event_drops` shows when the buffer could not accept a record. **Code:** [`emit_event`](./observer/observer.bpf.c#L282), ring setup in [`attach_target`](./observer/main.c#L239), and event handling in [`write_event`](./observer/main.c#L101).
17. **Latency alerts.** `-a` prints calls that meet a duration threshold and includes the change in scheduler run-queue delay when available. The added run-delay reads occur around syscalls while this option is enabled. Some kernels cannot provide that field, in which case the delay is reported as unknown. **Code:** [`run_delay`](./observer/observer.bpf.c#L30), syscall entry/exit handling at [`on_sys_enter`](./observer/observer.bpf.c#L363) and [`on_sys_exit`](./observer/observer.bpf.c#L415), plus alert output in [`write_event`](./observer/main.c#L101).

### Experiments and analysis

18. **Observer overhead.** We alternated six traced and untraced runs of a 100,000-call loop. The measured median increase was **445.04%** on WSL2. This deliberately syscall-heavy test shows that tracing can be expensive for a tiny syscall loop; it is not a per-bonus measurement or a prediction for every workload. **Code and result:** [`overhead`](./observer/experiments.py#L43) and [`overhead.json`](./experiments/overhead.json).
19. **Plots.** The offline plotting script checks the JSON, keeps idle samples visible, and creates activity and latency graphs. It does not add runtime cost to the observer; its cost is paid later when processing the files. **Code and output:** [`plot_results.py`](./tools/plot_results.py) and [`figures/`](./figures/).
20. **Burst scenarios.** We sent 200 UNIX datagrams and varied how slowly the receiver read them. The observer's syscall records showed that a slow receiver can create backpressure and make sender calls take longer. This is a separate test workload, not a permanent application probe. **Code and result:** [`backpressure`](./observer/experiments.py#L74) and [`burst.jsonl`](./experiments/burst.jsonl).
21. **Application metrics.** We put a sequence number and monotonic timestamp in each test message, then compared delivery time with the matching send duration. This needs application-level message information; generic kernel events alone cannot tell which message arrived when. The result includes scheduling and queueing, not just network time. **Code and result:** [`backpressure`](./observer/experiments.py#L74) and [`burst.jsonl`](./experiments/burst.jsonl).
22. **Independent comparison.** A known loop made 1,000 `getpid` calls. Separate eBPF and `strace` runs both counted 1,000 with no reported ring drops. Running them separately avoids one tracer changing the other's timing; this checks counts, not timing accuracy. **Code and result:** [`compare`](./observer/experiments.py#L15) and [`compare.json`](./experiments/compare.json).

## How we used AI

### Concepts we learned

We used AI to work through the concepts and design before implementing features. Along the way, we learned:

- how eBPF tracepoints observe events inside the kernel;
- why we match syscall entry and exit by thread ID, even when a thread moves between CPUs;
- how BPF maps, per-CPU counters, and interval differences fit together;
- why monotonic time is used for durations, and how histograms summarize them;
- how scheduler events distinguish CPU time from time spent waiting;
- what ring-buffer drops, approximate RSS, and conservative I/O attribution mean for the results.

### Help during implementation

AI also suggested and drafted some code and helped us debug. We reviewed and tested changes instead of assuming they were correct. The goal was to understand what the code does, not just get it to compile.

### AI use for the bonus work

For the bonus work, we used AI to explain each requirement and suggest a step-by-step solution: which kernel event or user-space logic could measure it, what state to keep, how to calculate the result, and how to test it. We used those explanations to guide implementation, then reviewed the code and evidence rather than accepting suggestions automatically.

### Extra usages of AI

We used AI for advanced debugging, repeated testing, and simplifying the workflow. In addition, we used AI to format this Markdown file, document intermediate steps during the coding sessions in Markdown, and help us construct the Python scripts.
