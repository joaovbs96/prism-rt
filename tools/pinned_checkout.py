"""A checkout of another repository at the commit that a lock file pins.

tools/docs/fetch_images.py and tools/fetch_samples.py use it. The lock file has two lines:

    url = https://github.com/<owner>/<repository>.git
    commit = <40-character SHA>

fetch() makes a folder a shallow checkout of exactly that commit. It does nothing when the
folder is one already, and stops with an error, and changes nothing, when the folder holds
files that are not a checkout or has local changes. It needs only Python and git.
"""

import argparse
import os
import pathlib
import re
import subprocess
import sys
from typing import NamedTuple


class FetchError(RuntimeError):
    pass


def read_lock(path):
    """The url and commit of the lock file."""
    values = {}
    try:
        text = path.read_text(encoding="utf-8")
    except OSError as e:
        raise FetchError("cannot read %s: %s" % (path, e))
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, sep, value = line.partition("=")
        if not sep:
            raise FetchError("%s: not a 'key = value' line: %r" % (path, line))
        values[key.strip()] = value.strip()
    url, commit = values.get("url"), values.get("commit", "").lower()
    if not url:
        raise FetchError("%s has no url" % path)
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise FetchError("%s: commit must be a full 40-character SHA, not %r" % (path, commit))
    return url, commit


def git(*args, cwd, check=True):
    try:
        result = subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True)
    except OSError as e:
        raise FetchError("cannot run git: %s" % e)
    if check and result.returncode != 0:
        raise FetchError("git %s failed:\n%s" % (" ".join(args), (result.stderr or result.stdout).strip()))
    return result


def state(dest):
    """'missing', 'empty', 'foreign' or the commit that dest/ has checked out."""
    if not dest.exists():
        return "missing"
    if not any(dest.iterdir()):
        return "empty"
    if not (dest / ".git").exists():
        return "foreign"
    # The checkout's own top level: a folder inside another repository answers
    # with that repository's top level instead.
    top = git("rev-parse", "--show-toplevel", cwd=dest, check=False)
    if top.returncode != 0 or pathlib.Path(top.stdout.strip()).resolve() != dest.resolve():
        return "foreign"
    head = git("rev-parse", "HEAD", cwd=dest, check=False)
    if head.returncode == 0:
        return head.stdout.strip().lower()
    # A first fetch that failed leaves only .git.
    return "empty" if len(list(dest.iterdir())) == 1 else "foreign"


def verify(commit, dest):
    """Raise unless dest/ is a clean checkout of commit."""
    have = state(dest)
    if have in ("missing", "empty"):
        raise FetchError("%s is not there. Run this script without --check to fetch it." % dest)
    if have != commit:
        raise FetchError("%s is at %s, not at the pinned commit %s" % (dest, have, commit))
    dirty = git("status", "--porcelain", "--untracked-files=all", cwd=dest).stdout.strip()
    if dirty:
        raise FetchError("%s has local changes:\n%s\nDelete the folder and run this script again."
                         % (dest, dirty))


def fetch(url, commit, dest, what):
    """Make dest/ a clean shallow checkout of commit; return True if it fetched."""
    have = state(dest)
    if have == commit:
        verify(commit, dest)
        return False
    if have == "foreign":
        raise FetchError("%s holds files that are not a checkout of the repository. "
                         "Move them away and run this script again." % dest)
    if have in ("missing", "empty"):
        dest.mkdir(parents=True, exist_ok=True)
        git("init", "--quiet", cwd=dest)
    else:
        # Another commit of the repository: only move a clean checkout.
        dirty = git("status", "--porcelain", "--untracked-files=all", cwd=dest).stdout.strip()
        if dirty:
            raise FetchError("%s has local changes, so it is not moved to the pinned commit:\n%s"
                             % (dest, dirty))
    print("Fetching %s %s from %s" % (what, commit[:12], url))
    git("fetch", "--quiet", "--depth", "1", "--no-tags", url, commit, cwd=dest)
    fetched = git("rev-parse", "FETCH_HEAD", cwd=dest).stdout.strip().lower()
    if fetched != commit:
        raise FetchError("fetched %s, not the pinned commit %s" % (fetched, commit))
    git("-c", "advice.detachedHead=false", "checkout", "--quiet", "--force", "--detach", commit, cwd=dest)
    verify(commit, dest)
    return True


class Checkout(NamedTuple):
    what: str           # "the site images"
    lock: pathlib.Path
    dest: pathlib.Path
    variable: str       # the environment variable that replaces the lock file's url

    def ensure(self, check_only=False):
        """Fetch (or with check_only, only verify) the pinned commit; raise FetchError on failure."""
        url, commit = read_lock(self.lock)
        if check_only:
            verify(commit, self.dest)
            return False
        return fetch(os.environ.get(self.variable) or url, commit, self.dest, self.what)

    def main(self, description, check_folder=None):
        """The command line. check_folder(folder) checks the folder of --installed."""
        parser = argparse.ArgumentParser(description=description)
        parser.add_argument("--check", action="store_true",
                            help="only check that the folder is a clean checkout of the pinned commit")
        if check_folder:
            parser.add_argument("--installed", type=pathlib.Path, metavar="ASSETS",
                                help="only check, and check that this assets folder of an installation has every file")
        args = parser.parse_args()
        installed = args.installed if check_folder else None
        try:
            fetched = self.ensure(check_only=args.check or installed is not None)
            if installed is not None:
                check_folder(installed)
            _, commit = read_lock(self.lock)
        except FetchError as e:
            sys.exit("%s: error: %s" % (pathlib.Path(sys.argv[0]).name, e))
        print("%s is at %s%s" % (self.dest, commit[:12], " (fetched)" if fetched else ""))
