#!/usr/bin/env bash
# Start a patched copy under Proton (Linux):
#   client/dev/run_proton.sh <patched copy> [Client.exe arguments]
# The game takes its first argument as the name of its configuration and
# breaks every battle on another value, so "dev" (its default) goes before a
# leading flag.
# PROTON picks the Proton build (default: GE-Proton in compatibilitytools.d),
# PROMOD_PREFIX the Wine prefix (default: <copy>/.protonprefix).
set -euo pipefail
game="$(cd "${1:?patched game folder}" && pwd)"
shift
if [[ "${1:-}" == -* ]]; then set -- dev "$@"; fi
STEAM_ROOT="${STEAM_ROOT:-$HOME/.steam/steam}"
PROTON="${PROTON:-$(ls -d "$STEAM_ROOT"/compatibilitytools.d/GE-Proton*/proton 2>/dev/null | sort -V | tail -1)}"
[[ -x "$PROTON" ]] || { echo "set PROTON to a proton script" >&2; exit 1; }
export STEAM_COMPAT_CLIENT_INSTALL_PATH="$STEAM_ROOT"
export STEAM_COMPAT_DATA_PATH="${PROMOD_PREFIX:-$game/.protonprefix}"
mkdir -p "$STEAM_COMPAT_DATA_PATH"
cd "$game"
echo "Promod log: $game/NAPromod/promod.log"
exec "$PROTON" run "$game/Client.exe" "$@"
