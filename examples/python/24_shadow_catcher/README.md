# Shadow catcher

Renders two objects with their shadow on a transparent background, and lays them over a picture. The script makes the picture itself, a tiled floor in front of a wall.

![A red ball and a yellow ring with their shadows on a tiled floor](composite.jpg)

*Rendered on the CPU at 1920 × 1200 with 512 samples per pixel, not denoised.*

The floor under the objects is a shadow catcher: the camera sees only the shadow on it, as alpha.

```python
scene.add_instance("floor", materials=["tiles"], shadow_catcher=True)
result = prism.render(scene, "main", dome_camera_visibility=False)

image = np.asarray(result.aovs["color"])
color, alpha = image[..., :3], image[..., 3:]
composite = color + (1 - alpha) * picture
```

## Run

Set up Python as the [examples README](../README.md#set-up) describes. From the repository root:

```
python examples/python/24_shadow_catcher/shadow_catcher.py
```

| Option | Default | Meaning |
| --- | --- | --- |
| `--width`, `--height` | 480, 300 | Image size |
| `--spp` | 128 | Samples per pixel |
| `--device` | `cpu` | `cpu`, `vulkan`, `metal` or `auto` |
| `--output` | `composite.png` | The picture with the objects |

It writes `composite.png`, and `objects.png` with the objects and their shadow alone, on a transparent background.

## Points to note

- The colour is linear and already multiplied by alpha, so the composite does not multiply it again. The picture must be linear too: convert the sRGB values of a photo first.
- The picture and the render must show the floor from the same place. The script draws the tiles with the render's camera. For a photo, set the camera to match the photo.
- `dome_camera_visibility=False` hides the sky from the camera. It still lights the objects.
- The catcher's own colour does not show, but it lights the objects from below. Give it about the colour of the floor in the picture.

## See also

- [Shadow catcher](../../../docs/shadow_catcher.md)
- [21_studio_backdrop](../21_studio_backdrop/)
- [02_scene_from_numpy](../02_scene_from_numpy/)
