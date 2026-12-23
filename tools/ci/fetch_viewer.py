#!/usr/bin/env python3
"""Gets the sources of PrismRT Viewer and its Hydra host at the commits of tools/deps.json
("viewer"), for tools/build_viewer.py.

    fetch_viewer.py <folder>

Makes <folder>/viewer and <folder>/host. The sources are not public: VIEWER_REPOSITORY and
VIEWER_HOST_REPOSITORY name the repositories on GitHub (<owner>/<name>), VIEWER_KEY and
VIEWER_HOST_KEY are their read-only deploy keys. CI's log is public, so nothing that Git says is
shown: a checkout names the commit's subject. A key is on the disk only while Git runs.
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
# GitHub's SSH host key, from https://api.github.com/meta.
HOST_KEY = "github.com ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl"


def fetch(variable: str, commit: str, folder: Path) -> None:
    """Checks out the commit of <variable>_REPOSITORY, read with <variable>_KEY."""
    repository, key = (os.environ.get(f"{variable}_{name}", "").strip() for name in ("REPOSITORY", "KEY"))
    if not repository or not key:
        raise SystemExit(f"{variable}_REPOSITORY and {variable}_KEY must both be set")
    with tempfile.TemporaryDirectory() as directory:
        key_file, hosts = Path(directory) / "key", Path(directory) / "hosts"
        key_file.touch(mode=0o600)
        key_file.write_bytes(f"{key}\n".replace("\r\n", "\n").encode())
        hosts.write_bytes(f"{HOST_KEY}\n".encode())
        ssh = (f'ssh -F none -i "{key_file.as_posix()}" -o IdentitiesOnly=yes -o StrictHostKeyChecking=yes '
               f'-o "UserKnownHostsFile={hosts.as_posix()}"')
        environment = dict(os.environ, GIT_SSH_COMMAND=ssh, GIT_TERMINAL_PROMPT="0")
        for command in (["init", str(folder)],
                        ["-C", str(folder), "fetch", "--depth", "1", f"git@github.com:{repository}.git", commit],
                        ["-C", str(folder), "checkout", "--force", "--detach", commit]):
            if subprocess.run(["git", *command], env=environment, capture_output=True).returncode:
                raise SystemExit(f"Git could not get {commit} of {variable}_REPOSITORY: check that the commit "
                                 f"is on GitHub and that {variable}_KEY is a deploy key of that repository")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("folder", type=Path)
    folder = parser.parse_args().folder
    pins = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))["viewer"]
    for variable, name, commit in (("VIEWER", "viewer", pins["commit"]), ("VIEWER_HOST", "host", pins["host_commit"])):
        fetch(variable, commit, folder / name)
        print(f"{folder / name}: {commit}")


if __name__ == "__main__":
    main()
