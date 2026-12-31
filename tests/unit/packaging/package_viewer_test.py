#!/usr/bin/env python3
"""Tests PrismRT Viewer's packages (tools/package_viewer.py) on small made-up PrismRT packages for Windows, Linux and
macOS: the files and licences that are taken, what the checks of a finished package notice, the app's property list and
icon, the archives, and the scripts of the Linux package. Links, permissions and scripts are left out on Windows.

usage: package_viewer_test.py
"""
import contextlib
import io
import json
import os
import plistlib
import re
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import types
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tools/ci")]
import fetch_samples  # noqa: E402
import package_viewer as viewer  # noqa: E402
import release_assets  # noqa: E402

VERSION = "1.2.3"
POSIX = sys.platform != "win32"
LIBRARY = {"windows": "{}.dll", "linux": "lib{}.so.1", "macos": "lib{}.1.dylib"}
PLUGIN = {"windows": "{}.dll", "linux": "{}.so", "macos": "{}.dylib"}

# A small PrismRT package. The viewer's package has every "+" and "?" and no "-". It cannot be made without the part that
# a "+" and the "?" after it are. <name> stands for a library and [name] for a plug-in as the system names them.
FILES = """
+ env_setup{sh}
+ VERSION.txt
- README.txt
- usdview{sh}
- prism_render{sh}
+ bin/PrismRT{exe}
+ bin/assets/ATTRIBUTION.md
+ bin/assets/scenes/CornellBox/LICENSE.md
+ bin/assets/materials/open_pbr_car_paint/LICENSE.md
+ bin/assets/scenes/CornellBox/CornellBox.usda
? bin/assets/materials/open_pbr_car_paint/open_pbr_car_paint.mtlx
- bin/assets/materials/open_pbr_car_paint/README.md
- bin/assets/materials/open_pbr_car_paint/open_pbr_car_paint.jpg
? bin/assets/scenes/YarnSpiral/YarnSpiral.usda
? bin/assets/scenes/YarnSpiral/YarnSpiral_fibres.usdc
- bin/assets/scenes/YarnSpiral/README.md
- bin/assets/scenes/YarnSpiral/YarnSpiral.jpg
? bin/assets/scenes/Cloud/Cloud.usda
? bin/assets/scenes/Cloud/fine.vdb
? bin/assets/scenes/Cloud/sky_evening.exr
- bin/assets/scenes/Cloud/README.md
- bin/assets/scenes/Cloud/make_clouds.cpp
- bin/assets/scenes/Cloud/make_sky.py
+ {lib}/<prism>
? {lib}/<OpenColorIO_2_6>
? {lib}/<openvdb>
+ {lib}/<OpenImageDenoise_device_cpu>
+ {lib}/resources/default_dome/default_dome.hdr
? {lib}/resources/default_dome/LICENCE
+ {lib}/resources/material_preview.usda
+ {lib}/resources/shaderball/LICENCE
? {lib}/resources/shaderball/maps/uvgrid.exr
? {lib}/prism_shaders.pack
? {lib}/vk_oidn/weights.bin
- include/prism/renderer.h
- lib/cmake/prism/prismConfig.cmake
- lib/python/prismrt/__init__.py
- lib/python/prismrt/[_prism.abi3]
+ lib/usd/plugins/prism/plugin/[hdPrism]
+ lib/usd/plugins/prism/resources/plugInfo.json
- lib/usd/plugins/prism/usdview_plugins/prismUsdview/plugInfo.json
- lib/usd/plugins/prism/houdini_plugins/soho/Prism.ds
+ materialx/libraries/stdlib/stdlib_defs.mtlx
+ mdl/lib/<mdl_sdk>
+ mdl/lib/[nv_openimageio]
+ dxc/dxc{exe}
- usd/bin/usdview
+ usd/lib/<usd_usd>
+ usd/lib/usd/usd/resources/plugInfo.json
? usd/lib/usd/plugInfo.json
+ usd/lib/python/pxr/__init__.py
? usd/lib/python/pxr/Usd/[_usd]
- usd/lib/python/pxr/__pycache__/__init__.cpython-312.pyc
- usd/lib/python/pxr/Usdviewq/__init__.py
+ usd/plugin/usd/[usdPbrt]
? usd/plugin/usd/usdPbrt/resources/plugInfo.json
"""
SYSTEM_FILES = {
    "windows": """
- usdview.py
- bin/prism_paths.txt
? bin/vulkan-1.dll
? bin/msvcp140.dll
- lib/prism.lib
+ python/prism_python.exe
? python/python312.dll
? python/Lib/os.py
? python/DLLs/_ctypes.pyd
? python/Lib/site-packages/sitecustomize.py
- python/python.exe
- python/pythonw.exe
- python/Lib/__pycache__/os.cpython-312.pyc
- python/Lib/site-packages/OpenGL/__init__.py
- python/Lib/site-packages/PySide6/QtCore.pyd
- python/Lib/site-packages/numpy/__init__.py
""",
    "linux": """
+ python/bin/python3
? python/lib/libffi.so.6
? python/lib/python3.12/os.py
- python/lib/python3.12/site-packages/OpenGL/__init__.py
- python/lib/python3.12/site-packages/PySide6/QtCore.abi3.so
- python/lib/python3.12/site-packages/numpy/__init__.py
""",
    "macos": """
+ python/bin/python3
? python/lib/libpython3.12.dylib
? python/lib/python3.12/os.py
- python/lib/python3.12/site-packages/OpenGL/__init__.py
- python/lib/python3.12/site-packages/PySide6/QtCore.abi3.so
- python/lib/python3.12/site-packages/numpy/__init__.py
"""}
# Its licences: the viewer's package cannot do without a "+".
LICENSES = """
+ THIRD_PARTY_NOTICES.md
+ PrismRT-LICENSE
+ PrismRT-NOTICE
+ tinygltf-LICENSE
+ nlohmann-json-LICENSE.txt
+ tinyobjloader-LICENSE
+ embree-tinyobj-example-LICENSE.txt
+ NVIDIA-OptiX-samples-LICENSE.txt
+ OpenSubdiv-LICENSE.txt
+ StandardShaderBall-LICENCE
+ OpenImageDenoise-LICENSE.txt
+ vk_oidn-LICENSE.txt
+ oidn-weights-LICENSE.txt
+ OpenUSD-LICENSE.txt
? OpenUSD-NOTICE.txt
+ OpenVDB-LICENSE
? OpenVDB-THIRD-PARTY.md
+ MDL-SDK-LICENSE.md
+ DXC-LICENSE.txt
+ usdPbrt-LICENSE
+ image-libraries/opencolorio/LICENSE
? image-libraries/yaml-cpp/LICENSE
+ Python-LICENSE.txt
? Python-LICENSE.sqlite.txt
{windows} Vulkan-Loader-LICENSE.txt
- usdMitsuba-LICENSE
- image-libraries/libpng/LICENSE
- nanobind-LICENSE
- PyOpenGL-LICENSE.txt
- PySide6-Qt-NOTICE.txt
- Qt-LGPL-3.0.txt
- ICU-LICENSE.txt
- numpy-libquadmath-LGPL-2.1.txt
- python/numpy/LICENSE.txt
"""
ENTRY = """[Desktop Entry]
Type=Application
Name=PrismRT Viewer
Exec=prismrt-viewer %f
Icon=prismrt-viewer
MimeType=application/vnd.usd;model/vnd.usda;application/vnd.usdc;model/vnd.usdz+zip;application/x-materialx+xml;model/mtl;
"""
TYPES = """<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">
<mime-type type="application/vnd.usd"><glob pattern="*.usd"/></mime-type>
<mime-type type="model/vnd.usda"><glob pattern="*.usda"/></mime-type>
<mime-type type="application/vnd.usdc"><glob pattern="*.usdc"/></mime-type>
<mime-type type="model/vnd.usdz+zip"><glob pattern="*.usdz"/></mime-type>
<mime-type type="application/x-materialx+xml"><glob pattern="*.mtlx"/></mime-type>
</mime-info>
"""
PICTURE = b"\x89PNG\r\n\x1a\n" + struct.pack(">I4sII", 13, b"IHDR", 256, 256) + b"the picture"
TEXTS = {"VERSION.txt": f"abcdef1\nversion {VERSION}\n", viewer.DESKTOP_ENTRY: ENTRY, viewer.FILE_TYPES: TYPES,
         viewer.ICON: PICTURE}


