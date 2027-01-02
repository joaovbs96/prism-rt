"""The CLI's cache switches (docs/caches.md): --no-cache and PRISM_CACHE=off use
no persistent cache folder and render the same image; --clear-cache clears by
kind and refuses an unknown one; --cache-info and the cache settings (flags
over environment variables, never set by a scene); with the cache helper,
--clear-cache keeps what a running process lists and reports it.

    cache_cli_test.py <PrismRT> <prism_compare_images> <gltf fixtures dir> [<prism_cache_helper>]
"""
import os
import pathlib
import subprocess
import sys
import tempfile
import time

exe, compare, fixtures = (pathlib.Path(a).resolve() for a in sys.argv[1:4])
helper = pathlib.Path(sys.argv[4]).resolve() if len(sys.argv) > 4 else None
scene = ["--scene", str(fixtures / "textured.gltf"), "--camera-position", "0,0,5", "--camera-target", "0,0,0",
         "--vfov", "35", "--width", "48", "--height", "24", "--env", str(fixtures / "studio_env.hdr"),
         "--spp", "16", "--adaptive-threshold", "0", "--seed", "0", "--device", "cpu", "--no-progress"]


def files(root):
    # Session records and, off Windows, the flock files that serialise processes
    # (unlinking a held lock file would let a second process lock a new one) are
    # coordination state, not cached content.
    return sorted(p for p in pathlib.Path(root).rglob("*")
                  if p.is_file() and ".sessions" not in p.parts and ".locks" not in p.parts
                  and p.name not in (".prism-rt-cache.lock", ".lock", ".trim.lock", "usage.idx"))


def run(cache, args, env_extra=None, expect=0):
    env = os.environ.copy()
    env["PRISM_CACHE_DIR"] = str(cache)
    env["PRISM_DISABLE_VULKAN"] = "1"
    env.pop("PRISM_CACHE", None)
    env.update(env_extra or {})
    result = subprocess.run([str(exe), *args], env=env, text=True, capture_output=True)
    if result.returncode != expect:
        raise SystemExit(f"exit {result.returncode}, expected {expect}: {args}\n{result.stdout}\n{result.stderr}")
    return result


