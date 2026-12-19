#!/usr/bin/env python3
"""Checks that every #include points to the same or a lower source layer.

Rules and allowlist: docs/building.md#source-layers. Exit code 1 on a violation
missing from tools/layering_allowlist.txt or a stale entry. Run by CTest
(prism_layering_test)."""
import argparse
import posixpath
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ALLOWLIST = ROOT / "tools" / "layering_allowlist.txt"
SCANNED = ["src", "shaders", "include", "python/src"]
EXTENSIONS = {".h", ".hpp", ".inl", ".cpp", ".cc", ".mm", ".hlsl", ".hlsli"}
# Quoted includes that are not relative to the including file resolve here.
INCLUDE_ROOTS = ["include", "src", "shaders"]

# Folder -> group, longest prefix first. Group -> rank: an edge may only point to
# the same or a lower rank.
GROUPS = [
    ("include/prism/", "sdk"),
    ("src/core/", "core"),
    ("shaders/integrator/", "integrator"),
    ("shaders/shared/", "integrator"),
    ("src/color/", "foundation"),
    ("src/texture/", "foundation"),
    ("src/cache/", "foundation"),
    ("src/mesh/", "foundation"),
    ("src/camera/", "foundation"),
    ("src/motion/", "foundation"),
    ("src/lights/", "foundation"),
    ("src/bake/", "foundation"),
    ("src/output/", "foundation"),
    ("src/material/program/", "material_program"),
    ("src/material/materialx/", "materialx"),
    ("src/material/mdl/", "mdl"),
    ("src/material/", "material_pipeline"),
    ("src/scene/", "scene"),
    ("src/device/cpu/", "device_cpu"),
    ("src/device/gpu/", "device_gpu"),
    ("src/device/vulkan/", "device_vulkan"),
    ("src/device/metal/", "device_metal"),
    ("src/device/", "device"),
    ("shaders/gpu/", "gpu_shaders"),
    ("src/session/", "session"),
    ("src/renderer/", "session"),
    ("src/usd/", "usd"),
    ("src/gltf/", "gltf"),
    ("src/obj/", "obj"),
    ("src/slx/", "slx"),
    ("src/io/", "io"),
    ("src/cli/", "cli"),
    ("src/hydra/", "hydra"),
    ("python/src/", "python"),
]
GROUPS.sort(key=lambda entry: -len(entry[0]))

RANK = {
    "sdk": 0, "core": 1, "integrator": 2, "foundation": 3,
    "material_program": 4.1, "materialx": 4.2, "mdl": 4.2, "material_pipeline": 4.3,
    "scene": 5,
    "device": 6, "device_cpu": 6, "device_gpu": 6, "device_vulkan": 6, "device_metal": 6, "gpu_shaders": 6,
    "session": 7,
    "usd": 8, "gltf": 8, "obj": 8, "slx": 8, "io": 8,
    "cli": 9, "hydra": 9, "python": 9,
}

DEVICES = {"device", "device_cpu", "device_gpu", "device_vulkan", "device_metal"}
PRODUCERS = {"materialx", "mdl"}
LOADERS = {"usd", "gltf", "obj"}

# Groups a layer must not include even when they are not above it.
FORBIDDEN = {
    "integrator": {"core"},
    "material_program": PRODUCERS,
    "materialx": {"mdl"},
    "mdl": {"materialx"},
    "device": PRODUCERS | {"material_pipeline"},
    "device_cpu": PRODUCERS | {"material_pipeline", "device_gpu", "device_vulkan", "device_metal"},
    "device_gpu": PRODUCERS | {"material_pipeline", "device_cpu", "device_vulkan", "device_metal"},
    "device_vulkan": PRODUCERS | {"material_pipeline", "device_cpu", "device_metal"},
    "device_metal": PRODUCERS | {"material_pipeline", "device_cpu", "device_vulkan"},
    "usd": {"gltf", "obj"},
    "gltf": {"usd", "obj"},
    "obj": {"usd", "gltf"},
    "cli": DEVICES | {"mdl"},
    "hydra": DEVICES | {"mdl"},
    "python": DEVICES | {"mdl"},
}
# Single files a layer may include despite FORBIDDEN: the CPU device shades with
# the native MDL code.
EXCEPTIONS = {
    ("device_cpu", "src/material/mdl/mdl_material.h"),
}

# Third-party include prefixes and the groups that must not include them.
THIRD_PARTY = [
    ("MaterialX/", "MaterialX", {"material_program"}),
    ("mi/", "MDL SDK", {"material_program"} | DEVICES),
    ("vulkan/", "Vulkan", {"material_program"}),
    ("Metal/", "Metal", {"material_program"}),
]
C_HEADERS = {"assert.h", "float.h", "limits.h", "math.h", "stddef.h", "stdint.h", "stdio.h",
             "stdlib.h", "string.h"}

