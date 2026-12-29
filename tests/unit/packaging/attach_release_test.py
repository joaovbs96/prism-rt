#!/usr/bin/env python3
"""Tests tools/ci/attach_release.sh with stand-ins for gh and for the assets:
a missing release is made as a draft, a draft gets the files again, a
published one is not changed and must have the same checksums, and an error of
gh is tried again, never taken for a missing release. With --require-published,
only a published release with the same checksums passes. Skips without sh.

usage: attach_release_test.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SUMS = "prismrt-1.2.3-SHA256SUMS.txt"
STAND_INS = {
    # The release is a draft (RELEASE=true), published (false) or missing (empty),
    # and the first ERRORS views fail.
    "bin/gh": """#!/bin/sh
echo "$*" >> "$BOX/calls"
case $2 in
view)
  [ "$(grep -c '^release view' "$BOX/calls")" -gt "$ERRORS" ] || { echo "connection reset" >&2; exit 1; }
  [ -n "$RELEASE" ] || { echo "release not found" >&2; exit 1; }
  echo "$RELEASE" ;;
download) echo "$PUBLISHED" ;;
esac
""",
    "bin/python3": '#!/bin/sh\nexec "$PYTHON" "$@"\n',
    "bin/sleep": "#!/bin/sh\n",
    "release_assets.py": f"""
import sys
from pathlib import Path
out = Path(sys.argv[sys.argv.index("--out") + 1])
(out / "prismrt-1.2.3-macos-arm64.tar.gz").write_text("package", encoding="ascii")
(out / "{SUMS}").write_text("these files\\n", encoding="ascii", newline="\\n")
""",
}


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def attach(shell: str, base: Path, release: str = "", published: str = "these files", errors: int = 0,
           publish: bool = True, required: bool = False) -> tuple[int, list[str], str]:
    """The script's exit status, its gh calls and its output."""
    box = Path(tempfile.mkdtemp(dir=base))
    for name, text in STAND_INS.items():
        (box / name).parent.mkdir(exist_ok=True)
        (box / name).write_text(text, encoding="ascii", newline="\n")
        (box / name).chmod(0o755)
    shutil.copy(ROOT / "tools/ci/attach_release.sh", box)
    environment = dict(os.environ, BOX=box.as_posix(), RUNNER_TEMP=box.as_posix(), RELEASE=release, PUBLISHED=published,
                       ERRORS=str(errors), PYTHON=Path(sys.executable).as_posix(),
                       PATH=str(box / "bin") + os.pathsep + os.environ["PATH"])
    environment.pop("GITHUB_STEP_SUMMARY", None)
    result = subprocess.run([shell, (box / "attach_release.sh").as_posix(), "--version", "1.2.3", "--tag", "v1.2.3",
                             "--packages", "packages", "--wheels", "wheels", *(["--publish"] if publish else []),
                             *(["--require-published"] if required else [])],
                            env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    calls = (box / "calls").read_text(encoding="utf-8").splitlines() if (box / "calls").exists() else []
    return result.returncode, calls, result.stdout


def main() -> int:
    shell = shutil.which("sh")
    if not shell:
        print("skipped: no sh")
        return 77
    with tempfile.TemporaryDirectory() as folder:
        cases = (
            ("a missing release is made", dict(), 0, ["view", "create"]),
            ("a draft gets the files", dict(release="true"), 0, ["view", "upload"]),
            ("a published release with these files is left alone", dict(release="false"), 0, ["view", "download"]),
            ("a published release with other files stops the run", dict(release="false", published="other files"), 1,
             ["view", "download"]),
            ("an error is not a missing release", dict(errors=1), 0, ["view", "view", "create"]),
            ("an error that stays fails the run", dict(errors=9), 1, ["view"] * 3),
            ("a rehearsal calls no gh", dict(publish=False), 0, []),
            ("before PyPI: a missing release stops the run", dict(required=True), 1, ["view"]),
            ("before PyPI: a draft stops the run", dict(release="true", required=True), 1, ["view"]),
            ("before PyPI: a published release with these files passes", dict(release="false", required=True), 0,
             ["view", "download"]),
            ("before PyPI: other files stop the run", dict(release="false", published="other files", required=True), 1,
             ["view", "download"]),
            ("before PyPI: an error is tried again", dict(release="false", errors=1, required=True), 0,
             ["view", "view", "download"]),
            ("before PyPI: a rehearsal is refused", dict(publish=False, required=True), 2, []),
        )
        for what, options, expected, commands in cases:
            status, calls, output = attach(shell, Path(folder), **options)
            check(status == expected and [call.split()[1] for call in calls] == commands,
                  f"{what}: exit {status}, calls {calls}\n{output}")
            for call in calls:
                if call.split()[1] in ("create", "upload"):
                    check("macos-arm64.tar.gz" in call and SUMS in call, f"{what}: every file is attached ({call})")
                    check(("--draft" if "create" in call else "--clobber") in call, f"{what}: {call}")
    print("attach release: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
