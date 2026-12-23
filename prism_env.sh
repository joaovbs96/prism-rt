# Source this script (bash or zsh) before running PrismRT or usdview from a
# configured macOS/Linux build. Optional per-machine overrides belong in the
# ignored prism_local_env.sh or the PRISM_* environment variables documented
# in docs/hydra_settings.md.
# PRISM_BUILD_DIR names the build directory whose plugin, binaries and resources
# are used, relative to this script or absolute; default: the first of build-mac,
# build-linux and build that is configured. An installed copy, with its own
# prism-runtime.json beside it, ignores the variable.
if [ -n "${BASH_SOURCE:-}" ]; then _prism_script="${BASH_SOURCE[0]}"; else _prism_script="${(%):-%x}"; fi
_prism_root="$(cd "$(dirname "$_prism_script")" && pwd)"
[ -f "$_prism_root/prism_local_env.sh" ] && . "$_prism_root/prism_local_env.sh"

# Runtime roots recorded at configure time (prism-runtime.json).
_prism_config="$_prism_root/prism-runtime.json"
_prism_build=""
if [ -n "${PRISM_BUILD_DIR:-}" ] && [ ! -f "$_prism_config" ]; then
    case "$PRISM_BUILD_DIR" in /*) _prism_build="$PRISM_BUILD_DIR" ;; *) _prism_build="$_prism_root/$PRISM_BUILD_DIR" ;; esac
    _prism_config="$_prism_build/prism-runtime.json"
    [ -f "$_prism_config" ] || echo "prism_env.sh: PRISM_BUILD_DIR: no prism-runtime.json in $_prism_build" >&2
else
    for _candidate in "$_prism_root/build-mac/prism-runtime.json" "$_prism_root/build-linux/prism-runtime.json" \
        "$_prism_root/build/prism-runtime.json"; do
        [ -f "$_prism_config" ] || _prism_config="$_candidate"
    done
fi
_prism_json_raw() {  # a value of prism-runtime.json as written
    if command -v plutil >/dev/null 2>&1; then
        plutil -extract "$1" raw -o - "$_prism_config" 2>/dev/null
    else
        python3 -c "import json,sys; print(json.load(open(sys.argv[1])).get(sys.argv[2],''))" "$_prism_config" "$1" 2>/dev/null
    fi
}
_prism_json() {  # a root of prism-runtime.json; an installed one names them relative to its directory
    local value
    value="$(_prism_json_raw "$1")"
    case "$value" in
        ""|/*) printf '%s\n' "$value" ;;
        *) (cd "$(dirname "$_prism_config")/$value" 2>/dev/null && pwd) || printf '%s\n' "$(dirname "$_prism_config")/$value" ;;
    esac
}
if [ -f "$_prism_config" ]; then
    : "${PRISM_USD_ROOT:=$(_prism_json usdRoot)}"
    : "${PRISM_MATERIALX_ROOT:=$(_prism_json materialXRoot)}"
    : "${PRISM_MATERIALX_LIBRARY_PATH:=$(_prism_json materialXLibraries)}"
    : "${PRISM_MATERIALX_MDL:=$(_prism_json materialXMdl)}"
    : "${PRISM_MDL_SDK_ROOT:=$(_prism_json mdlSdkRoot)}"
    : "${PRISM_PYTHON_ROOT:=$(_prism_json pythonRoot)}"
    : "${PRISM_OIDN_RUNTIME:=$(_prism_json oidnRuntime)}"
    export PRISM_USD_ROOT PRISM_MATERIALX_ROOT PRISM_MATERIALX_LIBRARY_PATH PRISM_MATERIALX_MDL
    export PRISM_MDL_SDK_ROOT PRISM_PYTHON_ROOT PRISM_OIDN_RUNTIME
fi

# The build those roots came from: its binaries, Hydra plug-in and resources.
if [ -z "$_prism_build" ]; then
    _prism_build="$(dirname "$_prism_config")"
    [ "$_prism_build" = "$_prism_root" ] && _prism_build="$_prism_root/build-mac"
fi

# Command Line Tools work without an accepted Xcode license.
if [ "$(uname)" = "Darwin" ] && [ -z "${DEVELOPER_DIR:-}" ] &&
   [ -d /Library/Developer/CommandLineTools ]; then
    export DEVELOPER_DIR=/Library/Developer/CommandLineTools
fi

_prism_prepend() {  # _prism_prepend VAR dir...
    local var="$1"; shift
    local dir
    for dir in "$@"; do
        [ -n "$dir" ] && [ -d "$dir" ] || continue
        eval "local current=\"\${$var:-}\""
        case ":$current:" in *":$dir:"*) ;; *) eval "export $var=\"$dir\${current:+:\$current}\"" ;; esac
    done
}

_prism_libvar=LD_LIBRARY_PATH
[ "$(uname)" = "Darwin" ] && _prism_libvar=DYLD_LIBRARY_PATH
_prism_prepend "$_prism_libvar" \
    "${PRISM_USD_ROOT:+$PRISM_USD_ROOT/lib}" \
    "${PRISM_MATERIALX_ROOT:+$PRISM_MATERIALX_ROOT/lib}" \
    "${PRISM_MDL_SDK_ROOT:+$PRISM_MDL_SDK_ROOT/lib}" \
    "${PRISM_OIDN_RUNTIME:-}" \
    "$_prism_build/hydra/plugin"
# Every directory of the libraries the binaries link (prism-runtime.json's libraryDirs,
# ':'-separated, relative to the file in an install): installed binaries name none of them.
if [ -f "$_prism_config" ]; then
    _prism_rest="$(_prism_json_raw libraryDirs)"
    while [ -n "$_prism_rest" ]; do
        _prism_dir="${_prism_rest%%:*}"
        case "$_prism_rest" in *:*) _prism_rest="${_prism_rest#*:}" ;; *) _prism_rest="" ;; esac
        case "$_prism_dir" in
            /*) ;;
            *) _prism_dir="$(cd "$(dirname "$_prism_config")/$_prism_dir" 2>/dev/null && pwd)" ;;
        esac
        _prism_prepend "$_prism_libvar" "$_prism_dir"
    done
    unset _prism_rest _prism_dir
fi
_prism_prepend PATH \
    "${PRISM_USD_ROOT:+$PRISM_USD_ROOT/bin}" \
    "${PRISM_PYTHON_ROOT}" \
    "$_prism_build"
_prism_prepend PYTHONPATH \
    "${PRISM_USD_ROOT:+$PRISM_USD_ROOT/lib/python}" \
    "$_prism_root/tools/usdview_plugins"

if [ -d "$_prism_build/hydra/resources" ]; then
    _prism_prepend PXR_PLUGINPATH_NAME "$_prism_build/hydra/resources"
fi
_prism_installed="$(dirname "$_prism_root")/lib/usd/plugins/prism"
if [ -f "$_prism_installed/resources/plugInfo.json" ]; then
    _prism_prepend PXR_PLUGINPATH_NAME "$_prism_installed/resources" \
        "$_prism_installed/usdview_plugins/prismUsdview"
    _prism_prepend PYTHONPATH "$_prism_installed/usdview_plugins"
    _prism_prepend "$_prism_libvar" "$_prism_installed/plugin"
elif [ -f "$_prism_root/tools/usdview_plugins/prismUsdview/plugInfo.json" ]; then
    # usdview discovers the extension through its plugInfo.json, not PYTHONPATH.
    _prism_prepend PXR_PLUGINPATH_NAME "$_prism_root/tools/usdview_plugins/prismUsdview"
fi

# Optional pbrt-v4 and Mitsuba 3 scene plugins (docs/scene_plugins.md).
for _prism_scene_prefix in "${PRISM_USD_PBRT_ROOT:-}" "${PRISM_USD_MITSUBA_ROOT:-}"; do
    [ -n "$_prism_scene_prefix" ] || continue
    for _prism_scene_resources in "$_prism_scene_prefix"/plugin/usd/*/resources; do
        [ -f "$_prism_scene_resources/plugInfo.json" ] && _prism_prepend PXR_PLUGINPATH_NAME "$_prism_scene_resources"
    done
