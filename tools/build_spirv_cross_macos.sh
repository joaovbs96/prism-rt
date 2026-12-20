#!/usr/bin/env bash
# Builds SPIRV-Cross on macOS (Apple silicon) from the source archive
# tools/deps.json pins (spirv_cross: repository, tag, source_sha512) into a
# versioned prefix:
#
#   <root>/spirv-cross-<version>
#
# Static libraries only (core, glsl, msl and the C API's header, which names
# the version), Release, no CLI and no tests, for PrismRT's deployment target
# (CMAKE_OSX_DEPLOYMENT_TARGET in CMakeLists.txt). The Metal device links
# them into libprism; the licence is copied to the prefix's top level and is
# also in tools/licenses/SPIRV-Cross-LICENSE.txt.
#
# Afterwards point PrismRT at it: PRISM_SPIRV_CROSS_ROOT=<prefix>.
#
#   tools/build_spirv_cross_macos.sh <work dir> <root> [jobs]
set -euo pipefail

if [ $# -lt 2 ]; then
    echo "usage: $0 <work dir> <root> [jobs]" >&2
    exit 2
fi
[ "$(uname)" = "Darwin" ] || { echo "error: build_spirv_cross_macos.sh builds on macOS" >&2; exit 1; }
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
cpus=$(sysctl -n hw.ncpu)
jobs=${3:-$(( cpus > 2 ? cpus - 2 : 1 ))}
export MACOSX_DEPLOYMENT_TARGET=14.0

read -r version tag repository sha512 < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
e = json.load(open(sys.argv[1]))["spirv_cross"]
print(e["version"], e["tag"], e["repository"], e["source_sha512"])
EOF
)
prefix="$root/spirv-cross-$version"
[ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }
# The work tree's and the prefix's paths in the binaries (__FILE__, debug information) as "src"
# and "deps", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
export CFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CXXFLAGS:+ $CXXFLAGS}"

archive="$work/downloads/SPIRV-Cross-$tag.tar.gz"
mkdir -p "$work/downloads"
if [ ! -f "$archive" ]; then
    curl -fsSL --retry 5 -o "$archive.part" "https://github.com/$repository/archive/refs/tags/$tag.tar.gz"
    mv "$archive.part" "$archive"
fi
echo "$sha512  $archive" | shasum -a 512 -c --status ||
    { echo "error: $archive does not match its SHA-512 in tools/deps.json" >&2; exit 1; }
src="$work/src/spirv-cross-$version"
rm -rf "$src" "$src.part"
mkdir -p "$src.part"
tar -xzf "$archive" -C "$src.part" --strip-components=1
mv "$src.part" "$src"

echo "== SPIRV-Cross $version -> $prefix"
build="$work/build/spirv-cross"
rm -rf "$build"
cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$prefix" \
    -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_OSX_ARCHITECTURES=arm64 \
    "-DCMAKE_OSX_DEPLOYMENT_TARGET=$MACOSX_DEPLOYMENT_TARGET" \
    -DSPIRV_CROSS_STATIC=ON -DSPIRV_CROSS_SHARED=OFF -DSPIRV_CROSS_CLI=OFF -DSPIRV_CROSS_ENABLE_TESTS=OFF \
    -DSPIRV_CROSS_ENABLE_GLSL=ON -DSPIRV_CROSS_ENABLE_MSL=ON -DSPIRV_CROSS_ENABLE_HLSL=OFF \
    -DSPIRV_CROSS_ENABLE_CPP=OFF -DSPIRV_CROSS_ENABLE_REFLECT=OFF -DSPIRV_CROSS_ENABLE_UTIL=OFF \
    -DSPIRV_CROSS_ENABLE_C_API=ON \
    > "$work/spirv-cross.configure.log" 2>&1 || { tail -40 "$work/spirv-cross.configure.log"; exit 1; }
cmake --build "$build" -j "$jobs" > "$work/spirv-cross.build.log" 2>&1 || { tail -40 "$work/spirv-cross.build.log"; exit 1; }
cmake --install "$build" > "$work/spirv-cross.install.log" 2>&1
cp "$src/LICENSE" "$prefix/LICENSE"

for name in core glsl msl; do
    [ -f "$prefix/lib/libspirv-cross-$name.a" ] ||
        { echo "error: $prefix/lib has no libspirv-cross-$name.a" >&2; exit 1; }
    [ -f "$prefix/share/spirv_cross_$name/cmake/spirv_cross_${name}Config.cmake" ] ||
        { echo "error: $prefix has no spirv_cross_$name CMake package" >&2; exit 1; }
done
echo "built $prefix"
