#!/bin/bash
# usdview with the PrismRT renderer. No scene (or only options): the bundled
# Cornell box through its camera (usdview's free camera starts inside the sky
# for this scene).
. "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/env_setup.sh"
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
