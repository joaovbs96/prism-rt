#!/usr/bin/env python3
"""Generates the Houdini Solaris dialog scripts of hdPrism's render settings.

Reads the delegate's setting descriptors (the JSON of prism:device:settingDescriptors)
and writes, under tools/houdini_plugins/soho/parameters:
- HdPrismRendererPlugin_Global.ds: every setting as a parameter of the Render
  Settings LOP, named for its RenderSettings attribute;
- HdPrismRendererPlugin_Viewport.ds: the everyday settings in the viewport's
  display options and toolbar, named for the delegate's setting keys.
Settings are grouped into folders by their group; text settings with choices get
a menu. Houdini stores attribute names as parameter names in the encoding of
hou.text.encodeParm.

  generate_houdini_settings.py (--descriptors FILE | --dump EXE) [--check]

--dump runs EXE contract-dump setting-descriptors. --check writes nothing and
exits 1 when the committed files differ (run by CTest).
"""
import argparse
import difflib
import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "tools" / "houdini_plugins" / "soho" / "parameters"
PLUGIN = "HdPrismRendererPlugin"

# Settings whose RenderSettings attribute is not their key, and settings the
# Render Settings LOP already shows (UsdRenderSettings' own attributes).
ATTRIBUTE = {"domeLightCameraVisibility": "prism:domeLightCameraVisibility"}
LOP_OWN = {"renderingColorSpace"}

TYPES = {"bool": "toggle", "int": "integer", "float": "float", "string": "string"}


def _allowed(c):
    return c.isascii() and (c.isalnum() or c == "_")


def encode_parm(name):
    """hou.text.encodeParm: names with other characters than [A-Za-z0-9_] become
    xn__ + their allowed characters + '_' + the others as a bootstring (RFC 3492
    with '_' as delimiter and code points counted from 1)."""
    if name and all(_allowed(c) for c in name) and not name[0].isdigit():
        return name
    base, tmin, tmax, skew, damp = 36, 1, 26, 38, 700

    def digit(d):
        return chr(d + 22 + 75 * (d < 26))

    def adapt(delta, points, first):
        delta = delta // damp if first else delta // 2
        delta += delta // points
        k = 0
        while delta > ((base - tmin) * tmax) // 2:
            delta //= base - tmin
            k += base
        return k + (base - tmin + 1) * delta // (delta + skew)

    out = "".join(c for c in name if _allowed(c)) + "_"
    handled = basic = sum(_allowed(c) for c in name)
    n, delta, bias = 1, 0, 72
    while handled < len(name):
        m = min(ord(c) for c in name if not _allowed(c) and ord(c) >= n)
        delta += (m - n) * (handled + 1)
        n = m
        for c in name:
            if _allowed(c) or ord(c) < n:
                delta += 1
            elif ord(c) == n:
                q, k = delta, base
                while True:
                    t = tmin if k <= bias else tmax if k >= bias + tmax else k - bias
                    if q < t:
                        break
                    out += digit(t + (q - t) % (base - t))
                    q = (q - t) // (base - t)
                    k += base
                out += digit(q)
                bias = adapt(delta, handled + 1, handled == basic)
                delta = 0
                handled += 1
        delta += 1
        n += 1
    return "xn__" + out


def _quote(text):
    return '"' + str(text).replace("\\", "\\\\").replace('"', '\\"') + '"'


def _number(value, kind):
    return str(int(value)) if kind == "int" else repr(float(value)).removesuffix(".0")


def _default(d):
    if d["type"] == "bool":
        return "1" if d["default"] else "0"
    if d["type"] in ("int", "float"):
        return _number(d["default"], d["type"])
    return d["default"]


