#!/usr/bin/env python3
"""The compiled Vulkan shaders (prism_shaders.pack) in the packages and wheels.
The Vulkan device reads the file beside the prism library, unless PRISM_DXC
names another DXC than the one that compiled it. Checks that the launchers and
the wheels' configurations name their DXC as PRISM_DXC_DEFAULT only, and that
the file goes to the prismrt wheel, beside the prism library.

usage: package_shader_pack_test.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
import build_wheel  # noqa: E402
import wheel_linux  # noqa: E402

PACK = Path("bin") / build_wheel.SHADER_PACK
NAMES = ("PRISM_DXC", "PRISM_DXC_DEFAULT", "PRISM_SHADER_PACK")
problems = []


def expect(what: str, wanted, got) -> None:
    if got != wanted:
        problems.append(f"{what}: {got!r}, not {wanted!r}")


def wheels() -> None:
    for split in (False, True):
        core = "@prismrt_core/" if split else ""
        windows = build_wheel.packaged_config(True, None, (0, 26, 11), split, "1.0.0")
        linux = wheel_linux.packaged_config(True, (0, 26, 11), split, True, "1.0.0", build_wheel)
        for name, text, dxc in (("Windows", windows, "bin/dxc.exe"), ("Linux", linux, "bin/dxc")):
            values: dict = {}
            exec(text, values)
            expect(f"{name} wheel, split {split}", {"PRISM_DXC_DEFAULT": core + dxc},
                   {key: value for key, value in values["ENVIRONMENT"].items() if key in NAMES})
    expect("the Windows wheel of the pack", ["prismrt"], build_wheel.split_destination(PACK))
    expect("the Linux wheel of the pack", "prismrt", wheel_linux.split_package(PACK, build_wheel))


def launcher(base: Path) -> None:
    """The package's env_setup: Windows' where it runs, Linux's elsewhere."""
    package = base / "package"
    package.mkdir()
    if sys.platform == "win32":
        script, dxc = ROOT / "tools/package/env_setup.bat", package / "dxc" / "dxc.exe"
        runner = base / "run.bat"
        runner.write_text('@call "%~1\\env_setup.bat"\n@set PRISM_\n', encoding="ascii")
        command = ["cmd", "/d", "/c", str(runner)]
    else:
        script, dxc = ROOT / "tools/package/linux/env_setup.sh", package / "dxc" / "dxc"
        command = ["/bin/bash", "-c", '. "$0/env_setup.sh"; env']
    shutil.copy(script, package)
    printed = subprocess.run(command + [str(package)], env={**os.environ, **dict.fromkeys(NAMES, "inherited")},
                             capture_output=True, text=True, check=True).stdout
    values = dict(line.split("=", 1) for line in printed.splitlines() if "=" in line)
    expect(script.name, {"PRISM_DXC_DEFAULT": str(dxc)}, {key: value for key, value in values.items() if key in NAMES})


def main() -> int:
    wheels()
    with tempfile.TemporaryDirectory() as directory:
        launcher(Path(directory).resolve())
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print("package shader pack: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
