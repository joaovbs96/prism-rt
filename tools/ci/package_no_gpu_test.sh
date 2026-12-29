#!/usr/bin/env bash
# Tests a Linux package (tools/package_linux.py) on a machine without a GPU,
# a GPU driver, a Vulkan loader or OpenGL: the package-usdview-test stage of
# tools/ci/manylinux/Containerfile runs it in the clean manylinux image with
# those removed, and it runs on any such machine as well.
#
#   package_no_gpu_test.sh [--usdview] [--compare <prism_compare_images>] [--sdk <dir>]
#                          [--sdk-release <dir>] [--viewer <its archive>] <package archive> <work dir>
#
# 1. Unpacks the archive into <work dir>/package.
# 2. Fails if the system has libvulkan.so.1 or libGL.so.1 (ldconfig -p, and
#    the system library folders).
# 3. Runs ldd on every ELF file of the package and fails on a library or
#    symbol version not found. --usdview (the package with usdview): the files
#    outside the command line's path (Qt, usdview's GL libraries) may miss
#    only the graphics and windowing libraries the package leaves to the
#    system; bin/PrismRT, libprism and libprism_usd may miss nothing.
# 4. Renders the bundled Cornell box twice with --device auto on the
#    launchers' environment (env_setup.sh) and compares the two images
#    exactly (prism_compare_images --exact, default from PATH); the first must
#    be finite and not black.
# 5. Checks the render's log for the CPU fallback and its reason (no Vulkan
#    loader).
# 6. Checks that --device vulkan fails, naming the missing loader.
# 7. With --sdk <dir> (the public headers in <dir>/include, consumer.cpp and
#    render.cpp of tests/sdk_consumer in <dir>): builds both against those
#    headers and the package's lib/ with the system's C++ compiler, runs them
#    (render.cpp renders 16x16 through the public API on the CPU fallback),
#    then checks again that no Vulkan loader or libGL is installed.
# 8. With --sdk-release <dir> (tests/sdk_release, beside tests/sdk_package):
#    its run_release_test.cmake on the unpacked package (-DPACKAGE_DIR): a
#    project that finds the package's CMake package alone, links Prism::prism
#    and renders on the CPU, and the missing component's message.
# 9. Moves the package to another folder, whose name has a space: the Cornell
#    box again, the same pixels, and with --sdk-release step 8 again.
# 10. With --viewer <its archive> (tools/package_viewer.py): unpacks PrismRT Viewer's package into a folder
#    whose name has a space; its launcher says the version.
#
# The logs of each step stay in <work dir>/logs.
set -euo pipefail

usdview=0 compare=prism_compare_images sdk="" sdk_release="" viewer=""
while [ $# -gt 0 ]; do
    case $1 in
        --usdview) usdview=1; shift ;;
        --compare) compare=$2; shift 2 ;;
        --sdk) sdk=$2; shift 2 ;;
        --sdk-release) sdk_release=$2; shift 2 ;;
        --viewer) viewer=$2; shift 2 ;;
        -*) echo "unknown option $1" >&2; exit 2 ;;
        *) break ;;
    esac
