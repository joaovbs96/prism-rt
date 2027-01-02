#!/usr/bin/env python3
"""Packs the sample scenes and materials into zips: one for each, and one with all of them.

    package_samples.py --version <version> --out <dir>

- prismrt-sample-<name>-<version>.zip is the folder of one scene or material. <name> is its name in lower case with
  hyphens: InOneWeekend is in-one-weekend. A new one needs no change here.
- prismrt-samples-<version>.zip has the folders scenes and materials with all of them, and a README.md that lists them.

Each zip has one top-level folder, named like the zip. The samples are those of the samples repository,
which tools/fetch_samples.py fetches into external/samples: scenes/<Name>/<Name>.usda and materials/<name>/<name>.mtlx
with every file that they need, README.md and LICENSE.md. The files come from the commit that is checked out (HEAD), never from the working folder,
so a leftover or an edit that is not committed is not packed. The same commit gives the same zips with the same zlib.

Fails when the samples are not fetched, when one has no README.md or LICENSE.md, names a file outside its folder or
one that is not there, when a scene names no camera in its render settings, when a file is neither used by its sample
nor named in its README.md, when a file of the project holds a path of somebody's computer, or when a zip is larger than
MAX_SIZE. A binary layer (.usdc) is packed but not read: tools/package_viewer.py lets OpenUSD look for the files that
these name.
"""
from __future__ import annotations

import argparse
import io
import posixpath
import re
import subprocess
import sys
import tarfile
import xml.etree.ElementTree as ElementTree
import zipfile
from pathlib import Path
from typing import NamedTuple

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import fetch_samples  # noqa: E402

PAGE = "https://joaovbs96.github.io/prism-rt/samples/"
MAX_SIZE = 60 * 1000 * 1000
ZIP_TIME = (1980, 1, 1, 0, 0, 0)
TEXTS = ("README.md", "LICENSE.md")  # of every sample
MACHINE_PATH = re.compile(rb"/(?:Users|home)/|[a-z]:\\Users\\|file://", re.I)

# The parts of a .usda file: comments and strings (skipped), asset paths, prims and brackets.
USDA = re.compile(r'''(?P<skip>\#[^\n]*|"""(?:\\.|.)*?"""|\'\'\'(?:\\.|.)*?\'\'\')
                      |@@@(?P<long>.*?)@@@|@(?P<asset>[^@\n]*)@
                      |\b(?:def|over|class)\s+(?:(?P<type>\w+)\s+)?"(?P<prim>[^"\n]+)"
                      |(?P<string>"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*')
                      |(?P<bracket>[(){}])''', re.S | re.X)


class PackError(Exception):
    pass


class Layer(NamedTuple):
    assets: list[str]     # the asset paths it names
    cameras: list[str]    # the paths of its cameras
    sublayers: list[str]


class Sample(NamedTuple):
    path: str         # scenes/InOneWeekend, its folder
    title: str        # what it shows
    camera: str = ""  # of a scene: the one of its render settings

    @property
    def name(self) -> str:
        return posixpath.basename(self.path)


def read_usda(text: str) -> Layer:
    assets, cameras, prims = [], [], []
    prim, depth = None, 0
    for part in USDA.finditer(text):
        path = part["long"] or part["asset"]
        if path:
            assets.append(path)
        elif part["prim"] and not depth:
            prim = part["prim"]
            if part["type"] == "Camera":
                cameras.append("/" + "/".join([*filter(None, prims), prim]))
        elif part["bracket"]:
            depth += {"(": 1, ")": -1}.get(part["bracket"], 0)
            if part["bracket"] == "{" and not depth:
                prims.append(prim)  # None for a variant or a dictionary
                prim = None
            elif part["bracket"] == "}" and not depth:
                prims.pop()
    block = re.search(r"\bsubLayers\s*=\s*\[(.*?)\]", text, re.S)
    return Layer(assets, cameras, re.findall(r"@([^@\n]+)@", block[1]) if block else [])


