#!/usr/bin/env python3
"""Tests tools/package_samples.py on a small made-up samples repository: a zip for each scene and material, which
is its folder, and one with all of them and a README.md. Files that are not committed are not packed, the same commit gives
the same bytes, and a missing file, an absolute path, a stray file and a zip that is too large fail. The fetched
samples are packed too, when they are there. Also the buttons of the website (tools/site/hooks.py).

usage: package_samples_test.py
"""
import logging
import subprocess
import sys
import tempfile
import types
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tools/site")]
import package_samples  # noqa: E402
# What the site's hooks import of MkDocs; the buttons need none of it.
sys.modules["mkdocs.structure.files"] = types.ModuleType("mkdocs.structure.files")
sys.modules["mkdocs.structure.files"].File = None
import hooks  # noqa: E402

SCENE = """#usda 1.0
(
    doc = "%s"
    subLayers = [%s]
)
# @comment.usda@
def Xform "World" (
    customData = { string note = "def Camera \\"No\\" { @string.usda@" }
)
{
    def Camera "Far"
    {
        dictionary extra = { string a = "}" }
    }
    def Camera "Near" (prepend apiSchemas = ["A"]) {}
    %s
}
def "Render" { def RenderSettings "Settings" { rel camera = <%s> } }
"""
README = "# %s\n\n%s\n\n![Picture](picture.jpg)\n"
FILES = {
    "README.md": "[Ball](scenes/USDBall2) [Box](scenes/PlainBox) [Gold](materials/pale_gold)",
    "LICENSE": "a text",
    "scenes/PlainBox/PlainBox.usda": SCENE % ("A box.", "", "asset a = @PlainBox_sky.exr@", "/World/Near"),
    "scenes/PlainBox/PlainBox_sky.exr": "sky",
    "scenes/PlainBox/picture.jpg": "picture",
    "scenes/PlainBox/README.md": README % ("PlainBox", "A box."),
    "scenes/PlainBox/LICENSE.md": "its licence",
    # Tiles, a layer of somebody else, and a material that names another file.
    "scenes/USDBall2/USDBall2.usda": SCENE % (
        "A ball.", "@./ball/camera.usda@", "asset a = @./tile.<UDIM>.exr@\n asset b = @paint.mtlx@", "/Shot"),
    "scenes/USDBall2/tile.1001.exr": "one",
    "scenes/USDBall2/tile.1002.exr": "two",
    "scenes/USDBall2/paint.mtlx": '<materialx fileprefix="maps/"><image name="i"><input name="file" type="filename" '
                                  'value="paint.png"/></image></materialx>',
    "scenes/USDBall2/maps/paint.png": "paint",
    "scenes/USDBall2/ball/camera.usda": 'def Camera "Shot" {}',
    # Somebody else's files, as they came.
    "scenes/USDBall2/ball/theirs.usda": "# file://them",
    "scenes/USDBall2/ball/ATTRIBUTION.md": "theirs",
    "scenes/USDBall2/README.md": README % ("USDBall2", "A ball."),
    "scenes/USDBall2/LICENSE.md": "its licence",
    "materials/pale_gold/pale_gold.mtlx": '<materialx><input name="file" type="filename" value="gold.png"/></materialx>',
    "materials/pale_gold/gold.png": "gold",
    "materials/pale_gold/README.md": README % ("pale_gold", "A pale gold.") + "picture.jpg",
    "materials/pale_gold/picture.jpg": "picture",
    "materials/pale_gold/LICENSE.md": "its licence",
}


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def git(folder: Path, *args: str) -> None:
    options = ("user.name=test", "user.email=test@example.com", "commit.gpgsign=false", "core.autocrlf=false",
               "core.hooksPath=none")
    subprocess.run(["git", "-C", str(folder), *(word for option in options for word in ("-c", option)), *args],
                   check=True, capture_output=True)


def repository(base: Path, changes: dict[str, str] | None = None) -> Path:
    root = Path(tempfile.mkdtemp(dir=base))
    git(root, "init", "--quiet")
    for name, text in (FILES | (changes or {})).items():
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_text(text, encoding="utf-8", newline="\n")
    git(root, "add", ".")
    git(root, "commit", "--quiet", "-m", "files")
    return root


def contents(archive: Path) -> dict[str, str]:
    """The files of a zip by their paths in its one folder."""
    with zipfile.ZipFile(archive) as opened:
        names = opened.namelist()
        check(names == sorted(names) and all(name.startswith(archive.stem + "/") for name in names),
              f"{archive.name}: {names}")
        return {name.partition("/")[2]: opened.read(name).decode("utf-8") for name in names}


def check_buttons(zips: dict[str, Path]) -> None:
    said = []
    handler = logging.Handler(logging.WARNING)
    handler.emit = lambda record: said.append(record.getMessage())
    hooks._log.addHandler(handler)
    hooks._log.propagate = False
    hooks._samples.update(zips)
    page = types.SimpleNamespace(file=types.SimpleNamespace(src_uri="site/samples.md"))
    marks = [f"<!-- sample: {name} -->" for name in zips]
    shown = hooks.on_page_markdown("\n".join(marks), page, None, None)
    check(not said and all(f"](../downloads/samples/{archive.name})" in shown for archive in zips.values()),
          f"buttons: {said}\n{shown}")
    check((hooks._size(99), hooks._size(50680), hooks._size(5536142)) == ("1 KB", "51 KB", "5.5 MB"), "sizes")
    size = hooks._size(next(iter(zips.values())).stat().st_size)
    check(f"[Download ({size})]" in hooks.on_page_markdown(marks[0], page, None, None), "a button has the size")
    check(len(said) == len(zips) - 1 and "no button" in said[0], f"a scene without a button is a warning: {said}")
    said.clear()
    hooks.on_page_markdown("\n".join([*marks, "<!-- sample: other -->"]), page, None, None)
    check(len(said) == 1 and "other" in said[0], f"a button without a scene is a warning: {said}")


