"""Small independent experiments. Run from the module root after building."""

import argparse
import json
import os
import subprocess as sp
import sys
import tempfile
from pathlib import Path

from live_test import controlled


def compare():
    """Compare exact counts on separate runs. Tracing changes timings."""
    repetitions = 1000
    code = f"for _ in range({repetitions}): os.getpid()"
    with tempfile.TemporaryDirectory() as tmp:
        events = Path(tmp) / "events.json"
        _, out, _ = controlled(["-e", events, "-d", 1], code)
        calls = [e for e in map(json.loads, events.read_text().splitlines())
                 if e["event"] == "syscall" and e["id"] == 39]
        row = json.loads(out)
        assert not row["event_drops"], row

        # Subtract interpreter startup measured under the same strace filter.
        def trace(loop):
            result = sp.run(["strace", "-qq", "-e", "trace=getpid",
                             sys.executable, "-c", "import os\n" + loop],
                            env=dict(os.environ, LC_ALL="C"), check=True,
                            capture_output=True, text=True, timeout=10)
            return sum(line.startswith("getpid(") for line in result.stderr.splitlines())

        startup = trace("pass")
        traced = trace(code) - startup
        print(json.dumps(dict(expected=repetitions, ebpf=len(calls),
                              strace=traced, strace_startup=startup,
                              drops=row["event_drops"])))
        assert len(calls) == repetitions == traced


if __name__ == "__main__":
    experiments = {"compare": compare}
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("experiment", choices=experiments)
    experiments[parser.parse_args().experiment]()
