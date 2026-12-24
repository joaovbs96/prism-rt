"""tools/run_ci_tests.py's selection, digest, configuration check, report
parsing and runs of a small stand-in build tree, and
tools/check_test_isolation.py's rules (CPU, standard library and CTest only).

    python3 tests/unit/tools/run_ci_tests_test.py [<ctest>]
"""

from __future__ import annotations

import contextlib
import hashlib
import importlib.util
import io
import json
import os
import re
import shutil
import sys
import tempfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[3]
spec = importlib.util.spec_from_file_location("run_ci_tests", SOURCE / "tools" / "run_ci_tests.py")
run_ci_tests = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run_ci_tests)

spec = importlib.util.spec_from_file_location("check_test_isolation", SOURCE / "tools" / "check_test_isolation.py")
isolation = importlib.util.module_from_spec(spec)
spec.loader.exec_module(isolation)

failures = 0


def check(condition: bool, message: str) -> None:
    global failures
    if not condition:
        print(f"FAILED: {message}")
        failures += 1


def ci_cache(platform: str) -> dict[str, str]:
    cache = dict(run_ci_tests.REQUIRED_COMMON)
    cache.update(run_ci_tests.REQUIRED_PLATFORM[platform])
    return cache


# The full tier is CI's selection.
check(run_ci_tests.selection_args("full") == ["-LE", "gpu|ci_duplicate", "-E", "_vulkan|_metal"],
      "the full tier selects CI's CPU tests")
try:
    run_ci_tests.selection_args("nightly-gpu")
    check(False, "an unknown tier is refused")
except ValueError:
    pass

# The digest: the sorted names, one per line, each ending in a newline.
count, digest = run_ci_tests.names_digest(["b_test", "a_test"])
check(count == 2, "the count is the number of names")
check(digest == hashlib.sha256(b"a_test\nb_test\n").hexdigest(), "the digest is of the sorted names")
check(run_ci_tests.names_digest(["a_test", "b_test"])[1] == digest, "the digest does not depend on the order")
check(run_ci_tests.names_digest(["a_test"])[1] != digest, "another list has another digest")
check(run_ci_tests.names_digest([]) == (0, hashlib.sha256(b"").hexdigest()), "an empty list has the empty digest")

# The names of ctest --show-only=json-v1.
listing = json.dumps({"kind": "ctestInfo", "version": {"major": 1, "minor": 0},
                      "tests": [{"name": "prism_b"}, {"name": "prism_a", "properties": []}]})
check(run_ci_tests.test_names(listing) == ["prism_b", "prism_a"], "the names come from the listing's tests")
check(run_ci_tests.test_names(json.dumps({"kind": "ctestInfo"})) == [], "a listing without tests has none")

# CMakeCache.txt: comments skipped, the type dropped, values kept as written.
with tempfile.TemporaryDirectory() as folder:
    path = Path(folder) / "CMakeCache.txt"
    path.write_text("# comment\n//help text\nPRISM_ENABLE_VULKAN:BOOL=ON\nCMAKE_CONFIGURATION_TYPES:STRING=Debug;"
                    "RelWithDebInfo\nEMPTY:STRING=\nWITH_EQUALS:STRING=a=b\n", encoding="utf-8")
    cache = run_ci_tests.read_cache(path)
check(cache.get("PRISM_ENABLE_VULKAN") == "ON" and cache.get("EMPTY") == "" and cache.get("WITH_EQUALS") == "a=b",
      "the cache's entries are read by name")
check(run_ci_tests.multi_config(cache), "a cache with configuration types is a multi-configuration build")
check(not run_ci_tests.multi_config({"CMAKE_BUILD_TYPE": "RelWithDebInfo"}), "a single-configuration build")

# The configuration check, per platform.
for platform in run_ci_tests.REQUIRED_PLATFORM:
    check(run_ci_tests.config_drift(ci_cache(platform), platform) == [], f"CI's own options pass on {platform}")
