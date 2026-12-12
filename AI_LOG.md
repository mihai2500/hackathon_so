# AI-assisted project log

### Entry #1 — Problem Analysis, Architectural Design and AI Workflow

**Problem & Design Thinking:** The assignment needs one-second statistics for a running process and its threads, plus evidence from 18 workload, IPC and role combinations. The design pairs entries and exits in a shared per-thread hash so CPU migration preserves the timestamp. Kernel handlers update cumulative per-CPU counters. User space reads and sums those values, subtracts the previous snapshot and prints one JSON line. This keeps the core to one map read per interval and makes multi-CPU reads best-effort snapshots. A bounded ring buffer is proposed for optional individual slow-call records. The plan prioritizes exact core JSON, then matrix evidence, three bonus candidates and final figures. [Technical plan](PLAN.md)

**How AI Was Used:** The user supplied the assignment brief, pointed to the skeleton files and requested a documentation-only planning pass. The agent read the brief, repository README files, build and runner files, reference patterns and all files in `observer/`. It checked the TODOs and consulted the verifier and libbpf references. The agent aligned `AGENTS.md` with the assignment, revised the existing `PLAN.md` and consolidated the design history into this entry. The plan assigns the kernel code and any agreed shared-header edit to Teammate A, and the loader, experiment evidence, report and visualization to Teammate B. Those are proposed roles. Human review, implementation and live verification are pending. [Working agreements](AGENTS.md) · [Linux BPF verifier](https://docs.kernel.org/bpf/verifier.html) · [libbpf map lookup](https://docs.ebpf.io/ebpf-library/libbpf/userspace/bpf_map__lookup_elem/)

**Verification:** The agent ran these checks from PowerShell in the root Bazel workspace during the documentation pass.

| Exact command | Observed result |
| --- | --- |
| `wsl git status --short --branch` | The checkout started clean on `main`, tracking `origin/main`. |
| `rg -n 'TODO [1-6]' observer/observer.bpf.c observer/main.c` | Confirmed TODOs 1–4 in the BPF program and 5–6 in the loader. |
| `wsl bash -n run.sh` | The runner passed Bash syntax checking. |
| `wsl git ls-files --stage -- run.sh` | The root runner is tracked as mode `100644`, so the plan gives the Bash invocation for this checkout. |
| `wsl test -r /sys/kernel/btf/vmlinux` | Exit status 0. Kernel BTF is readable in WSL. |
| `wsl bazel version` | Bazelisk v1.31.0 selected Bazel 9.3.3. |
| `wsl git diff --check` | The documentation changes passed the whitespace check. |

The build, verifier load, tracepoint attachment and live JSON checks are scheduled for Milestone 1. The 18 benchmark captures are scheduled for Milestone 2.

#### Earlier design checks retained from the existing log

| Exact command | Observed result |
|---|---|
| `wsl bash -n run.sh && wsl test -r /sys/kernel/btf/vmlinux && wsl cat .bazelversion` | Runner syntax passed, kernel BTF was readable, and the version pin was 9.3.3. |
| `wsl grep -nE 'TODO [1-6]' observer/observer.bpf.c observer/main.c` | Four kernel TODOs and two user-space TODOs matched the planned ownership. |
| `wsl wc -l market-data/updates.txt io-intensive/updates__10k.txt` | 100 and 10,000 input lines respectively. |
| `wsl git ls-files --stage run.sh` | The runner is tracked as mode 100644. Invoking it with Bash works independently of the executable bit. |
| `wsl git diff --check` | The tracked documentation edit passed the whitespace check. |
| `wsl bazel version` | Reported `bazel: command not found` during the earlier pass. The current verification above confirms the version is now available. |
