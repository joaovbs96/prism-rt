#!/usr/bin/env python3
"""Tests that tools/build_wheel.py copies the shared data files into a wheel
without the repository's own .gitattributes, and that skipped suffixes match
in any case.

usage: wheel_resources_test.py
"""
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
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print("wheel resources: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
