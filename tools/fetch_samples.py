"""Fetch the sample scenes into external/samples/.

The sample scenes live in a separate repository, so that this one stays small. Each has a folder of its
own: scenes/<Name>/<Name>.usda with its other files, README.md and LICENSE.md.
external/samples.lock pins one commit of it. This script makes external/samples/, which
git ignores, a shallow checkout of exactly that commit. Run it from anywhere:

    python tools/fetch_samples.py           # fetch, or check what is there
    python tools/fetch_samples.py --check   # check only; never touches the network
    python tools/fetch_samples.py --installed <prefix>/bin/assets
                                            # check, and that this installation has the scenes

It does nothing when external/samples/ is already a clean checkout of the pinned commit, and
stops with an error when it holds other files or local changes (tools/pinned_checkout.py).
PRISM_SAMPLES_URL overrides the URL, for example with a local clone; the commit must still
match the pin.

A build does not need the scenes: with them, CMake installs and tests them. Without them it installs the
copies of three simple ones that assets/scenes keeps for the tests and examples. The packages, the website
and its downloads need the fetched scenes.
"""

import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from pinned_checkout import Checkout, FetchError  # noqa: E402

SAMPLES = Checkout("the sample scenes", ROOT / "external" / "samples.lock", ROOT / "external" / "samples",
                   "PRISM_SAMPLES_URL")
ensure = SAMPLES.ensure


def scenes(root=ROOT):
    """The .usda files of the sample scenes, each in its folder. Without the fetched ones, the copies in assets/scenes."""
    fetched = sorted(scene for scene in (root / "external/samples/scenes").glob("*/*.usda")
                     if scene.stem == scene.parent.name)
    return fetched or sorted((root / "assets/scenes").glob("*.usda"))


def check_installed(assets, samples=SAMPLES.dest):
    """Raise unless the assets folder of an installation has every file of the fetched scenes, and each scene once."""
    files = [path.relative_to(samples) for path in (samples / "scenes").rglob("*") if path.is_file()]
    missing = sorted(path.as_posix() for path in files if not (assets / path).is_file())
    if missing or not files:
        raise FetchError("%s lacks %s. Configure and build PrismRT again after the scenes are fetched."
                         % (assets, ", ".join(missing) or "the sample scenes"))
    twice = sorted(path.name for path in (assets / "scenes").iterdir() if path.is_file())
    if twice:
        raise FetchError("%s/scenes has files outside the folders of the scenes: %s. Install into an empty folder."
                         % (assets, ", ".join(twice)))


def require_installed(assets):
    """For the packages: stop unless the pinned scenes are fetched and installed in the assets folder."""
    try:
        ensure(check_only=True)
        check_installed(assets)
    except FetchError as e:
        sys.exit("the package needs the sample scenes (python tools/fetch_samples.py): %s" % e)


if __name__ == "__main__":
    SAMPLES.main(__doc__.split("\n\n")[0], check_installed)
