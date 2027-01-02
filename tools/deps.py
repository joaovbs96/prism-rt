#!/usr/bin/env python3
"""One reader for the dependency versions: tools/deps.json (PrismRT's own pins) merged with
external/prism-rt-deps/pins.json (the library pins, which win).

  python tools/deps.py openusd.version          print one value
  python tools/deps.py --json materialx         print a section as JSON
  python tools/deps.py --stack                  the stack tag, e.g. stack-2

As a module: load() returns the merged dictionary.
"""
import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEPS = ROOT / "tools" / "deps.json"
PINS = ROOT / "external" / "prism-rt-deps" / "pins.json"
MISSING = "external/prism-rt-deps/pins.json is missing: run `git submodule update --init --recursive`"
# Sections the deps repository owns.
LIBRARY_SECTIONS = ("openusd", "materialx", "opensubdiv", "onetbb", "embree", "oidn", "mdl_sdk", "dxc",
                    "spirv_cross", "image_deps", "openvdb")


def load_pins():
    if not PINS.exists():
        raise SystemExit(MISSING)
    return json.loads(PINS.read_text(encoding="utf-8"))


def load():
    deps = json.loads(DEPS.read_text(encoding="utf-8"))
    pins = load_pins()
    merged = dict(deps)
    for name in LIBRARY_SECTIONS:
        merged[name] = {**deps.get(name, {}), **pins[name]}  # keeps PrismRT-only keys such as library_digest
    python = dict(deps["python"])
    for key in ("version", "linux_package", "macos_package", "packages"):
        python[key] = pins["python"][key]
    merged["python"] = python
    merged["stack"] = pins["stack"]
    return merged


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("key", nargs="?", help="dotted key, e.g. onetbb.version")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--stack", action="store_true")
    args = parser.parse_args()
    merged = load()
    if args.stack:
        print(f"stack-{merged['stack']}")
        return 0
    if not args.key:
        parser.error("a key or --stack")
    value = merged
    for part in args.key.split("."):
        value = value[part]
    print(json.dumps(value, indent=2) if args.json or isinstance(value, (dict, list)) else value)
    return 0


if __name__ == "__main__":
    sys.exit(main())
