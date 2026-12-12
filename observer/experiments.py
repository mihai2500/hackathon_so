"""Small independent experiments. Run from the module root after building."""

import argparse
import json
import os
import statistics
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


def overhead():
    """Alternate the order of paired runs and time only the target loop."""
    samples = []
    calls = 100_000
    with tempfile.TemporaryDirectory() as tmp:
        result = Path(tmp) / "elapsed"
        code = f"""
for _ in range(500): os.getpid()
start = time.perf_counter_ns()
for _ in range({calls}): os.getpid()
elapsed = time.perf_counter_ns() - start
with open({str(result)!r}, "x") as f: f.write(str(elapsed))
"""
        for pair in range(6):
            times = {}
            for traced in (pair % 2, 1 - pair % 2):
                if traced:
                    _, out, _ = controlled(["-d", 1], code)
                    row = json.loads(out)
                    assert row["syscall_count"] >= calls + 500, row
                else:
                    sp.run([sys.executable, "-c", "import os,time\n" + code],
                           check=True, timeout=10)
                times[traced] = int(result.read_text()) / 1e6
                result.unlink()
            samples.append([times[0], times[1]])
    changes = [100 * (on / off - 1) for off, on in samples]
    print(json.dumps(dict(calls=calls, pairs_ms=samples,
                          median_change_percent=statistics.median(changes))))


def backpressure():
    """Compare two independent 200-message bursts over UNIX datagrams."""
    for pause in (0, 0.001):
        with tempfile.TemporaryDirectory() as tmp:
            events = Path(tmp) / "events.json"
            delivery = Path(tmp) / "delivery.json"
            code = f"""
import socket, struct, json
tx, rx = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
tx.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
child = os.fork()
if not child:
    tx.close()
    samples = []
    for seq in range(200):
        packet = rx.recv(128)
        received = time.monotonic_ns()
        index, sent = struct.unpack("!QQ112x", packet)
        if index != seq: raise RuntimeError("packet out of order")
        samples.append(received - sent)
        if {pause}: time.sleep({pause})
    with open({str(delivery)!r}, "x") as f: json.dump(samples, f)
    os._exit(0)
rx.close()
for seq in range(200):
    packet = struct.pack("!QQ112x", seq, time.monotonic_ns())
    if tx.send(packet) != 128: raise RuntimeError("short send")
if os.waitpid(child, 0)[1]: raise RuntimeError("receiver failed")
"""
            _, out, _ = controlled(["-e", events, "-d", 1], code)
            row = json.loads(out)
            assert not row["event_drops"], row
            # x86-64 send on a connected datagram socket uses sendto.
            sends = [e["duration_ns"] for e in map(json.loads, events.read_text().splitlines())
                     if e["event"] == "syscall" and e["id"] == 44]
            latencies = json.loads(delivery.read_text())
            assert len(sends) == len(latencies) == 200 and min(latencies) >= 0
            # One send per ordered sequence number. Compare delivery times
            # for individual messages grouped by the matching kernel duration.
            groups = {}
            for duration, latency in zip(sends, latencies):
                key = "slow" if duration >= 1_000_000 else "fast"
                groups.setdefault(key, []).append(latency)
            medians = {k: statistics.median(v) / 1e6 for k, v in groups.items()}
            print(json.dumps(dict(pause_ms=pause * 1000, sends=len(sends),
                                  median_delivery_ms=statistics.median(latencies) / 1e6,
                                  delivery_by_send_ms=medians,
                                  send_total_ms=sum(sends) / 1e6,
                                  sends_over_1ms=sum(t >= 1_000_000 for t in sends))))


if __name__ == "__main__":
    experiments = {"compare": compare, "overhead": overhead, "burst": backpressure}
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("experiment", choices=experiments)
    experiments[parser.parse_args().experiment]()
