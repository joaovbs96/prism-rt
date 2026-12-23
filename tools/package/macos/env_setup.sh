# Shared by the package launchers (sourced). Everything is relative to this
# file, so the folder can be extracted anywhere. Inherited PRISM_*, PXR_*,
# PYTHON* and Qt settings are cleared so a developer machine cannot change
# what the package loads. The user settings this package documents are kept:
# PRISM_CACHE_DIR, PRISM_DEVICE, PRISM_HYDRA_NATIVE_TASKS, PRISM_HYDRA_SETTINGS,
# PRISM_METAL_IR_CONVERTER and the
# PRISM_USDVIEW_* settings below.
_prism_pkg="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
for _prism_var in $(env | cut -d= -f1); do
    case "$_prism_var" in PRISM_CACHE_DIR|PRISM_DEVICE|PRISM_HYDRA_NATIVE_TASKS|PRISM_HYDRA_SETTINGS|PRISM_USDVIEW_COLOR_CORRECTION|PRISM_USDVIEW_OCIO_DISPLAY|PRISM_USDVIEW_OCIO_VIEW|PRISM_USDVIEW_DEFAULT_DOME_LIGHT|PRISM_METAL_IR_CONVERTER) ;; PRISM_*|PXR_*|PYTHON*|QT_*) unset "$_prism_var" ;; esac
done
unset MDL_SDK_ROOT _prism_var
export PRISM_PKG="$_prism_pkg"
unset _prism_pkg

export PYTHONNOUSERSITE=1
export PYTHONPATH="$PRISM_PKG/lib/python:$PRISM_PKG/usd/lib/python:$PRISM_PKG/lib/usd/plugins/prism/usdview_plugins"
export PXR_PLUGINPATH_NAME="$PRISM_PKG/lib/usd/plugins/prism/resources:$PRISM_PKG/lib/usd/plugins/prism/usdview_plugins/prismUsdview"

export PRISM_MATERIALX_LIBRARY_PATH="$PRISM_PKG/materialx/libraries"
# OpenUSD's MaterialX plugin (usdMtlx) otherwise looks in the build machine's MaterialX.
export PXR_MTLX_STDLIB_SEARCH_PATHS="$PRISM_PKG/materialx/libraries"
export PRISM_MATERIALX_MDL="$PRISM_PKG/materialx/libraries/mdl"
export PRISM_MATERIALX_MDL_LIBRARIES="$PRISM_PKG/materialx/libraries/mdl"
export MDL_SDK_ROOT="$PRISM_PKG/mdl"
export PRISM_MDL_SDK_ROOT="$PRISM_PKG/mdl"
export PRISM_DXC_DEFAULT="$PRISM_PKG/dxc/dxc"

# Shader and material caches persist between runs (and between versions of
# this package) in the per-user cache folder. Set PRISM_CACHE_DIR before
# running a launcher to move them.
# Colour management: PrismRT's default OpenColorIO config, also used by
# usdview's openColorIO colour correction. Set OCIO to another config or URI
# before running a launcher to change both.
# With the studio config, usdview starts on its Un-tone-mapped view: OpenUSD's
# colour correction cannot apply the config's default ACES 2.0 views (they need
# LUT textures it does not create), and their viewport colours are not reliable. A
# PRISM_USDVIEW_OCIO_VIEW set before running a launcher wins; default keeps
# the config's default view.
if [ -z "${OCIO:-}" ]; then
    export OCIO="ocio://studio-config-latest"
    export PRISM_USDVIEW_OCIO_VIEW="${PRISM_USDVIEW_OCIO_VIEW:-Un-tone-mapped}"
fi
# usdview starts in openColorIO; PRISM_USDVIEW_COLOR_CORRECTION=sRGB,
# disabled or saved (usdview's last mode) chooses otherwise, and
# PRISM_USDVIEW_OCIO_VIEW (with PRISM_USDVIEW_OCIO_DISPLAY) another view.
# usdview starts with its default dome light enabled (PrismRT uses it only
# for stages without lights of their own); PRISM_USDVIEW_DEFAULT_DOME_LIGHT=off
# starts with it disabled, saved keeps usdview's last setting.
# The device is chosen automatically (Metal GPU, else CPU). Override it with
# PRISM_DEVICE=cpu or metal. A build with Apple's Metal shader converter
# headers compiles through the converter when it is installed (not bundled):
# PRISM_METAL_IR_CONVERTER names its library when it is not in /usr/local/lib.
