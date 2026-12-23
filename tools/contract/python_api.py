"""The public API of the prismrt package as data (run with the build's
Python): module members, classes, enum members, functions and methods with
their parameters (names, kinds, annotations, defaults) and return types,
properties with their types and the values of a default-constructed object.

    python python_api.py --package <build>/python [--pxr <usd>/lib/python]

Prints JSON. Native functions are read from nanobind's signatures
(__nb_signature__), Python ones with inspect.
"""

from __future__ import annotations

import argparse
import ast
import enum
import importlib
import inspect
import json
import os
import re
import sys
import types

ROOT = "prismrt"
SUBMODULES = ["backdrop", "errors", "gltf", "io", "obj", "scene_dict", "self_test", "transforms", "usd"]
# Dunder methods that are part of an object's interface.
DUNDERS = {"__init__", "__call__", "__getitem__", "__setitem__", "__len__", "__iter__", "__contains__",
           "__enter__", "__exit__", "__array__"}


def _encode(value, depth=0):
    """A JSON value that is the same in every process (no addresses)."""
    if value is None or isinstance(value, (bool, int, str)):
        return value
    if isinstance(value, float):
        return value if value == value and abs(value) != float("inf") else repr(value)
    if isinstance(value, enum.Enum):
        return f"{type(value).__name__}.{value.name}"
    if isinstance(value, (list, tuple)):
        return [_encode(v, depth + 1) for v in value]
    if isinstance(value, dict):
        return {str(k): _encode(v, depth + 1) for k, v in sorted(value.items(), key=lambda kv: str(kv[0]))}
    if isinstance(value, os.PathLike):
        return os.fspath(value).replace(os.sep, "/")
    if hasattr(value, "tolist") and not isinstance(value, type):  # a NumPy array or scalar
        return _encode(value.tolist(), depth + 1)
    module = getattr(type(value), "__module__", "") or ""
    if module.startswith(ROOT) and depth < 6:
        fields = _properties(type(value))
        if fields:
            out = {}
            for name in fields:
                try:
                    out[name] = _encode(getattr(value, name), depth + 1)
                except Exception as error:  # noqa: BLE001 - recorded as such
                    out[name] = f"<error {type(error).__name__}>"
            return {"__type__": type(value).__name__, **out}
        return f"<{type(value).__name__}>"
    if isinstance(value, (types.FunctionType, types.BuiltinFunctionType)) or callable(value):
        return f"<callable {getattr(value, '__name__', type(value).__name__)}>"
    return f"<{type(value).__name__}>"


def _properties(cls) -> list[str]:
    names = []
    for name in dir(cls):
        if name.startswith("_"):
            continue
        if isinstance(inspect.getattr_static(cls, name), property):
            names.append(name)
    return names


def _annotation(node) -> str | None:
    return None if node is None else ast.unparse(node)


def _nb_overloads(func) -> list[dict]:
    overloads = []
    for text, _doc, defaults in func.__nb_signature__:
        # "def name(a: int = \0) -> T": the defaults are placeholders \N.
        text = re.sub(r"^def\s+[^(]*\(", "def f(", text)
        text = re.sub(r"\\(\d+)", lambda m: f"__default_{m.group(1)}__", text)
        # ndarray[order='C', ...] is not Python syntax: kept as text.
        text = re.sub(r"\b[\w.]+\[[^\[\]]*=[^\[\]]*\]", lambda m: repr(m.group(0)), text)
        tree = ast.parse(text + ": pass").body[0]
        args = tree.args

        def default_of(node):
            if node is None:
                return None
            source = ast.unparse(node)
            m = re.fullmatch(r"__default_(\d+)__", source)
            if m and defaults is not None:
                return {"value": _encode(defaults[int(m.group(1))])}
            return {"value": source}

        params = []
        positional = args.posonlyargs + args.args
        pos_defaults = [None] * (len(positional) - len(args.defaults)) + list(args.defaults)
        for k, (a, d) in enumerate(zip(positional, pos_defaults)):
            params.append({"name": a.arg, "kind": "positional_only" if k < len(args.posonlyargs) else "positional_or_keyword",
                           "annotation": _annotation(a.annotation), "default": default_of(d)})
        if args.vararg:
            params.append({"name": args.vararg.arg, "kind": "var_positional",
                           "annotation": _annotation(args.vararg.annotation), "default": None})
        for a, d in zip(args.kwonlyargs, args.kw_defaults):
            params.append({"name": a.arg, "kind": "keyword_only", "annotation": _annotation(a.annotation),
                           "default": default_of(d)})
        if args.kwarg:
            params.append({"name": args.kwarg.arg, "kind": "var_keyword",
                           "annotation": _annotation(args.kwarg.annotation), "default": None})
        if params and params[0]["name"] == "self":
            params = params[1:]
        overloads.append({"params": params, "returns": _annotation(tree.returns)})
    return overloads


_KINDS = {
    inspect.Parameter.POSITIONAL_ONLY: "positional_only",
    inspect.Parameter.POSITIONAL_OR_KEYWORD: "positional_or_keyword",
    inspect.Parameter.VAR_POSITIONAL: "var_positional",
    inspect.Parameter.KEYWORD_ONLY: "keyword_only",
    inspect.Parameter.VAR_KEYWORD: "var_keyword",
}


