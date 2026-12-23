#!/bin/bash
# prism_package_env_settings: the macOS and Linux package launchers' env_setup.sh clear inherited
# PRISM_*, PXR_* and PYTHON* settings but keep the user settings their README documents
# (PRISM_CACHE_DIR, PRISM_DEVICE, the PRISM_USDVIEW_* colour and dome light settings and, on
# macOS, PRISM_METAL_IR_CONVERTER). There is one name per setting: PRISMRT_* names do nothing.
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
      PRISM_USDVIEW_OCIO_VIEW PRISM_USDVIEW_DEFAULT_DOME_LIGHT"
for platform in macos linux; do
    script="$source_dir/tools/package/$platform/env_setup.sh"
    for variable in $kept; do
        expect "$platform: $variable kept" "a b" "$(value_of "$script" $variable "$variable=a b")"
    done
    converter=$([ $platform = macos ] && echo "/x/libmetalirconverter.dylib" || echo "<unset>")
    expect "$platform: PRISM_METAL_IR_CONVERTER" "$converter" \
        "$(value_of "$script" PRISM_METAL_IR_CONVERTER PRISM_METAL_IR_CONVERTER=/x/libmetalirconverter.dylib)"
    for variable in PRISM_WORKING_SPACE PRISM_MDL_COMPILE_MODE PRISM_DXC PXR_PLUGINPATH_DEBUG PYTHONSTARTUP; do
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
[ $failures -eq 0 ] || exit 1
echo "package env settings: ok"
