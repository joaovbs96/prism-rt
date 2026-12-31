#!/usr/bin/env python3
"""Tests tools/check_package_pictures.py: its rules with made-up pictures of the Cornell box, the
lines that fail a program, the usdview launchers that it changes, and its results with packages of
stand-ins that show a good picture, show nothing at exit code 0, have no graphics driver, or are missing.

usage: package_pictures_test.py
"""
import contextlib
import importlib.util
import io
import json
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import types
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import package_viewer  # noqa: E402

SCRIPT = ROOT / "tools" / "check_package_pictures.py"
spec = importlib.util.spec_from_file_location("check_package_pictures", SCRIPT)
pictures = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = pictures
spec.loader.exec_module(pictures)


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def box(x: float, y: float) -> tuple[float, float, float]:
    """The Cornell box: green wall on the left, red one on the right, lamp above, two blocks."""
    edge = min(x, 1 - x, y, 1 - y)
    if edge < 0.02:
        return 0.0, 0.0, 0.0
    if 0.42 < x < 0.58 and 0.13 < y < 0.17:
        return 1.0, 1.0, 1.0
    if edge == x and x < 0.2:
        return 0.08, 0.35 - 0.2 * y, 0.12
    if edge == 1 - x and x > 0.8:
        return 0.55 - 0.2 * y, 0.08, 0.08
    if 0.3 < x < 0.5 and 0.45 < y < 0.85 or 0.53 < x < 0.78 and 0.65 < y < 0.9:
        return 0.35, 0.33, 0.32
    return (0.6 - 0.3 * abs(y - 0.3),) * 3


def paint(colour, noise: float = 0.0, channels: int = 3, alpha: int = 255, side: int = 96) -> pictures.Picture:
    numbers, data = random.Random(7), bytearray()
    for y in range(side):
        for x in range(side):
            values = [v + noise * numbers.uniform(-1, 1) for v in colour((x + 0.5) / side, (y + 0.5) / side)]
            data += bytes([min(255, max(0, round(255 * v))) for v in values] + [alpha] * (channels - 3))
    return pictures.Picture(side, side, channels, bytes(data))


def png(picture: pictures.Picture, kind: int = 0) -> bytes:
    """The picture as a PNG file whose rows all use the filter `kind`."""
    n, stride, lines = picture.channels, picture.width * picture.channels, bytearray()
    for y in range(picture.height):
        row, above = (picture.data[max(0, k) * stride:(k + 1) * stride] if k >= 0 else bytes(stride) for k in (y, y - 1))
        lines.append(kind)
        for i, value in enumerate(row):
            a, c = (row[i - n], above[i - n]) if i >= n else (0, 0)
            b = above[i]
            pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
            guess = (0, a, b, (a + b) // 2, a if pa <= pb and pa <= pc else b if pb <= pc else c)[kind]
            lines.append((value - guess) & 255)
    chunks = ((b"IHDR", struct.pack(">IIBBBBB", picture.width, picture.height, 8, 2 if n == 3 else 6, 0, 0, 0)),
              (b"IDAT", zlib.compress(bytes(lines))), (b"IEND", b""))
    return b"\x89PNG\r\n\x1a\n" + b"".join(struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))
                                           for name, body in chunks)