def check(condition: bool, what: str) -> None:
    if not condition:
        print(f"FAILED: {what}", file=sys.stderr)
        sys.exit(1)


def stops(function, *args) -> str:
    try:
        function(*args)
    except SystemExit as error:
        return str(error)
    return ""


def write(path: Path, content: str | bytes = "") -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content if isinstance(content, bytes) else content.encode())
    path.chmod(0o755 if path.suffix == ".sh" or path.parent.name in ("bin", "dxc") else 0o644)


def signs(system, table: str = "") -> dict[str, str]:
    """The files of a table, by default the made-up package's for the system, with their signs."""
    table = table or FILES + SYSTEM_FILES[system.name]
    table = re.sub(r"<(.+?)>", lambda match: LIBRARY[system.name].format(match[1]), table)
    table = re.sub(r"\[(.+?)\]", lambda match: PLUGIN[system.name].format(match[1]), table)
    names = {"lib": system.lib, "sh": system.sh, "exe": system.exe, "windows": "+" if system is viewer.WINDOWS else "-"}
    table = re.sub(r"\{(\w+)\}", lambda match: names[match[1]], table)
    return {file: sign for sign, file in map(str.split, filter(None, table.splitlines()))}


def named(files: dict[str, str], wanted: str = "+?") -> list[str]:
    return sorted(file for file, sign in files.items() if sign in wanted)


def parts(files: dict[str, str]) -> list[list[str]]:
    """Each "+" with the "?" after it."""
    found = []
    for file, sign in files.items():
        if sign == "+":
            found.append([file])
        elif sign == "?":
            found[-1].append(file)
    return found


def make_package(folder: Path, system) -> None:
    plugins = {"lib/usd/plugins/prism/resources/plugInfo.json": ("../plugin", "hdPrism"),
               "usd/plugin/usd/usdPbrt/resources/plugInfo.json": ("..", "../usdPbrt"),
               "usd/lib/usd/usd/resources/plugInfo.json": ("..", "")}
    for file in signs(system):
        write(folder / file, TEXTS.get(file, file))
    for file, (root, name) in plugins.items():
        library = PLUGIN[system.name].format(name) if name else ""
        write(folder / file, "# A comment.\n" + json.dumps({"Plugins": [{"Root": root, "LibraryPath": library}]}))
    write(folder / "usd/lib/usd/plugInfo.json", '{"Includes": ["*/resources/"]}')
    for name in signs(system, LICENSES):
        write(folder / "licenses" / name, f"licence {name}")
    if POSIX and system is not viewer.WINDOWS:
        (folder / "python/bin/python").symlink_to("python3")


def make_prefix(folder: Path, system) -> None:
    for file in (f"bin/prismrt-viewer{system.exe}", f"bin/hydra_viewport_host{system.exe}",
                 *(f"{viewer.LICENSES}/{name}" for name in viewer.VIEWER_LICENSES), viewer.DESKTOP_ENTRY, viewer.FILE_TYPES,
                 viewer.ICON):
        write(folder / file, TEXTS.get(file, file))


