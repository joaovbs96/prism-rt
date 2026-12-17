#!/usr/bin/env python3
"""Checks that tests a parallel CTest run may run at the same time do not
write the same files.

    python3 tools/check_test_isolation.py --build-dir DIR [--config RelWithDebInfo] [--ctest EXE]

What each registered test writes is read from `ctest --show-only=json-v1`:
the paths after output options (--output, -o, ...), the script parameters
that name outputs, work folders or caches (-DOUTPUT=, -DOUT=, -DDIR=,
-DWORK=, -DCACHE=, ...), the folders a `cmake -E rm -rf` or
`remove_directory` test removes, and the cache folder of its environment
(PRISM_CACHE_DIR). Two tests that write the same path must share a
RESOURCE_LOCK, which keeps CTest from running them together, or be
ordered: one requires a fixture the other sets up, or depends on it (a
folder cleared before the render that fills it). Otherwise the path is
reported and the exit status is 1. prism_hydra_render's positional output
is read too, and a render batch test (cmake/PrismRenderBatches.cmake) writes
what the cases of its manifest write.

The build tree's shared test cache (test-cache) is exempt: the cache is
made for concurrent processes, and no test removes it. Paths a test passes
in other ways (other positional arguments, paths inside scripts) are not seen.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

# Options followed by a path the test writes.
OUTPUT_OPTIONS = {"--output", "-o", "--out", "--output-dir", "--out-dir", "--output-prefix"}
# Script parameters (-D<NAME>=<path>) that name what the script writes.
OUTPUT_PARAMETERS = {"OUTPUT", "OUT", "OUTPUT_DIR", "RENDER_OUTPUT", "DIR", "WORK", "WORK_DIR", "CACHE"}
REMOVE_COMMANDS = (["-E", "rm", "-rf"], ["-E", "rm", "-r"], ["-E", "remove_directory"])
SHARED_CACHE = "test-cache"


def normalized(path: str) -> str:
    return os.path.normcase(os.path.normpath(path))


def properties(test: dict) -> dict[str, object]:
    return {entry["name"]: entry["value"] for entry in test.get("properties", [])}


def hydra_render_output(arguments: list[str]) -> str | None:
    """prism_hydra_render's positional output: `scene camera output ...` or
    `scene --render-settings path|default folder ...`."""
    if len(arguments) >= 4 and arguments[1] == "--render-settings":
        return arguments[3]
    if len(arguments) >= 3 and not arguments[0].startswith("--") and not arguments[1].startswith("--"):
        return arguments[2]
    return None


def manifest_commands(command: list[str]) -> list[list[str]]:
    """The commands of the cases a render batch test runs (--manifest FILE,
    cmake/PrismRenderBatches.cmake), each as its tool's command line."""
    for i, argument in enumerate(command[:-1]):
        if argument == "--manifest":
            manifest = json.loads(Path(command[i + 1]).read_text(encoding="utf-8"))
            tool = "prism_hydra_render" if manifest.get("tool") == "hydra" else "PrismRT"
            return [[tool, *case.get("args", [])] for case in manifest.get("cases", [])]
    return []


def written_paths(test: dict, build_dir: str) -> set[str]:
    """The paths inside the build tree that `test` writes, normalized. A
    render batch writes what each of its cases writes."""
    command = test.get("command") or []
    paths = command_paths(command, test, build_dir)
    for case_command in manifest_commands(command):
        paths |= command_paths(case_command, {}, build_dir)
    return paths


