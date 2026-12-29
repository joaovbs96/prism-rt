#!/usr/bin/env python3
"""Tests where tools/build_viewer.py takes the viewer's and its host's sources from: a clone of
the repository at the pinned commit, or a checkout that was given, which must be at that commit;
the viewer's crate of the host's repository must be at the host's commit.
Also tools/ci/check_viewer_commits.py, which looks for both commits before a build.

usage: viewer_sources_test.py
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tools/ci")]
import build_viewer  # noqa: E402
import check_viewer_commits  # noqa: E402

REPOSITORY = "owner/viewer"


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def git(folder: Path, *args: str) -> str:
    options = ("user.name=test", "user.email=test@example.com", "commit.gpgsign=false")
    return subprocess.run(["git", "-C", str(folder), *(word for option in options for word in ("-c", option)), *args],
                          check=True, capture_output=True, text=True).stdout.strip()


def commit(folder: Path, text: str) -> str:
    (folder / "file").write_text(text)
    git(folder, "add", "file")
    git(folder, "commit", "--quiet", "-m", text)
    return git(folder, "rev-parse", "HEAD")


def main() -> int:
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        source = base / f"sources/{REPOSITORY}.git"
        source.mkdir(parents=True)
        git(source, "init", "--quiet")
        commits = [commit(source, text) for text in ("first", "second")]
        # The repositories of this folder in place of GitHub's.
        os.environ.update(GIT_CONFIG_COUNT="1", GIT_CONFIG_KEY_0=f"url.{(base / 'sources').as_uri()}/.insteadOf",
                          GIT_CONFIG_VALUE_0="https://github.com/")
        args = argparse.Namespace(work_dir=base / "work", allow_other_commit=False)
        pins = {"repository": REPOSITORY, "commit": commits[0],
                "host_repository": REPOSITORY, "host_commit": commits[1]}
        check(check_viewer_commits.missing_commits(pins, 1) == [], "both commits are there")
        pins |= {"commit": "0" * 40, "host_repository": "owner/other"}
        missing = check_viewer_commits.missing_commits(pins, 1)
        check(missing == [f"{REPOSITORY} {'0' * 40}", f"owner/other {commits[1]}"], f"what is missing: {missing}")

        clone = build_viewer.checkout(None, REPOSITORY, commits[0], args)
        check(clone.is_relative_to(args.work_dir) and git(clone, "rev-parse", "HEAD") == commits[0], "a clone")
        try:
            build_viewer.checkout(None, REPOSITORY, "0" * 40, args)
            check(False, "a commit that the repository does not have stops the build")
        except subprocess.CalledProcessError:
            pass
        git(clone, "remote", "set-url", "origin", (base / "nowhere").as_uri())
        check(build_viewer.checkout(None, REPOSITORY, commits[1], args) == clone and
              git(clone, "rev-parse", "HEAD") == commits[1], "a clone that has the commit needs no network")

        check(build_viewer.checkout(source, REPOSITORY, commits[1], args) == source, "a checkout at the commit")
        try:
            build_viewer.checkout(source, REPOSITORY, commits[0], args)
        except SystemExit as error:
            check(commits[0] in str(error) and commits[1] in str(error), f"the message names both commits: {error}")
        else:
            check(False, "a checkout at another commit stops the build")
        args.allow_other_commit = True
        check(build_viewer.checkout(source, REPOSITORY, commits[0], args) == source, "--allow-other-commit")

        viewer = base / "viewer"
        viewer.mkdir()
        lock = '[[package]]\nname = "connection"\nsource = "git+https://github.com/{0}?rev={1}#{1}"\n'.format
        (viewer / "Cargo.lock").write_text(lock("owner/viewer-kit", commits[0]) + lock(REPOSITORY, commits[1]))
        build_viewer.check_host_crates(viewer, REPOSITORY, source)
        for text, found in ((lock("owner/viewer-kit", commits[1]), "no commit"), (lock(REPOSITORY, commits[0]), commits[0]),
                            (lock(REPOSITORY, commits[1]) + lock(REPOSITORY, commits[0]), ", ".join(sorted(commits)))):
            (viewer / "Cargo.lock").write_text(text)
            try:
                build_viewer.check_host_crates(viewer, REPOSITORY, source)
            except SystemExit as error:
                check(f"{REPOSITORY} at {found}; the host is built from {commits[1]}" in str(error),
                      f"the message names the commits: {error}")
            else:
                check(False, f"the viewer's crate at {found} and not at the host's commit stops the build")
        os.environ.update(build_viewer.redirect("owner/kit", source))
        for repository in ("owner/kit", REPOSITORY):
            check(git(viewer, "ls-remote", f"https://github.com/{repository}", "HEAD").startswith(commits[1]),
                  f"git takes {repository} from its folder")

        tree, cache = base / "tree", base / "tree/CMakeCache.txt"
        build_viewer.discard_other_source(tree, source)
        tree.mkdir()
        cache.write_text(f"CMAKE_HOME_DIRECTORY:INTERNAL={source.as_posix()}\n")
        build_viewer.discard_other_source(tree, source)
        check(cache.is_file(), "the build folder of the same source stays")
        build_viewer.discard_other_source(tree, clone)
        check(not tree.exists(), "the build folder of another source goes")
    print("viewer sources: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