macos = ci_cache("macos")
macos["PRISM_ENABLE_VULKAN"] = "TRUE"            # another spelling of ON
macos["PRISM_EMBED_BUILD_PATHS"] = "0"           # another spelling of OFF
check(run_ci_tests.config_drift(macos, "macos") == [], "booleans compare by CMake's truth value")
macos["PRISM_ENABLE_VULKAN"] = "OFF"
del macos["PRISM_PYTHON_WHEEL_SPLIT"]
problems = run_ci_tests.config_drift(macos, "macos")
check(len(problems) == 2 and any("PRISM_ENABLE_VULKAN=OFF" in p for p in problems)
      and any("PRISM_PYTHON_WHEEL_SPLIT is not set" in p for p in problems),
      f"a changed and a missing option are reported ({problems})")
linux = ci_cache("linux")
check("PRISM_PYTHON_WHEEL_SPLIT" not in linux and run_ci_tests.config_drift(linux, "linux") == [],
      "the Linux usdview build needs no wheel split")
check(run_ci_tests.config_drift(ci_cache("linux"), "macos") != [], "macOS's options are checked on macOS")
# Optional components that register CI tests: a build without them is refused.
windows = ci_cache("windows")
windows["PRISM_SCENE_PLUGIN_TESTS_PBRT"] = "OFF"
del windows["PRISM_SCENE_PLUGIN_TESTS_MITSUBA"]
windows["PRISM_SCENE_PLUGIN_TESTS_FILEFORMATS"] = "OFF" if run_ci_tests.SHIPS_FILE_FORMATS else "ON"
check(len(run_ci_tests.config_drift(windows, "windows")) == 3, "a build with other scene plugin tests than CI's is refused")
linux = ci_cache("linux")
linux["PRISM_READELF"] = "/usr/bin/readelf"
check(run_ci_tests.config_drift(linux, "linux") == [], "a program CMake found passes")
linux["PRISM_READELF"] = "PRISM_READELF-NOTFOUND"
check(len(run_ci_tests.config_drift(linux, "linux")) == 1, "a program CMake did not find is refused")

# CTest's JUnit report: time and status per test.
junit = """<?xml version="1.0" encoding="UTF-8"?>
<testsuite name="x" tests="3" failures="1" skipped="1">
  <testcase name="prism_ok" classname="prism_ok" time="1.5" status="run"/>
  <testcase name="prism_bad" classname="prism_bad" time="0.25" status="fail"><failure message="Failed"/></testcase>
  <testcase name="prism_old" classname="prism_old" time="0"><skipped message="Disabled"/></testcase>
</testsuite>"""
times = run_ci_tests.durations(junit)
check(times["prism_ok"] == {"seconds": 1.5, "status": "run"}, "a passed test's time and status")
check(times["prism_bad"] == {"seconds": 0.25, "status": "fail"}, "a failed test's time and status")
check(times["prism_old"]["status"] == "skipped", "a test without a status attribute takes it from its element")

# The tests CI must run: a skip, a disabled test and a missing one count as not run.
junit = """<testsuite name="x" tests="1" skipped="1">
  <testcase name="prism_python_wheel_install" time="0.1" status="notrun"><skipped message="SKIP_RETURN_CODE=77"/></testcase>
</testsuite>"""
wheel = "prism_python_wheel_install"
check(run_ci_tests.required_not_run(run_ci_tests.durations(junit), "linux") == [wheel],
      "a skipped required test is reported on Linux")
check(run_ci_tests.required_not_run({wheel: {"status": "disabled"}}, "linux") == [wheel]
      and run_ci_tests.required_not_run({}, "linux") == [wheel],
      "a disabled or missing required test is reported on Linux")
check(run_ci_tests.required_not_run({wheel: {"status": "run"}}, "linux") == []
      and run_ci_tests.required_not_run({wheel: {"status": "fail"}}, "linux") == [],
      "a required test that ran is not reported on Linux")
for platform in ("windows", "macos"):
    check(run_ci_tests.required_not_run({}, platform) == [], f"{platform} requires none")

# The skipped tests: all that did not run, but those CTest lists as failed.
results = {"ran": {"status": "run"}, "bad": {"status": "fail"}, "skip": {"status": "notrun"},
           "off": {"status": "disabled"}, "no_program": {"status": "notrun"}}
