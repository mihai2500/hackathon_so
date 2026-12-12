"""Integration checks for a privileged Linux host with bpftrace and BTF."""

from contextlib import ExitStack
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
                    if not ready.startswith(f"Watching PID {tgid};"):
                        obs.kill()
                        raise RuntimeError(ready + obs.stderr.read())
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


def check_multiple(folder):
    run(1, 1, success=False)
    run(*range(1, 10), success=False)
    path = folder / "pair.json"
    code = "import os\ninput()\nos.kill(os.getpid(),0)\ninput()\n"
    with ExitStack() as stack:
        def spawn(*args, **kwargs):
            proc = stack.enter_context(sp.Popen(args, text=True, **kwargs))
            stack.callback(proc.kill)
            return proc

        active = spawn(sys.executable, "-c", code + "for _ in range(500): os.getpid()",
                       stdin=sp.PIPE)
        idle = spawn(sys.executable, "-c", code, stdin=sp.PIPE)
        first, second = kernel_tgid(active), kernel_tgid(idle)
        obs = spawn(OBSERVER, "-d", "2", "-e", str(path), str(first), str(second),
                    stdout=sp.PIPE, stderr=sp.PIPE)
        for pid in (first, second):
            assert obs.stderr.readline().startswith(f"Watching PID {pid};")
        active.stdin.write("go\n")
        active.stdin.flush()
        out, err = obs.communicate(timeout=6)
        assert not err and obs.returncode == 0, err
        rows = list(map(json.loads, out.splitlines()))
        assert [r["pid"] for r in rows] == [first, second, first, second]
        assert rows[0]["syscall_count"] >= 500
        assert all(r["syscall_count"] == 0 for r in rows[1:])
        assert all(e["pid"] == first for e in map(json.loads, path.read_text().splitlines()))
        print("Isolated targets", [r["syscall_count"] for r in rows])


def check_contention():
    _, out, _ = controlled(["-d", 2], """
import hashlib,threading
os.sched_setaffinity(0, {min(os.sched_getaffinity(0))})
def busy():
    hashlib.pbkdf2_hmac("sha256", b"key", b"salt", 350000)
thread = threading.Thread(target=busy)
thread.start()
busy()
thread.join()
time.sleep(.12)
""")
    rows = list(map(json.loads, out.splitlines()))
    waits = sum(sum(r["runnable_delay_histogram_us"]) for r in rows)
    queued = sum(r["runnable_delay_ms"] for r in rows)
    assert waits > 0 and queued > 0, rows
    print("Runnable waits", waits, "queued ms", queued)
    blocked = sum(r["off_cpu_blocked_ms"] for r in rows)
    ready = sum(r["off_cpu_runnable_ms"] for r in rows)
    total = sum(r["off_cpu_time_ms"] for r in rows)
    assert total + 0.001 >= blocked + ready and blocked >= 100 and ready > 0
    assert sum(r["off_cpu_histogram_us"][-1] for r in rows) >= 1
    print("Off CPU ms", total, "blocked", blocked, "runnable", ready)


def check_faults():
    _, out, _ = controlled(["-F", "-d", 2], """
import mmap
region = mmap.mmap(-1, 1024 * mmap.PAGESIZE, flags=mmap.MAP_PRIVATE)
region.madvise(mmap.MADV_NOHUGEPAGE)
for p in range(1024):
    region[p * mmap.PAGESIZE] = 1
""")
    first, quiet = map(json.loads, out.splitlines())
    assert first["minor_page_faults"] >= 1024, first
    assert first["page_faults"] == first["minor_page_faults"] + first["major_page_faults"]
    assert sum(first["page_fault_duration_histogram_us"]) == first["page_faults"]
    assert first["page_fault_time_ns"] > 0 and not first["fault_misses"]
    assert quiet["page_faults"] == 0
    print("Page faults", first["minor_page_faults"], first["major_page_faults"],
          first["page_fault_duration_histogram_us"], first["page_fault_time_ns"])