def command_paths(command: list[str], test: dict, build_dir: str) -> set[str]:
    """The paths inside the build tree that a command (with the test's
    environment) writes, normalized."""
    root = normalized(build_dir)
    shared = normalized(os.path.join(build_dir, SHARED_CACHE))
    found: list[str] = []
    if command and Path(command[0]).stem == "prism_hydra_render":
        output = hydra_render_output(command[1:])
        if output:
            found.append(output)
    for i, argument in enumerate(command[1:], 1):
        parameter = re.match(r"^-D(\w+)=(.+)$", argument)
        if parameter and parameter.group(1) in OUTPUT_PARAMETERS:
            found.append(parameter.group(2))
        elif command[i - 1] in OUTPUT_OPTIONS:
            found.append(argument)
        elif "=" in argument and argument.split("=", 1)[0] in OUTPUT_OPTIONS:
            found.append(argument.split("=", 1)[1])
    for remove in REMOVE_COMMANDS:
        n = len(remove)
        for i in range(1, len(command) - n + 1):
            if command[i:i + n] == remove:
                found.extend(command[i + n:])
    environment = properties(test).get("ENVIRONMENT") or []
    for entry in environment:
        if entry.startswith("PRISM_CACHE_DIR="):
            found.append(entry.split("=", 1)[1])
    paths = set()
    for path in found:
        path = normalized(path)
        if path != shared and (path == root or path.startswith(root + os.sep)) and path != root:
            paths.add(path)
    return paths


def predecessors(tests: list[dict]) -> dict[str, set[str]]:
    """Per test, the tests CTest runs before it: the setups of the fixtures it
    requires and the tests it depends on, and theirs."""
    setups: dict[str, set[str]] = {}
    for test in tests:
        for fixture in properties(test).get("FIXTURES_SETUP") or []:
            setups.setdefault(fixture, set()).add(test["name"])
    direct = {}
    for test in tests:
        own = properties(test)
        direct[test["name"]] = set(own.get("DEPENDS") or []).union(
            *(setups.get(fixture, set()) for fixture in own.get("FIXTURES_REQUIRED") or []))
    closed: dict[str, set[str]] = {}
    for name in direct:
        seen: set[str] = set()
        stack = list(direct[name])
        while stack:
            current = stack.pop()
            if current not in seen and current != name:
                seen.add(current)
                stack.extend(direct.get(current, ()))
        closed[name] = seen
    return closed


def apart(first: dict, second: dict, before: dict[str, set[str]]) -> bool:
    """Whether CTest never runs the two tests at the same time: they share a
    resource lock, or one runs before the other."""
    a, b = properties(first), properties(second)
    if set(a.get("RESOURCE_LOCK") or []) & set(b.get("RESOURCE_LOCK") or []):
        return True
    return first["name"] in before.get(second["name"], ()) or second["name"] in before.get(first["name"], ())


def conflicts(tests: list[dict], build_dir: str) -> list[tuple[str, list[str]]]:
    """The paths written by tests that may run together: (path, the tests
    that may run together with another writer of the path)."""
    writers: dict[str, list[dict]] = {}
    for test in tests:
        for path in written_paths(test, build_dir):
            writers.setdefault(path, []).append(test)
    before = predecessors(tests)
    found = []
    for path, group in sorted(writers.items()):
        together = {test["name"] for i, test in enumerate(group) for other in group[i + 1:]
                    if not apart(test, other, before) for test in (test, other)}
        if together:
            found.append((path, sorted(together)))
    return found


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--config", help="the configuration of a multi-configuration build")
    parser.add_argument("--ctest", help="the ctest executable (default: the one on the PATH)")
    args = parser.parse_args(argv)
    ctest = args.ctest or shutil.which("ctest")
    if not ctest:
        print("error: ctest is not on the PATH", file=sys.stderr)
        return 2
    build_dir = str(args.build_dir.resolve())
    command = [ctest, "--test-dir", build_dir, "--show-only=json-v1"]
    if args.config:
        command += ["-C", args.config]
    listed = subprocess.run(command, capture_output=True, text=True)
    if listed.returncode != 0:
        print(listed.stdout + listed.stderr, file=sys.stderr)
        return 2
    tests = json.loads(listed.stdout).get("tests", [])
    found = conflicts(tests, build_dir)
    for path, names in found:
        print(f"{os.path.relpath(path, build_dir)}: written by {', '.join(names)} (neither locked nor ordered)")
    if found:
        print(f"{len(found)} path(s) written by tests that may run together", file=sys.stderr)
        return 1
    print(f"test isolation: ok ({len(tests)} tests)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
