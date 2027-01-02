"""Render in the background, with progress, previews and a time limit.

    python progressive_preview.py assets/scenes/InOneWeekend.usda --budget 30
"""

import argparse
import pathlib
import time

import prismrt as prism

parser = argparse.ArgumentParser()
parser.add_argument("scene")
parser.add_argument("--camera", default=None)
parser.add_argument("--width", type=int, default=960)
parser.add_argument("--height", type=int, default=540)
parser.add_argument("--spp", type=int, default=1024, help="maximum samples per pixel")
parser.add_argument("--threshold", type=float, default=0.01, help="adaptive sampling noise threshold")
parser.add_argument("--budget", type=float, default=60.0, help="seconds before stopping")
parser.add_argument("--preview-every", type=float, default=5.0, help="seconds between preview images")
parser.add_argument("--device", default="cpu", help="cpu, vulkan, metal or auto")
parser.add_argument("--frames", default=None, help="folder for a numbered copy of every preview")
args = parser.parse_args()

renderer = prism.Renderer()
renderer.prepare_device(args.device)      # a GPU then compiles shaders while the scene loads
scene = renderer.create_scene()
loaded = prism.usd.load(scene, args.scene)


# Keep callbacks short: they run on another thread and hold the Python lock.
def on_commit(p: prism.ProgressInfo) -> bool:
    print(f"\rloading: {p.phase} {p.fraction:5.1%} {p.detail[:50]:50}", end="", flush=True)
    return True


scene.commit(on_commit)
print()

# With adaptive sampling, `samples` is the maximum for a pixel. A pixel stops when its noise is
# below `adaptive_threshold`.
session = renderer.create_session(scene, device=args.device, width=args.width, height=args.height,
                                  camera=args.camera or next(iter(loaded.cameras)), samples=args.spp,
                                  adaptive_threshold=args.threshold, seed=1)


# Called after each pass.
def on_progress(p: prism.ProgressInfo) -> bool:
    eta = "?" if p.estimated_seconds_remaining < 0 else f"{p.estimated_seconds_remaining:5.1f} s"
    print(f"\r{p.samples:7.1f}/{p.target_samples} spp  {p.fraction:6.1%}  "
          f"{p.samples_per_second / 1e6:6.2f} M samples/s  active {p.active_fraction:5.1%}  ETA {eta}   ", end="", flush=True)
    return True                                            # False would cancel


frames = pathlib.Path(args.frames) if args.frames else None
if frames:
    frames.mkdir(parents=True, exist_ok=True)

# `with session:` stops the render at the end of the block, also after Ctrl-C.
with session:
    # start() returns at once. render() would wait for the result.
    session.start(on_progress)
    started = last_preview = time.monotonic()
    frame_count = 0
    while True:
        # Waits up to 0.25 s, or less for frequent previews. Ctrl-C is raised here.
        status = session.wait(min(0.25, args.preview_every))
        if status.state != prism.SessionState.Running:       # Converged, Cancelled, ...
            break
        now = time.monotonic()
        if now - last_preview >= args.preview_every:
            preview = session.aov("color")                   # copy of the last finished pass
            prism.io.write("preview.png", preview)
            if frames and status.samples > 0:                # the sample count goes in the name
                prism.io.write(frames / f"preview_{frame_count:04d}_{round(status.samples)}spp.png", preview)
                frame_count += 1
            last_preview = now
        if now - started >= args.budget:
            session.cancel()                                 # keeps the samples
            status = session.wait()
            break
print()
print(f"{status.state.name} after {status.elapsed_seconds:.1f} s with {status.samples} samples per pixel")
# The image stays readable after cancel().
prism.io.write("final.exr", session.aov("color"))
prism.io.write("final.png", session.aov("color"))
