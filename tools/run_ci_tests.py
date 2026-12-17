#!/usr/bin/env python3
"""The CPU tests CI runs, run the same way by CI and on a developer's machine.

    python3 tools/run_ci_tests.py --build-dir DIR [--tier full|smoke|slow] [--jobs N]
        [--config RelWithDebInfo] [--durations FILE] [--retry-failed]
        [--flaky FILE] [--schedule-random] [--list-only] [--allow-config-drift]
        [--platform windows|macos|linux]

The test selection is defined here per tier, not in the workflows, so the
tests a local run picks are the tests CI picks. Before running, the build
tree's CMakeCache.txt is checked for the options CI configures with: options
that change which tests are registered (the Vulkan device, OIDN, the Python
package, the Hydra delegate) and how the binaries find their files (no build
paths embedded). A mismatch is an error, unless --allow-config-drift is
given; CI never passes it.

The script prints the number of selected tests and the SHA-256 of their
sorted names (one per line, each ending in a newline, UTF-8), so two runs can
be compared by one line. A second line does the same for the cases: the
selected tests with each render batch test (cmake/PrismRenderBatches.cmake)
replaced by the cases of its manifest. The case digest of a build with
PRISM_TEST_BATCH=ON equals the test digest of one with it OFF: every case
still runs. PRISM_TEST_CASES (which selects some cases of every batch) must
not be set: the script refuses to run with it.

After the run, the per-test durations and results go to a JSON file
(--durations; default ci-test-durations.json in the build tree). The exit status is CTest's (or 2 for a usage or configuration error;
3 for a smoke run at --jobs 1 whose durations exceed its budget; at more
jobs the total is printed only).

With --retry-failed (CI passes it; off by default), the tests that failed
are run once more (ctest --rerun-failed). A test that passes on that retry
does not fail the run, but it is flaky: its name goes to the flaky file
(--flaky; default flaky.txt in the build tree), and it is printed as a
warning, as a GitHub annotation and in the job summary when the script runs
in GitHub Actions. The exit status is then the retry's. A render batch that
failed is retried whole, with the checks of its cases. The failed cases of
pytest tests and of render batches are printed from their JUnit files.

The environment the tests need (PATH, PYTHONPATH, PRISM_DISABLE_VULKAN, ...)
is the caller's: the workflows set it as before.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ElementTree
from pathlib import Path

# CTest's selection per tier: a label the tests must have (-L), label
# exclusions (-LE) and name exclusions (-E). "full": every CPU test (no GPU
# tests, no tests that only repeat another in a second configuration, no test
# of a Vulkan or Metal device). "smoke" and "slow": those of the full tier
# labelled smoke (a fast cross-section) or slow (the longest; the full tier
# keeps them) in cmake/PrismTestLabels.cmake.
CPU_ONLY = {"exclude_labels": "gpu", "exclude_names": "_vulkan|_metal"}
TIERS: dict[str, dict[str, str]] = {
    "full": dict(CPU_ONLY),
    "smoke": dict(CPU_ONLY, label="smoke"),
    "slow": dict(CPU_ONLY, label="slow"),
}
# The smoke tier's budget: the sum of its tests' durations (their fixtures'
# included), in seconds. A run over it fails, though its tests pass.
SMOKE_BUDGET_SECONDS = 480.0

# What CI configures with (CMakeCache.txt), on every platform and per
# platform: the options and the optional components that decide which tests
# are registered. Booleans compare by CMake's truth value; FOUND is any value
# but an empty or NOTFOUND one (a program CMake found).
FOUND = "FOUND"
REQUIRED_COMMON: dict[str, str] = {
    "PRISM_BUILD_HYDRA": "ON",
    "PRISM_BUILD_PYTHON": "ON",
    "PRISM_EMBED_BUILD_PATHS": "OFF",
    "PRISM_ENABLE_VULKAN": "ON",
    "PRISM_ENABLE_OIDN": "ON",
    # The KTX2 texture tests.
    "PRISM_ENABLE_KTX": "ON",
    # The pbrt-v4 and Mitsuba 3 scene plugin tests, registered when
    # PRISM_USD_PBRT_ROOT and PRISM_USD_MITSUBA_ROOT name installed plugins
    # (cmake/PrismScenePluginTests.cmake).
    "PRISM_SCENE_PLUGIN_TESTS_PBRT": "ON",
    "PRISM_SCENE_PLUGIN_TESTS_MITSUBA": "ON",
    # CPU render cases run in batch tests (the default): the tests CTest
    # lists, so the test digest, depend on it.
    "PRISM_TEST_BATCH": "ON",
}
REQUIRED_PLATFORM: dict[str, dict[str, str]] = {
    "windows": {"PRISM_PYTHON_WHEEL_SPLIT": "ON"},
    "macos": {"PRISM_PYTHON_WHEEL_SPLIT": "ON", "PRISM_METAL_SHADER_CONVERTER": "OFF"},
    # The Linux tests run in the usdview build, which builds no wheels;
    # readelf registers the relocatable-install test.
    "linux": {"PRISM_READELF": FOUND},
}

TIMEOUT_SECONDS = 1800
TRUE_VALUES = {"1", "ON", "YES", "TRUE", "Y"}
FALSE_VALUES = {"0", "OFF", "NO", "FALSE", "N", "", "IGNORE", "NOTFOUND"}


def current_platform() -> str:
    if sys.platform == "win32":
        return "windows"
    if sys.platform == "darwin":
        return "macos"
    return "linux"


def selection_args(tier: str) -> list[str]:
    """CTest's arguments that select the tier's tests."""
    if tier not in TIERS:
        raise ValueError(f"unknown tier '{tier}' (known: {', '.join(sorted(TIERS))})")
    selection = TIERS[tier]
    include = ["-L", selection["label"]] if "label" in selection else []
    return include + ["-LE", selection["exclude_labels"], "-E", selection["exclude_names"]]


def over_budget(tests: dict[str, dict[str, object]], budget: float) -> float | None:
    """The tests' total duration when it exceeds `budget`, else None."""
    total = sum(float(result.get("seconds", 0.0)) for result in tests.values())
    return total if total > budget else None


