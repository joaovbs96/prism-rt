#!/usr/bin/env python3
"""Packs the sample scenes into zips: one for each scene, and one with all of them.

    package_samples.py --version <version> --out <dir>

- prismrt-sample-<name>-<version>.zip has one scene. <name> is the scene's file name in lower case with
  hyphens: InOneWeekend.usda is in-one-weekend. A new scene needs no change here.
- prismrt-samples-<version>.zip has every scene.

The scenes are those of assets/scenes and the larger ones, which tools/fetch_samples.py fetches into
external/samples. In the zips the larger ones are in assets/scenes too, as in the packages.

Each zip has one top-level folder, named like the zip, with:
- the scene and the files of the folder beside it that has its name (YarnSpiral.usda, YarnSpiral/);
- every file outside of these that the scene names, directly or through another file. They keep their places
  relative to the scene, so the scene file is not changed. The folders that all files share are left out:
  most scenes lie at the top, and one that reads files outside assets/scenes is in assets/scenes;
- README.txt: what the scene shows, its cameras and the commands that render it;
- ATTRIBUTION.md, with the entries of assets/ATTRIBUTION.md, or of the ATTRIBUTION.md of the repository that a
  larger scene comes from, for these files, and the texts of their licences.

The files come from the commits that are checked out (HEAD), never from the working folder, so a leftover or an
edit that is not committed is not packed. The same commits give the same zips with the same zlib.

Fails when the larger scenes are not fetched, when a scene names a file that the repository does not have, when a file in assets/scenes belongs to no
scene, when a file of the project holds a path of somebody's computer, or when a zip is larger than MAX_SIZE. A binary layer
(.usdc) is packed but not read: tools/package_viewer.py lets OpenUSD look for the files that these name.
"""
from __future__ import annotations

import argparse
import fnmatch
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

SCENES = "assets/scenes"
PAGE = "https://joaovbs96.github.io/prism-rt/samples/"
SOURCE = "https://github.com/joaovbs96/prism-rt/blob/main/"
# The credits of the larger scenes among the files, and what they say about all files of their repository.
LARGER_CREDITS = "larger/ATTRIBUTION.md"
ALL_FILES = "All files in this repository are "
MAX_SIZE = 60 * 1000 * 1000
ZIP_TIME = (1980, 1, 1, 0, 0, 0)
# What the scenes without a doc of their own show.
DESCRIPTIONS = {
    "CornellBox": "The Cornell box: two grey blocks between a green and a red wall.",
    "InOneWeekend": "A field of small spheres with glass, metal and matte ones.",
    "QuadTest": "Five green quads under a sky.",
}
# The licence texts by the name that assets/ATTRIBUTION.md uses.
LICENCES = {"Apache License 2.0": ("LICENSE", "LICENSE-Apache-2.0.txt"),
            "CC BY 4.0": ("resources/shaderball/LICENCE", "LICENSE-CC-BY-4.0.txt")}
# Goes with every file of its folder and of the folders in it.
CREDITS = ("ATTRIBUTION.md", "LICENCE", "LICENSE")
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


class Scene(NamedTuple):
    name: str           # in-one-weekend
    path: str           # assets/scenes/InOneWeekend.usda
    title: str          # what it shows
    cameras: list[str]  # the one of its render settings first
    files: list[str]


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


def committed_files(root: Path, *paths: str) -> dict[str, bytes]:
    """The files of HEAD at the paths, as they are in the repository."""
    result = subprocess.run(["git", "-c", "core.autocrlf=false", "-c", "core.eol=lf", "archive", "--format=tar", "HEAD",
                             *paths], cwd=root, capture_output=True)
    if result.returncode:
        raise PackError(f"git archive: {result.stderr.decode(errors='replace').strip()}")
    with tarfile.open(fileobj=io.BytesIO(result.stdout)) as archive:
        return {member.name: archive.extractfile(member).read() for member in archive if member.isfile()}


def all_files(root: Path, larger: Path | None) -> dict[str, bytes]:
    """The files that the zips can use, those of the larger scenes at the places that the packages have them."""
    files = committed_files(root, "assets", "resources", "LICENSE", "NOTICE")
    if larger:
        for path, data in committed_files(larger, "scenes", "ATTRIBUTION.md").items():
            path = LARGER_CREDITS if path == "ATTRIBUTION.md" else f"assets/{path}"
            if path in files:
                raise PackError(f"{path} is in both repositories")
            files[path] = data
    return files


def scene_name(path: str) -> str:
    stem = posixpath.basename(path).rpartition(".")[0]
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])|[^A-Za-z0-9]+", "-", stem).strip("-").lower()