check(run_ci_tests.skipped_tests(results, ["bad", "no_program"]) == ["off", "skip"], "the tests that did not run")
for platform in run_ci_tests.REQUIRED_PLATFORM:
    allowed = run_ci_tests.ALLOWED_SKIPS[platform]
    check(all(reason.strip() for reason in allowed.values()), f"every allowed skip has its reason on {platform}")
    check(not set(allowed) & set(run_ci_tests.REQUIRED_TESTS[platform]), f"no required test may skip on {platform}")

# The retry: a test that failed and then passed is flaky; one that failed
# twice, or passed the first time, is not.
first = {"a": {"status": "fail"}, "b": {"status": "fail"}, "c": {"status": "run"}}
retry = {"a": {"status": "run"}, "b": {"status": "fail"}}
check(run_ci_tests.retried_flaky(first, retry) == ["a"], "only a test that passes on the retry is flaky")
check(run_ci_tests.retried_flaky(first, {}) == [], "no retry, no flaky test")
# A failed test counts as cleared only when it ran and passed on the retry.
retry = {"a": {"status": "run"}, "b": {"status": "fail"}, "c": {"status": "notrun"}, "d": {"status": "run"}}
check(run_ci_tests.lasting_failures(["a", "b", "c", "e"], retry) ==
      {"b": "fail on the retry", "c": "notrun on the retry", "e": "missing on the retry"},
      "a failed, skipped or missing retry leaves the failure")
check(list(run_ci_tests.lasting_failures(["prism_keyed_workers_test"], {"prism_keyed_workers_test": {"status": "run"}})) ==
      ["prism_keyed_workers_test"], "a retry does not clear a test of concurrent use")
# The tests the script names are registered under these names.
cmake = "".join(path.read_text(encoding="utf-8") for path in (SOURCE / "cmake").glob("*.cmake"))
for name in {*run_ci_tests.CONCURRENCY_TESTS, *sum(run_ci_tests.REQUIRED_TESTS.values(), ()),
             *(name for allowed in run_ci_tests.ALLOWED_SKIPS.values() for name in allowed)}:
    # The locale tests are registered in a loop over their mode.
    registered = re.sub(r"^(prism_mdl_locale)_[a-z]+_test$", r"\1_${_mode}_test", name)
    check(re.search(rf"NAME {re.escape(registered)}\s", cmake) is not None, f"{name} is a test")
with tempfile.TemporaryDirectory() as folder:
    log = Path(folder) / "LastTestsFailed.log"
    check(run_ci_tests.failed_tests(log) == [], "no list of failed tests")
    log.write_text("2:prism_b\n17:prism_a\n", encoding="utf-8")
    check(run_ci_tests.failed_tests(log) == ["prism_b", "prism_a"], "CTest's list of failed tests")

# The flaky file and the job summary.
with tempfile.TemporaryDirectory() as folder:
    summary = Path(folder) / "summary.md"
    saved = {name: os.environ.pop(name, None) for name in ("GITHUB_ACTIONS", "GITHUB_STEP_SUMMARY")}
    try:
        os.environ["GITHUB_STEP_SUMMARY"] = str(summary)
        flaky_file = Path(folder) / "out" / "flaky.txt"
        run_ci_tests.report_flaky(["prism_b", "prism_a"], flaky_file)
        check(flaky_file.read_text(encoding="utf-8") == "prism_b\nprism_a\n", "the flaky file lists the tests")
        check("`prism_a`" in summary.read_text(encoding="utf-8"), "the job summary names the flaky tests")
        run_ci_tests.report_flaky([], flaky_file)
        check(flaky_file.read_text(encoding="utf-8") == "", "without flaky tests the file is empty")
    finally:
        for name, value in saved.items():
            os.environ.pop(name, None)
            if value is not None:
                os.environ[name] = value

# The isolation check: tests that write the same path must share a lock or
# be ordered by a fixture or a dependency.
BUILD = os.path.abspath("/build-tree")


def fake(name, command=(), **properties):
    return {"name": name, "command": ["exe", *command],
            "properties": [{"name": key, "value": value} for key, value in properties.items()]}


def isolated(*tests):
    return isolation.conflicts(list(tests), BUILD)


out = os.path.join(BUILD, "out.exr")
check(isolated(fake("a", ["--output", out]), fake("b", ["--output", out])) == [(isolation.normalized(out), ["a", "b"])],
      "two tests writing one image conflict")
