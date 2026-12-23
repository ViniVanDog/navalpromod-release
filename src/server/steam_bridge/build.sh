#!/usr/bin/env bash
# Build the Steam ticket bridge (only for verify_steam = on).
# Set STEAM_API_DIR to a folder with libsteam_api.so (Steamworks SDK
# redistributable or a dedicated-server runtime); never commit Valve binaries.
set -euo pipefail

bridge_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
steam_api_dir=${STEAM_API_DIR:?Set STEAM_API_DIR to the directory containing libsteam_api.so}
output=${1:-"$bridge_dir/steam-auth-bridge"}

test -f "$steam_api_dir/libsteam_api.so" || {
    echo "No libsteam_api.so in STEAM_API_DIR=$steam_api_dir" >&2
    exit 2
}

mkdir -p "$(dirname -- "$output")"
g++ -std=c++20 -O2 -Wall -Wextra -Werror \
    "$bridge_dir/steam_auth_bridge.cpp" \
    -L"$steam_api_dir" -Wl,-rpath,'$ORIGIN' -lsteam_api \
    -o "$output"
echo "Built $output"