def test_rules() -> None:
    reference = pictures.cells(paint(box))
    good = {
        "the same picture": paint(box),
        "the same picture with alpha": paint(box, channels=4),
        "another renderer's noise": paint(box, noise=0.12),
        "a darker picture": paint(lambda x, y: [0.6 * v for v in box(x, y)]),
        "another renderer's light": paint(lambda x, y: [0.15 + 0.8 * v ** 0.6 for v in box(x, y)]),
    }
    for name, picture in good.items():
        wrong, _ = pictures.judge(picture, reference)
        check(not wrong, f"{name} is good, not {wrong}")

    numbers = random.Random(3)
    bad = {
        "black": (paint(lambda x, y: (0, 0, 0)), "black"),
        "one colour": (paint(lambda x, y: (0.35, 0.35, 0.35)), "one colour, #595959"),
        "transparent": (paint(box, channels=4, alpha=0), "transparent"),
        "almost no contrast": (paint(lambda x, y: [0.4 + 0.08 * v for v in box(x, y)]), "almost no contrast"),
        "upside down": (paint(lambda x, y: box(x, 1 - y)), "upside down"),
        "mirrored": (paint(lambda x, y: box(1 - x, y)), "mirrored"),
        "red and blue exchanged": (paint(lambda x, y: box(x, y)[::-1]), "the right wall is not red"),
        "noise alone": (paint(lambda x, y: [numbers.random() for _ in range(3)]), "does not look like"),
        "another scene": (paint(lambda x, y: (x, y, 1 - x)), "does not look like"),
    }
    for name, (picture, reason) in bad.items():
        wrong, _ = pictures.judge(picture, reference)
        check(any(reason in line for line in wrong), f"{name} must say '{reason}', not {wrong}")

    bright = pictures.mean_colour(reference)
    for light, right in ((1.0, True), (0.98, True), (0.9, False), (0.75, False), (1.1, False)):
        wrong, _ = pictures.judge(paint(lambda x, y: [light * v for v in box(x, y)], noise=0.02), reference, bright)
        check(not wrong if right else len(wrong) == 1 and "its mean colour is" in wrong[0], f"{light} times the light is {'right' if right else 'wrong'}, not {wrong}")


def test_window() -> None:
    """The box is found in the picture of a window and judged there."""
    def window(content):
        def colour(x, y):  # the viewport is the square from (0.3, 0.2) to (0.9, 0.8)
            u, v = (x - 0.3) / 0.6, (y - 0.2) / 0.6
            if 0.08 < y < 0.11 and int(320 * x) % 3 == 0:  # letters whose edges have colours
                return 0.6, 0.3, 0.2
            return content(u, v) if 0 <= u < 1 and 0 <= v < 1 else (0.2, 0.2, 0.22)
        return paint(colour, side=320)

    reference = pictures.cells(paint(box))
    found = pictures.find_box(window(box), reference)
    check(found is not None and not pictures.judge(found, reference)[0], "the box in a window is found and right")
    covered = window(lambda x, y: box(x, y) if 0.05 < y < 0.92 or x > 0.6 else (0.1, 0.1, 0.1))
    found = pictures.find_box(covered, reference)
    check(found is not None and not pictures.judge(found, reference)[0], "the box is found under a window's buttons")
    check(pictures.find_box(window(lambda x, y: (0, 0, 0)), reference) is None, "a black viewport in a window has no box")
    check(pictures.find_box(window(lambda x, y: box(1 - x, y)), reference) is None, "a mirrored box in a window is not found")


def test_png(folder: Path) -> None:
    for channels in (3, 4):
        picture = paint(box, noise=0.1, channels=channels, alpha=200)
        for kind in range(5):
            (folder / "row.png").write_bytes(png(picture, kind))
            check(pictures.read_png(folder / "row.png") == picture, f"PNG with {channels} channels and row filter {kind}")


def test_lines() -> None:
    bad = """HgiGL minimum OpenGL requirements not met. Please ensure that OpenGL is initialized and supports version 4.5.
QOpenGLWidget: Failed to create context
qt.qpa.plugin: Could not find the Qt platform plugin "xcb" in ""
Traceback (most recent call last):
ERROR: Usdview encountered an error while rendering.
Warning: no GPU device available (no Vulkan loader); using the CPU device
Rendering on cpu device: cpu (Vulkan fallback: out of memory)
[shot] picture.png FAILED"""
    fine = """Rendering on cpu device: CPU (Embree, 28 threads)
[USDMesh] 4 MaterialX material(s) for 4 bound USD material(s): 2 compiled (2 folded), 2 template bindings, 0 failed
State file not found, a new one will be created.
[shot] picture.png saved"""
    for line in bad.splitlines():
        check(bool(pictures.BAD_LINES.search(line)), f"this line must fail a program: {line}")
    for line in fine.splitlines():
        check(not pictures.BAD_LINES.search(line), f"this line is fine: {line}")
    check(not pictures.device_problems("vulkan: Card", "vulkan"), "a Vulkan device is the one asked for")
    check(bool(pictures.device_problems("cpu (Vulkan fallback: no memory)", "vulkan")), "a fallback is not the graphics card")
    check(bool(pictures.device_problems("cpu (Vulkan fallback: no memory)", "cpu")), "a fallback is not a plain CPU render")


