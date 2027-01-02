#!/usr/bin/env python3
"""Tests that tools/build_wheel.py copies the shared data files into a wheel
without the repository's own .gitattributes, that skipped suffixes match in
any case, and that the default dome texture is downloaded once and checked.

usage: wheel_resources_test.py
"""
import hashlib
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import build_wheel  # noqa: E402


def files(directory: Path) -> set[str]:
    return {p.relative_to(directory).as_posix() for p in directory.rglob("*") if p.is_file()}


def main() -> int:
    problems = []
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory)
        build_wheel.copy_resources(base / "wheel", True)
        shaderball = files(ROOT / "resources/shaderball")
        copied = files(base / "wheel/resources/shaderball")
        if copied != shaderball - {".gitattributes"}:
            problems.append(f"shaderball files that differ: {sorted(copied ^ (shaderball - {'.gitattributes'}))}")
        for name in ("a.dll", "a.PDB", "sub/a.lib", "sub/plugInfo.json"):
            path = base / "tree" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(name, encoding="utf-8")
        build_wheel.copy_tree(base / "tree", base / "copy")
        if files(base / "copy") != {"a.dll", "sub/plugInfo.json"}:
            problems.append(f"copied {sorted(files(base / 'copy'))}")

        # The default dome texture of a USD build without one, "downloaded" from a file.
        served = base / "served.hdr"
        served.write_bytes(b"dome")
        build_wheel.DEFAULT_DOME_URL = served.as_uri()
        build_wheel.DEFAULT_DOME_SHA256 = hashlib.sha256(b"dome").hexdigest()
        build, texture = base / "build", base / "package/usd/lib" / build_wheel.DEFAULT_DOME_TEXTURE
        fetched = build_wheel.fetched_default_dome(build)
        build_wheel.fetch_default_dome(fetched)
        served.unlink()
        build_wheel.copy_default_dome_texture(base / "no-usd", base / "package", build)
        if texture.read_bytes() != b"dome":
            problems.append("the wheel does not hold the downloaded dome texture")
        fetched.write_bytes(b"dam")
        for data in (None, b"other"):
            if data:
                served.write_bytes(data)
            try:
                build_wheel.fetch_default_dome(fetched)
                problems.append(f"a dome texture was accepted from {data}")
            except SystemExit:
                pass
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print("wheel resources: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
