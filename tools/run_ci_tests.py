#!/usr/bin/env python3
"""The CPU tests CI runs, run the same way by CI and on a developer's machine.

    python3 tools/run_ci_tests.py --build-dir DIR [--tier full] [--jobs N]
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
be compared by one line. Fewer tests than MINIMUM_TESTS are an error, like a
changed option. After the run, the per-test durations and results go to a
JSON file (--durations; default ci-test-durations.json in the build tree).
The exit status is CTest's (or 2 for a usage or configuration error). A
skipped test does not fail CTest, so here a test that did not run fails the
run unless ALLOWED_SKIPS names it for the system, with the reason; so does a
test of REQUIRED_TESTS that is not even registered (only warnings with
--allow-config-drift).

With --retry-failed (CI passes it; off by default), the tests that failed
are run once more (ctest --rerun-failed). A test that passes on that retry
does not fail the run, but it is flaky: its name goes to the flaky file
(--flaky; default flaky.txt in the build tree), and it is printed as a
warning, as a GitHub annotation and in the job summary when the script runs
in GitHub Actions. The exit status is then the retry's, but a failed test that
did not run and pass on the retry (it was skipped, say) still fails the run,
and so does any failure of the CONCURRENCY_TESTS.

The environment the tests need (PATH, PYTHONPATH, PRISM_DISABLE_VULKAN, ...)
is the caller's: the workflows set it.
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
import xml.etree.ElementTree as ElementTree
from pathlib import Path

# CTest's selection per tier: label exclusions (-LE) and name exclusions (-E).
# "full": every CPU test (no GPU tests, no tests that only repeat another in
# a second configuration, no test of a Vulkan or Metal device).
TIERS: dict[str, dict[str, str]] = {
    "full": {"exclude_labels": "gpu|ci_duplicate", "exclude_names": "_vulkan|_metal"},
}

# The options and optional components in CI's CMakeCache.txt that decide which
# tests are registered. Booleans compare by CMake's truth value; FOUND is any
# value but an empty or NOTFOUND one.
FOUND = "FOUND"
DEPS = json.loads(Path(__file__).with_name("deps.json").read_text(encoding="utf-8"))
SHIPS_FILE_FORMATS = DEPS["usd_fileformats"]["ship"]
REQUIRED_COMMON: dict[str, str] = {
    "PRISM_BUILD_HYDRA": "ON",
    "PRISM_BUILD_PYTHON": "ON",
    "PRISM_EMBED_BUILD_PATHS": "OFF",
    "PRISM_ENABLE_VULKAN": "ON",
    "PRISM_ENABLE_OIDN": "ON",
    # The KTX2 texture tests.
    "PRISM_ENABLE_KTX": "ON",
    # The volume tests.
    "PRISM_ENABLE_OPENVDB": "ON",
    # The tests of the pbrt-v4, Mitsuba 3, glTF and OBJ plugins, registered when
    # PRISM_USD_PBRT_ROOT, PRISM_USD_MITSUBA_ROOT and PRISM_USD_FILEFORMATS_ROOT
    # name installed plugins (cmake/PrismScenePluginTests.cmake, PrismSceneLoaderTests.cmake).
    # CI builds the glTF and OBJ ones where tools/deps.json ships them.
    "PRISM_SCENE_PLUGIN_TESTS_PBRT": "ON",
    "PRISM_SCENE_PLUGIN_TESTS_MITSUBA": "ON",
    "PRISM_SCENE_PLUGIN_TESTS_FILEFORMATS": "ON" if SHIPS_FILE_FORMATS else "OFF",
}
REQUIRED_PLATFORM: dict[str, dict[str, str]] = {
    # With the shader pack, prism_shader_pack_test reads the built one too.
    # The packages and wheels have the Vulkan denoiser.
    "windows": {"PRISM_PYTHON_WHEEL_SPLIT": "ON", "PRISM_SHADER_PACK": "ON", "PRISM_ENABLE_VK_OIDN": "ON"},
    "macos": {"PRISM_PYTHON_WHEEL_SPLIT": "ON", "PRISM_METAL_SHADER_CONVERTER": "OFF"},
    # The Linux tests run in the usdview build, which builds no wheels;
    # readelf registers the relocatable-install test.
    "linux": {"PRISM_READELF": FOUND, "PRISM_SHADER_PACK": "ON"},
}

# Tests that skip without the scene plugins or patchelf, and must run in CI.
# On Windows and macOS the build's OpenUSD has Python, which a wheel cannot
# carry: CI runs the same script on the wheels it ships.
REQUIRED_TESTS: dict[str, tuple[str, ...]] = {
    "windows": (),
    "macos": (),
    "linux": ("prism_python_wheel_install",),
}

# The tests that skip in CI's builds, and why. Any other skip fails the run:
# name a test here only where it cannot run, never to get past a missing file.
OPENEXR_REASON = "it tests OpenEXR older than 3.2, and CI builds a newer one"
SINGLE_RUNTIME_REASON = "it reads the import tables of Windows DLLs"
WHEEL_REASON = "the build's OpenUSD has Python, which a wheel cannot carry"
SAMPLER_REASON = "its table was made with an older OpenImageIO; tools/ci/compare_sampler_table.py compares it in this trial"
ALLOWED_SKIPS: dict[str, dict[str, str]] = {
    "windows": {
        "prism_exr_dwa_older_openexr_test": OPENEXR_REASON,
        "prism_mdl_locale_thread_test": "Windows has no locale of a single thread (uselocale)",
        "prism_native_sampler_test": SAMPLER_REASON,
        "prism_python_wheel_install": WHEEL_REASON,
    },
    "macos": {
        "prism_exr_dwa_older_openexr_test": OPENEXR_REASON,
        "prism_hydra_preview_wait_cpu": "the hosted machine's delays are too uneven to time previews",
        "prism_python_wheel_install": WHEEL_REASON,
        "prism_single_runtime_test": SINGLE_RUNTIME_REASON,
    },
    "linux": {
        "prism_exr_dwa_older_openexr_test": OPENEXR_REASON,
        "prism_mdl_locale_global_test": "the image has no locale with a decimal comma",
        "prism_mdl_locale_thread_test": "the image has no locale with a decimal comma",
        "prism_native_sampler_test": SAMPLER_REASON,
        "prism_single_runtime_test": SINGLE_RUNTIME_REASON,
    },
}

# Tests about threads or processes at work at the same time: a failure that
# comes and goes is the bug they look for, so a retry does not clear it.
CONCURRENCY_TESTS: tuple[str, ...] = (
    "prism_cache_concurrency_test",
    "prism_cache_first_use_test",
    "prism_generated_mdl_concurrent_process_test",
    "prism_keyed_workers_test",
    "prism_material_compile_order_test",
    "prism_shared_compiles_test",
    "prism_threads_test",
)

# The fewest tests each system may select: CTest does not report a test whose
# source file or CMake line is gone. As tests are added, raise a number to just
# under the system's count (--list-only); lower it only when tests are removed.
MINIMUM_TESTS: dict[str, int] = {"windows": 2050, "macos": 2040, "linux": 2040}
if not SHIPS_FILE_FORMATS:  # 44 tests need the glTF and OBJ plugins
    MINIMUM_TESTS = {system: tests - 44 for system, tests in MINIMUM_TESTS.items()}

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
    return ["-LE", selection["exclude_labels"], "-E", selection["exclude_names"]]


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


def required_not_run(tests: dict[str, dict[str, object]], platform: str) -> list[str]:
    """The platform's REQUIRED_TESTS that were skipped, disabled or not registered."""
    return [name for name in REQUIRED_TESTS[platform]
            if tests.get(name, {}).get("status") not in ("run", "fail", "failed")]