with tempfile.TemporaryDirectory(prefix="prism-cache-cli-") as work:
    work = pathlib.Path(work)
    on_cache, off_cache, env_cache = work / "on", work / "off", work / "env"

    run(on_cache, scene + ["--output", str(work / "on.exr")])
    cached = files(on_cache)
    assert any(p.name.endswith(".tx.exr") for p in cached), "a render with the caches on prepared no texture"
    assert any(p.parent.name == "materials" for p in cached), "the caches hold no published material source"

    # --no-cache: nothing in the cache folder, the same image, a warning, the temporary folder gone.
    # In a temporary folder of its own: other processes keep theirs in the system's.
    temporary = work / "tmp"
    temporary.mkdir()
    result = run(off_cache, scene + ["--no-cache", "--output", str(work / "off.exr")],
                 {name: str(temporary) for name in ("TMPDIR", "TMP", "TEMP")})
    assert not files(off_cache), f"--no-cache wrote to the cache folder: {files(off_cache)}"
    assert "persistent caches are off" in result.stderr, result.stderr
    assert result.stderr.count("persistent caches are off") == 1, "the warning appears once"
    left = sorted(p.name for p in (temporary / "PrismRT-nocache").iterdir())
    assert not left, f"the temporary cache folder was left behind: {left}"
    subprocess.run([str(compare), str(work / "on.exr"), str(work / "off.exr"), "--exact"], check=True)

    # PRISM_CACHE=off is the same; the cache folder may not even exist.
    result = run(env_cache, scene + ["--output", str(work / "env.exr")], {"PRISM_CACHE": "off"})
    assert not files(env_cache), f"PRISM_CACHE=off wrote to the cache folder: {files(env_cache)}"
    assert "persistent caches are off" in result.stderr
    subprocess.run([str(compare), str(work / "on.exr"), str(work / "env.exr"), "--exact"], check=True)

    # The settings: --cache-info shows them, flags win over environment variables.
    result = run(on_cache, ["--cache-info"], {"PRISM_DISK_CACHE_GB": "3", "PRISM_CACHE_MAX_AGE_DAYS": "7"})
    assert "budget 3.0 GiB" in result.stdout and "maximum age 7 days" in result.stdout, result.stdout
    result = run(on_cache, ["--cache-info", "--cache-budget-gb", "5", "--cache-max-age-days", "9"],
                 {"PRISM_DISK_CACHE_GB": "3", "PRISM_CACHE_MAX_AGE_DAYS": "7"})
    assert "budget 5.0 GiB" in result.stdout and "maximum age 9 days" in result.stdout, result.stdout
    result = run(on_cache, ["--cache-info", "--shader-cache-budget-gb", "1.5", "--shader-cache-max-age-days", "0"])
    assert "budget 1.5 GiB" in result.stdout and "maximum age no age limit" in result.stdout, result.stdout
    run(on_cache, ["--cache-info", "--cache-budget-gb", "abc"], expect=1)
    run(on_cache, ["--cache-trim"])

    # A cache folder the user chose may hold files of theirs, also under names
    # an older cache layout used: trimming and clearing keep every one.
    chosen = work / "chosen"
    planted = [chosen / name for name in ("materials/notes.txt", "report/q3.pdf", "holiday.tx.exr")]
    for path in planted:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("mine")
    for command in (["--cache-trim"], ["--clear-cache", "all"]):
        run(chosen, command)
        gone = [str(p) for p in planted if not p.exists()]
        assert not gone, f"{command} removed the user's files: {gone}"

    # --clear-cache refuses an unknown kind. Clearing itself works on the versioned stores.
    run(on_cache, ["--clear-cache", "bogus"], expect=1)
    run(on_cache, ["--clear-cache", "all", "--scene", "x"], expect=1)
    if (on_cache / "v2").exists():
        run(on_cache, ["--clear-cache", "textures"])
        after = files(on_cache)
        assert not any(p.name.endswith((".tx.exr", ".gpu")) for p in after), "textures were not cleared"
        assert any(p.parent.name == "materials" for p in after), "clearing textures removed the materials"
        run(on_cache, ["--clear-cache", "shaders"])
        assert any(p.parent.name == "materials" for p in files(on_cache)), "clearing shaders removed the materials"
        run(on_cache, ["--clear-cache", "materials"])
        assert not [p for p in files(on_cache) if p.parent.name == "materials"], "materials were not cleared"
        run(on_cache, scene + ["--output", str(work / "again.exr")])
        run(on_cache, ["--clear-cache"])
        assert not files(on_cache), f"--clear-cache left {files(on_cache)}"

    # A cold render after clearing is the same image.
    run(on_cache, scene + ["--output", str(work / "cleared.exr")])
    subprocess.run([str(compare), str(work / "on.exr"), str(work / "cleared.exr"), "--exact"], check=True)

    # --clear-cache with another process using a texture: that file stays and
    # the process is named; once it ends, clearing removes the file.
    if helper is not None:
        store = on_cache / "v2"
        textures = sorted(p for p in store.glob("*.tx.exr"))
        assert textures, "no prepared texture to hold"
        held = textures[0].name
        ready, stop = work / "helper.ready", work / "helper.stop"
        env = os.environ.copy()
        env["PRISM_CACHE_DIR"] = str(on_cache)
        process = subprocess.Popen([str(helper), str(store), str(ready), str(stop), held], env=env)
        try:
            deadline = time.monotonic() + 60
            while not ready.exists() and time.monotonic() < deadline:
                time.sleep(0.05)
            assert ready.exists(), "the helper did not list its entry"
            helper_pid = ready.read_text().split()[1]
            result = run(on_cache, ["--clear-cache", "textures"])
            assert (store / held).exists(), "--clear-cache removed a file a running process lists"
            assert "kept 1 files" in result.stdout and helper_pid in result.stdout, result.stdout
            assert not [p for p in store.glob("*.tx.exr") if p.name != held], "unlisted textures stayed"
        finally:
            stop.write_text("x")
            process.wait(timeout=60)
        run(on_cache, ["--clear-cache", "textures"])
        assert not (store / held).exists(), "the file stayed after its process ended"
print("cache CLI test passed")
