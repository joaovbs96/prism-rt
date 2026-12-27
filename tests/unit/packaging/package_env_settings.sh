#!/bin/bash
# prism_package_env_settings: the macOS and Linux package launchers' env_setup.sh keep the user
# settings their README documents, with a space in the value, and clear PRISM_DXC and inherited
# PXR_* and PYTHON* settings (prism_package_launcher_variables_test checks every documented variable).
# There is one name per setting: PRISMRT_* names do nothing.
# Sources each script in an empty environment (env -i).
# Usage: package_env_settings.sh <source dir>
set -u
source_dir=$1
failures=0
value_of() { # <env_setup.sh> <variable> <assignments...>: the variable after sourcing, or <unset>
    local script=$1 variable=$2
    shift 2
    env -i HOME="$HOME" PATH=/usr/bin:/bin "$@" /bin/bash -c '
        . "$1" > /dev/null 2>&1
        eval "echo \"\${$2:-<unset>}\""' _ "$script" "$variable"
}
expect() { # <description> <expected> <actual>
    if [ "$2" != "$3" ]; then
        echo "FAILED: $1: expected '$2', got '$3'"
        failures=$((failures + 1))
    fi
}
kept="PRISM_CACHE_DIR PRISM_DEVICE PRISM_USDVIEW_COLOR_CORRECTION PRISM_USDVIEW_OCIO_DISPLAY
      PRISM_USDVIEW_OCIO_VIEW PRISM_USDVIEW_DEFAULT_DOME_LIGHT PRISM_METAL_IR_CONVERTER"
for platform in macos linux; do
    script="$source_dir/tools/package/$platform/env_setup.sh"
    for variable in $kept; do
        expect "$platform: $variable kept" "a b" "$(value_of "$script" $variable "$variable=a b")"
    done
    for variable in PRISM_DXC PXR_PLUGINPATH_DEBUG PYTHONSTARTUP; do
        expect "$platform: $variable cleared" "<unset>" "$(value_of "$script" $variable $variable=x)"
    done
    # The package's own settings replace inherited ones.
    expect "$platform: PRISM_DXC_DEFAULT is the package's" "pkg" \
        "$(value_of "$script" PRISM_DXC_DEFAULT PRISM_DXC_DEFAULT=/elsewhere/dxc | sed "s|^$source_dir/tools/package/$platform/dxc/dxc\$|pkg|")"
    # No PRISMRT_* layer.
    expect "$platform: PRISMRT_DEVICE does nothing" "<unset>" "$(value_of "$script" PRISM_DEVICE PRISMRT_DEVICE=cpu)"
    expect "$platform: PRISMRT_CACHE_DIR does nothing" "<unset>" \
        "$(value_of "$script" PRISM_CACHE_DIR PRISMRT_CACHE_DIR=/tmp/prismrt-cache)"
    if grep -n 'PRISMRT_' "$script"; then
        echo "FAILED: $platform: env_setup.sh still names PRISMRT_* settings"
        failures=$((failures + 1))
    fi
done
# The command-line package's prism_python.sh reads PRISM_PYTHON before env_setup.sh clears the
# inherited PRISM_* settings.
python_script="$source_dir/tools/package/linux/prism_python_system.sh"
python_check=$(env -i HOME="$HOME" PATH=/usr/bin:/bin PRISM_PYTHON=/nonexistent/python3 /bin/bash "$python_script" -c pass 2>&1)
case "$python_check" in
    *"PRISM_PYTHON=/nonexistent/python3 is not"*) ;;
    *) echo "FAILED: linux cli: PRISM_PYTHON not used: $python_check"; failures=$((failures + 1)) ;;
esac
if grep -n 'PRISMRT_' "$python_script"; then
    echo "FAILED: linux cli: prism_python.sh still names PRISMRT_* settings"
    failures=$((failures + 1))
fi
# The Linux usdview.sh picks X11 where there is a DISPLAY, keeps the user's QT_QPA_PLATFORM, and passes
# its arguments and usdview's exit code on. Runs a copy whose python3 prints what it gets.
package=$(mktemp -d)
trap 'rm -rf "$package"' EXIT
mkdir -p "$package/python/bin"
cp "$source_dir/tools/package/linux/env_setup.sh" "$source_dir/tools/package/linux/usdview.sh" "$package"
cat > "$package/python/bin/python3" << 'EOF'
#!/bin/bash
shift
echo "${QT_QPA_PLATFORM:-<unset>} ${PYOPENGL_PLATFORM:-<unset>} $(printf '[%s]' "$@")"
exit 7
EOF
chmod +x "$package/python/bin/python3"
usdview() { # <assignments...>: the platforms, the arguments, usdview's exit code, the lines on stderr
    local output code
    output=$(env -i HOME="$HOME" PATH=/usr/bin:/bin "$@" /bin/bash "$package/usdview.sh" "a b.usda" --camera /c \
        2> "$package/stderr")
    code=$?
    echo "$output $code $(grep -c 'needs X11 or XWayland' "$package/stderr")"
}
arguments="[a b.usda][--camera][/c][--renderer][PrismRT] 7"
expect "usdview.sh: Wayland and X11" "xcb glx $arguments 0" "$(usdview DISPLAY=:1 WAYLAND_DISPLAY=wayland-0)"
expect "usdview.sh: X11" "xcb glx $arguments 0" "$(usdview DISPLAY=:1)"
expect "usdview.sh: Wayland only" "<unset> <unset> $arguments 1" "$(usdview WAYLAND_DISPLAY=wayland-0)"
expect "usdview.sh: no display" "<unset> <unset> $arguments 0" "$(usdview)"
expect "usdview.sh: the user's wayland" "wayland <unset> $arguments 0" \
    "$(usdview DISPLAY=:1 WAYLAND_DISPLAY=wayland-0 QT_QPA_PLATFORM=wayland)"
expect "usdview.sh: the user's xcb with an option" "xcb:x=y glx $arguments 0" \
    "$(usdview DISPLAY=:1 QT_QPA_PLATFORM=xcb:x=y)"
expect "usdview.sh: the user's PYOPENGL_PLATFORM" "xcb egl $arguments 0" \
    "$(usdview DISPLAY=:1 PYOPENGL_PLATFORM=egl)"
# Every launcher finds its package also through a link in another folder. The package's programs are
# stand-ins that name themselves; the command-line package's prism_python.sh names its PYTHONPATH.
for platform in macos linux; do
    here="$package/$platform package"
    mkdir -p "$here/bin" "$here/python/bin" "$package/links $platform"
    here=$(cd "$here" && pwd -P)
    cp "$source_dir/tools/package/$platform/"*.sh "$here"
    for program in bin/PrismRT bin/prismrt-viewer python/bin/python3; do
        printf '#!/bin/bash\necho "$0"\n' > "$here/$program"
        chmod +x "$here/$program"
    done
    printf '#!/bin/bash\n[ "$1" = -c ] || echo "$PYTHONPATH"\n' > "$here/system python"
    chmod +x "$here/system python"
    for launcher in "$here/"*.sh; do
        name=${launcher##*/}
        [ "$name" != env_setup.sh ] || continue
        ln -s "$launcher" "$package/links $platform/$name"
        started=$(cd / && env -i HOME="$HOME" PATH=/usr/bin:/bin PRISM_PYTHON="$here/system python" \
            /bin/bash "$package/links $platform/$name" 2>&1)
        case "$started" in
            "$here/"*) ;;
            *) echo "FAILED: $platform: $name through a link: $started"; failures=$((failures + 1)) ;;
        esac
    done
done
[ $failures -eq 0 ] || exit 1
echo "package env settings: ok"
