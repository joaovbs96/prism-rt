"""Fetch the website's images into docs/images/.

The full-size images that the site shows (the gallery, the guides, the examples
and their animations) live in a separate repository, so that the code repository
stays small. docs/images.lock pins one commit of it:

    url = https://github.com/joaovbs96/prism-rt-images.git
    commit = <40-character SHA>

This script makes docs/images/ a shallow checkout of exactly that commit. It needs
only Python and git. Run it from anywhere:

    python tools/docs/fetch_images.py           # fetch, or check what is there
    python tools/docs/fetch_images.py --check   # check only; never touches the network

It does nothing when docs/images/ is already a clean checkout of the pinned
commit, so it is cheap to run before every build (the site hooks run it). After a
change to the pin it fetches the new commit. It stops with an error, and changes
nothing, when docs/images/ holds files that are not a checkout of the images
repository or has local changes. PRISM_IMAGES_URL overrides the URL, for
example with a local clone; the commit must still match the pin.
"""

import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from pinned_checkout import Checkout, FetchError  # noqa: E402,F401

IMAGES = Checkout("the site images", ROOT / "docs" / "images.lock", ROOT / "docs" / "images", "PRISM_IMAGES_URL")
ensure = IMAGES.ensure


if __name__ == "__main__":
    IMAGES.main(__doc__.split("\n\n")[0])