check(isolated(fake("a", ["--output", out], RESOURCE_LOCK=["x"]), fake("b", [f"-DOUTPUT={out}"], RESOURCE_LOCK=["x"])) == [],
      "a common lock keeps them apart")
check(isolated(fake("a", ["--output", out], FIXTURES_SETUP=["f"]), fake("m", FIXTURES_REQUIRED=["f"], FIXTURES_SETUP=["g"]),
               fake("b", ["--output", out], FIXTURES_REQUIRED=["g"])) == [],
      "a test ordered after another through fixtures does not run with it")
check(isolated(fake("a", ["--output", out]), fake("b", ["--output", out], DEPENDS=["a"])) == [],
      "a dependency orders two tests")
cache = os.path.join(BUILD, "group", "cache")
check(len(isolated(fake("a", ENVIRONMENT=[f"PRISM_CACHE_DIR={cache}"]),
                   fake("clear", ["-E", "rm", "-rf", cache]))) == 1,
      "a cache folder another test removes conflicts")
shared = os.path.join(BUILD, "test-cache")
check(isolated(fake("a", ENVIRONMENT=[f"PRISM_CACHE_DIR={shared}"]), fake("b", ENVIRONMENT=[f"PRISM_CACHE_DIR={shared}"])) == [],
      "the shared test cache is exempt")
check(isolated(fake("a", ["--output", "/elsewhere/x.exr"]), fake("b", ["--output", "/elsewhere/x.exr"])) == [],
      "paths outside the build tree are not checked")

# Without a build tree the script stops before running anything.
with tempfile.TemporaryDirectory() as folder:
    check(run_ci_tests.main(["--build-dir", folder, "--list-only"]) == 2, "a folder without a cache is an error")
    Path(folder, "CMakeCache.txt").write_text("PRISM_ENABLE_VULKAN:BOOL=OFF\n", encoding="utf-8")
    check(run_ci_tests.main(["--build-dir", folder, "--list-only", "--platform", "linux"]) == 2,
          "a build not configured as CI's is refused")

# A stand-in build tree, configured as CI's, whose tests exit with the given
# codes: the first in their first run, the next in the next one.
CODES = """
import sys
from pathlib import Path
runs = Path(sys.argv[1])
done = len(runs.read_text()) if runs.exists() else 0
runs.write_text("x" * (done + 1))
sys.exit(int(sys.argv[2:][min(done, len(sys.argv) - 3)]))
"""


def run_tree(build: Path, tests: dict[str, tuple[int, ...]], *arguments: str, minimum: int = 1,
             old_failures: str = "") -> tuple[int, str]:
    """The script's exit status and output for a tree with these tests, where
    an earlier run left the list `old_failures`."""
    build.mkdir()
    if old_failures:
        (build / "Testing/Temporary").mkdir(parents=True)
        (build / "Testing/Temporary/LastTestsFailed.log").write_text(old_failures, encoding="utf-8")
    (build / "codes.py").write_text(CODES, encoding="utf-8")
    (build / "CMakeCache.txt").write_text(
        "".join(f"{name}:STRING={value}\n" for name, value in ci_cache("windows").items()), encoding="utf-8")
    (build / "CTestTestfile.cmake").write_text("".join(
        f'add_test({name} "{Path(sys.executable).as_posix()}" "-I" "{(build / "codes.py").as_posix()}" '
        f'"{(build / (name + ".runs")).as_posix()}" {" ".join(map(str, codes))})\n'
        f"set_tests_properties({name} PROPERTIES SKIP_RETURN_CODE 77)\n" for name, codes in tests.items()), encoding="utf-8")
    run_ci_tests.MINIMUM_TESTS = {"windows": minimum}
    output = io.StringIO()
    with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
        status = run_ci_tests.main(["--build-dir", str(build), "--platform", "windows", *arguments])
    return status, output.getvalue()


