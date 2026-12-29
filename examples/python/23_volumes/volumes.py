"""Fill a room with fog from a NumPy density grid and light it through slats.

    python volumes.py
"""

import argparse

import numpy as np
import prismrt as prism

parser = argparse.ArgumentParser()
parser.add_argument("--width", type=int, default=480)
parser.add_argument("--height", type=int, default=300)
parser.add_argument("--spp", type=int, default=256)
parser.add_argument("--voxels", type=int, default=96, help="voxels along the fog's longest side")
parser.add_argument("--density", type=float, default=1.0, help="multiplies the fog's density")
parser.add_argument("--device", default="cpu", help="cpu, vulkan, metal or auto")
parser.add_argument("--output", default="volumes.png")
args = parser.parse_args()

rng = np.random.default_rng(5)


def noise(shape, cells):
    """Smooth random values from 0 to 1, with `cells` random cells along each axis."""
    values = rng.random([c + 1 for c in cells])
    for axis, (size, count) in enumerate(zip(shape, cells)):
        t = np.linspace(0, count, size, endpoint=False)
        i = t.astype(int)
        f = (t - i) ** 2 * (3 - 2 * (t - i))
        f = f.reshape([-1 if a == axis else 1 for a in range(3)])
        values = values.take(i, axis) * (1 - f) + values.take(i + 1, axis) * f
    return values


# The fog fills a box. A grid has the shape (z, y, x).
low, high = np.array([-3.0, 0.0, -2.0]), np.array([3.0, 3.0, 2.0])
size = high - low
step = size.max() / (args.voxels - 1)
nx, ny, nz = np.ceil(size / step).astype(int) + 1
shape = (nz, ny, nx)
# Four sizes of noise, each half as strong as the one before: wisps with fine detail.
wisps = sum(noise(shape, (2 * 2**k, 2 * 2**k, 3 * 2**k)) / 2**k for k in range(4)) / 1.875
density = np.clip((wisps - 0.38) * 4, 0.05, 1)
# Thicker near the floor, and 0 at the sides and the top, so that the box does not show.
z, y, x = np.meshgrid(*(np.linspace(0, 1, n) for n in shape), indexing="ij")
fade = np.clip(6 * np.minimum(x, 1 - x), 0, 1) * np.clip(6 * np.minimum(z, 1 - z), 0, 1)
density = (density * (1 - 0.6 * y) * fade * np.clip(5 * (1 - y), 0, 1)).astype(np.float32)

renderer = prism.Renderer()
if not renderer.capabilities().volumes:
    raise SystemExit("this build reads no volume grids")
scene = renderer.create_scene()

# Voxel (i, j, k) sits at the point (i, j, k): scale the grid to the box, then move it.
scene.add_volume(values=density, index_to_object=prism.scale(step) @ prism.translate(*low),
                 extinction=(0.5 * args.density,) * 3,  # light lost per unit of length where the density is 1
                 albedo=(0.92, 0.94, 0.97),             # the part of it that is scattered; the rest is absorbed
                 anisotropy=0.3,                        # above 0: scattered mostly forward
                 name="fog")
scene.add_instance("fog", name="fog_instance")

# The floor, a wall, a ball, and slats between the light and the fog.
quad = np.array([[-0.5, 0, -0.5], [-0.5, 0, 0.5], [0.5, 0, 0.5], [0.5, 0, -0.5]], np.float32)
scene.add_mesh(quad, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="quad")
scene.add_material(diffuse=(0.18, 0.17, 0.16), name="stone")
scene.add_instance("quad", prism.scale(40), ["stone"], name="floor")
scene.add_instance("quad", prism.scale(40) @ prism.rotate((1, 0, 0), 90) @ prism.translate(0, 0, -3), ["stone"],
                   name="wall")
scene.add_material(diffuse=(0.7, 0.12, 0.06), name="red")
scene.add_spheres(np.array([[0.7, 0.55, 0.0]], np.float32), np.array([0.55], np.float32), name="ball")
scene.add_instance("ball", materials=["red"], name="ball_instance")

light = np.array([-5.0, 5.0, -1.0])
target = np.array([0.4, 0.4, 0.0])
# look_at turns -Z to the target. The quad lies in XZ, so turn it up first.
to_slats = prism.look_at(light + 0.18 * (target - light), target)
for i in range(7):
    scene.add_instance("quad", prism.scale((4, 1, 0.115)) @ prism.rotate((1, 0, 0), 90)
                       @ prism.translate(0, 0.215 * (i - 3), 0) @ to_slats, ["stone"], name=f"slat_{i}")

# A small light gives sharp beams, and the shaping makes it a spot light. The faint blue sky fills the shadows.
scene.add_light("sphere", radius=0.03, intensity=1500, normalize=True, color=(1.0, 0.86, 0.68),
                transform=prism.look_at(light, target),
                shaping=prism.LightShaping(cone_angle=26, cone_softness=0.2), name="spot")
scene.add_environment(color=(0.012, 0.018, 0.03))
scene.add_camera(prism.Camera.look_at((0.5, 1.7, 8.0), (0.1, 1.15, 0), vertical_fov=28), name="main")

result = prism.render(scene, "main", width=args.width, height=args.height, device=args.device, samples=args.spp, seed=1)
prism.io.write(args.output, result.aovs["color"])
print(f"wrote {args.output} in {result.render_seconds:.2f} s")
