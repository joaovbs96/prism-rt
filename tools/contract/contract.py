"""PrismRT's 1.x compatibility contract (docs/site/versioning.md): what each
surface looks like now (the live side), and the rules that decide whether a
change to it is an addition (allowed) or a break (a major version).

Surfaces and their baselines in tests/contract/:
  cli.json       the command-line flags and what each does to the CLI's options
  settings.json  the prism:* render settings: type, default, what a
                 RenderSettings prim's value does to the CLI's options
  python_api.json  the prismrt package: names, parameters, return types,
                 property types and defaults
  cpp_api.json   the declarations of include/prism/
"""

from __future__ import annotations

import atexit
import functools
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[1]
BASELINES = SOURCE / "tests" / "contract"
KINDS = ("cli", "settings", "python", "cpp")
BASELINE_FILE = {"cli": "cli.json", "settings": "settings.json", "python": "python_api.json", "cpp": "cpp_api.json"}

sys.path.insert(0, str(HERE))
import cpp_api  # noqa: E402

# Environment variables that never change a default (paths to libraries and
# tools, the test's own switches); every other PRISM_* variable is removed so
# the defaults are the built-in ones.
_KEEP_VARIABLES = {"PRISM_DISABLE_VULKAN", "PRISM_MATERIALX_LIBRARY_PATH", "PRISM_MATERIALX_MDL",
                   "PRISM_MDL_SDK_ROOT", "PRISM_DXC", "PRISM_DXC_DEFAULT", "PRISM_IMAGE_DEPS_BIN"}


def clean_environment(cache_dir: str | None = None) -> dict:
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("PRISM_") or k.upper() in _KEEP_VARIABLES}
    env["PRISM_DISABLE_VULKAN"] = "1"
    env["PRISM_CACHE_DIR"] = cache_dir or _scratch_cache()
    return env


@functools.cache
def _scratch_cache() -> str:
    path = tempfile.mkdtemp(prefix="prism_contract_cache_")
    atexit.register(shutil.rmtree, path, ignore_errors=True)
    return path


def load_baseline(kind: str) -> dict:
    path = BASELINES / BASELINE_FILE[kind]
    if not path.exists():
        return {}
    return json.loads(path.read_text(encoding="utf-8"))["entries"]


def write_baseline(kind: str, entries: dict):
    path = BASELINES / BASELINE_FILE[kind]
    data = {"about": ABOUT[kind], "entries": dict(sorted(entries.items()))}
    path.write_text(json.dumps(data, indent=1, sort_keys=False, ensure_ascii=False) + "\n", encoding="utf-8",
                    newline="\n")


ABOUT = {
    "cli": "PrismRT's command-line flags (1.x contract). Each probe is an argument list; 'effects' are the CLI "
           "options it sets. Written by tools/contract/update_baseline.py; entries are only added.",
    "settings": "The prism:* render settings (1.x contract): type and default in the Hydra delegate, and what a "
                "RenderSettings prim's value does to the CLI's options. Written by tools/contract/update_baseline.py.",
    "python": "The public API of the prismrt package (1.x contract). Written by tools/contract/update_baseline.py.",
    "cpp": "The declarations of include/prism/ (1.x contract, source level). Written by "
           "tools/contract/update_baseline.py; tests/contract/api_usage.cpp is generated from it.",
}

# ---------------------------------------------------------------------------
# Live side


def run(command: list[str], env: dict, timeout: int = 300) -> subprocess.CompletedProcess:
    return subprocess.run(command, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace",
                          timeout=timeout)


def live_cpp() -> dict:
    return cpp_api.extract(SOURCE / "include" / "prism")


def live_python(python: str, package: str, pxr: str | None) -> dict:
    command = [python, str(HERE / "python_api.py"), "--package", package]
    if pxr:
        command += ["--pxr", pxr]
    result = run(command, clean_environment())
    if result.returncode != 0:
        raise RuntimeError(f"python_api.py failed ({result.returncode}):\n{result.stderr}")
    return json.loads(result.stdout)


