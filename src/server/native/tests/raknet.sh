#!/usr/bin/env bash
# Builds and runs the RakNet patch tests that need real sockets
# (raknet_tests.cpp). They link the RakNet objects native/build.sh caches, so
# build the battle server first. No game data needed. Uses 127.0.0.1 to
# 127.0.0.4 (Linux answers on all of 127.0.0.0/8).
# Output: native/bin/promod-raknet-tests.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
native="$(cd "$here/.." && pwd)"
raknet="$native/../third_party/RakNet/Source"
objects="$native/.build/host"
[[ -d $objects ]] || { echo "no $objects: run native/build.sh first" >&2; exit 1; }
linked=()
for source in "$raknet"/*.cpp; do
    object=$objects/$(basename "${source%.cpp}").o
    [[ -f $object ]] || { echo "missing $object: run native/build.sh" >&2; exit 1; }
    linked+=("$object")
done
mkdir -p "$native/bin"
g++ -std=c++17 -fpermissive -O1 -w -D_RAKNET_SUPPORT_TwoWayAuthentication=0 -I"$raknet" \
    -I"$native/../third_party/doctest" "$here/raknet_tests.cpp" "${linked[@]}" -pthread \
    -o "$native/bin/promod-raknet-tests"
"$native/bin/promod-raknet-tests"
