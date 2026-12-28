#!/bin/bash
# Adds PrismRT Viewer to the application menu of the user who runs it; --remove takes it out again.
# The entry names this folder: run it again after you move the folder.
set -euo pipefail
data="${XDG_DATA_HOME:-$HOME/.local/share}"
applications="$data/applications"
entry="$applications/prismrt-viewer.desktop"
# Most systems do not know USD and MaterialX files.
types="$data/mime/packages/prismrt-viewer.xml"

case "${1-}" in
"")
    folder="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"
    template="$(cat "$folder/share/applications/prismrt-viewer.desktop")"
    # A desktop entry reads backslashes twice in Exec, within the quotes too, and once in Icon.
    program="$(sed -e 's/[\\"`$]/\\&/g' -e 's/\\/\\\\/g' -e 's/%/%%/g' <<< "$folder/prism_viewer.sh")"
    icon="$(sed 's/\\/\\\\/g' <<< "$folder/share/icons/prismrt-viewer.png")"
    mkdir -p "$applications" "${types%/*}"
    cat "$folder/share/mime/packages/prismrt-viewer.xml" > "$types.part"
    mv "$types.part" "$types"
    while IFS= read -r line; do
        case "$line" in
        Exec=*) line="Exec=\"$program\" %f" ;;
        Icon=*) line="Icon=$icon" ;;
        esac
        printf '%s\n' "$line"
    done <<< "$template" > "$entry.part"
    mv "$entry.part" "$entry"
    echo "PrismRT Viewer is in your application menu ($entry)."
    ;;
--remove)
    rm -f "$entry" "$types"
    echo "PrismRT Viewer is no longer in your application menu."
    ;;
*)
    echo "usage: add_to_menu.sh [--remove]" >&2
    exit 2
    ;;
esac
# The desktop reads both folders through a list that these programs write.
if [ -d "${types%/*}" ] && command -v update-mime-database > /dev/null; then
    update-mime-database "$data/mime" || true
fi
if command -v update-desktop-database > /dev/null; then
    update-desktop-database "$applications" || true
fi
