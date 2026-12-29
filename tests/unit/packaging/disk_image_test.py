#!/usr/bin/env python3
"""Tests the disk image of PrismRT Viewer (tools/disk_image.py): the Finder's file of the window is read back by a
reader of its own, and the background fits the window. On macOS it also makes an image of a small app, attaches it
without a window and lets the system find the background.

usage: disk_image_test.py
"""

import ctypes
import os
import plistlib
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import disk_image  # noqa: E402

errors = []
APP = "PrismRT Viewer.app"


def check(condition, message):
    if not condition:
        errors.append(message)


def read_store(data):
    """The records of a .DS_Store, by file and code, found as the Finder finds them: from the list of blocks."""
    assert data[:8] == b"\0\0\0\1Bud1"
    start, size, again = struct.unpack(">III", data[8:20])
    assert start == again
    listing = data[4 + start:4 + start + size]
    count = struct.unpack(">I", listing[:4])[0]
    blocks = struct.unpack(f">{count}I", listing[8:8 + 4 * count])
    place = 8 + 4 * 256
    assert struct.unpack(">I", listing[place:place + 4])[0] == 1 and listing[place + 4:place + 9] == b"\x04DSDB"
    head = struct.unpack(">I", listing[place + 9:place + 13])[0]
    place += 13
    spans = [(0, 32)] + [(block & ~31, 1 << (block & 31)) for block in blocks]
    for power in range(32):
        free = struct.unpack(">I", listing[place:place + 4])[0]
        offsets = struct.unpack(f">{free}I", listing[place + 4:place + 4 + 4 * free])
        spans += [(offset, 1 << power) for offset in offsets]
        place += 4 + 4 * free
    # Used and free blocks cover everything once.
    end = 0
    for offset, length in sorted(spans):
        check(offset == end, f".DS_Store: a block at {offset}, expected at {end}")
        end = offset + length
    check(end == 1 << 31, f".DS_Store: the blocks end at {end}")

    def block(number):
        offset, length = blocks[number] & ~31, 1 << (blocks[number] & 31)
        assert len(data) >= 4 + offset + length, "a block is cut off"
        return data[4 + offset:4 + offset + length]

    leaf_number, levels, total, nodes, _ = struct.unpack(">5I", block(head)[:20])
    leaf = block(leaf_number)
    assert (levels, nodes) == (0, 1) and struct.unpack(">II", leaf[:8]) == (0, total)
    records, place = [], 8
    for _ in range(total):
        length = struct.unpack(">I", leaf[place:place + 4])[0]
        name = leaf[place + 4:place + 4 + 2 * length].decode("utf-16-be")
        place += 4 + 2 * length
        code, kind = leaf[place:place + 4], leaf[place + 4:place + 8]
        place += 8
        size = 4
        if kind == b"blob":
            size = struct.unpack(">I", leaf[place:place + 4])[0]
            place += 4
        records.append(((name, code.decode()), leaf[place:place + size]))
        place += size
    names = [(name.lower(), code) for (name, code), _ in records]
    check(names == sorted(names), ".DS_Store: the records are not sorted")
    return dict(records)


def check_window(store, volume):
    window, icons = plistlib.loads(store[".", "bwsp"]), plistlib.loads(store[".", "icvp"])
    left, top, width, height = disk_image.WINDOW
    check(window["WindowBounds"] == f"{{{{{left}, {top}}}, {{{width}, {height}}}}}", f"window: {window['WindowBounds']}")
    check(not any(value for name, value in window.items() if name.startswith("Show")), "the window has bars")
    check(icons["backgroundType"] == 2 and icons["arrangeBy"] == "none", "the window has no picture or sorts its icons")
    check(volume.encode() in icons["backgroundImageAlias"] and b"/.background/background.tiff" in icons["backgroundImageAlias"],
          "the picture's reference names another file")
    check(len(icons["backgroundImageAlias"]) == struct.unpack(">H", icons["backgroundImageAlias"][4:6])[0],
          "the picture's reference has a wrong length")
    for name, place in ((APP, disk_image.APP_PLACE), ("Applications", disk_image.APPLICATIONS_PLACE)):
        check(struct.unpack(">II", store[name, "Iloc"][:8]) == place, f"{name} is on another place")
    return icons["backgroundImageAlias"]


def test_store():
    reference = disk_image.alias("PrismRT Viewer", 1.7e9, disk_image.BACKGROUND, 21, 22, 1.7e9)
    check_window(read_store(disk_image.ds_store(disk_image.window_records(APP, reference))), "PrismRT Viewer")
    # A larger tree needs a larger block.
    many = [disk_image.blob(f"file {number}", b"Iloc", bytes(16)) for number in range(200)]
    check(len(read_store(disk_image.ds_store(many))) == 200, "a store of 200 records is not read back")


def tiff_sizes(data):
    """The width and height of each picture in a TIFF file, with its dots per inch."""
    order = {b"MM": ">", b"II": "<"}[data[:2]]
    place, found = struct.unpack(order + "I", data[4:8])[0], []
    while place:
        count = struct.unpack(order + "H", data[place:place + 2])[0]
        values = {}
        for entry in range(count):
            tag, kind, _, value = struct.unpack(order + "HHI4s", data[place + 2 + 12 * entry:place + 14 + 12 * entry])
            if kind in (3, 4):
                values[tag] = struct.unpack(order + ("H" if kind == 3 else "I"), value[:2 if kind == 3 else 4])[0]
            elif kind == 5 and tag == 282:
                where = struct.unpack(order + "I", value)[0]
                values[tag] = int(struct.unpack(order + "I", data[where:where + 4])[0]
                                  / struct.unpack(order + "I", data[where + 4:where + 8])[0])
        found.append((values[256], values[257], values[282]))
        place = struct.unpack(order + "I", data[place + 2 + 12 * count:place + 6 + 12 * count])[0]
    return found


