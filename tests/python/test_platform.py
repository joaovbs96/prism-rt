"""``import pxr`` does not ask Windows' WMI on the Pythons whose _wmi module is
unsafe (prismrt/_platform.py); any other Python is left alone. Each case is a
fresh process."""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "python" / "prismrt" / "_platform.py"
AFFECTED = sys.platform == "win32" and (3, 12) <= sys.version_info < (3, 13, 4)

# Counts the queries, then lets pxr (or a program) ask for the platform.
COUNT = """
import platform, sys
calls = []
try:
    import _wmi
except ImportError:
    pass
else:
    query = _wmi.exec_query
    _wmi.exec_query = lambda text: calls.append(text) or query(text)
"""
ASK = """
import pxr.Tf
assert platform.system() == "Windows" and platform.machine() and platform.processor()
assert platform._wmi_query.__module__ == "platform", "the query was not put back"
assert not calls, calls
"""


def run(code: str, *python_path) -> None:
    env = dict(os.environ, PYTHONPATH=os.pathsep.join(str(p) for p in python_path))
    result = subprocess.run([sys.executable, "-c", code], env=env, capture_output=True, text=True, timeout=300)
    assert result.returncode == 0, result.stderr[-3000:]


@pytest.mark.skipif(not AFFECTED, reason="this Python's WMI queries are safe")
@pytest.mark.skipif(not os.environ.get("PRISM_TEST_PXR"), reason="no pxr")
def test_import_pxr_asks_no_wmi():
    pxr = os.environ["PRISM_TEST_PXR"]
    # The package, as a program imports it.
    run(COUNT + "import prismrt" + ASK, os.environ["PRISM_TEST_PACKAGE"], pxr)
    # At Python's start, as in the usdview package and with prism_env.ps1.
    run(COUNT + "assert platform._uname_cache" + ASK, ROOT / "tools" / "python_site", pxr)


def test_other_pythons_are_left_alone():
    run(f"""
import runpy, sys
if {AFFECTED}:
    sys.version_info = (3, 13, 4)
runpy.run_path({str(MODULE)!r})
assert "platform" not in sys.modules
""")


def test_an_unknown_platform_module_is_left_alone():
    run(f"""
import platform, runpy
platform.__dict__.pop("_wmi_query", None)
runpy.run_path({str(MODULE)!r})
assert platform._uname_cache is None
""")
