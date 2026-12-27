#!/usr/bin/env bash
# local-server.sh OUT.zip: the server for the game's Offline / LAN page, which
# the installers carry: the Windows server and only what it needs to run.
# Reads dist/native/win-x64 (tools/build_native.sh), dist/gamedata.pak and the
# arena pack in server/arenas (ARENAS=<folder>: another one).
set -euo pipefail
src="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
dist="${DIST:-$src/../dist}"
out="$(realpath -m "$1")"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/native/bin" "$(dirname "$out")"
cp "$dist/native/win-x64/promod-server.exe" "$dist/gamedata.pak" "$stage/"
cp "$dist/native/win-x64/promod-battle.exe" "$stage/native/bin/"
cp -r "$src/server/data" "$src/server/rulesets" "$stage/"
python3 "$src/server/tools/ship_arenas.py" "${ARENAS:-$src/server/arenas}" "$stage/arenas"
cp "$src/server/server.cfg.example" "$src/../LICENSE" "$src/../docs/NOTICE" "$stage/"
rm -f "$out"
(cd "$stage" && zip -qr "$out" .)