def smoke_budget(tests: dict[str, dict[str, object]], budget: float, jobs: int) -> tuple[float, bool]:
    """The smoke tests' total duration, and whether it fails the run: only at
    one job, as CI runs them. Tests running in parallel slow each other down,
    so at several jobs the total is information only."""
    total = sum(float(result.get("seconds", 0.0)) for result in tests.values())
    return total, jobs == 1 and over_budget(tests, budget) is not None


def names_digest(names) -> tuple[int, str]:
    """The number of tests and the SHA-256 of their sorted names."""
    ordered = sorted(names)
    text = "".join(name + "\n" for name in ordered)
    return len(ordered), hashlib.sha256(text.encode("utf-8")).hexdigest()


def read_cache(path: Path) -> dict[str, str]:
    """CMakeCache.txt's entries (NAME:TYPE=VALUE) as NAME -> VALUE."""
    entries: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if not line or line.startswith(("#", "//")) or "=" not in line:
            continue
        key, value = line.split("=", 1)
        entries[key.split(":", 1)[0]] = value
    return entries


def truth(value: str) -> bool | None:
    upper = value.strip().upper()
    if upper in TRUE_VALUES:
        return True
    if upper in FALSE_VALUES or upper.endswith("-NOTFOUND"):
        return False
    return None


def config_drift(cache: dict[str, str], platform: str) -> list[str]:
    """The required options the cache does not have, one message each."""
    required = dict(REQUIRED_COMMON)
    required.update(REQUIRED_PLATFORM[platform])
    problems = []
    for name, wanted in sorted(required.items()):
        if name not in cache:
            problems.append(f"{name} is not set (CI: {wanted})")
            continue
        if wanted == FOUND:
            same = truth(cache[name]) is not False
        else:
            have, want = truth(cache[name]), truth(wanted)
            same = have == want if want is not None and have is not None else cache[name] == wanted
        if not same:
            problems.append(f"{name}={cache[name]} (CI: {wanted})")
    return problems


def multi_config(cache: dict[str, str]) -> bool:
    return bool(cache.get("CMAKE_CONFIGURATION_TYPES"))


def test_names(show_only_json: str) -> list[str]:
    """The test names of `ctest --show-only=json-v1`."""
    return [test["name"] for test in json.loads(show_only_json).get("tests", [])]


def manifest_path(test: dict) -> Path | None:
    """The case manifest a render batch test runs (--manifest FILE), else None."""
    command = test.get("command") or []
    for i, argument in enumerate(command[:-1]):
        if argument == "--manifest":
            return Path(command[i + 1])
    return None


def case_names(show_only_json: str) -> list[str]:
    """The cases of `ctest --show-only=json-v1`: each test's name, but for a
    render batch test the names of the cases its manifest lists."""
    names: list[str] = []
    for test in json.loads(show_only_json).get("tests", []):
        manifest = manifest_path(test)
        if manifest is None:
            names.append(test["name"])
            continue
        cases = json.loads(manifest.read_text(encoding="utf-8")).get("cases", [])
        names.extend(case["name"] for case in cases)
    return names