def dump_settings(dump_exe: str) -> list[dict]:
    result = run([dump_exe, "contract-dump", "settings"], clean_environment())
    if result.returncode != 0:
        raise RuntimeError(f"contract-dump settings failed ({result.returncode}):\n{result.stderr}")
    return json.loads(result.stdout[result.stdout.index("["):])


def run_probes(dump_exe: str, probes: list[list[str]]) -> list[dict]:
    """Runs the CLI probes (argument lists; '@setting', KEY, TYPE, VALUE,
    then arguments for a RenderSettings value) in one process."""
    with tempfile.TemporaryDirectory(prefix="prism_contract_") as work:
        path = Path(work) / "probes.txt"
        path.write_text("\n".join("\t".join(p) for p in probes) + "\n", encoding="utf-8")
        result = run([dump_exe, "contract-dump", "cli", str(path)], clean_environment(str(Path(work) / "cache")))
    if result.returncode != 0:
        raise RuntimeError(f"contract-dump cli failed ({result.returncode}):\n{result.stderr}")
    lines = [line for line in result.stdout.splitlines() if line.startswith("{\"ok\"")]
    if len(lines) != len(probes):
        raise RuntimeError(f"contract-dump cli answered {len(lines)} of {len(probes)} probes:\n{result.stderr}")
    return [json.loads(line) for line in lines]


# The arguments every probe starts from: a scene with a named camera, one
# with an explicit camera, the material preview.
BASES = {
    "scene": ["--scene", "scene.usda", "--camera", "/Camera"],
    "explicit_camera": ["--scene", "scene.usda", "--camera-position", "0,0,5", "--camera-target", "0,0,0"],
    "material": ["--material", "material.mtlx"],
}
# Flags that run alone (outside the option parser): their contract is their
# exit status (tests/contract/cli_exit.py).
COMMANDS = {"--help", "-h", "--version", "--list-devices", "--cache-info", "--cache-trim", "--clear-cache",
            "--self-test"}
# Values tried, in order, for a flag the baseline does not know yet.
CANDIDATES = ["3", "0.5", "true", "false", "1,2,3", "0,0,1,1", "0,0,0,1,1,1", "2,4", "on", "off", "auto", "cpu", "replace",
              "balanced", "class", "low", "spatial", "unclamped", "bsdf", "bilinear", "reference", "16", "none",
              "working", "lin_rec709", "acescg", "sRGB", "visible", "name", "name=source", "/Path", "value.txt", "x"]


def help_flags(cli_exe: str) -> tuple[list[str], list[tuple[str, str]]]:
    """The flags --help names, and the (flag, choice) pairs of those it lists
    with their choices (--mnee auto|on|off)."""
    result = run([cli_exe, "--help"], clean_environment())
    if result.returncode != 0:
        raise RuntimeError(f"PrismRT --help failed ({result.returncode})")
    flags = sorted(set(re.findall(r"(?<![\w-])(--[a-z][a-z0-9-]*[a-z0-9]|-h)(?![\w-])", result.stdout)))
    choices = []
    for flag, values in re.findall(r"(--[a-z][a-z0-9-]*) ([a-z0-9_]+(?:\|[a-z0-9_]+)+)", result.stdout):
        choices += [(flag, value) for value in values.split("|") if flag not in COMMANDS]
    return flags, sorted(set(choices))


def _effects(base: dict, probe: dict) -> dict:
    return {k: v for k, v in probe["options"].items() if base["options"].get(k) != v}


