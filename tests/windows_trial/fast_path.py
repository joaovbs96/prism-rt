#!/usr/bin/env python3
"""Checks in usdview that PrismRT's previews stay on the graphics card in a program that draws with OpenUSD's own tasks.

    fast_path.bat [folder of an unpacked PrismRT package] [options]           (Windows)
    python3 fast_path.py <folder of an unpacked PrismRT package> [options]    (macOS, Linux)

    --only NAME    only this step; repeat for more. --list shows the names
    --minutes N    how long the long move is (default 3)
    --out FOLDER   new folder for the logs and pictures (default: fast-path-<time> beside this file)
    --unattended   ask nothing
    --expect host  for a computer without a graphics card, such as a build machine with a software driver: the pictures
                   must go through the processor's memory, with a reason, and be right
    --env N=VALUE  a variable for usdview; repeat for more. --slow N: N times the time limits, and fewer passes

Every step is a usdview of its own. The package's launcher starts it, with PRISM_HYDRA_NATIVE_TASKS=0 (one step: 1) and the sample
Cornell box, and this file runs inside it and moves the mouse. The end is a table with "ok", "problem" or "not
possible here", also in table.txt. Exit code: 0 no problem, 1 a problem, 2 nothing could be checked.

It changes no setting of the computer or of usdview. It ends only programs that it started: it closes their window. It
ends one by force only when that one says that it draws no more, or on Windows when the person at the keyboard says yes,
as ending a program that draws can stop the graphics driver. Otherwise the program is left open, and no other starts.
Needs only Python's standard library, and what the package has.
"""
from __future__ import annotations

import argparse
import datetime
import json
import os
import re
import runpy
import socket
import subprocess
import sys
import threading
import time
import traceback
from pathlib import Path
from typing import NamedTuple

WINDOWS, MACOS = sys.platform == "win32", sys.platform == "darwin"
SCENE, CAMERA = "bin/assets/scenes/CornellBox/CornellBox.usda", "/World/Camera"
STORM, PRISM = "HdStormRendererPlugin", "HdPrismRendererPlugin"
SIZE = 512
QUIT_SECONDS = 10  # a closed usdview must be gone after this time
MORE_HANDLES, MORE_MIB = 50, 50  # the most that the long move may add
NUMBERS = 6  # that the long move needs: the middle of the first three against that of the last three

# ---- Pictures ----


class Picture(NamedTuple):
    width: int
    height: int
    data: bytes  # red, green, blue, 8 bits, rows from the top


CELLS = 32
# Two previews of one view and one light have the same noise, so only rounding on the way to the window may differ: by a
# thousandth (PrismRT's own tests allow that much), a step or two of 255 in a few pixels. A lamp 2 degrees off gives a mean of 1.8.
SAME = 1.0         # the mean difference of 255 that two pictures of one preview may have
PARTS = 0.002      # the part of the pixels that may differ by more than FAR
FAR = 24
SHIFTS = (1, 2, 3, 4, 6, 8, 12, 16, 24, 32)


