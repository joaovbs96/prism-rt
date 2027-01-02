"""The Hydra delegate renders a scene's prims the same in every process.

Renders a scene's render products with prism_hydra_render in several fresh
processes and compares their PrimId layers up to a renumbering. The layer holds
the render index's prim ids, which Hydra assigns in the order the host inserts
the prims; for native instances that order follows the stage's prototype
numbering and changes between loads, so only the partition of the pixels into
prims must be the same.

usage: prim_id_fresh_process.py <prism_hydra_render> <prism_compare_images> <scene.usda> <product.exr> [runs]
"""
import os
import pathlib
import subprocess
import sys
import tempfile

render = pathlib.Path(sys.argv[1]).resolve()
compare = pathlib.Path(sys.argv[2]).resolve()
scene = pathlib.Path(sys.argv[3]).resolve()
product = sys.argv[4]
runs = int(sys.argv[5]) if len(sys.argv) > 5 else 3
with tempfile.TemporaryDirectory(prefix="prism-prim-ids-") as work:
    env = os.environ.copy()
    env["PRISM_CACHE_DIR"] = os.path.join(work, "cache")
    images = []
    for run in range(runs):
        output = pathlib.Path(work) / f"run{run}"
        result = subprocess.run([str(render), str(scene), "--render-settings", "default", str(output),
                                 "--seed", "0", "--adaptive-threshold", "0"],
                                env=env, text=True, capture_output=True)
        if result.returncode:
            raise RuntimeError(f"run {run} failed ({result.returncode}):\n" + result.stdout + result.stderr)
        images.append(output / product)
    for run in range(1, runs):
        result = subprocess.run([str(compare), str(images[0]), str(images[run]), "--exact", "--layer", "PrimId", "--relabel"],
                                text=True, capture_output=True)
        if result.returncode:
            raise SystemExit(f"run {run}'s prim ids differ from run 0's:\n" + result.stdout + result.stderr)
    print(f"{runs} runs: the same prims in every pixel")
