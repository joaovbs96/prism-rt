#!/usr/bin/env python3
"""prism_env.ps1 takes its Hydra plugin from the build folder that PRISM_BUILD_DIR names, unless
prism-runtime.json lies beside the script: an installed copy uses its own files."""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
failures = 0
with tempfile.TemporaryDirectory() as folder:
    tree, build = Path(folder) / "tree", Path(folder) / "other build"
    (build / "hydra/resources").mkdir(parents=True)
    tree.mkdir()
    shutil.copy(ROOT / "prism_env.ps1", tree)
    environment = {name: value for name, value in os.environ.items() if not name.upper().startswith(("PRISM_", "PXR_"))}
    environment["PRISM_BUILD_DIR"] = str(build)
    for installed in (False, True):
        if installed:
            (tree / "prism-runtime.json").write_text("{}", encoding="ascii")
        command = f". '{tree / 'prism_env.ps1'}'; $env:PXR_PLUGINPATH_NAME"
        result = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", command],
                                env=environment, capture_output=True, text=True)
        if result.returncode or (str(build) in result.stdout) == installed:
            print(f"FAILED installed={installed}: exit {result.returncode}, {result.stdout}{result.stderr}")
            failures += 1
if failures:
    sys.exit(1)
print("env script build folder: ok")
