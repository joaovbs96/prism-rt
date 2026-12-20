#!/usr/bin/env python3
"""Runs a command again when it fails, with exponential backoff.

    retry.py [--attempts N] [--delay SECONDS] [--max-delay SECONDS] [--summary TITLE] -- command [args...]

For downloads and package installs (the defaults: 4 attempts, 5 s then 10 s then 20 s apart),
and, with --attempts 2 and --summary, for the one retry of a dependency build step. Every
retry is announced as a workflow warning; with --summary a note naming the title and the
failed attempt also goes to the step summary (GITHUB_STEP_SUMMARY), so a build that passed
only on its second try shows in the run. The exit status is the last attempt's.

Never wrap tests or the PrismRT build with it: a failure there is a result, not a network error.
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
import time


def run(command: list[str], attempts: int, delay: float, max_delay: float, summary: str = "",
        sleep=time.sleep, summary_file: str | None = None) -> int:
    status = 0
    for attempt in range(1, attempts + 1):
        status = subprocess.call(command)
        if status == 0:
            return 0
        if attempt == attempts:
            break
        wait = min(delay * 2 ** (attempt - 1), max_delay)
        shown = " ".join(command)[:200]
        print(f"::warning::attempt {attempt} of {attempts} failed (exit {status}): {shown}; "
              f"retrying in {wait:g} s", flush=True)
        if summary and summary_file:
            with open(summary_file, "a", encoding="utf-8") as out:
                out.write(f"- **{summary}**: attempt {attempt} of {attempts} failed (exit {status}); retried\n")
        sleep(wait)
    return status


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--attempts", type=int, default=4)
    parser.add_argument("--delay", type=float, default=5.0)
    parser.add_argument("--max-delay", type=float, default=60.0)
    parser.add_argument("--summary", default="", help="title of the step summary note written on a retry")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command or args.attempts < 1:
        parser.error("a command and --attempts >= 1 are required")
    return run(command, args.attempts, args.delay, args.max_delay, args.summary,
               summary_file=os.environ.get("GITHUB_STEP_SUMMARY"))


if __name__ == "__main__":
    sys.exit(main())