def durations(junit_xml: str) -> dict[str, dict[str, object]]:
    """Per-test time (seconds) and status from CTest's JUnit report."""
    result: dict[str, dict[str, object]] = {}
    for case in ElementTree.fromstring(junit_xml).iter("testcase"):
        status = case.get("status") or ""
        if not status:
            status = "failed" if case.find("failure") is not None else (
                "skipped" if case.find("skipped") is not None else "run")
        result[case.get("name", "")] = {"seconds": float(case.get("time") or 0.0), "status": status}
    return result


def retried_flaky(first: dict[str, dict[str, object]], retry: dict[str, dict[str, object]]) -> list[str]:
    """The tests that failed in the first run and passed on the retry."""
    return sorted(name for name, result in retry.items()
                  if result.get("status") == "run" and first.get(name, {}).get("status") == "fail")


def report_flaky(flaky: list[str], path: Path) -> None:
    """Writes the flaky tests (one per line) and warns about them, in GitHub
    Actions also as annotations and in the job summary."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("".join(name + "\n" for name in flaky), encoding="utf-8")
    if not flaky:
        return
    print(f"warning: {len(flaky)} test(s) failed and then passed on the retry (flaky): {', '.join(flaky)}",
          flush=True)
    if os.environ.get("GITHUB_ACTIONS") == "true":
        for name in flaky:
            print(f"::warning title=Flaky test::{name} failed and then passed on the retry", flush=True)
    if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(summary, "a", encoding="utf-8") as stream:
            stream.write("### Flaky tests\n\nThese tests failed and then passed on the retry:\n\n" +
                         "".join(f"- `{name}`\n" for name in flaky) + "\n")


def failed_cases(junit_dirs: Path | list[Path], tests: list[str], since: float) -> dict[str, list[str]]:
    """The failed cases of the given tests, from the JUnit files written in
    this run (<junit dir>/<test>.xml): by pytest (python_tests/junit,
    cmake/PrismPython.cmake) and by render batches (render_tests/junit,
    cmake/PrismRenderBatches.cmake; a case that never finished is an error)."""
    folders = [junit_dirs] if isinstance(junit_dirs, Path) else list(junit_dirs)
    result: dict[str, list[str]] = {}
    for name in tests:
        for folder in folders:
            path = folder / f"{name}.xml"
            if not path.is_file() or path.stat().st_mtime < since:
                continue
            cases = [f"{case.get('classname')}::{case.get('name', '')}" if case.get("classname")
                     else case.get("name", "")
                     for case in ElementTree.parse(path).iter("testcase")
                     if case.find("failure") is not None or case.find("error") is not None]
            if cases:
                result[name] = cases
    return result


def report_failed_cases(cases: dict[str, list[str]]) -> None:
    """Prints the failed cases per test, in GitHub Actions also in the job summary."""
    if not cases:
        return
    lines = [f"- `{test}`: `{case}`" for test, names in cases.items() for case in names]
    print("failed cases:\n" + "\n".join(lines), flush=True)
    if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(summary, "a", encoding="utf-8") as stream:
            stream.write("### Failed cases\n\n" + "\n".join(lines) + "\n\n")


def ctest_base(ctest: str, build_dir: Path, config: str | None) -> list[str]:
    command = [ctest, "--test-dir", str(build_dir)]
    if config:
        command += ["-C", config]
    return command


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--tier", default="full", choices=sorted(TIERS))
    parser.add_argument("--jobs", type=int, default=1, help="parallel CTest jobs (CI: 1)")
    parser.add_argument("--config", help="the configuration of a multi-configuration build (default: RelWithDebInfo)")
    parser.add_argument("--durations", type=Path, help="the JSON file of per-test durations "
                        "(default: ci-test-durations.json in the build tree)")
    parser.add_argument("--retry-failed", action="store_true",
                        help="run the failed tests once more; those that pass are flaky, not failures (CI)")
    parser.add_argument("--flaky", type=Path, help="the file of flaky tests, with --retry-failed "
                        "(default: flaky.txt in the build tree)")
    parser.add_argument("--schedule-random", action="store_true",
                        help="run the tests in a random order (CTest's --schedule-random), to find tests that "
                        "depend on others")
    parser.add_argument("--list-only", action="store_true", help="print the count and digest, run nothing")
    parser.add_argument("--allow-config-drift", action="store_true",
                        help="run although the build tree is not configured as CI's (never in CI)")
    parser.add_argument("--platform", choices=sorted(REQUIRED_PLATFORM), default=current_platform(),
                        help="whose CI options to check (default: this machine's)")
    args = parser.parse_args(argv)

    build_dir = args.build_dir.resolve()
    cache_path = build_dir / "CMakeCache.txt"
    if not cache_path.is_file():
        print(f"error: {cache_path} not found (configure the build first)", file=sys.stderr)
        return 2
    cache = read_cache(cache_path)
    problems = config_drift(cache, args.platform)
    if problems:
        stream = sys.stdout if args.allow_config_drift else sys.stderr
        word = "warning" if args.allow_config_drift else "error"
        print(f"{word}: the build tree is not configured as CI's ({args.platform}):", file=stream)
        for problem in problems:
            print(f"  {problem}", file=stream)
        if not args.allow_config_drift:
            print("Configure with the ci-* preset, or pass --allow-config-drift to run anyway.", file=sys.stderr)
            return 2

    if os.environ.get("PRISM_TEST_CASES"):
        print("error: PRISM_TEST_CASES is set: the render batches would run only some of their cases "
              "(unset it; it is for running single cases by hand)", file=sys.stderr)
        return 2

    ctest = shutil.which("ctest")
    if not ctest:
        print("error: ctest is not on the PATH", file=sys.stderr)
        return 2
    config = args.config or ("RelWithDebInfo" if multi_config(cache) else None)
    base = ctest_base(ctest, build_dir, config)
    selection = selection_args(args.tier)

    listed = subprocess.run(base + ["--show-only=json-v1"] + selection, capture_output=True, text=True)
    if listed.returncode != 0:
        print(listed.stdout + listed.stderr, file=sys.stderr)
        return listed.returncode or 2
    names = test_names(listed.stdout)
    count, digest = names_digest(names)
    print(f"ci tests: tier {args.tier}, {count} tests, sha256 {digest}", flush=True)
    try:
        case_count, case_digest = names_digest(case_names(listed.stdout))
    except (OSError, ValueError) as error:
        print(f"error: cannot read a render batch manifest ({error}); build or reconfigure the tree",
              file=sys.stderr)
        return 2
    print(f"ci tests: tier {args.tier}, {case_count} cases, sha256 {case_digest}", flush=True)
    if args.list_only:
        return 0

    output = (args.durations or build_dir / "ci-test-durations.json").resolve()
    flaky_path = (args.flaky or build_dir / "flaky.txt").resolve()
    flaky_path.unlink(missing_ok=True)
    started = time.time()
    with tempfile.TemporaryDirectory() as scratch:
        def run(junit: Path, extra: list[str]) -> tuple[int, dict[str, dict[str, object]]]:
            command = base + ["--output-on-failure", "--timeout", str(TIMEOUT_SECONDS), "-j", str(args.jobs),
                              "--output-junit", str(junit)] + extra + selection
            if args.schedule_random:
                command.append("--schedule-random")
            print("+ " + " ".join(command), flush=True)
            returned = subprocess.run(command).returncode
            return returned, durations(junit.read_text(encoding="utf-8")) if junit.is_file() else {}

        status, tests = run(Path(scratch) / "ctest-junit.xml", [])
        report = {
            "tier": args.tier,
            "platform": args.platform,
            "count": count,
            "sha256": digest,
            "cases": case_count,
            "cases_sha256": case_digest,
            "jobs": args.jobs,
            "tests": tests,
        }
        if args.retry_failed:
            flaky: list[str] = []
            if status != 0:
                print("ci tests: running the failed tests once more", flush=True)
                status, retry = run(Path(scratch) / "ctest-junit-retry.xml", ["--rerun-failed"])
                flaky = retried_flaky(tests, retry)
                for name, result in retry.items():
                    if name in tests:
                        tests[name]["retry"] = result
            report["flaky"] = flaky
            report_flaky(flaky, flaky_path)
        still_failing = [name for name, result in tests.items()
                         if result.get("status") == "fail" and result.get("retry", {}).get("status") != "run"]
        cases = failed_cases([build_dir / "python_tests" / "junit", build_dir / "render_tests" / "junit"],
                             still_failing, started)
        report["failed_cases"] = cases
        report_failed_cases(cases)
        if args.tier == "smoke":
            total, failed = smoke_budget(tests, SMOKE_BUDGET_SECONDS, args.jobs)
            report["budget_seconds"] = SMOKE_BUDGET_SECONDS
            report["smoke_seconds"] = total
            if failed:
                print(f"error: the smoke tests took {total:.0f} s, over their budget of {SMOKE_BUDGET_SECONDS:.0f} s "
                      "(make them faster or move some to the full tier)", file=sys.stderr)
                if status == 0:
                    status = 3
            elif args.jobs != 1:
                print(f"ci tests: the smoke tests took {total:.0f} s at {args.jobs} jobs; the budget of "
                      f"{SMOKE_BUDGET_SECONDS:.0f} s is checked at one job only", flush=True)
        report["exit_status"] = status
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=1, sort_keys=True) + "\n", encoding="utf-8")
    print(f"ci tests: durations in {output}", flush=True)
    return status


if __name__ == "__main__":
    sys.exit(main())
