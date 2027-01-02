#!/usr/bin/env bash
# Builds OpenImageIO, OpenColorIO and libktx with the image libraries they read
# (EXR, PNG, JPEG, TIFF, WebP, ...) from stock upstream sources, without
# patches, into one versioned prefix, on macOS (the Linux script is
# tools/build_image_deps_linux.sh; the two build the same packages with the same
# options):
#
#   <root>/image-deps-oiio<version>-ocio<version>
#
# Versions, archives and their SHA-512 digests come from tools/deps.json
# (image_deps.packages, in build order; GitHub archives unless a host is
# named). Each archive is checked against its digest and unpacked into a new
# directory of its own. Shared libraries,
# Release, no Python bindings, no viewers; packages outside the prefix
# (/usr, /usr/local, /opt/homebrew, /opt/local) are ignored, so the result
# does not depend on what the system has installed. The libraries are named
# @rpath/<name> and find each other (and the tools in bin/ find them) through
# @loader_path. Built with the Command Line Tools' AppleClang (DEVELOPER_DIR).
#
# Afterwards point the build at the prefix: PRISM_IMAGE_DEPS_PREFIX (the
# CMAKE_PREFIX_PATH of cmake/PrismLocalDependencies.cmake).
#
#   tools/build_image_deps_macos.sh <work dir> <root> [jobs]
set -euo pipefail

if [ $# -lt 2 ]; then
    echo "usage: $0 <work dir> <root> [jobs]" >&2
    exit 2
fi
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
cpus=$(sysctl -n hw.ncpu)
# One deployment target for every package (OpenColorIO would otherwise pick its
# own, and the linker warns about libraries built for a newer macOS): PrismRT's
# (CMAKE_OSX_DEPLOYMENT_TARGET in CMakeLists.txt), which the wheel's platform
# tag names.
macos=14.0
export MACOSX_DEPLOYMENT_TARGET=$macos
jobs=${3:-$(( cpus > 2 ? cpus - 2 : 1 ))}

# name version repository ref sha512 subdir host, one package per line
packages=$(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
for p in json.load(open(sys.argv[1]))["image_deps"]["packages"]:
    print(p["name"], p["version"], p["repository"], p["ref"], p["sha512"], p.get("subdir", "."),
          p.get("host", "github.com"))
EOF
)
version_of() { awk -v n="$1" '$1 == n { print $2 }' <<<"$packages"; }
prefix="$root/image-deps-oiio$(version_of openimageio)-ocio$(version_of opencolorio)"
# The work tree's and the prefixes' paths in the binaries (__FILE__, debug information) as "src"
# and "deps", not the build machine's directories. CMake takes CFLAGS and CXXFLAGS at configure.
export CFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CFLAGS:+ $CFLAGS}"
export CXXFLAGS="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps${CXXFLAGS:+ $CXXFLAGS}"
downloads="$work/downloads"
mkdir -p "$downloads" "$prefix"

