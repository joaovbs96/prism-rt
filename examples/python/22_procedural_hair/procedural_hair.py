"""Grow a patch of hair as BasisCurves from NumPy arrays and render it.

    python procedural_hair.py
"""

import argparse

import numpy as np
import prismrt as prism

parser = argparse.ArgumentParser()
parser.add_argument("--width", type=int, default=640)
parser.add_argument("--height", type=int, default=400)
parser.add_argument("--spp", type=int, default=64)
parser.add_argument("--strands", type=int, default=2000)
parser.add_argument("--output", default="hair.png")
args = parser.parse_args()

rng = np.random.default_rng(3)
renderer = prism.Renderer()
scene = renderer.create_scene()

# Each strand: 5 Catmull-Rom control points rising from a disk, bent by a
# random wind. The curve passes through its points; its ends sit on the
# first and last of them with wrap "pinned".
n, k = args.strands, 5
roots = rng.uniform(-1, 1, (n, 2)) * np.array([3.0, 1.5])
height = rng.uniform(0.8, 1.4, n)
wind = rng.normal(0.0, 0.25, (n, 2))
t = np.linspace(0.0, 1.0, k)
points = np.empty((n, k, 3), np.float32)
points[:, :, 0] = roots[:, None, 0] + wind[:, None, 0] * t**2
points[:, :, 1] = height[:, None] * t
points[:, :, 2] = roots[:, None, 1] + wind[:, None, 1] * t**2
# Widths are diameters, one per vertex: thick at the root, thin at the tip.
widths = np.tile(np.linspace(0.03, 0.005, k, dtype=np.float32), n)
scene.add_curves(points.reshape(-1, 3), np.full(n, k, np.int32), basis="catmull_rom", wrap="pinned",
                 widths=widths, widths_interpolation="vertex", name="hair")

# Curves are prototypes like meshes and spheres: instances place them.
scene.add_material(diffuse=(0.45, 0.3, 0.12), name="straw")
scene.add_instance("hair", materials=["straw"], name="patch")
scene.add_material(diffuse=(0.2, 0.2, 0.2), name="soil")
ground = np.array([[-5, 0, -4], [5, 0, -4], [5, 0, 4], [-5, 0, 4]], np.float32)
scene.add_mesh(ground, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="ground")
scene.add_instance("ground", materials=["soil"])
scene.add_light("rect", width=4, height=4, intensity=8, transform=prism.look_at((3, 5, 4), (0, 0, 0)))
scene.add_environment(color=(0.3, 0.35, 0.45))
scene.add_camera(prism.Camera.look_at((0, 2.2, 5.5), (0, 0.5, 0), vertical_fov=35), name="main")

result = prism.render(scene, "main", width=args.width, height=args.height, device="cpu", samples=args.spp, seed=1)
prism.io.write(args.output, result.aovs["color"])
print(f"wrote {args.output} in {result.render_seconds:.2f} s")
