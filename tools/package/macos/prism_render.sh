#!/bin/bash
# Command-line renderer. No arguments: renders the bundled Cornell box to
# cornell_box.png in the current folder; otherwise the arguments go to PrismRT.
. "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/env_setup.sh"
if [ $# -eq 0 ]; then
    exec "$PRISM_PKG/bin/PrismRT" --scene "$PRISM_PKG/bin/assets/scenes/CornellBox/CornellBox.usda" --camera /World/Camera \
        --spp 128 --output cornell_box.png
fi
exec "$PRISM_PKG/bin/PrismRT" "$@"
