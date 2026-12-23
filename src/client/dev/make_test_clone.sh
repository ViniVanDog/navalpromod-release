#!/usr/bin/env bash
# A Promod copy of the game for development, without touching the original:
#   client/dev/make_test_clone.sh "<Steam>/steamapps/common/Naval Action" <dest>
# Files are hard links (symbolic links across file systems), so the copy takes
# no extra disk, except Client.exe, Client_Data/Managed and Config, which are copied
# because the patcher and the game write there. Then builds the client and
# patches the copy.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
src="$(cd "${1:?source game folder}" && pwd)"
dest="${2:?destination folder}"
[[ -f "$src/Client_Data/Managed/Assembly-CSharp.dll" ]] || { echo "$src is not a Naval Action folder" >&2; exit 1; }
link() { cp -al "$1" "$2" 2>/dev/null || cp -as "$1" "$2"; }
if [[ ! -e "$dest/Client.exe" ]]; then
    mkdir -p "$dest/Client_Data"
    for entry in "$src"/*; do
        name="$(basename "$entry")"
        case "$name" in
            Client_Data) ;;
            Config|Client.exe) cp -a "$entry" "$dest/" ;;
            *) link "$entry" "$dest/" ;;
        esac
    done
    for entry in "$src"/Client_Data/*; do
        name="$(basename "$entry")"
        if [[ "$name" == Managed ]]; then cp -a "$entry" "$dest/Client_Data/"; else link "$entry" "$dest/Client_Data/"; fi
    done
    echo "copied $src -> $dest"
fi
NA_GAME_DIR="$src" bash "$here/build.sh"
# Engine fixes on, and at most 4 job workers: the copy runs under Proton.
dotnet "$here/patcher/bin/promod-patcher.dll" --game "$dest" --loader "$here/loader/bin/Promod.Client.dll" --engine on --workers 4
dotnet "$here/uiexport/bin/promod-uiexport.dll" --game "$dest"
echo "run it: client/dev/run_proton.sh \"$dest\""