def check_rss():
    _, out, _ = controlled(["-R", "-F", "-d", 3], """
import mmap
region = mmap.mmap(-1, 32 * 1024 * 1024, flags=mmap.MAP_PRIVATE)
for p in range(0, len(region), mmap.PAGESIZE):
    region[p] = 1
time.sleep(1.35)
region.close()
time.sleep(1.05)
""")
    full, released, exited = map(json.loads, out.splitlines())
    print("RSS bytes", full["rss_bytes"], released["rss_bytes"], exited["rss_bytes"])
    assert full["rss_bytes"] - released["rss_bytes"] > 24 * 1024 * 1024
    assert released["rss_bytes"] > 0 and exited["rss_bytes"] is None
    assert full["page_faults"] > 0


def check_stacks(folder):
    path = folder / "stacks.json"
    run("-s", "-a", 100, 1, success=False)
    run("-s", "-e", path, 1, success=False)
    pid, out, _ = controlled(["-e", path, "-s", "-a", 20000, "-d", 1],
                             "os.getpid()\ntime.sleep(.06)")
    assert path.stat().st_mode & 0o077 == 0
    events = list(map(json.loads, path.read_text().splitlines()))
    stacks = [e for e in events if e["event"] == "user_stack"]
    assert stacks and not json.loads(out)["event_drops"]
    for stack in stacks:
        assert stack["pid"] == pid and stack["duration_ns"] >= 20_000_000
        assert any(e["event"] == "syscall" and e["time_ns"] == stack["time_ns"]
                   and e["tid"] == stack["tid"] and e["id"] == stack["id"]
                   for e in events)
    sleep = next(s for s in stacks if s["id"] in (35, 230))
    assert 0 < len(sleep["ips"]) <= 16 and sleep["stack_error"] == 0
    assert all(int(ip, 16) > 0 for ip in sleep["ips"])
    print("Sleep stack frames", len(sleep["ips"]))


def check_io():
    _, out, _ = controlled(["-I", "-d", 2], """
r, w = os.pipe()
os.dup2(r, 100)
os.dup2(w, 101)
os.writev(101, [b"abc", b"defg"])
os.close(101)
os.close(w)
assert os.read(100, 1024) == b"abcdefg"
assert os.read(100, 1024) == b""
try:
    os.write(101, b"fail")
except OSError:
    pass
""")
    active, idle = map(json.loads, out.splitlines())
    by_fd = {item["fd"]: item for item in active["io_by_fd"]}
    assert by_fd[100]["read_bytes"] == 7 and by_fd[100]["reads"] == 2
    assert by_fd[101]["write_bytes"] == 7 and by_fd[101]["writes"] == 2
    assert by_fd[101]["errors"] == 1 and active["io_errors"] >= 1
    assert active["read_operations"] + active["write_operations"] == sum(
        active["io_duration_histogram_us"])
    assert not idle["io_by_fd"] and not idle["io_bytes_per_second"]
    print("Pipe descriptors", by_fd[100], by_fd[101])


def check_io_capacity(folder):
    events = folder / "combined.json"
    code = """
import socket
left, right = socket.socketpair()
os.dup2(left.fileno(), 201)
os.dup2(right.fileno(), 202)
os.write(201, b"socket")
os.read(202, 128)
handle = os.open(os.devnull, os.O_WRONLY)
for fd in range(300, 380):
    os.dup2(handle, fd)
    os.write(fd, b"x")
time.sleep(0.04)
"""
    _, out, _ = controlled(["-I", "-F", "-R", "-s", "-e", events,
                            "-a", 20000, "-d", 1], code)
    row = json.loads(out)
    fds = {entry["fd"]: entry for entry in row["io_by_fd"]}
    assert len(fds) == 64 and row["io_ungrouped"] >= 16
    assert row["write_bytes"] >= 86 and row["io_bytes_per_second"] > 0
    assert fds[201]["write_bytes"] == fds[202]["read_bytes"] == 6
    grouped = sum(fd["reads"] + fd["writes"] for fd in fds.values())
    assert grouped + row["io_ungrouped"] == sum(row["io_duration_histogram_us"])
    print("Combined modes, grouped FDs", len(fds), "ungrouped", row["io_ungrouped"])