def cells(p: Picture) -> list:
    """The picture as CELLS x CELLS mean colours from 0 to 1."""
    found = []
    for cy in range(CELLS):
        rows = range(cy * p.height // CELLS, max((cy + 1) * p.height // CELLS, cy * p.height // CELLS + 1))
        rows = rows[::max(1, len(rows) // 8)]
        for cx in range(CELLS):
            x0 = cx * p.width // CELLS
            x1 = max((cx + 1) * p.width // CELLS, x0 + 1)
            count = 255.0 * (x1 - x0) * len(rows)
            found.append(tuple(sum(sum(p.data[(y * p.width + x0) * 3 + c:(y * p.width + x1) * 3:3]) for y in rows) / count for c in range(3)))
    return found


def empty(p: Picture) -> str:
    """Why the picture shows nothing, or an empty text."""
    small = cells(p)
    if max(max(v) for v in small) < 0.04:
        return "the picture is black"
    if max(max(v[c] for v in small) - min(v[c] for v in small) for c in range(3)) < 0.04:
        return "the picture has only one colour"
    return ""


def box_problems(p: Picture) -> list[str]:
    """What is wrong with a picture of the Cornell box through its camera: green is left, red is right, the lamp is above."""
    if nothing := empty(p):
        return [nothing]
    small = cells(p)
    left, side = (p.width - p.height) / 2 / p.width, p.height / p.width  # the box fills the height, in the middle

    def mean(x0, x1, y0, y1):
        columns = range(int((left + x0 * side) * CELLS), max(int((left + x1 * side) * CELLS), int((left + x0 * side) * CELLS) + 1))
        part = [small[y * CELLS + x] for y in range(int(y0 * CELLS), int(y1 * CELLS)) for x in columns]
        return [sum(v[c] for v in part) / len(part) for c in range(3)]

    wrong = []
    (r, g, b), (r2, g2, b2) = mean(0.03, 0.15, 0.3, 0.7), mean(0.85, 0.97, 0.3, 0.7)
    if r > 1.12 * max(g, b) and g2 > 1.12 * max(r2, b2):
        wrong.append("the picture is mirrored: red is left and green is right")
    elif not (g > 1.12 * max(r, b) and r2 > 1.12 * max(g2, b2)):
        wrong.append("the green wall is not left or the red wall is not right")
    top, bottom = sum(mean(0.44, 0.57, 0.125, 0.18)), sum(mean(0.44, 0.57, 0.82, 0.875))
    beside = sum(mean(0.25, 0.35, 0.125, 0.18))
    if bottom > top:
        wrong.append("the lamp is at the bottom: the picture is upside down")
    elif not top > 1.12 * beside:
        wrong.append("the lamp is not at the top")
    return wrong


def compare(shown: Picture, right: Picture) -> tuple[list[str], str]:
    """What is wrong with a picture that should be `right`, and the numbers."""
    if shown[:2] != right[:2]:
        return [f"the picture has {shown.width}x{shown.height} pixels, not {right.width}x{right.height}"], ""
    if nothing := empty(shown):
        return [nothing], ""
    if shown.data == right.data:
        return [], "equal in every pixel"
    w, h = shown.width, shown.height
    edge = max(SHIFTS) + 1
    points = [(x, y) for y in range(edge, h - edge, max(1, h // 90)) for x in range(edge, w - edge, max(1, w // 90))]

    def difference(move) -> tuple[float, float]:
        total = far = 0
        for x, y in points:
            u, v = move(x, y)
            i, k = (y * w + x) * 3, (v * w + u) * 3
            a, b = shown.data[i:i + 3], right.data[k:k + 3]
            one = abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])
            total += one
            far += one > 3 * FAR
        return total / (3 * len(points)), far / len(points)

    here, parts = difference(lambda x, y: (x, y))
    moves = {"upside down": lambda x, y: (x, h - 1 - y), "mirrored": lambda x, y: (w - 1 - x, y),
             "turned by 180 degrees": lambda x, y: (w - 1 - x, h - 1 - y)}
    for s in SHIFTS:
        for dx, dy, way in ((s, 0, "to the left"), (-s, 0, "to the right"), (0, s, "up"), (0, -s, "down")):
            moves[f"shifted {way} by {s} pixel{'s' * (s > 1)}"] = lambda x, y, dx=dx, dy=dy: (x + dx, y + dy)
    numbers = f"mean difference {here:.2f} of 255, {parts:.1%} of the pixels differ much"
    best, least = min(((name, difference(move)[0]) for name, move in moves.items()), key=lambda pair: pair[1])
    if here > 0.1 and least < 0.7 * here:
        return [f"the picture is {best} ({numbers})"], numbers
    if here > SAME or parts > PARTS:
        return [f"the picture differs from the one that goes through the processor's memory ({numbers})"], numbers
    return [], numbers


def damaged(p: Picture) -> dict[str, Picture]:
    """The picture with the faults that the check must find."""
    row = p.width * 3
    rows = [p.data[i:i + row] for i in range(0, len(p.data), row)]
    return {"upside down": p._replace(data=b"".join(reversed(rows))),
            "black": p._replace(data=bytes(len(p.data))),
            "shifted": p._replace(data=b"".join(r[24:] + r[-24:] for r in rows)),
            "shifted up": p._replace(data=b"".join(rows[3:] + rows[-3:])),
            "mirrored": p._replace(data=b"".join(bytes(v for x in range(row - 3, -1, -3) for v in r[x:x + 3]) for r in rows)),
            "of wrong colours": p._replace(data=bytes(p.data[i + 2 - 2 * (i % 3)] for i in range(len(p.data)))),
            "a little too dark": p._replace(data=bytes(v * 24 // 25 for v in p.data))}


# ---- Handles and memory of this process ----


def resources() -> tuple[int, float]:
    """The handles (elsewhere: open files) and the private memory in MiB of this process."""
    if WINDOWS:
        import ctypes
        from ctypes import wintypes

        class Counters(ctypes.Structure):  # PROCESS_MEMORY_COUNTERS_EX
            _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD),
                        *((name, ctypes.c_size_t) for name in ("peak", "working", "a", "b", "c", "d", "pagefile", "peak_pagefile", "private"))]

        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.GetCurrentProcess.restype = wintypes.HANDLE
        kernel.GetProcessHandleCount.argtypes = wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)
        kernel.K32GetProcessMemoryInfo.argtypes = wintypes.HANDLE, ctypes.POINTER(Counters), wintypes.DWORD
        me, handles, memory = kernel.GetCurrentProcess(), wintypes.DWORD(), Counters()
        memory.cb = ctypes.sizeof(memory)
        if not kernel.GetProcessHandleCount(me, ctypes.byref(handles)):
            raise ctypes.WinError(ctypes.get_last_error())
        if not kernel.K32GetProcessMemoryInfo(me, ctypes.byref(memory), memory.cb):
            raise ctypes.WinError(ctypes.get_last_error())
        return handles.value, memory.private / 2 ** 20
    if MACOS:
        import ctypes
        usage = (ctypes.c_uint64 * 64)()  # rusage_info_v0: 16 bytes of an id, then the numbers; the 8th is the footprint
        if ctypes.CDLL(None).proc_pid_rusage(os.getpid(), 0, ctypes.byref(usage)):
            raise OSError("proc_pid_rusage")
        return len(os.listdir("/dev/fd")), usage[2 + 7] / 2 ** 20
    private = sum(int(line.split()[1]) for line in open("/proc/self/smaps_rollup") if line.startswith("Private_"))
    return len(os.listdir("/proc/self/fd")), private / 1024


def middle(values) -> float:
    values = sorted(values)
    return values[len(values) // 2]


# ---- Inside usdview ----


NO_USE = "this PrismRT", "PrismRT draws"  # how a reason begins that is one for all steps


class NotPossible(Exception):
    """This computer cannot do the step, for a reason that is no fault."""


class Inside:
    """Steers one usdview. Its steps are generators: each `yield` lets the window's event loop go on."""

    def __init__(self, request: dict):
        self.request, self.out = request, Path(request["out"])
        self.problems: list[str] = []
        self.notes: list[str] = []
        self.facts: dict = {}
        self.paints = self.forced = 0
        self.gaps: list[float] = []  # the longest pause between two pictures in the first half second of each move
        self.started = time.monotonic()
        self.wrote = 0.0
        self.controller = self.script = None
        self.closing = False
        self.path = ""  # of the last still preview
        self.counted = "presentationTextures"  # the statistic of the pictures that came from the card

    # What the program outside reads.
    def tell(self, name: str, content: dict) -> None:
        path = self.out / name
        for _ in range(20):  # Windows refuses it while the other program reads the old one
            try:
                path.with_suffix(".new").write_text(json.dumps(content, indent=2, default=str), encoding="utf-8")
                os.replace(path.with_suffix(".new"), path)
                return
            except OSError:
                time.sleep(0.02)

    def alive(self, drawing: bool = True, force: bool = False) -> None:
        if force or time.monotonic() - self.wrote > 1:
            self.wrote = time.monotonic()
            self.tell("state.json", {"pid": os.getpid(), "drawing": drawing, "pictures": self.paints})

    def cannot(self, reason: str) -> None:
        """This step cannot decide something: without a problem its result is "not possible here", never "ok"."""
        known = self.facts.get("not_possible", "")
        if reason not in known:
            self.facts["not_possible"] = f"{known}; {reason}" if known else reason

    def save(self, **more) -> None:
        self.facts.update(more)
        self.tell("result.json", {"problems": self.problems, "notes": self.notes, "facts": self.facts})

    # usdview.
    def attach(self, controller) -> None:
        self.controller = controller
        self.window, self.view, self.model = controller._mainWindow, controller._stageView, controller._dataModel
        settings = self.model.viewSettings
        settings.showHUD = settings.showBBoxes = False

    def stats(self) -> dict:
        return dict(self.view._renderer.GetRenderStats()) if self.view._renderer else {}

    def configure(self) -> None:
        """Settings of the renderer: they go with it when usdview changes it."""
        for name, value in (("prism:sampling:samples", self.request.get("samples", 64)),
                            ("prism:device:gpuPreparationPreview", False)):
            self.view.SetRendererSetting(name, value)

    def line(self) -> str:
        """The way of the last preview."""
        s = self.stats()
        reason = s.get("presentationFallbackReason", "")
        return (f"path {s.get('presentationPath')}{f' ({reason})' if reason else ''}, textures {s.get('presentationTextures')}, "
                f"read back {s.get('presentationCardReads')}, no texture {dict(s.get('presentationNoTextures', {}))}")

    def wait(self, seconds: float):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            yield

    def frame(self):
        """One picture. A window that is not on the screen, as behind a locked one, gets no paint events: draw it anyway."""
        before = self.paints
        self.view.updateGL()
        end = time.monotonic() + (0.25 if self.exposed() else 0.0)
        while self.paints == before and time.monotonic() < end:
            yield
        if self.paints == before:
            self.view.grabFrameBuffer()
            self.forced += 1
            yield

    def exposed(self) -> bool:
        handle = self.window.windowHandle()
        return bool(handle and handle.isExposed())

    def until(self, test, seconds: float, what: str):
        seconds *= self.request["slow"]
        end = time.monotonic() + seconds
        while not test():
            if time.monotonic() > end:
                raise TimeoutError(f"{what}: not after {seconds:.0f} seconds")
            yield from self.frame()

    def shown(self):
        """Until the window shows this camera, first as a preview."""
        def same():
            s = self.stats()
            return s.get("displayedCameraRevision") == s.get("requestedCameraRevision")

        yield from self.frame()
        yield from self.until(same, 20, "a picture of this camera")
        yield from self.frame()

    def settle(self, seconds: float = 90):
        yield from self.wait(0.1)
        yield from self.frame()
        yield from self.until(lambda: self.view.IsRendererConverged(), seconds, "the finished picture")
        yield from self.frame()

    def ready(self, seconds: float = 300):
        """The first finished picture, with PrismRT on the graphics card."""
        def first():
            if self.view.GetCurrentRendererId() != PRISM:
                return False
            device = str(self.stats().get("prismDevice", ""))
            return self.view.IsRendererConverged() and bool(device)

        # The first program for the card can take minutes; only then does PrismRT know its device.
        yield from self.until(lambda: self.view.GetCurrentRendererId(), 60, "usdview's renderer")
        if self.view.GetCurrentRendererId() != PRISM and not self.view.SetRendererPlugin(PRISM):
            raise RuntimeError("usdview does not find PrismRT")
        self.configure()
        self.view.SetPhysicalWindowSize(SIZE, SIZE)
        yield from self.until(first, seconds, "the first finished picture")
        stats, device = self.stats(), str(self.stats().get("prismDevice", ""))
        self.view.makeCurrent()
        functions = self.view.context().functions()
        opengl = ", ".join(str(functions.glGetString(name)) for name in (0x1F01, 0x1F02))  # GL_RENDERER, GL_VERSION
        self.view.doneCurrent()
        self.save(device=device, opengl=opengl, hgi=self.view.GetRendererHgiDisplayName(), version=stats.get("prismVersion"),
                  seconds_to_first_picture=round(time.monotonic() - self.started, 1))
        if "presentationTextures" not in stats:
            raise NotPossible(f"{NO_USE[0]} does not have the new fast path yet")
        if device.lower().startswith("cpu") and self.request["expect"] == "gpu":
            raise NotPossible(f"{NO_USE[1]} on the processor here ({device})")
        own = stats.get("nativeTaskRuns", 0) > 0
        if own != (self.request["step"] == "own"):
            raise RuntimeError(f"usdview draws with {'PrismRT' if own else 'OpenUSD'}'s tasks")

    # The mouse.
    def mouse(self, kind: str, x: float, y: float, alt: bool) -> None:
        from pxr.Usdviewq.qt import QtCore, QtGui, QtWidgets
        Qt, Event = QtCore.Qt, QtCore.QEvent.Type
        at = QtCore.QPointF(x, y)
        button = Qt.MouseButton.NoButton if kind == "move" else Qt.MouseButton.LeftButton
        held = Qt.MouseButton.NoButton if kind == "up" else Qt.MouseButton.LeftButton
        event = QtGui.QMouseEvent({"down": Event.MouseButtonPress, "move": Event.MouseMove, "up": Event.MouseButtonRelease}[kind],
                                  at, QtCore.QPointF(self.view.mapToGlobal(at.toPoint())), button, held,
                                  Qt.KeyboardModifier.AltModifier if alt else Qt.KeyboardModifier.NoModifier)
        QtWidgets.QApplication.sendEvent(self.view, event)

    def move(self, seconds: float, release: bool = True, each=lambda: None):
        """Alt and the left button in a small circle, which ends near where it began."""
        from math import cos, pi, sin
        x, y = self.view.width() / 2, self.view.height() / 2
        self.mouse("down", x, y, True)
        start = last = time.monotonic()
        longest, count = 0.0, 0
        while (t := time.monotonic() - start) < seconds:
            angle = 2 * pi * t / min(seconds, 4.0)
            self.mouse("move", x + 40 * sin(angle), y + 20 * (1 - cos(angle)), True)
            yield from self.frame()
            now = time.monotonic()
            if now - start < 0.5:
                longest = max(longest, now - last)
            last, count = now, count + 1
            each()
        self.mouse("move", x, y, True)
        if release:
            self.mouse("up", x, y, True)
        self.gaps.append(longest)
        self.facts["pictures_per_second"] = round(count / seconds)

    # Pictures.
    def grab(self, name: str = "") -> Picture:
        from pxr.Usdviewq.qt import QtGui
        image = self.controller.GrabViewportShot()
        if name:
            image.save(str(self.out / f"{name}.png"))
        image = image.convertToFormat(QtGui.QImage.Format.Format_RGB888)
        data, stride, row = bytes(image.constBits()), image.bytesPerLine(), image.width() * 3
        if stride != row:
            data = b"".join(data[y * stride:y * stride + row] for y in range(image.height()))
        return Picture(image.width(), image.height(), data[:row * image.height()])

    def current(self, s: dict) -> bool:
        """Whether the window shows this camera with its light. usdview's own light sits at the camera, and PrismRT takes a new
        light only when the camera rests: until then a preview has the light, and so the shadows, of an earlier camera."""
        return bool(s.get("displayedFrameCurrent")) and s.get("displayedCameraRevision") == s.get("requestedCameraRevision")

    def preview(self, name: str, on_card: bool):
        """The preview of the free camera's view, at full size, whether it came as a texture of the card, and whether it is the
        final one of its view: with the light of this camera, and before the finished passes. Only such ones must be equal."""
        # The view gives a preview at its own size, and the finished passes wait: so both ways show the same picture.
        for setting, value in (("prism:hydra:gpuPresentation", on_card), ("prism:preview:adaptive", False),
                               ("prism:preview:maxDimension", 1024), ("prism:preview:minScale", 1.0),
                               ("prism:preview:refinementDelayMs", 2000)):
            self.view.SetRendererSetting(setting, value)
        self.view.switchToFreeCamera()
        camera, picture, from_card, final = self.model.viewSettings.freeCamera, None, False, False
        theta, slow = camera.rotTheta, max(1, self.request["slow"])
        for attempt in range(6):
            for away in (4.0, 2.0):  # the camera must have moved, or there is no new preview
                camera.rotTheta = theta + away
                yield from self.frame()
                yield from self.wait(0.03)
            camera.rotTheta = theta
            yield from self.frame()
            start, since = time.monotonic(), None
            while time.monotonic() < start + (2.5 + attempt) * slow:  # until the final preview is there, and a few draws more
                yield from self.frame()
                s = self.stats()
                if s.get("completedSamples", 0) and s.get("displayedCameraRevision") == s.get("requestedCameraRevision"):
                    break  # the finished passes came first
                if not self.current(s):
                    since = None
                elif since is None:
                    since = time.monotonic()
                elif time.monotonic() > since + 0.3:
                    break
                yield from self.wait(0.02)
            before = self.stats()
            picture = self.grab(name)
            after = self.stats()
            from_card, self.path = after["presentationTextures"] > before["presentationTextures"], after["presentationPath"]
            final = (since is not None and self.current(before) and self.current(after)
                     and all(before.get(k) == after.get(k) for k in ("displayedCameraRevision", "displayedGeneration"))
                     and after.get("completedSamples", 0) == 0)
            if final and (from_card == on_card or (on_card and after["presentationPath"] != "gpu")):
                self.facts.setdefault("milliseconds until a preview had the light of its view", []).append(round(1000 * (since - start)))
                break
            yield from self.wait(2.2)
        for setting, value in (("prism:hydra:gpuPresentation", True), ("prism:preview:adaptive", True),
                               ("prism:preview:maxDimension", 0), ("prism:preview:minScale", 0.1),
                               ("prism:preview:refinementDelayMs", 30)):
            self.view.SetRendererSetting(setting, value)
        if not final:
            # Too slow is no fault. A light that never comes is one: this ends with an error then.
            yield from self.until(lambda: self.current(self.stats()), 30, "a picture with the light of its view")
        return picture, from_card, final

    def check_view(self, name: str):
        """The preview on the card against the same one through the processor's memory. Without one of the two: None."""
        card, from_card, final = yield from self.preview(f"{name}-card", True)
        if final and not from_card and self.path == "gpu":
            self.problems.append(f"{name}: the still preview did not come from the card")
        host, _, host_final = yield from self.preview(f"{name}-memory", False)
        if not (final and host_final):
            self.facts[f"compared {name}"] = "nothing: no final preview " + ("on the card's way" if not final else "through the memory")
            self.cannot(f"{name}: this computer is too slow to compare previews: the finished passes come before the final preview")
            return None
        wrong, numbers = compare(card, host)
        self.problems += [f"{name}: {line}" for line in wrong]
        self.facts[f"compared {name}"] = f"{card.width}x{card.height}, {numbers}, from the card: {from_card}"
        return card

    def check_path(self, when: str, wanted: bool = True) -> bool:
        """Whether the previews stay on the card. Another way is a problem only where this one must work."""
        s = self.stats()
        self.facts[f"line {when}"] = self.line()
        if s.get("presentationPath") == "gpu" and not s.get("presentationFallbackReason") and s.get(self.counted, 0) > 0:
            if self.request["expect"] == "host":
                self.problems.append(f"{when}: the picture stays on the card, and --expect said host")
            return True
        reason = s.get("presentationFallbackReason") or "PrismRT gives no reason"
        if self.request["expect"] == "host" and s.get("presentationFallbackReason") and s.get("presentationPath") == "host":
            self.notes = [f"through the processor's memory: {reason}"]
            return False
        known = "graphics device" in reason or "cannot import" in reason or "does not draw with" in reason
        nvidia = "nvidia" in self.facts.get("opengl", "").lower() and "nvidia" in self.facts.get("device", "").lower()
        if known and not (nvidia or MACOS):
            self.cannot(f"the picture goes through the processor's memory: {reason}")
            return False  # the pictures must be right all the same
        if wanted:
            self.problems.append(f"{when}: the picture goes through the processor's memory: {reason}")
        return False

    # ---- The steps ----

    def step_move(self):
        yield from self.ready()
        start = self.stats()
        for _ in range(5):
            yield from self.move(3)
            yield from self.wait(0.7)
        on_card = self.check_path("move")
        after = self.stats()
        read = after["presentationCardReads"] - start["presentationCardReads"]
        # A stop reads the last preview once. The first move looks up the distance to the scene, which reads too.
        if read > 5 * 2 + 2:
            self.problems.append(f"5 moves read {read} pictures back from the card")
        self.model.viewSettings.cameraPrim = self.model.stage.GetPrimAtPath(CAMERA)
        yield from self.settle()
        finished = self.grab("front-finished")
        wrong = box_problems(finished)
        self.problems += [f"finished picture: {line}" for line in wrong]
        card = yield from self.check_view("front")
        if card:
            self.problems += [f"front: {line}" for line in box_problems(card)]
        if card and not wrong:  # The check itself must find the faults it is here for.
            camera, faults = self.model.viewSettings.freeCamera, damaged(card)
            camera.rotTheta += 2
            faults["an old one"], _, _ = yield from self.preview("front-old", True)
            camera.rotTheta -= 2
            blind = [fault for fault, picture in faults.items() if not compare(picture, card)[0]]
            blind += [f"{fault} (layout)" for fault in ("upside down", "black", "mirrored") if not box_problems(faults[fault])]
            self.facts["faults found"] = ", ".join(faults) if not blind else f"NOT {blind}"
            if blind:
                self.problems.append(f"this check does not find a picture that is {', '.join(blind)}")
            light = [sum(p.data) / len(p.data) for p in (card, finished)]
            self.facts["brightness of preview and finished picture"] = f"{light[0]:.0f}, {light[1]:.0f} of 255"
            if abs(light[0] - light[1]) > 0.25 * light[1]:
                self.problems.append(f"the brightness jumps at a stop: {light[0]:.0f}, then {light[1]:.0f}")
        self.model.viewSettings.freeCamera.Tumble(12, 8)
        yield from self.frame()
        yield from self.check_view("turned")
        gaps = ", ".join(f"{1000 * gap:.0f}" for gap in self.gaps)
        self.facts["longest pause at the start of each move (ms)"] = gaps
        self.notes.append(f"longest pause at the start of a move: {1000 * max(self.gaps):.0f} ms"
                          + ("" if on_card else ", pictures through the processor's memory"))

    def faces(self) -> list:
        """The triangles of the scene in the world: (path, a, b, c)."""
        from pxr import Usd, UsdGeom
        found = []
        for prim in self.model.stage.Traverse():
            mesh = UsdGeom.Mesh(prim)
            if not mesh:
                continue
            world = UsdGeom.Xformable(prim).ComputeLocalToWorldTransform(Usd.TimeCode.Default())
            points, corners = [world.Transform(p) for p in mesh.GetPointsAttr().Get()], list(mesh.GetFaceVertexIndicesAttr().Get())
            for count in mesh.GetFaceVertexCountsAttr().Get():
                face, corners = corners[:count], corners[count:]
                found += [(str(prim.GetPath()), points[face[0]], points[face[i]], points[face[i + 1]]) for i in range(1, count - 1)]
        return found

    def objects(self, grid: int = 48) -> list:
        """The prim behind each cell of a grid over the view, found with rays and without the renderer."""
        from pxr import Gf
        faces, (width, height), found = self.faces(), self.view.GetPhysicalWindowSize(), []
        for y in range(grid):
            for x in range(grid):
                _, frustum = self.view.computePickFrustum((x + 0.5) * width / grid, (y + 0.5) * height / grid)
                ray, best = frustum.ComputePickRay(Gf.Vec2d(0, 0)), (float("inf"), "")
                for path, a, b, c in faces:
                    hit = ray.Intersect(a, b, c)
                    if hit[0] and 0 < hit[1] < best[0]:
                        best = (hit[1], path)
                found.append(best[1])
        return found

    def step_click(self):
        grid = 48
        yield from self.ready()
        yield from self.move(1.5)
        yield from self.wait(0.3)
        # The view after a short move is the one after a longer one: the circle ends where it began.
        seen = self.objects(grid)
        places = {}
        for y in range(2, grid - 2):
            for x in range(2, grid - 2):
                around = {seen[v * grid + u] for v in range(y - 2, y + 3) for u in range(x - 2, x + 3)}
                if around != {""} and len(around) == 1:
                    places.setdefault(seen[y * grid + x], []).append((x, y))
        ratio, (width, height) = self.view.devicePixelRatioF(), self.view.GetPhysicalWindowSize()

        def click(path):
            x, y = places[path][len(places[path]) // 2]
            at = (x + 0.5) * width / grid / ratio, (y + 0.5) * height / grid / ratio
            self.mouse("down", *at, False)
            self.mouse("up", *at, False)
            got = [str(p) for p in self.model.selection.getPrimPaths()]
            self.facts.setdefault("clicks", []).append(f"{path.split('/')[-1]}: {', '.join(p.split('/')[-1] for p in got)}")
            if got != [path]:
                self.problems.append(f"a click on {path} selected {', '.join(got)}")

        wanted = [p for p in sorted(places, key=lambda p: len(places[p])) if len(places[p]) > 3]
        if len(wanted) < 3:
            raise RuntimeError(f"only {len(wanted)} objects are large enough to click")
        camera = self.model.viewSettings.freeCamera
        view = camera.rotTheta, camera.rotPhi
        for _ in range(3):
            yield from self.move(1.5)
            camera.rotTheta, camera.rotPhi = view
            yield from self.shown()
            for path in wanted[:3]:  # right after the stop, on its first preview
                click(path)
            yield from self.wait(0.6)
            yield from self.frame()
            for path in reversed(wanted[:4]):  # while the picture refines
                click(path)
                yield from self.frame()
        self.check_path("click")
        # The highlight must lie on the object, in a preview on the card too.
        target = max(wanted, key=lambda p: ("Object_6" in p or "Object_7" in p, len(places[p])))
        self.model.selection.setPrimPath(target)
        camera.Tumble(6, 0)
        yield from self.frame()
        marked, from_card, final = yield from self.preview("selected-card", True)
        self.model.selection.clearPrims()
        plain, _, plain_final = yield from self.preview("not-selected-card", True)
        if not (final and plain_final):  # other light would count as highlight
            self.cannot("this computer is too slow to compare previews with and without the highlight")
            return
        now, both, either = self.objects(grid), 0, 0
        for y in range(grid):
            for x in range(grid):
                i = (int((y + 0.5) * height / grid) * marked.width + int((x + 0.5) * width / grid)) * 3
                lit = sum(abs(a - b) for a, b in zip(marked.data[i:i + 3], plain.data[i:i + 3])) > 12
                is_it = now[y * grid + x] == target
                both, either = both + (lit and is_it), either + (lit or is_it)
        self.facts["highlight on the object"] = f"{both / max(1, either):.0%}, from the card: {from_card}"
        if both < 0.8 * either:
            self.problems.append(f"the highlight covers its object only to {both / max(1, either):.0%}")

    def step_resize(self):
        from pxr.Usdviewq.qt import QtWidgets
        yield from self.ready()
        yield from self.move(1)
        self.check_path("before")
        # The whole window again, as a person changes it.
        self.view._physicalWindowSize = None
        self.view.setMinimumSize(0, 0)
        self.view.setMaximumSize(16777215, 16777215)
        screen, sizes = self.window.screen().availableGeometry(), set()
        width, height = min(1000, screen.width() - 80), min(700, screen.height() - 80)
        start, black = time.monotonic(), 0
        while (t := time.monotonic() - start) < 10:
            part = abs((t % 4) / 2 - 1)
            self.window.resize(int(width * (0.7 + 0.3 * part)), int(height * (0.75 + 0.25 * part)))
            yield from self.frame()
            sizes.add(self.view.GetPhysicalWindowSize())
            yield from self.wait(0.01)
            if len(sizes) % 10 == 0:
                black += empty(self.grab()) != ""
        self.facts["sizes"], self.facts["empty pictures in the change"] = len(sizes), black
        if len(sizes) < 5:
            self.notes.append("this desktop did not let the window change its size")
        self.window.resize(width, height)
        yield from self.wait(0.5)
        yield from self.move(2)
        self.check_path("after")
        yield from self.check_view("resized")
        self.window.showMaximized()
        yield from self.wait(1)
        yield from self.move(3)
        self.check_path("maximised")
        size = self.view.GetPhysicalWindowSize()
        # A still preview has at most 1024 pixels: on a large window both ways magnify it.
        yield from self.check_view("maximised")
        self.window.showNormal()
        yield from self.wait(1)
        yield from self.move(2)
        self.check_path("restored")
        yield from self.check_view("restored")
        self.notes.append(f"viewport of the maximised window: {int(size[0])}x{int(size[1])}")
        QtWidgets.QApplication.processEvents()

    def step_switch(self):
        yield from self.ready()
        yield from self.move(1.5)
        self.check_path("start")
        for turn, renderer in enumerate((STORM, PRISM, STORM, PRISM)):
            if not self.view.SetRendererPlugin(renderer):
                self.problems.append(f"usdview could not change to {renderer}")
                return
            if renderer == PRISM:
                self.configure()
            yield from self.move(2)
            yield from self.settle()
            picture = self.grab(f"renderer-{turn + 1}-{'storm' if renderer == STORM else 'prismrt'}")
            if renderer == PRISM:
                self.check_path(f"renderer {turn + 1}")
                if nothing := empty(picture):
                    self.problems.append(f"PrismRT after Storm: {nothing}")
            elif nothing := empty(picture):
                self.notes.append(f"Storm (not ours): {nothing}")
        there = list(self.view.GetRendererAovs())
        for output in ("depth", "primId", "color"):
            if output not in there:
                self.notes.append(f"usdview has no output {output}")
                continue
            before = self.stats()["presentationTextures"]
            if not self.view.SetRendererAov(output):
                self.problems.append(f"usdview could not show {output}")
                continue
            yield from self.move(2)
            yield from self.settle()
            self.grab(f"output-{output}")
            self.facts[f"textures with {output}"] = self.stats()["presentationTextures"] - before
        if self.check_path("colour again") and not self.facts.get("textures with color"):
            self.problems.append("after another output, the colour does not come from the card any more")
        yield from self.check_view("colour-again")

    def step_setting(self):
        yield from self.ready()
        yield from self.move(1.5)
        self.check_path("on")
        self.view.SetRendererSetting("prism:hydra:gpuPresentation", False)
        yield from self.move(2)
        s = self.stats()
        self.facts["line off"] = self.line()
        if s["presentationPath"] != "host":
            self.problems.append(f"turned off, the path is still {s['presentationPath']}")
        if not dict(s["presentationNoTextures"]).get("the setting is off"):
            self.problems.append("turned off, PrismRT does not count the setting as the reason")
        off = s["presentationTextures"]
        self.view.SetRendererSetting("prism:hydra:gpuPresentation", True)
        yield from self.move(2)
        if self.check_path("on again") and self.stats()["presentationTextures"] <= off:
            self.problems.append("turned on again, no picture came from the card")
        yield from self.check_view("on-again")

    def step_minimise(self):
        yield from self.ready()
        yield from self.move(2, release=False)
        self.window.showMinimized()
        yield from self.wait(1)
        self.facts["minimised"] = self.window.isMinimized()
        yield from self.wait(9)
        self.window.showNormal()
        yield from self.wait(1)
        self.mouse("up", self.view.width() / 2, self.view.height() / 2, True)
        if not self.facts["minimised"]:
            self.notes.append("this desktop did not minimise the window")
        yield from self.move(2)
        self.check_path("after")
        yield from self.check_view("after-minimising")

    def step_two(self):
        yield from self.ready()
        me, other = self.request["number"], self.out.parent / f"two-{3 - self.request['number']}"
        (self.out / "ready").write_text("")
        end = time.monotonic() + 120 * self.request["slow"]
        while not (other / "ready").exists():
            if time.monotonic() > end:
                raise TimeoutError("the other window did not come")
            yield
        turns = time.monotonic() + 16
        while time.monotonic() < turns:
            if int(time.time() / 2) % 2 == me - 1:  # each moves for two seconds
                yield from self.move(1.5)
            yield from self.wait(0.05)
        s = self.stats()
        late = "were late" in s.get("presentationFallbackReason", "")  # allowed with two programs on one card
        if late:
            self.facts["line together"] = self.line()
            self.notes.append(f"pictures through the processor's memory: {s['presentationFallbackReason']}")
        else:
            self.check_path("together")
        yield from self.check_view("together")
        (self.out / "done").write_text("")
        end = time.monotonic() + 60
        while not (other / "done").exists() and time.monotonic() < end:  # both stay open to the end
            yield from self.frame()
            yield from self.wait(0.05)

    def step_long(self):
        yield from self.ready()
        length, start, samples, turn = 60 * self.request["minutes"], time.monotonic(), [], 0
        # The first numbers do not count: PrismRT still fills its caches. A slow computer moves longer, for enough of the others.
        warm = lambda: [s for s in samples if s[0] >= min(60, length / 3)]
        while (t := time.monotonic() - start) < length or (len(warm()) < NUMBERS and t < length + 120 * max(1, self.request["slow"])):
            yield from self.move(5)
            turn += 1
            if turn % 3 == 0:
                self.view.SetPhysicalWindowSize(400, 300)
                yield from self.move(1)
                self.view.SetPhysicalWindowSize(SIZE, SIZE)
            yield from self.settle(60)  # each number is of the same state: a finished picture of one size
            handles, memory = resources()
            samples.append((time.monotonic() - start, handles, memory))
            self.facts["handles and MiB"] = [f"{t:.0f} s: {h}, {m:.0f}" for t, h, m in samples]
            self.save()
        self.check_path("long move")
        numbers, minutes = warm(), (time.monotonic() - start) / 60
        if len(numbers) < NUMBERS:
            self.cannot(f"this computer is too slow to see whether memory grows: {len(numbers)} numbers in {minutes:.1f} minutes, "
                        f"and it takes {NUMBERS}")
        else:
            handles = middle(s[1] for s in numbers[-3:]) - middle(s[1] for s in numbers[:3])
            memory = middle(s[2] for s in numbers[-3:]) - middle(s[2] for s in numbers[:3])
            what = "handles" if WINDOWS else "open files"
            self.notes.append(f"{minutes:.1f} minutes: {what} {handles:+.0f}, memory {memory:+.0f} MB")
            if handles > MORE_HANDLES:
                self.problems.append(f"{handles:.0f} more {what} after the long move")
            if memory > MORE_MIB:
                self.problems.append(f"{memory:.0f} MB more memory after the long move")
        yield from self.check_view("after-long-move")

    def step_close_moving(self):
        yield from self.ready()
        yield from self.move(3, release=False)
        self.check_path("move")
        self.close(self.window.close)
        yield

    def step_close_early(self):
        done = self.stats().get("completedSamples", 0)
        self.facts["passes before closing"] = done
        self.close(self.window.close)
        yield

    def step_quit(self):
        yield from self.ready()
        yield from self.move(2)
        yield from self.settle()
        self.check_path("move")
        self.close(self.controller._ui.actionQuit.trigger)
        yield

    def step_own(self):
        """PrismRT's own tasks, as usdview.bat has them."""
        self.counted = "presentationCardCopies"
        yield from self.ready()
        yield from self.move(3)
        self.check_path("own tasks")
        self.model.viewSettings.cameraPrim = self.model.stage.GetPrimAtPath(CAMERA)
        yield from self.settle()
        self.problems += box_problems(self.grab("own-tasks"))

    def step_lost(self):
        """PrismRT itself pretends that the graphics card is gone after some passes."""
        end = time.monotonic() + 200 * self.request["slow"]
        yield from self.until(lambda: self.view.GetCurrentRendererId() == PRISM, 60, "usdview's renderer")
        self.configure()
        self.view.SetPhysicalWindowSize(SIZE, SIZE)
        while not str(self.stats().get("prismDevice", "")).lower().startswith("cpu"):
            if time.monotonic() > end:
                raise TimeoutError("PrismRT did not go on with the processor after the card was lost")
            yield from self.move(2)
            yield from self.wait(0.3)
        self.facts["device after the loss"] = self.stats()["prismDevice"]
        yield from self.move(3)
        self.facts["line lost"] = self.line()
        if self.stats()["presentationPath"] != "host":
            self.problems.append(f"without the card, the path is still {self.stats()['presentationPath']}")
        self.model.viewSettings.cameraPrim = self.model.stage.GetPrimAtPath(CAMERA)
        yield from self.settle(120)
        self.problems += box_problems(self.grab("after-the-loss"))

    # ---- Running a step ----

    def close(self, how) -> None:
        if not self.closing:
            self.closing = True
            self.save(closed=time.time())
            how()

    def run(self) -> None:
        program = self.request["program"]
        sys.argv[0], sys.path[0] = program, os.path.dirname(program)
        self.alive(force=True)
        from pxr import Usdviewq
        from pxr.Usdviewq.qt import QtCore, QtWidgets
        from pxr.Usdviewq.stageView import StageView

        paint = StageView.paintGL

        def count(view):
            paint(view)
            self.paints += 1

        StageView.paintGL = count
        run_window = Usdviewq.Launcher.LaunchProcess
        limit = self.request["limit"]

        def launch(launcher, arguments, app, controller):
            self.attach(controller)
            script = getattr(self, f"step_{self.request['step']}")()
            timer = QtCore.QTimer()
            busy = [False]

            def tick():
                if busy[0] or self.closing:  # processEvents inside a draw
                    return
                busy[0] = True
                try:
                    self.alive()
                    if (self.out / "close").exists():
                        self.problems.append("it took too long and was closed")
                    elif time.monotonic() - self.started > limit:
                        self.problems.append(f"it was not finished after {limit:.0f} seconds")
                    else:
                        next(script)
                        return
                except StopIteration:
                    pass
                except NotPossible as error:
                    self.cannot(str(error))
                except Exception as error:
                    self.facts["where this check failed"] = traceback.format_exc()  # not printed: that would read as an error of PrismRT
                    self.problems.append(f"{type(error).__name__}: {error}")
                finally:
                    busy[0] = False
                timer.stop()
                if self.forced:
                    self.facts["drawn without the window on the screen"] = f"{self.forced} of {self.paints} pictures"
                self.facts.setdefault("line at the end", self.line())
                self.close(self.window.close)

            timer.timeout.connect(tick)
            timer.start(4)
            # close_early asks for the first event of the window.
            run_window(launcher, arguments, app, controller)
            timer.stop()
            self.closing = True
            self.alive(drawing=controller._stageView is not None and controller._stageView._renderer is not None, force=True)
            QtWidgets.QApplication.closeAllWindows()

        Usdviewq.Launcher.LaunchProcess = launch
        runpy.run_path(program, run_name="__main__")
        self.save(ended=time.time())


# ---- Outside: starting the programs ----

BAD_LINES = re.compile(r"Traceback \(most recent call last\)|\b(Coding|Runtime|Fatal) Error\b|encountered an error while rendering|"
                       r"Segmentation fault|Bus error|Abort trap|OpenGL error|terminate called|Assertion failed", re.IGNORECASE)


class Step(NamedTuple):
    name: str     # step_<name>
    title: str
    numbers: str  # of the steps in the review
    limit: float  # seconds
    env: dict = {}
    copies: int = 1


def steps(minutes: float) -> list[Step]:
    return [Step("move", "Move, stop and move again", "3", 480),
            Step("click", "Click on objects", "6", 180),
            Step("resize", "Change the size of the window", "7", 240),
            Step("switch", "Other renderer, other output", "8", 240),
            Step("setting", "Turn it off and on", "9", 150),
            Step("minimise", "Minimise the window", "10", 150),
            Step("two", "Two usdviews at the same time", "11", 240, copies=2),
            Step("close_moving", "Close the window in a move", "13", 150),
            Step("close_early", "Close it before the first picture", "13", 150),
            Step("quit", "Quit with the menu", "13", 150),
            Step("own", "PrismRT's own tasks, as in usdview.bat", "-", 150, {"PRISM_HYDRA_NATIVE_TASKS": "1"}),
            Step("lost", "The graphics card is lost (only pretended)", "14", 300,
                 {"PRISM_GPU_SIMULATE_DEVICE_LOST": "25", "PRISM_GPU_STRICT": "0"}),
            Step("long", f"Move for {minutes:g} minutes", "12", 60 * minutes + 360)]


class Names:
    """Takes the names of the person and of the computer out of a text."""

    def __init__(self):
        homes = {str(Path.home()), os.environ.get("USERPROFILE", ""), os.environ.get("HOME", "")} - {"", "/", "/root"}
        self.homes = sorted({form for home in homes for form in (home, home.replace("\\", "/"), home.replace("\\", "\\\\"))}, key=len, reverse=True)
        names = {os.environ.get(n, "") for n in ("USERNAME", "USER", "LOGNAME", "COMPUTERNAME", "USERDOMAIN", "USERDNSDOMAIN")}
        host = socket.gethostname()
        names |= {host, host.split(".")[0], Path.home().name}
        self.names = sorted((n for n in names if len(n) >= 2 and n.lower() not in ("root", "users", "prism", "prismrt")), key=len, reverse=True)

    def hide(self, text: str) -> str:
        for home in self.homes:
            text = re.sub(re.escape(home), "<home>", text, flags=re.IGNORECASE)
        for name in self.names:
            text = re.sub(r"(?<!\w)" + re.escape(name) + r"(?!\w)", "<name>", text, flags=re.IGNORECASE)
        return text


def clean_environment(cache: str | None) -> dict:
    """What a new user's session has, without settings of this computer."""
    keep = ("SystemRoot", "SystemDrive", "windir", "ComSpec", "PATHEXT", "TEMP", "TMP", "LOCALAPPDATA", "APPDATA", "USERPROFILE",
            "ProgramData", "ProgramFiles", "NUMBER_OF_PROCESSORS", "USERNAME") if WINDOWS else (
            "USER", "LOGNAME", "HOME", "TMPDIR", "DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "XDG_RUNTIME_DIR", "XDG_SESSION_TYPE",
            "XDG_CURRENT_DESKTOP", "DBUS_SESSION_BUS_ADDRESS")
    env = {"LANG": "C.UTF-8", **{name: os.environ[name] for name in keep if name in os.environ}}
    root = os.environ.get("SystemRoot", "")
    env["PATH"] = f"{root}\\System32;{root}" if WINDOWS else "/usr/bin:/bin"
    env.update(PRISM_HYDRA_NATIVE_TASKS="0", PXR_USDVIEW_SUPPRESS_STATE_SAVING="1", PYTHONUNBUFFERED="1")
    if cache:
        env["PRISM_CACHE_DIR"] = cache
    return env


class Program:
    """One usdview, with this file inside, started by the package's own launcher."""

    def __init__(self, package: Path, folder: Path, step: Step, number: int, env: dict, minutes: float, slow: float,
                 expect: str):
        self.folder, self.step, self.left, self.handle = folder, step, "", None
        folder.mkdir(parents=True)
        launcher, program = self.launcher(package)
        request = {"step": step.name, "program": str(program), "out": str(folder), "number": number, "minutes": minutes,
                   "limit": step.limit - 30, "samples": 16 if step.name == "lost" or slow > 1 else 64, "slow": slow, "expect": expect}
        env = {**env, **step.env, "FAST_PATH_REQUEST": json.dumps(request), "FAST_PATH_PACKAGE": str(package),
               "FAST_PATH_SCRIPT": str(Path(__file__).resolve())}
        command: list[str] | str = [str(launcher), "--defaultsettings"]
        if WINDOWS:  # quotes around every part: cmd reads an & outside of them as the end of the command
            quoted = " ".join(f'"{part}"' for part in command)
            command = f'"{env["ComSpec"]}" /d /s /c "{quoted}"'
        self.process = subprocess.Popen(command, env=env, cwd=folder, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW if WINDOWS else 0)
        self.pieces: list[bytes] = []
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()
        self.ended = 0.0

    def launcher(self, package: Path) -> tuple[Path, Path]:
        """A copy of the package's launcher that runs this file in the place of usdview, and usdview's own file."""
        original = package / ("usdview.bat" if WINDOWS else "usdview.sh")
        text = original.read_text(encoding="utf-8")
        program = "%PRISM_PKG%usdview.py" if WINDOWS else "$PRISM_PKG/usd/bin/usdview"
        own_place = "%~dp0" if WINDOWS else "${BASH_SOURCE[0]}"
        if program not in text or own_place not in text:
            raise ValueError(f"{original.name} is not the one this check knows")
        text = text.replace(own_place, "%FAST_PATH_PACKAGE%\\" if WINDOWS else "$FAST_PATH_PACKAGE/usdview.sh")
        text = text.replace(program, "%FAST_PATH_SCRIPT%" if WINDOWS else "$FAST_PATH_SCRIPT")
        copy = self.folder / original.name
        copy.write_bytes(text.replace("\r\n", "\n").replace("\n", "\r\n" if WINDOWS else "\n").encode("utf-8"))
        copy.chmod(0o755)
        return copy, package / ("usdview.py" if WINDOWS else "usd/bin/usdview")

    def read(self) -> None:
        while piece := self.process.stdout.read1(65536):
            self.pieces.append(piece)

    def told(self, name: str) -> dict:
        try:
            return json.loads((self.folder / name).read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return {}

    def running(self) -> bool:
        if self.process.poll() is None:
            if WINDOWS and self.handle is None and (pid := self.told("state.json").get("pid")):
                self.handle = self.open_process(pid)  # from now on the number cannot become another program's
            return True
        self.ended = self.ended or time.time()
        return False

    # Ending.
    @staticmethod
    def kernel():
        import ctypes
        from ctypes import wintypes
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.OpenProcess.argtypes, kernel.OpenProcess.restype = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD), wintypes.HANDLE
        kernel.TerminateProcess.argtypes = wintypes.HANDLE, wintypes.UINT
        kernel.GetProcessId.argtypes, kernel.GetProcessId.restype = (wintypes.HANDLE,), wintypes.DWORD
        return kernel

    def open_process(self, pid: int):
        return self.kernel().OpenProcess(0x0001 | 0x1000, False, pid) or None  # PROCESS_TERMINATE, QUERY_LIMITED_INFORMATION

    def ask_to_close(self) -> None:
        (self.folder / "close").write_text("")  # the timer inside looks for it

    def close_windows(self) -> None:
        """Windows: what the button at the corner of the window does, for a window whose timer does not answer."""
        if not (WINDOWS and self.handle):
            return
        import ctypes
        from ctypes import wintypes
        user, pid = ctypes.WinDLL("user32"), self.kernel().GetProcessId(self.handle)
        kind = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        user.EnumWindows.argtypes = kind, wintypes.LPARAM
        user.GetWindowThreadProcessId.argtypes = wintypes.HWND, ctypes.POINTER(wintypes.DWORD)
        user.IsWindowVisible.argtypes = (wintypes.HWND,)
        user.PostMessageW.argtypes = wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM

        def each(window, _):
            owner = wintypes.DWORD()
            user.GetWindowThreadProcessId(window, ctypes.byref(owner))
            if owner.value == pid and user.IsWindowVisible(window):
                user.PostMessageW(window, 0x0010, 0, 0)  # WM_CLOSE
            return True

        user.EnumWindows(kind(each), 0)

    def end_by_force(self) -> None:
        if WINDOWS:
            if self.handle:
                self.kernel().TerminateProcess(self.handle, 1)
        else:  # the launcher has become usdview
            self.process.terminate()

    # The result.
    def output(self) -> str:
        self.reader.join(2)
        return b"".join(self.pieces).decode("utf-8", "replace")

    def result(self) -> tuple[str, list[str], dict]:
        """`ok`, `problem` or `not possible here`, the lines that say why, and the facts."""
        told, code, output = self.told("result.json"), self.process.poll(), self.output()
        problems, facts = list(told.get("problems", [])), dict(told.get("facts", {}))
        if not told:
            problems.append("usdview did not start or ended without a result")
        if self.left:
            problems.append(self.left)
        elif code:
            problems.append(f"usdview crashed ({f'exit code {code & 0xffffffff:#x}' if WINDOWS else f'signal {-code}'})"
                            if code < 0 or code > 255 else f"usdview failed (exit code {code})")
        if self.ended and "closed" in facts:
            seconds = self.ended - facts["closed"]
            facts["seconds to quit"] = round(seconds, 1)
            if seconds > QUIT_SECONDS and not self.left:
                problems.append(f"usdview needed {seconds:.0f} seconds to go after its window was closed (at most {QUIT_SECONDS})")
        bad = dict.fromkeys(line.strip() for line in output.splitlines() if BAD_LINES.search(line))
        problems += [f"its output says: {line[:200]}" for line in list(bad)[:3]]
        notes = list(told.get("notes", []))
        if self.step.name in ("close_moving", "close_early", "quit") and "seconds to quit" in facts:
            notes.append(f"gone after {facts['seconds to quit']} seconds")
        if problems:
            return "problem", problems + notes, facts
        if "not_possible" in facts:
            return "not possible here", [facts["not_possible"]], facts
        return "ok", notes, facts


def answer(question: str, seconds: float) -> bool:
    """A yes of the person at the keyboard; no without one."""
    if not (WINDOWS and sys.stdin and sys.stdin.isatty()):
        return False
    import msvcrt
    print(f"\n{question}\nType j or y for yes, n for no (no answer in {seconds:.0f} seconds is a no): ", end="", flush=True)
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if msvcrt.kbhit():
            key = msvcrt.getwch().lower()
            if key in "yjsn":
                print(key)
                return key != "n"
        time.sleep(0.1)
    print("no")
    return False


def wait_for(programs: list[Program], seconds: float) -> bool:
    """True when all have ended."""
    end = time.monotonic() + seconds
    while True:
        waiting = [p for p in programs if p.running()]
        if not waiting:
            return True
        if time.monotonic() > end:
            return False
        time.sleep(0.1)


def finish(programs: list[Program], limit: float, unattended: bool) -> None:
    """Waits for the programs, and ends them only as the text at the top says."""
    try:
        if wait_for(programs, limit):
            return
    except KeyboardInterrupt:
        print("\nStopping: the open windows are being closed.", flush=True)
        end_politely(programs, unattended)
        raise
    end_politely(programs, unattended)


def end_politely(programs: list[Program], unattended: bool) -> None:
    for program in programs:
        program.ask_to_close()
    if wait_for(programs, 20):
        return
    for program in programs:
        if program.running():
            program.close_windows()
    if wait_for(programs, 20):
        return
    for program in programs:
        if not program.running():
            continue
        draws = program.told("state.json").get("drawing", True)
        if not draws or (not unattended and answer("The usdview of this step does not answer. End it? It is safe when its picture "
                                                   "does not change any more.", 60)):
            program.end_by_force()
            if wait_for([program], 15):
                program.left = "usdview did not end by itself and was ended by force"
                continue
        program.left = f"usdview does not answer and is left open (process {program.process.pid})"


def find_package(given: Path | None) -> Path:
    if given:
        found = [given.resolve()]
    else:
        here = Path(__file__).resolve().parent
        found = [p for pattern in ("*", "*/*") for p in sorted(here.glob(pattern)) if (p / SCENE).is_file()]
        if not found:
            raise ValueError(f"There is no unpacked PrismRT package in {here}")
        if len(found) > 1:
            raise ValueError("There is more than one package here. Name one: " + ", ".join(p.name for p in found))
    launcher = "usdview.bat" if WINDOWS else "usdview.sh"
    if not (found[0] / SCENE).is_file() or not (found[0] / launcher).is_file():
        raise ValueError(f"{found[0]} is not an unpacked PrismRT package with usdview")
    return found[0]


def table(rows: list[tuple[Step, str, list[str]]]) -> str:
    wide = max(len(step.title) for step, _, _ in rows)
    lines = []
    for step, result, details in rows:
        first = f"{step.title:{wide}}  {result}"
        if result == "not possible here":
            first += f": {details[0]}"
        elif result == "ok" and details:
            first += f"  ({'; '.join(details)})"
        lines.append(first)
        if result == "problem":
            lines += [f"{'':{wide}}    - {line}" for line in details]
    return "\n".join(lines)


def main() -> int:
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(errors="replace")
    parser = argparse.ArgumentParser(description="Checks that PrismRT's previews stay on the graphics card in usdview.")
    parser.add_argument("package", type=Path, nargs="?", help="folder of the unpacked package (default: the only one beside this file)")
    parser.add_argument("--only", action="append", metavar="NAME", help="only this step; repeat for more")
    parser.add_argument("--minutes", type=float, default=3, help="how long the long move is (default 3)")
    parser.add_argument("--out", type=Path, help="new folder for the logs and pictures")
    parser.add_argument("--cache", help="folder for PrismRT's cache (default: the user's own)")
    parser.add_argument("--unattended", action="store_true", help="ask nothing")
    parser.add_argument("--expect", choices=("gpu", "host"), default="gpu", help="where the previews must be (default gpu)")
    parser.add_argument("--env", action="append", default=[], metavar="NAME=VALUE", help="a variable for usdview; repeat for more")
    parser.add_argument("--slow", type=float, default=1, metavar="N", help="N times the time limits, and fewer passes")
    parser.add_argument("--list", action="store_true", help="show the names of the steps")
    args = parser.parse_args()
    every = [s._replace(limit=s.limit * max(1, args.slow)) for s in steps(args.minutes)]
    if args.list:
        print("\n".join(f"{s.name:14} {s.title}" for s in every))
        return 0
    if unknown := set(args.only or []) - {s.name for s in every}:
        parser.error(f"no such step: {', '.join(sorted(unknown))} (--list shows them)")
    if args.minutes < 2:
        parser.error("--minutes: at least 2")
    try:
        package = find_package(args.package)
    except ValueError as error:
        print(error)
        return 2
    chosen = [s for s in every if not args.only or s.name in args.only]
    out = (args.out or Path(__file__).resolve().parent / f"fast-path-{datetime.datetime.now():%Y%m%d-%H%M%S}").resolve()
    out.mkdir(parents=True, exist_ok=False)
    names, env = Names(), {**clean_environment(args.cache), **dict(pair.split("=", 1) for pair in args.env)}

    print(f"{len(chosen)} steps, about {round(sum(35 + 60 * args.minutes * (s.name == 'long') for s in chosen) / 60) or 1} minutes. "
          "Windows open and close by themselves. Please don't touch the mouse or the keyboard.\n", flush=True)
    rows, facts, stopped, first = [], {}, "", {}
    for number, step in enumerate(chosen, 1):
        print(f"{number:2} of {len(chosen)}  {step.title} ...", end=" ", flush=True)
        if stopped:
            rows.append((step, "not possible here", [stopped]))
            print("not possible here")
            continue
        folders = [out / (step.name if step.copies == 1 else f"{step.name}-{n}") for n in range(1, step.copies + 1)]
        programs, interrupted = [], False
        try:
            for n, folder in enumerate(folders, 1):
                programs.append(Program(package, folder, step, n, env, args.minutes, args.slow, args.expect))
            finish(programs, step.limit, args.unattended)
        except KeyboardInterrupt:
            interrupted = True
        except (OSError, ValueError) as error:
            rows.append((step, "problem", [names.hide(f"usdview did not start: {error}")]))
            print("problem")
            finish(programs, 1, args.unattended)
            continue
        results = []
        for program in programs:
            results.append(program.result())
            facts[program.folder.name] = results[-1][2]
            (program.folder / "output.txt").write_text(names.hide(program.output()), encoding="utf-8")
            for name in ("result.json", "state.json"):  # what the programs wrote themselves
                if (program.folder / name).is_file():
                    text = (program.folder / name).read_text(encoding="utf-8")
                    (program.folder / name).write_text(names.hide(text), encoding="utf-8")
            for name in ("usdview.bat", "usdview.sh", "ready", "done", "close"):
                (program.folder / name).unlink(missing_ok=True)
        order = ("problem", "not possible here", "ok")
        result = min((r[0] for r in results), key=order.index)
        details = [names.hide(line) for line in dict.fromkeys(line for r in results if r[0] == result for line in r[1])]
        rows.append((step, result, details))
        print(result, flush=True)
        first = first or results[0][2]
        if interrupted:
            stopped = "the check was stopped"
        elif any(p.left and p.running() for p in programs):
            stopped = "a usdview of an earlier step is still open"
        elif result == "not possible here" and details[0].startswith(NO_USE):
            stopped = details[0]

    problems = sum(r == "problem" for _, r, _ in rows)
    done = sum(r == "ok" for _, r, _ in rows)
    head = [f"PrismRT {first.get('version', '(unknown version)')}", f"PrismRT draws on: {first.get('device', 'unknown')}",
            f"usdview draws on: {first.get('opengl', 'unknown')}", ""]
    end = ["", f"{done} ok, {problems} problem{'s' * (problems != 1)}, {len(rows) - done - problems} not possible here"]
    text = names.hide("\n".join(head) + table(rows) + "\n" + "\n".join(end)) + "\n"
    (out / "table.txt").write_text(text, encoding="utf-8")
    (out / "facts.json").write_text(names.hide(json.dumps(facts, indent=2, ensure_ascii=False)) + "\n", encoding="utf-8")
    print("\n" + text)
    print(f"Logs and pictures are in the folder {out.name}. collect.ps1 takes them along." if WINDOWS else f"Logs and pictures: {out}")
    return 1 if problems else 0 if done else 2


if __name__ == "__main__":
    if "FAST_PATH_REQUEST" in os.environ:
        Inside(json.loads(os.environ.pop("FAST_PATH_REQUEST"))).run()
    else:
        sys.exit(main())
