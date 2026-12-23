"""``python -m prismrt.self_test`` on the CPU, and the file it must not replace."""

import os
import subprocess
import sys


def self_test(report):
    env = dict(os.environ, PRISM_DEVICE="cpu")
    # The child needs the package where conftest.py found it.
    package = os.environ.get("PRISM_TEST_PACKAGE")
    if package:
        env["PYTHONPATH"] = os.pathsep.join(filter(None, [package, env.get("PYTHONPATH")]))
    return subprocess.run([sys.executable, "-m", "prismrt.self_test", str(report)], env=env, capture_output=True,
                          text=True, timeout=540)


def test_keeps_another_file(tmp_path):
    other = tmp_path / "shot.usda"
    other.write_text("#usda 1.0\n")
    assert self_test(other).returncode == 1
    assert other.read_text() == "#usda 1.0\n"


def test_report(tmp_path):
    report = tmp_path / "report.txt"
    run = self_test(report)
    assert run.returncode == 0, run.stdout + run.stderr
    text = report.read_text(encoding="utf-8")
    assert "Result: passed on the CPU; no graphics card tested" in text
    assert "[passed] cpu motion_blur" in text