def test_launchers(folder: Path) -> None:
    """The check runs the package's launchers with its own file in the place of usdview."""
    for system, name in (("", "usdview.bat"), ("linux", "usdview.sh"), ("macos", "usdview.sh")):
        pictures.WINDOWS = not system
        work = folder / (system or "windows")
        work.mkdir()
        copy, _ = pictures.Check(ROOT / "tools/package" / system, None, work, {}, 1).usdview_launcher(work)
        lines, original = (p.read_text(encoding="utf-8").splitlines() for p in (copy, ROOT / "tools/package" / system / name))
        changed = [line for line, before in zip(lines, original) if line != before]
        check(len(lines) == len(original) and all("PICTURE_CHECK_" in line for line in changed), f"other lines of {name} changed")
        check(any("PICTURE_CHECK_SCRIPT" in line for line in changed), f"{name} starts the check's file")
        data = copy.read_bytes()
        check(data.count(b"\r") == (0 if system else data.count(b"\n")) and data.count(b"\r\n") == data.count(b"\r"),
              f"wrong line ends in the copy of {name}")
    pictures.WINDOWS = sys.platform == "win32"


def test_session(folder: Path) -> None:
    """The programs of a session get its display and not the user's; the server ends with the session."""
    if pictures.WINDOWS or pictures.MACOS:
        return
    server = folder / "xvfb-run"
    server.write_text(f'#!/bin/sh\nfor client; do :; done\nsleep 600 &\necho $! > "{folder}/left"\n'
                      f'DISPLAY=:77 "$client"\ntouch "{folder}/ended"\n', encoding="utf-8")
    server.chmod(0o755)
    path, os.environ["PATH"] = os.environ["PATH"], f"{folder}:{os.environ['PATH']}"
    with pictures.session("x11", folder, {"PATH": "/usr/bin:/bin", "WAYLAND_DISPLAY": "wayland-0"}) as (env, _):
        check(env.get("DISPLAY") == ":77" and "WAYLAND_DISPLAY" not in env, f"the X11 session has only an X11 display: {env}")
    check((folder / "ended").exists(), "the display server ends with the session")
    left = subprocess.run(["ps", "-o", "stat=", "-p", (folder / "left").read_text().strip()], capture_output=True, text=True).stdout
    check(not left.strip() or left.startswith("Z"), f"nothing that the server's wrapper started is left: {left}")
    os.environ["PATH"] = str(folder / "nothing")
    try:
        with pictures.session("wayland", folder, {}):
            check(False, "a session needs a display server")
    except pictures.NotRun as error:
        check("weston" in str(error), f"the missing display server is named: {error}")
    os.environ["PATH"] = path


# The viewer's stand-in, and the script with its name: Windows runs no script under the name of a program.
VIEWER = "viewer.bat" if sys.platform == "win32" else "viewer.sh"
START = """
import importlib.util, sys
from pathlib import Path
spec = importlib.util.spec_from_file_location("check_package_pictures", sys.argv.pop(1))
pictures = sys.modules[spec.name] = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pictures)
pictures.VIEWER = sys.argv.pop(1)
pictures.CLOSE_AFTER = 0.5
pictures.close_window = lambda pid, folder: Path(sys.argv[1], "close").touch()  # the stand-in has no window
sys.exit(pictures.main())
"""
NO_DRIVER = {"qt": "windows", "opengl": "1.1.0, GDI Generic", "opengl_es": False}
STAND_IN = """
import json, os, shutil, sys, time
from pathlib import Path
here, words = Path(__file__).parent, sys.argv[2:]
if sys.argv[1] == "prism_render":
    shutil.copy(here / "good.png", words[words.index("--output") + 1])
    print("Rendering on cpu device: CPU")
elif sys.argv[1] == "usdview":
    case, request = json.loads((here / "case.json").read_text()), json.loads(os.environ["PICTURE_CHECK_REQUEST"])
    out = Path(request["out"])
    (out / "facts.json").write_text(json.dumps({**case["facts"], "no_driver": request["no_driver"]}))
    if case["picture"]:
        shutil.copy(here / case["picture"], out / "picture.png")
        shutil.copy(here / case["picture"], out / "window.png")
    sys.stdout.buffer.write(case["line"].encode("utf-8"))
    sys.exit(case["code"])
else:
    steps = words[words.index("--steps") + 1].split(";")
    if (here / "viewer.png").is_file():
        shutil.copy(here / "viewer.png", next(s for s in steps if s.startswith("save:")).split(":", 1)[1])
    if (here / "shot.png").is_file():
        shutil.copy(here / "shot.png", words[words.index("--shot") + 1])
    log = here / "viewer.txt"
    Path(words[words.index("--log-dir") + 1], "viewer.log").write_text(log.read_text() if log.is_file() else "1.1 device: cpu\\n")
    if (here / "host.txt").is_file():  # its host ended for good: the window stays open until it is closed
        shutil.copy(here / "host.txt", Path(words[words.index("--log-dir") + 1], "host.log"))
        end = time.monotonic() + 30
        while not (here / "close").exists() and time.monotonic() < end:
            time.sleep(0.1)
        (here / "close").unlink(missing_ok=True)
        if (here / "ends.txt").is_file():
            print((here / "ends.txt").read_text())
            sys.exit(1)
"""


