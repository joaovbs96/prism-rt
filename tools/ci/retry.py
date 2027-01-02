#!/usr/bin/env python3
"""Runs a command again when it fails, with exponential backoff.

    retry.py [--attempts N] [--delay SECONDS] [--max-delay SECONDS] [--summary TITLE]
             [--remove PATTERN]... -- command [args...]

For downloads, package installs and dependency builds. Never for tests or the
PrismRT build: a failure there is a result, not a network error.

Every retry is a workflow warning; with --summary it is also a line in the step
summary (GITHUB_STEP_SUMMARY). The files and folders that match a --remove
pattern are deleted before another attempt: the install prefix a failed attempt
left, which the dependency scripts refuse to write into. The exit status is the
last attempt's.
"""
from __future__ import annotations

import argparse
import glob
import os
import shutil
import subprocess
import sys
import time


def remove(patterns: list[str]) -> None:
    for pattern in patterns:
        for path in glob.glob(pattern):
            if os.path.isdir(path) and not os.path.islink(path):
                shutil.rmtree(path)
            else:
                os.remove(path)


def run(command: list[str], attempts: int, delay: float, max_delay: float, summary: str = "",
        leftovers: list[str] | None = None, sleep=time.sleep, summary_file: str | None = None) -> int:
    attempt = 1
    while True:
        status = subprocess.call(command)
        if status == 0 or attempt >= attempts:
            return status
        wait = min(delay * 2 ** (attempt - 1), max_delay)
        shown = " ".join(command)[:200]
        print(f"::warning::attempt {attempt} of {attempts} failed (exit {status}): {shown}; "
              f"retrying in {wait:g} s", flush=True)
        if summary and summary_file:
            with open(summary_file, "a", encoding="utf-8") as out:
                out.write(f"- **{summary}**: attempt {attempt} of {attempts} failed (exit {status}); retried\n")
        sleep(wait)
        remove(leftovers or [])
        attempt += 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--attempts", type=int, default=4)
    parser.add_argument("--delay", type=float, default=5.0)
    parser.add_argument("--max-delay", type=float, default=60.0)
    parser.add_argument("--summary", default="", help="title of the step summary line written on a retry")
    parser.add_argument("--remove", action="append", default=[], metavar="PATTERN",
                        help="files and folders deleted before another attempt")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command or args.attempts < 1:
        parser.error("a command and --attempts >= 1 are required")
    return run(command, args.attempts, args.delay, args.max_delay, args.summary, args.remove,
               summary_file=os.environ.get("GITHUB_STEP_SUMMARY"))


if __name__ == "__main__":
    sys.exit(main())