# Everything is found in the prefix; system packages are not.
common=(-G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$prefix" "-DCMAKE_PREFIX_PATH=$prefix"
        -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=ON -DBUILD_TESTING=OFF
        "-DCMAKE_IGNORE_PREFIX_PATH=/usr;/usr/local;/opt/homebrew;/opt/local" -DCMAKE_FIND_FRAMEWORK=LAST
        -DCMAKE_FIND_PACKAGE_PREFER_CONFIG=ON -DCMAKE_MACOSX_RPATH=ON "-DCMAKE_OSX_DEPLOYMENT_TARGET=$macos"
        "-DCMAKE_INSTALL_RPATH=@loader_path;@loader_path/../lib" -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

# The unpacked source directory of a package (downloaded and checked first).
source_of() {
    local name=$1 line version repository ref sha512 subdir host url archive dir
    line=$(awk -v n="$name" '$1 == n' <<<"$packages")
    read -r _ version repository ref sha512 subdir host <<<"$line"
    archive="$downloads/$name-$ref.tar.gz"
    if [ ! -f "$archive" ]; then
        url="https://github.com/$repository/archive/$ref.tar.gz"
        [ "$host" = gitlab.com ] && url="https://gitlab.com/$repository/-/archive/$ref/${repository##*/}-$ref.tar.gz"
        curl -fsSL --retry 5 -o "$archive.part" "$url"
        mv "$archive.part" "$archive"
    fi
    if ! echo "$sha512  $archive" | shasum -a 512 -c --status; then
        echo "error: $archive does not match its SHA-512 in tools/deps.json" >&2
        exit 1
    fi
    dir="$work/src/$name-$version"
    if [ ! -d "$dir" ]; then
        mkdir -p "$dir.part"
        tar -xzf "$archive" -C "$dir.part" --strip-components=1
        mv "$dir.part" "$dir"
    fi
    echo "$dir/$subdir"
}

# Copies a package's licence files (and the licences of what it bundles) to
# <prefix>/share/licenses/<name>, where the packaging scripts collect them:
# with the licences and notices, the notices of incorporated code
# (OpenImageIO's and OpenColorIO's THIRD-PARTY.md), the patent grants
# (OpenEXR's and libwebp's PATENTS) and the IJG licence libjpeg-turbo's
# LICENSE.md refers to (README.ijg).
licence() {
    local name=$1 dir entry found=0
    dir="$work/src/$name-$(version_of "$name")"
    rm -rf "${prefix:?}/share/licenses/${name:?}"
    mkdir -p "$prefix/share/licenses/$name"
    for entry in "$dir"/*; do
        case "$(basename "$entry" | tr '[:upper:]' '[:lower:]')" in
        licen[cs]e*|copying*|copyright*|notice*|third-party*|patents*|readme.ijg) cp -R "$entry" "$prefix/share/licenses/$name/"; found=1 ;;
        esac
    done
    if [ "$found" = 0 ]; then
        echo "error: no licence file in $dir" >&2
        exit 1
    fi
}

# configure, build and install one CMake package with extra options
build() {
    local name=$1; shift
    local src build="$work/build/$name"
    src=$(source_of "$name")
    echo "== $name $(version_of "$name")"
    rm -rf "${build:?}"
    cmake -S "$src" -B "$build" "${common[@]}" "$@" > "$work/$name.configure.log" 2>&1 ||
        { tail -40 "$work/$name.configure.log"; exit 1; }
    cmake --build "$build" -j "$jobs" > "$work/$name.build.log" 2>&1 || { tail -40 "$work/$name.build.log"; exit 1; }
    cmake --install "$build" > "$work/$name.install.log" 2>&1
    licence "$name"
}

start=$(date +%s)
build zlib -DZLIB_BUILD_TESTING=OFF
build libdeflate -DLIBDEFLATE_BUILD_STATIC_LIB=OFF -DLIBDEFLATE_BUILD_GZIP=OFF
# Only zstd's API is exported (libktx carries another zstd; see below).
build zstd -DCMAKE_C_VISIBILITY_PRESET=hidden -DZSTD_BUILD_PROGRAMS=OFF -DZSTD_BUILD_TESTS=OFF -DZSTD_BUILD_STATIC=OFF -DZSTD_BUILD_SHARED=ON
build imath -DPYTHON=OFF -DIMATH_INSTALL_PKG_CONFIG=ON
build openjph -DOJPH_BUILD_EXECUTABLES=OFF -DOJPH_ENABLE_TIFF_SUPPORT=OFF -DOJPH_BUILD_TESTS=OFF
build openexr -DOPENEXR_BUILD_TOOLS=OFF -DOPENEXR_INSTALL_TOOLS=OFF -DOPENEXR_BUILD_EXAMPLES=OFF \
    -DOPENEXR_INSTALL_EXAMPLES=OFF -DOPENEXR_BUILD_PYTHON=OFF -DOPENEXR_FORCE_INTERNAL_DEFLATE=OFF \
    -DOPENEXR_FORCE_INTERNAL_IMATH=OFF -DOPENEXR_FORCE_INTERNAL_OPENJPH=OFF
# libjpeg-turbo's arm64 SIMD (Neon) needs no assembler; on x86_64 it needs NASM.
simd=OFF
{ [ "$(uname -m)" = arm64 ] || command -v nasm > /dev/null 2>&1; } && simd=ON
build libjpeg-turbo -DENABLE_STATIC=OFF -DWITH_TURBOJPEG=OFF -DWITH_SIMD=$simd
# libpng generates pnglibconf.h with ZLIB_INCLUDE_DIRS, which only CMake's FindZLIB sets.
build libpng -DCMAKE_FIND_PACKAGE_PREFER_CONFIG=OFF -DPNG_STATIC=OFF -DPNG_TESTS=OFF -DPNG_TOOLS=OFF -DPNG_FRAMEWORK=OFF
build libwebp -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF -DWEBP_BUILD_GIF2WEBP=OFF \
    -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF \
    -DWEBP_BUILD_EXTRAS=OFF
build tiff -Dtiff-tools=OFF -Dtiff-tests=OFF -Dtiff-contrib=OFF -Dtiff-docs=OFF -Djpeg=ON -Dzlib=ON \
    -Dlibdeflate=ON -Dpixarlog=ON -Djbig=OFF -Dlerc=OFF -Dlzma=OFF -Dzstd=OFF -Dwebp=OFF -Dcxx=OFF
# libktx with its own copies of zstd and Basis Universal, without ETC1/ETC2 unpacking (its decoder is
# not under an open-source licence; the renderer transcodes Basis Universal to RGBA) or OpenGL upload.
# Its zstd stays private: exported, its ZSTD_* functions would interpose on the prefix's libzstd
# (another version) in a process that loads both. Forced in by a header, as zstd.h reads the
# visibility from ZSTDLIB_VISIBILITY.
mkdir -p "$work/build"
printf '#define ZSTDLIB_VISIBILITY __attribute__((visibility("hidden")))\n#define ZDICTLIB_VISIBILITY ZSTDLIB_VISIBILITY\n#define ZSTDERRORLIB_VISIBILITY ZSTDLIB_VISIBILITY\n' \
    > "$work/build/ktx_private_zstd.h"
build ktx "-DCMAKE_C_FLAGS=-include $work/build/ktx_private_zstd.h $CFLAGS" \
    "-DCMAKE_CXX_FLAGS=-include $work/build/ktx_private_zstd.h $CXXFLAGS" -DKTX_GIT_VERSION_FULL=v$(version_of ktx) \
    -DKTX_FEATURE_TESTS=OFF -DKTX_FEATURE_LOADTEST_APPS=OFF \
    -DKTX_FEATURE_TOOLS=OFF -DKTX_FEATURE_DOC=OFF -DKTX_FEATURE_ETC_UNPACK=OFF -DKTX_FEATURE_GL_UPLOAD=OFF \
    -DKTX_FEATURE_VK_UPLOAD=OFF -DKTX_FEATURE_JS=OFF -DKTX_FEATURE_PY=OFF -DKTX_FEATURE_JNI=OFF
build fmt -DFMT_DOC=OFF -DFMT_TEST=OFF -DFMT_INSTALL=ON
build robin-map
build expat -DEXPAT_BUILD_TOOLS=OFF -DEXPAT_BUILD_EXAMPLES=OFF -DEXPAT_BUILD_TESTS=OFF -DEXPAT_BUILD_DOCS=OFF
build yaml-cpp -DYAML_CPP_BUILD_TESTS=OFF -DYAML_CPP_BUILD_TOOLS=OFF -DYAML_CPP_BUILD_CONTRIB=OFF \
    -DYAML_BUILD_SHARED_LIBS=ON

# pystring has no build system of its own: one source file, built as
# OpenColorIO's FindPystring looks for it (include/pystring/pystring.h).
pystring=$(source_of pystring)
echo "== pystring $(version_of pystring)"
mkdir -p "$work/build/pystring" "$prefix/include/pystring"
c++ -O2 -fPIC -std=c++17 -mmacosx-version-min=$macos $CXXFLAGS -c "$pystring/pystring.cpp" -o "$work/build/pystring/pystring.o"
ar rcs "$prefix/lib/libpystring.a" "$work/build/pystring/pystring.o"
ranlib "$prefix/lib/libpystring.a"
cp "$pystring/pystring.h" "$prefix/include/pystring/pystring.h"
licence pystring

# minizip-ng prefers a zlib-ng it finds by its header path; the prefix has zlib.
build minizip-ng -DMZ_COMPAT=OFF -DMZ_ZLIB=ON -DMZ_ZLIB_FLAVOR=zlib -DMZ_LIBBSD=OFF -DMZ_BZIP2=OFF -DMZ_LZMA=OFF -DMZ_ZSTD=OFF -DMZ_LIBCOMP=OFF \
    -DMZ_PKCRYPT=OFF -DMZ_WZAES=OFF -DMZ_OPENSSL=OFF -DMZ_ICONV=OFF -DMZ_FETCH_LIBS=OFF \
    -DMZ_FORCE_FETCH_LIBS=OFF -DMZ_BUILD_TESTS=OFF -DMZ_BUILD_UNIT_TESTS=OFF -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON
# OpenColorIO links the static minizip-ng by its path, without the zlib it
# needs; macOS's linker resolves every symbol of a shared library when it is
# linked, so zlib is named here.
build opencolorio "-DCMAKE_SHARED_LINKER_FLAGS=-L$prefix/lib -lz" -DOCIO_BUILD_APPS=OFF -DOCIO_BUILD_TESTS=OFF -DOCIO_BUILD_GPU_TESTS=OFF \
    -DOCIO_BUILD_PYTHON=OFF -DOCIO_BUILD_DOCS=OFF -DOCIO_BUILD_OPENFX=OFF -DOCIO_INSTALL_EXT_PACKAGES=NONE \
    "-Dpystring_ROOT=$prefix"
build openimageio -DOIIO_BUILD_TESTS=OFF -DOIIO_BUILD_TOOLS=ON -DUSE_PYTHON=OFF -DENABLE_IV=OFF -DUSE_QT=OFF \
    -DUSE_OPENCOLORIO=ON -DUSE_WEBP=ON -DUSE_LIBRAW=OFF -DUSE_FFMPEG=OFF -DUSE_FREETYPE=OFF -DUSE_GIF=OFF \
    -DUSE_JXL=OFF -DUSE_OPENCV=OFF -DUSE_OPENJPEG=OFF -DUSE_LIBHEIF=OFF -DUSE_DCMTK=OFF -DUSE_OpenVDB=OFF \
    -DUSE_PTEX=OFF -DUSE_TBB=OFF -DUSE_NUKE=OFF -DUSE_OPENGL=OFF -DBUILD_MISSING_DEPS=OFF \
    -DBUILD_MISSING_FMT=OFF -DBUILD_MISSING_ROBINMAP=OFF -DOIIO_INTERNALIZE_FMT=OFF -DSTOP_ON_WARNING=OFF \
    -DBUILD_DOCS=OFF -DINSTALL_DOCS=OFF -DINSTALL_FONTS=OFF -DENABLE_INSTALL_testtex=OFF \
    "-DREQUIRED_DEPS=fmt;JPEG;PNG;Robinmap;TIFF;OpenEXR;OpenColorIO;WebP"
echo "built $prefix in $(( $(date +%s) - start )) s"
