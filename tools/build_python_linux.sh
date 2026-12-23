#!/usr/bin/env bash
# Builds the private CPython of the Linux package with usdview
# (tools/package_linux.py): CPython with a shared libpython, which OpenUSD's
# Python bindings link, from the python.org source archive
# tools/deps.json names (python.linux_package.cpython), checked against its
# SHA-256, into a versioned prefix:
#
#   <root>/python-<version>
#
# With --packages, the wheels python.linux_package.wheels pins (PySide6,
# shiboken6, PyOpenGL, NumPy: what usdview and prismrt import) are then
# installed into it, each checked against its SHA-256. They are fetched from
# PyPI by another Python's pip (this one is built without the ssl module), the
# first python3 on PATH, or PRISM_DOWNLOAD_PYTHON. --packages-only installs them
# into an existing CPython, the dependency bundle's.
#
# Optional standard modules whose development files are not installed are not
# built: the package needs ctypes (libffi), bz2, lzma, zlib and uuid, and none
# of readline, curses, dbm, sqlite3, ssl or tkinter. --zlib takes zlib from a
# prefix of its own (the image libraries' one, which the package already
# ships) instead of the system's.
#
#   [PYTHON_SOURCE_ARCHIVE=<archive>] tools/build_python_linux.sh [--zlib <prefix>] [--packages] <work dir> <root> [jobs]
#   tools/build_python_linux.sh --packages-only <work dir> <python prefix>
#     PYTHON_SOURCE_ARCHIVE: a local copy of the source archive (checked
#     against the same SHA-256) instead of the download.
set -euo pipefail

zlib="" packages=0
while [ $# -gt 0 ]; do
    case $1 in
        --zlib) zlib=$2; shift 2 ;;
        --packages) packages=1; shift ;;
        --packages-only) packages=only; shift ;;
        -*) echo "unknown option $1" >&2; exit 2 ;;
        *) break ;;
    esac
done
if [ $# -lt 2 ]; then
    echo "usage: [PYTHON_SOURCE_ARCHIVE=<archive>] $0 [--zlib <prefix>] [--packages] <work dir> <root> [jobs]" >&2
    exit 2
fi
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "$1" && cd "$1" && pwd)
root=$(mkdir -p "$2" && cd "$2" && pwd)
jobs=${3:-$(( $(nproc) > 2 ? $(nproc) - 2 : 1 ))}

read -r series version archive_name sha256 < <(python3 -I - "$repo/tools/deps.json" <<'EOF'
import json, sys
d = json.load(open(sys.argv[1]))["python"]
c = d["linux_package"]["cpython"]
if not (c["version"] + ".").startswith(d["version"] + "."):
    raise SystemExit(f"python.linux_package.cpython {c['version']} is not a {d['version']} release")
print(d["version"], c["version"], c["archive"], c["sha256"])
EOF
)
# The wheels, each pinned by file name and SHA-256: downloaded by another
# Python's pip, installed offline into $prefix.
install_packages() {
wheels="$work/wheels"
rm -rf "$wheels"
mkdir -p "$wheels"
"$prefix/bin/python3" -I - "$repo/tools/deps.json" "$wheels/requirements.txt" "$wheels/files.txt" <<'EOF'
import json, sys
wheels = json.load(open(sys.argv[1]))["python"]["linux_package"]["wheels"]
with open(sys.argv[2], "w") as requirements, open(sys.argv[3], "w") as files:
    for w in wheels:
        requirements.write(f"{w['name']}=={w['version']} --hash=sha256:{w['sha256']}\n")
        files.write(f"{w['file']}\n")
EOF
"${PRISM_DOWNLOAD_PYTHON:-python3}" -m pip download --disable-pip-version-check --no-cache-dir --no-deps \
    --only-binary=:all: --require-hashes --python-version "$series" -r "$wheels/requirements.txt" -d "$wheels"
while read -r file; do
    [ -f "$wheels/$file" ] || { echo "error: pip did not fetch $file (tools/deps.json)" >&2; exit 1; }
done < "$wheels/files.txt"
"$prefix/bin/python3" -m pip install --disable-pip-version-check --no-cache-dir --no-index --no-deps \
    --require-hashes --only-binary=:all: --find-links "$wheels" -r "$wheels/requirements.txt"
rm -rf "$wheels"
echo "installed the wheels of tools/deps.json into $prefix"
}
if [ "$packages" = only ]; then
    prefix=$root
    install_packages
    exit 0
