#!/usr/bin/env bash
# Builds and runs the battle server's guard tests (battle_guard.h, captain_guns.h) and the
# tests of its other data-free parts (battle_tests.cpp, attribute_tests.cpp).
# No game data needed. Output: native/bin/promod-battle-guard-tests.
#   bash native/tests/run.sh [MORE_TESTS.cpp...] [-- DOCTEST_OPTIONS]
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
native="$(cd "$here/.." && pwd)"
more=()
while (( $# )) && [[ $1 != -- ]]; do more+=("$1"); shift; done
shift "$(( $# > 0 ))"
mkdir -p "$native/bin"
g++ -std=c++17 -O1 -Wall -Wextra -pthread -I"$native/../third_party/doctest" "$here/guard_tests.cpp" "${more[@]}" \
    "$here/battle_tests.cpp" "$here/attribute_tests.cpp" "$native/water_sim.cpp" "$native/ship_attributes.cpp" \
    "$native/design_data.cpp" "$native/ship_motion.cpp" "$native/damage.cpp" "$native/flooding.cpp" -o "$native/bin/promod-battle-guard-tests"
"$native/bin/promod-battle-guard-tests" "$@"