def _range(d):
    """Houdini's slider range: the soft bounds, strict (!) where they are the hard
    ones; a hard bound without a soft one is used as is."""
    if d["type"] not in ("int", "float"):
        return None
    ends = []
    for hard, soft in (("min", "softMin"), ("max", "softMax")):
        if soft in d:
            ends.append(_number(d[soft], d["type"]) + ("!" if d.get(hard) == d[soft] else ""))
        elif hard in d:
            ends.append(_number(d[hard], d["type"]) + "!")
        else:
            ends.append(None)
    if ends == [None, None]:
        return None
    lo = ends[0] or "0"
    hi = ends[1] or _number(max(10, float(lo.rstrip("!")) + 10), d["type"])
    return f"{lo} {hi}"


def _parm(d, name, viewport):
    label, _, _ = d["label"].partition(" (")
    lines = ["    parm {",
             f"\tname\t{_quote(encode_parm(name))}",
             f"\tlabel\t{_quote(label)}",
             f"\ttype\t{TYPES[d['type']]}",
             f"\tdefault\t{{ {_quote(_default(d))} }}"]
    if d["choices"]:
        lines.append("\tmenu\t{ " + " ".join(f"{_quote(c)} {_quote(c)}" for c in d["choices"]) + " }")
    bounds = _range(d)
    if bounds:
        lines.append(f"\trange\t{{ {bounds} }}")
    lines.append(f"\thelp\t{_quote(d['label'])}")
    lines.append(f"\tparmtag\t{{ \"spare_category\" {_quote(d['group'])} }}")
    if viewport:
        lines.append('\tparmtag\t{ "uiscope" "viewport toolbar" }')
    lines.append(f"\tparmtag\t{{ \"usdvaluetype\" {_quote(d['type'])} }}")
    lines.append("    }")
    return "\n".join(lines)


def dialog(descriptors, viewport):
    """The text of the Global (viewport=False) or Viewport dialog script."""
    kind = "Viewport" if viewport else "Global"
    head = [f"// {PLUGIN}_{kind}.ds: generated by tools/generate_houdini_settings.py",
            "// from hdPrism's setting descriptors. Do not edit.",
            '#include "$HFS/houdini/soho/parameters/CommonMacros.ds"',
            "",
            "{",
            '    name\t"prism"',
            '    label\t"PrismRT"',
            '    parmtag\t{ spare_opfilter "!!SHOP/PROPERTIES!!" }',
            '    parmtag\t{ spare_classtags "render" }',
            "", ""]
    parms = []
    for d in descriptors:
        if viewport:
            if d["everyday"]:
                parms.append(_parm(d, d["key"], True))
        elif d["key"] not in LOP_OWN:
            parms.append(_parm(d, ATTRIBUTE.get(d["key"], d["key"]), False))
    return "\n".join(head) + "\n\n".join(parms) + "\n}\n"


def dump(program):
    """The descriptors JSON of program, with the built-in defaults: the PRISM_
    variables that override defaults are left out."""
    env = {k: v for k, v in os.environ.items() if not k.startswith("PRISM_")}
    return subprocess.run([program, "contract-dump", "setting-descriptors"], check=True,
                          capture_output=True, text=True, env=env).stdout


def outputs(descriptors):
    return {OUT / f"{PLUGIN}_{kind}.ds": dialog(descriptors, kind == "Viewport")
            for kind in ("Global", "Viewport")}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--descriptors", type=Path, help="the descriptors JSON")
    source.add_argument("--dump", help="a program with contract-dump setting-descriptors")
    parser.add_argument("--check", action="store_true", help="compare, write nothing")
    args = parser.parse_args()
    if args.dump:
        text = dump(args.dump)
    else:
        text = args.descriptors.read_text(encoding="utf-8")
    failed = False
    for path, content in outputs(json.loads(text)).items():
        old = path.read_text(encoding="utf-8") if path.exists() else ""
        if args.check:
            if old != content:
                failed = True
                sys.stdout.writelines(difflib.unified_diff(
                    old.splitlines(True), content.splitlines(True), str(path), "generated"))
        elif old != content:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8", newline="\n")
            print(f"wrote {path.relative_to(ROOT)}")
    if failed:
        print("Run tools/generate_houdini_settings.py to update the dialog scripts.", file=sys.stderr)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