done
unset _prism_scene_prefix _prism_scene_resources

# OpenUSD's MaterialX plugin (usdMtlx): the same standard libraries as the renderer.
if [ -n "${PRISM_MATERIALX_LIBRARY_PATH:-}" ] && [ -z "${PXR_MTLX_STDLIB_SEARCH_PATHS:-}" ]; then
    export PXR_MTLX_STDLIB_SEARCH_PATHS="$PRISM_MATERIALX_LIBRARY_PATH"
fi
if [ -n "${PRISM_MATERIALX_LIBRARY_PATH:-}" ] && [ -z "${PRISM_MATERIALX_MDL:-}" ]; then
    export PRISM_MATERIALX_MDL="$PRISM_MATERIALX_LIBRARY_PATH/mdl"
fi
if [ -n "${PRISM_MDL_SDK_ROOT:-}" ]; then
    export MDL_SDK_ROOT="$PRISM_MDL_SDK_ROOT"
    [ -n "${PRISM_MATERIALX_MDL:-}" ] && export PRISM_MATERIALX_MDL_LIBRARIES="$PRISM_MATERIALX_MDL"
fi
: "${PYOPENGL_USE_ACCELERATE:=0}"
export PYOPENGL_USE_ACCELERATE
# PrismRT's default config, made explicit so that usdview's OpenColorIO colour
# correction (Hdx) shows the colour AOV through the same config. usdview then
# starts on the Un-tone-mapped view: Hdx cannot apply the studio config's
# default ACES 2.0 views (they need LUT textures it does not create) and shows a
# black viewport. PRISM_USDVIEW_OCIO_VIEW=default keeps the config's view.
if [ -z "${OCIO:-}" ]; then
    OCIO="ocio://studio-config-latest"
    : "${PRISM_USDVIEW_OCIO_VIEW:=Un-tone-mapped}"
    export PRISM_USDVIEW_OCIO_VIEW
fi
export OCIO
unset _prism_script _prism_root _prism_config _prism_candidate _prism_build _prism_installed _prism_libvar
unset -f _prism_json _prism_json_raw _prism_prepend
