"""Privileged supervisor for one pair of unprivileged benchmark processes."""

import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "observer"))
from scheduler_demo import kernel_tgid

PREFIX = {"market-data": "md", "cpu-intensive": "cpuint", "io-intensive": "io"}
# Mark the child for the identity probe, then wait for the observer before exec.
GATE = 'read -r marker && kill -0 "$$" && read -r start && exec "$1"'


def capture(work, ipc, role, uid, gid, tmp):
    directory = tmp / "work"
    directory.mkdir()
    os.chown(directory, int(uid), int(gid))
    tmp.chmod(0o711)
    for source in (ROOT / work).glob("updates*.txt"):
        (tmp / source.name).symlink_to(source)
    children = {}
    observer = None
    with tempfile.TemporaryFile(mode="w+") as rows:
        try:
            for name in ("producer", "consumer"):
                binary = ROOT / "bazel-bin" / work / f"{PREFIX[work]}-{ipc}-{name}"
                children[name] = subprocess.Popen(
                    ["/bin/bash", "-c", GATE, "gate", binary], cwd=directory,
                    user=int(uid), group=int(gid), extra_groups=[],
                    stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True,
                )
            target = children[role]
            tgid = kernel_tgid(target)
            observer = subprocess.Popen(
                [ROOT / "bazel-bin/observer/observer", str(tgid)],
                stdout=rows, stderr=subprocess.PIPE, text=True,
            )
            for line in observer.stderr:
                print(line, end="", file=sys.stderr)
                if line.startswith(f"Watching PID {tgid};"):
                    break
            else:
                raise RuntimeError("Observer failed to attach")

            for name, child in children.items():
                if name == "consumer":
                    time.sleep(0.5)
                if child != target:
                    child.stdin.write("mark\n")
                child.stdin.write("run\n")
                child.stdin.close()

            while any(child.poll() is None for child in children.values()):
                if observer.poll() is not None or any(c.returncode for c in children.values()):
                    raise RuntimeError("Observer or workload exited unexpectedly")
                time.sleep(0.05)
            for child in children.values():
                if child.returncode:
                    raise RuntimeError(f"{child.args[-1]} returned {child.returncode}")
            time.sleep(1.5)
            observer.send_signal(signal.SIGINT)
            _, diagnostics = observer.communicate(timeout=5)
            print(diagnostics, end="", file=sys.stderr)
            if observer.returncode:
                raise RuntimeError("Observer failed")
        finally:
            for process in [*children.values(), observer]:
                if process is not None and process.poll() is None:
                    process.kill()
                    process.wait()

        rows.seek(0)
        calls = 0
        for line in rows:
            row = json.loads(line)
            buckets = row["syscall_duration_histogram"]
            if row["pid"] != tgid or len(buckets) != 5 or sum(buckets) != row["syscall_count"]:
                raise ValueError("Invalid observer sample")
            calls += row["syscall_count"]
            sys.stdout.write(line)
        if not calls:
            raise RuntimeError("No matched calls. Check the target TGID.")


def stop(signum, frame):
    raise SystemExit(128 + signum)


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGALRM, stop)
    signal.alarm(180)
    with tempfile.TemporaryDirectory() as tmp:
        capture(*sys.argv[1:], Path(tmp))