def test_selection(system) -> None:
    files = signs(system)
    taken = viewer.select(list(files), system)
    check(sorted(taken) == named(files), f"{system.name}: the files: {sorted({*taken} ^ {*named(files)})}")
    for part in parts(files):
        message = stops(viewer.select, [file for file in files if file not in part], system)
        check(message.count("not found") == 1, f"{system.name}: a PrismRT package without {part}: '{message}'")
    for file in ("new folder/file", "lib/new folder/file", "usd/new file"):
        message = stops(viewer.select, [*files, file], system)
        check(f"{file}: not in RULES" in message, f"{system.name}: a new file {file}: '{message}'")

    licenses = signs(system, LICENSES)
    chosen = viewer.select_licenses(list(licenses), taken, system)
    check(sorted(chosen) == named(licenses), f"{system.name}: licences: {sorted({*chosen} ^ {*named(licenses)})}")
    without = [file for file in taken if "openvdb" not in file]
    chosen = viewer.select_licenses(list(licenses), without, system)
    check({*named(licenses)} - {*chosen} == {"OpenVDB-LICENSE", "OpenVDB-THIRD-PARTY.md"},
          f"{system.name}: the licences without OpenVDB: {chosen}")
    message = stops(viewer.select_licenses, [*licenses, "New-LICENSE"], taken, system)
    check("licenses/New-LICENSE" in message, f"{system.name}: a licence of nothing known: '{message}'")


def test_package(base: Path, system) -> Path:
    """Makes a package's folder, and takes away or changes one of its files at a time."""
    package, prefix, folder = base / "main package", base / "prefix", base / f"prismrt-viewer-{VERSION}"
    make_package(package, system)
    make_prefix(prefix, system)
    viewer.assemble(package, prefix, folder, system)
    if system is viewer.WINDOWS:
        write(folder / "bin/prism_paths.txt")

    top = {"windows": "", "linux": "", "macos": "PrismRT Viewer.app/Contents/Resources/"}[system.name]
    own = {"windows": ["PrismRT Viewer.exe", "bin/hydra_viewport_host.exe", "bin/prism_paths.txt"],
           "linux": ["prism_viewer.sh", "add_to_menu.sh", "bin/prismrt-viewer", "bin/hydra_viewport_host",
                     "share/applications/prismrt-viewer.desktop", "share/mime/packages/prismrt-viewer.xml",
                     "share/icons/prismrt-viewer.png"],
           "macos": ["PrismRT Viewer.app/Contents/MacOS/prismrt-viewer", f"{top}bin/hydra_viewport_host"]}[system.name]
    own += [f"{top}licenses/PrismRT-Viewer-{name}" for name in (
        "LICENSE.txt", "NOTICE.txt", "Rust-COPYRIGHT-library.html", "host-LICENSE.txt", "host-NOTICE.txt",
        "third-party-notices.txt")]
    own += [] if system is viewer.MACOS else ["README.txt"]
    licenses = signs(system, LICENSES)
    links = ["python/bin/python"] if POSIX and system is not viewer.WINDOWS else []
    expected = sorted(own + [top + file for file in named(signs(system)) + links]
                      + [f"{top}licenses/{name}" for name in named(licenses)])
    found = viewer.files_of(folder)
    check(found == expected, f"{system.name}: the package: {sorted({*found} ^ {*expected})}")
    check(all((folder / top / file).is_symlink() for file in links), f"{system.name}: links stay links")
    modes = [stat.S_IMODE((folder / top / file).stat().st_mode) for file in (f"bin/PrismRT{system.exe}", "VERSION.txt")]
    check(not POSIX or modes == [0o755, 0o644], f"{system.name}: files keep their permissions: {modes}")
    if system is not viewer.MACOS:
        readme = (folder / "README.txt").read_bytes()
        check(readme.count(b"\r\n") == (readme.count(b"\n") if system is viewer.WINDOWS else 0),
              f"{system.name}: the line ends of the README")
    notices = (folder / top / "licenses/THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8")
    check("OpenUSD" in notices and "PySide6" not in notices, f"{system.name}: the notices are the viewer's")

    def problems() -> list[str]:
        return viewer.content_problems(folder, system)

    check(problems() == [], f"{system.name}: a whole package: {problems()}")
    needed = [[file] for file in own + [f"{top}licenses/{name}" for name in named(licenses, "+")]]
    for part in needed + [[top + file for file in part] for part in parts(signs(system))]:
        kept = {file: (folder / file).read_bytes() for file in part}
        for file in part:
            (folder / file).unlink()
        check(problems() != [], f"{system.name}: a package without {part}")
        for file, content in kept.items():
            write(folder / file, content)
    check(problems() == [], f"{system.name}: the package is whole again: {problems()}")

    pbrt = folder / top / "usd/plugin/usd" / PLUGIN[system.name].format("usdPbrt")
    pbrt.rename(pbrt.with_name(PLUGIN[system.name].format("usdMitsuba")))
    check(len(problems()) == 2, f"{system.name}: another plug-in than its plugInfo.json names: {problems()}")
    pbrt.with_name(PLUGIN[system.name].format("usdMitsuba")).rename(pbrt)
    changes = {"licenses/PrismRT-NOTICE": (b"\0", "not a text"),
               f"{system.lib}/{LIBRARY[system.name].format('unknown')}": (b"", "no licence known")}
    for file, (content, message) in changes.items():
        kept = (folder / top / file).read_bytes() if (folder / top / file).is_file() else None
        write(folder / top / file, content)
        found = problems()
        check(len(found) == 1 and file in found[0] and message in found[0], f"{system.name}: {file}, {message}: {found}")
        (folder / top / file).unlink()
        if kept is not None:
            write(folder / top / file, kept)
    if links:
        link = folder / top / links[0]
        for target in ("nothing", "/bin/sh"):
            link.unlink()
            link.symlink_to(target)
            check(problems() == [f"{links[0]}: a link to {target}"], f"{system.name}: a link to {target}: {problems()}")
        link.unlink()
        link.symlink_to("python3")
    if system is viewer.LINUX:
        for file, old, new in ((viewer.DESKTOP_ENTRY, "model/vnd.usda;", ""), (viewer.FILE_TYPES, "*.usdz", "*.usdy")):
            text = (folder / file).read_text(encoding="utf-8")
            write(folder / file, text.replace(old, new))
            check(len(problems()) == 1 and "file types" in problems()[0], f"other file types in {file}: {problems()}")
            write(folder / file, text)
    if POSIX and system is viewer.LINUX:
        (folder / "prism_viewer.sh").chmod(0o644)
        check(problems() == ["prism_viewer.sh: cannot be run"], f"a launcher that cannot be run: {problems()}")
        (folder / "prism_viewer.sh").chmod(0o755)
    (prefix / f"bin/hydra_viewport_host{system.exe}").unlink()
    message = stops(viewer.assemble, package, prefix, base / "other", system)
    check("hydra_viewport_host" in message and not (base / "other").exists(), f"a prefix without the host: '{message}'")
    return folder


