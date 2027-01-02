#!/usr/bin/env python3
"""Tests the names of the libraries a Linux wheel or package bundles
(tools/wheel_linux.py, private_name) with three small libraries: a newer
libpng16.so.16, which a bundled library needs, and an older one of the same
name, which other software in the process needs.

- The older one loaded first (as Qt, Tk or another Python package loads the
  system's): the bundled library still loads and uses the newer one.
- The bundle loaded first: the other software gets the older one, its own.
- The control, the newer one bundled under its usual name: both fail, because
  the dynamic loader reuses a library already loaded under the same name.

usage: private_libraries_test.py <C or C++ compiler> <patchelf>
Exits with 77 (skipped) when there is no patchelf.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from wheel_linux import Walker, check, file_name, private_name, relink, usual_names  # noqa: E402

NAME = "libpng16.so.16"
# Versioned symbols, as libpng's: the names of the version references change with the library's.
VERSIONS = "PNG16_0 { global: *; };\n"
NEWER = "int version(void) { return 2; } int newer_only(void) { return 40; }\n"
OLDER = "int version(void) { return 1; } int older_only(void) { return 70; }\n"
BUNDLED = "int version(void); int newer_only(void); int bundled(void) { return newer_only() + version(); }\n"
OTHER = "int version(void); int older_only(void); int other(void) { return older_only() + version(); }\n"

# Loads each <library>[=<function>] in turn and prints what the function returns.
LOAD = """
import ctypes, sys
for argument in sys.argv[1:]:
    path, _, function = argument.partition("=")
    library = ctypes.CDLL(path)
    if function:
        print(function, getattr(library, function)())
"""


def build(compiler: str, output: Path, source: str, *options: str) -> Path:
    output.parent.mkdir(parents=True, exist_ok=True)
    code = output.with_suffix(".c")
    code.write_text(source, encoding="ascii")
    subprocess.run([compiler, "-x", "c", "-shared", "-fPIC", str(code), "-x", "none", *options, "-o", str(output)],
                   check=True)
    return output


def png(compiler: str, folder: Path, source: str) -> Path:
    folder.mkdir()
    (folder / "versions.map").write_text(VERSIONS, encoding="ascii")
    return build(compiler, folder / NAME, source, f"-Wl,-soname,{NAME}",
                 f"-Wl,--version-script,{folder / 'versions.map'}")


def bundle(folder: Path, library: Path, patchelf: str, name_of) -> Path:
    """`library` and its dependency in `folder`, as the wheel stages them."""
    folder.mkdir()
    walker = Walker()
    walker.walk(library)
    final = {real: folder / (real.name if real == library.resolve() else name_of(file_name(walker, real)))
             for real in walker.found}
    for real, file in final.items():
        shutil.copy2(real, file)
    for real, file in final.items():
        relink(file, real, final, walker, patchelf)
    problems = check(folder)
    assert not problems, problems
    return final[library.resolve()]


def load(*arguments: str) -> tuple[int, str]:
    result = subprocess.run([sys.executable, "-I", "-c", LOAD, *arguments], capture_output=True, text=True)
    return result.returncode, result.stdout + result.stderr


def main() -> int:
    compiler, patchelf = sys.argv[1:]
    # The search path of the test environment may hold a real libpng16.so.16, found before the run paths here.
    os.environ.pop("LD_LIBRARY_PATH", None)
    if not Path(patchelf).is_file():
        print("patchelf not found: install it (pip install patchelf) or put it on PATH; skipping")
        return 77
    for name, expected in ((NAME, "libpng16-prism.so.16"), ("libosdCPU.so.3.6.1", "libosdCPU-prism.so.3.6.1"),
                           ("libImath-3_2.so.30", "libImath-3_2-prism.so.30"), ("libktx.so", "libktx-prism.so")):
        assert private_name(name) == expected, private_name(name)
    for name in ("dxc", "libpng16.socket"):
        try:
            private_name(name)
        except ValueError:
            continue
        raise AssertionError(f"private_name accepted {name}")
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary).resolve()
        newer, older = png(compiler, root / "newer", NEWER), png(compiler, root / "older", OLDER)
        library = build(compiler, root / "build/libbundled.so", BUNDLED, str(newer), f"-Wl,-rpath,{newer.parent}")
        other = f"{build(compiler, root / 'other/libother.so', OTHER, str(older), f'-Wl,-rpath,{older.parent}')}=other"
        bundled = f"{bundle(root / 'private', library, patchelf, private_name)}=bundled"
        control = f"{bundle(root / 'usual', library, patchelf, lambda name: name)}=bundled"
        # The rule the wheel build checks: no bundled library but PrismRT's own under its usual name.
        shutil.copy2(older, root / "private/libprism.so")
        (root / "private/libbundled.so").rename(root / "private/libbundled-prism.so")
        bundled = bundled.replace("libbundled.so", "libbundled-prism.so")
        assert usual_names(root / "private") == [], usual_names(root / "private")
        assert any(problem.startswith(NAME) for problem in usual_names(root / "usual")), usual_names(root / "usual")
        for arguments, expected in (((str(older), bundled), "bundled 42\n"),
                                    ((other, bundled), "other 71\nbundled 42\n"),
                                    ((bundled, other), "bundled 42\nother 71\n")):
            assert load(*arguments) == (0, expected), load(*arguments)
        for arguments, symbol in (((str(older), control), "newer_only"), ((control, other), "older_only")):
            status, output = load(*arguments)
            assert status != 0 and f"undefined symbol: {symbol}" in output, (status, output)
    print("private libraries: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
