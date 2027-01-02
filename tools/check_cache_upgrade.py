#!/usr/bin/env python3
"""Two versions of PrismRT sharing one cache folder, as after an update.

    python3 tools/check_cache_upgrade.py --old PROGRAM --new PROGRAM
        --compare PRISM_COMPARE_IMAGES --work DIR [--device cpu]

PROGRAM is a package's prism_render launcher (it sets its own environment) or
a build's PrismRT with prism_env's environment. Small scenes that fill the
texture, material and program caches are rendered by each version

- with a new cache folder of its own,
- in the folder that the other version filled,
- and in its own folder after the other version used it.

Each version must give the pixels of its own new folder every time, and print
no other warning or error. The user's cache is not touched: the variables that
name it point into DIR, which must not exist yet.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1]
STAGE = ("--camera", "/World/Camera")
MODEL = ("--camera-position", "0,0,5", "--camera-target", "0,0,0")
SCENES: dict[str, tuple[str, ...]] = {
    "tests/hydra/fixtures/parity.usda": STAGE,
    "tests/hydra/fixtures/texture_filtering.usda": STAGE,
    "tests/hydra/fixtures/mtlx_splittb.usda": STAGE,
    "tests/hydra/fixtures/preview_mtlx_parity.usda": STAGE,
    "tests/gltf/textured.gltf": MODEL,
    "tests/obj/pbr.obj": MODEL,
    "tests/obj/textured.obj": MODEL,
}
SETTINGS = ("--width", "64", "--height", "64", "--spp", "8", "--seed", "0", "--adaptive-threshold", "0",
            "--denoise", "none", "--no-progress")
MESSAGE = re.compile(r"warn|error|fail|cannot|could not|corrupt|invalid", re.IGNORECASE)
COUNTS = re.compile(r"\b0 failed\b")  # The loaders' summary, with times and what the cache held.


def files(folder: Path) -> dict[str, int]:
    return {path.relative_to(folder).as_posix(): path.stat().st_mtime_ns for path in folder.rglob("*") if path.is_file()}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--old", required=True, type=Path)
    parser.add_argument("--new", required=True, type=Path)
    parser.add_argument("--compare", required=True, type=Path)
    parser.add_argument("--work", required=True, type=Path)
    parser.add_argument("--device", default="cpu")
    args = parser.parse_args()
    programs = {"old": args.old.resolve(), "new": args.new.resolve()}
    compare, work = args.compare.resolve(), args.work.resolve()
    work.mkdir(parents=True)
    failures: list[str] = []

    def render_all(version: str, folder: str, name: str) -> dict[str, list[str]]:
        """Renders every scene in the cache folder; the messages of each."""
        user = work / folder
        environment = {**os.environ, "PRISM_CACHE": "on", "PRISM_CACHE_DIR": str(user / "cache"),
                       "LOCALAPPDATA": str(user), "XDG_CACHE_HOME": str(user), "HOME": str(user)}
        (user / "cache").mkdir(parents=True, exist_ok=True)
        (work / name).mkdir()
        before = files(user)
        messages = {}
        for scene, camera in SCENES.items():
            image = work / name / (Path(scene).name + ".exr")
            result = subprocess.run([str(programs[version]), "--scene", str(SOURCE / scene), *camera, *SETTINGS,
                                     "--device", args.device, "--output", str(image)],
                                    env=environment, cwd=work, capture_output=True, text=True, errors="replace")
            output = result.stdout + result.stderr
            image.with_suffix(".log").write_text(output, encoding="utf-8")
            messages[scene] = sorted({line.strip().replace(str(work / name), "") for line in output.splitlines()
                                      if MESSAGE.search(line) and not COUNTS.search(line)})
            if result.returncode or not image.is_file():
                failures.append(f"{name}: {scene} exits with {result.returncode}")
        after = files(user)
        print(f"{name}: the cache folder had {len(before)} files; {len(after.keys() - before.keys())} new, "
              f"{sum(after.get(file) != time for file, time in before.items())} changed or removed", flush=True)
        return messages

    def same(name: str, messages: dict[str, list[str]], reference: str, expected: dict[str, list[str]]) -> None:
        for scene in SCENES:
            images = [str(work / folder / (Path(scene).name + ".exr")) for folder in (reference, name)]
            result = subprocess.run([str(compare), *images, "--exact"], capture_output=True, text=True, errors="replace")
            if result.returncode:
                failures.append(f"{name}: {scene} differs from {reference}: {(result.stdout + result.stderr).strip()}")
            if messages[scene] != expected[scene]:
                failures.append(f"{name}: {scene} prints other messages than {reference}: {messages[scene]}")

    alone = {version: render_all(version, version, f"{version}_alone") for version in programs}
    for first, second in (("old", "new"), ("new", "old")):
        # The folder that `first` filled above.
        name = f"{second}_after_{first}"
        same(name, render_all(second, first, name), f"{second}_alone", alone[second])
        name = f"{first}_again"
        same(name, render_all(first, first, name), f"{first}_alone", alone[first])

    for failure in failures:
        print(f"FAILED: {failure}")
    if not failures:
        print(f"cache upgrade: ok ({len(SCENES)} scenes, 6 passes)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
