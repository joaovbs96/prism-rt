#!/bin/bash
# Lists the render devices PrismRT can use.
. "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/env_setup.sh"
exec "$PRISM_PKG/bin/PrismRT" --list-devices