# Files whose folder does not match their layer yet: current path (or folder) ->
# the path that decides the layer.
PLACES = {}

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]')


def layer_path(path):
    """The path that decides the layer of a repository-relative file."""
    if path in PLACES:
        return PLACES[path]
    for prefix, target in sorted(PLACES.items(), key=lambda entry: -len(entry[0])):
        if prefix.endswith("/") and path.startswith(prefix):
            return target + path[len(prefix):]
    return path


def group_of(path):
    placed = layer_path(path)
    for prefix, group in GROUPS:
        if placed.startswith(prefix):
            return group, placed
    return None, placed


def scanned_files():
    for top in SCANNED:
        base = ROOT / top
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.is_file() and path.suffix in EXTENSIONS:
                yield path.relative_to(ROOT).as_posix()


def resolve(including, name, known):
    candidates = [posixpath.normpath(posixpath.join(posixpath.dirname(including), name))]
    candidates += [posixpath.normpath(posixpath.join(root, name)) for root in INCLUDE_ROOTS]
    for candidate in candidates:
        if candidate in known:
            return candidate
    return None


def is_standard(name):
    return ("/" not in name and "." not in name) or name in C_HEADERS


def edge_violation(source_group, target, target_group, target_placed):
    if (source_group, target_placed) in EXCEPTIONS:
        return None
    if target_group in FORBIDDEN.get(source_group, set()):
        return f"{source_group} must not include {target_group}"
    if RANK[target_group] > RANK[source_group]:
        return f"{source_group} includes the higher layer {target_group}"
    return None


def collect():
    files = list(scanned_files())
    known = set(files)
    violations = {}
    unmapped = []
    for path in files:
        source_group, _ = group_of(path)
        if source_group is None:
            unmapped.append(path)
            continue
        text = (ROOT / path).read_text(encoding="utf-8", errors="replace")
        for line in text.splitlines():
            match = INCLUDE_RE.match(line)
            if not match:
                continue
            delimiter, name = match.groups()
            target = resolve(path, name, known) if delimiter == '"' else None
            if target is not None:
                target_group, target_placed = group_of(target)
                if target_group is None:
                    continue
                reason = edge_violation(source_group, target, target_group, target_placed)
                if reason:
                    violations[f"{path} -> {target}"] = reason
                continue
            if source_group == "sdk" and not is_standard(name):
                violations[f"{path} -> <{name}>"] = "the public SDK includes a non-standard header"
                continue
            for prefix, library, groups in THIRD_PARTY:
                if name.startswith(prefix) and source_group in groups:
                    violations[f"{path} -> <{name}>"] = f"{source_group} must not include {library}"
    return violations, unmapped


def read_allowlist():
    if not ALLOWLIST.exists():
        return set()
    entries = set()
    for line in ALLOWLIST.read_text(encoding="utf-8").splitlines():
        line = line.split("#", 1)[0].strip()
        if line:
            entries.add(line)
    return entries


def write_allowlist(violations):
    lines = ["# Known include-direction violations (tools/check_layers.py).",
             "# Regenerate with: python tools/check_layers.py --write-allowlist", ""]
    lines += [f"{edge}  # {violations[edge]}" for edge in sorted(violations)]
    ALLOWLIST.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--write-allowlist", action="store_true",
                        help="rewrite the allowlist with the current violations")
    parser.add_argument("-v", "--verbose", action="store_true", help="list allowed violations too")
    args = parser.parse_args()

    violations, unmapped = collect()
    for path in unmapped:
        print(f"error: no layer for {path} (add its folder to GROUPS or the file to PLACES)")
    if args.write_allowlist:
        write_allowlist(violations)
        print(f"wrote {len(violations)} entries to {ALLOWLIST.relative_to(ROOT).as_posix()}")
        return 1 if unmapped else 0

    allowed = read_allowlist()
    new = sorted(edge for edge in violations if edge not in allowed)
    stale = sorted(allowed - set(violations))
    if args.verbose:
        for edge in sorted(set(violations) & allowed):
            print(f"allowed: {edge}  ({violations[edge]})")
    for edge in new:
        print(f"violation: {edge}  ({violations[edge]})")
    for edge in stale:
        print(f"stale allowlist entry (no longer occurs, remove it): {edge}")
    print(f"{len(violations)} violations, {len(violations) - len(new)} allowlisted, "
          f"{len(new)} new, {len(stale)} stale allowlist entries")
    return 1 if new or stale or unmapped else 0


if __name__ == "__main__":
    sys.exit(main())
