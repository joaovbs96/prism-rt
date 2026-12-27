"""Previews that stay on the graphics card while an OpenGL host moves its camera (Vulkan; Windows and Linux,
where the host opens an X11 window).

usage: card_presentation.py <prism_hydra_view_timeline> <scene> <camera> <prism_compare_images> <scratch folder>
                            <copies|fault_colour|fault_depth|fault_stale|fault_late|memory|switch|preparing|lost|
                             selection>
"""
import os
import pathlib
import re
import subprocess
import sys

if sys.platform == "linux" and not os.environ.get("DISPLAY"):
    print("skipped: no X11 display")
    sys.exit(77)
host, scene, camera, compare, scratch, case = sys.argv[1:7]
scratch = pathlib.Path(scratch) / case
scratch.mkdir(parents=True, exist_ok=True)
SETTING = "prism:hydra:gpuPresentation"
WARNING = "previews go through host memory"
COPY = re.compile(r"card preview \d+x\d+: largest difference (\S+) \((\d+) above\) colour, (\S+) \((\d+) above\) depth")
failures = []


def check(condition, what):
    print(f"{'ok' if condition else 'FAILED'}: {what}")
    if not condition:
        failures.append(what)


class Run:
    """One movement of the camera, a rest until the picture is finished, and what the host said."""

    def __init__(self, name, *options, on=True, device="vulkan", **variables):
        self.picture = scratch / f"{name}.exr"
        self.picture.unlink(missing_ok=True)
        env = {**os.environ, "PRISM_HYDRA_NATIVE_TASKS": "1", "PRISM_TEST_PRESENTATION": "1", **variables}
        done = subprocess.run(
            [host, scene, camera, "--present", "--size", "640", "360", "--spp", "16", "--move", "2", "--rest", "1.5",
             "--repeats", "1", "--warmup", "0.5", "--converge", "--idle", "30", "--output", str(self.picture),
             "--setting", "prism:device:type", device, "--setting", "prism:sampling:adaptiveThreshold", "0.0",
             "--setting", "prism:denoise:enabled", "false", "--setting", SETTING, "true" if on else "false", *options],
            capture_output=True, text=True, timeout=400, env=env)
        self.log = (done.stdout + done.stderr).replace("\r\n", "\n")
        check(done.returncode == 0, f"{name}: the host ends as usual ({done.returncode})")
        if done.returncode:
            print(self.log)
            sys.exit(1)
        lines = done.stdout.splitlines()
        self.device = next(line[7:] for line in lines if line.startswith("device "))
        words = next(line for line in lines if line.startswith("presentation ")).split(" ", 4)
        self.path, self.previews, self.copies, self.reason = words[1], int(words[2]), int(words[3]), words[4]
        idle = next(line for line in lines if line.startswith("idle "))
        check(idle.endswith(", 0 objects"), f"{name}: draws of the finished picture make no Hgi objects ({idle})")
        # The stages of the movement, each with the differences of its copies.
        self.stages = [("start", [])]
        for line in done.stderr.splitlines():
            if line.startswith("input "):
                self.stages.append((line.split(": ", 1)[1], []))
            elif match := COPY.search(line):
                # -1: the card did not give the picture to compare with.
                if float(match[1]) >= 0 and float(match[3]) >= 0:
                    self.stages[-1][1].append((float(match[1]), int(match[2]), float(match[3]), int(match[4])))
        compared = [copy for _, copies in self.stages for copy in copies]
        wrong = [copy for copy in compared if copy[1] or copy[3]]
        self.compared = len(compared)
        check(not wrong, f"{name}: {len(wrong)} of {len(compared)} compared pictures differ {wrong[:3]}")
        print(f"{name}: {self.device}, last preview by the {self.path}, {self.previews} previews and {self.copies} "
              f"copies on the card, reason '{self.reason}'")

    def copies_in(self, start):
        """How many pictures were compared from the change that begins so on."""
        return [len(copies) for name, copies in self.stages if name.startswith(start)]

    def warned(self, times, text=""):
        lines = [line for line in self.log.splitlines() if WARNING in line]
        check(len(lines) == times and all(text in line for line in lines), f"{times} warnings with '{text}': {lines}")

    def same(self, other, what):
        done = subprocess.run([compare, str(other.picture), str(self.picture), "--exact"], capture_output=True, text=True)
        check(done.returncode == 0, f"{what} {done.stdout.strip() if done.returncode else ''}")


off = Run("off", on=False, device="cpu" if case == "lost" else "vulkan")
check(off.previews == off.copies == off.compared == 0 and off.path == "host", "switched off, no preview stays on the card")

if case == "copies":
    run = Run("on")
    check(run.compared >= 10 and run.copies >= run.compared, "pictures are copied on the card and compared")
    check(run.path == "gpu" and not run.reason, "the last preview stayed on the card")
    run.warned(0)
elif case.startswith("fault_"):
    fault = case[len("fault_"):]
    run = Run("on", PRISM_TEST_GPU_PRESENTATION_FAULT=fault)
    check(run.path == "host" and run.copies < 10, "the previews go through host memory once a copy was wrong")
    check((run.copies > 0) == (fault == "stale"), "the first wrong copy is found")
    run.warned(1, {"colour": "colour", "late": "late"}.get(fault, "depth"))
elif case == "memory":
    run = Run("on", PRISM_GPU_FREE_MEMORY_MIB="512")
    check(run.copies == 0 and run.reason == "too little device memory is free", "a full card keeps no preview")
    run.warned(0)
elif case == "switch":
    run = Run("on", "--during", "40", SETTING, "false", "--during", "80", SETTING, "true")
    before, without, again = run.copies_in("start"), run.copies_in(f"{SETTING} false"), run.copies_in(f"{SETTING} true")
    check(before[0] > 0 and again[0] > 0, f"copies before {before} and after {again}")
    # The picture of the moment of the change may still be copied.
    check(without[0] <= 1, f"no copies while the setting is off {without}")
    run.warned(0)
elif case == "preparing":
    # The kernel is built already: the delay stands for it. The CPU shows the scene meanwhile.
    run = Run("on", "--early", "--move", "8", PRISM_TEST_GPU_PREPARATION_DELAY_MS="4000",
              PRISM_GPU_PREPARATION_PREVIEW="1",
              PRISM_GPU_PREPARATION_PREVIEW_DELAY_MS="100")
    devices = [name for name, _ in run.stages if name.startswith("device ")]
    check(len(devices) > 1 and devices[0].startswith("device cpu") and "vulkan" in devices[-1],
          f"the device changes during the movement {devices}")
    check(run.compared > 0 and run.path == "gpu", "the previews stay on the card once the card renders")
    run.warned(0)
elif case == "selection":
    run = Run("on", "--select", "/World/Geometry/Object_6")
    pixels = re.search(r"^highlight (\d+) pixels, (\d+) wrong$", run.log, re.MULTILINE)
    check(pixels and int(pixels[1]) > 100 and pixels[2] == "0",
          f"the highlight is where clicks select the prim, the outline around it ({pixels and pixels[0]})")
    run.warned(0)
elif case == "lost":
    run = Run("on", device="auto", PRISM_GPU_SIMULATE_DEVICE_LOST="60")
    check(run.compared > 0 and "GPU device lost" in run.device, "the device is lost after some copies")
    check(run.path == "host", "the last previews go through host memory")
run.same(off, "the finished picture is the one of the previews through host memory")
sys.exit(1 if failures else 0)
