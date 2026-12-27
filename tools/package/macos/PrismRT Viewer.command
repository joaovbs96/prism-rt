#!/bin/bash
# Starts PrismRT Viewer from the Finder: a double click opens this file in the Terminal.
exec "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/prism_viewer.sh" "$@"