ctest = sys.argv[1] if len(sys.argv) > 1 else shutil.which("ctest")
if ctest:
    os.environ["PATH"] = os.path.dirname(ctest) + os.pathsep + os.environ["PATH"]
    # The stand-in tests are not the CI job's.
    for name in ("GITHUB_ACTIONS", "GITHUB_STEP_SUMMARY"):
        os.environ.pop(name, None)
    with tempfile.TemporaryDirectory() as folder:
        trees = Path(folder)
        # A test list that lost tests stops the run before any test.
        two = {"prism_a": (0,), "prism_b": (0,)}
        status, text = run_tree(trees / "few", two, minimum=3)
        check(status == 2 and "2 tests" in text and "at least 3" in text and not list(trees.glob("few/*.runs")),
              f"fewer tests than the minimum are an error ({status}: {text})")
        status, text = run_tree(trees / "enough", two, minimum=2)
        check(status == 0 and len(list(trees.glob("enough/*.runs"))) == 2, f"the minimum itself passes ({status}: {text})")
        status, text = run_tree(trees / "drift", two, "--allow-config-drift", minimum=3)
        check(status == 0 and "warning: CI runs at least 3" in text and len(list(trees.glob("drift/*.runs"))) == 2,
              f"with --allow-config-drift they are a warning ({status}: {text})")

        # A skipped test fails the run unless the list names it.
        one = {"prism_a": (0,), "prism_b": (77,)}
        status, text = run_tree(trees / "skip", one)
        report = json.loads((trees / "skip/ci-test-durations.json").read_text(encoding="utf-8"))
        check(status == 1 and "error: tests were skipped" in text and "(windows): prism_b." in text
              and report["exit_status"] == 1 and report["skipped"] == ["prism_b"],
              f"a skipped test that is not allowed fails the run ({status}: {text})")
        status, text = run_tree(trees / "skip_retry", one, "--retry-failed")
        check(status == 1 and "error: tests were skipped" in text, f"with the retry too ({status}: {text})")
        status, text = run_tree(trees / "skip_drift", one, "--allow-config-drift")
        check(status == 0 and "warning: tests were skipped" in text,
              f"with --allow-config-drift it is a warning ({status}: {text})")
        status, text = run_tree(trees / "skip_allowed", {"prism_a": (0,), "prism_exr_dwa_older_openexr_test": (77,)})
        check(status == 0 and "prism_exr_dwa_older_openexr_test was skipped: " in text and "error" not in text,
              f"an allowed skip passes and is printed with its reason ({status}: {text})")

        # The retry: a flaky test is only reported; one that is skipped on the
        # retry still fails the run.
        status, text = run_tree(trees / "flaky", {"prism_a": (0,), "prism_b": (1, 0)}, "--retry-failed")
        check(status == 0 and (trees / "flaky/flaky.txt").read_text(encoding="utf-8") == "prism_b\n",
              f"a test that passes on the retry does not fail the run ({status}: {text})")
        check(len((trees / "flaky/prism_a.runs").read_text()) == 1, "only the failed test runs again")
        status, text = run_tree(trees / "skipped", {"prism_a": (0,), "prism_b": (1, 77)}, "--retry-failed")
        check(status == 1 and "prism_b (notrun on the retry)" in text,
              f"a test that is skipped on the retry fails the run ({status}: {text})")
        status, text = run_tree(trees / "threads", {"prism_a": (0,), "prism_threads_test": (1, 0)}, "--retry-failed")
        check(status == 1 and "prism_threads_test (passed on the retry" in text,
              f"a test of concurrent use that passes on the retry fails the run ({status}: {text})")

        # CTest ends before it writes its list of failed tests: an older list
        # is not used, and nothing is run again.
        real_run, runs = run_ci_tests.subprocess.run, []

        def crash(command, **options):
            if "--show-only=json-v1" in command:
                return real_run(command, **options)
            runs.append(command)
            return run_ci_tests.subprocess.CompletedProcess(command, 3)

        run_ci_tests.subprocess.run = crash
        try:
            status, text = run_tree(trees / "crash", two, "--retry-failed", old_failures="1:prism_a\n")
        finally:
            run_ci_tests.subprocess.run = real_run
        check(status == 3 and len(runs) == 1, f"a crash of CTest is not retried ({status}, {len(runs)} runs: {text})")
else:
    print("skipped the runs of a build tree: no ctest on the PATH")

if failures:
    print(f"{failures} check(s) failed")
    sys.exit(1)
print("run_ci_tests: all checks passed")
