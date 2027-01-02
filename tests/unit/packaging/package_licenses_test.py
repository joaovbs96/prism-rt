#!/usr/bin/env python3
"""Tests tools/package_linux.py's licences of the dependencies installed in
prefixes on made-up prefixes: each prefix holds its licence files at its top
level, or in share/licenses/<name>/ as prism-rt-deps installs them; both must
be found. In one bundle that holds every component, only the second counts:
the files at its top level are those of one of them. The texts of the
libraries inside the private Python are the ones the stack pins. On Windows,
the same layouts with tools/package_windows.ps1's function.

usage: package_licenses_test.py
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import package_linux  # noqa: E402
from build_wheel import python_library_licenses  # noqa: E402

# (component, prefix folder, share/licenses name, file)
FILES = [
    ("OpenUSD", "usd", "openusd", "LICENSE.txt"),
    ("OpenUSD-NOTICE", "usd", "openusd", "NOTICE.txt"),
    ("MaterialX", "mtlx", "materialx", "LICENSE"),
    ("MDL-SDK", "mdl", "mdl-sdk", "LICENSE.md"),
    ("MDL-SDK-LICENSE_THIRDPARTY", "mdl", "mdl-sdk", "LICENSE_THIRDPARTY.md"),
    ("MDL-SDK-LICENSE_IMAGES", "mdl", "mdl-sdk", "LICENSE_IMAGES.md"),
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
            candidates = [c for comp, cands, required in entries if comp == component and required for c in cands]
            found = next((c for c in candidates if c.is_file()), None)
            if found != path:
                problems.append(f"{layout}: {component} found {found}, not {path}")
        return problems


def check_bundle() -> list[str]:
    with tempfile.TemporaryDirectory() as directory:
        bundle = Path(directory)
        for file in ("LICENSE.txt", "LICENSE", "LICENSE.md", "NOTICE.txt", "share/prism-rt-deps/manifest.json"):
            (bundle / file).parent.mkdir(parents=True, exist_ok=True)
            (bundle / file).write_text("another component\n", encoding="utf-8")
        entries = package_linux.prefix_licenses(bundle, bundle, bundle, bundle)
        return [f"bundle: {component} takes {path.relative_to(bundle)}"
                for component, candidates, _ in entries for path in candidates if path.is_file()]


def check_windows() -> list[str]:
    script = (ROOT / "tools/package_windows.ps1").read_text(encoding="utf-8")
    function = re.search(r"^function Installed-License.*?^\}", script, re.MULTILINE | re.DOTALL)[0]
    manifest = re.search(r"^\$bundleManifest = .*$", script, re.MULTILINE)[0]
    problems = []
    for planted, bundle in (("LICENSE.txt", False), ("doc/LICENSE.txt", False), ("share/licenses/embree/LICENSE.txt", True),
                            ("LICENSE.txt", True)):
        with tempfile.TemporaryDirectory() as directory:
            for file in (planted, "share/prism-rt-deps/manifest.json") if bundle else (planted,):
                (Path(directory) / file).parent.mkdir(parents=True, exist_ok=True)
                (Path(directory) / file).write_text("licence\n", encoding="utf-8")
            command = (f"$ErrorActionPreference = 'Stop'\n{manifest}\n{function}\n"
                       f"Installed-License '{directory}' 'embree' 'LICENSE.txt' @('', 'doc') | Where-Object {{ Test-Path -LiteralPath $_ }}")
            result = subprocess.run(["powershell", "-NoProfile", "-Command", command], capture_output=True, text=True)
            found, own = result.stdout.splitlines(), planted.startswith("share/")
            if result.returncode or len(found) != (1 if own or not bundle else 0):
                problems.append(f"package_windows.ps1, {planted}{', bundle' if bundle else ''}: {found} {result.stderr}")
    return problems


def check_python_libraries() -> list[str]:
    names = [path.name for path in python_library_licenses(Path("prefix"))]
    return [f"the private Python has no licence text for {library}"
            for library in ("openssl", "libffi", "sqlite", "liblzma", "mpdecimal", "expat", "zlib", "bzip2")
            if not any(library in name for name in names)]


def main() -> int:
    problems = check("top level") + check("share/licenses") + check_bundle() + check_python_libraries()
    if sys.platform == "win32":
        problems += check_windows()
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print("package licences: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
