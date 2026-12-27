#!/usr/bin/env python3
"""Prints the version that names a package, its archive and its top-level folder: <version> for a
release build, <version>-dev-g<commit> for any other.

    package_version.py [--ref REF] [--commit COMMIT]
    package_version.py --check LABEL [--commit COMMIT]
    package_version.py --version-only [--commit COMMIT]

<version> is the version CMakeLists.txt states at the commit (default HEAD): project VERSION plus
PRISM_VERSION_SUFFIX. <commit> is its first seven hex digits, as the build information has.

With --ref, the build is a CI run and REF is the workflow's github.ref: a release build is one of
the tag v<version> or of main. A release publishes the packages of main's CI run of the tagged
commit, so those already carry the final name. A tag that names another version is an error. The
ref comes from the workflow, so a container or a shallow clone that cannot see the tags names the
build the same way.

Without --ref, the build is a local one: a release build is one of a commit that the tag
v<version> points at.

--check LABEL exits 1 unless LABEL is <version> or <version>-dev-g<commit> for the commit, the
check the package scripts make on a version they are given.

--version-only prints <version> alone: the line "version <version>" of a package's VERSION.txt.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent


def git(*args: str) -> str:
    return subprocess.run(["git", "-C", str(ROOT), *args], check=True, capture_output=True,
                          text=True).stdout


def version_at(commit: str) -> str:
    """CMakeLists.txt's version at the commit (tools/build_wheel.py read_version)."""
    text = git("show", f"{commit}:CMakeLists.txt")
    base = re.search(r"^\s*project\s*\(\s*PrismRT\s+VERSION\s+(\d+\.\d+\.\d+)", text, re.M | re.I)
    suffix = re.search(r'^set\(PRISM_VERSION_SUFFIX\s+"([^"]*)"\)', text, re.M)
    if not base:
        raise SystemExit("CMakeLists.txt names no project VERSION")
    return base.group(1) + (suffix.group(1) if suffix else "")


def label(commit: str, ref: str | None) -> str:
    version = version_at(commit)
    sha = git("rev-parse", "--short=7", f"{commit}^{{commit}}").strip()
    if ref is None:
        release = f"v{version}" in git("tag", "--points-at", f"{commit}^{{commit}}").split()
    elif ref.startswith("refs/tags/v"):
        if ref != f"refs/tags/v{version}":
            raise SystemExit(f"tag {ref[len('refs/tags/'):]} does not name version {version} (CMakeLists.txt)")
        release = True
    else:
        release = ref == "refs/heads/main"
    return version if release else f"{version}-dev-g{sha}"


def package_label(commit: str, given: str | None) -> tuple[str, str]:
    """(version, label) of a package of the commit. The label names the archive and its top-level folder; CI
    gives it (--package-version, from the workflow's ref: a shallow clone or a container cannot see the tags),
    a local build takes it from the tags. VERSION.txt names the version only."""
    version = version_at(commit)
    if given is None:
        return version, label(commit, None)
    check_label(given, version, git("rev-parse", "--short=7", f"{commit}^{{commit}}").strip())
    return version, given


def check_label(given: str, version: str, sha: str) -> None:
    if given not in (version, f"{version}-dev-g{sha}"):
        raise SystemExit(f"error: package version {given!r} is neither {version} nor {version}-dev-g{sha}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--commit", default="HEAD")
    parser.add_argument("--ref", help="the CI run's github.ref (omit for a local build)")
    parser.add_argument("--check", metavar="LABEL", help="check a label instead of printing one")
    parser.add_argument("--version-only", action="store_true", help="print the version without a dev suffix")
    args = parser.parse_args()
    if args.version_only:
        print(version_at(args.commit))
        return 0
    if args.check is None:
        print(label(args.commit, args.ref))
    else:
        package_label(args.commit, args.check)
    return 0


if __name__ == "__main__":
    sys.exit(main())
