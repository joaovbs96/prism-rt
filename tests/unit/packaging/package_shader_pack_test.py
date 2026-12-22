#!/usr/bin/env python3
"""The compiled Vulkan shaders (prism_shaders.pack) in the packages and wheels.
With PRISM_DXC set, as every launcher and packaged configuration does, the
Vulkan device reads the file only when PRISM_SHADER_PACK names it. Checks
that the launchers and the wheels' configurations name the file exactly when
it is there, that it goes to the prismrt wheel, beside the prism library, and
that a PRISM_DXC of the user's own leaves it out.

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

PACK = "bin/prism_shaders.pack"
problems = []


def expect(what: str, wanted, got) -> None:
    if got != wanted:
        problems.append(f"{what}: {got!r}, not {wanted!r}")


def clean_environment(**variables: str) -> dict[str, str]:
    kept = {name: value for name, value in os.environ.items() if not name.upper().startswith(("PRISM_", "PYTHON"))}
    return {**kept, **variables}


def configurations() -> None:
    for split in (False, True):
        for pack in (False, True):
            windows = build_wheel.packaged_config(True, None, (0, 26, 11), split, "1.0.0", pack)
            linux = wheel_linux.packaged_config(True, (0, 26, 11), split, True, "1.0.0", build_wheel, pack)
            for name, text in (("Windows", windows), ("Linux", linux)):
                values: dict = {}
                exec(text, values)
                expect(f"{name} wheel, split {split}, pack {pack}", PACK if pack else None,
                       values["ENVIRONMENT"].get("PRISM_SHADER_PACK"))
    expect("the Windows wheel of the pack", ["prismrt"], build_wheel.split_destination(Path(PACK)))
    expect("the Linux wheel of the pack", "prismrt", wheel_linux.split_package(Path(PACK), build_wheel))


def loader(base: Path) -> None:
    """prismrt/_dll.py applies the pack with the packaged DXC only."""
    package = base / "loader"
    package.mkdir()
    (package / "__init__.py").write_text("", encoding="utf-8")
    shutil.copy(ROOT / "python/prismrt/_dll.py", package)
    (package / "_build_config.py").write_text(
        f"PACKAGED = True\nDLL_DIRECTORIES = []\nENVIRONMENT = {{'PRISM_DXC': 'bin/dxc', 'PRISM_SHADER_PACK': '{PACK}'}}\n",
        encoding="utf-8")
    program = "import os, loader._dll; print(os.environ['PRISM_DXC']); print(os.environ.get('PRISM_SHADER_PACK', ''))"
    own_dxc, own_pack = str(package / "bin" / "dxc"), str(package / PACK)
    for given, wanted in (({}, [own_dxc, own_pack]),
                          ({"PRISM_DXC": "other"}, ["other", ""]),
                          ({"PRISM_SHADER_PACK": "0"}, [own_dxc, "0"]),
                          ({"PRISM_DXC": own_dxc, "PRISM_SHADER_PACK": own_pack}, [own_dxc, own_pack])):
        printed = subprocess.run([sys.executable, "-c", program], cwd=base, env=clean_environment(**given),
                                 capture_output=True, text=True, check=True).stdout.splitlines()
        expect(f"prismrt with {given}", [os.path.normpath(p) if p else p for p in wanted],
               [os.path.normpath(p) if os.path.isabs(p) else p for p in printed])


def launchers(base: Path) -> None:
    """The packages' env_setup: Windows' where it runs, Linux's elsewhere."""
    if sys.platform == "win32":
        script, relative = ROOT / "tools/package/env_setup.bat", "bin"
        runner = base / "run.bat"
        runner.write_text('@call "%~1\\env_setup.bat"\n@echo PACK=%PRISM_SHADER_PACK%\n', encoding="ascii")
        command = ["cmd", "/d", "/c", str(runner)]
    else:
        script, relative = ROOT / "tools/package/linux/env_setup.sh", "lib"
        command = ["/bin/bash", "-c", '. "$0/env_setup.sh"; echo "PACK=${PRISM_SHADER_PACK:-}"']
    for present in (False, True):
        package = base / f"package{int(present)}"
        (package / relative).mkdir(parents=True)
        shutil.copy(script, package)
        pack = package / relative / "prism_shaders.pack"
        if present:
            pack.write_bytes(b"")
        printed = subprocess.run(command + [str(package)], env=clean_environment(PRISM_SHADER_PACK="inherited"),
                                 capture_output=True, text=True, check=True).stdout
        found = [line[len("PACK="):] for line in printed.splitlines() if line.startswith("PACK=")]
        expect(f"{script.name}, pack {present}", [str(pack) if present else ""], found)


def main() -> int:
    configurations()
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        loader(base)
        launchers(base)
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print("package shader pack: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
