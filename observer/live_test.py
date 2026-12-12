"""Integration checks for a privileged Linux host with bpftrace and BTF."""

import json
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile

from scheduler_demo import kernel_tgid

OBSERVER = "./bazel-bin/observer/observer"


def run(*args, success=True):
    result = sp.run([OBSERVER, *map(str, args)], capture_output=True,
                    text=True, timeout=10)
    assert result.returncode == (0 if success else 1), result
    return result


def controlled(options, code):
    # The first read lets the identity probe attach. The second gates the work.
    program = "import os,time\ninput()\nos.kill(os.getpid(),0)\ninput()\n" + code
    with sp.Popen([sys.executable, "-c", program], stdin=sp.PIPE, text=True) as child:
        try:
            tgid = kernel_tgid(child)
            with sp.Popen([OBSERVER, *map(str, options), str(tgid)], text=True,
                          stdout=sp.PIPE, stderr=sp.PIPE) as obs:
                try:
                    ready = obs.stderr.readline()
                    assert ready.startswith(f"Watching PID {tgid};"), ready
                    child.stdin.write("go\n")
                    child.stdin.flush()
                    out, err = obs.communicate(timeout=10)
                    assert obs.returncode == 0, err
                    assert child.wait(timeout=5) == 0
                    return tgid, out, err
                finally:
                    obs.kill()
        finally:
            child.kill()


def check_options(folder):
    for args in [("-i", 0), ("-d", -1), ("-i", 2, "-d", 3), ("-i", "bad")]:
        assert not run(*args, 1, success=False).stdout
    path = folder / "metrics.json"
    pid, out, err = controlled(["-i", 2, "-d", 4, "-o", path],
                               "for _ in range(100): os.getpid()\ntime.sleep(0.05)")
    assert not out and not err
    original = path.read_text()
    active, idle = map(json.loads, original.splitlines())
    assert active["pid"] == idle["pid"] == pid
    assert active["syscall_count"] == sum(active["syscall_duration_histogram"]) >= 100
    assert idle["syscall_count"] == 0
    run("-o", path, 1, success=False)
    assert path.read_text() == original
    print("Capture options passed")


def check_logging(folder):
    log = folder / "trace.log"
    verbose = run("-v", "-l", log, "-d", 1, 2147483647)
    assert not verbose.stderr and json.loads(verbose.stdout)["syscall_count"] == 0
    assert "Watching PID" in log.read_text() and "elapsed_ns=" in log.read_text()
    quiet = run("-q", "-d", 1, 2147483647)
    assert not quiet.stderr and json.loads(quiet.stdout)["pid"] == 2147483647
    assert run("-q", "-v", 1, success=False).stderr
    assert run("-l", log, 1, success=False).stderr
    print("Logging passed")


def check_migrations():
    if len(os.sched_getaffinity(0)) < 2:
        print("Migration test requires two allowed CPUs, skipping")
        return
    _, out, _ = controlled(["-d", 2], """
a, b = sorted(os.sched_getaffinity(0))[:2]
for cpu in (a, b, a):
    os.sched_setaffinity(0, {cpu})
    time.sleep(0.02)
""")
    rows = list(map(json.loads, out.splitlines()))
    count = sum(r["cpu_migrations"] for r in rows)
    assert count >= 2, rows
    print("Migrations", count)


def check_events(folder):
    events = folder / "events.json"
    pid, out, _ = controlled(["-e", events, "-d", 1],
                             "for _ in range(100): os.getpid()")
    rows = list(map(json.loads, events.read_text().splitlines()))
    calls = [e for e in rows if e["event"] == "syscall"]
    assert sum(e["id"] == 39 for e in calls) == 100  # x86-64 getpid
    assert all(e["tid"] == pid and e["duration_ns"] >= 0 for e in calls)
    assert json.loads(out)["event_drops"] == 0
    print("Ring delivered 100 getpid calls")


def check_threads(folder):
    events = folder / "threads.json"
    pid, out, _ = controlled(["-e", events, "-d", 1], """
import threading
worker = threading.Thread(target=lambda: time.sleep(0.01))
worker.start()
worker.join()
child = os.fork()
if not child:
    os._exit(0)
os.waitpid(child, 0)
""")
    rows = [e for e in map(json.loads, events.read_text().splitlines())
            if e["event"].startswith("thread_")]
    assert all(e["pid"] == pid for e in rows)
    start, end = [e for e in rows if e["tid"] != pid]
    assert start["event"] == "thread_start" and end["event"] == "thread_exit"
    assert start["tid"] == end["tid"] and end["time_ns"] >= start["time_ns"]
    assert json.loads(out)["event_drops"] == 0
    print("Thread start and exit paired, fork excluded")


def check_alert():
    _, out, err = controlled(["-a", 20000, "-d", 1],
                             "os.getpid()\ntime.sleep(0.06)")
    alerts = [line for line in err.splitlines() if line.startswith("slow ")]
    assert any("nanosleep" in line and "run_delay_ns=" in line for line in alerts), err
    assert all(int(line.split("duration_us=")[1].split()[0]) >= 20000
               for line in alerts)
    assert json.loads(out)["event_drops"] == 0
    print(alerts[0])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        check_options(Path(tmp))
        check_logging(Path(tmp))
        check_migrations()
        check_events(Path(tmp))
        check_threads(Path(tmp))
        check_alert()
