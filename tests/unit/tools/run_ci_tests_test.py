"""tools/run_ci_tests.py's selection, digest, configuration check and report
parsing, and tools/check_test_isolation.py's rules, without CTest or a build
(CPU, standard library only).

    python3 tests/unit/tools/run_ci_tests_test.py
"""

from __future__ import annotations

import contextlib
import hashlib
import importlib.util
import io
import json
import os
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
check(run_ci_tests.selection_args("full") == ["-LE", "gpu", "-E", "_vulkan|_metal"],
      "the full tier selects CI's CPU tests")
check(run_ci_tests.selection_args("smoke") == ["-L", "smoke", "-LE", "gpu", "-E", "_vulkan|_metal"],
      "the smoke tier selects CI's CPU tests labelled smoke")
check(run_ci_tests.selection_args("slow")[:2] == ["-L", "slow"], "the slow tier selects the tests labelled slow")
check(run_ci_tests.over_budget({"a": {"seconds": 200.0}, "b": {"seconds": 100.0}}, 250.0) == 300.0,
      "durations over the budget are reported")
check(run_ci_tests.over_budget({"a": {"seconds": 200.0}}, 250.0) is None, "durations within the budget pass")
check(run_ci_tests.smoke_budget({"a": {"seconds": 300.0}}, 250.0, 1) == (300.0, True),
      "at one job a smoke run over the budget fails")
check(run_ci_tests.smoke_budget({"a": {"seconds": 300.0}}, 250.0, 8) == (300.0, False),
      "at several jobs the smoke total is information only")
check(run_ci_tests.smoke_budget({"a": {"seconds": 200.0}}, 250.0, 1) == (200.0, False),
      "at one job a smoke run within the budget passes")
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

# The cases: a render batch test stands for the cases of its manifest, so the
# case digest of a batched build equals the test digest of an unbatched one.
with tempfile.TemporaryDirectory() as folder:
    manifest = Path(folder) / "prism_batch_cli_parity_1.json"
    manifest.write_text(json.dumps({"batch": "prism_batch_cli_parity_1", "tool": "cli", "cases": [
        {"name": "prism_parity_a_cli", "args": []}, {"name": "prism_parity_b_cli", "args": []}]}), encoding="utf-8")
    batched = json.dumps({"tests": [
        {"name": "prism_parity_a_match", "command": ["compare"]},
        {"name": "prism_batch_cli_parity_1", "command": ["prism_cli_batch", "--manifest", str(manifest)]}]})
    unbatched = json.dumps({"tests": [{"name": name} for name in
                                      ("prism_parity_b_cli", "prism_parity_a_match", "prism_parity_a_cli")]})
    check(run_ci_tests.names_digest(run_ci_tests.case_names(batched)) ==
          run_ci_tests.names_digest(run_ci_tests.test_names(unbatched)),
          "the cases of a batched listing are the tests of an unbatched one")
    check(run_ci_tests.test_names(batched) == ["prism_parity_a_match", "prism_batch_cli_parity_1"],
          "the test names keep the batch")
    manifest.unlink()
    try:
        run_ci_tests.case_names(batched)
        check(False, "a missing manifest is an error")
    except OSError:
        pass
check("PRISM_TEST_BATCH" in run_ci_tests.REQUIRED_COMMON, "CI's configuration batches the render cases")
cache = ci_cache("windows")
cache["PRISM_TEST_BATCH"] = "OFF"
check(len(run_ci_tests.config_drift(cache, "windows")) == 1, "a build that does not batch the render cases is refused")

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
check(len(run_ci_tests.config_drift(windows, "windows")) == 2, "a build without the scene plugin tests is refused")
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

# The retry: a test that failed and then passed is flaky; one that failed
# twice, or passed the first time, is not.
first = {"a": {"status": "fail"}, "b": {"status": "fail"}, "c": {"status": "run"}}
retry = {"a": {"status": "run"}, "b": {"status": "fail"}}
check(run_ci_tests.retried_flaky(first, retry) == ["a"], "only a test that passes on the retry is flaky")
check(run_ci_tests.retried_flaky(first, {}) == [], "no retry, no flaky test")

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
hydra = os.path.join(BUILD, "hydra.exr")
check(len(isolated({"name": "a", "command": ["prism_hydra_render.exe", "s.usda", "/Camera", hydra, "64"]},
                   fake("b", ["--output", hydra]))) == 1,
      "prism_hydra_render's positional output is seen")
