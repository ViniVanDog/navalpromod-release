#!/usr/bin/env bash
# Builds the headless battle probe (a test client that joins the battle server
# the way the game does) into tools/battle_probe/bin/battle-probe. It links the
# RakNet objects native/build.sh caches, so build the battle server first.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
server=$(cd "$here/../.." && pwd)
raknet=$server/third_party/RakNet/Source
objects=$server/native/.build/host
[[ -d $objects ]] || { echo "no $objects: run native/build.sh first" >&2; exit 1; }
linked=()
for source in "$raknet"/*.cpp; do
    object=$objects/$(basename "${source%.cpp}").o
    [[ -f $object ]] || { echo "missing $object: run native/build.sh" >&2; exit 1; }
    linked+=("$object")
done
mkdir -p "$here/bin"
g++ -std=c++17 -fpermissive -O2 -w -D_RAKNET_SUPPORT_TwoWayAuthentication=0 -I"$raknet" \
    "$here/battle_probe.cpp" "${linked[@]}" -pthread -o "$here/bin/battle-probe"
echo "Built $here/bin/battle-probe"
