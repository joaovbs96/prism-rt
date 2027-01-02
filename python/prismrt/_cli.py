"""The ``prismrt`` command: the PrismRT command line from the Python package.

``prismrt --scene scene.usda --camera /World/Camera --output image.exr`` takes
the arguments, environment variables and exit status of the PrismRT executable
(docs/python.md, "The prismrt command"). The package sets up its libraries
first, as for ``import prismrt``.
"""

from __future__ import annotations

import signal
import sys


def main() -> int:
    # Through prismrt.usd: the package's environment and libraries, then the
    # USD module, as for a script that loads a stage.
    from .usd import _native  # noqa: PLC0415

    # Ctrl-C ends the command as it ends the executable: Python's handler
    # would wait for the render to return.
    signal.signal(signal.SIGINT, signal.SIG_DFL)
    sys.stdout.flush()
    sys.stderr.flush()
    return _native._cli_main(["prismrt", *sys.argv[1:]])


if __name__ == "__main__":
    sys.exit(main())
