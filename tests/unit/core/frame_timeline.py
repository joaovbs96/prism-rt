"""The frame timeline keeps every thread's records, in order, on Python's clock, and writes them at the exit.

usage: frame_timeline.py <prism_frame_timeline_test> <scratch folder>
"""
import collections
import csv
import os
import pathlib
import subprocess
import sys
import time

exe, scratch = sys.argv[1], pathlib.Path(sys.argv[2])
scratch.mkdir(parents=True, exist_ok=True)
failures = []


def check(condition, what):
    print(f"{'ok' if condition else 'FAILED'}: {what}")
    if not condition:
        failures.append(what)


def run(mode, path):
    env = {k: v for k, v in os.environ.items() if k != "PRISM_FRAME_TIMELINE"}
    if path:
        env["PRISM_FRAME_TIMELINE"] = str(path)
    before = time.perf_counter_ns()
    done = subprocess.run([exe, mode], capture_output=True, text=True, timeout=300, env=env)
    return done, before, time.perf_counter_ns()


def read(path):
    rows = list(csv.DictReader(line for line in path.read_text(encoding="utf-8").splitlines() if line[:1] != "#"))
    return [{k: v if k == "event" else int(v) for k, v in row.items()} for row in rows]


def file(name):
    path = scratch / f"{name} \u00e9.csv"
    path.unlink(missing_ok=True)
    return path


done, _, _ = run("off", None)
check(done.returncode == 0, f"without the variable nothing is recorded ({done.stdout.strip()})")

path = file("threads")
done, before, after = run("threads", path)
rows = read(path)
check(done.returncode == 0, "threads: exit status")
times = [int(line) for line in done.stdout.split()]
check(len(times) == 2 and before <= times[0] <= times[1] <= after, "the clock is Python's perf_counter_ns")
passes = collections.defaultdict(list)
for row in rows:
    if row["event"] == "pass":
        passes[row["view"]].append(row)
check(sorted(passes) == [1, 2, 3, 4, 5, 6], "each thread's records carry its view")
check(all([r["value"] for r in p] == list(range(20000)) for p in passes.values()), "every record, in order")
check(all(a["start"] + a["duration"] <= b["start"] for p in passes.values() for a, b in zip(p, p[1:])),
      "the times of a thread go forward")
check(all(before <= r["start"] <= after for p in passes.values() for r in p), "the times are the process's")
pictures = [{r["picture"] for r in p} for p in passes.values()]
check(all(len(p) == 1 for p in pictures) and sorted(p for s in pictures for p in s) == [1, 2, 3, 4, 5, 6],
      "each picture has its own number")
check(len({r["thread"] for p in passes.values() for r in p}) == 6, "threads that run together are told apart")
short = [r for r in rows if r["event"] == "input"]
check([r["value"] for r in short] == list(range(100)) and len({r["thread"] for r in rows}) < 12,
      "threads that ended hand their storage on")
cameras = [(r["picture"], r["view"], r["value"]) for r in rows if r["event"] == "camera"]
check(cameras == [(8, 80, 4096 << 32 | 2160), (7, 70, 0)], "labels nest")
check(not any(r["event"] == "tiles" for r in rows), "a cancelled stage is left out")
card = [r for r in rows if r["card"]]
check([(r["event"], r["start"], r["duration"], r["error"]) for r in card] == [("trace", 5000, 300, 2**32 - 1)],
      "a card stage keeps its time and its bounded error")

path = file("exit")
done, _, _ = run("exit", path)
rows = read(path)
inputs = [r["value"] for r in rows if r["event"] == "input"]
check(done.returncode == 7, "exit: the exit status is kept")
check(len(inputs) > 20000 and inputs == list(range(len(inputs))), "the records of a running thread reach the file")
check(sum(r["event"] == "shown" for r in rows) == 1, "the main thread's records reach the file")

path = file("overflow")
done, _, _ = run("overflow", path)
rows = [line.split(",") for line in path.read_text(encoding="utf-8").splitlines()]
kept = [int(r[3]) for r in rows if r[0] == "input"]
lost = sum(int(r[3]) for r in rows if r[0] == "lost")
check(done.returncode == 0 and lost > 0 and len(kept) + lost == 2200000 and kept == list(range(len(kept))),
      f"records over the memory limit are counted ({lost} of 2200000)")

done, _, _ = run("unwritable", scratch / "no such folder" / "file.csv")
check(done.returncode == 0 and done.stderr.count("cannot write") == 1, "an unwritable file is reported once")
sys.exit(1 if failures else 0)
