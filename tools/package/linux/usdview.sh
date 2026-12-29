#!/bin/bash
# usdview with the PrismRT renderer. No scene (or only options): the bundled
# Cornell box through its camera (usdview's free camera starts inside the sky
# for this scene).
_prism_qpa="${QT_QPA_PLATFORM:-}"  # env_setup.sh clears QT_*
. "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/env_setup.sh"
# On Wayland the NVIDIA driver gives usdview OpenGL ES, for which its shaders do
# not compile: use X11 (XWayland) and tell PyOpenGL, which follows the session.
# A QT_QPA_PLATFORM set before this launcher runs wins.
if [ -n "$_prism_qpa" ]; then
    export QT_QPA_PLATFORM="$_prism_qpa"
elif [ -n "${DISPLAY:-}" ]; then
    export QT_QPA_PLATFORM=xcb
elif [ -n "${WAYLAND_DISPLAY:-}" ]; then
    echo "usdview needs X11 or XWayland, and DISPLAY is not set: its viewport may stay black." >&2
fi
case "${QT_QPA_PLATFORM:-}" in
    xcb | xcb:*) export PYOPENGL_PLATFORM="${PYOPENGL_PLATFORM:-glx}" ;;
esac
unset _prism_qpa
# usdview's Hydra Settings dialog has no scroll bar: list the everyday settings there.
export PRISM_HYDRA_SETTINGS="${PRISM_HYDRA_SETTINGS:-basic}"
# usdview's own selection highlight needs PrismRT's tasks (docs/hydra_settings.md): the
# stock task cannot highlight a single instance.
export PRISM_HYDRA_NATIVE_TASKS="${PRISM_HYDRA_NATIVE_TASKS:-1}"
# prismUsdview keeps usdview's saved colour correction and default dome light
# unless these name a start-up state: this launcher starts in openColorIO with
# the default dome light on. "saved" keeps usdview's own state.
export PRISM_USDVIEW_COLOR_CORRECTION="${PRISM_USDVIEW_COLOR_CORRECTION:-openColorIO}"
export PRISM_USDVIEW_DEFAULT_DOME_LIGHT="${PRISM_USDVIEW_DEFAULT_DOME_LIGHT:-on}"
if [ $# -eq 0 ] || [ "${1#-}" != "$1" ]; then
    exec "$PRISM_PKG/python/bin/python3" "$PRISM_PKG/usd/bin/usdview" \
        "$PRISM_PKG/bin/assets/scenes/CornellBox/CornellBox.usda" --camera /World/Camera "$@" --renderer PrismRT
fi
exec "$PRISM_PKG/python/bin/python3" "$PRISM_PKG/usd/bin/usdview" "$@" --renderer PrismRT