fi
prefix="$root/python-$version"
[ ! -e "$prefix" ] || { echo "error: $prefix exists" >&2; exit 1; }
if [ -n "$zlib" ]; then
    zlib=$(cd "$zlib" && pwd)
    [ -f "$zlib/include/zlib.h" ] || { echo "error: no zlib in $zlib" >&2; exit 1; }
fi

archive=${PYTHON_SOURCE_ARCHIVE:-$work/downloads/$archive_name}
if [ ! -f "$archive" ]; then
    mkdir -p "$work/downloads"
    curl -fsSL --retry 5 -o "$archive.part" "https://www.python.org/ftp/python/$version/$archive_name"
    mv "$archive.part" "$archive"
fi
echo "$sha256  $archive" | sha256sum -c --status ||
    { echo "error: $archive does not match tools/deps.json's SHA-256" >&2; exit 1; }
src="$work/src/Python-$version"
rm -rf "$src"
mkdir -p "$work/src"
tar -xf "$archive" -C "$work/src"
[ -x "$src/configure" ] || { echo "error: $archive has no Python-$version/configure" >&2; exit 1; }

start=$(date +%s)
echo "== CPython $version -> $prefix"
# The work tree's and the prefixes' paths in the binaries (__FILE__, debug
# information) as "src" and "deps", not the build machine's directories.
cflags="-ffile-prefix-map=$work=src -ffile-prefix-map=$root=deps"
cppflags="" ldflags=""
if [ -n "$zlib" ]; then
    # The zlib module finds this zlib through its run path (the package
    # rewrites run paths relative to the package).
    cppflags="-I$zlib/include" ldflags="-L$zlib/lib -Wl,-rpath,$zlib/lib"
fi
(cd "$src" && ./configure --prefix="$prefix" --enable-shared --with-ensurepip=install \
    CFLAGS="$cflags${CFLAGS:+ $CFLAGS}" CPPFLAGS="$cppflags" LDFLAGS="$ldflags") \
    > "$work/python.configure.log" 2>&1 || { tail -40 "$work/python.configure.log"; exit 1; }
make -C "$src" -j "$jobs" > "$work/python.build.log" 2>&1 || { tail -40 "$work/python.build.log"; exit 1; }
make -C "$src" install > "$work/python.install.log" 2>&1 || { tail -40 "$work/python.install.log"; exit 1; }
# The interpreter finds libpython beside itself.
patchelf --set-rpath '$ORIGIN/../lib' "$prefix/bin/python$series"
# The licence and the licences of the software CPython incorporates (expat,
# libmpdec, HACL* and others, Doc/license.rst).
mkdir -p "$prefix/share/licenses/python"
cp "$src/LICENSE" "$prefix/share/licenses/python/LICENSE"
cp "$src/Doc/license.rst" "$prefix/share/licenses/python/license.rst"
# The modules that must build (the build skips a module without its library).
"$prefix/bin/python3" -I -c "import ctypes, bz2, lzma, zlib, _uuid, pyexpat, _decimal" ||
    { echo "error: a standard module the package needs did not build" >&2; grep -A12 -i 'necessary bits' "$work/python.build.log" >&2; exit 1; }
grep -A12 -i -E 'necessary bits|failed to build|missing' "$work/python.build.log" || true
echo "built $prefix in $(( $(date +%s) - start )) s"

[ "$packages" = 0 ] || install_packages