products = os.path.join(BUILD, "products")
check(len(isolated({"name": "a", "command": ["prism_hydra_render", "s.usda", "--render-settings", "default", products]},
                   fake("b", ["--output-dir", products]))) == 1,
      "prism_hydra_render's product folder is seen")
check(isolation.hydra_render_output(["--check-transparent-alpha", hydra]) is None, "a check writes nothing")
with tempfile.TemporaryDirectory() as folder:
    manifest = Path(folder) / "batch.json"
    manifest.write_text(json.dumps({"tool": "hydra", "cases": [
        {"name": "case_a", "args": ["s.usda", "/Camera", hydra]}, {"name": "case_b", "args": ["--output", out]}]}),
        encoding="utf-8")
    batch = {"name": "batch", "command": ["prism_hydra_render", "--batch", "--manifest", str(manifest)]}
    check(isolation.written_paths(batch, BUILD) == {isolation.normalized(hydra), isolation.normalized(out)},
          "a render batch writes what its cases write")
    check(len(isolated(batch, fake("b", ["--output", hydra]))) == 1, "a batch's case conflicts with another test")

# The failed cases of a pytest test, from the JUnit file its pytest wrote in this run.
with tempfile.TemporaryDirectory() as folder:
    Path(folder, "prism_python_parity.xml").write_text(
        '<testsuites><testsuite><testcase classname="test_parity_python" name="test_parity[a]"/>'
        '<testcase classname="test_parity_python" name="test_parity[b]"><failure message="x"/></testcase>'
        '<testcase classname="test_parity_python" name="test_parity[c]"><error message="y"/></testcase>'
        '</testsuite></testsuites>', encoding="utf-8")
    cases = run_ci_tests.failed_cases(Path(folder), ["prism_python_parity", "prism_python_api"], 0.0)
    check(cases == {"prism_python_parity": ["test_parity_python::test_parity[b]", "test_parity_python::test_parity[c]"]},
          f"failed pytest cases: {cases}")
    check(run_ci_tests.failed_cases(Path(folder), ["prism_python_parity"], 4e9) == {},
          "a JUnit file older than the run is ignored")

# The failed cases of a render batch (no class name; a case that never finished is an error).
with tempfile.TemporaryDirectory() as python_folder, tempfile.TemporaryDirectory() as render_folder:
    Path(render_folder, "prism_batch_cli_parity_1.xml").write_text(
        '<testsuites><testsuite><testcase name="prism_parity_a_cli"/>'
        '<testcase name="prism_parity_b_cli"><failure message="exit status 1"/></testcase>'
        '<testcase name="prism_parity_c_cli"><error message="did not finish"/></testcase>'
        '</testsuite></testsuites>', encoding="utf-8")
    cases = run_ci_tests.failed_cases([Path(python_folder), Path(render_folder)],
                                      ["prism_batch_cli_parity_1", "prism_python_api"], 0.0)
    check(cases == {"prism_batch_cli_parity_1": ["prism_parity_b_cli", "prism_parity_c_cli"]},
          f"failed render cases: {cases}")

# Without a build tree the script stops before running anything.
with tempfile.TemporaryDirectory() as folder:
    check(run_ci_tests.main(["--build-dir", folder, "--list-only"]) == 2, "a folder without a cache is an error")
    Path(folder, "CMakeCache.txt").write_text("PRISM_ENABLE_VULKAN:BOOL=OFF\n", encoding="utf-8")
    check(run_ci_tests.main(["--build-dir", folder, "--list-only", "--platform", "linux"]) == 2,
          "a build not configured as CI's is refused")
    # A selection of cases never reaches a CI run.
    saved = os.environ.get("PRISM_TEST_CASES")
    try:
        os.environ["PRISM_TEST_CASES"] = "^prism_parity_a_cli$"
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors), contextlib.redirect_stdout(io.StringIO()):
            status = run_ci_tests.main(["--build-dir", folder, "--list-only", "--allow-config-drift"])
        check(status == 2 and "PRISM_TEST_CASES" in errors.getvalue(), "PRISM_TEST_CASES is refused")
    finally:
        os.environ.pop("PRISM_TEST_CASES", None)
        if saved is not None:
            os.environ["PRISM_TEST_CASES"] = saved

if failures:
    print(f"{failures} check(s) failed")
    sys.exit(1)
print("run_ci_tests: all checks passed")