def test_check(folder: Path, system) -> None:
    """A package whose files are all there is checked for its libraries, and then its programs are started."""
    originals = {name: getattr(viewer, name) for name in ("library_problems", "check_programs")}
    problems, started = [], []
    viewer.library_problems, viewer.check_programs = lambda *args: problems, lambda *args: started.append(args)
    try:
        viewer.check(folder, system)
        check(started == [(folder, system)], f"{system.name}: the programs are started: {started}")
        problems.append("prism: other library not found")
        check("other library" in stops(viewer.check, folder, system), f"{system.name}: a missing library stops")
    finally:
        for name, original in originals.items():
            setattr(viewer, name, original)


def test_app(folder: Path) -> None:
    app = folder / viewer.APP
    viewer.write_app(app, "1.2.3rc1")
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    program = app / "Contents/MacOS" / info["CFBundleExecutable"]
    check(program == folder / viewer.MACOS.viewer and program.is_file(), "the app names its program")
    check((info["CFBundleShortVersionString"], info["CFBundleVersion"]) == ("1.2.3", "1.2.3"), "the app's version")
    check((info["CFBundlePackageType"], info["LSMinimumSystemVersion"], info["CFBundleName"]) ==
          ("APPL", "14.0", "PrismRT Viewer"), "the app's property list")
    check(info["CFBundleIdentifier"] == "io.github.joaovbs96.prismrt-viewer", "the app's identifier")
    check(all(info[f"NS{place}UsageDescription"] for place in ("DesktopFolder", "DocumentsFolder", "DownloadsFolder")),
          "the app says why it reads the user's folders")
    documents = info["CFBundleDocumentTypes"]
    check({(kind["CFBundleTypeRole"], kind["LSHandlerRank"]) for kind in documents} == {("Viewer", "Alternate")},
          "the app is no file's default program")
    check([kind for document in documents for kind in document["LSItemContentTypes"]] ==
          [*viewer.MACOS_TYPES.values()], "the app's file types")
    imported = info["UTImportedTypeDeclarations"][0]
    check((imported["UTTypeIdentifier"], imported["UTTypeTagSpecification"]["public.filename-extension"]) ==
          (viewer.MACOS_TYPES[".mtlx"], ["mtlx"]), "the app's own declaration of MaterialX")
    icns = (app / f"Contents/Resources/{info['CFBundleIconFile']}.icns").read_bytes()
    check(icns == (ROOT / "tools/package/viewer/artwork/prismrt-viewer.icns").read_bytes(), "the app's icon")


def test_archive(folder: Path, base: Path, system) -> None:
    archive = base / f"prismrt-viewer-{VERSION}-{system.archive}"
    if system is viewer.MACOS:
        test_disk_image(folder, archive)
        return
    viewer.write_archive(folder, archive, system)
    check(not list(base.glob("*.part")), f"{system.name}: no part of an archive is left")
    entries = {}  # the name: the content or the target of the link, and the permissions
    if system is viewer.LINUX:
        with tarfile.open(archive) as tar:
            for member in tar:
                content = member.linkname if member.issym() else tar.extractfile(member).read()
                entries[member.name] = content, member.mode
    else:
        with zipfile.ZipFile(archive) as packed:
            for member in packed.infolist():
                mode, content = member.external_attr >> 16, packed.read(member)
                entries[member.filename] = content.decode() if stat.S_ISLNK(mode) else content, stat.S_IMODE(mode)
    for file in viewer.files_of(folder):
        path, name = folder / file, f"{folder.name}/{file}"
        content, mode = entries.pop(name)
        if path.is_symlink():
            check(content == os.readlink(path), f"{system.name}: the link {name} in the archive: {content}")
        else:
            check(content == path.read_bytes(), f"{system.name}: {name} in the archive")
            check(not POSIX or mode == stat.S_IMODE(path.stat().st_mode), f"{system.name}: permissions of {name}: {mode:o}")
    check(not entries, f"{system.name}: more in the archive: {list(entries)}")

    archive.unlink()
    original, viewer.files_of = viewer.files_of, lambda folder: [*original(folder), "a file that is gone"]
    try:
        viewer.write_archive(folder, archive, system)
        check(False, f"{system.name}: an archive without one of the files")
    except OSError:
        check(not list(archive.parent.glob(archive.name + "*")), f"{system.name}: half an archive stays")
    finally:
        viewer.files_of = original


