#!/usr/bin/env python3
"""How much of the CPU tests' time is fixed per-process overhead.

    python3 tools/measure_test_overhead.py --build-dir DIR [--config RelWithDebInfo]
        [--repeat 10] [--durations FILE] [--unit-exe NAME] [--output FILE.json]

Two parts, both CPU only (no GPU device is opened):

1. Measure. The variants below run interleaved (round 1 runs every variant
   once, then round 2, ...) so that load on the machine hits all of them
   alike; the report gives each variant's median, minimum and maximum in
   seconds. The cache is warmed by one untimed run of each variant.
     cli_version        PrismRT --version (process start and library load)
     cli_minimal        PrismRT, a one-quad scene at 8x8, 1 spp, default material
     cli_minimal_mtlx   the same with one MaterialX material
     hydra_minimal      prism_hydra_render, the same scene
     hydra_minimal_mtlx prism_hydra_render, the same scene with the material
     py_import          python -c "import prismrt"
     py_import_usd      python -c "import prismrt.usd"
     py_pytest_empty    an empty test through the launcher the python tests
                        use (python -m pytest, the package's conftest.py, the
                        environment of the prism_python_* tests)
     unit_trivial       a C++ unit-test executable doing nothing (--unit-exe,
                        default: the first of a list of small ones found)
     compare_trivial    prism_compare_images without arguments

2. Classify and estimate (with --durations, the file written by
   tools/run_ci_tests.py): every registered test is classified by its command
   (`ctest --show-only=json-v1`) as CLI render, Hydra render, Python (pytest or
   script), CMake script, C++ unit or other. For each kind the report gives
   the number of tests, their summed time, the fixed overhead measured for the
   kind and count * overhead: the most that batching several cases per process
   could save. Tests that must stay separate (cold caches, exit status,
   memory limits, teardown, latency, environment and locale) are listed with
   the reason.

The environment is the caller's (PATH and so on, as for run_ci_tests.py); the
python variants add the environment CTest gives the prism_python_* tests.
Nothing is written into the build tree except the work folder (--work,
default: a temporary folder).
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

MINIMAL_SCENE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
)

def Camera "Camera"
{
    float focalLength = 35
    float horizontalAperture = 36
    float verticalAperture = 36
    float2 clippingRange = (0.1, 100)
    double3 xformOp:translate = (0, 0, 5)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}

def DistantLight "Light"
{
    float inputs:intensity = 3
    float3 xformOp:rotateXYZ = (-45, 30, 0)
    uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
}

def Xform "World"
{
    def Mesh "Quad" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        uniform token subdivisionScheme = "none"
@BINDING@
    }
@MATERIAL@
}
"""

MATERIAL = """
    def Material "Material"
    {
        token outputs:mtlx:surface.connect = </World/Material/Surface.outputs:out>

        def Shader "Surface"
        {
            uniform token info:id = "ND_standard_surface_surfaceshader"
            color3f inputs:base_color = (0.8, 0.3, 0.2)
            token outputs:out
        }
    }
"""

# Small C++ test executables with nothing to do, in the order tried.
# They print their usage and exit with a nonzero status when run without
# arguments, which is all the process start and library load.
UNIT_CANDIDATES = ["prism_scene_features_test", "prism_repair_probe_test", "prism_mesh_source_test"]

# An environment variable set by at least this share of the tests is standard
# (the CTest setup); a test with another one has its own environment.
STANDARD_ENV_SHARE = 0.015

# Tests that must stay one process each: pattern on the test name -> reason.
SEPARATE = [
    (r"cold|fresh|first_run|clear_cache|cache_(trim|info|policy|dir)|stale|unwritable", "cold or edited cache"),
    (r"(^|_)(exit|teardown|crash|abort|signal|kill|interrupt|cancel|fault)(_|$)|clean_exit", "exit status or teardown"),
    (r"(^|_)oom(_|$)|memory_limit|capped|size_limit", "memory limit"),
    (r"latency|timeout|time_limit|(^|_)(stall|hang)(_|$)", "latency or timeout"),
    (r"locale|utf8|unicode|codepage|long_path|path_with|space_in", "locale or path encoding"),
    (r"cli_environment_|environment_variable", "environment variables"),
    (r"concurrent|fresh_process|several_processes", "several processes by design"),
]


