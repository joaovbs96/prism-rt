#!/usr/bin/env python3
"""Tests which workflow tools/ci/verify_attestations.sh takes for the builder of
each package and wheel of a release, with a stand-in for gh, and that it fails for
a file that no workflow builds, one without an attestation and an empty folder.
Skips without sh.

usage: verify_attestations_test.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
WORKFLOWS = {
    "windows.yml": ("prismrt-1.2.3-windows-x86_64.zip", "prismrt-viewer-1.2.3-windows-x86_64.zip",
                    "prismrt-viewer-1.2.3-windows-x86_64-setup.exe",
                    "prismrt-1.2.3-cp312-abi3-win_amd64.whl", "prismrt_mdl-1.2.3-py3-none-win_amd64.whl"),
    "linux.yml": ("prismrt-1.2.3-linux-x86_64.tar.gz", "prismrt-viewer-1.2.3-linux-x86_64.tar.gz",
                  "prismrt-1.2.3-cp312-abi3-manylinux_2_28_x86_64.whl"),
    "macos.yml": ("prismrt-1.2.3-macos-arm64.tar.gz", "prismrt-viewer-1.2.3-macos-arm64.dmg",
                  "prismrt-1.2.3-cp312-abi3-macosx_14_0_arm64.whl"),
}
GH = """#!/bin/sh
echo "$*" >> "$CALLS"
case $3 in *unattested*) exit 1 ;; esac
"""


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def verify(shell: str, base: Path, *names: str) -> tuple[int, list[str], str]:
    """The script's exit status, its gh calls and its output for a folder with these files."""
    box = Path(tempfile.mkdtemp(dir=base))
    (box / "gh").write_text(GH, encoding="ascii", newline="\n")
    (box / "gh").chmod(0o755)
    (box / "files").mkdir()
    for name in names:
        (box / "files" / name).write_text(name, encoding="ascii")
    environment = dict(os.environ, CALLS=(box / "calls").as_posix(), PATH=str(box) + os.pathsep + os.environ["PATH"])
    result = subprocess.run([shell, (ROOT / "tools/ci/verify_attestations.sh").as_posix(), "owner/repo", "abc", "refs/heads/main",
                             (box / "files").as_posix()], env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    calls = (box / "calls").read_text(encoding="utf-8").splitlines() if (box / "calls").exists() else []
    return result.returncode, calls, result.stdout


def main() -> int:
    shell = shutil.which("sh")
    if not shell:
        print("skipped: no sh")
        return 77
    with tempfile.TemporaryDirectory() as folder:
        base = Path(folder)
        for workflow, names in WORKFLOWS.items():
            status, calls, output = verify(shell, base, *names)
            check(status == 0 and len(calls) == len(names), f"{workflow}: exit {status}, calls {calls}\n{output}")
            for call in calls:
                check(f"--signer-workflow owner/repo/.github/workflows/{workflow} --signer-digest abc" in call and
                      "--source-ref refs/heads/main --source-digest abc" in call, f"{workflow}: {call}")
        for what, names in (("a file that no workflow builds", ("prismrt-1.2.3.tar.gz", WORKFLOWS["linux.yml"][0])),
                            ("a file without an attestation", ("prismrt-unattested-linux-x86_64.tar.gz",)),
                            ("an empty folder", ())):
            status, _, output = verify(shell, base, *names)
            check(status == 1 and "error: " in output, f"{what} fails: exit {status}\n{output}")
    print("verify attestations: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