def test_disk_image(folder: Path, archive: Path) -> None:
    """The app goes into the disk image (disk_image_test.py), and nothing stays of one that was not made."""
    calls, original = [], viewer.disk_image.write
    try:
        viewer.disk_image.write = lambda app, image, volume: calls.append((app, volume)) or write(image, "image")
        viewer.write_archive(folder, archive, viewer.MACOS)
        check(calls == [(folder / viewer.APP, "PrismRT Viewer")], f"the disk image's app and name: {calls}")
        check(archive.read_bytes() == b"image" and not list(archive.parent.glob("*.part")), "the disk image has its name")
        archive.unlink()

        def fail(app: Path, image: Path, volume: str) -> None:
            write(image, "half")
            raise SystemExit("hdiutil")

        viewer.disk_image.write = fail
        check(stops(viewer.write_archive, folder, archive, viewer.MACOS) == "hdiutil", "an image that is not made stops")
        check(not list(archive.parent.glob(archive.name + "*")), "half an image stays")
    finally:
        viewer.disk_image.write = original


def test_setup(base: Path) -> None:
    """The setup program: Inno Setup's command, with a stand-in for the compiler, and what the script promises."""
    folder, out, found = base / "the folder é", base / "out", base / "Inno Setup 6/ISCC.exe"
    setup = out / f"prismrt-viewer-1.2.3rc1-{viewer.SETUP}"
    kept, original = dict(os.environ), viewer.subprocess
    calls, codes = [], [0]

    def compile_setup(command: list[str], **_) -> types.SimpleNamespace:
        calls.append(command)
        write(setup, "MZ")
        return types.SimpleNamespace(returncode=codes[0], stdout="a mistake in line 7", stderr="")

    try:
        for name in ("ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"):
            os.environ.pop(name, None)
            os.environ.pop(name.upper(), None)
        os.environ["ProgramFiles(x86)"] = str(base)
        check("ISCC.exe" in stops(viewer.inno_setup), "a PC without Inno Setup stops")
        write(found)
        viewer.subprocess = types.SimpleNamespace(run=compile_setup)
        viewer.write_setup(folder, setup, "1.2.3rc1")
        script = ROOT / "tools/package/viewer/setup.iss"
        expected = [str(found), "/Qp", f"/DPackage={folder}", "/DLabel=1.2.3rc1", "/DNumbers=1.2.3", f"/O{out}",
                    "/Fprismrt-viewer-1.2.3rc1-windows-x86_64-setup", str(script)]
        check(calls == [expected], f"Inno Setup's command: {calls}")
        codes[0] = 2
        said = stops(viewer.write_setup, folder, setup, "1.2.3")
        check("a mistake in line 7" in said and not setup.exists(), f"a script with a mistake stops: '{said}'")
    finally:
        viewer.subprocess = original
        os.environ.clear()
        os.environ.update(kept)

    text = script.read_text(encoding="ascii")
    settings = dict(re.findall(r"^(\w+)=(.*)$", text, re.MULTILINE))
    # An installed viewer is only updated and removed by a program with the same number.
    check('#define Id "{B4B8FA6B-7875-4482-AB34-4C6A4C7B3C1A}"' in text and settings["AppId"] == "{{#Id}", "the program's number")
    for name, value in {"PrivilegesRequired": "lowest", "ArchitecturesAllowed": "x64os", "MinVersion": "10.0",
                        "AppPublisher": "PrismRT", "WizardStyle": "modern dynamic"}.items():
        check(settings.get(name) == value, f"setup.iss: {name}={settings.get(name)}")
    check("SignTool" not in settings and "InstallDelete" not in text and "UninstallDelete" not in text,
          "the setup program removes nothing but what it installed")
    # A default value of a file type's key would take the type from its program.
    for line in re.findall(r'^Root: .*Classes\\\{#Types.*$', text, re.MULTILINE):
        check("ValueType" not in line or 'OpenWithProgids"; ValueType: string; ValueName: "{#FileClass}"; ValueData: ""' in line,
              f"setup.iss changes a file type: {line}")
    # With content_problems, which compares Linux's: the same endings on every system.
    endings = re.search(r"^#dim Types\[(\d+)\] \{(.*)\}$", text, re.MULTILINE)
    check(sorted(re.findall(r'"([^"]+)"', endings[2])) == sorted(viewer.MACOS_TYPES) and
          int(endings[1]) == len(viewer.MACOS_TYPES) and f"Number < {endings[1]};" in text, f"setup.iss: {endings[0]}")
    # Inno Setup shows this message on a processor that ArchitecturesAllowed leaves out. OnlyOnTheseArchitectures still
    # compiles, but is never shown.
    check("x64" in settings.get("WindowsVersionNotSupported", "") and "OnlyOnTheseArchitectures" not in settings,
          "setup.iss: the message for another processor")
    limit = re.search(r"fewer than (\d+) characters", (ROOT / "tools/package/viewer/windows/README.txt").read_text())[1]
    check(f"Length(Folder) < {limit};" in text and f"fewer than {limit} characters" in text, "the longest path of the folder")
    artwork = ROOT / "tools/package/viewer/artwork"
    # The help of Inno Setup 6.7 for WizardImageFile (four of its sizes) and WizardSmallImageFile, 100% to 250%.
    sizes = {"wizard": [(202, 386), (336, 643), (430, 824), (534, 1022)],
             "small": [(size, size) for size in (58, 77, 97, 116, 124, 143, 159)]}
    for name, expected in sizes.items():
        check(settings["WizardImageFile" if name == "wizard" else "WizardSmallImageFile"] == f"artwork\\{name}-*.png", name)
        pictures = sorted(struct.unpack(">II", path.read_bytes()[16:24]) for path in artwork.glob(f"{name}-*.png"))
        check(pictures == expected, f"the setup program's pictures: {name}: {pictures}")
    icon = (artwork / "prismrt-viewer.ico").read_bytes()
    count = struct.unpack("<3H", icon[:6])[2]
    check({icon[6 + 16 * number] or 256 for number in range(count)} >= {16, 32, 48, 256}, "the setup program's icon")
    for number in range(count):
        length, place = struct.unpack("<II", icon[14 + 16 * number:22 + 16 * number])
        check(place + length <= len(icon), f"the icon's picture {number} is cut off")