def read_mtlx(data: bytes) -> list[str]:
    """The files that a MaterialX document names."""
    found = []

    def walk(element: ElementTree.Element, prefix: str) -> None:
        prefix = element.get("fileprefix", prefix)
        if element.get("type") == "filename" and element.get("value"):
            found.append(prefix + element.get("value"))
        if element.tag.endswith("}include") and element.get("href"):
            found.append(element.get("href"))
        for child in element:
            walk(child, prefix)

    walk(ElementTree.fromstring(data), "")
    return found


def named_files(path: str, data: bytes) -> list[str]:
    if path.endswith(".usda"):
        return read_usda(data.decode("utf-8")).assets
    return read_mtlx(data) if path.endswith(".mtlx") else []


def resolve(path: str, named: str, files) -> list[str]:
    """The files that a name in the file `path` stands for."""
    if re.match(r"[A-Za-z][A-Za-z0-9+.-]*:|[/\\]", named):
        raise PackError(f"{path}: {named} is no relative path")
    target = posixpath.normpath(posixpath.join(posixpath.dirname(path), named.partition("[")[0]))
    if "<UDIM>" in target:
        pattern = re.compile(re.escape(target).replace("<UDIM>", r"\d{4}"))
        found = [file for file in files if pattern.fullmatch(file)]
    else:
        found = [target] if target in files else []
    if not found:
        raise PackError(f"{path} names {named}, which is not there")
    return found


def committed_files(repository: Path) -> dict[str, bytes]:
    """The files of the samples and README.md in HEAD, as they are in the repository."""
    result = subprocess.run(["git", "-c", "core.autocrlf=false", "-c", "core.eol=lf", "archive", "--format=tar", "HEAD",
                             "README.md", *fetch_samples.KINDS], cwd=repository, capture_output=True)
    if result.returncode:
        raise PackError(f"git archive: {result.stderr.decode(errors='replace').strip()}")
    with tarfile.open(fileobj=io.BytesIO(result.stdout)) as archive:
        return {member.name: archive.extractfile(member).read() for member in archive if member.isfile()}


def zip_name(sample: str) -> str:
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])|[^A-Za-z0-9]+", "-", sample).strip("-").lower()


def others(files) -> tuple[str, ...]:
    """The folders with the work of others, which come with credits of their own and stay as their authors made them."""
    return tuple(file.removesuffix("ATTRIBUTION.md") for file in files if file.endswith("/ATTRIBUTION.md"))


def read_sample(path: str, files: dict[str, bytes]) -> Sample:
    """Checks the files of the folder of a scene or a material, by their paths in it."""
    kind, name = path.split("/")
    main = name + (".usda" if kind == "scenes" else ".mtlx")
    missing = [file for file in (main, *TEXTS) if file not in files]
    if missing:
        raise PackError(f"{name} has no {', '.join(missing)}")
    used, wanted = set(), [main]
    while wanted:
        file = wanted.pop()
        if file not in used:
            used.add(file)
            for named in named_files(file, files[file]):
                wanted += resolve(file, named, files)
    readme = files["README.md"].decode("utf-8")
    unused = sorted(file for file in files if file not in used and file not in TEXTS and file not in readme
                    and not file.startswith(others(files)))
    if unused:
        raise PackError(f"{name} does not use these files, and its README.md does not name them: {', '.join(unused)}")

    title = re.match(r"# .+\n\n(.+)\n", readme)
    if not title:
        raise PackError(f"{name}: its README.md does not start with a title and what it shows")
    if kind == "materials":
        return Sample(path, title[1])

    cameras, layers = [], [main]
    for layer in layers:
        if layer.endswith(".usda"):
            read = read_usda(files[layer].decode("utf-8"))
            cameras += read.cameras
            layers += [file for named in read.sublayers for file in resolve(layer, named, files) if file not in layers]
    render = re.search(r"\brel camera = <([^>]+)>", files[main].decode("utf-8"))
    if not render or render[1] not in cameras:
        raise PackError(f"{name}: its render settings name none of its cameras ({', '.join(cameras) or 'it has none'})")
    return Sample(path, title[1], render[1])