def stand_ins(package: Path) -> None:
    (package / pictures.SCENE).parent.mkdir(parents=True)
    (package / pictures.SCENE).write_text("#usda 1.0\n", encoding="ascii")
    (package / "stand_in.py").write_text(STAND_IN, encoding="utf-8")
    (package / "good.png").write_bytes(png(paint(box)))
    (package / "black.png").write_bytes(png(paint(lambda x, y: (0, 0, 0))))
    (package / "magenta.png").write_bytes(png(paint(lambda x, y: (1, 0, 1))))
    for name in ("prism_render", "usdview", "viewer"):
        if pictures.WINDOWS:
            usdview = ' "%PRISM_PKG%usdview.py"' if name == "usdview" else ""
            (package / f"{name}.bat").write_text(f'@"{sys.executable}" -I "%~dp0stand_in.py" {name}{usdview} %*\r\n', encoding="utf-8")
        else:
            usdview = ' "$PRISM_PKG/usd/bin/usdview"' if name == "usdview" else ""
            launcher = package / f"{name}.sh"
            here = '$(dirname "${BASH_SOURCE[0]}")'
            launcher.write_text(f'#!/bin/bash\nexec "{sys.executable}" -I "{here}/stand_in.py" {name}{usdview} "$@"\n', encoding="utf-8")
            launcher.chmod(0o755)