def folder(path: str) -> dict[str, str]:
    """The made-up files of a folder by their paths in it."""
    return {name.removeprefix(path): text for name, text in FILES.items() if name.startswith(path)}


def main() -> int:
    for scene, name in (("CornellBox", "cornell-box"), ("InOneWeekend", "in-one-weekend"), ("Cloud", "cloud"),
                        ("GlassMugOfBeads", "glass-mug-of-beads"), ("USDBall2", "usd-ball2"), ("open_pbr_car_paint", "open-pbr-car-paint")):
        check(package_samples.zip_name(scene) == name, f"the name of {scene}")
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        samples = repository(base)
        (samples / "scenes/USDBall2/leftover.exr").write_text("leftover")
        (samples / "scenes/PlainBox/PlainBox.usda").write_text("an edit")
        zips = package_samples.pack("1.2.3", base / "zips", samples)
        check({name: archive.name for name, archive in zips.items()} == {
            "plain-box": "prismrt-sample-plain-box-1.2.3.zip", "usd-ball2": "prismrt-sample-usd-ball2-1.2.3.zip",
            "pale-gold": "prismrt-sample-pale-gold-1.2.3.zip", "all": "prismrt-samples-1.2.3.zip"}, f"the zips are {zips}")
        check(contents(zips["plain-box"]) == folder("scenes/PlainBox/"), "a scene's zip is its folder")
        check(contents(zips["usd-ball2"]) == folder("scenes/USDBall2/"), "a scene's zip is its folder with the folders in it")
        check(contents(zips["pale-gold"]) == folder("materials/pale_gold/"), "a material's zip is its folder")
        everything = contents(zips["all"])
        readme = everything.pop("README.md")
        check(everything == {name: text for name, text in FILES.items() if "/" in name}, f"all samples: {sorted(everything)}")
        rows = ("| [USDBall2](scenes/USDBall2/README.md) | A ball. | `/Shot` |\n"
                "| [PlainBox](scenes/PlainBox/README.md) | A box. | `/World/Near` |\n")
        check(rows in readme and "| [pale_gold](materials/pale_gold/README.md) | A pale gold. |\n" in readme and "PrismRT 1.2.3" in readme, readme)

        again = package_samples.pack("1.2.3", base / "again", samples)
        check(all(again[name].read_bytes() == archive.read_bytes() for name, archive in zips.items()), "the same bytes")
        check_buttons(zips)

        box = "scenes/PlainBox/PlainBox.usda"
        bad = {
            "which is not there": {box: FILES[box].replace("PlainBox_sky", "gone")},
            "names ../USDBall2/tile.1001.exr": {box: FILES[box].replace("PlainBox_sky", "../USDBall2/tile.1001")},
            "no relative path": {box: FILES[box].replace("PlainBox_sky", "/disk/sky")},
            "none of its cameras": {box: FILES[box].replace("</World/Near>", "</World/Gone>")},
            "does not use these files": {"scenes/PlainBox/stray.exr": "stray"},
            "a path of a computer": {"scenes/PlainBox/PlainBox_sky.exr": "file://somebody/sky.exr"},
            "scenes/Flat.usda is in no sample's folder": {"scenes/Flat.usda": FILES[box]},
            "materials/flat.mtlx is in no sample's folder": {"materials/flat.mtlx": "<materialx/>"},
            "names gone.png, which is not there": {
                "materials/pale_gold/pale_gold.mtlx": FILES["materials/pale_gold/pale_gold.mtlx"].replace("gold.png", "gone.png")},
            "does not list scenes/Fog": {"scenes/Fog/Fog.usda": FILES[box]},
            "Fog has no Fog.usda, LICENSE.md": {"README.md": FILES["README.md"] + "[Fog](scenes/Fog)",
                                                "scenes/Fog/README.md": "fog"},
            "does not start with a title": {"scenes/PlainBox/README.md": "picture.jpg"},
            "same name": {"README.md": FILES["README.md"] + "[Box](scenes/Plain-Box)"} | {
                f"scenes/Plain-Box/{name.replace('PlainBox.usda', 'Plain-Box.usda')}": text
                for name, text in folder("scenes/PlainBox/").items()},
        }
        for expected, changes in bad.items():
            try:
                package_samples.pack("1.2.3", base / "bad", repository(base, changes))
                said = "nothing"
            except package_samples.PackError as error:
                said = str(error)
            check(expected in said, f"{expected}: it said {said}")
        limit, package_samples.MAX_SIZE = package_samples.MAX_SIZE, 100
        try:
            package_samples.pack("1.2.3", base / "large", samples)
            check(False, "a zip that is too large passed")
        except package_samples.PackError as error:
            check("more than 100" in str(error), str(error))
        package_samples.MAX_SIZE = limit

        if (package_samples.fetch_samples.SAMPLES.dest / ".git").exists():
            package_samples.pack("1.2.3", base / "own")
    print("package samples: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
