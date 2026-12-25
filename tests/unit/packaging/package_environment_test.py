#!/usr/bin/env python3
"""The packages' env_setup scripts pass every variable of docs/environment.md and of usdview's table in
docs/hydra.md on, but those of the section "In the packages", which they clear or set to the package's
own. Compares the lists of all three scripts, and runs those that this system can run."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SCRIPTS = {name: ROOT / "tools/package" / path for name, path in
           (("windows", "env_setup.bat"), ("linux", "linux/env_setup.sh"), ("macos", "macos/env_setup.sh"))}
LISTS = {".bat": r'^for %%V in \((PRISM_[^)]*)\) do set "%%V="$', ".sh": r"^unset (PRISM_(?:.*\\\n)*.*)$"}
OTHERS = ("PXR_PLUGINPATH_DEBUG", "PYTHONSTARTUP", "QT_DEBUG_PLUGINS")
VALUE = "a b"

failures = 0


def check(passed: bool, message: str) -> None:
    global failures
    if not passed:
        print("FAILED " + message)
        failures += 1


def names(text: str) -> set[str]:
    return set(re.findall(r"`(PRISM_[A-Z0-9_]+)`", text))


def after(script: Path, variables: list[str], shell: str = "/bin/bash") -> dict[str, str]:
    """The environment after the script, which finds `variables` set to VALUE."""
    keep = ("SystemRoot", "ComSpec", "PATH", "HOME", "LOCALAPPDATA", "TEMP")
    environment = {name: os.environ[name] for name in keep if name in os.environ} | dict.fromkeys(variables, VALUE)
    if script.suffix == ".bat":
        with tempfile.TemporaryDirectory() as folder:
            caller = Path(folder) / "caller.bat"
            caller.write_text(f'@echo off\ncall "{script}"\nset\n', encoding="ascii")
            command = [os.environ.get("ComSpec", "cmd.exe"), "/d", "/c", str(caller)]
            output = subprocess.run(command, env=environment, capture_output=True, text=True).stdout
    else:
        output = subprocess.run([shell, "-c", '. "$1" > /dev/null; env', "_", str(script)], env=environment,
                                capture_output=True, text=True).stdout
    return dict(line.split("=", 1) for line in output.splitlines() if "=" in line)


variables, _, section = (ROOT / "docs/environment.md").read_text(encoding="utf-8").partition("## In the packages\n")
usdview = (ROOT / "docs/hydra.md").read_text(encoding="utf-8").partition("### Launcher variables\n")[2].partition("\n## ")[0]
own = names(section)
settings = (names(variables) | names(usdview)) - own
check(len(own) > 5 and len(settings) > 150 and "PRISM_USDVIEW_COLOR_CORRECTION" in settings,
      f"the documentation names {len(own)} parts and {len(settings)} settings")
check(own <= names(variables), f"no class for {sorted(own - names(variables))}")

for name, script in SCRIPTS.items():
    found = re.search(LISTS[script.suffix], script.read_text(encoding="utf-8"), re.M)
    listed = set(found[1].replace("\\\n", " ").split()) if found else set()
    check(listed == own, f"{name}: other variables than in docs/environment.md: {sorted(listed ^ own)}")
    if (script.suffix == ".bat") != (sys.platform == "win32"):
        continue
    result = after(script, sorted(settings | own | set(OTHERS)))
    for variable in sorted(settings):
        check(result.get(variable) == VALUE, f"{name}: {variable} is {result.get(variable)!r}")
    for variable in sorted(own | set(OTHERS)):
        check(variable not in result or Path(result[variable]).is_relative_to(script.parent),
              f"{name}: {variable} is {result.get(variable)!r}")
    # macOS's default shell.
    if script.suffix == ".sh" and (zsh := shutil.which("zsh")):
        found = after(script, [], zsh).get("PRISM_PKG", "")
        check(found and Path(found).samefile(script.parent), f"{name}: zsh takes {found!r} for the package")

if failures:
    sys.exit(1)
print("package environment: ok")
