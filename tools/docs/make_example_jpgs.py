"""Write the small JPGs that the example READMEs show, from the full-size renders.

The example scripts write full-size PNGs. The site shows those from the images
repository (fetched into docs/images/ by tools/docs/fetch_images.py); the READMEs
in examples/python/ show a JPG at most 1280 pixels wide, so that the code
repository stays small. This script makes those JPGs: it scales each image in
linear 16-bit precision, adds triangular dither before rounding to 8 bits (no
banding in the gradients) and writes quality 95 with 4:4:4 chroma.

It is a documentation tool: it needs Pillow and NumPy (pip install pillow numpy).
From the repository root, after fetch_images.py:

    python tools/docs/make_example_jpgs.py
    python tools/docs/make_example_jpgs.py --source <folder with examples/python/...>

The list below names the images; a README refers to the .jpg next to it.
"""

import argparse
import pathlib
import sys

try:
    import numpy as np
    from PIL import Image
except ImportError:
    sys.exit("make_example_jpgs.py needs Pillow and NumPy: pip install pillow numpy")

ROOT = pathlib.Path(__file__).resolve().parents[2]
MAX_WIDTH = 1280

# Full-size renders, relative to examples/python/, whose README copy is a JPG.
IMAGES = [
    "01_quickstart_usd/quickstart.png",
    "02_scene_from_numpy/procedural.png",
    "03_turntable/turntable_002.png",
    "04_parameter_sweep/sweep.png",
    "05_progressive_preview/final.png",
    "07_scene_from_dict/from_dict.png",
    "08_synthetic_dataset/dataset/00000.png",
    "08_synthetic_dataset/dataset/00002.png",
    "08_synthetic_dataset/dataset/00004.png",
    "09_usd_unsaved_edits/usd_before.png",
    "09_usd_unsaved_edits/usd_after.png",
    "13_light_mixer/light_mixer.png",
    "14_fit_by_rendering/fit.png",
    "15_nerf_dataset/nerf_dataset/images/0004.png",
    "16_data_plots/scatter.png",
    "16_data_plots/surface.png",
    "18_click_to_focus/rack_focus.png",
    "19_denoise_budget/denoise_budget.png",
    "20_simulation_motion_blur/bounce/frame_0003.png",
    "22_procedural_hair/hair.png",
    "23_volumes/volumes.png",
    "24_shadow_catcher/composite.png",
]


def srgb_to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(c):
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1 / 2.4) - 0.055)


def shrink(image, width, rng):
    """image scaled to width (never up), dithered to 8-bit RGB."""
    if image.mode == "RGBA" and image.getchannel("A").getextrema()[0] < 255:
        sys.exit("a render with transparent pixels: a JPG cannot keep them")
    rgb = np.asarray(image.convert("RGB"), dtype=np.float32) / 255.0
    w, h = image.size
    if width < w:
        height = max(1, round(h * width / w))
        linear = srgb_to_linear(rgb)
        channels = [np.asarray(Image.fromarray(linear[..., k], mode="F").resize((width, height), Image.LANCZOS))
                    for k in range(3)]
        rgb = linear_to_srgb(np.stack(channels, axis=-1))
    noise = rng.random(rgb.shape, dtype=np.float32) - rng.random(rgb.shape, dtype=np.float32)
    out = np.clip(np.floor(rgb * 255.0 + 0.5 + noise), 0, 255).astype(np.uint8)
    return Image.fromarray(out, mode="RGB")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--source", type=pathlib.Path, default=ROOT / "docs" / "images",
                        help="folder that holds examples/python/ with the full-size renders "
                             "(default: docs/images, the fetched images repository)")
    parser.add_argument("--dest", type=pathlib.Path, default=ROOT / "examples" / "python",
                        help="examples folder to write the JPGs into (default: examples/python)")
    args = parser.parse_args()
    rng = np.random.default_rng(0)  # the same dither every run: unchanged images give unchanged files
    for rel in IMAGES:
        src = args.source / "examples" / "python" / rel
        if not src.is_file():
            sys.exit("missing full-size image: %s" % src)
        with Image.open(src) as image:
            image.load()
            small = shrink(image, min(MAX_WIDTH, image.width), rng)
        dst = (args.dest / rel).with_suffix(".jpg")
        dst.parent.mkdir(parents=True, exist_ok=True)
        small.save(dst, "JPEG", quality=95, subsampling=0, optimize=True)
        print("%s  %dx%d  %d KB" % (dst.relative_to(args.dest).as_posix(), small.width, small.height,
                                    dst.stat().st_size // 1024))


if __name__ == "__main__":
    main()
