#!/usr/bin/env python3
"""Tests tools/package_samples.py on a small made-up repository, and one with larger scenes: a zip for each scene and one with all,
each with the files that its scenes name at the places where they look for them, the README's commands and
cameras, and the credits of these files only. Files that are not committed are not packed, the same commit
gives the same bytes, and a missing file, an absolute path, a stray file and a zip that is too large fail.
The repository's own scenes are packed too, where git can read it. Also the buttons of the website
(tools/site/hooks.py).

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
FILES = {
    "assets/scenes/PlainBox.usda": SCENE % ("A box.", "", "asset a = @PlainBox_sky.exr@", "/World/Near"),
    "assets/scenes/PlainBox_sky.exr": "sky",
    # A folder of its own, tiles, and files outside assets/scenes, one of them named by another.
    "assets/scenes/USDBall2.usda": SCENE % (
        "A ball.", "@../../resources/ball/camera.usda@",
        "asset a = @./USDBall2/tile.<UDIM>.exr@\n asset b = @../materials/paint.mtlx@", "/Shot"),
    "assets/scenes/USDBall2/tile.1001.exr": "one",
    "assets/scenes/USDBall2/tile.1002.exr": "two",
    "assets/scenes/USDBall2/notes.md": "notes",
    "assets/materials/paint.mtlx": '<materialx fileprefix="maps/"><image name="i"><input name="file" type="filename" '
                                   'value="paint.png"/></image></materialx>',
    "assets/materials/maps/paint.png": "paint",
    "assets/materials/unused.mtlx": "<materialx/>",
    "resources/ball/camera.usda": 'def Camera "Shot" {}',
    # Somebody else's file, as it came.
    "resources/ball/theirs.usda": "# file://them",
    "resources/ball/ATTRIBUTION.md": "theirs",
    "resources/ball/LICENCE": "CC BY text",
    "assets/ATTRIBUTION.md": "| Asset | Source | Licence |\n|---|---|---|\n"
                             "| The ball in `resources/ball` | See [this](../resources/ball/ATTRIBUTION.md). | CC BY 4.0 |\n"
                             "| `scenes/USDBall2.usda`, `scenes/PlainBox.usda` | Free. The ball that `USDBall2.usda` "
                             "names is not. |\n| `materials/unused.mtlx` | Unused. |\n",
    "resources/shaderball/LICENCE": "CC BY text",
    "LICENSE": "Apache text",
    "NOTICE": "PrismRT\nCopyright 2000 Somebody\n",
}
# The repository of the larger scenes. The material and the picture are not for the zips.
LARGER = {
    "scenes/Fog.usda": SCENE % ("Fog.", "", "asset a = @Fog/fog.vdb@", "/World/Near"),
    "scenes/Fog/fog.vdb": "fog",
    "materials/paint.mtlx": "<materialx/>",
    "images/Fog.jpg": "picture",
    "ATTRIBUTION.md": "# Attribution\n\nAll files in this repository are under CC BY 4.0. They were made.\n\n"
                      "| Item | Credits |\n|---|---|\n| `scenes/Fog.usda`, `scenes/Fog/`, `images/Fog.jpg` | Somebody. Method: A. B. |\n"
                      "| `materials/paint.mtlx` | Somebody else |\n",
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


def repository(base: Path, changes: dict[str, str] | None = None, own: dict[str, str] = FILES) -> Path:
    root = Path(tempfile.mkdtemp(dir=base))
    git(root, "init", "--quiet")
    for name, text in (own | (changes or {})).items():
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


def main() -> int:
    for path, name in (("CornellBox", "cornell-box"), ("InOneWeekend", "in-one-weekend"), ("Cloud", "cloud"),
                       ("GlassMugOfBeads", "glass-mug-of-beads"), ("USDBall2", "usd-ball2"), ("two_Words", "two-words")):
        check(package_samples.scene_name(f"assets/scenes/{path}.usda") == name, f"the name of {path}")
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        root = repository(base)
        (root / "assets/scenes/USDBall2/leftover.exr").write_text("leftover")
        (root / "assets/scenes/PlainBox.usda").write_text("an edit")
        zips = package_samples.pack("1.2.3", base / "zips", root, None)
        check({name: archive.name for name, archive in zips.items()} == {
            "plain-box": "prismrt-sample-plain-box-1.2.3.zip", "usd-ball2": "prismrt-sample-usd-ball2-1.2.3.zip",
            "all": "prismrt-samples-1.2.3.zip"}, f"the zips are {zips}")
        plain, ball, everything = (contents(zips[name]) for name in ("plain-box", "usd-ball2", "all"))

        check(plain.keys() == {"PlainBox.usda", "PlainBox_sky.exr", "README.txt", "ATTRIBUTION.md",
                               "LICENSE-Apache-2.0.txt"}, f"a scene without outside files: {sorted(plain)}")
        check(plain["PlainBox.usda"] == FILES["assets/scenes/PlainBox.usda"], "the scene is the committed one")
        check("Cameras: /World/Near, /World/Far\n" in plain["README.txt"] and "A box." in plain["README.txt"] and
              "prismrt --scene PlainBox.usda --camera /World/Near --output plain-box.png" in plain["README.txt"],
              plain["README.txt"])
        check(plain["ATTRIBUTION.md"] == "# Attribution\n\n- `PlainBox.usda`: Free.\n- `PlainBox_sky.exr`: PrismRT's own. "
              "Apache License 2.0. Copyright 2000 Somebody.\n", plain["ATTRIBUTION.md"])

        outside = {"assets/materials/paint.mtlx", "assets/materials/maps/paint.png", "resources/ball/camera.usda",
                   "resources/ball/ATTRIBUTION.md", "resources/ball/LICENCE"}
        own = {name for name in FILES if name.startswith("assets/scenes/USDBall2")}
        texts = {"README.txt", "ATTRIBUTION.md", "LICENSE-Apache-2.0.txt", "LICENSE-CC-BY-4.0.txt"}
        check(ball.keys() == outside | own | texts, f"a scene with outside files: {sorted(ball)}")
        check("Cameras: /Shot, /World/Far, /World/Near\n" in ball["README.txt"], ball["README.txt"])
        check("- `resources/ball/`: See [resources/ball/ATTRIBUTION.md](resources/ball/ATTRIBUTION.md). CC BY 4.0.\n"
              in ball["ATTRIBUTION.md"] and "The ball that" in ball["ATTRIBUTION.md"], ball["ATTRIBUTION.md"])
        scenes = {name for name in FILES if name.startswith("assets/scenes/")}
        check(everything.keys() == outside | scenes | texts, f"all scenes: {sorted(everything)}")

        again = package_samples.pack("1.2.3", base / "again", root, None)
        check(all(again[name].read_bytes() == archive.read_bytes() for name, archive in zips.items()), "the same bytes")
        check_buttons(zips)

        larger = repository(base, own=LARGER)
        (larger / "scenes/Fog/leftover.vdb").write_text("leftover")
        zips = package_samples.pack("1.2.3", base / "larger", root, larger)
        check(zips.keys() == {"fog", "plain-box", "usd-ball2", "all"}, f"with a larger scene: {zips}")
        fog, every = contents(zips["fog"]), contents(zips["all"])
        check(fog.keys() == {"Fog.usda", "Fog/fog.vdb", "README.txt", "ATTRIBUTION.md", "LICENSE-CC-BY-4.0.txt"},
              f"a larger scene: {sorted(fog)}")
        credit = "`{0}Fog.usda`, `{0}Fog/`: These files are under CC BY 4.0. They were made. Somebody. Method: A. B.\n"
        check(fog["ATTRIBUTION.md"] == "# Attribution\n\n- " + credit.format(""), fog["ATTRIBUTION.md"])
        check(every.keys() == everything.keys() | {"assets/scenes/Fog.usda", "assets/scenes/Fog/fog.vdb"},
              f"all scenes with a larger one: {sorted(every)}")
        check(every["ATTRIBUTION.md"].startswith(everything["ATTRIBUTION.md"].partition("- `assets/materials/maps")[0])
              and credit.format("assets/scenes/") in every["ATTRIBUTION.md"] and "else" not in every["ATTRIBUTION.md"],
              every["ATTRIBUTION.md"])
        for expected, changes in {"in both repositories": {"scenes/PlainBox.usda": "a"},
                                  "do not say": {"ATTRIBUTION.md": "# Attribution"}}.items():
            try:
                package_samples.pack("1.2.3", base / "bad", root, repository(base, changes, LARGER))
                said = "nothing"
            except package_samples.PackError as error:
                said = str(error)
            check(expected in said, f"{expected}: it said {said}")

        plain_scene = FILES["assets/scenes/PlainBox.usda"]
        bad = {
            "which is not there": {"assets/scenes/PlainBox.usda": plain_scene.replace("PlainBox_sky", "gone")},
            "no relative path": {"assets/scenes/PlainBox.usda": plain_scene.replace("PlainBox_sky", "/disk/sky")},
            "none of its cameras": {"assets/scenes/PlainBox.usda": plain_scene.replace("</World/Near>", "</World/Gone>")},
            "no scene has these files": {"assets/scenes/stray.exr": "stray"},
            "a path of a computer": {"assets/scenes/PlainBox_sky.exr": "file://somebody/sky.exr"},
            "same name": {"assets/scenes/Plain-Box.usda": plain_scene},
        }
        for expected, changes in bad.items():
            try:
                package_samples.pack("1.2.3", base / "bad", repository(base, changes), None)
                said = "nothing"
            except package_samples.PackError as error:
                said = str(error)
            check(expected in said, f"{expected}: it said {said}")
        limit, package_samples.MAX_SIZE = package_samples.MAX_SIZE, 100
        try:
            package_samples.pack("1.2.3", base / "large", root, None)
            check(False, "a zip that is too large passed")
        except package_samples.PackError as error:
            check("more than 100" in str(error), str(error))
        package_samples.MAX_SIZE = limit

        # A source archive, or a container without the repository, has no commit to pack.
        if subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--verify", "HEAD"], capture_output=True).returncode == 0:
            fetched = package_samples.fetch_samples.SAMPLES.dest
            package_samples.pack("1.2.3", base / "own", ROOT, fetched if (fetched / ".git").exists() else None)
    print("package samples: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
