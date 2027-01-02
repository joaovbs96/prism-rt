"""The self-test: ``python -m prismrt.self_test [report file]``.

Small scenes made in code render on the CPU and on the GPU devices, and a
report to attach to an issue is written (docs/self_test.md). The same test as
``PrismRT --self-test``; nothing is sent anywhere.
"""

from __future__ import annotations

import argparse
import os
import sys

from . import _prism


def run(report=None) -> tuple[int, str]:
    """Runs the self-test and returns its exit code (0: no test failed, 1: a
    test failed or no report could be written) and the report's path.
    ``report``: the file to write; default ``prismrt-self-test-<date>-<time>.txt``
    in the current folder. A file that is not a self-test report is not
    replaced. Progress is printed to standard output."""
    sys.stdout.flush()
    code, path = _prism._self_test(os.fspath(report) if report is not None else "")
    return code, str(path)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="python -m prismrt.self_test",
        description="Renders small test scenes on the CPU and the GPU and writes a report to attach to a GitHub issue.")
    parser.add_argument("report", nargs="?", help="the report file (default: prismrt-self-test-<date>-<time>.txt)")
    return run(parser.parse_args(argv).report)[0]


if __name__ == "__main__":
    sys.exit(main())