REGISTERED: dict[str, Path] = {}  # executable name -> path, from the registered tests' commands


def exe(build: Path, config: str, name: str) -> Path:
    suffix = ".exe" if sys.platform == "win32" else ""
    if name in REGISTERED:
        return REGISTERED[name]
    for folder in (build / config, build / "bin", build):
        if (folder / (name + suffix)).is_file():
            return folder / (name + suffix)
    raise SystemExit(f"error: {name} not found in {build}")


def ctest_json(build: Path, config: str) -> list[dict]:
    result = subprocess.run(["ctest", "--test-dir", str(build), "-C", config, "--show-only=json-v1"],
                            capture_output=True, text=True)
    if result.returncode != 0:
        raise SystemExit(f"error: ctest --show-only failed:\n{result.stderr}")
    tests = json.loads(result.stdout).get("tests", [])
    for test in tests:
        command = test.get("command") or []
        if command and Path(command[0]).is_file():
            REGISTERED.setdefault(Path(command[0]).stem, Path(command[0]))
    return tests


def properties(test: dict) -> dict:
    return {p["name"]: p["value"] for p in test.get("properties", [])}


def environment_of(tests: list[dict], name: str) -> dict[str, str]:
    for test in tests:
        if test["name"] == name:
            return dict(item.split("=", 1) for item in properties(test).get("ENVIRONMENT", []) if "=" in item)
    return {}


def write_scenes(work: Path) -> tuple[Path, Path]:
    plain = work / "minimal.usda"
    plain.write_text(MINIMAL_SCENE.replace("@BINDING@", "").replace("@MATERIAL@", ""), encoding="utf-8")
    material = work / "minimal_mtlx.usda"
    material.write_text(
        MINIMAL_SCENE.replace("@BINDING@", "        rel material:binding = </World/Material>")
        .replace("@MATERIAL@", MATERIAL), encoding="utf-8")
    return plain, material


