#!/usr/bin/env python3
"""Checks that the programs of an unpacked PrismRT package, and PrismRT Viewer from its own, show the right picture.

    python tools/check_package_pictures.py <package folder> --viewer <the viewer's folder> [--gpu] [--out <new folder>]

Every program starts through its package's own launcher in a clean environment, opens the bundled
Cornell box through its camera, waits until the picture is refined, and ends as its window's close
button ends it. The picture that it shows must not be empty and must look like the one that
prism_render writes, usdview's pictures with PrismRT must all be equally bright, the renderer and the
device must be the ones asked for, and the output must not have a line of BAD_LINES. An exit code of 0 is not enough: a viewport can stay black without an error.

- usdview: its viewport's framebuffer, read inside the program by this file. The launcher runs this
  file, which then runs usdview: OpenUSD has no switch for a script, and testusdview is not in the
  package. Everything else in the launcher stays.
- PrismRT Viewer (--viewer names its unpacked package, on macOS the folder with the app): its own --shot. On
  Windows that is the window. Elsewhere it is the frame before it goes to the window: look at the window by
  eye, except in a KWin session, whose desktop is saved too.
- On Linux every program runs in each kind of desktop session (SESSIONS), on a display server of its
  own. `--session desktop` uses the desktop that is there.

The folder of --out gets the pictures, the output of every program, summary.txt and summary.json. Exit
code: 0 when none failed, 1 when one failed, 2 when one could not run and --allow-not-run does not name
it. A result "no picture" is not a pass: usdview shows nothing there for a reason outside the package,
which the summary names, such as the user's own QT_QPA_PLATFORM. Needs only Python's standard library. A
program that does not end is left running and named: ending one by force while it draws can stop the
graphics driver.
"""
from __future__ import annotations

import argparse
import contextlib
import fnmatch
import json
import os
import re
import runpy
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path
from typing import NamedTuple

WINDOWS, MACOS = sys.platform == "win32", sys.platform == "darwin"
SCENE, CAMERA = "bin/assets/scenes/CornellBox/CornellBox.usda", "/World/Camera"
# What people start in the viewer's package (tools/package_viewer.py).
VIEWER = ("PrismRT Viewer.exe" if WINDOWS else
          "PrismRT Viewer.app/Contents/MacOS/prismrt-viewer" if MACOS else "prism_viewer.sh")
SIZE, SAMPLES = 512, 64
STORM, PRISM = "HdStormRendererPlugin", "HdPrismRendererPlugin"

# ---- What a session must give ----

PICTURE = "picture"
# usdview needs X11 (docs/site/get-started/install.md): without it, its output must say so. The viewer does not.
NO_X11 = re.compile(r"XWayland|X11|could not connect to display", re.IGNORECASE)
EXPECTED = {"desktop": PICTURE, "x11": PICTURE, "wayland-xwayland": PICTURE, "wayland": NO_X11}
# The display servers of a session, the first installed one is used, and the variables its programs do not get.
SESSIONS = {
    "x11": (("xvfb", "kwin-xwayland"), ("WAYLAND_DISPLAY",)),
    "wayland-xwayland": (("weston-xwayland", "kwin-xwayland"), ()),
    "wayland": (("weston", "kwin"), ("DISPLAY", "XAUTHORITY")),
}
WESTON = ("weston", "--backend=headless", "--renderer=gl", "--width=1280", "--height=1024", "--idle-time=0",
          "--socket={socket}", "--config={config}")
KWIN = ("dbus-run-session", "--", "kwin_wayland", "--virtual", "--width", "1280", "--height", "1024", "--no-lockscreen",
        "--no-global-shortcuts", "--socket", "{socket}", "--exit-with-session", "{client}")
SERVERS = {
    "xvfb": ("xvfb-run", "-a", "-s", "-screen 0 1280x1024x24", "{client}"),
    "weston": WESTON,
    "weston-xwayland": (*WESTON, "--xwayland"),
    "kwin": KWIN,
    "kwin-xwayland": (*KWIN[:3], "--xwayland", *KWIN[3:]),
}

# usdview with settings that a user can have: the sessions that run it and its variables. A folder of the
# check stands for {folder}. OCIO must give a right picture, or the program ends and names it. The user's Qt
# platform must reach Qt, even one that leaves the viewport black.
OCIO = re.compile(r"\bOCIO\b")
OTHER_OCIO = """ocio_profile_version: 1
roles: {default: plain, scene_linear: plain}
displays:
  Screen: [!<View> {name: Encoded, colorspace: encoded}]
colorspaces:
  - !<ColorSpace> {name: plain, bitdepth: 32f}
  - !<ColorSpace> {name: encoded, bitdepth: 32f, from_reference: !<ExponentTransform> {value: [0.4545, 0.4545, 0.4545, 1]}}
"""
USER_SETTINGS = {
    "ocio-studio": (("desktop", "x11"), {"OCIO": "ocio://studio-config-latest"}),
    "ocio-other": (("desktop", "x11"), {"OCIO": "{folder}/other.ocio"}),  # none of our colour spaces and views
    "ocio-missing": (("desktop", "x11"), {"OCIO": "{folder}/missing.ocio"}),
    "qt-platform": (("wayland-xwayland",), {"QT_QPA_PLATFORM": "wayland"}),
}

# ---- Output that is a failure at any exit code ----

