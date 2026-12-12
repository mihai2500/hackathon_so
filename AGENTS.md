# Working agreements for the eBPF Market Data Observer

## Build, test and run

- The assignment README, MODULE.bazel, .bazelversion, package BUILD.bazel files and run.sh define the workflow. Work from the directory containing MODULE.bazel. The reference environment is the course Ubuntu 26.04 VM. From Windows, build and run in Linux through WSL, prefixing each command with `wsl`. In the VM, use the same commands without that prefix.
- Use Bazelisk as `bazel` to select the pinned version (currently 9.3.3). The module is `ebpf_observer` and pins `rules_cc` 0.2.27. Check `wsl bazel version` and `wsl test -r /sys/kernel/btf/vmlinux`. See README.md for the Clang, LLVM, bpftool and libbpf prerequisites.
- After implementation changes, build the affected targets, then the workspace: `wsl bazel build //example:counter //observer:observer` and `wsl bazel build //...`. Fix warnings and build errors in project changes. Run relevant Bazel tests when defined. The supplied packages have no test targets or automatic checker. Verify behavior with a live target and inspect the captured JSON. For documentation-only changes, check the instructions against the source and run `wsl git diff --check`.
- Build as an ordinary user. For a live smoke test use `wsl sudo ./bazel-bin/observer/observer <PID>`, substituting a running target's PID. For assignment evidence, use `wsl bash run.sh market-data shm consumer` from the workspace. The script handles observer privileges, role selection and the variant working directory. Run each combination of workload, IPC and role sequentially. Inspect stderr and the contents of `results/<workload>-<ipc>-<role>.json` before accepting a run.
- Use the Bazel BPF genrules in observer/ and example/. They generate package-local vmlinux.h from the running kernel, compile each BPF object with Clang's BPF target, and generate a libbpf skeleton header. The host binary links libbpf and uses the embedded object. Keep ASan, UBSan and TSan flags off all BPF compilation actions. The root Makefile, root vmlinux.h and standalone examples in patterns_so.md are references for separate exercises.

## Implementation and evidence

- Implement the observer in C with eBPF and libbpf. Preserve the supplied workloads for comparison. Add separate test workloads when needed. Collect eBPF-observable metrics through eBPF. Keep metric JSON on stdout and diagnostics on stderr. Preserve the required fields and one-second interval.
- Follow the local .clang-format and error handling conventions. In POSIX examples using utils.h, check fatal syscall failures with DIE and use log_msg for diagnostics. In the observer, check syscall, allocation and libbpf results using each API's convention and the loader's cleanup path. Check mmap against MAP_FAILED, handle EINTR and partial transfers where applicable, and use pthread return codes for diagnostics.
- Filter by target TGID early. Check every map lookup for NULL before dereferencing and copy needed values before deletion. Bound indices and loops so the verifier can prove every access. Use small constant bounds with unrolling or a bounded bpf_loop where needed. Use BPF_CORE_READ or the appropriate kernel/user probe-read helper for external memory. Read tracepoint context fields with their supplied types. Pair successful ring-buffer reservations with submit or discard. Preserve the supplied Dual BSD/GPL license sections and use a GPL license section for new BPF programs.
- Protect shared mutable user-space state if threads are introduced. Wait on condition variables with a predicate under a mutex, and join workers before destroying their resources. Record load/attach failures separately from compile failures.
- **English technical artifacts.** Write all new code comments, plans, AI_LOG.md and final README.md documentation in clear, concise, presentation-ready English. Use English for REPORT.md as well.
- **Explain every change.** After each implemented task, give 4–6 bullets covering what changed, why, the tradeoffs, and how data travels between kernel and user space. For documentation-only work, identify the flow as a design.
- **Maintain AI_LOG.md per feature.** Append an English entry after each completed and tested feature. Attribute human and agent work accurately and record exact commands and observed results. Use this format:

  ```markdown
  ### [Feature Name]

  **Problem & Design Thinking:** [Problem, design choice and tradeoff.]

  **How AI Was Used:** [Prompt or role, generated work, and who adjusted or verified it.]

  **Verification:** [Exact commands, results and any checks still pending.]
  ```
