# System calls by workload, transport and role

**TCP led both CPU-intensive roles. Shared memory led the I/O producer.** For market data, the socket producers differed by one call and the consumers tied. The I/O consumers also finished within 38 calls of each other. These are observed totals from separate runs, so small margins give little reason to prefer one transport.

## Observed windows

Each IPC link opens its raw capture. Bold totals mark the largest count for that workload and role. **Calls/s** divides matched completions by all recorded one-second samples, including idle rows. It is a nominal window average. Each duration column gives the percentage of that file's calls in the bucket, summed across rows before division and rounded to two decimals. Lower bounds are inclusive. TCP is the runner's `net` mode.

| Workload and role | IPC | Calls | Samples | Calls/s | <10 µs | 10–<100 µs | 100 µs–<1 ms | 1–<10 ms | ≥10 ms |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Market producer | [SHM](results/market-data-shm-producer.json) | 44 | 2 | 22.00 | 70.45 | 29.55 | 0 | 0 | 0 |
| Market producer | [UNIX](results/market-data-unix-producer.json) | **148** | 2 | 74.00 | 90.54 | 8.78 | 0 | 0 | 0.68 |
| Market producer | [TCP](results/market-data-net-producer.json) | 147 | 2 | 73.50 | 82.31 | 16.33 | 0.68 | 0 | 0.68 |
| Market consumer | [SHM](results/market-data-shm-consumer.json) | 39 | 1 | 39.00 | 69.23 | 30.77 | 0 | 0 | 0 |
| Market consumer | [UNIX](results/market-data-unix-consumer.json) | **138** | 1 | 138.00 | 91.30 | 7.97 | 0.72 | 0 | 0 |
| Market consumer | [TCP](results/market-data-net-consumer.json) | **138** | 1 | 138.00 | 92.75 | 6.52 | 0.72 | 0 | 0 |
| CPU producer | [SHM](results/cpu-intensive-shm-producer.json) | 39 | 25 | 1.56 | 82.05 | 17.95 | 0 | 0 | 0 |
| CPU producer | [UNIX](results/cpu-intensive-unix-producer.json) | 53 | 7 | 7.57 | 64.15 | 32.08 | 1.89 | 0 | 1.89 |
| CPU producer | [TCP](results/cpu-intensive-net-producer.json) | **10,042** | 5 | 2,008.40 | 99.37 | 0.60 | 0.02 | 0 | 0.01 |
| CPU consumer | [SHM](results/cpu-intensive-shm-consumer.json) | 40 | 25 | 1.60 | 80.00 | 20.00 | 0 | 0 | 0 |
| CPU consumer | [UNIX](results/cpu-intensive-unix-consumer.json) | 47 | 6 | 7.83 | 55.32 | 42.55 | 0 | 0 | 2.13 |
| CPU consumer | [TCP](results/cpu-intensive-net-consumer.json) | **10,038** | 4 | 2,509.50 | 99.19 | 0.79 | 0.02 | 0 | 0 |
| I/O producer | [SHM](results/io-intensive-shm-producer.json) | **19,973** | 14 | 1,426.64 | 50.01 | 0.42 | 0.29 | 49.28 | 0.01 |
| I/O producer | [UNIX](results/io-intensive-unix-producer.json) | 10,136 | 15 | 675.73 | 97.87 | 1.65 | 0.01 | 0 | 0.47 |
| I/O producer | [TCP](results/io-intensive-net-producer.json) | 10,135 | 15 | 675.67 | 99.45 | 0.53 | 0.01 | 0 | 0.01 |
| I/O consumer | [SHM](results/io-intensive-shm-consumer.json) | 30,070 | 16 | 1,879.38 | 5.87 | 60.65 | 0.25 | 33.24 | 0 |
| I/O consumer | [UNIX](results/io-intensive-unix-consumer.json) | 30,106 | 15 | 2,007.07 | 41.59 | 25.07 | 0.15 | 33.15 | 0.04 |
| I/O consumer | [TCP](results/io-intensive-net-consumer.json) | **30,108** | 14 | 2,150.57 | 43.35 | 23.30 | 0.28 | 33.07 | 0 |

## What explains the rankings?

**Market data.** UNIX led TCP 148 to 147 on the producer. The UNIX and TCP consumers tied at 138 calls. Both [UNIX](market-data/unix-sock/producer.c) and [TCP](market-data/net-sock/producer.c) send each update through the kernel. Their [UNIX](market-data/unix-sock/consumer.c) and [TCP](market-data/net-sock/consumer.c) receivers request one packet at a time. UNIX also manages a socket pathname. The aggregate counts cannot identify the extra call. All [100 updates](market-data/updates.txt) fit in the [100-slot SHM queue](market-data/shm/include/utils.h). Its [producer](market-data/shm/producer.c) and [consumer](market-data/shm/consumer.c) copy packets through mapped memory with a process-shared mutex and condition variable. Uncontended operations can stay in user space, consistent with only 44 and 39 calls.