def test_dlls(base: Path) -> None:
    """Every DLL comes from the package or from Windows, those of the exe on top from Windows alone."""
    folder, system32 = base / "dlls", base / "system32"
    imports = {"PrismRT Viewer.exe": ["KERNEL32.dll", "api-ms-win-core-synch-l1-2-0.dll"],
               "bin/PrismRT.exe": ["prism.dll", "KERNEL32.dll", "MSVCP140.dll"], "bin/prism.dll": ["vulkan-1.dll"],
               "bin/msvcp140.dll": [], "bin/vulkan-1.dll": []}
    for file in imports:
        write(folder / file)
    for name in ("KERNEL32.dll", "MSVCP140.dll", "vulkan-1.dll"):
        write(system32 / name)
    original, viewer.pe_imports = viewer.pe_imports, lambda path: imports[path.relative_to(folder).as_posix()]
    try:
        check(viewer.absent_dlls(folder, system32) == [], f"every DLL is there: {viewer.absent_dlls(folder, system32)}")
        for program, name in (("bin/PrismRT.exe", "other.dll"), ("PrismRT Viewer.exe", "prism.dll")):
            imports[program].append(name)
            found = viewer.absent_dlls(folder, system32)
            check(found == [f"{program}: {name} not found"], f"{program} with {name}: {found}")
            imports[program].pop()
        # The uninstaller of an installed package is Inno Setup's.
        imports["unins000.exe"] = ["other.dll"]
        write(folder / "unins000.exe")
        check(viewer.absent_dlls(folder, system32) == [], "the uninstaller's libraries are its own")
        for name, program in (("MSVCP140.dll", "bin/PrismRT.exe"), ("vulkan-1.dll", "bin/prism.dll")):
            (folder / "bin" / name.lower()).unlink()
            found = viewer.absent_dlls(folder, system32)
            check(found == [f"{program}: {name} not found"], f"{name} of this PC alone: {found}")
            write(folder / "bin" / name.lower())
    finally:
        viewer.pe_imports = original


def test_programs(base: Path) -> None:
    """The checks that start programs, with shell scripts in their places."""
    folder = base / f"prismrt-viewer-{VERSION}"
    make_package(base / "main package", viewer.LINUX)
    make_prefix(base / "prefix", viewer.LINUX)
    viewer.assemble(base / "main package", base / "prefix", folder, viewer.LINUX)
    programs = {
        "bin/prismrt-viewer": 'case "$1" in --version) echo "PrismRT Viewer 1.2.3 (preview)" ;; '
                              '--check) test -f "$2" && echo "$2${PRISM_CHECK_TEST-}" ;; *) exit 9 ;; esac',
        "bin/hydra_viewport_host": "echo parent process exited",
        "dxc/dxc": 'test "$1" = --version',
        "env_setup.sh": "export SET_UP=converged",
        "python/bin/python3": 'test "$1" = -B && test -f "$3" || exit 9; grep -q ComputeAllDependencies "$2" && exit 0; '
                              'test "$4" = /standard_shader_ball_scene/camera && echo "Warning: $SET_UP"'}
    for file, text in programs.items():
        write(folder / file, f"#!/bin/bash\n{text}\n")
    for scene in fetch_samples.scenes():
        write(folder / "bin/assets/scenes" / scene.stem / scene.name)
    for material in fetch_samples.materials():
        write(folder / "bin/assets/materials" / material.stem / material.name)
    os.environ["PRISM_CHECK_TEST"] = "warning: a setting of this user"
    viewer.check_programs(folder, viewer.LINUX)
    del os.environ["PRISM_CHECK_TEST"]
    changes = {
        "another version": ("bin/prismrt-viewer", "1.2.3", "1.2.4", "1.2.4"),
        "a sample that does not open": ("bin/prismrt-viewer", "test -f", "test CornellBox.usda != ${2##*/} -a -f", "CornellBox"),
        "another file that does not open": ("bin/prismrt-viewer", "test -f", "test textured.mtl != ${2##*/} -a -f", "textured.mtl"),
        "a sample that names a missing file": ("python/bin/python3", "exit 0", "echo sky.exr not found; exit 1", "sky.exr"),
        "a sample with a warning": ("bin/prismrt-viewer", 'echo "$2', 'echo "Warning: $2', "Warning:"),
        "a host that outlives the viewer": ("bin/hydra_viewport_host", "parent process", "", "parent process"),
        "a compiler that does not start": ("dxc/dxc", "--version", "--help", "dxc"),
        "a picture that is never ready": ("env_setup.sh", "converged", "", "'converged'"),
        "a picture without its materials": ("python/bin/python3", "$SET_UP", "$SET_UP, error material", "do not compile"),
        "a check that writes into the package": ("dxc/dxc", "test", 'touch "${0%/*}/new"; test', "dxc/new")}
    for what, (file, old, new, message) in changes.items():
        text = programs[file]
        check(old in text, f"{what}: the stand-in has '{old}'")
        write(folder / file, f"#!/bin/bash\n{text.replace(old, new)}\n")
        said = stops(viewer.check_programs, folder, viewer.LINUX)
        check(message in said, f"{what} stops: '{said}'")
        write(folder / file, f"#!/bin/bash\n{text}\n")
    (folder / "bin/assets/scenes/QuadTest/QuadTest.usda").unlink()
    said = stops(viewer.check_programs, folder, viewer.LINUX)
    check("QuadTest.usda" in said, f"a package without one of the samples stops: '{said}'")
    write(folder / "bin/assets/scenes/QuadTest/QuadTest.usda")
    (folder / "bin/assets/materials/open_pbr_car_paint/open_pbr_car_paint.mtlx").unlink()
    said = stops(viewer.check_programs, folder, viewer.LINUX)
    check("open_pbr_car_paint.mtlx" in said, f"a package without one of the materials stops: '{said}'")


