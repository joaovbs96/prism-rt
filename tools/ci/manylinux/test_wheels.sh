#!/bin/sh
# The repaired manylinux wheels in a clean manylinux image (the Containerfile's
# test stage: no /deps, no build tree, no Vulkan loader):
#
#   test_wheels.sh <wheel dir> <source dir> <work dir> <numpy version> <versions> [<build paths>]
#
# <source dir> holds the files the wheel test reads: tests/python/
# wheel_install_test.py, wheel_render.py and wheel_default_dome.py, tests/gltf/,
# tests/obj/,
# the scene plugin fixtures and the CornellBox scene and marble material from
# assets/.
#
# The same wheel files are tested on each CPython of <versions> ("3.12 3.13
# ...", tools/deps.json's python.wheel_checks.cpython; prismrt is cp312-abi3,
# and the free-threaded builds, which cannot load the stable ABI, are never
# used): the image's /opt/python/cp3XY-cp3XY, which must exist. Each in its
# own venv under <work dir>/cp3XY:
#
# 1. NumPy (the pinned version, from PyPI) into that CPython, which runs
#    tests/python/wheel_install_test.py --wheel-dir: a fresh venv, the four
#    wheels and NumPy installed with --no-index (NumPy repacked from that
#    CPython), the CPU renders (arrays and glTF, OBJ, the CornellBox USD
#    scene, the material preview, the pbrt and Mitsuba scene plugins; fixed
#    seed and sample count, no adaptive sampling: finite, not black, the same
#    on a second run), the denoised render, every loaded module inside the venv, the base Python or the
#    system, and each companion's removal failing with its pip hint.
# 2. Without a Vulkan loader: the default device falls back to the CPU and
#    renders, and a session that names the Vulkan device raises
#    UnsupportedError.
# Then, once:
# 3. Every version's renders are bit-identical to the first version's.
# 4. No installed ELF file of the wheels links libpython (the stable ABI, and
#    OpenUSD built without Python), only prismrt's extension modules
#    (_prism*.abi3.so) leave Python symbols (Py*, _Py*) undefined, and no
#    OpenUSD Python library or pxr package is installed. A library outside
#    the extensions that needs Python symbols would load only into a process
#    that already holds them, and only for the CPython it was built against.
# 5. No installed library of the wheels names a build-machine path: none holds
#    any of <build paths> (separated by ":"; the driver passes the build
#    machine's home and repository folders), and every run path is relative
#    to $ORIGIN.
#
# The wheel test's logs are copied to /logs/test/cp3XY/ when /logs exists.
set -eu

if [ $# -lt 5 ] || [ $# -gt 6 ]; then
    echo "usage: $0 <wheel dir> <source dir> <work dir> <numpy version> <versions> [<build paths>]" >&2
    exit 2
fi
wheels=$1 source=$2 work=$3 numpy=$4 build_paths=${6:-}

# The listed versions as the image's tags (3.12 -> cp312), each present and
# with the GIL; the image's other CPythons are named but not tested.
python_root=/opt/python
versions=""
for version in $5; do
    case $version in
        3.[0-9]|3.[0-9][0-9]) tag=cp3${version#3.} ;;
        *) echo "error: '$version' is not a CPython version (3.12, 3.13, ...)" >&2; exit 2 ;;
    esac
    case " $versions " in *" $tag "*) echo "error: $version listed twice" >&2; exit 2 ;; esac
    if [ ! -x "$python_root/$tag-$tag/bin/python3" ]; then
        echo "error: no CPython $version in $python_root (found: $(ls "$python_root" | tr '\n' ' '))" >&2
        exit 1
    fi
    versions="$versions $tag"
