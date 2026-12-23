#!/usr/bin/env bash
# The lobby's unit tests as built for Windows (tools/build_native.sh), under
# Wine: what only Windows does otherwise, such as replacing a file that is
# already there. release.sh runs it; without Wine it says so and passes.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."
command -v wine > /dev/null || { echo "skip  the lobby's Windows unit tests (no Wine)"; exit 0; }
work="$(mktemp -d -p lobby/bin)"; trap 'rm -rf "$work"' EXIT
PROMOD_TEST_TMP="Z:$PWD/$work" WINEDEBUG=-all timeout 300 wine lobby/bin/promod-lobby-tests.exe