def skipped_tests(tests: dict[str, dict[str, object]], failed: list[str]) -> list[str]:
    """The tests that did not run, without CTest's failed ones (a missing
    program, a failed fixture), which fail the run by themselves."""
    return sorted(name for name, result in tests.items()
                  if result.get("status") not in ("run", "fail", "failed") and name not in failed)


def retried_flaky(first: dict[str, dict[str, object]], retry: dict[str, dict[str, object]]) -> list[str]:
    """The tests that failed in the first run and passed on the retry."""
    return sorted(name for name, result in retry.items()
                  if result.get("status") == "run" and first.get(name, {}).get("status") == "fail")


def failed_tests(log: Path) -> list[str]:
    """The names in CTest's list of failed tests (LastTestsFailed.log, lines
    <number>:<name>), which also has those that could not run; none without the file."""
    if not log.is_file():
        return []
    return [line.split(":", 1)[1] for line in log.read_text(encoding="utf-8", errors="replace").splitlines() if ":" in line]


def lasting_failures(failed: list[str], retry: dict[str, dict[str, object]]) -> dict[str, str]:
    """The failed tests that the retry does not clear, with the reason."""
    reasons = {}
    for name in sorted(set(failed)):
        status = retry.get(name, {}).get("status", "missing")
        if status != "run":
            reasons[name] = f"{status} on the retry"
        elif name in CONCURRENCY_TESTS:
            reasons[name] = "passed on the retry, but it tests concurrent use"
    return reasons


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
    stream = sys.stdout if args.allow_config_drift else sys.stderr
    word = "warning" if args.allow_config_drift else "error"
    problems = config_drift(cache, args.platform)
    if problems:
        print(f"{word}: the build tree is not configured as CI's ({args.platform}):", file=stream)
        for problem in problems:
            print(f"  {problem}", file=stream)
        if not args.allow_config_drift:
            print("Configure with the ci-* preset, or pass --allow-config-drift to run anyway.", file=sys.stderr)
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
    if count < MINIMUM_TESTS[args.platform]:
        print(f"{word}: CI runs at least {MINIMUM_TESTS[args.platform]} tests ({args.platform}). A source file or a CMake "
              "line of the missing ones may be gone; if they were removed on purpose, lower MINIMUM_TESTS.",
              file=stream, flush=True)
        if not args.allow_config_drift:
            return 2
    if args.list_only:
        return 0

    output = (args.durations or build_dir / "ci-test-durations.json").resolve()
    flaky_path = (args.flaky or build_dir / "flaky.txt").resolve()
    flaky_path.unlink(missing_ok=True)
    # What --rerun-failed reads. CTest leaves an earlier run's list in place
    # when no test fails or when it crashes.
    failed_log = build_dir / "Testing" / "Temporary" / "LastTestsFailed.log"
    failed_log.unlink(missing_ok=True)
    lasting: dict[str, str] = {}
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
        failed = failed_tests(failed_log)
        skipped = skipped_tests(tests, failed)
        report = {
            "tier": args.tier,
            "platform": args.platform,
            "count": count,
            "sha256": digest,
            "jobs": args.jobs,
            "tests": tests,
        }
        if args.retry_failed:
            flaky: list[str] = []
            if status != 0 and failed:
                print("ci tests: running the failed tests once more", flush=True)
                status, retry = run(Path(scratch) / "ctest-junit-retry.xml", ["--rerun-failed"])
                flaky = retried_flaky(tests, retry)
                lasting = lasting_failures(failed, retry)
                if lasting:
                    status = status or 1
                for name, result in retry.items():
                    if name in tests:
                        tests[name]["retry"] = result
            elif status != 0:
                # --rerun-failed would run every test, the GPU tests too.
                print("ci tests: CTest failed and left no list of failed tests; nothing is run again", flush=True)
            report["flaky"] = flaky
            report_flaky(flaky, flaky_path)
        allowed = ALLOWED_SKIPS[args.platform]
        not_allowed = [name for name in skipped if name not in allowed]
        not_run = required_not_run(tests, args.platform)
        if (not_allowed or not_run) and not args.allow_config_drift:
            status = status or 1
        report["skipped"] = skipped
        report["exit_status"] = status
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=1, sort_keys=True) + "\n", encoding="utf-8")
    print(f"ci tests: durations in {output}", flush=True)
    if lasting:
        print("error: failed tests that the retry does not clear: " +
              ", ".join(f"{name} ({reason})" for name, reason in lasting.items()), flush=True)
    for name in skipped:
        if name in allowed:
            print(f"ci tests: {name} was skipped: {allowed[name]}", flush=True)
    if not_allowed:
        print(f"{word}: tests were skipped that ALLOWED_SKIPS does not name ({args.platform}): "
              f"{', '.join(not_allowed)}. Their output says what they miss.", flush=True)
    if not_run:
        print(f"{word}: tests that CI must run did not run ({args.platform}): {', '.join(not_run)}", flush=True)
    return status


if __name__ == "__main__":
    sys.exit(main())