done
versions=${versions# }
[ -n "$versions" ] || { echo "error: no CPython version given" >&2; exit 2; }
untested=""
for root in "$python_root"/cp3*-cp3*; do
    name=${root##*/} tag=${root##*/}; tag=${tag%%-*}
    case " $versions " in *" $tag "*) [ "$name" = "$tag-$tag" ] && continue ;; esac
    untested="$untested $name"
done
echo "CPython versions: $versions${untested:+ (not tested:$untested)}"

keep_logs() {
    if [ -d /logs ]; then
        for version in $versions; do
            [ -d "$work/$version/logs" ] || continue
            mkdir -p "/logs/test/$version"
            cp -r "$work/$version/logs/." "/logs/test/$version/" 2>/dev/null || true
        done
    fi
}
trap keep_logs EXIT

if ldconfig -p | grep -q 'libvulkan\.so\.1'; then
    echo "error: the image has a Vulkan loader; the CPU fallback check needs none" >&2
    exit 1
fi

for version in $versions; do
python=/opt/python/$version-$version/bin/python3
echo "== $version ($("$python" -V)): 1. split install and CPU renders"
"$python" -m pip install --no-cache-dir --disable-pip-version-check --root-user-action=ignore "numpy==$numpy"
"$python" -I "$source/tests/python/wheel_install_test.py" --wheel-dir "$wheels" --work-dir "$work/$version"
venv=$work/$version/venv

echo "== $version: 2. no Vulkan loader: CPU fallback"
mkdir -p "$work/$version/vulkan"
(cd "$work/$version/vulkan" && "$venv/bin/python" -I - "$work/$version/vulkan/cache" <<'EOF'
import sys

import numpy as np
import prismrt as prism

renderer = prism.Renderer(cache_directory=sys.argv[1])   # Vulkan not disabled
devices = [str(device.kind) for device in renderer.devices()]
assert devices == ["DeviceKind.Cpu"], devices
scene = renderer.create_scene()
scene.add_material(diffuse=(0.8, 0.5, 0.2), name="orange")
scene.add_spheres(np.array([[0, 0, 0]], np.float32), np.array([1.0], np.float32), name="ball")
scene.add_instance("ball", materials=["orange"], name="ball_instance")
scene.add_environment(color=(1.0, 1.0, 1.0), name="sky")
scene.add_camera(camera_to_world=prism.translate(0, 0, 5), name="camera")
scene.commit()
session = renderer.create_session(scene, width=16, height=16, camera="camera", samples=4,
                                  adaptive_threshold=0.0, seed=1)
pixels = np.asarray(session.render().aovs["color"])
assert str(session.device.kind) == "DeviceKind.Cpu" and "libvulkan.so.1" in session.device_note, \
    (session.device, session.device_note)
assert np.isfinite(pixels).all() and pixels.max() > 0, "empty image"
try:
    renderer.create_session(scene, device="vulkan", width=16, height=16, camera="camera", samples=1)
    raise SystemExit("device='vulkan' did not raise without a Vulkan loader")
except prism.UnsupportedError as error:
    print(f"device='vulkan': UnsupportedError: {error}")
print(f"default device: CPU ({session.device_note})")
EOF
)
done

first=${versions%% *}
venv=$work/$first/venv
echo "== 3. the same pixels on every version"
renders=""
for version in $versions; do renders="$renders $version=$work/$version/out_wheel"; done
# shellcheck disable=SC2086
"$venv/bin/python" -I "$source/tools/ci/compare_wheel_renders.py" $renders

site=$("$venv/bin/python" -I -c "import sysconfig; print(sysconfig.get_paths()['platlib'])")
echo "== 4. libpython"
elves=0 bad=0
for file in $(find "$site"/prismrt* -type f); do
    [ "$(od -An -tx1 -N4 "$file" | tr -d ' \n')" = 7f454c46 ] || continue
    elves=$((elves + 1))
    if readelf -d "$file" | grep -E '\(NEEDED\).*\[libpython'; then
        echo "error: $file links libpython" >&2
        bad=1
    fi
    case ${file##*/} in _prism*.abi3.so) continue ;; esac
    symbols=$(nm -D --undefined-only "$file" | awk '$NF ~ /^_?Py/ { print $NF }')
    if [ -n "$symbols" ]; then
        echo "error: $file needs Python symbols:" $symbols >&2
        bad=1
    fi
done
python_files=$(find "$site"/prismrt* \( -name 'libusd_python*' -o -name 'libboost_python*' -o -name pxr \) -print)
if [ -n "$python_files" ]; then
    echo "error: OpenUSD's Python parts are installed: $python_files" >&2
    bad=1
fi
[ "$elves" -gt 0 ] || { echo "error: no ELF files under $site/prismrt*" >&2; exit 1; }
[ "$bad" -eq 0 ] || exit 1
echo "$elves ELF files: none links libpython or needs Python symbols outside _prism*.abi3.so; no OpenUSD Python library or pxr package"

echo "== 5. build-machine paths"
libraries=$(find "$site"/prismrt* -type f -name '*.so*')
[ -n "$libraries" ] || { echo "error: no libraries under $site/prismrt*" >&2; exit 1; }
count=0 bad=0
for library in $libraries; do
    count=$((count + 1))
    IFS=:
    for path in $build_paths; do
        unset IFS
        [ "${#path}" -gt 1 ] || continue   # never "/" or ""
        if grep -aqF "$path" "$library"; then
            echo "error: $library names the build-machine path $path" >&2
            bad=1
        fi
    done
    unset IFS
    for entry in $(readelf -d "$library" | sed -n 's/.*(R[UN]*PATH).*\[\(.*\)\]/\1/p' | tr ':' ' '); do
        case $entry in
            '$ORIGIN'*) ;;
            *) echo "error: $library has the run path $entry" >&2; bad=1 ;;
        esac
    done
done
[ "$bad" -eq 0 ] || exit 1
echo "$count libraries: no build-machine path ($build_paths), every run path relative to \$ORIGIN"
echo "OK"
