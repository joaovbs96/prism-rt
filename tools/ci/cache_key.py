#!/usr/bin/env python3
"""Cache keys of the macOS CI's dependency stacks, from tools/deps.json.

    python3 tools/ci/cache_key.py [--platform NAME] [--github-output]

Each key names the main versions of its stack, the stack revision
(stack_revision in tools/deps.json: bump it to force a rebuild), the runner
image (--platform, default ImageOS or "local") and a hash of the deps.json
fields the stack's scripts read, of those scripts (line endings normalised)
and of the keys of the stacks it links. A change to another part of deps.json
(a scene plugin commit, say) keeps the key. The Windows stacks' keys come
from tools/deps.psm1 (tools/ci/export_deps.ps1), the manylinux ones from the
image layers (tools/build_wheels_manylinux.sh).

Prints "<stack>_key=<key>" per stack; --github-output also appends them to
the file GITHUB_OUTPUT names.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent

# stack: (fields of deps.json, scripts, stacks it links, versions in the key)
STACKS = {
    "base": (["onetbb", "embree", "image_deps", "spirv_cross"],
             ["tools/build_onetbb_macos.sh", "tools/build_embree_macos.sh", "tools/build_image_deps_macos.sh",
              "tools/build_spirv_cross_macos.sh"], [],
             lambda d: [f"tbb-{d['onetbb']['version']}", f"embree-{d['embree']['version']}",
                        f"oiio{image_version(d, 'openimageio')}", f"ocio-{image_version(d, 'opencolorio')}"]),
    "usd": (["openusd", "opensubdiv", "materialx", "python.version", "python.packages", "python.macos_package"],
            ["tools/ci/build_usd_stack_macos.sh", "tools/ci/fetch_python_macos.sh"], ["base"],
            lambda d: [d['openusd']['version'], f"osd-{d['opensubdiv']['version']}",
                       f"mtlx-{d['materialx']['version']}", f"py{d['python']['macos_package']['cpython']}"]),
    # OpenUSD without Python for the wheels; it links the usd stack's
    # OpenSubdiv and MaterialX.
    "usd_wheel": (["openusd"], ["tools/ci/build_usd_stack_macos.sh"], ["base", "usd"],
                  lambda d: [d['openusd']['version'], "nopython"]),
    "mdl": (["mdl_sdk"], ["tools/build_mdl_sdk.sh", "tools/ci/build_clang_macos.sh"], ["base"],
            lambda d: [d['mdl_sdk']['version'], f"clang-{d['mdl_sdk']['clang']}"]),
    "oidn": (["oidn"], ["tools/ci/build_oidn_macos.sh"], ["base"],
             lambda d: [d['oidn']['version'], f"ispc-{d['oidn']['ispc']}"]),
    "openvdb": (["openvdb"], ["tools/build_openvdb.sh"], ["base"], lambda d: [d['openvdb']['version']]),
}


def image_version(deps: dict, name: str) -> str:
    return next(p["version"] for p in deps["image_deps"]["packages"] if p["name"] == name)


def field(deps: dict, path: str):
    value = deps
    for part in path.split("."):
        value = value[part]
    return value


def strip_comments(value):
    """The value without its "_comment" entries: a reworded comment keeps the key."""
    if isinstance(value, dict):
        return {k: strip_comments(v) for k, v in value.items() if k != "_comment"}
    if isinstance(value, list):
        return [strip_comments(v) for v in value]
    return value


def keys(deps: dict, platform: str) -> dict[str, str]:
    result: dict[str, str] = {}
    for stack, (fields, scripts, links, versions) in STACKS.items():
        digest = hashlib.sha256()
        for path in fields:
            digest.update(f"{path}\n{json.dumps(strip_comments(field(deps, path)), sort_keys=True)}\n".encode())
        for script in scripts:
            text = (ROOT / script).read_bytes().replace(b"\r\n", b"\n")
            digest.update(script.encode() + b"\n" + text + b"\n")
        for link in links:
            digest.update(f"{link}={result[link]}\n".encode())
        parts = ["mac", stack, *versions(deps), f"r{deps['stack_revision']}", platform, digest.hexdigest()[:16]]
        result[stack] = "-".join(parts)
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--platform", default=os.environ.get("ImageOS") or "local")
    parser.add_argument("--github-output", action="store_true")
    args = parser.parse_args()
    deps = json.loads((ROOT / "tools/deps.json").read_text(encoding="utf-8"))
    lines = [f"{stack}_key={key}" for stack, key in keys(deps, args.platform).items()]
    print("\n".join(lines))
    if args.github_output:
        output = os.environ.get("GITHUB_OUTPUT")
        if not output:
            print("error: GITHUB_OUTPUT is not set", file=sys.stderr)
            return 1
        with open(output, "a", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