def test_usdview(folder: Path, package: Path) -> None:
    """A viewport that shows nothing fails, unless the session, the user's own setting or a virtual Mac is the reason."""
    says, own_qt = "usdview needs X11 or XWayland, and DISPLAY is not set", {"QT_QPA_PLATFORM": "wayland"}
    right = {"qt": "xcb", "opengl": "4.6", "opengl_es": False, "renderer": pictures.STORM, "refined": True, "device": ""}
    on_es = {**right, "qt": "wayland", "opengl": "OpenGL ES 3.2", "opengl_es": True}
    no_card = {**right, "qt": "cocoa", "opengl": "2.1, Apple Software Renderer"}
    cases = (  # facts, picture, last line, exit code, expected, the user's settings, result, part of its text
        (right, "good.png", "", 0, pictures.PICTURE, None, "passed", ""),
        (right, "black.png", "", 0, pictures.PICTURE, None, "failed", "the picture is black"),
        (on_es, "good.png", "", 0, pictures.PICTURE, None, "failed", "got OpenGL ES"),
        ({**right, "opengl": "none", "renderer": ""}, "", "", 0, pictures.PICTURE, None, "failed", "got no OpenGL context"),
        ({**right, "renderer": pictures.PRISM}, "good.png", "", 0, pictures.PICTURE, None, "failed", "the renderer is"),
        ({"qt": "xcb"}, "", "Segmentation fault", 139, pictures.PICTURE, None, "failed", "there is no picture"),
        (on_es, "black.png", says, 0, pictures.NO_X11, None, "no picture", "the picture is black: usdview needs X11"),
        (on_es, "black.png", "", 0, pictures.NO_X11, None, "failed", "does not say what this session lacks"),
        ({}, "", says, 1, pictures.NO_X11, None, "no picture", "the exit code is 1: usdview needs X11"),
        (on_es, "black.png", "", 0, pictures.PICTURE, own_qt, "no picture", "the user's own setting QT_QPA_PLATFORM=wayland"),
        (right, "good.png", "", 0, pictures.PICTURE, own_qt, "failed", "not the user's QT_QPA_PLATFORM"),
        ({"qt": "xcb"}, "", "OCIO names a file that does not exist", 3, pictures.PICTURE, {"OCIO": "a"}, "passed", ""),
        ({"qt": "xcb"}, "", "Segmentation fault. Built against OpenColorIO 2.6.0", 139, pictures.PICTURE, {"OCIO": "a"}, "failed", "139"),
        ({"qt": "xcb"}, "", "OCIO names a file that does not exist", 0, pictures.PICTURE, {"OCIO": "a"}, "failed", "there is no picture"),
    )
    cases += (
        (NO_DRIVER, "", "", 0, pictures.PICTURE, None, "not run", "no graphics driver"),
        (NO_DRIVER, "", "", 3, pictures.PICTURE, None, "failed", "the exit code is 3"),
        (NO_DRIVER, "", "Could not load the Qt platform plugin", 0, pictures.PICTURE, None, "failed", "Qt platform plugin"),
        (no_card, "black.png", "", 0, pictures.PICTURE, None, "no picture", "the picture is black: this Mac has no graphics card"),
        (no_card, "good.png", "", 0, pictures.PICTURE, None, "passed", ""),
        (no_card, "black.png", "", 3, pictures.PICTURE, None, "failed", "the exit code is 3"),
        (no_card, "black.png", "Could not load the Qt platform plugin", 0, pictures.PICTURE, None, "failed", "the picture is black"),
        ({**no_card, "renderer": pictures.PRISM}, "black.png", "", 0, pictures.PICTURE, None, "failed", "the renderer is"),
        ({**no_card, "refined": False}, "black.png", "", 0, pictures.PICTURE, None, "failed", "not refined in time"),
        (no_card, "magenta.png", "", 0, pictures.PICTURE, None, "failed", "one colour"),
        ({"qt": "cocoa", "opengl": no_card["opengl"]}, "", "", 0, pictures.PICTURE, None, "failed", "there is no picture"),
    )
    out = folder / "usdview"
    env = pictures.clean_environment(out, {})
    checker = pictures.Check(package, None, out, env, 60)
    checker.reference = pictures.cells(paint(box))
    for i, (facts, picture, line, code, expected, settings, result, text) in enumerate(cases):
        (package / "case.json").write_text(json.dumps({"facts": facts, "picture": picture, "line": line, "code": code}), encoding="utf-8")
        with contextlib.redirect_stdout(io.StringIO()):
            checker.case(f"case-{i}", lambda work: checker.usdview(work, env, expected, pictures.STORM, "cpu", None, settings), [])
        found = checker.results[-1]
        check(found["result"] == result and text in " ".join(found["details"]), f"usdview case {i} must be {result} '{text}', not {found}")

    # PrismRT's pictures must be as bright as its first one from the CPU; Storm's have their own light.
    (package / "dark.png").write_bytes(png(paint(lambda x, y: [0.75 * v for v in box(x, y)])))
    prism, studio = {**right, "renderer": pictures.PRISM, "device": "cpu"}, {"OCIO": "ocio://studio-config-latest"}
    for name, facts, picture, settings, result in (
            ("studio-first", prism, "dark.png", studio, "passed"), ("cpu", prism, "good.png", None, "passed"),
            ("studio-good", prism, "good.png", studio, "passed"), ("studio-dark", prism, "dark.png", studio, "failed"),
            ("storm-dark", right, "dark.png", None, "passed")):
        (package / "case.json").write_text(json.dumps({"facts": facts, "picture": picture, "line": "", "code": 0}), encoding="utf-8")
        with contextlib.redirect_stdout(io.StringIO()):
            checker.case(name, lambda work: checker.usdview(work, env, pictures.PICTURE, facts["renderer"], "cpu", None, settings), [])
        found = checker.results[-1]
        lines = [line for line in found["details"] if "its mean colour is" in line]
        check(found["result"] == result and len(lines) == (2 if result == "failed" else 0), f"{name} must be {result} for its brightness: {found}")
    ask = pictures.only_own_opengl
    for answer in (True, False):
        pictures.only_own_opengl = lambda answer=answer: answer
        (package / "case.json").write_text(json.dumps({"facts": right, "picture": "good.png", "line": "", "code": 0}), encoding="utf-8")
        with contextlib.redirect_stdout(io.StringIO()):
            checker.case(f"driver-{answer}", lambda work: checker.usdview(work, env, pictures.PICTURE, pictures.STORM, "cpu", None), [])
        check(checker.results[-1].get("no_driver") is answer, f"usdview must be told {answer}: {checker.results[-1]}")
    pictures.only_own_opengl = ask
    black = {"facts": {**prism, "opengl": no_card["opengl"]}, "picture": "black.png", "line": "", "code": 0}
    (package / "case.json").write_text(json.dumps(black), encoding="utf-8")
    with contextlib.redirect_stdout(io.StringIO()):
        checker.case("cpu-no-card", lambda work: checker.usdview(work, env, pictures.PICTURE, pictures.PRISM, "cpu", None), [])
    check(checker.results[-1]["result"] == "failed", f"PrismRT on the CPU needs no graphics card for its picture: {checker.results[-1]}")


