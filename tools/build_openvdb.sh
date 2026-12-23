#!/usr/bin/env bash
# Builds OpenVDB (the core library and the NanoVDB headers) from source, as
# released (no source changes), on Linux or macOS, into a versioned prefix:
#
#   <root>/openvdb-<version>
#
# The version, the tag and the SHA-512 of the GitHub source archive come from
# tools/deps.json (openvdb). Shared, Release, without the command-line tools,
# the Python module and AX. It links the oneTBB PrismRT links and the zlib and
# Zstd of the image libraries' prefix (tools/build_image_deps_linux.sh or
# _macos.sh); packages outside these prefixes are ignored. It carries its own
# reduced Blosc and half type, so it needs neither Blosc nor Imath. OpenVDB
# installs its licence and those of the code it carries in share/doc/OpenVDB,
# where the wheel and the packages collect them.
#
#   tools/build_openvdb.sh <work dir> <root> <oneTBB prefix> <image libraries prefix> [jobs]
#
# Afterwards point the build at it: PRISM_OPENVDB_ROOT=<prefix> (see
# cmake/PrismLocalDependencies.cmake.example) with -DPRISM_ENABLE_OPENVDB=ON.
# The Windows build is tools/build_openvdb_windows.ps1.
set -euo pipefail

if [ $# -lt 4 ]; then
    echo "usage: $0 <work dir> <root> <oneTBB prefix> <image libraries prefix> [jobs]" >&2
    exit 2
fi
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
tbb=$(cd "$3" && pwd)
image=$(cd "$4" && pwd)
case "$(uname)" in
Darwin) cpus=$(sysctl -n hw.ncpu); ignore="/usr;/usr/local;/opt/homebrew;/opt/local"
        # PrismRT's deployment target (CMAKE_OSX_DEPLOYMENT_TARGET in
        # CMakeLists.txt), which the wheel's platform tag names; CMake reads it
        # from the environment.
        export MACOSX_DEPLOYMENT_TARGET=14.0
        platform=(-DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_FIND_FRAMEWORK=LAST
                  -DCMAKE_MACOSX_RPATH=ON "-DCMAKE_INSTALL_RPATH=@loader_path") ;;
*) cpus=$(nproc); ignore="/usr;/usr/local"
        # The run path names these prefixes, so the wheel and the packages collect their
        # zlib and Zstd, not the system's.
        platform=(-DCMAKE_INSTALL_RPATH_USE_LINK_PATH=ON) ;;
esac
jobs=${5:-$(( cpus > 2 ? cpus - 2 : 1 ))}
[ -d "$tbb/lib/cmake/TBB" ] || { echo "error: no oneTBB CMake package under $tbb (lib/cmake/TBB)" >&2; exit 1; }
[ -f "$image/include/zlib.h" ] && [ -f "$image/include/zstd.h" ] ||
    { echo "error: no zlib and Zstd headers in $image" >&2; exit 1; }

read -r version tag repository sha512 < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
o = json.load(open(sys.argv[1]))["openvdb"]
print(o["version"], o["tag"], o["repository"], o["sha512"])
EOF
)
prefix="$root/openvdb-$version"
[ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }
# The work tree's and the prefixes' paths in the binaries (__FILE__, debug information) as "src"
# and "deps", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
export CFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CXXFLAGS:+ $CXXFLAGS}"

archive="$work/downloads/openvdb-$tag.tar.gz"
mkdir -p "$work/downloads"
if [ ! -f "$archive" ]; then
    curl -fsSL --retry 5 -o "$archive.part" "https://github.com/$repository/archive/$tag.tar.gz"
    mv "$archive.part" "$archive"
fi
echo "$sha512  $archive" | shasum -a 512 -c --status ||
    { echo "error: $archive does not match its SHA-512 in tools/deps.json" >&2; exit 1; }
src="$work/src/openvdb-$version"
rm -rf "$src" "$src.part"
mkdir -p "$src.part"
tar -xzf "$archive" -C "$src.part" --strip-components=1
mv "$src.part" "$src"

