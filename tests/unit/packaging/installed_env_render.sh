#!/bin/bash
# prism_installed_env_render: an installed PrismRT renders with only what the installed
# prism_env.sh sets up. Installed binaries name no dependency directory (macOS: no absolute
# rpaths); prism_env.sh puts prism-runtime.json's libraryDirs on the library path.
# 1. Installs the build into OUT/install.
# 2. Renders the Cornell box with the installed PrismRT in an empty environment (env -i: no
#    DYLD_*, MDL_SDK_ROOT or PRISM_* except the tests' pixel filter), after sourcing the installed
#    bin/prism_env.sh.
# 3. Renders the same with the build tree's PrismRT (CTest's environment); the images are
#    bit-identical.
# Usage: installed_env_render.sh <cmake> <build dir> <out dir> <prism_compare_images> <PrismRT> <scene>
set -u
cmake=$1 build=$2 out=$3 compare=$4 prismrt=$5 scene=$6
rm -rf "$out"
mkdir -p "$out"
"$cmake" --install "$build" --prefix "$out/install" > "$out/install.log" 2>&1 ||
    { cat "$out/install.log"; echo "cmake --install failed"; exit 1; }
args=(--camera /World/Camera --width 64 --height 64 --spp 4 --adaptive-threshold 0 --seed 1
      --denoise none --device cpu)

# The sample scenes are installed in folders, and without them the copies of assets/scenes are.
name=$(basename "$scene")
installed=$out/install/bin/assets/scenes/${name%.*}/$name
[ -f "$installed" ] || installed=$out/install/bin/assets/scenes/$name

env -i HOME="$HOME" PATH=/usr/bin:/bin PRISM_CACHE_DIR="$out/cache-installed" \
    ${PRISM_PIXEL_FILTER:+PRISM_PIXEL_FILTER="$PRISM_PIXEL_FILTER"} /bin/bash -c '
    . "$1/bin/prism_env.sh" || exit 1
    shift
    exec "$@"' _ "$out/install" "$out/install/bin/PrismRT" --scene "$installed" \
    "${args[@]}" --output "$out/installed.exr" > "$out/installed.log" 2>&1
rc=$?
if [ $rc -ne 0 ] || [ ! -f "$out/installed.exr" ]; then
    cat "$out/installed.log"
    echo "the installed PrismRT failed in the environment of its prism_env.sh (rc $rc)"
    exit 1
fi

PRISM_CACHE_DIR="$out/cache-build" "$prismrt" --scene "$scene" "${args[@]}" --output "$out/build.exr" \
    > "$out/build.log" 2>&1 || { cat "$out/build.log"; echo "the build tree's PrismRT failed"; exit 1; }
"$compare" "$out/build.exr" "$out/installed.exr" --exact ||
    { echo "the installed render differs from the build tree's"; exit 1; }
echo "installed render: ok"