def readme_of_all(samples: list[Sample], version: str) -> str:
    scenes = "".join(f"| [{sample.name}]({sample.path}/README.md) | {sample.title} | `{sample.camera}` |\n"
                     for sample in samples if sample.camera)
    materials = "".join(f"| [{sample.name}]({sample.path}/README.md) | {sample.title} |\n"
                        for sample in samples if not sample.camera)
    return f"""# PrismRT sample scenes

For PrismRT {version}. More about the samples: <{PAGE}>

| Scene | Shows | Main camera |
| --- | --- | --- |
{scenes}
| Material | Shows |
| --- | --- |
{materials}
The `README.md` in each folder has the command that renders the scene or the material, and `LICENSE.md` its credits and
licence. Keep the files of a folder together: a sample finds them relative to its own place.
"""


def check(archive: Path) -> None:
    """The finished zip: one folder, every file that a sample names in it, no path of a computer, not too large."""
    if archive.stat().st_size > MAX_SIZE:
        raise PackError(f"{archive.name} has {archive.stat().st_size} bytes, more than {MAX_SIZE}")
    with zipfile.ZipFile(archive) as opened:
        contents = {name: opened.read(name) for name in opened.namelist()}
    for name, data in contents.items():
        if not name.startswith(archive.stem + "/"):
            raise PackError(f"{archive.name}: {name} is not in the folder {archive.stem}")
        found = not name.startswith(others(contents)) and MACHINE_PATH.search(data)
        if found:
            raise PackError(f"{archive.name}: {name} has a path of a computer ({found[0].decode()}...)")
        for named in named_files(name, data):
            resolve(name, named, contents)


def write(archive: Path, contents: dict[str, bytes]) -> Path:
    with zipfile.ZipFile(archive, "w") as opened:
        for name in sorted(contents):
            info = zipfile.ZipInfo(f"{archive.stem}/{name}", ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 3  # Unix, on every system
            info.external_attr = 0o100644 << 16
            opened.writestr(info, contents[name], compresslevel=9)
    check(archive)
    return archive


def pack(version: str, out: Path, samples: Path = fetch_samples.SAMPLES.dest) -> dict[str, Path]:
    """Writes the zips of the samples in the checkout `samples`. Returns them by the sample's name in the zip, and
    the one with every sample as "all"."""
    files = committed_files(samples)
    listed = files.pop("README.md").decode("utf-8")
    folders: dict[str, dict[str, bytes]] = {}
    for path, data in files.items():
        kind, name, *rest = path.split("/", 2)
        if not rest:
            raise PackError(f"{path} is in no sample's folder")
        folders.setdefault(f"{kind}/{name}", {})[rest[0]] = data
    # In the order of the repository's README.md, which has to list each.
    absent = [folder for folder in folders if f"]({folder})" not in listed]
    if absent:
        raise PackError(f"the README.md of the samples does not list {', '.join(sorted(absent))}")
    found = [read_sample(folder, folders[folder])
             for folder in sorted(folders, key=lambda folder: listed.index(f"]({folder})"))]
    if len({zip_name(sample.name) for sample in found}) != len(found):
        raise PackError("two samples have the same name")
    out.mkdir(parents=True, exist_ok=True)
    zips = {zip_name(sample.name): write(out / f"prismrt-sample-{zip_name(sample.name)}-{version}.zip", folders[sample.path])
            for sample in found}
    files["README.md"] = readme_of_all(found, version).encode("utf-8")
    return zips | {"all": write(out / f"prismrt-samples-{version}.zip", files)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--version", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        fetch_samples.ensure(check_only=True)
        zips = pack(args.version, args.out)
    except (PackError, fetch_samples.FetchError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    for archive in zips.values():
        print(f"{archive.stat().st_size:>12}  {archive.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