def value(line: str) -> str:
    """The value of a line of a desktop entry (Desktop Entry Specification, "Possible value types")."""
    escapes = {"s": " ", "n": "\n", "t": "\t", "r": "\r"}
    return re.sub(r"\\(.)", lambda match: escapes.get(match[1], match[1]), line.partition("=")[2])


def test_scripts(base: Path) -> None:
    """The launcher and the script for the menu, in a folder whose name has everything that needs quotes."""
    folder, home, data = base / "a 'viewer' é \"$HOME\" `id` 100%f \\s", base / "home", base / "data é"
    make_package(base / "main package", viewer.LINUX)
    make_prefix(base / "prefix", viewer.LINUX)
    viewer.assemble(base / "main package", base / "prefix", folder, viewer.LINUX)
    write(folder / "bin/prismrt-viewer", "#!/bin/bash\nprintf '<%s>' \"$@\"\n"
          'echo "${PRISM_PKG_DIR-}${PRISM_BUILD_DIR-}${PRISM_VIEWER_HOST-}"\n')
    home.mkdir()
    (base / "link").symlink_to(folder / "prism_viewer.sh")
    environment = {"PATH": "/usr/bin:/bin", "HOME": str(home)}

    def run(program: Path, *words: str, **variables: str) -> subprocess.CompletedProcess:
        return subprocess.run([str(program), *words], capture_output=True, text=True, cwd=home, env=environment | variables)

    settings = dict.fromkeys(("PRISM_PKG_DIR", "PRISM_BUILD_DIR", "PRISM_VIEWER_HOST"), "other")
    for program in (folder / "prism_viewer.sh", base / "link"):
        result = run(program, "a scene.usd", "--flag", **settings)
        check((result.stdout, result.returncode) == ("<a scene.usd><--flag>\n", 0), f"the launcher {program}: {result}")

    menu, places = folder / "add_to_menu.sh", {home / ".local/share": {}, data: {"XDG_DATA_HOME": str(data)}}
    for place, variables in places.items():
        entry, types = place / "applications/prismrt-viewer.desktop", place / "mime/packages/prismrt-viewer.xml"
        for time in ("first", "second"):
            result = run(menu, **variables)
            check(result.returncode == 0 and entry.is_file(), f"add_to_menu.sh, the {time} time: {result}")
        check(types.read_text(encoding="utf-8") == TYPES, "the definitions of the file types")
        lines = entry.read_text(encoding="utf-8").splitlines()
        check([line for line in lines if not line.startswith(("Exec=", "Icon="))] ==
              [line for line in ENTRY.splitlines() if not line.startswith(("Exec=", "Icon="))], f"the entry: {lines}")
        execute, icon = (value(next(line for line in lines if line.startswith(key))) for key in ("Exec=", "Icon="))
        quoted = re.fullmatch(r'"((?:[^"`$\\]|\\["`$\\])+)" %f', execute)
        check(quoted is not None, f"the entry's command: {execute}")
        program = re.sub(r"\\(.)", r"\1", quoted[1]).replace("%%", "%")
        check(Path(program) == folder / "prism_viewer.sh", f"the entry's program: {program}")
        check(Path(icon) == folder / viewer.ICON and Path(icon).is_file(), f"the entry's icon: {icon}")
        other = write(place / "applications/other.desktop") or place / "applications/other.desktop"
        for time in ("first", "second"):
            result = run(menu, "--remove", **variables)
            check(result.returncode == 0 and not entry.exists() and not types.exists() and other.exists(),
                  f"--remove, the {time} time: {result}")
    check(run(menu, "--help").returncode == 2, "an unknown option is an error")
    (folder / viewer.DESKTOP_ENTRY).unlink()
    result = run(menu)
    check(result.returncode != 0 and "is in your" not in result.stdout, f"a package without the entry: {result}")