def live_cli(dump_exe: str, baseline: dict, flags: list[str],
             choices: list[tuple[str, str]]) -> tuple[dict, list[str]]:
    """The baseline's probes run against the build, and probes found for the
    flags --help lists that the baseline lacks. Returns (entries, notes)."""
    probes, owners = [], []
    for name in BASES:
        probes.append(BASES[name])
        owners.append(("base", name))
    for key, entry in baseline.items():
        probes.append(entry["args"])
        owners.append(("baseline", key))
    known = {entry["flag"] for entry in baseline.values()} | COMMANDS
    # The options no flag was given for, per way to start a render.
    for base in BASES:
        if f"(defaults: {base})" not in baseline:
            probes.append(BASES[base])
            owners.append(("defaults", base))
    for flag, value in choices:
        if f"{flag} {value}" not in baseline:
            probes.append(BASES["scene"] + [flag, value])
            owners.append(("choice", (flag, value)))
    for flag in flags:
        if flag in known:
            continue
        for base in BASES:
            probes.append(BASES[base] + [flag])
            owners.append(("new", (flag, base, None)))
            for value in CANDIDATES:
                probes.append(BASES[base] + [flag, value])
                owners.append(("new", (flag, base, value)))
    results = run_probes(dump_exe, probes)
    bases = {o[1]: r for o, r in zip(owners, results) if o[0] == "base"}
    for name, result in bases.items():
        if not result["ok"]:
            raise RuntimeError(f"the probe base {name} does not parse: {result['error']}")
    entries, notes = {}, []
    for (what, key), result in zip(owners, results):
        if what == "baseline":
            entry = baseline[key]
            effects = result["options"] if entry["flag"] is None else _effects(bases[entry["base"]], result)
            entries[key] = dict(entry, ok=result["ok"], error=result["error"], effects=effects if result["ok"] else {})
        elif what == "defaults":
            entries[f"(defaults: {key})"] = {"flag": None, "base": key, "args": BASES[key], "ok": True, "error": "",
                                             "effects": result["options"]}
        elif what == "choice" and result["ok"]:
            # The default choice has no effect; that it is accepted counts.
            entries[" ".join(key)] = {"flag": key[0], "base": "scene", "args": BASES["scene"] + list(key), "ok": True,
                                      "error": "", "effects": _effects(bases["scene"], result)}
        elif what == "choice":
            notes.append(f"{key[0]} {key[1]}: --help lists it, the parser says: {result['error']}")
    found = {}
    for (what, key), result in zip(owners, results):
        if what != "new" or not result["ok"]:
            continue
        flag, base, value = key
        effects = _effects(bases[base], result)
        if flag in found or not effects:
            continue
        args = BASES[base] + [flag] + ([value] if value is not None else [])
        found[flag] = {"flag": flag, "base": base, "args": args, "ok": True, "error": "", "effects": effects}
    for flag in flags:
        if flag in known:
            continue
        if flag in found:
            entries[_cli_key(found[flag])] = found[flag]
        else:
            notes.append(f"{flag}: no probe value found that changes an option; add a probe to tests/contract/cli.json "
                         "by hand or a field to tests/contract/contract_dump.cpp's Describe()")
    return entries, notes


def _cli_key(entry: dict) -> str:
    return " ".join(entry["args"][len(BASES[entry["base"]]):])


# The RenderSettings attribute of a setting whose key is Hydra's own.
ATTRIBUTES = {"domeLightCameraVisibility": "prism:domeLightCameraVisibility"}


def live_settings(dump_exe: str, baseline: dict) -> dict:
    descriptors = dump_settings(dump_exe)
    entries = {d["key"]: {"type": d["type"], "default": d["default"]} for d in descriptors}
    # What each setting does to the CLI's options (a RenderSettings prim's value).
    probes, owners = [BASES["scene"]], [None]
    for key, entry in entries.items():
        value = (baseline.get(key) or {}).get("probe")
        candidates = [value] if value is not None else _setting_candidates(entry)
        for candidate in candidates:
            probes.append(["@setting", ATTRIBUTES.get(key, key), entry["type"], candidate] + BASES["scene"])
            owners.append((key, candidate))
    results = run_probes(dump_exe, probes)
    base = results[0]
    for (owner, result) in zip(owners[1:], results[1:]):
        key, candidate = owner
        entry = entries[key]
        if "probe" in entry:
            continue
        effects = _effects(base, result) if result["ok"] else None
        if (baseline.get(key) or {}).get("probe") is not None or effects:
            entry["probe"] = candidate
            entry["cli_effects"] = effects if effects is not None else {"error": result["error"]}
    for entry in entries.values():
        entry.setdefault("probe", None)
        entry.setdefault("cli_effects", {})
    return entries


