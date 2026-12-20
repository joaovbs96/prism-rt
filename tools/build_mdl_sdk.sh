#!/usr/bin/env bash
# Builds the NVIDIA MDL SDK from source, as released (no source changes), on
# Linux or macOS, without CUDA, into a versioned prefix named after the
# OpenImageIO its image plugin links:
#
#   <root>/mdl-sdk-<version>-oiio<OpenImageIO version>
#
# Its dependencies come from pinned stock sources, without vcpkg: the Boost
# headers from the Boost release archive in tools/deps.json (mdl_sdk.boost,
# checked against its SHA-512), and OpenImageIO for the nv_openimageio plugin
# from the image libraries' prefix (tools/build_image_deps_linux.sh or
# _macos.sh), shared, the same library PrismRT links. Packages outside these
# prefixes are ignored. clang 12.0.1 (tools/deps.json mdl_sdk.clang), or another
# 12.0.x (macOS has no 12.0.1 release binary; 12.0.0 is), compiles the SDK's
# LLVM 12 bitcode libraries; it is not the host compiler. The SDK's
# tag comes from tools/deps.json; it is cloned without Git LFS content.
#
#   tools/build_mdl_sdk.sh <work dir> <root> <image libraries prefix> <clang 12 executable> [jobs]
#
# PYTHON names the Python 3 the SDK's build runs (default: python3 on PATH).
# CMAKE_GENERATOR names the CMake generator (default: Ninja, which must be 1.10
# or newer: the SDK has rules with several outputs and a depfile).
# The Windows build is tools/ci/build_mdl_sdk.ps1.
set -euo pipefail

if [ $# -lt 4 ]; then
    echo "usage: $0 <work dir> <root> <image libraries prefix> <clang 12 executable> [jobs]" >&2
    exit 2
fi
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
image=$(cd "$3" && pwd)
clang=$4
python=${PYTHON:-python3}
generator=${CMAKE_GENERATOR:-Ninja}
case "$(uname)" in
Darwin) cpus=$(sysctl -n hw.ncpu); ignore="/usr/local;/opt/homebrew;/opt/local"
        # PrismRT's deployment target (CMAKE_OSX_DEPLOYMENT_TARGET in
        # CMakeLists.txt), which the wheel's platform tag names; CMake reads it
        # from the environment, for Boost and the SDK.
        export MACOSX_DEPLOYMENT_TARGET=14.0 ;;
*) cpus=$(nproc); ignore="/usr;/usr/local" ;;
esac
jobs=${5:-$(( cpus > 2 ? cpus - 2 : 1 ))}

