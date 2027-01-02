#!/usr/bin/env python3
"""Makes the disk image that people get PrismRT Viewer for macOS in: a window with the app, a link to the Applications
folder and a background picture (tools/package/viewer/artwork). tools/package_viewer.py calls write().

The Finder keeps the look of a window in the hidden file .DS_Store of the folder. ds_store() writes that file, so that
no Finder window has to be opened while the image is made. It is a file of blocks with a tree of records, sorted by
the name of the file that they belong to; "." is the window itself.
"""

from __future__ import annotations

import os
import plistlib
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

ARTWORK = Path(__file__).resolve().parent / "package/viewer/artwork"
BACKGROUND = ".background/background.tiff"
# The window in points. The background is drawn for these places: the middles of the two icons.
WINDOW = (200, 160, 660, 452)   # with a title bar of 28 or 32 points, by the version of macOS
ICON_SIZE = 112
APP_PLACE, APPLICATIONS_PLACE = (180, 198), (480, 198)
# Seconds between the start of 1904, from which HFS+ counts, and 1970.
HFS_EPOCH = 2082844800


def record(name: str, code: bytes, kind: bytes, value: bytes) -> tuple[str, bytes, bytes]:
    encoded = name.encode("utf-16-be")
    return name, code, struct.pack(">I", len(encoded) // 2) + encoded + code + kind + value


def blob(name: str, code: bytes, value: bytes) -> tuple[str, bytes, bytes]:
    return record(name, code, b"blob", struct.pack(">I", len(value)) + value)


def ds_store(records: list[tuple[str, bytes, bytes]]) -> bytes:
    """A .DS_Store with the records in one leaf of the tree."""
    records = sorted(records, key=lambda item: (item[0].lower(), item[1]))
    leaf = struct.pack(">II", 0, len(records)) + b"".join(data for _, _, data in records)
    # Every block has the size of a power of two and starts at a multiple of it, counted from byte 4.
    width = max(12, (len(leaf) - 1).bit_length())
    blocks = ((2048, 11), (32, 5), (1 << width, width))   # the list of the blocks, the tree's head, the leaf
    head = struct.pack(">IIIII", 2, 0, len(records), 1, 4096)
    listing = struct.pack(">II", len(blocks), 0) + b"".join(struct.pack(">I", place | size) for place, size in blocks)
    listing += bytes(8 + 256 * 4 - len(listing))
    listing += struct.pack(">IB4sI", 1, 4, b"DSDB", 1)
    # The free blocks of each size, up to 2 GiB in all.
    used = {0, *(place for place, _ in blocks)}
    for size in range(32):
        free = [1 << size] if 5 < size < 31 and 1 << size not in used else []
        listing += struct.pack(f">I{len(free)}I", len(free), *free)
    data = bytearray(4 + (2 << width))
    data[:4] = struct.pack(">I", 1)
    data[4:36] = struct.pack(">4sIII4I", b"Bud1", 2048, 2048, 2048, 0x100C, 0x87, 0x200B, 0)
    for (place, _), content in zip(blocks, (listing, head, leaf)):
        data[4 + place:4 + place + len(content)] = content
    return bytes(data)


def alias(volume: str, created: float, picture: str, folder_id: int, file_id: int, file_created: float) -> bytes:
    """The Finder's reference to a file in a folder of the volume, by the numbers of both and by its path."""
    folder, file = picture.split("/")
    seconds, file_seconds = int(created) + HFS_EPOCH, int(file_created) + HFS_EPOCH

    def text(value: str, size: int) -> bytes:
        encoded = value.encode("ascii")
        return struct.pack("B", len(encoded)) + encoded.ljust(size - 1, b"\0")

    def wide(value: str) -> bytes:
        return struct.pack(">H", len(value)) + value.encode("utf-16-be")

    parts = ((0, folder.encode()), (1, struct.pack(">I", folder_id)), (2, f"{volume}:{folder}:{file}".encode()),
             (14, wide(file)), (15, wide(volume)), (16, struct.pack(">Q", seconds << 16)),
             (17, struct.pack(">Q", file_seconds << 16)), (18, f"/{picture}".encode()), (19, f"/Volumes/{volume}".encode()))
    body = struct.pack(">h28sI2shI64sII4s4shhI2s10x", 0, text(volume, 28), seconds, b"H+", 0, folder_id, text(file, 64),
                       file_id, file_seconds, bytes(4), bytes(4), -1, -1, 0, bytes(2))
    for tag, value in parts:
        body += struct.pack(">hH", tag, len(value)) + value + bytes(len(value) % 2)
    body += struct.pack(">hH", -1, 0)
    return struct.pack(">4sHH", bytes(4), 8 + len(body), 2) + body


def window_records(app: str, background: bytes) -> list[tuple[str, bytes, bytes]]:
    """The window: its size without bars, the background, and the two icons on their places."""
    left, top, width, height = WINDOW
    window = {"ShowPathbar": False, "ShowSidebar": False, "ContainerShowSidebar": False, "ShowStatusBar": False,
              "ShowTabView": False, "ShowToolbar": False, "PreviewPaneVisibility": False, "SidebarWidth": 0,
              "WindowBounds": f"{{{{{left}, {top}}}, {{{width}, {height}}}}}"}
    icons = {"viewOptionsVersion": 1, "arrangeBy": "none", "backgroundType": 2, "backgroundImageAlias": background,
             "backgroundColorRed": 1.0, "backgroundColorGreen": 1.0, "backgroundColorBlue": 1.0,
             "gridOffsetX": 0.0, "gridOffsetY": 0.0, "gridSpacing": 100.0, "iconSize": float(ICON_SIZE), "textSize": 13.0,
             "labelOnBottom": True, "showIconPreview": True, "showItemInfo": False,
             "scrollPositionX": 0.0, "scrollPositionY": 0.0}
    places = {app: APP_PLACE, "Applications": APPLICATIONS_PLACE}
    return [blob(".", b"bwsp", plistlib.dumps(window, fmt=plistlib.FMT_BINARY)),
            blob(".", b"icvp", plistlib.dumps(icons, fmt=plistlib.FMT_BINARY)),
            record(".", b"icvl", b"type", b"icnv"),
            record(".", b"vSrn", b"long", struct.pack(">I", 1)),
            *(blob(name, b"Iloc", struct.pack(">II6sH", *place, b"\xff" * 6, 0)) for name, place in places.items())]


def run(*command: object) -> None:
    result = subprocess.run([str(part) for part in command], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"{' '.join(map(str, command))}\nexit code {result.returncode}:\n{result.stdout}{result.stderr}")


def fill(mount: Path, app: Path, volume: str) -> None:
    """Everything that the mounted volume has."""
    # ditto keeps the links, the permissions and the signature.
    run("ditto", app, mount / app.name)
    (mount / "Applications").symlink_to("/Applications")
    picture = mount / BACKGROUND
    picture.parent.mkdir()
    shutil.copyfile(ARTWORK / picture.name, picture)
    shutil.copyfile(ARTWORK / "prismrt-viewer.icns", mount / ".VolumeIcon.icns")
    # The volume's Finder flags: it has an icon of its own.
    run("xattr", "-wx", "com.apple.FinderInfo", f"{0x0400:020x}".ljust(64, "0"), mount)
    folder, file = picture.parent.stat(), picture.stat()
    reference = alias(volume, mount.stat().st_birthtime, BACKGROUND, folder.st_ino, file.st_ino, file.st_birthtime)
    (mount / ".DS_Store").write_bytes(ds_store(window_records(app.name, reference)))


def write(app: Path, image: Path, volume: str) -> None:
    """The app's disk image, compressed and read-only."""
    size = sum(path.lstat().st_size + 4096 for path in app.rglob("*"))
    with tempfile.TemporaryDirectory(prefix="prism-dmg-") as directory:
        work, mount = Path(directory) / "work.sparseimage", Path(directory) / "volume"
        mount.mkdir()
        run("hdiutil", "create", "-size", f"{size // 2**20 * 11 // 10 + 64}m", "-type", "SPARSE", "-fs", "HFS+",
            "-volname", volume, work)
        # Without an entry in the Finder and without a window.
        run("hdiutil", "attach", work, "-nobrowse", "-noautoopen", "-readwrite", "-owners", "off", "-mountpoint", mount)
        try:
            fill(mount, app, volume)
        finally:
            detach(mount)
        made = Path(directory) / "image.dmg"
        run("hdiutil", "convert", work, "-format", "ULMO", "-o", made)
        shutil.move(made, image)


def detach(mount: Path) -> None:
    """Another program, such as Spotlight, can still read the volume for a moment."""
    for _ in range(5):
        if subprocess.run(["hdiutil", "detach", str(mount)], capture_output=True).returncode == 0:
            return
        subprocess.run(["sleep", "2"])
    run("hdiutil", "detach", "-force", mount)