def test_no_driver(folder: Path) -> None:
    """Without a graphics driver, usdview only starts and ends, as with --quitAfterStartup."""
    class Launcher:
        def LaunchProcess(self, arguments, app, controller):
            started.append(arguments.quitAfterStartup)

    class Anything:
        def __getattr__(self, name):
            return self

        def __call__(self, *_):
            return self

    class Context(Anything):
        create = makeCurrent = isValid = lambda *_: bool(version)
        isOpenGLES = lambda _: False
        glGetString = lambda _, name: version

    started, saved = [], (sys.argv[0], sys.path[0], dict(sys.modules))
    gui = types.SimpleNamespace(QOffscreenSurface=Anything, QOpenGLContext=Context,
                                QGuiApplication=types.SimpleNamespace(platformName=lambda: "windows"))
    program = folder / "usdview.py"
    program.write_text("import types\nfrom pxr import Usdviewq\n"
                       "Usdviewq.Launcher().LaunchProcess(types.SimpleNamespace(quitAfterStartup=False), None, None)\n", encoding="utf-8")
    sys.modules["pxr.Usdviewq.qt"] = types.SimpleNamespace(QtCore=types.SimpleNamespace(QTimer=Anything), QtGui=gui)
    sys.modules["pxr.Usdviewq"] = types.SimpleNamespace(Launcher=Launcher)
    sys.modules["pxr"] = types.SimpleNamespace(Usdviewq=sys.modules["pxr.Usdviewq"])
    launch, found = Launcher.LaunchProcess, []
    for version, no_driver in (("1.1.0, GDI Generic", True), ("4.6.0", True), ("", True), ("", False)):
        Launcher.LaunchProcess = launch
        pictures.inside_usdview({"program": str(program), "out": str(folder), "renderer": pictures.STORM, "limit": 1, "desktop": False,
                                 "no_driver": no_driver})
        found.append(json.loads((folder / "facts.json").read_text(encoding="utf-8"))["opengl"])
    sys.argv[0], sys.path[0] = saved[:2]
    for name in ("pxr", "pxr.Usdviewq", "pxr.Usdviewq.qt"):
        del sys.modules[name]
    check(started == [True, False, True, False], f"usdview quits after its start only without a driver: {started}")
    check("4.6.0" in found[1] and found[2:] == [pictures.NO_DRIVER, "none"], f"the facts name the OpenGL: {found}")

    # Windows' own formats alone mean that there is no driver; without an answer, the machine is not the reason.
    own, driver = 0x60, 0x20  # PFD_SUPPORT_OPENGL, with and without PFD_GENERIC_FORMAT
    real, pictures.pixel_formats = (pictures.WINDOWS, pictures.pixel_formats), lambda: formats
    for windows, formats, expected in ((True, [own, 0, own], True), (True, [own, driver], False), (True, [0x40], False), (True, [], False),
                                       (False, [own], False)):
        pictures.WINDOWS = windows
        says = pictures.only_own_opengl()
        check(says == expected, f"the formats {formats} (Windows: {windows}) mean {expected}, not {says}")
    pictures.WINDOWS, pictures.pixel_formats = real
    if pictures.WINDOWS:
        check(any(flags & own == own for flags in pictures.pixel_formats()), "Windows lists its own formats with OpenGL")