read -r version tag clang_version boost_version boost_release boost_sha512 oiio_version < <(
    "$python" -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
d = json.load(open(sys.argv[1]))
m, b = d["mdl_sdk"], d["mdl_sdk"]["boost"]
oiio = next(p["version"] for p in d["image_deps"]["packages"] if p["name"] == "openimageio")
print(m["version"], m["tag"], m["clang"], b["version"], b["release"], b["sha512"], oiio)
EOF
)
prefix="$root/mdl-sdk-$version-oiio$oiio_version"
# The work tree's and the prefixes' paths in the binaries (__FILE__, debug information) as "src"
# and "deps", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
export CFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CXXFLAGS:+ $CXXFLAGS}"
# The SDK compiles its bitcode libraries (libbsdf, libmdlrt; some with -g) by calling clang 12
# itself, without CFLAGS: a wrapper gives those compiles the same maps. The maps leave the
# module's source file name (the input path as given) alone, so the wrapper also runs clang in
# the work tree and passes the sources under it relative to it.
clang_mapped="$work/clang-prefix-map"
mkdir -p "$work"
cat > "$clang_mapped" <<EOF
#!/bin/sh
cd "$work" || exit 1
for arg do
    shift
    case \$arg in "$work"/*.cpp) arg=\${arg#"$work"/} ;; esac
    set -- "\$@" "\$arg"
done
exec "$(cd "$(dirname "$clang")" && pwd)/$(basename "$clang")" -ffile-prefix-map="$work"=src -ffile-prefix-map="$root"=deps "\$@"
EOF
chmod +x "$clang_mapped"
[ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }
[ -f "$image/lib/cmake/OpenImageIO/OpenImageIOConfig.cmake" ] ||
    { echo "error: no OpenImageIO package in $image" >&2; exit 1; }
# Any 12.0.x: the bitcode libraries need LLVM 12's format, which the patch
# releases share.
clang_series=${clang_version%.*}
"$clang" --version | grep -Eq "^clang version ${clang_series//./\\.}\\.[0-9]+" ||
    { echo "error: $clang is not clang $clang_series.x ($clang_version)" >&2; exit 1; }

# Boost: the headers of the libraries the SDK includes, installed from the
# release's CMake build into a work prefix.
archive="$work/downloads/$boost_release-cmake.tar.xz"
if [ ! -f "$archive" ]; then
    mkdir -p "$work/downloads"
    curl -fsSL --retry 5 -o "$archive.part" \
        "https://github.com/boostorg/boost/releases/download/$boost_release/$boost_release-cmake.tar.xz"
    mv "$archive.part" "$archive"
fi
if ! echo "$boost_sha512  $archive" | shasum -a 512 -c --status; then
    echo "error: $archive does not match its SHA-512 in tools/deps.json" >&2
    exit 1
fi
boost_src="$work/src/boost-$boost_version"
boost="$work/boost-$boost_version"
if [ ! -d "$boost_src" ]; then
    mkdir -p "$boost_src.part"
    tar -xJf "$archive" -C "$boost_src.part" --strip-components=1
    mv "$boost_src.part" "$boost_src"
fi
echo "== Boost $boost_version"
rm -rf "${work:?}/build/boost" "${boost:?}"
cmake -S "$boost_src" -B "$work/build/boost" -G "$generator" -DCMAKE_BUILD_TYPE=Release \
    "-DCMAKE_INSTALL_PREFIX=$boost" -DBUILD_TESTING=OFF \
    "-DBOOST_INCLUDE_LIBRARIES=algorithm;core;dynamic_bitset;functional;intrusive;tokenizer;unordered" \
    > "$work/boost.configure.log" 2>&1 || { tail -40 "$work/boost.configure.log"; exit 1; }
cmake --build "$work/build/boost" -j "$jobs" > "$work/boost.build.log" 2>&1 || { tail -40 "$work/boost.build.log"; exit 1; }
cmake --install "$work/build/boost" > "$work/boost.install.log" 2>&1

# The SDK at its tag.
src="$work/src/MDL-SDK-$version"
if [ ! -f "$src/CMakeLists.txt" ]; then
    for attempt in 1 2 3 4; do  # the network fails now and then: backoff 10, 20, 30 s
        rm -rf "${src:?}"
        GIT_LFS_SKIP_SMUDGE=1 git clone --quiet --depth 1 --branch "$tag" https://github.com/NVIDIA/MDL-SDK "$src" && break
        [ "$attempt" -lt 4 ] || { echo "error: git clone of the MDL SDK failed" >&2; exit 1; }
        sleep $((attempt * 10))
    done
fi
[ -z "$(git -C "$src" status --porcelain)" ] || { echo "error: $src has local changes" >&2; exit 1; }
echo "== MDL SDK $version ($(git -C "$src" rev-parse --short HEAD))"
rm -rf "${work:?}/build/mdl-sdk"
cmake -S "$src" -B "$work/build/mdl-sdk" -G "$generator" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 "-DCMAKE_INSTALL_PREFIX=$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
    "-DCMAKE_PREFIX_PATH=$boost;$image" "-DCMAKE_IGNORE_PREFIX_PATH=$ignore" \
    "-Dclang_PATH=$clang_mapped" "-Dpython_PATH=$(command -v "$python")" \
    -DMDL_ENABLE_GPU_BAKER=OFF -DMDL_ENABLE_CUDA_EXAMPLES=OFF \
    -DMDL_BUILD_SDK_EXAMPLES=OFF -DMDL_BUILD_CORE_EXAMPLES=OFF \
    -DMDL_ENABLE_D3D12_EXAMPLES=OFF -DMDL_ENABLE_OPENGL_EXAMPLES=OFF -DMDL_ENABLE_VULKAN_EXAMPLES=OFF \
    -DMDL_ENABLE_OPTIX7_EXAMPLES=OFF -DMDL_ENABLE_QT_EXAMPLES=OFF -DMDL_ENABLE_AXF_EXAMPLES=OFF \
    -DMDL_ENABLE_MATERIALX=OFF -DMDL_BUILD_ARNOLD_PLUGIN=OFF \
    -DMDL_BUILD_DOCUMENTATION=OFF -DMDL_ENABLE_UNIT_TESTS=OFF -DMDL_ENABLE_PYTHON_BINDINGS=OFF \
    -DMDL_BUILD_OPENIMAGEIO_PLUGIN=ON \
    > "$work/mdl-sdk.configure.log" 2>&1 || { tail -40 "$work/mdl-sdk.configure.log"; exit 1; }
grep -q 'MDL_OPENIMAGEIO_FOUND' "$work/build/mdl-sdk/CMakeCache.txt" &&
    ! grep -q 'MDL_OPENIMAGEIO_FOUND:INTERNAL=OFF' "$work/build/mdl-sdk/CMakeCache.txt" ||
    { echo "error: the SDK's configure did not find OpenImageIO in $image" >&2; exit 1; }
cmake --build "$work/build/mdl-sdk" -j "$jobs" > "$work/mdl-sdk.build.log" 2>&1 || { tail -40 "$work/mdl-sdk.build.log"; exit 1; }
cmake --install "$work/build/mdl-sdk" > "$work/mdl-sdk.install.log" 2>&1
cp "$src/LICENSE.md" "$prefix/"
cp "$src/LICENSE_THIRD_PARTY.md" "$prefix/LICENSE_THIRDPARTY.md" 2>/dev/null || true
cp "$src/LICENSE_IMAGES.md" "$prefix/" 2>/dev/null || true
# Boost's headers are compiled into the SDK's libraries.
mkdir -p "$prefix/share/licenses/boost"
cp "$boost_src/LICENSE_1_0.txt" "$prefix/share/licenses/boost/"
echo "built $prefix"
