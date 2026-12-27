"""Renders the wheel test's scenes with whatever prismrt is importable
(prism_python_wheel_install, tests/python/wheel_install_test.py).

    python -I wheel_render.py --source <repo> --out <dir> --cache <dir> [--package <dir>] [--usd] [--denoise]
        [--scene-plugins [--file-formats]] [--preload <library>]...

On the CPU with a fixed seed, sample count and no adaptive sampling: a scene
from NumPy arrays plus a textured glTF file (MaterialX through MDL, image
textures), with --denoise the same scene denoised (<name>.npy only), a
textured OBJ file with its MTL materials (through MDL), and with --usd assets/scenes/CornellBox.usda through prismrt.usd, and with
--scene-plugins as well a pbrt-v4 and a Mitsuba 3 scene through their USD
plugins (with --file-formats also a glTF and an OBJ scene).
--preload loads a library before prismrt, as other software in the process
would (Linux).
Writes <name>.exr and <name>.npy per render and prints one JSON line: the
DLLs the process loaded (after `import prismrt`, after the renders), the
default cache directory and the files written.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys


def loaded_modules() -> list[str]:
    """Full paths of every module (DLL, pyd, exe) in this process (psapi; on
    macOS the dynamic linker's image list; on Linux /proc/self/maps)."""
    import ctypes
    if sys.platform == "darwin":
        process = ctypes.CDLL(None)
        process._dyld_image_count.restype = ctypes.c_uint32
        process._dyld_get_image_name.restype = ctypes.c_char_p
        process._dyld_get_image_name.argtypes = [ctypes.c_uint32]
        images = (process._dyld_get_image_name(i) for i in range(process._dyld_image_count()))
        return sorted({os.fsdecode(image) for image in images if image})
    if sys.platform.startswith("linux"):
        # The shared objects and the executable the process maps, symlinks resolved.
        mapped = set()
        with open("/proc/self/maps", encoding="utf-8", errors="surrogateescape") as maps:
            for line in maps:
                fields = line.split(None, 5)
                if len(fields) == 6 and fields[5].startswith("/") and not fields[5].rstrip().endswith("(deleted)"):
                    path = os.path.realpath(fields[5].rstrip())
                    if re.search(r"\.so(\.[0-9]+)*$", path) or path == os.path.realpath(sys.executable):
                        mapped.add(path)
        return sorted(mapped)
    from ctypes import wintypes
    psapi = ctypes.WinDLL("psapi", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.GetCurrentProcess.restype = wintypes.HANDLE
    psapi.EnumProcessModules.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.HMODULE), wintypes.DWORD,
                                         ctypes.POINTER(wintypes.DWORD)]
    psapi.GetModuleFileNameExW.argtypes = [wintypes.HANDLE, wintypes.HMODULE, wintypes.LPWSTR, wintypes.DWORD]
    process = kernel32.GetCurrentProcess()
    count = 1024
    while True:
        modules = (wintypes.HMODULE * count)()
        needed = wintypes.DWORD()
        if not psapi.EnumProcessModules(process, modules, ctypes.sizeof(modules), ctypes.byref(needed)):
            raise OSError(ctypes.get_last_error(), "EnumProcessModules")
        if needed.value <= ctypes.sizeof(modules):
            break
        count = needed.value // ctypes.sizeof(wintypes.HMODULE) + 16
    paths = []
    buffer = ctypes.create_unicode_buffer(32768)
    for module in modules[:needed.value // ctypes.sizeof(wintypes.HMODULE)]:
        length = psapi.GetModuleFileNameExW(process, module, buffer, len(buffer))
        if length:
            paths.append(buffer.value[:length])
    return sorted(set(paths))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--cache", required=True)
    parser.add_argument("--package", action="append", default=[],
                        help="directory to put first on sys.path (a build tree's python/; repeatable)")
    parser.add_argument("--usd", action="store_true")
    parser.add_argument("--denoise", action="store_true", help="also a denoised render (OIDN's CPU device)")
    parser.add_argument("--scene-plugins", action="store_true",
                        help="with --usd, also a pbrt-v4 and a Mitsuba 3 scene through their USD plugins")
    parser.add_argument("--file-formats", action="store_true",
                        help="with --scene-plugins: also glTF and OBJ scenes through their USD plugins")
    parser.add_argument("--preload", action="append", default=[],
                        help="a library to load before prismrt (repeatable)")
    args = parser.parse_args()
    for directory in reversed(args.package):
        sys.path.insert(0, directory)
    os.makedirs(args.out, exist_ok=True)

    import numpy as np
    if args.preload:
        import ctypes
        import importlib
        # Python's own modules first: they may link libz, libexpat or libzstd.
        for module in ("zlib", "pyexpat", "bz2", "lzma", "_zstd"):
            try:
                importlib.import_module(module)
            except ImportError:
                pass
        for library in args.preload:
            ctypes.CDLL(library)
    import prismrt as prism
    summary = {"prismrt": os.path.dirname(prism.__file__), "version": prism.__version__,
               "default_cache_directory": str(prism.default_cache_directory()),
               "modules_after_import": loaded_modules(), "files": []}

    def write(name, renderer, result):
        exr = os.path.join(args.out, f"{name}.exr")
        problems = result.write(exr, renderer._native)
        assert problems == [], problems
        pixels = np.asarray(result.aovs["color"])
        assert np.isfinite(pixels).all() and pixels.max() > 0, f"{name}: empty image"
        np.save(os.path.join(args.out, f"{name}.npy"), pixels)
        summary["files"].append(name)

    renderer = prism.Renderer(disable_vulkan=True, cache_directory=args.cache)

    # A scene from arrays (a polygon quad, a triangle list, spheres) and a
    # textured glTF file (its MaterialX material compiles through MDL).
    scene = renderer.create_scene()
    points = np.array([[-1, -1, 0], [1, -1, 0], [1, 1, 0], [-1, 1, 0]], np.float32)
    scene.add_material(diffuse=(0.8, 0.1, 0.1), name="red")
    scene.add_material(diffuse=(0.2, 0.6, 0.3), name="green")
    scene.add_mesh(points, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="quad")
    scene.add_instance("quad", transform=prism.translate(-2.1, 0, 0), materials=["red"], name="left")
    triangles = np.array([[0, -1, 0.5], [1, 1, 0.5], [-1, 1, 0.5]], np.float32)
    scene.add_mesh(triangles, indices=np.array([[0, 1, 2]], np.int32), name="triangle")
    scene.add_instance("triangle", transform=prism.translate(2.1, 0, 0), materials=["green"], name="right")
    scene.add_spheres(np.array([[0, 0, 0]], np.float32), np.array([0.4], np.float32), name="ball")
    scene.add_instance("ball", transform=prism.translate(0, -1.4, 0.6), materials=["red"], name="ball_instance")
    prism.gltf.load(scene, os.path.join(args.source, "tests/gltf/textured.gltf"), name="textured")
    scene.add_environment(color=(0.25, 0.5, 0.75), name="sky")
    scene.add_light("sphere", transform=prism.translate(0, 0, 3), intensity=10, name="key")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 6), focal_length=20, near_clip=0.1, far_clip=100,
                     name="camera")
    commit = scene.commit()
    errors = [d.message for d in scene.diagnostics() if str(d.level).endswith("Error")]
    assert not errors, errors   # a material that fails to compile would render magenta
    session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=96, height=64,
                                      camera="camera", samples=16, adaptive_threshold=0.0, seed=7)
    write("arrays_gltf", renderer, session.render())
    summary["materials_compiled"] = commit.materials_compiled
    capabilities = renderer.capabilities()
    summary["denoising"] = capabilities.denoising
    summary["denoising_note"] = capabilities.denoising_note
    if not capabilities.denoising:
        # A session that asks for denoising fails with the reason and the pip hint.
        try:
            renderer.create_session(scene, device="cpu", allow_fallback=False, width=96, height=64,
                                    camera="camera", samples=1, denoise=True, aovs=["color"]).render()
            summary["denoise_error"] = ""
        except prism.UnsupportedError as error:
            summary["denoise_error"] = str(error)
    if args.denoise:
        # OIDN's CPU device (delay-loaded by prism.dll, weakly linked by libprism.dylib).
        session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=96, height=64,
                                          camera="camera", samples=16, adaptive_threshold=0.0, seed=7,
                                          denoise=True, aovs=["color", "denoised"])
        result = session.render()
        assert result.denoiser, "no denoiser ran"
        denoised = np.asarray(result.aovs["denoised"])
        assert np.isfinite(denoised).all() and denoised.max() > 0, "empty denoised image"
        np.save(os.path.join(args.out, "arrays_gltf_denoised.npy"), denoised)
        summary["files"].append("arrays_gltf_denoised")
        summary["denoiser"] = result.denoiser

    # A textured OBJ file: its MTL materials become MaterialX (open_pbr_surface)
    # compiled through MDL, with image maps read relative to the file.
    scene = renderer.create_scene()
    prism.obj.load(scene, os.path.join(args.source, "tests/obj/textured.obj"), name="textured_obj")
    scene.add_environment(color=(0.25, 0.5, 0.75), name="sky")
    scene.add_light("sphere", transform=prism.translate(0, 0, 3), intensity=10, name="key")
    scene.add_camera(camera_to_world=prism.translate(0, 0, 6), focal_length=20, near_clip=0.1, far_clip=100,
                     name="camera")
    scene.commit()
    errors = [d.message for d in scene.diagnostics() if str(d.level).endswith("Error")]
    assert not errors, errors
    session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=48, height=48,
                                      camera="camera", samples=8, adaptive_threshold=0.0, seed=13)
    write("obj", renderer, session.render())

    if args.usd:
        import prismrt.usd as usd
        summary["modules_before_usd"] = summary["modules_after_import"]
        scene = renderer.create_scene()
        loaded = usd.load(scene, os.path.join(args.source, "assets/scenes/CornellBox.usda"),
                          included_purposes=["default"])
        assert loaded.renderable_placements > 0 and "/World/Camera" in loaded.cameras
        scene.commit()
        errors = [d.message for d in scene.diagnostics() if str(d.level).endswith("Error")]
        assert not errors, errors
        session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=48, height=48,
                                          camera="/World/Camera", samples=8, adaptive_threshold=0.0, seed=3)
        write("cornell_usd", renderer, session.render())
        # The built-in material preview (its shaderball stage ships in the package).
        preview = prism.preview_material(os.path.join(args.source, "assets/materials/standard_surface_marble_solid.mtlx"),
                                         renderer=renderer, device="cpu", width=48, height=48, samples=8,
                                         adaptive_threshold=0.0, seed=5)
        write("material_preview", renderer, preview)

    if args.usd and args.scene_plugins:
        # pbrt-v4 and Mitsuba 3 scenes: USD opens them through the scene
        # plugins (file formats), found without PXR_PLUGINPATH_NAME.
        fixtures = os.path.join(args.source, "tests/hydra/fixtures/scene_plugins")
        for name, file, camera in (("scene_plugin_pbrt", "small.pbrt", "/Scene/Cameras/Camera"),
                                   ("scene_plugin_mitsuba", "small_mitsuba.xml", "/Scene/Cameras/Main")):
            scene = renderer.create_scene()
            loaded = usd.load(scene, os.path.join(fixtures, file))
            assert loaded.renderable_placements > 0, f"{file}: no geometry"
            assert camera in loaded.cameras, (file, sorted(loaded.cameras))
            scene.commit()
            errors = [d.message for d in scene.diagnostics() if str(d.level).endswith("Error")]
            assert not errors, (file, errors)
            session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=48, height=48,
                                              camera=camera, samples=8, adaptive_threshold=0.0, seed=11)
            write(name, renderer, session.render())

        # prismrt.usd opens glTF and OBJ files through the plugins, whatever prism.gltf.load and prism.obj.load use.
        for name, file in (("scene_plugin_gltf", "tests/gltf/textured.gltf"),
                           ("scene_plugin_obj", "tests/obj/textured.obj")) if args.file_formats else ():
            scene = renderer.create_scene()
            assert usd.load(scene, os.path.join(args.source, file)).renderable_placements > 0, f"{file}: no geometry"
            scene.add_environment(color=(0.25, 0.5, 0.75), name="sky")
            scene.add_camera(camera_to_world=prism.translate(0, 0, 6), focal_length=20, near_clip=0.1,
                             far_clip=100, name="camera")
            scene.commit()
            errors = [d.message for d in scene.diagnostics() if str(d.level).endswith("Error")]
            assert not errors, (file, errors)
            session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=48, height=48,
                                              camera="camera", samples=8, adaptive_threshold=0.0, seed=17)
            write(name, renderer, session.render())

        # An infinite light with an .exr map, which the pbrt plugin reads
        # through Hio's OpenEXR reader (a USD plug-in the wheel carries): a
        # square render of the arrays scene as the map. Without the reader
        # the plugin puts a uniform white dome in its place.
        scene = renderer.create_scene()
        scene.add_material(diffuse=(0.8, 0.1, 0.1), name="red")
        scene.add_spheres(np.array([[0, 0, 0]], np.float32), np.array([1.0], np.float32), name="ball")
        scene.add_instance("ball", materials=["red"], name="ball_instance")
        scene.add_environment(color=(0.25, 0.5, 0.75), name="sky")
        scene.add_camera(camera_to_world=prism.translate(0, 0, 4), focal_length=20, near_clip=0.1,
                         far_clip=100, name="camera")
        scene.commit()
        session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=16, height=16,
                                          camera="camera", samples=4, adaptive_threshold=0.0, seed=13)
        assert session.render().write(os.path.join(args.out, "dome.exr"), renderer._native, layers=["color"]) == []
        with open(os.path.join(fixtures, "small.pbrt"), encoding="utf-8") as source:
            text = source.read()
        uniform = 'LightSource "infinite" "rgb L" [ 0.6 0.7 0.9 ]'
        assert uniform in text
        renders = {}
        for name, image in (("scene_plugin_pbrt_exr_dome", "dome.exr"), ("missing", "missing.exr")):
            path = os.path.join(args.out, f"{name}.pbrt")
            with open(path, "w", encoding="utf-8") as scene_file:
                scene_file.write(text.replace(uniform, f'LightSource "infinite" "string filename" "{image}"'))
            scene = renderer.create_scene()
            assert usd.load(scene, path).renderable_placements > 0, path
            scene.commit()
            session = renderer.create_session(scene, device="cpu", allow_fallback=False, width=32, height=32,
                                              camera="/Scene/Cameras/Camera", samples=4, adaptive_threshold=0.0,
                                              seed=11)
            result = session.render()
            renders[name] = np.asarray(result.aovs["color"])
            if name != "missing":
                write(name, renderer, result)
        assert not np.array_equal(renders["scene_plugin_pbrt_exr_dome"], renders["missing"]), \
            "the .exr dome was not read (a uniform white dome stands in for it)"

    summary["modules_after_render"] = loaded_modules()
    print("WHEEL_RENDER " + json.dumps(summary))
    sys.stdout.flush()
    return 0


if __name__ == "__main__":
    sys.exit(main())
