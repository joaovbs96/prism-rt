"""Make external/samples/ from the scenes that assets/scenes keeps, for a trial build.

A trial build has no access to the repository of the sample scenes. This script puts the
three scenes of this repository into the same layout, a folder for each with its files,
README.md and LICENSE.md, and commits them there. The files, the date and the author are
fixed, so the commit is always the one that external/samples.lock pins on this branch, and
every script that reads the pinned scenes works without a change.

    python tools/ci/local_samples.py
"""

import os
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import fetch_samples  # noqa: E402

SCENES = {
    "CornellBox": ("The Cornell box, a classic test of light that bounces between walls.", ["CornellBox.usda"]),
    "InOneWeekend": ("Many small spheres and three large ones.", ["InOneWeekend.usda", "InOneWeekend_sky.exr"]),
    "QuadTest": ("Five quads around the view.", ["QuadTest.usda", "QuadTest_sky.exr"]),
}
SKY = "\nThe sky is a computed gradient, after the one in *Ray Tracing in One Weekend* by Peter Shirley.\n"
LICENSE = ("# Licence of {name}\n\nAll files in this folder are under "
           "[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) (SPDX `CC-BY-4.0`). The copyright notice is in "
           "`ATTRIBUTION.md` of the assets folder, the legal code at "
           "<https://creativecommons.org/licenses/by/4.0/legalcode>.\n")
README = "# {name}\n\n{about}\n\nThe licence is in [LICENSE.md](LICENSE.md).\n"
FIXED = {"GIT_%s_%s" % (who, what): value for who in ("AUTHOR", "COMMITTER")
         for what, value in (("NAME", "trial"), ("EMAIL", "trial@example.com"), ("DATE", "2026-01-01T00:00:00+0000"))}


def git(*args, cwd, environment=None):
    return subprocess.run(["git", "-c", "core.autocrlf=false", "-c", "core.fileMode=false", "-c", "commit.gpgSign=false",
                           "-c", "core.hooksPath=.git/no-hooks", *args],
                          cwd=cwd, check=True, capture_output=True, env=environment).stdout


def main():
    dest = fetch_samples.SAMPLES.dest
    if dest.exists() and any(dest.iterdir()):
        sys.exit("%s is not empty" % dest)
    for name, (about, files) in SCENES.items():
        folder = dest / "scenes" / name
        folder.mkdir(parents=True)
        for file in files:
            # The committed bytes: a checkout on Windows can have other line endings.
            (folder / file).write_bytes(git("cat-file", "blob", "HEAD:assets/scenes/" + file, cwd=ROOT))
        text = LICENSE.format(name=name) + (SKY if len(files) > 1 else "")
        (folder / "LICENSE.md").write_bytes(text.encode())
        (folder / "README.md").write_bytes(README.format(name=name, about=about).encode())
    links = "".join("- [%s](scenes/%s/README.md)\n" % (name, name) for name in SCENES)
    (dest / "README.md").write_bytes(("# Scenes of a trial build\n\n" + links).encode())
    (dest / "LICENSE").write_bytes(b"Each folder in scenes has its licence in LICENSE.md.\n")
    git("init", "--quiet", "--object-format=sha1", cwd=dest)
    git("add", ".", cwd=dest)
    git("commit", "--quiet", "--message", "Scenes of a trial build", cwd=dest, environment={**os.environ, **FIXED})
    print(git("rev-parse", "HEAD", cwd=dest).decode().strip())
    fetch_samples.ensure(check_only=True)


if __name__ == "__main__":
    main()
