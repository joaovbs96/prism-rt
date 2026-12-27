"""The stages the frame timeline records while a host moves its camera, on the CPU device.

usage: view_timeline.py <prism_hydra_view_timeline> <scene> <camera> <prism_compare_images> <scratch folder>
                        <none|replace>
"""
import bisect
import csv
import os
import pathlib
import subprocess
import sys

host, scene, camera, compare, scratch, denoise = sys.argv[1:7]
scratch = pathlib.Path(scratch)
scratch.mkdir(parents=True, exist_ok=True)
WIDTH, HEIGHT, SAMPLES, MOVE, REST, REPEATS, RATE = 160, 90, 16, 1, 1.5, 2, 60
failures = []


def check(condition, what):
    print(f"{'ok' if condition else 'FAILED'}: {what}")
    if not condition:
        failures.append(what)


def run(name, recorded):
    picture, path = scratch / f"{denoise}_{name}.exr", scratch / f"{denoise}_{name}.csv"
    for file in (picture, path):
        file.unlink(missing_ok=True)
    env = {k: v for k, v in os.environ.items() if k != "PRISM_FRAME_TIMELINE"}
    if recorded:
        env["PRISM_FRAME_TIMELINE"] = str(path)
    done = subprocess.run(
        [host, scene, camera, "--size", str(WIDTH), str(HEIGHT), "--spp", str(SAMPLES), "--move", str(MOVE), "--rest",
         str(REST), "--repeats", str(REPEATS), "--rate", str(RATE), "--warmup", "0.2", "--converge", "--output",
         str(picture), "--setting", "prism:device:type", "cpu", "--setting", "prism:sampling:adaptiveThreshold", "0.0",
         "--setting", "prism:denoise:enabled", "true" if denoise == "replace" else "false"],
        capture_output=True, text=True, timeout=300, env=env)
    check(done.returncode == 0, f"{name}: the host runs")
    if done.returncode:
        print(done.stdout + done.stderr)
        sys.exit(1)
    return picture, path, done.stdout.splitlines()[-1].split()


plain, missing, _ = run("off", False)
check(not missing.exists(), "without the variable no file is written")
picture, path, schedule = run("on", True)
same = subprocess.run([compare, str(plain), str(picture), "--exact"], capture_output=True, text=True)
check(same.returncode == 0, f"the recorder leaves the picture as it is {same.stdout.strip() if same.returncode else ''}")

rows = [{k: v if k == "event" else int(v) for k, v in row.items()}
        for row in csv.DictReader(line for line in path.read_text().splitlines() if line[:1] != "#")]
for row in rows:
    row["end"] = row["start"] + row["duration"]
rows.sort(key=lambda row: row["start"])


def of(event):
    return [row for row in rows if row["event"] == event]


def inside(row, spans):
    """The span of `spans` (which do not overlap) that holds the row."""
    index = bisect.bisect_right([span["start"] for span in spans], row["start"]) - 1
    return spans[index] if index >= 0 and row["end"] <= spans[index]["end"] else None


check(not of("lost"), "no record is lost")
start, inputs = int(schedule[1]), MOVE * RATE + 1
times = [start + int((MOVE + REST) * 1e9 * (i // inputs)) + int(i % inputs / RATE * 1e9) for i in range(REPEATS * inputs)]
check([r["value"] for r in of("input")] == list(range(1, REPEATS * inputs + 1)) and
      all(abs(r["start"] - t) < 1000 for r, t in zip(of("input"), times)), "every input is recorded when it is due")
draws, cameras = of("draw"), of("camera")
check(all(inside(r, draws) for r in of("execute") + cameras), "Execute and camera changes lie inside the host's draws")
check([r["view"] for r in cameras] == list(range(cameras[0]["view"], cameras[0]["view"] + len(cameras))) and
      len(cameras) > REPEATS * 5, f"each camera change has the next revision ({len(cameras)})")
check(all(r["value"] == WIDTH << 32 | HEIGHT for r in cameras), "camera changes carry the picture's size")

# A preview's own denoise belongs to the preview and has no sample count.
previews, passes, denoises = of("preview"), of("pass"), [r for r in of("denoise") if r["value"]]
owners = {r["picture"]: r for r in previews + passes + denoises}
check(len(owners) == len(previews) + len(passes) + len(denoises) and 0 not in owners, "each picture has its own number")
check(bool(denoises) == (denoise == "replace"), "denoises are recorded when the denoiser runs")
check(previews and all(0 < r["value"] >> 32 <= WIDTH for r in previews if r["value"]), "previews carry their size")
stages = [r for name in ("trace", "film", "readback") for r in of(name)]
check(len(of("trace")) == len(previews) + len(passes) and
      all(r["picture"] in owners and owners[r["picture"]]["start"] <= r["start"] and
          r["end"] <= owners[r["picture"]]["end"] and owners[r["picture"]]["view"] == r["view"] for r in stages),
      "the stages lie inside their picture")
published = {r["picture"] for r in of("publish")}
check(published <= owners.keys() and all(r["value"] > 0 for r in of("publish")), "publications have a picture and a size")

waits, uploads, served = of("wait"), of("upload"), of("served")
check(len(waits) == len(uploads) == len(served) > 0 and all(r["value"] == WIDTH * HEIGHT * 16 for r in uploads),
      "every map is recorded with its wait and its bytes")
shown = [r for r in served if r["picture"]]
order = [r["view"] for r in shown]
check(all(r["picture"] in owners and owners[r["picture"]]["view"] == r["view"] for r in shown) and order == sorted(order),
      "served pictures are known and never go back to an earlier view")
last = owners[shown[-1]["picture"]]
check(last["event"] == ("denoise" if denoise == "replace" else "pass") and last["value"] == SAMPLES and
      last["view"] == cameras[-1]["view"], "the last picture is the finished one of the last view")
check(len(of("shown")) == len(draws), "every draw is shown")
sys.exit(1 if failures else 0)
