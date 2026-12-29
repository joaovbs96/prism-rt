#!/usr/bin/env python3
"""Tests tools/pinned_checkout.py and tools/fetch_samples.py with a small repository of its own, without the network:
a checkout of the pinned commit, a move to another pin, and an error that changes nothing for a folder with other
files, local changes or another commit. Also the check that an installation has the samples.

usage: fetch_samples_test.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import fetch_samples  # noqa: E402
from pinned_checkout import Checkout, FetchError  # noqa: E402

VARIABLE = "PRISM_FETCH_TEST_URL"


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def git(folder: Path, *args: str) -> str:
    options = ("user.name=test", "user.email=test@example.com", "commit.gpgsign=false", "core.hooksPath=none")
    return subprocess.run(["git", "-C", str(folder), *(word for option in options for word in ("-c", option)), *args],
                          check=True, capture_output=True, text=True).stdout.strip()


def commit(folder: Path, text: str) -> str:
    (folder / "scenes/Cloud").mkdir(parents=True, exist_ok=True)
    (folder / "scenes/Cloud/Cloud.usda").write_text(text)
    (folder / "scenes/Cloud/fog.vdb").write_text(text)
    (folder / "materials/gold").mkdir(parents=True, exist_ok=True)
    (folder / "materials/gold/gold.mtlx").write_text(text)
    git(folder, "add", ".")
    git(folder, "commit", "--quiet", "-m", "files")
    return git(folder, "rev-parse", "HEAD")


def fails(expected: str, action, *args, **options) -> None:
    try:
        action(*args, **options)
        said = "nothing"
    except FetchError as error:
        said = str(error)
    check(expected in said, f"{expected}: it said {said}")


def main() -> int:
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        source = base / "source"
        source.mkdir()
        git(source, "init", "--quiet")
        first, second = commit(source, "one"), commit(source, "two")
        lock, dest = base / "test.lock", base / "dest"
        checkout = Checkout("the test files", lock, dest, VARIABLE)

        def pin(sha: str) -> None:
            lock.write_text(f"# a comment\nurl = {base / 'gone'}\ncommit = {sha}\n")

        pin("main")
        fails("full 40-character SHA", checkout.ensure)
        pin(first)
        fails("is not there", checkout.ensure, check_only=True)
        check(not dest.exists(), "a check makes no folder")
        fails("git fetch", checkout.ensure)  # the url of the lock file
        os.environ[VARIABLE] = str(source)
        check(checkout.ensure(), "it fetches after a fetch that failed")
        check((dest / "scenes/Cloud/Cloud.usda").read_text() == "one", "the pinned commit, not the newest")
        os.environ[VARIABLE] = str(base / "gone")
        check(not checkout.ensure() and not checkout.ensure(check_only=True), "a second run needs no source")

        pin(second)
        fails("not at the pinned commit", checkout.ensure, check_only=True)
        (dest / "mine.txt").write_text("mine")
        os.environ[VARIABLE] = str(source)
        fails("local changes", checkout.ensure)
        check(git(dest, "rev-parse", "HEAD") == first and (dest / "mine.txt").is_file(), "local changes stay")
        (dest / "mine.txt").unlink()
        check(checkout.ensure() and (dest / "scenes/Cloud/Cloud.usda").read_text() == "two", "it moves to another pin")
        (dest / "scenes/Cloud/Cloud.usda").write_text("an edit")
        fails("local changes", checkout.ensure, check_only=True)
        git(dest, "checkout", "--quiet", ".")

        # A folder of somebody else, also one within another repository.
        for folder in (base / "other", source / "inside"):
            folder.mkdir()
            (folder / "file.txt").write_text("theirs")
            fails("not a checkout", checkout._replace(dest=folder).ensure)
            check([file.name for file in folder.iterdir()] == ["file.txt"], "other files stay as they are")

        assets = base / "assets"
        fails("materials/gold/gold.mtlx, scenes/Cloud/Cloud.usda, scenes/Cloud/fog.vdb", fetch_samples.check_installed, assets, dest)
        (assets / "scenes/Cloud").mkdir(parents=True)
        for name in ("Cloud/Cloud.usda", "Cloud/fog.vdb"):
            (assets / "scenes" / name).write_text("installed")
        fails("lacks materials/gold/gold.mtlx.", fetch_samples.check_installed, assets, dest)
        (assets / "materials/gold").mkdir(parents=True)
        (assets / "materials/gold/gold.mtlx").write_text("installed")
        fetch_samples.check_installed(assets, dest)
        fails("the sample scenes", fetch_samples.check_installed, assets, base / "gone")
        (assets / "scenes/Cloud.usda").write_text("installed")
        (assets / "materials/gold.mtlx").write_text("installed")
        fails("outside the folders of the samples: materials/gold.mtlx, scenes/Cloud.usda", fetch_samples.check_installed,
              assets, dest)

        root = base / "root"
        kept, fetched = root / "assets/scenes/Box.usda", root / "external/samples/scenes/Box/Box.usda"
        for file in (kept, fetched, fetched.with_name("Part.usda"), fetched.parent / "layers/Box.usda"):
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text("a scene")
        check(fetch_samples.scenes(root) == [fetched], f"every scene once: {fetch_samples.scenes(root)}")
        fetched.unlink()
        check(fetch_samples.scenes(root) == [kept], "the kept copies without the fetched scenes")
        kept, fetched = root / "assets/materials/open_pbr_car_paint.mtlx", root / "external/samples/materials/gold/gold.mtlx"
        check(fetch_samples.materials(root) == [kept], "the kept copy without the fetched materials")
        fetched.parent.mkdir(parents=True)
        for file in (fetched, fetched.with_name("part.mtlx")):
            file.write_text("a material")
        check(fetch_samples.materials(root) == [fetched], f"every material once: {fetch_samples.materials(root)}")

    check("CornellBox" in [scene.stem for scene in fetch_samples.scenes()], "the repository's scenes")
    check(all(material.is_file() for material in fetch_samples.materials()), "the repository's materials")
    print("fetch samples: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