def _text(annotation) -> str | None:
    if annotation is inspect.Parameter.empty or annotation is inspect.Signature.empty:
        return None
    return annotation if isinstance(annotation, str) else inspect.formatannotation(annotation)


def _py_overloads(func, bound: bool) -> list[dict]:
    signature = inspect.signature(func)
    params = []
    for k, p in enumerate(signature.parameters.values()):
        if bound and k == 0 and p.name in ("self", "cls"):
            continue
        params.append({"name": p.name, "kind": _KINDS[p.kind], "annotation": _text(p.annotation),
                       "default": None if p.default is inspect.Parameter.empty else {"value": _encode(p.default)}})
    return [{"params": params, "returns": _text(signature.return_annotation)}]


def _callable(func, bound: bool) -> list[dict]:
    if hasattr(func, "__nb_signature__"):
        return _nb_overloads(func)
    return _py_overloads(func, bound)


def _describe_class(entities: dict, key: str, cls):
    entry = {"kind": "class", "bases": [b.__name__ for b in cls.__mro__[1:] if b is not object]}
    if isinstance(cls, enum.EnumMeta):
        entry["kind"] = "enum"
        entry["members"] = {name: _encode(member.value) for name, member in cls.__members__.items()}
        entities[key] = entry
        return
    entities[key] = entry
    # The option structs (native classes constructed from keywords) are
    # built with their defaults; other classes (a Renderer) are not created.
    default = None
    init = inspect.getattr_static(cls, "__init__", None)
    signatures = getattr(init, "__nb_signature__", None) or ()
    if any(re.fullmatch(r"def __init__\(self(, \*\*kwargs)?\) -> None", s[0]) for s in signatures):
        try:
            default = cls()
        except Exception:  # noqa: BLE001 - no default constructor
            default = None
    for name in sorted(dir(cls)):
        if name.startswith("_") and name not in DUNDERS:
            continue
        static = inspect.getattr_static(cls, name)
        member_key = f"{key}.{name}"
        # Members of Python's own classes (object, Exception) are not ours.
        definer = next((b for b in cls.__mro__ if name in b.__dict__), cls)
        if not definer.__module__.startswith(ROOT):
            continue
        if isinstance(static, property):
            fget = static.fget
            prop_type = None
            if fget is not None:
                prop_type = (_callable(fget, True)[0]["returns"] if hasattr(fget, "__nb_signature__")
                             else _text(inspect.signature(fget).return_annotation))
            prop = {"kind": "property", "type": prop_type, "readonly": static.fset is None}
            if default is not None:
                try:
                    prop["default"] = _encode(getattr(default, name))
                except Exception as error:  # noqa: BLE001
                    prop["default"] = f"<error {type(error).__name__}>"
            entities[member_key] = prop
            continue
        if isinstance(static, (staticmethod, classmethod)):
            func = static.__func__
            entities[member_key] = {"kind": "staticmethod" if isinstance(static, staticmethod) else "classmethod",
                                    "overloads": _callable(func, isinstance(static, classmethod))}
            continue
        value = getattr(cls, name)
        if type(static).__name__ == "nb_func":  # a static method of a native class
            entities[member_key] = {"kind": "staticmethod", "overloads": _callable(value, False)}
        elif callable(value):
            try:
                entities[member_key] = {"kind": "method", "overloads": _callable(value, True)}
            except (TypeError, ValueError):
                entities[member_key] = {"kind": "method", "overloads": None}
        else:
            entities[member_key] = {"kind": "attribute", "value": _encode(value)}


def _public_names(module) -> list[str]:
    names = getattr(module, "__all__", None)
    if names is not None:
        return list(names)
    out = []
    for name, value in vars(module).items():
        if name.startswith("_"):
            continue
        if isinstance(value, types.ModuleType):
            continue
        owner = getattr(value, "__module__", None)
        if (inspect.isclass(value) or inspect.isroutine(value)) and not (owner or "").startswith(ROOT):
            continue  # an import (typing, numpy, ...)
        if type(value).__module__ == "__future__":
            continue
        out.append(name)
    return out


def describe(package: str | None, pxr: str | None) -> dict:
    if package:
        sys.path.insert(0, package)
    if pxr:
        sys.path.append(pxr)
    root = importlib.import_module(ROOT)
    entities: dict = {}
    modules = [(ROOT, root)]
    for sub in SUBMODULES:
        modules.append((f"{ROOT}.{sub}", importlib.import_module(f"{ROOT}.{sub}")))
    for module_name, module in modules:
        entities[module_name] = {"kind": "module"}
        names = _public_names(module)
        if module is root:
            names += ["__version__"]
        for name in sorted(set(names)):
            key = f"{module_name}.{name}"
            value = getattr(module, name)
            if inspect.isclass(value):
                _describe_class(entities, key, value)
            elif inspect.isroutine(value) or hasattr(value, "__nb_signature__"):
                entities[key] = {"kind": "function", "overloads": _callable(value, False)}
            elif name == "__version__":
                entities[key] = {"kind": "attribute", "type": type(value).__name__}
            else:
                entities[key] = {"kind": "attribute", "value": _encode(value)}
    return dict(sorted(entities.items()))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--package", help="the directory that holds the prismrt package")
    parser.add_argument("--pxr", help="USD's Python bindings")
    args = parser.parse_args()
    json.dump(describe(args.package, args.pxr), sys.stdout, indent=1, sort_keys=True)
    sys.stdout.write("\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