def test_main(base: Path, system) -> None:
    """The steps and the names of the results, what an earlier run left, and what stops a run."""
    package, prefix, out = base / "main package", base / "prefix", base / "out"
    make_package(package, system)
    make_prefix(prefix, system)
    label = f"{VERSION}-dev-gabcdef1"
    folder, archive = out / f"prismrt-viewer-{label}", out / f"prismrt-viewer-{label}-{system.archive}"
    write(folder / "old file")
    setup = out / f"prismrt-viewer-{label}-windows-x86_64-setup.exe"
    write(archive, "old")
    write(setup, "old")
    steps, originals = [], {name: getattr(viewer, name) for name in (
        "SYSTEM", "check", "relocate_linux", "relocate_macos", "subprocess", "inno_setup", "write_setup", "disk_image")}
    viewer.SYSTEM, viewer.check = system, lambda *args: steps.append(("check", *args))
    viewer.relocate_linux = viewer.relocate_macos = lambda folder: steps.append(("run paths", folder))
    viewer.subprocess = types.SimpleNamespace(run=lambda command, check: steps.append(tuple(command)))
    viewer.inno_setup = lambda: steps.append(("Inno Setup is there",))
    viewer.write_setup = lambda folder, setup, label: steps.append(("setup", folder, label)) or write(setup, "new")
    viewer.disk_image = types.SimpleNamespace(
        ARTWORK=viewer.disk_image.ARTWORK, write=lambda app, image, volume: write(image, str(viewer.files_of(app))))
    expected = {"windows": [("Inno Setup is there",)], "linux": [("run paths", folder)],
                "macos": [("run paths", folder), ("codesign", "--force", "--sign", "-", str(folder / viewer.APP))]
                }[system.name] + [("check", folder, system)]
    # The setup program is made from the folder that was checked.
    expected += [("setup", folder, label)] if system is viewer.WINDOWS else []

    def run(*words: str) -> str:
        sys.argv = ["package_viewer.py", *words]
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            return stops(viewer.main)

    options = ["--package", str(package), "--viewer-root", str(prefix), "--out", str(out), "--package-version"]
    try:
        check("1.2.4" in run(*options, "1.2.4") and archive.read_bytes() == b"old", "the version of another package stops")
        check("in the PrismRT package" in run(*options, label, "--out", str(package / "out")), "--out in the package stops")
        check(run(*options, label) == "" and steps == expected, f"{system.name}: a run: {steps}")
        check(archive.stat().st_size > 100 and not (folder / "old file").exists(), f"{system.name}: the old files are gone")
        check(setup.exists() == (system is viewer.WINDOWS) and (not setup.exists() or setup.read_bytes() == b"new"),
              f"{system.name}: the setup program")
        steps.clear()
        check(run(*options, label, "--skip-archive") == "" and not archive.exists() and not setup.exists(), "--skip-archive")
        check(steps == [step for step in expected if step[0] not in ("Inno Setup is there", "setup")], f"--skip-archive: {steps}")
        steps.clear()
        check(run("--check", str(folder)) == "" and steps == [("check", folder, system)], "--check")
        os.environ.pop("PRISM_VIEWER_ROOT", None)
        check(run(*options[:2]) == "2", "a run without the viewer's prefix stops")
        write(prefix / f"bin/prismrt-viewer{system.exe}", f"built in {prefix}")
        said = run(*options, label)
        check("folders of the build machine" in said and not archive.exists(), f"{system.name}: a local path: '{said}'")
        if system is viewer.LINUX:
            (prefix / viewer.ICON).unlink()
            check(f"lacks {prefix / viewer.ICON}" in run(*options, label), f"{system.name}: a prefix without the icon")
    finally:
        for name, original in originals.items():
            setattr(viewer, name, original)
    if system is viewer.WINDOWS:
        marker = dict(line.split("=") for line in (folder / "bin/prism_paths.txt").read_text().splitlines())
        longest = {part: max(len(file) + 1 for file in viewer.files_of(folder) if part == "all" or "licenses/" not in file)
                   for part in ("required", "all")}
        check(marker == {"root": ".."} | {part: str(length) for part, length in longest.items()}, f"the paths: {marker}")


def test_texts() -> None:
    archives = {f"prismrt-viewer-{{}}-{system.archive}" for system in (viewer.WINDOWS, viewer.LINUX, viewer.MACOS)}
    archives.add(f"prismrt-viewer-{{}}-{viewer.SETUP}")
    check(archives == {name for name in release_assets.PACKAGES if "viewer" in name}, f"the release's names: {archives}")
    notices = viewer.viewer_notices((ROOT / "THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8"))
    for name in ("PySide6", "PyOpenGL", "NumPy", "nanobind"):
        check(name not in notices, f"the viewer's notices name {name}")
    for name in ("[OpenUSD]", "[Python]", "[Rune]", "## Assets", "Independent JPEG Group"):
        check(name in notices, f"the viewer's notices do not name {name}")
    check("0 parts" in stops(viewer.viewer_notices, "## Assets\n"), "notices without the part of the others stop")
    for system in (viewer.WINDOWS, viewer.LINUX):
        text = (ROOT / "tools/package/viewer" / system.name / "README.txt").read_text(encoding="ascii")
        check(system.start in text and max(map(len, text.splitlines())) <= 80, f"{system.name}: the README")
    for text, found in ((f"abcdef1\nversion {VERSION}\n", True), (f"unknown\nversion {VERSION}\n", False),
                        ("abcdef1\n", False), ("", False)):
        with tempfile.TemporaryDirectory() as directory:
            write(Path(directory) / "VERSION.txt", text)
            said = stops(viewer.commit_and_version, Path(directory))
            check(("is not a PrismRT package" in said) != found, f"VERSION.txt with {text!r}: '{said}'")


def main() -> int:
    test_texts()
    with tempfile.TemporaryDirectory() as directory:
        base = Path(directory).resolve()
        for system in (viewer.WINDOWS, viewer.LINUX, viewer.MACOS):
            test_selection(system)
            folder = test_package(base / system.name, system)
            test_check(folder, system)
            if system is viewer.MACOS:
                test_app(folder)
            test_archive(folder, base / system.name, system)
        test_dlls(base)
        test_setup(base / "setup")
        test_main(base / "windows run", viewer.WINDOWS)
        test_main(base / "linux run", viewer.LINUX)
        test_main(base / "macos run", viewer.MACOS)
        if POSIX:
            test_programs(base / "programs")
            test_scripts(base / "scripts")
    print("package viewer: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