BAD_LINES = re.compile("|".join((
    r"OpenGL requirements not met",
    r"\bOpenGL ES\b",
    r"\b(no|invalid|not a) (valid |current |active )?(GL |OpenGL )?context\b",
    r"failed to (create|make current)\b.*\bcontext",
    r"could not (find|load) the Qt platform plugin",
    r"(renderer|render delegate|plug-?in)\b.{0,80}\bnot (be )?(found|loaded)",
    r"(could not|cannot|unable to|failed to) (find|load) (the |a )?(renderer|render delegate|plug-?in)",
    r"\bfallback:|falling back to the CPU|using the CPU device|GPU device not available",
    r"rendering it with the CPU device|cannot render the scene on the GPU",
    r"encountered an error while rendering|Prism presentation (program|shader):|skipping render pass",
    r"nothing to write to|was not rendered; skipped",
    r"failed to load (dome environment|light texture)|could not resolve light texture|magenta error material",
    r"\b(Coding|Runtime) Error\b",
    r"error while loading shared libraries|Library not loaded",
    r"Traceback \(most recent call last\)",
    r"\[shot\].* FAILED|\[step\] failed",
)), re.IGNORECASE)
# Windows' own OpenGL 1.1, all that there is when no graphics driver is installed: the programs must start and end
# there, and the viewer must say what is missing.
NO_DRIVER = "GDI Generic"
NO_CARD = "Apple Software Renderer"  # a virtual Mac: OpenUSD's own renderer draws nothing there, PrismRT on the CPU does
BLACK = "the picture is black"
NO_OPENGL = re.compile(r"cannot draw its window|\bOpenGL: no |needs an OpenGL \S+ driver")
HOST_OVER = re.compile(r"not restarting the producer: (.*)")  # the viewer's host ended for good: no picture follows
RUN_OVER = re.compile(r"\[shot\].* FAILED|\[step\] failed")  # how the viewer ends its steps then
CLOSE_AFTER = 10  # seconds in which the viewer can end by itself then

# ---- Pictures ----

CELLS = 32
LEAST_LIKENESS = 0.5  # 1 is the same picture; noise and one colour give about 0, and Storm's own lighting 0.7
MOST_APART = 0.05  # of the mean of a channel; noise, another device and the size in a window give less than 0.01
TURNS = {
    "upside down": lambda x, y: (x, CELLS - 1 - y),
    "mirrored": lambda x, y: (CELLS - 1 - x, y),
    "turned by 180 degrees": lambda x, y: (CELLS - 1 - x, CELLS - 1 - y),
}


class Picture(NamedTuple):
    width: int
    height: int
    channels: int  # 3, or 4 with alpha
    data: bytes    # 8 bits, rows from the top


