# AI-assisted project log

### Architecture & Design

**Problem & Design Thinking:** The assignment needs per-second statistics for completed syscalls of a running process and evidence from 18 workload/IPC/role combinations. We chose the skeleton's per-thread timestamp hash because entry and exit can occur on different CPUs. The per-CPU totals let the loader obtain a histogram with one map read per interval. A ring buffer is reserved for optional individual events such as slow calls. The kernel teammate owns pairing and accounting. The user-space teammate owns snapshot reduction, JSON, captures and analysis. The interface and milestone acceptance criteria are recorded in [PLAN.md](PLAN.md).

**How AI Was Used:** The team asked the agent to read the official skeleton, reconcile the earlier Makefile guidance with Bazel, and prepare a design before implementation. The agent inspected the requested documents and all five package trees, including build rules, formatting files, workload helpers and input datasets. It checked the proposal against the actual runner and producers. This exposed three interpretation issues: short runs may end before attachment, the CPU variants do different amounts of Collatz work, and the I/O variants consume the 10k feed and sync each log update. The agent drafted the working rules and plan. Teammate review and live kernel verification are pending.

**Verification:** Design and repository checks performed from PowerShell in the module root:

| Exact command | Observed result |
|---|---|
| `wsl bash -n run.sh && wsl test -r /sys/kernel/btf/vmlinux && wsl cat .bazelversion` | Runner syntax passed, kernel BTF was readable, and the version pin was 9.3.3. |
| `wsl grep -nE 'TODO [1-6]' observer/observer.bpf.c observer/main.c` | Four kernel TODOs and two user-space TODOs matched the planned ownership. |
| `wsl wc -l market-data/updates.txt io-intensive/updates__10k.txt` | 100 and 10,000 input lines respectively. |
| `wsl git ls-files --stage run.sh` | The runner is tracked as mode 100644. Invoking it with Bash works independently of the executable bit. |
| `wsl git diff --check` | The tracked documentation edit passed the whitespace check. |
| `wsl bazel version` | Reported `bazel: command not found` in WSL. The pinned build and live eBPF checks are pending. |
