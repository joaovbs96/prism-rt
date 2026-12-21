#!/usr/bin/env python3
"""Tests tools/package_linux.py's licences of the dependencies installed in
prefixes on made-up prefixes: each prefix holds its licence files at its top
level, or in share/licenses/<name>/ as prism-rt-deps installs them; both must
be found.

usage: package_licenses_test.py
"""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import package_linux  # noqa: E402

# (component, prefix folder, share/licenses name, file)
FILES = [
    ("OpenUSD", "usd", "openusd", "LICENSE.txt"),
    ("OpenUSD-NOTICE", "usd", "openusd", "NOTICE.txt"),
    ("MaterialX", "mtlx", "materialx", "LICENSE"),
    ("MDL-SDK", "mdl", "mdl-sdk", "LICENSE.md"),
    ("oneTBB", "tbb", "onetbb", "LICENSE.txt"),
]


def check(layout: str) -> list[str]:
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory)
        planted = {}
        for component, folder, name, file in FILES:
            path = base / folder / (file if layout == "top level" else f"share/licenses/{name}/{file}")
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"{folder} {file}\n", encoding="utf-8")
            planted[component] = path
        entries = package_linux.prefix_licenses(base / "usd", base / "mtlx", base / "mdl", base / "tbb")
        problems = []
        for component, path in planted.items():
            candidates = [c for comp, cands, _, required in entries if comp == component and required for c in cands]
            found = next((c for c in candidates if c.is_file()), None)
            if found != path:
                problems.append(f"{layout}: {component} found {found}, not {path}")
        return problems


def main() -> int:
    problems = check("top level") + check("share/licenses")
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print("package licences: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
