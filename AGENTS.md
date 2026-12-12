# Working agreements for the eBPF Market Data Observer

## Build, test and run

- Use the official assignment and the root `MODULE.bazel`, `.bazelversion`, package `BUILD.bazel` files and `run.sh` as the workflow references. Work from the repository root. The reference environment is the course Ubuntu 26.04 VM. From PowerShell, prefix Linux commands with `wsl`.
- Use Bazelisk as `bazel` to select the version pinned in `.bazelversion` (9.3.3). The `ebpf_observer` module pins `rules_cc` 0.2.27. Check `bazel version` and `test -r /sys/kernel/btf/vmlinux`. See the [official assignment](ebpf-observer/README.md#setup) for Clang, LLVM, bpftool and libbpf prerequisites.
- Build as an ordinary user. After implementation changes, run `bazel build //example:counter //observer:observer` and `bazel build //...`. In PowerShell, use `wsl bazel build //example:counter //observer:observer` and `wsl bazel build //...`. Fix project warnings and build errors. Run relevant Bazel tests when defined and verify with a live target. The supplied packages have no test targets or automatic checker. For documentation-only changes, check the instructions against the source and run `wsl git diff --check` from PowerShell.
- Use `sudo ./bazel-bin/observer/observer <PID>` for a live smoke test, replacing `<PID>` with a running target's PID. The official benchmark invocation is `./run.sh <workload> <ipc> [role]`. In this checkout, use `bash run.sh` in Linux or `wsl bash run.sh` from PowerShell because the root script is tracked without an executable bit. Workloads are `market-data`, `cpu-intensive` and `io-intensive`. The runner accepts `shm`, `unix` and `net`, with `consumer` as the default role and `producer` as the other choice. Run each combination sequentially. Check stderr and the JSON in `results/<workload>-<ipc>-<role>.json` before accepting a capture.
- Use the Bazel BPF genrules in `observer/` and `example/`. They generate package-local `vmlinux.h` from kernel BTF, compile each BPF object with Clang's BPF target and generate a libbpf skeleton header. The host binary links libbpf and uses the embedded object. Keep ASan, UBSan and TSan flags off BPF compilation actions. The root `Makefile`, root `vmlinux.h` and standalone examples in `patterns_so.md` are references for separate exercises.

## Implementation and evidence

- Implement the observer only in C, using eBPF and libbpf. Never read `/proc` for any metric obtainable via eBPF. Keep metric JSON on stdout and diagnostics on stderr. Preserve the assignment's required JSON fields and one-second interval.
- Never modify the supplied benchmark workloads in `market-data/`, `cpu-intensive/` or `io-intensive/`, including their sources, build definitions and input data. Add any test workloads separately.
- Follow the local .clang-format and error handling conventions. In POSIX examples using utils.h, check fatal syscall failures with DIE and use log_msg for diagnostics. In the observer, check syscall, allocation and libbpf results using each API's convention and the loader's cleanup path. Check mmap against MAP_FAILED, handle EINTR and partial transfers where applicable, and use pthread return codes for diagnostics.
- Filter by target TGID early. Check every map lookup for NULL before dereferencing and copy needed values before deletion. Bound indices and loops so the verifier can prove every access. Use small constant bounds with unrolling or a bounded bpf_loop where needed. Use BPF_CORE_READ or the appropriate kernel/user probe-read helper for external memory. Read tracepoint context fields with their supplied types. Pair successful ring-buffer reservations with submit or discard. Preserve the supplied Dual BSD/GPL license sections and use a GPL license section for new BPF programs.
- Protect shared mutable user-space state if threads are introduced. Wait on condition variables with a predicate under a mutex, and join workers before destroying their resources. Record load/attach failures separately from compile failures.
- **English technical artifacts.** Write all project code comments and all content in `PLAN.md`, `AI_LOG.md`, `REPORT.md` and `README.md` in clear, presentation-ready English.
- **Summarize every completed milestone.** Give 4–6 bullets covering what changed, why, the key tradeoffs and how data travels between kernel and user space. For a documentation milestone, describe that flow as a design. Report verification results and any checks still pending.
- **Maintain AI_LOG.md per feature.** Append an English entry after each completed and tested feature. Attribute human and agent work accurately and record exact commands and observed results. Use this format:

  ```markdown
  ### [Feature Name]

  **Problem & Design Thinking:** [Problem, design choice and tradeoff.]

  **How AI Was Used:** [Prompt or role, generated work, and who adjusted or verified it.]

  **Verification:** [Exact commands, results and any checks still pending.]
  ```