def test_close(folder: Path) -> None:
    """A window is asked to close, and no program is ended by force."""
    real, root, asked = (pictures.WINDOWS, pictures.subprocess), os.environ.get("SystemRoot"), []
    pictures.WINDOWS, os.environ["SystemRoot"] = True, root or "C:\\Windows"
    pictures.subprocess = types.SimpleNamespace(run=lambda command, **_: asked.append(command), DEVNULL=0, CREATE_NO_WINDOW=0,
                                                TimeoutExpired=subprocess.TimeoutExpired)
    pictures.close_window(42, folder)
    pictures.WINDOWS, pictures.subprocess = real
    if root is None:
        del os.environ["SystemRoot"]
    check(len(asked) == 1 and asked[0][0].endswith("taskkill.exe") and asked[0][1:] == ["/PID", "42", "/T"], f"the window is asked to close: {asked}")


def test_package(folder: Path, package: Path) -> None:
    def run(name: str, *options: str, viewer: tuple[str, ...] = ("--viewer", str(package))) -> tuple[int, str]:
        done = subprocess.run([sys.executable, "-I", "-c", START, str(SCRIPT), VIEWER, str(package), *viewer, "--out", str(folder / name),
                               "--session", "desktop", "--only", "*/prism_viewer-*", *options],
                              capture_output=True, text=True, encoding="ascii", errors="replace",
                              env={**os.environ, "DISPLAY": ":0", "PYTHONUTF8": "1"}, timeout=120)
        summary = folder / name / "summary.txt"
        return done.returncode, done.stdout + done.stderr + (summary.read_text(encoding="utf-8") if summary.is_file() else "")

    (package / "viewer.png").write_bytes(png(paint(box, noise=0.1)))
    code, text = run("no shot")
    check(code == 1 and "there is no shot.png" in text, f"a render without the window's own picture fails (exit {code}):\n{text}")
    shutil.copy(package / "black.png", package / "shot.png")
    code, text = run("black shot")
    check(code == 1 and "shot.png: the Cornell box is not in it" in text, f"a good render in a black window fails (exit {code}):\n{text}")
    shutil.copy(package / "good.png", package / "shot.png")
    code, text = run("good")
    check(code == 0 and "passed     desktop/prism_viewer-cpu" in text, f"a good picture passes (exit {code}):\n{text}")
    shutil.copy(package / "black.png", package / "viewer.png")
    code, text = run("black")
    check(code == 1 and "failed     desktop/prism_viewer-cpu" in text and "the picture is black" in text,
          f"a black window at exit code 0 fails (exit {code}):\n{text}")

    # No graphics driver: the programs must still start, and the viewer must say why it shows nothing.
    (package / "case.json").write_text(json.dumps({"facts": NO_DRIVER, "picture": "", "line": "", "code": 0}), encoding="utf-8")
    (package / "viewer.png").unlink()
    (package / "shot.png").unlink()
    (package / "viewer.txt").write_text("1.1 PrismRT Viewer cannot draw its window: no driver.\n", encoding="utf-8")
    both = "--only", "desktop/*r*m*"  # usdview-storm and prism_viewer-cpu
    code, text = run("no driver", *both)
    check(code == 2 and "3 checks: 1 passed, 0 failed, 2 not run" in text, f"no graphics driver is not a pass (exit {code}):\n{text}")
    code, text = run("no driver, allowed", *both, "--allow-not-run", "desktop/*")
    check(code == 0 and "2 not run" in text, f"a missing driver can be allowed by name (exit {code}):\n{text}")
    (package / "viewer.txt").write_text("1.1 viewer start\n", encoding="utf-8")
    code, text = run("silent viewer", *both, "--allow-not-run", "desktop/*")
    check(code == 1 and "failed     desktop/prism_viewer-cpu" in text, f"a viewer that shows and says nothing fails (exit {code}):\n{text}")

    # The host of the viewer ended for good, and the viewer's window is still open.
    over = "1.2 not restarting the producer: {}\n1.2 state failed\n"
    driver = ("1.1 producer err: OpenGL: no OpenGL 4.5 compatibility context: the driver has 1.1.0 | GDI Generic\n"
              + over.format("PrismRT's viewport needs an OpenGL 4.5 driver, also for CPU rendering. Install the graphics driver."))
    ends = "[shot] PrismRT's viewport needs an OpenGL 4.5 driver\n[step] failed: wait:converged\n[shot] shot.png FAILED\n"
    short = *both, "--allow-not-run", "desktop/*", "--limit", "10"
    for name, says, last, expected, why in (
            ("host without a driver", driver, "", 0, "not run    desktop/prism_viewer-cpu"),
            ("viewer that ends itself", driver, ends, 0, "not run    desktop/prism_viewer-cpu"),
            ("host that crashes", over.format("the producer stopped 3 times in a row: exit code 2"), "", 1,
             "the viewer's host ended for good: the producer stopped 3 times in a row: exit code 2")):
        (package / "host.txt").write_text(says, encoding="utf-8")
        (package / "ends.txt").write_text(last, encoding="utf-8") if last else (package / "ends.txt").unlink(missing_ok=True)
        code, text = run(name, *short)
        check(code == expected and why in text and "left running" not in text, f"{name}: exit {code}:\n{text}")
        check(bool(expected) == ("failed     desktop/prism_viewer-cpu" in text), f"{name}: only a missing driver is no failure:\n{text}")
    (package / "host.txt").unlink()
    (package / VIEWER).unlink()
    code, text = run("missing", *both, "--allow-not-run", "desktop/*")
    check(code == 1 and f"the viewer's package has no {VIEWER}" in text, f"a missing viewer fails (exit {code}):\n{text}")
    (package / "case.json").write_text(json.dumps({"facts": {}, "picture": "", "line": "Library not loaded: \u65e5", "code": 1}), encoding="utf-8")
    code, text = run("other letters", "--only", "desktop/usdview-storm")
    check(code == 1 and "Library not loaded: \u65e5" in text, f"letters outside the console's code page do no harm (exit {code}):\n{text}")
    code, text = run("nothing", "--only", "desktop/usdveiw-*")
    check(code == 2 and "names no check" in text, f"a pattern without a match is an error (exit {code}):\n{text}")
    code, text = run("no viewer", viewer=())
    check(code == 2 and "not run    desktop/prism_viewer-cpu" in text, f"without its package the viewer is not run (exit {code}):\n{text}")
    check(pictures.VIEWER == package_viewer.SYSTEM.start, f"the viewer's package starts with {package_viewer.SYSTEM.start}")


