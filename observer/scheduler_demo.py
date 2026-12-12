"""Live smoke test. Run as root from the repository root with bpftrace installed."""

import hashlib
import json
import math
import os
import signal
import subprocess
import sys
import threading
import time


def busy(cpu):
    os.sched_setaffinity(0, {cpu})
    hashlib.pbkdf2_hmac("sha256", b"demo", b"salt", 100_000_000)


def target(cpus):
    # Wait until the identity probe is attached, then mark this process.
    if not sys.stdin.readline():
        return
    os.kill(os.getpid(), 0)
    if not cpus:
        time.sleep(30)
        return
    for cpu in cpus[1:]:
        threading.Thread(target=busy, args=(cpu,)).start()
    busy(cpus[0])


def kernel_tgid(child):
    # The kill argument is namespace-local. bpftrace's pid is the kernel TGID.
    program = f"""
        BEGIN {{ printf("ready\\n"); }}
        tracepoint:syscalls:sys_enter_kill
        /args->pid == {child.pid} && args->sig == 0/
        {{ printf("%d\\n", pid); exit(); }}
    """
    with subprocess.Popen(
        ["bpftrace", "-q", "-B", "line", "-e", program],
        stdout=subprocess.PIPE, text=True,
    ) as probe:
        try:
            if probe.stdout.readline().strip() != "ready":
                raise RuntimeError("Could not attach the identity probe")
            child.stdin.write("start\n")
            child.stdin.flush()
            probe.wait(timeout=5)
            return int(probe.stdout.readline())
        finally:
            probe.kill()


def observe(tgid, workers):
    with subprocess.Popen(
        ["./bazel-bin/observer/observer", str(tgid)],
        env=dict(os.environ, OBSERVER_TIMING="1"),
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    ) as observer:
        try:
            print(observer.stderr.readline(), end="", file=sys.stderr)
            previous = 0
            for _ in range(5):
                line = observer.stdout.readline()
                if not line:
                    raise RuntimeError(observer.stderr.read())
                timing = observer.stderr.readline()
                print(line, end="", flush=True)
                print(timing, end="", file=sys.stderr)
                row = json.loads(line)
                wall, cpu = [int(field.split("=")[1]) for field in timing.split()]
                assert row["pid"] == tgid and row["cpu_migrations"] >= 0
                assert row["syscall_count"] == sum(row["syscall_duration_histogram"])
                assert isinstance(row["top_syscalls"], list)
                assert cpu >= 0 and row["context_switches"] >= 0
                assert round(row["cpu_time_ms"] * 1e6) == previous + cpu
                assert math.isclose(cpu * 100 / wall, row["cpu_percent"], abs_tol=0.00000051)
                previous += cpu
            if workers and not previous:
                raise RuntimeError("No running time observed. Check TGID and scheduling.")
        finally:
            observer.send_signal(signal.SIGINT if workers == 1 else signal.SIGTERM)
            if observer.wait(timeout=3) or observer.stderr.read():
                raise RuntimeError("Observer failed or reported unexpected diagnostics")


def demo():
    available = sorted(os.sched_getaffinity(0))
    print(f"Allowed CPUs {available}", file=sys.stderr)
    for workers in range(min(2, len(available)) + 1):
        cpus = available[:workers]
        with subprocess.Popen(
            [sys.executable, __file__, "target", *map(str, cpus)],
            stdin=subprocess.PIPE, text=True,
        ) as child:
            try:
                tgid = kernel_tgid(child)
                print(f"Local PID {child.pid}, kernel TGID {tgid}, busy CPUs {cpus}",
                      file=sys.stderr)
                time.sleep(0.2)
                observe(tgid, workers)
            finally:
                child.kill()


if __name__ == "__main__":
    if sys.argv[1:2] == ["target"]:
        target(list(map(int, sys.argv[2:])))
    else:
        demo()
