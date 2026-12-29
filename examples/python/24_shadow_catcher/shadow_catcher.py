"""Render objects with their shadow on a transparent background and lay them over a picture.

    python shadow_catcher.py
"""

import argparse

import numpy as np
import prismrt as prism

parser = argparse.ArgumentParser()
parser.add_argument("--width", type=int, default=480)
parser.add_argument("--height", type=int, default=300)
parser.add_argument("--spp", type=int, default=128)
parser.add_argument("--device", default="cpu", help="cpu, vulkan, metal or auto")
parser.add_argument("--output", default="composite.png")
args = parser.parse_args()

EYE, TARGET, FOV = np.array([0.0, 2.4, 6.0]), np.array([0.0, 0.55, 0.0]), 32


def make_picture(width, height):
    """The picture to put the objects on: a tiled floor in front of a wall, seen
    by the camera of the render. With a photo, set the camera to match it instead."""
    forward = (TARGET - EYE) / np.linalg.norm(TARGET - EYE)
    right = np.cross(forward, (0, 1, 0))
    right /= np.linalg.norm(right)
    up = np.cross(right, forward)
    half = np.tan(np.radians(FOV) / 2)
    row, column = np.mgrid[0:height, 0:width] + 0.5
    v = half * (1 - 2 * row / height)
    u = half * (2 * column / width - 1) * width / height
    ray = forward + u[..., None] * right + v[..., None] * up
    # Where each ray meets the floor (y = 0) or the wall (z = -4), whichever is nearer.
    wall = (-4 - EYE[2]) / ray[..., 2]
    floor = np.where(ray[..., 1] < 0, -EYE[1] / np.minimum(ray[..., 1], -1e-6), np.inf)
    hit = EYE + np.minimum(wall, floor)[..., None] * ray
    tiles = np.floor(hit[..., 0] / 0.8) + np.floor(hit[..., 2] / 0.8)
    picture = np.where((tiles % 2 == 0)[..., None], (0.45, 0.36, 0.26), (0.20, 0.15, 0.11))
    picture = np.where((wall < floor)[..., None], (0.22, 0.32, 0.34), picture)
    return picture.astype(np.float32)


def torus(big=0.62, small=0.24, n=96, m=48):
    """Points, quads and smooth normals of a ring that lies on the floor."""
    a, b = np.meshgrid(np.arange(n), np.arange(m), indexing="ij")
    s, t = 2 * np.pi * a / n, 2 * np.pi * b / m
    normals = np.stack([np.cos(s) * np.cos(t), np.sin(t), np.sin(s) * np.cos(t)], -1).reshape(-1, 3)
    centers = np.stack([big * np.cos(s), np.full(s.shape, small), big * np.sin(s)], -1).reshape(-1, 3)
    a1, b1 = (a + 1) % n, (b + 1) % m
    quads = np.stack([a * m + b, a * m + b1, a1 * m + b1, a1 * m + b], -1).reshape(-1)
    return (centers + small * normals).astype(np.float32), quads.astype(np.int32), normals.astype(np.float32)


renderer = prism.Renderer()
scene = renderer.create_scene()

points, quads, normals = torus()
scene.add_mesh(points, indices=quads, counts=np.full(len(quads) // 4, 4, np.int32), normals=normals, name="ring")
scene.add_spheres(np.array([[0, 0.75, 0]], np.float32), np.array([0.75], np.float32), name="ball")
scene.add_material(diffuse=(0.75, 0.10, 0.05), name="red")
scene.add_material(diffuse=(0.85, 0.55, 0.08), name="yellow")
scene.add_instance("ball", prism.translate(-0.8, 0, -0.3), ["red"], name="ball_instance")
scene.add_instance("ring", prism.translate(0.85, 0, 0.5), ["yellow"], name="ring_instance")

# The shadow catcher: the camera sees only the shadow on it. Its colour, about
# that of the tiles, still lights the objects from below.
floor = np.array([[-20, 0, -20], [-20, 0, 20], [20, 0, 20], [20, 0, -20]], np.float32)
scene.add_mesh(floor, indices=np.array([0, 1, 2, 3], np.int32), counts=np.array([4], np.int32), name="floor")
scene.add_material(diffuse=(0.33, 0.26, 0.19), name="tiles")
scene.add_instance("floor", materials=["tiles"], shadow_catcher=True, name="floor_instance")

scene.add_light("rect", width=1.5, height=1.5, intensity=60, transform=prism.look_at((-4.5, 5, -1.5), (0, 0, 0)))
scene.add_environment(color=(0.35, 0.38, 0.42))
scene.add_camera(prism.Camera.look_at(EYE, TARGET, vertical_fov=FOV), name="main")

# The camera does not see the sky, so alpha is 0 where there is no object and no shadow.
result = prism.render(scene, "main", width=args.width, height=args.height, device=args.device, samples=args.spp,
                      seed=1, dome_camera_visibility=False)
image = np.asarray(result.aovs["color"])
color, alpha = image[..., :3], image[..., 3:]

# The "over" operation. The colour is linear and already multiplied by alpha.
picture = make_picture(args.width, args.height)
composite = color + (1 - alpha) * picture

prism.io.write(args.output, prism.Image(composite), renderer)
prism.io.write("objects.png", result.aovs["color"])  # with alpha, to lay over a picture in another program
print(f"wrote {args.output} and objects.png in {result.render_seconds:.2f} s")