def _setting_candidates(entry: dict) -> list[str]:
    t, d = entry["type"], entry["default"]
    if t == "bool":
        return ["false", "true"] if d else ["true", "false"]
    if t in ("int", "unsigned"):
        return [str(v) for v in (3, 16, 1, 0, 2, 4096) if v != d]
    if t in ("float", "double"):
        return [str(v) for v in (0.5, 3.0, 1.0, 0.0) if v != d]
    return [v for v in ("on", "off", "auto", "class", "low", "spatial", "unclamped", "bsdf", "bilinear",
                        "reference", "cpu", "balanced", "working", "scene", "none", "high", "power", "full",
                        "lin_rec709", "acescg", "light", "wall", "neutral", "z", "value") if v != d]


# ---------------------------------------------------------------------------
# Compatibility rules: compare(kind, baseline, live) -> (breaks, additions)


def compare(kind: str, baseline: dict, live: dict) -> tuple[list[str], list[str]]:
    breaks, additions = [], []
    rule = {"cli": _cli_rule, "settings": _settings_rule, "python": _python_rule, "cpp": _cpp_rule}[kind]
    for key, old in baseline.items():
        new = live.get(key)
        if new is None:
            breaks.append(f"{key}: removed")
            continue
        problems = rule(key, old, new)
        breaks.extend(f"{key}: {p}" for p in problems)
        if not problems and _differs(kind, old, new):
            additions.append(f"{key}: extended")
    for key in live:
        if key not in baseline:
            additions.append(f"{key}: new")
    return breaks, additions


def _differs(kind, old, new):
    if kind == "cli":
        return old.get("effects") != new.get("effects")
    if kind == "settings":
        return old.get("cli_effects") != new.get("cli_effects")
    if kind == "cpp":
        # A field's place moves with every field added before it.
        strip = lambda e: {k: v for k, v in e.items() if k not in ("header", "index")}  # noqa: E731
        return strip(old) != strip(new)
    return old != new


def _effects_rule(old: dict, new: dict, what: str) -> list[str]:
    problems = []
    for name, value in old.items():
        if name not in new:
            problems.append(f"{what} no longer sets {name} (was {json.dumps(value)})")
        elif new[name] != value:
            problems.append(f"{what} sets {name} to {json.dumps(new[name])}, was {json.dumps(value)}")
    return problems


def _cli_rule(key, old, new):
    if not new.get("ok", True):
        return [f"no longer accepted: {new.get('error')}"]
    return _effects_rule(old["effects"], new["effects"], "the flag")


def _settings_rule(key, old, new):
    problems = []
    if old["type"] != new["type"]:
        problems.append(f"type {new['type']}, was {old['type']}")
    if old["default"] != new["default"]:
        problems.append(f"default {json.dumps(new['default'])}, was {json.dumps(old['default'])}")
    problems += _effects_rule(old.get("cli_effects") or {}, new.get("cli_effects") or {}, "a RenderSettings value")
    return problems


def _python_params_compatible(old: dict, new: dict) -> str | None:
    """None when every call that `old` accepts `new` accepts the same way."""
    if old.get("returns") != new.get("returns"):
        return f"returns {new.get('returns')}, was {old.get('returns')}"
    positional = lambda ps: [p for p in ps if p["kind"] in ("positional_only", "positional_or_keyword")]  # noqa: E731
    by_name = {p["name"]: p for p in new["params"]}
    new_kinds = {p["kind"] for p in new["params"]}
    old_pos, new_pos = positional(old["params"]), positional(new["params"])
    for k, p in enumerate(old_pos):
        if k >= len(new_pos):
            if "var_positional" in new_kinds:
                continue
            return f"positional parameter {p['name']} removed"
        q = new_pos[k]
        if p["kind"] == "positional_or_keyword" and q["name"] != p["name"]:
            return f"parameter {k + 1} is {q['name']}, was {p['name']}"
        if p["kind"] == "positional_or_keyword" and q["kind"] == "positional_only":
            return f"parameter {p['name']} became positional-only"
        problem = _python_param(p, q)
        if problem:
            return problem
    for p in old["params"]:
        if p["kind"] == "keyword_only":
            q = by_name.get(p["name"])
            if q is None or q["kind"] not in ("keyword_only", "positional_or_keyword"):
                if "var_keyword" in new_kinds and q is None:
                    continue
                return f"keyword parameter {p['name']} removed"
            problem = _python_param(p, q)
            if problem:
                return problem
        elif p["kind"] in ("var_positional", "var_keyword") and p["kind"] not in new_kinds:
            return f"*{p['name']} removed" if p["kind"] == "var_positional" else f"**{p['name']} removed"
    old_names = {p["name"] for p in old["params"]}
    for q in new["params"]:
        if q["name"] not in old_names and q["default"] is None and q["kind"] not in ("var_positional", "var_keyword"):
            return f"new required parameter {q['name']}"
    return None