def backing_disk(folder):
    """Select the whole device for a temporary file, including partitions."""
    dev = folder.stat().st_dev
    disk = f"{os.major(dev)}:{os.minor(dev)}"
    sysdev = Path("/sys/dev/block") / disk
    if not sysdev.exists():
        return None
    if (sysdev / "partition").exists():
        return (sysdev.resolve().parent / "dev").read_text().strip()
    return disk


def check_disk(folder):
    for bad in ("8", "-1:2", "8:", "8:48x", "4096:0", "0:1048576"):
        run("-B", bad, 1, success=False)
    disk = backing_disk(folder)
    if disk is None:
        print("Disk demo needs a block-backed temporary directory, skipping")
        return
    path = folder / "direct.dat"
    _, out, _ = controlled(["-B", disk, "-I", "-d", 2], f"""
import mmap
buf = mmap.mmap(-1, 4096)
buf[:] = b"x" * 4096
fd = os.open({str(path)!r}, os.O_CREAT | os.O_EXCL | os.O_WRONLY | os.O_DIRECT, 0o600)
for i in range(32):
    if os.pwrite(fd, buf, i * 4096) != 4096: raise RuntimeError("short write")
os.fsync(fd)
os.close(fd)
""")
    active, quiet = map(json.loads, out.splitlines())
    device = active["block_io_device"]
    print("Device", device, "attributed", active["block_io_requests"],
          active["block_io_latency_histogram_us"])
    assert active["write_bytes"] >= 32 * 4096
    assert device["id"] == disk and not device["dropped_issues"]
    assert device["requests"] == sum(device["latency_histogram_us"]) > 0
    assert active["block_io_requests"] == sum(active["block_io_latency_histogram_us"])
    assert active["block_io_requests"] <= device["requests"]
    if not active["block_io_requests"]:
        print("No single-bio origin confirmed on this device")
    assert not quiet["block_io_requests"]


def check_slowest():
    run("-n", 0, 1, success=False)
    run("-n", 17, 1, success=False)
    pid, out, _ = controlled(["-n", 2, "-d", 2], """
for delay in (0.03, 0.06, 0.01):
    time.sleep(delay)
""")
    active, quiet = map(json.loads, out.splitlines())
    calls = active["slowest_calls"]
    assert len(calls) == 2 and not quiet["slowest_calls"]
    assert all(c["tid"] == pid and "nanosleep" in c["name"] for c in calls)
    assert calls[0]["duration_ns"] >= calls[1]["duration_ns"] >= 29_000_000
    assert calls[0]["duration_ns"] >= 59_000_000 and not active["event_drops"]
    print("Slowest calls in ns", [c["duration_ns"] for c in calls])


def check_breakdown():
    _, out, _ = controlled(["-p", "-n", 2, "-I", "-d", 2], """
for _ in range(25):
    os.getpid()
    os.getppid()
    os.getuid()
    os.getgid()
    os.geteuid()
    os.getegid()
    try:
        os.close(-1)
    except OSError:
        pass
""")
    active, quiet = map(json.loads, out.splitlines())
    types = active["syscalls_by_id"]
    assert [t["id"] for t in types] == sorted({t["id"] for t in types})
    assert len(types) >= 7 and len(active["top_syscalls"]) == 5
    assert all(t in types for t in active["top_syscalls"])
    assert sum(t["count"] for t in types) == active["syscall_count"]
    assert sum(t["errors"] for t in types) == active["syscall_errors"]
    assert next(t for t in types if t["name"] == "close")["errors"] >= 25
    assert not quiet["syscalls_by_id"]
    print("Syscall types", len(types), "calls", active["syscall_count"],
          "errors", active["syscall_errors"])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        check_options(Path(tmp))
        check_logging(Path(tmp))
        check_migrations()
        check_events(Path(tmp))
        check_threads(Path(tmp))
        check_alert()
        check_multiple(Path(tmp))
        check_contention()
        check_faults()
        check_rss()
        check_stacks(Path(tmp))
        check_io()
        check_io_capacity(Path(tmp))
        check_disk(Path(tmp))
        check_slowest()
        check_breakdown()