def timed(command: list[str], env: dict[str, str], cwd: Path, any_status: bool = False) -> float:
    start = time.perf_counter()
    result = subprocess.run(command, env=env, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    seconds = time.perf_counter() - start
    if result.returncode != 0 and not any_status:
        raise SystemExit(f"error: {' '.join(command)} exited {result.returncode}:\n"
                         f"{result.stdout.decode(errors='replace')[-2000:]}")
    return seconds


def measure(build: Path, config: str, repeat: int, work: Path, unit_name: str | None,
            tests: list[dict]) -> dict[str, dict[str, float]]:
    cli = exe(build, config, "PrismRT")
    hydra = exe(build, config, "prism_hydra_render")
    plain, material = write_scenes(work)
    out = work / "out"
    out.mkdir(exist_ok=True)

    env = dict(os.environ)
    env["PRISM_CACHE_DIR"] = str(work / "cache")
    env["PRISM_DISABLE_VULKAN"] = "1"
    python_env = dict(env)
    python_env.update({k: v for k, v in environment_of(tests, "prism_python_version").items()
                       if k not in ("PRISM_CACHE_DIR",)})
    python_env["PRISM_TEST_OUTPUT"] = str(work / "python_out")
    python = sys.executable
    for test in tests:  # the interpreter the tests use
        if test["name"] == "prism_python_version" and test.get("command"):
            python = test["command"][0]

    empty = work / "pytest_empty"
    empty.mkdir(exist_ok=True)
    conftest = Path(python_env.get("PRISM_TEST_SOURCE", ".")) / "tests" / "python" / "conftest.py"
    if conftest.is_file():
        shutil.copy2(conftest, empty / "conftest.py")
    (empty / "test_empty.py").write_text("def test_empty():\n    pass\n", encoding="utf-8")

    common = ["--device", "cpu", "--width", "8", "--height", "8", "--spp", "1", "--adaptive-threshold", "0"]
    variants: dict[str, tuple[list[str], dict[str, str], Path]] = {
        "cli_version": ([str(cli), "--version"], env, work),
        "cli_minimal": ([str(cli), "--scene", str(plain), "--camera", "/Camera", "--output",
                         str(out / "cli.png"), "--no-progress", "--no-banner", *common], env, work),
        "cli_minimal_mtlx": ([str(cli), "--scene", str(material), "--camera", "/Camera", "--output",
                              str(out / "cli_mtlx.png"), "--no-progress", "--no-banner", *common], env, work),
        "hydra_minimal": ([str(hydra), str(plain), "/Camera", str(out / "hydra.exr"), "8", "8", "1",
                           "--adaptive-threshold", "0"], env, work),
        "hydra_minimal_mtlx": ([str(hydra), str(material), "/Camera", str(out / "hydra_mtlx.exr"), "8", "8", "1",
                                "--adaptive-threshold", "0"], env, work),
        "py_import": ([python, "-c", "import prismrt"], python_env, work),
        "py_import_usd": ([python, "-c", "import prismrt.usd"], python_env, work),
        "py_pytest_empty": ([python, "-m", "pytest", "-q", "-p", "no:cacheprovider", "-rs",
                             str(empty / "test_empty.py")], python_env, empty),
    }
    names = [unit_name] if unit_name else UNIT_CANDIDATES
    for name in names:
        try:
            unit = exe(build, config, name)
        except SystemExit:
            continue
        variants["unit_trivial"] = ([str(unit)], env, work)
        break
    else:
        print("warning: no trivial unit-test executable found (--unit-exe NAME)", file=sys.stderr)

    # python's PYTHONPATH-style setup comes from the test environment; the
    # package's directory is on sys.path through conftest.py, so the import
    # variants get it from PYTHONPATH.
    package = python_env.get("PRISM_TEST_PACKAGE")
    if package:
        for key in ("py_import", "py_import_usd"):
            variants[key][1]["PYTHONPATH"] = os.pathsep.join(
                filter(None, [package, python_env.get("PRISM_TEST_PXR", ""), env.get("PYTHONPATH", "")]))

    # Started without arguments: usage text and a nonzero status.
    variants["compare_trivial"] = ([str(exe(build, config, "prism_compare_images"))], env, work)
    lenient = {"unit_trivial", "compare_trivial"}
    for name, (command, venv, cwd) in variants.items():  # warm the caches, untimed
        timed(command, venv, cwd, name in lenient)
    samples: dict[str, list[float]] = {name: [] for name in variants}
    for _ in range(repeat):
        for name, (command, venv, cwd) in variants.items():
            samples[name].append(timed(command, venv, cwd, name in lenient))
    return {name: {"median": statistics.median(v), "min": min(v), "max": max(v), "n": len(v)}
            for name, v in samples.items()}


def kind_of(test: dict) -> str:
    command = test.get("command") or []
    if not command:
        return "other"
    program = Path(command[0]).name.lower()
    program = program[:-4] if program.endswith(".exe") else program
    joined = " ".join(command)
    if program == "prismrt":
        return "cli"
    if program == "prism_hydra_render":
        return "hydra"
    if program == "prism_compare_images":
        return "compare_images"
    if program.startswith("python"):
        return "python_pytest" if "-m pytest" in joined or "pytest" in joined else "python_script"
    if program == "cmake":
        if re.search(r"prism_hydra_render|HYDRA", joined):
            return "cmake_script_hydra"
        if re.search(r"PrismRT|PRISMRT|CLI", joined):
            return "cmake_script_cli"
        return "cmake_script"
    return "cpp_unit"


# The measured variant whose cost one process of the kind pays at least.
OVERHEAD_OF = {
    "cli": "cli_minimal",
    "hydra": "hydra_minimal",
    "python_pytest": "py_pytest_empty",
    "python_script": "py_import",
    "cmake_script_cli": "cli_minimal",
    "cmake_script_hydra": "hydra_minimal",
    "cmake_script": None,
    "cpp_unit": "unit_trivial",
    "compare_images": "compare_trivial",
    "other": None,
}


def standard_env(tests: list[dict]) -> set[str]:
    counts: dict[str, int] = {}
    for test in tests:
        for key in {item.split("=", 1)[0] for item in properties(test).get("ENVIRONMENT", [])}:
            counts[key] = counts.get(key, 0) + 1
    return {key for key, n in counts.items() if n >= STANDARD_ENV_SHARE * len(tests)}


def separate_reason(test: dict, common: set[str]) -> str | None:
    name = test["name"].lower()
    for pattern, reason in SEPARATE:
        if re.search(pattern, name):
            return reason
    extra = set(item.split("=", 1)[0] for item in properties(test).get("ENVIRONMENT", [])) - common
    if extra:
        return "own environment: " + ", ".join(sorted(extra))
    return None


def classify(tests: list[dict], durations: dict[str, dict], medians: dict[str, dict[str, float]]) -> dict:
    kinds: dict[str, dict] = {}
    separate: list[dict] = []
    common = standard_env(tests)
    for test in tests:
        name = test["name"]
        if durations and name not in durations:
            continue  # not in the tier
        seconds = float(durations.get(name, {}).get("seconds", 0.0))
        kind = kind_of(test)
        entry = kinds.setdefault(kind, {"tests": 0, "seconds": 0.0, "separate": 0})
        entry["tests"] += 1
        entry["seconds"] += seconds
        reason = separate_reason(test, common)
        if reason:
            entry["separate"] += 1
            separate.append({"name": name, "kind": kind, "seconds": seconds, "reason": reason})
    for kind, entry in kinds.items():
        variant = OVERHEAD_OF.get(kind)
        overhead = medians.get(variant, {}).get("median") if variant else None
        entry["overhead_variant"] = variant
        entry["overhead_seconds"] = overhead
        entry["savings_upper_bound_seconds"] = None if overhead is None else entry["tests"] * overhead
        # Without the tests that must stay separate.
        entry["savings_batchable_seconds"] = (None if overhead is None
                                              else (entry["tests"] - entry["separate"]) * overhead)
    return {"kinds": kinds, "separate": sorted(separate, key=lambda item: (item["reason"], item["name"]))}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--config", default="RelWithDebInfo")
    parser.add_argument("--repeat", type=int, default=10)
    parser.add_argument("--durations", type=Path, help="the JSON file of tools/run_ci_tests.py")
    parser.add_argument("--unit-exe", help="a trivial C++ unit-test executable of the build tree")
    parser.add_argument("--work", type=Path, help="work folder (default: a temporary one)")
    parser.add_argument("--output", type=Path, help="write the results as JSON")
    parser.add_argument("--classify-only", action="store_true", help="skip the measurements")
    parser.add_argument("--medians", type=Path, help="with --classify-only: the --output file of an earlier run, "
                        "whose measurements the estimates use")
    args = parser.parse_args()

    build = args.build_dir.resolve()
    tests = ctest_json(build, args.config)
    medians: dict[str, dict[str, float]] = {}
    with tempfile.TemporaryDirectory(prefix="prism-overhead-") as scratch:
        work = (args.work or Path(scratch)).resolve()
        work.mkdir(parents=True, exist_ok=True)
        if args.classify_only and args.medians:
            medians = json.loads(args.medians.read_text(encoding="utf-8")).get("medians", {})
        if not args.classify_only:
            medians = measure(build, args.config, args.repeat, work, args.unit_exe, tests)
            print(f"{'variant':22} {'median':>8} {'min':>8} {'max':>8}  (seconds, n={args.repeat})")
            for name, stats in medians.items():
                print(f"{name:22} {stats['median']:8.3f} {stats['min']:8.3f} {stats['max']:8.3f}")
    durations: dict[str, dict] = {}
    if args.durations:
        durations = json.loads(args.durations.read_text(encoding="utf-8")).get("tests", {})
    summary = classify(tests, durations, medians)
    print(f"\n{'kind':20} {'tests':>6} {'total s':>9} {'overhead s':>11} {'savings s':>10} {'w/o separate':>13}")
    for kind, entry in sorted(summary["kinds"].items()):
        overhead, savings, batchable = (entry["overhead_seconds"], entry["savings_upper_bound_seconds"],
                                        entry["savings_batchable_seconds"])
        print(f"{kind:20} {entry['tests']:6d} {entry['seconds']:9.0f} "
              f"{'-' if overhead is None else format(overhead, '11.3f'):>11} "
              f"{'-' if savings is None else format(savings, '10.0f'):>10} "
              f"{'-' if batchable is None else format(batchable, '13.0f'):>13}")
    print(f"\ntests that must stay separate: {len(summary['separate'])}")
    for item in summary["separate"]:
        print(f"  {item['reason']:32} {item['kind']:16} {item['seconds']:7.1f}  {item['name']}")
    if args.output:
        args.output.write_text(json.dumps({"medians": medians, **summary}, indent=1, sort_keys=True) + "\n",
                               encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