def _same_value(old, new) -> bool:
    """Equal values; an option struct's value may have gained fields."""
    if isinstance(old, dict) and isinstance(new, dict):
        return all(k in new and _same_value(v, new[k]) for k, v in old.items())
    if isinstance(old, list) and isinstance(new, list):
        return len(old) == len(new) and all(_same_value(a, b) for a, b in zip(old, new))
    return old == new


def _python_param(p, q):
    if p["annotation"] != q["annotation"]:
        return f"parameter {p['name']} is {q['annotation']}, was {p['annotation']}"
    if p["default"] is not None and (q["default"] is None or not _same_value(p["default"], q["default"])):
        what = "required" if q["default"] is None else f"defaults to {json.dumps(q['default']['value'])}"
        return f"parameter {p['name']} {what}, was {json.dumps(p['default']['value'])}"
    return None


def _overloads_rule(old_overloads, new_overloads, check) -> list[str]:
    if old_overloads is None:
        return []
    problems = []
    for overload in old_overloads:
        reasons = [check(overload, candidate) for candidate in (new_overloads or [])]
        if not any(r is None for r in reasons):
            problems.append(reasons[0] if len(reasons) == 1 else f"no overload accepts {_brief(overload)}")
    return problems


def _brief(overload):
    params = overload.get("params") or []
    return "(" + ", ".join(p.get("name") or p.get("type") or "?" for p in params) + ")"


def _python_rule(key, old, new):
    if old["kind"] != new["kind"]:
        return [f"is a {new['kind']}, was a {old['kind']}"]
    kind = old["kind"]
    if kind in ("function", "method", "staticmethod", "classmethod"):
        return _overloads_rule(old["overloads"], new["overloads"], _python_params_compatible)
    if kind == "class":
        missing = [b for b in old["bases"] if b not in new["bases"]]
        return [f"no longer derives from {', '.join(missing)}"] if missing else []
    if kind == "enum":
        problems = []
        for name, value in old["members"].items():
            if name not in new["members"]:
                problems.append(f"member {name} removed")
            elif new["members"][name] != value:
                problems.append(f"member {name} is {new['members'][name]}, was {value}")
        return problems
    if kind == "property":
        problems = []
        if old["type"] != new["type"]:
            problems.append(f"type {new['type']}, was {old['type']}")
        if not old["readonly"] and new["readonly"]:
            problems.append("became read-only")
        if "default" in old and not _same_value(old["default"], new.get("default")):
            problems.append(f"default {json.dumps(new.get('default'))}, was {json.dumps(old['default'])}")
        return problems
    if kind == "attribute":
        if "value" in old and old["value"] != new.get("value"):
            return [f"value {json.dumps(new.get('value'))}, was {json.dumps(old['value'])}"]
        if "type" in old and old["type"] != new.get("type"):
            return [f"type {new.get('type')}, was {old['type']}"]
    return []