def read_scene(path: str, files: dict[str, bytes]) -> Scene:
    text = files[path].decode("utf-8")
    stem = path.rpartition(".")[0]
    wanted = [path] + [file for file in files if file.startswith(stem + "/")]
    packed = set()
    while wanted:
        file = wanted.pop()
        if file not in packed:
            packed.add(file)
            for named in named_files(file, files[file]):
                wanted += resolve(file, named, files)
    for file in list(packed):
        folder = posixpath.dirname(file)
        while folder:
            packed.update(credit for name in CREDITS if (credit := f"{folder}/{name}") in files and folder != "assets")
            folder = posixpath.dirname(folder)

    cameras, layers = [], [path]
    for layer in layers:
        if layer.endswith(".usda"):
            read = read_usda(files[layer].decode("utf-8"))
            cameras += [camera for camera in read.cameras if camera not in cameras]
            layers += [file for named in read.sublayers for file in resolve(layer, named, files) if file not in layers]
    render = re.search(r"\brel camera = <([^>]+)>", text)
    if not render or render[1] not in cameras:
        raise PackError(f"{path}: its render settings name none of its cameras ({', '.join(cameras) or 'it has none'})")
    cameras.sort(key=lambda camera: camera != render[1])
    header = text.partition("\ndef ")[0]
    doc = re.search(r'^\s*doc = "((?:\\.|[^"\\])*)"', header, re.M)
    name = posixpath.basename(stem)
    title = doc[1].replace('\\"', '"') if doc else DESCRIPTIONS.get(name, f"The sample scene {name} of PrismRT.")
    return Scene(scene_name(path), path, title, cameras, sorted(packed))


def read_scenes(files: dict[str, bytes]) -> list[Scene]:
    scenes = [read_scene(path, files) for path in sorted(files) if re.fullmatch(SCENES + r"/[^/]+\.usda", path)]
    if not scenes:
        raise PackError(f"{SCENES} has no scenes")
    if len({scene.name for scene in scenes}) != len(scenes):
        raise PackError("two scenes have the same name")
    unused = {file for file in files if file.startswith(SCENES + "/")} - {file for scene in scenes for file in scene.files}
    if unused:
        raise PackError(f"no scene has these files: {', '.join(sorted(unused))}")
    return scenes


def attribution(packed: dict[str, str], files: dict[str, bytes]) -> str:
    """The entries of the credits for the packed files (their paths in the repository and in the zip)."""
    def link(match: re.Match) -> str:
        if re.match(r"[a-z]+:|#", match[2]):
            return match[0]
        target = posixpath.normpath(posixpath.join("assets", match[2]))
        return f"[{packed.get(target, match[1])}]({packed.get(target, SOURCE + target)})"

    base = len(next(iter(packed))) - len(next(iter(packed.values())))  # of the folders that are left out
    entries, rest = [], {file for file in packed if posixpath.basename(file) not in CREDITS}
    rows = re.findall(r"^\| (.+) \|$", files["assets/ATTRIBUTION.md"].decode("utf-8"), re.M)
    if LARGER_CREDITS in files:
        text = files[LARGER_CREDITS].decode("utf-8")
        licence = re.search(rf"^{ALL_FILES}(.+)$", text, re.M)
        if not licence:
            raise PackError(f"the credits of the larger scenes do not say what {ALL_FILES.strip()}")
        rows += [row.replace(" | ", f" | These files are {licence[1]} | ", 1)
                 for row in re.findall(r"^\| (`scenes/.+) \|$", text, re.M)]
    for row in rows:
        item, *cells = row.split(" | ")
        names = []
        for token in re.findall(r"`([^`]+)`", item):
            for path in (f"assets/{token}".rstrip("/"), token.rstrip("/")):
                inside = [file for file in packed if file.startswith(path + "/")]
                matched = inside or fnmatch.filter(packed, path)
                rest -= set(matched)
                names += [path[base:] + "/"] if inside else [packed[file] for file in matched]
        if names:
            text = " ".join(cell if cell.endswith(".") else cell + "." for cell in cells)
            # An entry for several scenes can have a sentence about one that this zip does not have.
            text = " ".join(sentence for sentence in re.split(r"(?<=\.) (?=[A-Z])", text)
                            if not any(f"{SCENES}/{token}" in files and f"{SCENES}/{token}" not in packed
                                       for token in re.findall(r"`([^`]+)`", sentence)))
            entries.append((names, re.sub(r"\[([^\]]+)\]\(([^)\s]+)\)", link, text)))
    if rest:
        owner = re.search(r"^Copyright .+$", files["NOTICE"].decode("utf-8"), re.M)
        entries.append(([packed[file] for file in sorted(rest)], f"PrismRT's own. Apache License 2.0. {owner[0]}."))
    return "# Attribution\n\n" + "".join(f"- {', '.join(f'`{name}`' for name in dict.fromkeys(names))}: {text}\n"
                                         for names, text in entries)


