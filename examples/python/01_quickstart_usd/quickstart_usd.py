"""Render a USD file to EXR and PNG, and read the pixels with NumPy.

    python quickstart_usd.py assets/scenes/CornellBox.usda --camera /World/Camera
"""

import argparse
from pathlib import Path

import numpy as np
import prismrt as prism

parser = argparse.ArgumentParser()
parser.add_argument("scene")
parser.add_argument("--camera", default=None, help="camera prim path (default: the first camera in the file)")
parser.add_argument("--width", type=int, default=640)
parser.add_argument("--height", type=int, default=480)
parser.add_argument("--spp", type=int, default=64)
parser.add_argument("--device", default="cpu", help="auto, cpu, vulkan or metal")
parser.add_argument("--output", default="quickstart",
                    help="output name without extension; an image extension given (.png, .exr) is dropped")
args = parser.parse_args()
# `--output out.png` writes out.exr and out.png, not out.png.exr and out.png.png.
output = Path(args.output)
if output.suffix.lower() in {".exr", ".png", ".jpg", ".jpeg", ".tif", ".tiff", ".hdr"}:
    output = output.with_suffix("")

# One renderer is enough for a program. It reads OCIO and the PRISM_* variables.
renderer = prism.Renderer()
renderer.prepare_device(args.device)      # a GPU then compiles shaders while the scene loads

# Cameras keep their USD prim path as their name.
scene = renderer.create_scene()
loaded = prism.usd.load(scene, args.scene)
print(loaded)

# commit() converts the meshes and compiles the materials. A session renders only committed edits.
commit = scene.commit()
print(f"commit: {commit.meshes} meshes, {commit.materials} materials in {commit.seconds:.1f} s")

# AOVs are extra images, rendered with the colour. "auto" selects a GPU if it can;
# session.device_note says why it did not. The seed makes the noise repeatable.
camera = args.camera or next(iter(loaded.cameras))
session = renderer.create_session(scene, device=args.device, width=args.width, height=args.height,
                                  camera=camera, aovs=["color", "albedo", "normal", "cameraDepth", "primId"],
                                  samples=args.spp, seed=1)
print(f"rendering on {session.device.name} {session.device_note}")
result = session.render()                        # waits for the result

# EXR stores every AOV with linear values. PNG stores the colour, converted for display.
prism.io.write(f"{output}.exr", result)
prism.io.write(f"{output}.png", result.aovs["color"])

# Read-only views of the images: (height, width, channels), top row first.
color = np.asarray(result.aovs["color"])[..., :3]  # linear RGBA; alpha is coverage
# "cameraDepth" is a distance. "depth" is not.
distance = np.asarray(result.aov("cameraDepth"))[..., 0]   # along the view axis, scene units
hit = np.asarray(result.aovs["primId"])[..., 0] >= 0             # -1 where no geometry was hit
print(f"{result.render_seconds:.2f} s, mean colour {color.reshape(-1, 3).mean(0)}, "
      f"{hit.mean():.0%} of pixels hit geometry, distance {distance[hit].min():.2f}..{distance[hit].max():.2f}")
