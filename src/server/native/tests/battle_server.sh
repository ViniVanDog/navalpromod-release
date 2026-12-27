#!/usr/bin/env bash
# Builds and runs the battle server's in-process tests (battle_server_tests.cpp):
# repair kits, ammunition, guns knocked out, fires, flooding, magazine blasts,
# client frames (chat, ship events), the Promod lobby commands,
# dev chat commands and a late join, each on a real BattleServer. Needs the
# game data (gamedata/, arenas/) and the objects native/build.sh caches, so
# build the battle server first. Uses UDP ports 29891 to 29954 on this machine.
# Output: native/bin/promod-battle-server-tests.
#   [MORE_TESTS=FILE] bash native/tests/battle_server.sh [DOCTEST_OPTIONS]   FILE: more test cases to build in
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
native="$(cd "$here/.." && pwd)"
third="$native/../third_party"
objects="$native/.build/host"
[[ -d $objects ]] || { echo "no $objects: run native/build.sh first" >&2; exit 1; }
more=()
[[ -n ${MORE_TESTS:-} ]] && more=(-DMORE_TESTS="\"$(realpath "$MORE_TESTS")\"")
linked=()
for object in "$objects"/*.o; do
    [[ $(basename "$object") == local_battle.o ]] || linked+=("$object")  # the test includes local_battle.cpp
done
mkdir -p "$native/bin"
g++ -std=c++17 -fpermissive -O1 -w "${more[@]}" -D_RAKNET_SUPPORT_TwoWayAuthentication=0 -I"$third/RakNet/Source" \
    -I"$third/zlib" -I"$third/doctest" "$here/battle_server_tests.cpp" "${linked[@]}" -pthread \
    -o "$native/bin/promod-battle-server-tests"
folder="$(mktemp -d)"
trap 'rm -rf "$folder"' EXIT
mapfile -t flags < <(python3 "$here/battle_server_setup.py" "$folder")
"$native/bin/promod-battle-server-tests" "$@" -- "${flags[@]}"