def readme(scenes: list[Scene], packed: dict[str, str], version: str, top: str) -> str:
    scene = scenes[0]
    path, camera, output = packed[scene.path], scene.cameras[0], f"{scene.name}.png"
    windows, options = path.replace("/", "\\"), f"--camera {camera} --output {output}"
    what = scene.title if len(scenes) == 1 else "All sample scenes of PrismRT."
    lines = [top, "=" * len(top), "", what, "", f"For PrismRT {version}. More about the sample scenes: {PAGE}", ""]
    for each in scenes:
        if len(scenes) > 1:
            lines += [packed[each.path], f"  {each.title}"]
        lines += [("  " if len(scenes) > 1 else "") + ("Camera: " if len(each.cameras) == 1 else "Cameras: ")
                  + ", ".join(each.cameras), ""]
    lines += [
        "Render it" if len(scenes) == 1 else f"Render a scene, here {posixpath.basename(path)}", "",
        "With the prismrt command (pip install prismrt), in this folder:", "",
        f"  prismrt --scene {path} {options}", "",
        "With a PrismRT package, in the folder of the package. Replace <samples> with the path of this folder.", "",
        "Windows:", f'  .\\prism_render.bat --scene "<samples>\\{windows}" {options}', "",
        "Linux:", f'  ./prism_render.sh --scene "<samples>/{path}" {options}', "",
        "macOS:", f'  ./prism_render.sh --scene "<samples>/{path}" {options}', "",
        "Keep the files where they are: a scene finds its other files relative to its own place.", "",
        "The credits and licences are in ATTRIBUTION.md.", ""]
    return "\n".join(lines)


def check(archive: Path) -> None:
    """The finished zip: one folder, every file that a scene names in it, no path of a computer, not too large."""
    if archive.stat().st_size > MAX_SIZE:
        raise PackError(f"{archive.name} has {archive.stat().st_size} bytes, more than {MAX_SIZE}")
    with zipfile.ZipFile(archive) as opened:
        contents = {name: opened.read(name) for name in opened.namelist()}
    # Files of others, which come with their own credits, are packed as their authors made them.
    others = tuple(name.removesuffix("ATTRIBUTION.md") for name in contents
                   if name.endswith("/ATTRIBUTION.md") and name != f"{archive.stem}/ATTRIBUTION.md")
    for name, data in contents.items():
        if not name.startswith(archive.stem + "/"):
            raise PackError(f"{archive.name}: {name} is not in the folder {archive.stem}")
        found = not name.startswith(others) and MACHINE_PATH.search(data)
        if found:
            raise PackError(f"{archive.name}: {name} has a path of a computer ({found[0].decode()}...)")
        for named in named_files(name, data):
            resolve(name, named, contents)


def write(top: str, version: str, scenes: list[Scene], files: dict[str, bytes], out: Path) -> Path:
    paths = sorted({file for scene in scenes for file in scene.files})
    base = posixpath.commonpath([posixpath.dirname(path) for path in paths])
    packed = {path: posixpath.relpath(path, base or ".") for path in paths}
    contents = {packed[path]: files[path] for path in paths}
    credits = attribution(packed, files)
    added = {"README.txt": readme(scenes, packed, version, top).encode("utf-8"),
             "ATTRIBUTION.md": credits.encode("utf-8")}
    added |= {name: files[source] for licence, (source, name) in LICENCES.items() if licence in credits}
    if added.keys() & contents.keys():
        raise PackError(f"{top}: a scene has a file of its own named {', '.join(added.keys() & contents.keys())}")
    contents |= added
    archive = out / f"{top}.zip"
    with zipfile.ZipFile(archive, "w") as opened:
        for name in sorted(contents):
            info = zipfile.ZipInfo(f"{top}/{name}", ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 3  # Unix, on every system
            info.external_attr = 0o100644 << 16
            opened.writestr(info, contents[name], compresslevel=9)
    check(archive)
    return archive


def pack(version: str, out: Path, root: Path = ROOT, larger: Path | None = fetch_samples.SAMPLES.dest) -> dict[str, Path]:
    """Writes the zips, with the larger scenes of the checkout `larger`. Returns them by the scene's name, and the
    one with every scene as "all"."""
    files = all_files(root, larger)
    scenes = read_scenes(files)
    out.mkdir(parents=True, exist_ok=True)
    zips = {scene.name: write(f"prismrt-sample-{scene.name}-{version}", version, [scene], files, out) for scene in scenes}
    return zips | {"all": write(f"prismrt-samples-{version}", version, scenes, files, out)}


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