done
if [ $# -ne 2 ]; then
    echo "usage: $0 [--usdview] [--compare <prism_compare_images>] [--sdk <dir>] [--sdk-release <dir>]" \
         "[--viewer <its archive>] <package archive> <work dir>" >&2
    exit 2
fi
archive=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
mkdir -p "$2"
work=$(cd "$2" && pwd)
logs=$work/logs
rm -rf "$work/package" "$work/moved package" "$work/viewer package" "$work/renders" "$work/sdk" "$work/sdk-release" "$logs"
mkdir -p "$work/package" "$work/renders" "$work/cache" "$work/home" "$logs"

fail() { echo "FAIL: $*" >&2; exit 1; }
pass() { echo "ok: $*"; }

# The messages of src/device/vulkan/vulkan_loader.cpp and src/device/device.cpp
# (the CPU fallback) and src/session/renderer.cpp (a device requested
# explicitly) when the loader is missing.
loader_reason="vulkan: libvulkan.so.1 could not be loaded: libvulkan.so.1: cannot open shared object file"
fallback_note="no GPU device available ($loader_reason"
fallback_end="; install the Vulkan loader); using the CPU device"
requested_error="the vulkan device was requested: no GPU device available ($loader_reason"

# 2. No Vulkan loader and no libGL on the system.
check_no_gpu_libraries() {  # check_no_gpu_libraries <when>
    local found
    if found=$(ldconfig -p | grep -E '(^|[[:space:]])lib(vulkan|GL)\.so\.1([[:space:]]|$)'); then
        echo "$found" >&2
        fail "$1: ldconfig lists the Vulkan loader or libGL"
    fi
    found=$(find /lib /lib64 /usr/lib /usr/lib64 /usr/local/lib /usr/local/lib64 \
                \( -name 'libvulkan.so.1*' -o -name 'libGL.so.1*' \) 2>/dev/null || true)
    [ -z "$found" ] || { echo "$found" >&2; fail "$1: the system library folders hold the Vulkan loader or libGL"; }
    pass "$1: no libvulkan.so.1 or libGL.so.1 on the system"
}

# 1. Unpack. A root without the archive's user ids (a user namespace) cannot restore its owners.
tar --no-same-owner -xzf "$archive" -C "$work/package"
# The top-level folder is prismrt-<version>, the archive holds nothing else.
top=$(ls "$work/package")
[ "$(printf '%s\n' "$top" | wc -l)" -eq 1 ] && case $top in prismrt-*) true ;; *) false ;; esac ||
    fail "$(basename "$archive") does not hold one prismrt-<version> folder: $top"
package=$work/package/$top
[ -x "$package/bin/PrismRT" ] || fail "$(basename "$archive") has no $top/bin/PrismRT"
[ -f "$package/lib/prism_shaders.pack" ] || fail "$(basename "$archive") has no $top/lib/prism_shaders.pack"
pass "unpacked $(basename "$archive") ($(du -sm "$package" | cut -f1) MiB)"

check_no_gpu_libraries "before the tests"

