#!/usr/bin/env bash
# Builds and runs the bots' sailing tests (bot_sailing_tests.cpp): a real
# BattleServer stepped without a socket or the game's data. Needs the objects
# native/build.sh caches, so build the battle server first.
#   --measure   prints tables instead: collisions, time stuck, broadsides, CPU
# Output: native/bin/promod-bot-sailing-tests.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
native="$(cd "$here/.." && pwd)"
third="$native/../third_party"
objects="$native/.build/host"
[[ -d $objects ]] || { echo "no $objects: run native/build.sh first" >&2; exit 1; }
linked=()
for object in "$objects"/*.o; do
    [[ $(basename "$object") == local_battle.o ]] || linked+=("$object")  # the test includes local_battle.cpp
done
mkdir -p "$native/bin"
g++ -std=c++17 -fpermissive -O2 -w -D_RAKNET_SUPPORT_TwoWayAuthentication=0 -I"$third/RakNet/Source" \
    -I"$third/zlib" -I"$third/doctest" "$here/bot_sailing_tests.cpp" "${linked[@]}" -pthread \
    -o "$native/bin/promod-bot-sailing-tests"
"$native/bin/promod-bot-sailing-tests" --table "$native/../data/nostalgia_sailing.tsv" "$@"