def read_png(path: Path) -> Picture:
    """An 8-bit RGB or RGBA PNG file that is not interlaced, as all programs here write them."""
    raw = path.read_bytes()
    if raw[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path.name} is not a PNG file")
    at, packed, head = 8, b"", None
    while at < len(raw):
        length, kind = struct.unpack(">I4s", raw[at:at + 8])
        body = raw[at + 8:at + 8 + length]
        at += length + 12
        if kind == b"IHDR":
            head = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            packed += body
    width, height, depth, colour, _, _, interlaced = head
    if depth != 8 or colour not in (2, 6) or interlaced:
        raise ValueError(f"{path.name}: a PNG file of {depth} bits, colour type {colour} is not supported")
    n = 3 if colour == 2 else 4
    stride, lines, out, above = width * n, zlib.decompress(packed), bytearray(), bytes(width * n)
    for y in range(height):
        start = y * (stride + 1)
        kind, row = lines[start], bytearray(lines[start + 1:start + 1 + stride])
        if kind == 1:
            for i in range(n, stride):
                row[i] = (row[i] + row[i - n]) & 255
        elif kind == 2:
            row = bytearray((a + b) & 255 for a, b in zip(row, above))
        elif kind == 3:
            for i in range(stride):
                row[i] = (row[i] + ((row[i - n] if i >= n else 0) + above[i]) // 2) & 255
        elif kind == 4:
            for i in range(stride):
                a, b, c = (row[i - n], above[i], above[i - n]) if i >= n else (0, above[i], 0)
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += row
        above = row
    return Picture(width, height, n, bytes(out))


def cells(picture: Picture) -> list[tuple[float, float, float]]:
    """The picture as CELLS x CELLS mean colours, 0 to 1, which takes out the noise."""
    w, h, n, data = picture
    found = []
    for cy in range(CELLS):
        y0, y1 = cy * h // CELLS, max((cy + 1) * h // CELLS, cy * h // CELLS + 1)
        for cx in range(CELLS):
            x0, x1 = cx * w // CELLS, max((cx + 1) * w // CELLS, cx * w // CELLS + 1)
            sums = [sum(sum(data[(y * w + x0) * n + c:(y * w + x1) * n:n]) for y in range(y0, y1)) for c in range(3)]
            found.append(tuple(s / (255.0 * (x1 - x0) * (y1 - y0)) for s in sums))
    return found


def outlines(small: list) -> list[float]:
    """How much the colour changes to the next cells, at most 0.2: the shapes, whatever lights them."""
    found = []
    for y in range(CELLS):
        for x in range(CELLS):
            here, right, below = small[y * CELLS + x], small[y * CELLS + min(x + 1, CELLS - 1)], small[min(y + 1, CELLS - 1) * CELLS + x]
            found.append(min(0.2, sum(max(abs(a - b) for a, b in zip(here, other)) for other in (right, below))))
    return found


def likeness(a: list, b: list, turn=lambda x, y: (x, y)) -> float:
    """The correlation of the outlines of two pictures; `turn` moves the cells of b."""
    p, q = outlines(a), outlines([b[ty * CELLS + tx] for y in range(CELLS) for x in range(CELLS) for tx, ty in [turn(x, y)]])
    mp, mq = sum(p) / len(p), sum(q) / len(q)
    square = sum((x - mp) ** 2 for x in p) * sum((y - mq) ** 2 for y in q)
    return sum((x - mp) * (y - mq) for x, y in zip(p, q)) / square ** 0.5 if square > 0 else 0.0


def empty(picture: Picture, small: list) -> str:
    """Why the picture shows nothing, or an empty text."""
    if picture.channels == 4 and not any(picture.data[3::4]):
        return "the picture is fully transparent"
    if max(max(v) for v in small) < 0.04:
        return BLACK
    if max(max(v[c] for v in small) - min(v[c] for v in small) for c in range(3)) < 0.04:
        return "the picture has one colour, " + "#%02x%02x%02x" % tuple(round(255 * x) for x in small[0])
    light = [sum(v) / 3 for v in small]
    mean = sum(light) / len(light)
    if (sum((x - mean) ** 2 for x in light) / len(light)) ** 0.5 < 0.04:
        return "the picture has almost no contrast"
    return ""


def layout(small: list) -> list[str]:
    """What is wrong with the Cornell box itself: its green wall is on the left, the red one on the right, the lamp above."""
    def mean(x0, x1, y0, y1):
        part = [small[y * CELLS + x] for y in range(int(y0 * CELLS), int(y1 * CELLS)) for x in range(int(x0 * CELLS), int(x1 * CELLS))]
        return [sum(v[c] for v in part) / len(part) for c in range(3)]

    wrong = []
    (r, g, b), (r2, g2, b2) = mean(0.03, 0.15, 0.3, 0.7), mean(0.85, 0.97, 0.3, 0.7)
    if not g > 1.12 * max(r, b):
        wrong.append(f"the left wall is not green ({r:.2f} {g:.2f} {b:.2f})")
    if not r2 > 1.12 * max(g2, b2):
        wrong.append(f"the right wall is not red ({r2:.2f} {g2:.2f} {b2:.2f})")
    lamp, ceiling = sum(mean(0.44, 0.57, 0.125, 0.18)), sum(mean(0.25, 0.35, 0.125, 0.18))
    if not lamp > 1.12 * ceiling:
        wrong.append(f"there is no lamp at the ceiling ({lamp / 3:.2f}, beside it {ceiling / 3:.2f})")
    return wrong


def mean_colour(small: list) -> list[float]:
    """The mean colour of a picture's cells, 0 to 255."""
    return [255 * sum(v[c] for v in small) / len(small) for c in range(3)]


def judge(picture: Picture, reference: list | None, bright: list | None = None) -> tuple[list[str], float]:
    """What is wrong with a picture of the Cornell box, and its likeness to the reference (cells of a picture).
    `bright` is the mean colour that the picture must have: the outlines alone say little about its brightness."""
    small = cells(picture)
    if nothing := empty(picture, small):
        return [nothing], 0.0
    wrong = layout(small)
    if bright and any(abs(a - b) > MOST_APART * b for a, b in zip(mean_colour(small), bright)):
        found, wanted = (" ".join(f"{v:.0f}" for v in colour) for colour in (mean_colour(small), bright))
        wrong.append(f"its mean colour is {found}, and {wanted} in usdview's picture from the CPU (at most {MOST_APART:.0%} apart)")
    if reference is None:
        return wrong, 1.0
    same = likeness(small, reference)
    turned = {name: likeness(small, reference, turn) for name, turn in TURNS.items()}
    best = max(turned, key=turned.get)
    if turned[best] >= same:
        wrong.append(f"the picture is {best}")
    if same < LEAST_LIKENESS:
        wrong.append(f"the picture does not look like the one of prism_render ({same:.2f}, at least {LEAST_LIKENESS})")
    return wrong, same


def find_box(window: Picture, reference: list) -> Picture | None:
    """The square of a window or desktop picture that has the Cornell box, found by its green and red walls."""
    step = max(1, min(window.width, window.height) // 500)
    w, h, n = window.width // step, window.height // step, window.channels
    data = bytearray(w * h * n)
    for c in range(n):
        data[c::n] = b"".join(window.data[y * step * window.width * n + c:(y * step + 1) * window.width * n:n * step][:w] for y in range(h))

    def wall(main: int) -> list[list[int]]:
        """The columns of this colour in each row."""
        others = [c for c in range(3) if c != main]
        rows = (data[y * w * n:(y + 1) * w * n] for y in range(h))
        return [[x for x in range(w) if row[x * n + main] > 40 and row[x * n + main] > 1.25 * max(row[x * n + c] for c in others)] for row in rows]

    walls, columns = (wall(1), wall(0)), []
    for rows in walls:
        counts = [0] * w
        for x in (x for row in rows for x in row):
            counts[x] += 1
        if max(counts) < 0.1 * h:  # text and icons
            return None
        columns.append([x for x, count in enumerate(counts) if count > 0.25 * max(counts)])
    first, last = columns[0][0], columns[1][-1]
    # The walls' outer edges are at 0.025 and 0.975 of the picture.
    side = min(w, h, round((last - first) / 0.95))
    if side < CELLS:
        return None
    left = min(max(0, round((first + last - side) / 2)), w - side)
    # A wall has nearly the whole height at its outer edge. The colours in the edges of letters are not a row of it.
    strips = range(first, first + side // 20 + 1), range(last - side // 20, last + 1)
    tall = [y for rows, strip in zip(walls, strips) for y, row in enumerate(rows) if sum(x in strip for x in row) > 0.6 * len(strip)]
    if not tall:
        return None
    # Buttons can cover the top and bottom of the walls: the best of the heights near their middle.
    middle, found = (min(tall) + max(tall) - side) // 2, {}
    for shift in range(-8, 9):
        top = min(max(0, middle + round(shift * side / 100)), h - side)
        if top not in found:
            box = Picture(side, side, n, b"".join(data[(y * w + left) * n:(y * w + left + side) * n] for y in range(top, top + side)))
            found[top] = likeness(cells(box), reference), box
    return max(found.values(), key=lambda pair: pair[0])[1]


# ---- Inside usdview ----

def inside_usdview(request: dict) -> None:
    """Runs the package's usdview; a timer takes the viewport's picture once it is refined and closes the window."""
    program, out = request["program"], Path(request["out"])
    sys.argv[0], sys.path[0] = program, os.path.dirname(program)
    from pxr import Usdviewq
    from pxr.Usdviewq.qt import QtCore, QtGui

    facts = {}

    def keep(**more):
        facts.update(more)
        (out / "facts.json").write_text(json.dumps(facts, indent=2), encoding="utf-8")

    def opengl(context) -> dict:
        """The current OpenGL context."""
        if not context or not context.isValid():
            return {"opengl": "none", "opengl_es": False}
        text = [str(context.functions().glGetString(name)) for name in (0x1F02, 0x1F01)]  # GL_VERSION, GL_RENDERER
        return {"opengl": ", ".join(text), "opengl_es": context.isOpenGLES()}

    def before_the_window():
        """What Qt gives any window here, also when the first drawing then crashes."""
        surface, context = QtGui.QOffscreenSurface(), QtGui.QOpenGLContext()
        surface.create()
        made = context.create() and context.makeCurrent(surface)
        keep(qt=QtGui.QGuiApplication.platformName(), **opengl(context if made else None))
        if not made and request["no_driver"]:  # Qt refuses OpenGL 1.1 and names no reason
            keep(opengl=NO_DRIVER)
        context.doneCurrent()

    def steps(controller):
        """Yields while the window's event loop should go on."""
        view, settings = controller._stageView, controller._dataModel.viewSettings
        end = time.monotonic() + request["limit"]
        settings.showHUD = settings.showBBoxes = False
        view.SetPhysicalWindowSize(SIZE, SIZE)
        while not view.GetCurrentRendererId() and time.monotonic() < min(end, start + 60):
            view.updateGL()
            yield
        view.makeCurrent()
        keep(**opengl(view.context()))
        if view.GetCurrentRendererId() != request["renderer"]:
            view.SetRendererPlugin(request["renderer"])
        if request["renderer"] == PRISM:
            view.SetRendererSetting("prism:sampling:samples", SAMPLES)
        else:  # The camera's own range leaves OpenGL no depth between the lamp and the ceiling close above it.
            from pxr import Gf, Usd, UsdGeom
            stage = controller._dataModel.stage
            with Usd.EditContext(stage, stage.GetSessionLayer()):
                UsdGeom.Camera.Get(stage, CAMERA).GetClippingRangeAttr().Set(Gf.Vec2f(100, 10000))
        ready = 0
        while ready < 10 and view.GetCurrentRendererId() and time.monotonic() < end:
            ready = ready + 1 if view.IsRendererConverged() else 0
            view.updateGL()
            yield
        stats = dict(view._renderer.GetRenderStats()) if view._renderer else {}
        window = controller._mainWindow
        window.grab().toImage().scaledToWidth(window.width()).save(str(out / "window.png"))
        controller.GrabViewportShot().save(str(out / "picture.png"))
        keep(renderer=view.GetCurrentRendererId(), refined=ready >= 10, device=str(stats.get("prismDevice", "")))
        # Time for a picture of the desktop, where its server has a tool for that.
        while request["desktop"] and not (out / "desktop.done").exists() and time.monotonic() < end:
            yield

    start = time.monotonic()
    run_window = Usdviewq.Launcher.LaunchProcess

    def launch(self, arguments, app, controller):
        script, timer = steps(controller), QtCore.QTimer()

        def tick():
            try:
                next(script)
                return
            except StopIteration:
                pass
            except Exception:
                sys.excepthook(*sys.exc_info())
            timer.stop()
            app.closeAllWindows()

        before_the_window()
        if NO_DRIVER in facts["opengl"]:
            arguments.quitAfterStartup = True
        else:
            timer.timeout.connect(tick)
            timer.start(100)
        run_window(self, arguments, app, controller)

    Usdviewq.Launcher.LaunchProcess = launch
    runpy.run_path(program, run_name="__main__")


# ---- Running programs ----

class NotRun(Exception):
    """A program that could not be checked here."""


class NoPicture(Exception):
    """A program that shows no picture for a known reason outside the package."""


class StillRunning(Exception):
    """A program that did not end; nothing else starts after it."""


def pixel_formats() -> list[int]:
    """The flags (dwFlags) of the pixel formats that Windows has for the screen."""
    import ctypes
    from ctypes import wintypes
    user, gdi = ctypes.WinDLL("user32"), ctypes.WinDLL("gdi32")
    user.GetDC.argtypes, user.GetDC.restype = (wintypes.HWND,), wintypes.HDC
    user.ReleaseDC.argtypes = wintypes.HWND, wintypes.HDC
    gdi.DescribePixelFormat.argtypes = wintypes.HDC, ctypes.c_int, wintypes.UINT, ctypes.c_char_p
    screen, found, flags = user.GetDC(None), ctypes.create_string_buffer(40), []  # a PIXELFORMATDESCRIPTOR
    while len(flags) < gdi.DescribePixelFormat(screen, len(flags) + 1, len(found), found):
        flags.append(int.from_bytes(found.raw[4:8], "little"))
    user.ReleaseDC(None, screen)
    return flags


def only_own_opengl() -> bool:
    """True when Windows has no OpenGL but its own: every format with OpenGL (PFD_SUPPORT_OPENGL) has PFD_GENERIC_FORMAT."""
    with_opengl = [flags for flags in pixel_formats() if flags & 0x20] if WINDOWS else []
    return bool(with_opengl) and all(flags & 0x40 for flags in with_opengl)


def clean_environment(out: Path, extra: dict) -> dict:
    """What a new user's session has, without settings of this machine."""
    keep = ("SystemRoot", "SystemDrive", "windir", "ComSpec", "PATHEXT", "TEMP", "TMP", "LOCALAPPDATA", "APPDATA", "USERPROFILE",
            "ProgramData", "ProgramFiles", "NUMBER_OF_PROCESSORS", "USERNAME") if WINDOWS else ("USER", "LOGNAME", "LANG", "TMPDIR")
    env = {"LANG": "C.UTF-8", **{name: os.environ[name] for name in keep if name in os.environ}}
    root = os.environ.get("SystemRoot", "")
    env["PATH"] = f"{root}\\System32;{root}" if WINDOWS else "/usr/bin:/bin"
    env["HOME"] = str(out / "home")  # usdview keeps its state here
    env["PRISM_CACHE_DIR"] = str(out / "cache")
    return {**env, **extra}


def run(command: list[str], env: dict, folder: Path, limit: float, meanwhile=lambda pid: None) -> tuple[int, str]:
    """Runs a launcher until it and all programs that it started have ended; they share its output."""
    if WINDOWS:  # quotes around every part: cmd reads an & outside of them as the end of the command
        quoted = " ".join(f'"{part}"' for part in command)
        command = f'"{env["ComSpec"]}" /d /s /c "{quoted}"'
    pieces = []
    process = subprocess.Popen(command, env=env, cwd=folder, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW if WINDOWS else 0)
    with (folder / "output.txt").open("wb") as log:
        def read():
            while piece := process.stdout.read1(65536):
                pieces.append(piece)
                log.write(piece)
                log.flush()

        reader, end = threading.Thread(target=read, daemon=True), time.monotonic() + limit
        reader.start()
        while reader.is_alive() and time.monotonic() < end:
            reader.join(0.2)
            meanwhile(process.pid)
        if reader.is_alive():
            raise StillRunning(f"did not end within {limit:.0f} s and is left running (started as process {process.pid})")
    return process.wait(), b"".join(pieces).decode("utf-8", "replace")


def close_window(pid: int, folder: Path) -> None:
    """Asks the windows of a launcher's programs to close, as their close button does. Without /F, taskkill ends nothing by
    force. Other systems have no such tool: a program there ends by itself or is left running."""
    if WINDOWS:
        tool = Path(os.environ["SystemRoot"], "System32", "taskkill.exe")
        with (folder / "close.txt").open("ab") as said, contextlib.suppress(subprocess.TimeoutExpired):
            subprocess.run([str(tool), "/PID", str(pid), "/T"], stdin=subprocess.DEVNULL, stdout=said, stderr=said, timeout=30,
                           creationflags=subprocess.CREATE_NO_WINDOW)


def host_over(folder: Path) -> str:
    """Why the viewer's host ended for good, from the viewer's logs; empty while it has not."""
    logs = (path.read_text(encoding="utf-8", errors="replace") for path in sorted(folder.glob("*.log")))
    return next((found[1].strip() for found in map(HOST_OVER.search, logs) if found), "")


class Check:
    def __init__(self, package: Path, viewer_package: Path | None, out: Path, env: dict, limit: float):
        self.package, self.viewer_package, self.out, self.env, self.limit = package, viewer_package, out, env, limit
        self.reference: list | None = None
        self.bright: list | None = None  # the mean colour of usdview's picture with PrismRT on the CPU
        self.results: list[dict] = []
        self.stopped = ""  # why nothing else is started
        self.no_driver = ""  # why no window can draw on this machine

    def launcher(self, name: str) -> Path:
        path = self.package / (name + (".bat" if WINDOWS else ".sh"))
        if not path.is_file():
            raise ValueError(f"the package has no {path.name}")
        return path

    def case(self, name: str, work, allowed: list[str]) -> None:
        """Runs `work(folder)`, which returns what is wrong and the facts, and keeps the result under `name`."""
        folder, facts = self.out / name, {}
        folder.mkdir(parents=True)
        print(f"           {name} ...", flush=True)
        try:
            if self.stopped:
                raise NotRun(self.stopped)
            wrong, facts = work(folder)
            result, details = ("failed", wrong) if wrong else ("passed", [])
        except NotRun as error:
            result, details = "not run", [str(error)]
            facts = {"allowed": any(fnmatch.fnmatch(name, pattern) for pattern in allowed)}
        except NoPicture as error:
            result, details = "no picture", [str(error)]
        except StillRunning as error:
            self.stopped = f"{name} is still running"
            result, details = "failed", [str(error)]
        except (OSError, ValueError, struct.error, zlib.error) as error:
            result, details = "failed", [f"{type(error).__name__}: {error}"]
        self.results.append({"name": name, "result": result, "details": details, **facts})
        print(f"{result:10} {name}" + "".join(f"\n           - {line}" for line in details), flush=True)

    def outcome(self, folder: Path, code: int, output: str, shown: str = "", bright: list | None = None) -> tuple[list[str], dict]:
        """The part of the check that all programs share. A window program must also write `shown`, what its window shows."""
        wrong = [f"the exit code is {code}"] if code else []
        wrong += [f"output: {line}" for line in dict.fromkeys(line.strip() for line in output.splitlines() if BAD_LINES.search(line))][:10]
        facts = {}
        if not (folder / "picture.png").is_file():
            return [*wrong, "there is no picture"], facts
        problems, same = judge(read_png(folder / "picture.png"), self.reference, bright)
        wrong, facts = wrong + problems, {"likeness": round(same, 3)}
        for name in filter(None, (shown, "desktop.png")):
            if (folder / name).is_file():
                box = find_box(read_png(folder / name), self.reference) if self.reference else None
                wrong += [f"{name}: {line}" for line in (judge(box, self.reference, bright)[0] if box else ["the Cornell box is not in it"])]
                facts["also checked"] = f"{facts['also checked']}, {name}" if "also checked" in facts else name
            elif name == shown:
                wrong.append(f"there is no {name}")
        return wrong, facts

    def render(self, folder: Path, device: str) -> tuple[list[str], dict]:
        command = [str(self.launcher("prism_render")), "--scene", str(self.package / SCENE), "--camera", CAMERA, "--spp", str(SAMPLES),
                   "--adaptive-threshold", "0", "--width", str(SIZE), "--height", str(SIZE), "--device", device,
                   "--output", str(folder / "picture.png")]
        code, output = run(command, self.env, folder, self.limit)
        wrong, facts = self.outcome(folder, code, output)
        if f"Rendering on {device} device" not in output:
            wrong.append(f"it did not render on the {device} device")
        if self.reference is None and (folder / "picture.png").is_file():
            self.reference = cells(read_png(folder / "picture.png"))
        return wrong, facts

    def usdview_launcher(self, folder: Path) -> tuple[Path, Path]:
        """The package's launcher with this file in the place of usdview, and usdview."""
        original = self.launcher("usdview")
        text = original.read_text(encoding="utf-8")
        program = "%PRISM_PKG%usdview.py" if WINDOWS else "$PRISM_PKG/usd/bin/usdview"
        own_place = "%~dp0" if WINDOWS else "${BASH_SOURCE[0]}"
        if program not in text or own_place not in text:
            raise ValueError(f"{original.name} has changed: it does not name {program} and {own_place}")
        text = text.replace(own_place, "%PICTURE_CHECK_PACKAGE%\\" if WINDOWS else "$PICTURE_CHECK_PACKAGE/usdview.sh")
        copy = folder / original.name
        text = text.replace(program, "%PICTURE_CHECK_SCRIPT%" if WINDOWS else "$PICTURE_CHECK_SCRIPT")
        copy.write_bytes(text.replace("\n", "\r\n" if WINDOWS else "\n").encode("utf-8"))
        copy.chmod(0o755)
        return copy, self.package / ("usdview.py" if WINDOWS else "usd/bin/usdview")

    def usdview(self, folder: Path, env: dict, expected, renderer: str, device: str, desktop, settings=None) -> tuple[list[str], dict]:
        copy, program = self.usdview_launcher(folder)
        if settings:
            (folder / "other.ocio").write_text(OTHER_OCIO, encoding="utf-8")
            settings = {name: value.replace("{folder}", folder.as_posix()) for name, value in settings.items()}
            env = {**env, **settings}
        request = {"program": str(program), "out": str(folder), "renderer": renderer, "limit": 0.8 * self.limit, "desktop": bool(desktop),
                   "no_driver": only_own_opengl()}
        env = {**env, "PRISM_DEVICE": device, "PICTURE_CHECK_REQUEST": json.dumps(request), "PICTURE_CHECK_PACKAGE": str(self.package),
               "PICTURE_CHECK_SCRIPT": str(Path(__file__).resolve())}
        code, output = run([str(copy)], env, folder, self.limit, lambda pid: take_desktop(folder, desktop, env))
        inside = json.loads((folder / "facts.json").read_text(encoding="utf-8")) if (folder / "facts.json").is_file() else {}
        shown = "renderer" in inside

        def said(pattern: re.Pattern) -> str:
            return next((line.strip() for line in output.splitlines() if pattern.search(line)), "")

        if NO_DRIVER in inside.get("opengl", ""):
            self.no_driver = f"this machine has no graphics driver with OpenGL ({inside['opengl']})"
            if not code and not said(BAD_LINES):
                raise NotRun(self.no_driver)
        if settings and "OCIO" in settings and not shown and 0 < code < 128 and said(OCIO) and not said(BAD_LINES):
            return [], {"message": said(OCIO)}
        wrong, facts = self.outcome(folder, code, output, "window.png", self.bright if renderer == PRISM else None)
        facts.update(inside)
        if inside.get("opengl_es"):
            wrong.append(f"usdview got OpenGL ES and needs desktop OpenGL ({inside['opengl']})")
        elif inside.get("opengl") == "none":
            wrong.append("usdview got no OpenGL context")
        if shown and inside["renderer"] != renderer:
            wrong.append(f"the renderer is '{inside['renderer']}', not {renderer}")
        elif shown and not inside["refined"]:
            wrong.append("the picture was not refined in time")
        if shown and renderer == PRISM:
            wrong += device_problems(inside["device"], device)

        reason, wanted = "", (settings or {}).get("QT_QPA_PLATFORM")
        if wanted and inside.get("qt") == wanted:
            reason = f"the user's own setting QT_QPA_PLATFORM={wanted}"
        elif wanted:
            wrong.append(f"Qt uses '{inside.get('qt', '')}', not the user's QT_QPA_PLATFORM={wanted}")
        elif wrong and expected is not PICTURE:
            reason = said(expected)
            wrong += [] if reason else ["its output does not say what this session lacks"]
        elif (wrong[:1] == [BLACK] and shown and inside["refined"] and inside["renderer"] == renderer == STORM
              and NO_CARD in inside.get("opengl", "")):  # an exit code or a bad line would come first in the list
            reason = f"this Mac has no graphics card for OpenUSD's own renderer ({inside['opengl']})"
        if wrong and reason:
            if (folder / "picture.png").is_file():
                picture = read_png(folder / "picture.png")
                nothing = empty(picture, cells(picture))
            else:
                nothing = f"there is no picture and the exit code is {code}"
            if nothing:
                raise NoPicture(f"{nothing}: {reason}")
        if self.bright is None and not wrong and not settings and (renderer, device) == (PRISM, "cpu"):
            self.bright = mean_colour(cells(read_png(folder / "picture.png")))
        return wrong, facts

    def viewer(self, folder: Path, env: dict, device: str, desktop) -> tuple[list[str], dict]:
        if self.viewer_package is None:
            raise NotRun("--viewer names no package of PrismRT Viewer")
        if not (self.viewer_package / VIEWER).is_file():
            raise ValueError(f"the viewer's package has no {VIEWER}")
        steps = f"camera:{CAMERA};wait:converged;save:{folder / 'picture.png'}" + (";wait:10000" if desktop else "")
        command = [str(self.viewer_package / VIEWER), str(self.package / SCENE), "--spp", str(SAMPLES), "--render-size", f"{SIZE}x{SIZE}",
                   "--window", "1000x800", "--log-dir", str(folder), "--steps", steps, "--shot", str(folder / "shot.png"),
                   "--shot-at", "converged",
                   *(["--device", "cpu"] if device == "cpu" else [])]
        env = {**env, "PRISM_DEVICE": device}
        close_at = None

        def meanwhile(pid: int) -> None:
            """A viewer whose host ended for good can wait for its picture with an open window: it is closed."""
            nonlocal close_at
            take_desktop(folder, desktop, env)
            if close_at is None and host_over(folder):
                close_at = time.monotonic() + CLOSE_AFTER
            if close_at is not None and time.monotonic() >= close_at:
                close_window(pid, folder)
                close_at = time.monotonic() + CLOSE_AFTER

        code, output = run(command, env, folder, self.limit, meanwhile)
        # Windows gives a program without a console no place for its messages: they are in its logs.
        logs = "\n".join(path.read_text(encoding="utf-8", errors="replace") for path in sorted(folder.glob("*.log")))
        lines = f"{output}\n{logs}".splitlines()
        said = [line.strip() for line in lines if NO_OPENGL.search(line)]
        over = host_over(folder)
        expected = [NO_OPENGL, *([RUN_OVER] if NO_OPENGL.search(over) else [])]
        if self.no_driver and said and not any(BAD_LINES.search(line) for line in lines if not any(e.search(line) for e in expected)):
            raise NotRun(f"{self.no_driver}; the viewer says: {said[0]}")
        wrong, facts = self.outcome(folder, code, f"{output}\n{logs}", "shot.png")
        if over:
            wrong.insert(0, f"the viewer's host ended for good: {over}")
        facts["device"] = (re.findall(r"^\S+ device: (.*)$", logs, re.MULTILINE) or [""])[-1]
        return wrong + device_problems(facts["device"], device), facts


def device_problems(found: str, wanted: str) -> list[str]:
    """PrismRT names its device `cpu`, `vulkan: <name>`, or `cpu (Vulkan fallback: <reason>)`."""
    right = found == "cpu" if wanted == "cpu" else found.lower().startswith(wanted)
    return [] if right else [f"PrismRT rendered on '{found}', not on {wanted}"]


# ---- Desktop sessions ----

def take_desktop(folder: Path, tool, env: dict) -> None:
    """Lets the display server save what the desktop shows, once the program's own picture is there."""
    if tool and (folder / "picture.png").is_file() and not (folder / "desktop.done").exists():
        try:
            done = subprocess.run([*tool, str(folder / "desktop.png")], env=env, capture_output=True, text=True, timeout=60)
            said = done.stdout + done.stderr
        except (OSError, subprocess.TimeoutExpired) as error:
            said = str(error)
        (folder / "desktop.done").write_text(said, encoding="utf-8")


def end_server(process: subprocess.Popen) -> None:
    """Ends a display server with all that its wrapper started: they are one process group, and nothing else is in it."""
    with contextlib.suppress(subprocess.TimeoutExpired):
        process.wait(30)
    end = time.monotonic() + 30
    with contextlib.suppress(ProcessLookupError):  # raised once the group is empty
        os.killpg(process.pid, signal.SIGTERM)
        while time.monotonic() < end:
            process.poll()
            os.killpg(process.pid, 0)
            time.sleep(0.2)
        print(f"           a display server is left running (process group {process.pid})", flush=True)


@contextlib.contextmanager
def session(name: str, out: Path, env: dict):
    """Starts a display server of its own. Gives the environment of its programs and its tool for a picture."""
    if name == "desktop":
        if not (WINDOWS or MACOS):
            names = ("DISPLAY", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "XDG_SESSION_TYPE", "XDG_CURRENT_DESKTOP", "DBUS_SESSION_BUS_ADDRESS")
            env = {**env, **{n: os.environ[n] for n in names if n in os.environ}}
            if not (env.get("DISPLAY") or env.get("WAYLAND_DISPLAY")):
                raise NotRun("there is no desktop: neither DISPLAY nor WAYLAND_DISPLAY is set")
            env["XAUTHORITY"] = os.environ.get("XAUTHORITY", str(Path.home() / ".Xauthority"))
        yield env, None
        return
    servers, removed = SESSIONS[name]
    tools = ("xvfb-run", "weston", "dbus-run-session", "kwin_wayland")
    server = next((s for s in servers if all(shutil.which(part) for part in SERVERS[s] if part in tools)), None)
    if not server:
        raise NotRun(f"no display server for this session is installed ({' or '.join(servers)})")
    # The path of a socket must be short. The programs cannot find the real desktop in this folder.
    with tempfile.TemporaryDirectory(prefix="prism-") as runtime:
        work, client, found = Path(runtime), Path(runtime) / "client.sh", Path(runtime) / "environment"
        names = ("DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "DBUS_SESSION_BUS_ADDRESS")
        client.write_text("#!/bin/sh\n" + "".join(f'echo "{n}=${n}" >> "{found}.part"\n' for n in names)
                          + f'mv "{found}.part" "{found}"\nwhile [ -e "{found}" ]; do sleep 1; done\n', encoding="utf-8")
        client.chmod(0o755)
        (work / "weston.ini").write_text(f"[autolaunch]\npath={client}\nwatch=true\n", encoding="utf-8")
        env = {**env, "XDG_RUNTIME_DIR": runtime, "XDG_SESSION_TYPE": "wayland", "XDG_CURRENT_DESKTOP": "KDE" if "kwin" in server else "weston"}
        command = [part.format(socket="prism-pictures", config=work / "weston.ini", client=client) for part in SERVERS[server]]
        command[0] = shutil.which(command[0])
        with (out / f"{name}-server.txt").open("wb") as log:
            process = subprocess.Popen(command, env=env, stdin=subprocess.DEVNULL, stdout=log, stderr=log, start_new_session=True)
            try:
                end = time.monotonic() + 60
                while not found.exists() and process.poll() is None and time.monotonic() < end:
                    time.sleep(0.2)
                if not found.exists():
                    raise NotRun(f"the display server ({server}) did not start: see {Path(log.name).name}")
                env.update(line.split("=", 1) for line in found.read_text(encoding="utf-8").splitlines() if not line.endswith("="))
                for variable in removed:
                    env.pop(variable, None)
                if name == "x11":
                    env["XDG_SESSION_TYPE"] = "x11"
                if name != "wayland" and not env.get("DISPLAY"):
                    raise NotRun(f"the display server ({server}) has no X11 display: is Xwayland installed?")
                spectacle = ["spectacle", "-b", "-n", "-f", "-o"] if "kwin" in server and name != "x11" and shutil.which("spectacle") else None
                yield env, spectacle
            finally:
                found.unlink(missing_ok=True)  # the client ends, and the server with it
                end_server(process)


def main() -> int:
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(errors="replace")  # a pipe can have a code page without the letters of a path or message
    parser = argparse.ArgumentParser(description="Checks that the programs of an unpacked PrismRT package, and PrismRT Viewer "
                                     "from its own, show the right picture.")
    parser.add_argument("package", type=Path, help="folder of the unpacked package")
    parser.add_argument("--viewer", type=Path, metavar="FOLDER", help="folder of the unpacked PrismRT Viewer package, on macOS the "
                        "one with the app; without it the viewer is not run")
    parser.add_argument("--out", type=Path, default=Path("package-pictures"), help="new folder for the pictures and the summary")
    parser.add_argument("--gpu", action="store_true", help="also render with PrismRT on the graphics card")
    parser.add_argument("--session", action="append", choices=list(EXPECTED), help="desktop session (default: the desktop; on Linux all "
                        "others, on display servers of their own). Repeat for more")
    parser.add_argument("--only", metavar="NAME", default="*", help="only these window programs, such as '*/usdview-*'")
    parser.add_argument("--allow-not-run", action="append", default=[], metavar="NAME",
                        help="a check that may be impossible on this machine, such as 'desktop/*' without a graphics driver")
    parser.add_argument("--env", action="append", default=[], metavar="NAME=VALUE", help="a variable for all programs")
    parser.add_argument("--limit", type=float, default=300, help="seconds for each program (default 300)")
    args = parser.parse_args()
    package, out = args.package.resolve(), args.out.resolve()
    if not (package / SCENE).is_file():
        parser.error(f"{package} is not an unpacked package: it has no {SCENE}")
    if out.exists() and any(out.iterdir()):
        parser.error(f"{out} is not empty: name a new folder")

    env = clean_environment(out, dict(pair.split("=", 1) for pair in args.env))
    check = Check(package, args.viewer and args.viewer.resolve(), out, env, args.limit)
    gpu = "metal" if MACOS else "vulkan"
    devices = {"cpu": "cpu", **({"gpu": gpu} if args.gpu else {})}
    plan = {}
    for name in args.session or (["desktop"] if WINDOWS or MACOS else list(SESSIONS)):
        kinds = {"storm": (STORM, "cpu", None), **{kind: (PRISM, device, None) for kind, device in devices.items()}}
        kinds.update((kind, (PRISM, "cpu", settings)) for kind, (where, settings) in USER_SETTINGS.items() if name in where)
        cases = {f"usdview-{kind}": lambda folder, e, tool, s=name, k=k: check.usdview(folder, e, EXPECTED[s], k[0], k[1], tool, k[2])
                 for kind, k in kinds.items()}
        cases |= {f"prism_viewer-{kind}": lambda folder, e, tool, d=d: check.viewer(folder, e, d, tool)
                  for kind, d in devices.items()}
        plan[name] = {case: work for case, work in cases.items() if fnmatch.fnmatch(f"{name}/{case}", args.only)}
    if not any(plan.values()):
        parser.error(f"--only {args.only} names no check of a window program")

    (out / "home").mkdir(parents=True, exist_ok=True)
    for kind, device in devices.items():
        check.case(f"prism_render-{kind}", lambda folder: check.render(folder, device), args.allow_not_run)
    if check.results[0]["result"] != "passed":
        check.stopped = "prism_render has no picture to compare with"

    for name, cases in plan.items():
        if not cases:
            continue
        try:
            with session(name, out, env) as (programs, tool):
                for case, work in cases.items():
                    check.case(f"{name}/{case}", lambda folder: work(folder, programs, tool), args.allow_not_run)
        except NotRun as error:
            reason = error
            for case in cases:
                def missing(_):
                    raise NotRun(str(reason))
                check.case(f"{name}/{case}", missing, args.allow_not_run)

    results = check.results
    (out / "summary.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    lines = []
    for r in results:
        facts = "; ".join(f"{k} {v}" for k, v in r.items() if k not in ("name", "result", "details", "allowed"))
        lines += [f"{r['result']:10} {r['name']}" + (f" ({facts})" if facts else "")] + [f"           - {line}" for line in r["details"]]
    failed = sum(r["result"] == "failed" for r in results)
    missing = [r["name"] for r in results if r["result"] == "not run" and not r["allowed"]]
    counts = ", ".join(f"{sum(r['result'] == result for r in results)} {result}" for result in ("passed", "failed", "not run", "no picture"))
    lines.append(("" if args.only == "*" else f"Only {args.only}: ") + f"{len(results)} checks: {counts}")
    (out / "summary.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"\n{lines[-1]}. Look at the pictures in {out}")
    return 1 if failed else 2 if missing else 0


if __name__ == "__main__":
    if "PICTURE_CHECK_REQUEST" in os.environ:
        inside_usdview(json.loads(os.environ.pop("PICTURE_CHECK_REQUEST")))
    else:
        sys.exit(main())
