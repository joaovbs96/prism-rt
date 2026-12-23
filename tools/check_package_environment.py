#!/usr/bin/env python3
"""Checks that every script and generated configuration that points the renderer at the MaterialX
standard libraries (PRISM_MATERIALX_LIBRARY_PATH) points OpenUSD's MaterialX plugin (usdMtlx) at the
same ones (PXR_MTLX_STDLIB_SEARCH_PATHS).

usdMtlx otherwise searches the MaterialX libraries directory OpenUSD was built with, which exists
only on the build machine: in a package or wheel moved to another machine, the .mtlx file format and
usdview's MaterialX shading find no standard library.

Also checks that the Windows and Linux packages and wheels, which set PRISM_DXC, name the compiled
Vulkan shaders they carry (PRISM_SHADER_PACK): the Vulkan device does not look for them otherwise.

Exit code 1 when a file sets one variable without the other, or to another value. Run by CTest
(prism_package_environment_test).
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FILES = [
    "prism_env.sh",
    "prism_env.ps1",
    "tools/package/env_setup.bat",
    "tools/package/linux/env_setup.sh",
    "tools/package/macos/env_setup.sh",
    "tools/package_linux.py",
    "tools/package_macos.py",
    "tools/package_windows.ps1",
    "tools/build_wheel.py",
    "tools/wheel_linux.py",
    "tools/wheel_macos.py",
    "cmake/PrismPython.cmake",
]
RENDERER = "PRISM_MATERIALX_LIBRARY_PATH"
USD = "PXR_MTLX_STDLIB_SEARCH_PATHS"
SHADER_PACK_FILES = [
    "tools/package/env_setup.bat",
    "tools/package/linux/env_setup.sh",
    "tools/package_linux.py",
    "tools/package_windows.ps1",
    "tools/build_wheel.py",
    "tools/wheel_linux.py",
]


# The development scripts copy one variable into the other; the package scripts and generators
# name literal locations, which must agree.
COPIED = {"prism_env.sh", "prism_env.ps1", "cmake/PrismPython.cmake"}


def assignments(text: str, name: str) -> set[str]:
    """The literal values `name` is given: shell (export name="v"), batch (set "name=v") and Python
    dictionary entries ("name": v, or 'name': 'v')."""
    found = set()
    for pattern in (rf'^\s*export\s+{name}="([^"]+)"',
                    rf'^\s*set\s+"{name}=([^"]+)"',
                    rf'["\']{name}["\']\s*:\s*(.+?),?(?:\\n["\'])?$'):
        found |= {m.group(1).strip().rstrip(",").strip("'\"") for m in re.finditer(pattern, text, re.M)}
    return found


def main() -> int:
    errors = []
    for rel in FILES:
        text = (ROOT / rel).read_text(encoding="utf-8")
        if RENDERER not in text:
            errors.append(f"{rel}: no longer sets {RENDERER} (update this check)")
            continue
        if USD not in text:
            errors.append(f"{rel}: sets {RENDERER} but not {USD}")
            continue
        if rel in COPIED:
            continue
        renderer, usd = assignments(text, RENDERER), assignments(text, USD)
        if not renderer or renderer != usd:
            errors.append(f"{rel}: {USD} {sorted(usd)} differs from {RENDERER} {sorted(renderer)}")
    for rel in SHADER_PACK_FILES:
        if "PRISM_SHADER_PACK" not in (ROOT / rel).read_text(encoding="utf-8"):
            errors.append(f"{rel}: sets PRISM_DXC but not PRISM_SHADER_PACK")
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        return 1
    print(f"{len(FILES)} files set {USD} with {RENDERER}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