def test_artwork():
    width, height = disk_image.WINDOW[2:]
    sizes = tiff_sizes((disk_image.ARTWORK / "background.tiff").read_bytes())
    check([(w, dpi) for w, _, dpi in sizes] == [(width, 72), (2 * width, 144)], f"background: {sizes}")
    # The title bar has 28 points at least, and nothing of the window stays white.
    check(sizes[0][1] >= height - 28 and sizes[1][1] == 2 * sizes[0][1], f"background: too low for the window: {sizes}")
    # The Finder writes the names of the icons in black or in white: both need a contrast of 4.5 (WCAG 2, level AA).
    script = (disk_image.ARTWORK / "make_artwork.swift").read_text(encoding="utf-8")
    field = bytes.fromhex(re.search(r"let field = color\(0x([0-9a-f]{6})\)", script)[1])
    linear = [value / 255 / 12.92 if value <= 10 else ((value / 255 + 0.055) / 1.055) ** 2.4 for value in field]
    light = sum(part * value for part, value in zip((0.2126, 0.7152, 0.0722), linear))
    contrast = (light + 0.05) / 0.05, 1.05 / (light + 0.05)
    check(min(contrast) >= 4.5, f"background: contrast with black and white names: {contrast}")
    icon = (disk_image.ARTWORK / "prismrt-viewer.icns").read_bytes()
    kinds, place = set(), 8
    while place < len(icon):
        kind, length = struct.unpack(">4sI", icon[place:place + 8])
        kinds.add(kind)
        place += length
    # 16, 32, 128, 256 and 512 points, in single and double resolution (ic10 has 1024 pixels).
    check({b"ic07", b"ic08", b"ic09", b"ic10", b"ic11", b"ic12", b"ic13", b"ic14"} <= kinds, f"icon: only {sorted(kinds)}")


def resolved(reference):
    """The file that macOS finds for a reference in the Finder's old form."""
    core = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
    pointer, number = ctypes.c_void_p, ctypes.c_long
    for name, result, arguments in (
            ("CFDataCreate", pointer, [pointer, ctypes.c_char_p, number]),
            ("CFURLCreateBookmarkDataFromAliasRecord", pointer, [pointer, pointer]),
            ("CFURLCreateByResolvingBookmarkData", pointer, [pointer, pointer, ctypes.c_ulong] + [pointer] * 4),
            ("CFURLGetFileSystemRepresentation", ctypes.c_bool, [pointer, ctypes.c_bool, ctypes.c_char_p, number])):
        function = getattr(core, name)
        function.restype, function.argtypes = result, arguments
    data = core.CFDataCreate(None, reference, len(reference))
    bookmark = core.CFURLCreateBookmarkDataFromAliasRecord(None, data)
    # Without a question to the user and without attaching volumes.
    url = core.CFURLCreateByResolvingBookmarkData(None, bookmark, 1 << 8 | 1 << 9, None, None, None, None) if bookmark else None
    path = ctypes.create_string_buffer(1024)
    return path.value.decode() if url and core.CFURLGetFileSystemRepresentation(url, True, path, 1024) else None


def test_image():
    volume = f"Prism Test {os.getpid()}"
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        app, image, mount = base / APP, base / "é test.dmg", base / "mounted here"
        (app / "Contents/MacOS").mkdir(parents=True)
        program = app / "Contents/MacOS/prismrt-viewer"
        program.write_bytes(os.urandom(100000))
        program.chmod(0o755)
        (app / "Contents/link").symlink_to("MacOS/prismrt-viewer")
        disk_image.write(app, image, volume)
        mount.mkdir()
        attach = ["hdiutil", "attach", str(image), "-nobrowse", "-noautoopen", "-readonly", "-mountpoint", str(mount)]
        subprocess.run(attach, check=True, capture_output=True)
        try:
            names = {path.name for path in mount.iterdir()} - {".fseventsd", ".Trashes"}
            check(names == {APP, "Applications", ".background", ".VolumeIcon.icns", ".DS_Store"}, f"in the image: {names}")
            check(os.readlink(mount / "Applications") == "/Applications", "Applications leads elsewhere")
            copy = mount / APP / "Contents/MacOS/prismrt-viewer"
            check(copy.read_bytes() == program.read_bytes() and os.access(copy, os.X_OK), "the program changed")
            check(os.readlink(mount / APP / "Contents/link") == "MacOS/prismrt-viewer", "a link changed")
            flags = subprocess.run(["xattr", "-px", "com.apple.FinderInfo", str(mount)], capture_output=True, text=True).stdout
            check(bytes.fromhex(flags)[8:10] == b"\x04\x00", "the volume does not show its icon")
            reference = check_window(read_store((mount / ".DS_Store").read_bytes()), volume)
            # The path alone would do here, but not for a Finder that goes by the numbers.
            picture = mount / disk_image.BACKGROUND
            check(picture.read_bytes() == (disk_image.ARTWORK / picture.name).read_bytes(), "the picture is another one")
            kind, folder, file = reference[42:44], *(struct.unpack(">I", reference[at:at + 4])[0] for at in (46, 114))
            check((kind, folder, file) == (b"H+", picture.parent.stat().st_ino, picture.stat().st_ino),
                  f"the picture's reference: {kind}, folder {folder}, file {file}")
            found = resolved(reference)
            check(found == str(picture), f"macOS finds the picture at {found}")
        finally:
            disk_image.detach(mount)


test_store()
test_artwork()
if sys.platform == "darwin":
    test_image()
for error in errors:
    print(error)
print("disk image: " + ("FAILED" if errors else "ok"))
sys.exit(1 if errors else 0)