def _cpp_signature_compatible(old: dict, new: dict) -> str | None:
    for flag in ("static", "constructor"):
        if bool(old.get(flag)) != bool(new.get(flag)):
            return f"{flag} changed"
    if not old.get("explicit") and new.get("explicit"):
        return "became explicit"
    if old["returns"] != new["returns"]:
        return f"returns {new['returns']}, was {old['returns']}"
    if sorted(q for q in old["qualifiers"] if q != "noexcept") != sorted(q for q in new["qualifiers"] if q != "noexcept"):
        return f"qualifiers {' '.join(new['qualifiers'])}, were {' '.join(old['qualifiers'])}"
    if old.get("template") != new.get("template"):
        return f"template {new.get('template')}, was {old.get('template')}"
    if len(new["params"]) < len(old["params"]):
        return "fewer parameters"
    for k, p in enumerate(old["params"]):
        q = new["params"][k]
        if p["type"] != q["type"]:
            return f"parameter {k + 1} ({p['name'] or p['type']}) is {q['type']}, was {p['type']}"
        if p["default"] is not None and q["default"] != p["default"]:
            return f"parameter {p['name'] or k + 1} defaults to {q['default']}, was {p['default']}"
    for q in new["params"][len(old["params"]):]:
        if q["default"] is None:
            return f"new parameter {q['name'] or q['type']} without a default"
    return None


def _cpp_rule(key, old, new):
    if old["kind"] != new["kind"]:
        return [f"is a {new['kind']}, was a {old['kind']}"]
    kind = old["kind"]
    if kind == "function":
        return _overloads_rule(old["overloads"], new["overloads"], _cpp_signature_compatible)
    if kind == "field":
        problems = []
        if old["type"] != new["type"]:
            problems.append(f"type {new['type']}, was {old['type']}")
        if old["default"] != new["default"]:
            problems.append(f"default {new['default']}, was {old['default']}")
        return problems
    if kind == "variable":
        problems = []
        if old["type"] != new["type"]:
            problems.append(f"type {new['type']}, was {old['type']}")
        if old["value"] != new["value"]:
            problems.append(f"value {new['value']}, was {old['value']}")
        if old["constexpr"] and not new["constexpr"]:
            problems.append("no longer constexpr")
        return problems
    if kind == "enum":
        problems = []
        if old["scoped"] != new["scoped"] or old["underlying"] != new["underlying"]:
            problems.append("scoped or underlying type changed")
        values = dict(new["enumerators"])
        for name, value in old["enumerators"]:
            if name not in values:
                problems.append(f"enumerator {name} removed")
            elif values[name] != value:
                problems.append(f"enumerator {name} is {values[name]}, was {value}")
        return problems
    if kind in ("struct", "class", "union"):
        problems = []
        missing = [b for b in old["bases"] if b not in new["bases"]]
        if missing:
            problems.append(f"no longer derives from {', '.join(missing)}")
        if old.get("aggregate") and not new.get("aggregate"):
            problems.append("no longer an aggregate (designated initializers stop compiling)")
        if not old.get("final") and new.get("final"):
            problems.append("became final")
        if old.get("template") != new.get("template"):
            problems.append("template parameters changed")
        return problems
    if kind in ("alias", "using"):
        return [f"names {new['target']}, was {old['target']}"] if old["target"] != new["target"] else []
    return []


def cpp_field_order(baseline: dict, live: dict) -> list[str]:
    """Designated initializers need the fields in declaration order: the
    baseline's fields of a struct keep their relative order."""
    problems = []
    by_type: dict[str, list[str]] = {}
    for key, entry in baseline.items():
        if entry["kind"] == "field":
            by_type.setdefault(key.rsplit("::", 1)[0], []).append(key)
    for owner, keys in by_type.items():
        old_order = sorted(keys, key=lambda k: baseline[k]["index"])
        present = [k for k in old_order if k in live and live[k]["kind"] == "field"]
        new_order = sorted(present, key=lambda k: live[k]["index"])
        if present != new_order:
            problems.append(f"{owner}: fields reordered ({', '.join(k.rsplit('::', 1)[1] for k in new_order)})")
    return problems


def merge(baseline: dict, live: dict, breaks_allowed) -> dict:
    """The new baseline: the live entries that are new or compatible
    extensions, the baseline's otherwise; removed or broken ones only where
    breaks_allowed(key)."""
    merged = {}
    for key, old in baseline.items():
        if key in live:
            merged[key] = live[key]
        elif not breaks_allowed(key):
            merged[key] = old
    for key, new in live.items():
        merged.setdefault(key, new)
    return merged
