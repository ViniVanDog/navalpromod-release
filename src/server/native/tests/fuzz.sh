#!/usr/bin/env bash
# Fuzzes what the battle server reads from the network (fuzz_packets.cpp)
# with libFuzzer, AddressSanitizer and UndefinedBehaviorSanitizer, for
# SECONDS (default 300). Needs clang and the RakNet objects native/build.sh
# caches (build the battle server first). Crashes land in native/fuzz/.
#   bash native/tests/fuzz.sh [SECONDS]
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
native="$(cd "$here/.." && pwd)"
third="$native/../third_party"
objects="$native/.build/host"
seconds="${1:-300}"
[[ -d $objects ]] || { echo "no $objects: run native/build.sh first" >&2; exit 1; }
# The battle server's other files, built here with the sanitizers too; the
# RakNet and zlib objects from native/build.sh (local_battle.cpp is included
# by the target itself).
build="$native/.build/fuzz"
mkdir -p "$build" "$native/bin" "$native/fuzz/corpus"
flags=(-std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -w
       -D_RAKNET_SUPPORT_TwoWayAuthentication=0 -I"$third/RakNet/Source" -I"$third/zlib")
own=()
for source in "$native"/*.cpp; do
    [[ $(basename "$source") == local_battle.cpp ]] && continue
    object="$build/$(basename "${source%.cpp}").o"
    [[ -f $object && ! $source -nt $object ]] || clang++ "${flags[@]}" -c "$source" -o "$object"
    own+=("$object")
done
library=()
for source in "$third"/RakNet/Source/*.cpp "$third"/zlib/*.c; do
    object=$objects/$(basename "${source%.*}").o
    [[ -f $object ]] && library+=("$object")
done
clang++ "${flags[@]}" -fsanitize=fuzzer "$here/fuzz_packets.cpp" "${own[@]}" "${library[@]}" -pthread \
    -o "$native/bin/promod-fuzz-packets"
cd "$native/fuzz"
"$native/bin/promod-fuzz-packets" -max_total_time="$seconds" -max_len=4096 -print_final_stats=1 corpus