**CPU-intensive.** TCP recorded 10,042 producer and 10,038 consumer calls. It [sends](cpu-intensive/net-sock/producer.c) and [receives](cpu-intensive/net-sock/consumer.c) individual values. UNIX recorded 53 and 47. Its [vector I/O helpers](cpu-intensive/unix-sock/include/utils.h) batch up to 1,024 values per `writev` or `readv`, so 10 batches suffice for 10,000 values when each transfer completes. The [SHM consumer](cpu-intensive/shm/consumer.c) polls mapped counters. Both SHM roles had activity in only 2 of 25 samples. [SHM](cpu-intensive/shm/include/utils.h) processes 50,000 values with a Collatz batch of 5,000, versus 10,000 and 3,000 for [TCP](cpu-intensive/net-sock/include/utils.h) and UNIX. That difference rules out a like-for-like runtime comparison.

**I/O-intensive.** SHM reversed the market-data pattern. Its producer recorded 19,973 calls versus 10,136 for UNIX and 10,135 for TCP. With [10,000 updates](io-intensive/updates__10k.txt) and just [100 slots](io-intensive/shm/include/utils.h), the [producer waits on a full queue](io-intensive/shm/producer.c) and the [consumer signals when it frees a slot](io-intensive/shm/consumer.c). Repeated waits and wakeups can cost more calls than the sockets' per-packet sends. TCP led consumers 30,108 to 30,106 over UNIX. The data cannot explain a two-call difference. All three consumers write a log entry and invoke `fsync` per record, plus a final sync. Socket receives and SHM synchronization add to that common cost.

## How long did calls take?

Pooling calls across IPCs within each role gives more weight to high-volume runs, especially TCP in the CPU workload.

- **Producers.** Only 2 of 10,134 CPU calls took at least 1 ms (0.02%). For I/O the figure was 9,892 of 40,244 (24.58%). SHM alone accounted for 9,843 of those slow I/O calls.
- **Consumers.** Just 1 of 10,125 CPU calls reached 1 ms (0.01%), versus 29,944 of 90,284 I/O calls (33.17%). The I/O share was 33.07–33.24% across transports.

[Collatz arithmetic](cpu-intensive/shm/collatz.c) runs between syscalls. The [UNIX](io-intensive/unix-sock/consumer.c) and [TCP](io-intensive/net-sock/consumer.c) log paths, like SHM, wait for synchronization inside syscalls. The histogram includes blocking and scheduling delay. It cannot identify a syscall by duration alone.

### Bonus #1 — Which calls dominated SHM time?

Two separate I/O runs with the [bonus observer](https://github.com/mihai2500/hackathon_so/tree/a86270781e9c31daf66ec4d2df1881e74e8add5f/observer) recorded the five syscall types with the greatest aggregate duration in each interval. This duration (`total_us`) determines the `top_syscalls` ranking, computed before truncation to microseconds. `max_us` is the longest individual call of that type in the interval. The second sample of each run illustrates the difference.

| Capture | Leading syscall | Count | total_us | max_us |
|---|---|---:|---:|---:|
| [Producer](results/bonus/io-intensive-shm-producer.json#L2) | `futex` | 1,438 | 994,067 | 3,059 |
| [Consumer](results/bonus/io-intensive-shm-consumer.json#L2) | `fsync` | 750 | 965,737 | 3,570 |

`futex` led all 15 active producer samples. `fsync` led all 14 active consumer samples, even though the second sample had more writes (755) than syncs. This supports the synchronization explanation. The two repeats are excluded from the baseline totals.

## Capture quality and limits

The [kernel hooks](observer/observer.bpf.c) pair entry and exit by thread. The [loader](observer/main.c) sums per-CPU counters and emits interval differences. All **18 baseline files** contained activity. All **170 JSON lines** parsed with a stable PID per file and five nonnegative buckets summing to `syscall_count`. The 151,441 matched calls included 45 negative returns. There were no unmatched exits or failed start inserts. All six baseline I/O runs produced 10,000 log lines each.

- **Timing.** We ran [run.sh](run.sh) serially on Ubuntu 24.04 under WSL2 at revision `15065f9`. The runner normally starts the producer 0.5 s before the consumer, then attaches to the selected PID. A temporary bpftrace probe paused both processes at exec and identified their kernel TGIDs. An external launcher resumed the selected role only after attachment and gave the producer roughly 0.5 s head start. This captures early user-space setup and can include startup waits. Earlier execution, including the initial exec, lies outside the window. An ungated run can miss a short workload entirely.
- **Short or potentially partial windows.** All six market runs had one active sample. The [I/O TCP producer](results/io-intensive-net-producer.json#L1) also completed all 10,135 observed calls in its first sample, followed by 14 idle rows while the runner waited. Its average falls from 10,135 calls per active sample to 675.67 per recorded sample. The runner allows 1.5 s after both roles finish. The market consumers, I/O SHM producer and I/O socket consumers end on active rows, so the files alone cannot confirm full coverage.
- **Timestamp gaps.** The [CPU SHM producer](results/cpu-intensive-shm-producer.json#L16) and [I/O UNIX consumer](results/io-intensive-unix-consumer.json#L4) each have a two-second step. The [I/O SHM consumer](results/io-intensive-shm-consumer.json#L7) has a three-second step. The [bonus producer](results/bonus/io-intensive-shm-producer.json#L4) also has a two-second step. Cumulative counters can span a delayed read. The timestamps cannot establish whether any activity was missed. No samples were interpolated.