echo "== OpenVDB $version -> $prefix"
build="$work/build/openvdb"
rm -rf "$build"
# OPENVDB_ENABLE_RPATH would add the install prefix itself to the run path. Config files are
# not preferred: OpenVDB links the target that its own find module of Zstd defines.
cmake -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$prefix" \
    -DCMAKE_INSTALL_LIBDIR=lib "${platform[@]}" \
    "-DCMAKE_PREFIX_PATH=$tbb;$image" "-DTBB_DIR=$tbb/lib/cmake/TBB" "-DCMAKE_IGNORE_PREFIX_PATH=$ignore" \
    -DCMAKE_FIND_PACKAGE_PREFER_CONFIG=OFF -DCMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY=ON \
    -DOPENVDB_BUILD_CORE=ON -DOPENVDB_CORE_SHARED=ON -DOPENVDB_CORE_STATIC=OFF \
    -DOPENVDB_BUILD_BINARIES=OFF -DOPENVDB_BUILD_PYTHON_MODULE=OFF -DOPENVDB_BUILD_UNITTESTS=OFF \
    -DOPENVDB_BUILD_DOCS=OFF -DOPENVDB_BUILD_AX=OFF -DOPENVDB_ENABLE_RPATH=OFF -DOPENVDB_ENABLE_UNINSTALL=OFF \
    -DOPENVDB_BUILD_NANOVDB=ON -DNANOVDB_BUILD_TOOLS=OFF -DNANOVDB_USE_OPENVDB=ON -DNANOVDB_USE_BLOSC=OFF \
    -DNANOVDB_USE_CUDA=OFF -DNANOVDB_ALLOW_FETCHCONTENT=OFF \
    -DUSE_ZLIB=ON -DUSE_ZSTD=ON -DUSE_EXR=OFF -DUSE_IMATH_HALF=OFF -DUSE_PNG=OFF \
    -DUSE_CCACHE=OFF -DUSE_PKGCONFIG=OFF > "$work/openvdb.configure.log" 2>&1 ||
    { tail -40 "$work/openvdb.configure.log"; exit 1; }
cmake --build "$build" -j "$jobs" > "$work/openvdb.build.log" 2>&1 || { tail -40 "$work/openvdb.build.log"; exit 1; }
cmake --install "$build" > "$work/openvdb.install.log" 2>&1

# The process loads one oneTBB, zlib and Zstd: OpenVDB installs none.
if ls "$prefix/lib" | grep -Eq '^lib(tbb|zstd|z)\.'; then
    echo "error: $prefix/lib contains a oneTBB, zlib or Zstd library" >&2
    exit 1
fi
for file in include/nanovdb/PNanoVDB.h share/doc/OpenVDB/LICENSE share/doc/OpenVDB/THIRD-PARTY.md; do
    [ -f "$prefix/$file" ] || { echo "error: $prefix has no $file" >&2; exit 1; }
done
if [ "$(uname)" = Darwin ]; then
    library="$prefix/lib/libopenvdb.dylib"
    minos=$(vtool -show-build "$library" | awk '$1 == "minos" { print $2; exit }')
    [ "$minos" = "$MACOSX_DEPLOYMENT_TARGET" ] ||
        { echo "error: libopenvdb.dylib is built for macOS $minos, not $MACOSX_DEPLOYMENT_TARGET" >&2; exit 1; }
    # otool also prints the library's own name.
    links=$(otool -L "$library" | awk 'NR > 1 && $1 !~ /libopenvdb/ { print $1 }' | LC_ALL=C sort | xargs)
    expected="/usr/lib/libSystem.B.dylib /usr/lib/libc++.1.dylib @rpath/libtbb.12.dylib @rpath/libz.1.dylib @rpath/libzstd.1.dylib"
    [ "$links" = "$expected" ] || { echo "error: libopenvdb.dylib links $links, not $expected" >&2; exit 1; }
    if grep -rlF -e "$work" -e "$root" -e "$tbb" -e "$image" "$prefix" >&2; then
        echo "error: these files name folders of the build machine" >&2
        exit 1
    fi
fi
echo "built $prefix"