def test_packaging(package: Path) -> None:
    """The checks of the package scripts take a good picture and refuse one whose materials are missing."""
    if pictures.WINDOWS:  # its launcher is a shell script
        return
    import package_linux
    import package_macos
    good = (package / "good.png").read_bytes()
    for script in (package_linux, package_macos):
        script.check_render(package)
        for name, colour in (("one magenta", lambda x, y: (1, 0, 1)),
                             ("magenta surfaces", lambda x, y: (max(box(x, y)), 0, max(box(x, y))))):
            (package / "good.png").write_bytes(png(paint(colour)))
            try:
                script.check_render(package)
            except SystemExit as error:
                check("wrong picture" in str(error), f"{name}: the picture is the reason, not {error}")
            else:
                check(False, f"{script.__name__} refuses a package that renders {name}")
        (package / "good.png").write_bytes(good)


def main() -> int:
    test_rules()
    test_window()
    test_lines()
    with tempfile.TemporaryDirectory() as folder:
        test_png(Path(folder))
        test_launchers(Path(folder))
        test_session(Path(folder))
        package = Path(folder) / "R&D"
        stand_ins(package)
        test_usdview(Path(folder), package)
        test_no_driver(Path(folder))
        test_close(Path(folder))
        test_packaging(package)
        test_package(Path(folder), package)
    print("package pictures: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
