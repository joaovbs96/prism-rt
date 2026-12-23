"""Python runs this file when it starts: prism_env.ps1 puts its folder on PYTHONPATH."""

import runpy
from pathlib import Path

runpy.run_path(str(Path(__file__).resolve().parents[2] / "python" / "prismrt" / "_platform.py"))
