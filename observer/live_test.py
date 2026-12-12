"""Integration checks for a privileged Linux host with bpftrace and BTF."""

import json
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


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        check_options(Path(tmp))