# 3. ldd on every ELF file. The libraries the usdview package leaves to the
#    system (tools/package_linux.py): graphics and windowing.
#    Qt's platform plug-ins and theme also name the desktop's toolkit (GTK).
system_graphics='^lib(GL|EGL|GLX|OpenGL|GLESv[12].*|GLdispatch|X11|X11-xcb|xcb.*|X[a-z]+|xkbcommon.*|fontconfig|freetype'
system_graphics+='|dbus-1|wayland-.*|drm|gbm|gtk-3|gdk-3|gdk_pixbuf-2\.0|pango.*|cairo.*|atk-1\.0)\.so'
# The command line's own files and prismrt's modules: nothing may be missing.
cli_files=" bin/PrismRT lib/libprism.so lib/libprism_usd.so "
elf_count=0 gui_count=0 bad=0
: > "$logs/ldd.log"
while IFS= read -r -d '' file; do
    [ "$(head -c 4 "$file" | tr -d '\0')" = $'\x7fELF' ] || continue
    relative=${file#"$package"/}
    output=$(ldd "$file" 2>&1) || true
    case $output in *"not a dynamic executable"*|*"statically linked"*) continue ;; esac
    elf_count=$((elf_count + 1))
    printf '== %s\n%s\n' "$relative" "$output" >> "$logs/ldd.log"
    missing=$(printf '%s\n' "$output" | grep 'not found' || true)
    [ -n "$missing" ] || continue
    if [ $usdview = 1 ] && [[ $cli_files != *" $relative "* ]] && [[ $relative != lib/python/prismrt/* ]] &&
       ! printf '%s\n' "$missing" | grep -v -E "^[[:space:]]*[^[:space:]]+ => not found$" | grep -q . &&
       ! printf '%s\n' "$missing" | awk '{print $1}' | grep -v -E "$system_graphics" | grep -q .; then
        gui_count=$((gui_count + 1))
        echo "$relative: $(printf '%s\n' "$missing" | awk '{print $1}' | sort -u | tr '\n' ' ')" >> "$logs/ldd_system_graphics.log"
        continue
    fi
    echo "$relative:" >&2
    printf '%s\n' "$missing" >&2
    bad=1
done < <(find "$package" -type f -print0)
[ $bad = 0 ] || fail "ELF files of the package need libraries the system does not have (ldd: not found)"
[ "$elf_count" -gt 0 ] || fail "no ELF file found in the package"
if [ $usdview = 1 ]; then
    pass "ldd: $elf_count ELF files; $gui_count outside the command line's path miss only system graphics libraries" \
         "($logs/ldd_system_graphics.log)"
else
    pass "ldd: $elf_count ELF files, nothing missing"
fi

# The launchers' environment, the caches in the work folder.
run_package() {  # run_package <log> <command...>
    local log=$1
    shift
    ( export PRISM_CACHE_DIR="$work/cache" XDG_CACHE_HOME="$work/cache" HOME="$work/home"
      # shellcheck disable=SC1091
      . "$package/env_setup.sh"
      cd "$work/renders"
      "$@" ) > "$log" 2>&1
}

# 4. The Cornell box twice on --device auto, the same pixels.
scene=$package/bin/assets/scenes/CornellBox/CornellBox.usda
[ -f "$scene" ] || fail "the package has no bin/assets/scenes/CornellBox/CornellBox.usda"
render_args=(--scene "$scene" --camera /World/Camera --width 64 --height 64 --spp 4 --adaptive-threshold 0
             --seed 0)
for name in a b; do
    run_package "$logs/render_$name.log" "$package/bin/PrismRT" "${render_args[@]}" --device auto \
            --output "$work/renders/$name.exr" ||
        { tail -n 40 "$logs/render_$name.log" >&2; fail "the render to $name.exr failed"; }
    [ -s "$work/renders/$name.exr" ] || fail "the render wrote no $name.exr"
done
"$compare" "$work/renders/a.exr" "$work/renders/b.exr" --exact > "$logs/compare.log" 2>&1 ||
    { cat "$logs/compare.log" >&2; fail "the two renders differ (prism_compare_images --exact)"; }
"$compare" "$work/renders/a.exr" --expect-mean 0 --mean-tolerance 1000 --min-peak 0.01 > "$logs/mean.log" 2>&1 ||
    { cat "$logs/mean.log" >&2; fail "a.exr is black or has a non-finite pixel"; }
pass "two 64x64 renders on --device auto, identical: $(tail -n 1 "$logs/compare.log"); $(tail -n 1 "$logs/mean.log")"

# 5. The CPU fallback and why.
for name in a b; do
    grep -qF "$fallback_note" "$logs/render_$name.log" && grep -qF "$fallback_end" "$logs/render_$name.log" ||
        { cat "$logs/render_$name.log" >&2; fail "render_$name.log does not give the CPU fallback's reason"; }
done
pass "fallback: $(grep -F "$fallback_note" "$logs/render_a.log" | head -n 1)"

# 6. --device vulkan fails, naming the loader.
if run_package "$logs/render_vulkan.log" "$package/bin/PrismRT" "${render_args[@]}" --device vulkan \
       --output "$work/renders/vulkan.exr"; then
    cat "$logs/render_vulkan.log" >&2
    fail "--device vulkan succeeded without a Vulkan loader"
fi
grep -qF "$requested_error" "$logs/render_vulkan.log" ||
    { cat "$logs/render_vulkan.log" >&2; fail "--device vulkan failed without naming the missing loader"; }
[ ! -e "$work/renders/vulkan.exr" ] || fail "--device vulkan wrote an image"
pass "--device vulkan fails: $(grep -F "$requested_error" "$logs/render_vulkan.log" | head -n 1)"

# 7. A program against the public headers and the package's libprism.
if [ -n "$sdk" ]; then
    sdk=$(cd "$sdk" && pwd)
    [ -f "$sdk/include/prism/renderer.h" ] || fail "$sdk/include has no prism/renderer.h"
    compiler=${CXX:-c++}
    mkdir -p "$work/sdk"
    for program in consumer render; do
        "$compiler" -std=c++20 -O1 -I "$sdk/include" "$sdk/$program.cpp" -o "$work/sdk/$program" \
            -L "$package/lib" -lprism -Wl,-rpath,"$package/lib" > "$logs/sdk_build_$program.log" 2>&1 ||
            { cat "$logs/sdk_build_$program.log" >&2; fail "building $program.cpp against the package failed"; }
    done
    run_package "$logs/sdk_consumer.log" "$work/sdk/consumer" ||
        { cat "$logs/sdk_consumer.log" >&2; fail "the consumer program failed"; }
    run_package "$logs/sdk_render.log" "$work/sdk/render" auto ||
        { cat "$logs/sdk_render.log" >&2; fail "the public API render failed"; }
    grep -qx "device: cpu (.*)" "$logs/sdk_render.log" && grep -qF "$fallback_note" "$logs/sdk_render.log" ||
        { cat "$logs/sdk_render.log" >&2; fail "the public API render did not fall back to the CPU with the reason"; }
    pass "public API ($("$compiler" --version | head -n 1)): $(grep '^rendered' "$logs/sdk_render.log")"
    check_no_gpu_libraries "after the compiler and the programs"
fi

# 8. The package's CMake package: a project that finds it alone and renders
#    on the CPU. The program finds libprism through its run path, without the
#    launchers' environment. Unix Makefiles: the image has no Ninja.
check_sdk_release() {  # check_sdk_release <log> <what>
    local log=$1
    ( export PRISM_CACHE_DIR="$work/cache" XDG_CACHE_HOME="$work/cache" HOME="$work/home"
      cmake -DPACKAGE_DIR="$package" -DCONFIG=RelWithDebInfo -DSOURCE="$sdk_release" -DWORK="$work/sdk-release" \
          -DGENERATOR="Unix Makefiles" -P "$sdk_release/run_release_test.cmake" ) > "$log" 2>&1 ||
        { tail -n 40 "$log" >&2; fail "the program built with find_package(Prism) on $2 failed"; }
    grep -q "sdk release: ok" "$log" ||
        { tail -n 40 "$log" >&2; fail "$(basename "$log") does not end with its ok line"; }
    pass "find_package(Prism) on $2: $(grep '^centre' "$log")"
}
if [ -n "$sdk_release" ]; then
    sdk_release=$(cd "$sdk_release" && pwd)
    [ -f "$sdk_release/run_release_test.cmake" ] || fail "$sdk_release has no run_release_test.cmake"
    check_sdk_release "$logs/sdk_release.log" "the package"
fi

# 9. The package moved: nothing in it names the folder it was in.
moved="$work/moved package/tools/$top"
rm -rf "$work/moved package"
mkdir -p "$(dirname "$moved")"
mv "$package" "$moved"
package=$moved
scene=$package/bin/assets/scenes/CornellBox/CornellBox.usda
render_args[1]=$scene
run_package "$logs/render_moved.log" "$package/bin/PrismRT" "${render_args[@]}" --device auto \
        --output "$work/renders/moved.exr" ||
    { tail -n 40 "$logs/render_moved.log" >&2; fail "the render of the moved package failed"; }
"$compare" "$work/renders/a.exr" "$work/renders/moved.exr" --exact > "$logs/compare_moved.log" 2>&1 ||
    { cat "$logs/compare_moved.log" >&2; fail "the moved package renders another image (prism_compare_images --exact)"; }
pass "the moved package renders the same image"
[ -z "$sdk_release" ] || check_sdk_release "$logs/sdk_release_moved.log" "the moved package"

# 10. The viewer opens Vulkan and the window system only for its window.
if [ -n "$viewer" ]; then
    mkdir "$work/viewer package"
    tar --no-same-owner -xzf "$viewer" -C "$work/viewer package"
    launcher=$(echo "$work/viewer package"/prismrt-viewer-*/prism_viewer.sh)
    "$launcher" --version > "$logs/viewer.log" 2>&1 && grep -qF "(preview)" "$logs/viewer.log" ||
        { cat "$logs/viewer.log" >&2; fail "prism_viewer.sh --version does not say its version"; }
    pass "$(cat "$logs/viewer.log")"
fi
echo "package test passed: $(basename "$archive")"
