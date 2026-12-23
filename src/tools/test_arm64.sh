#!/usr/bin/env bash
# Runs the Arm (linux-arm64) builds' tests on an x86 PC, under qemu-user in
# the release build image: the C++ lobby's suite and the battle server's
# self-test. Build them first with tools/build_native.sh.
#
#   src/tools/test_arm64.sh
#
# Needs src/server/gamedata/ (tools/prepare.py).
set -euo pipefail
cd "$(dirname "$0")/.."
root=$(cd .. && pwd)
image=promod-build:bullseye
docker build -q -t "$image" -f tools/docker/build.Dockerfile tools/docker >/dev/null
[[ -d server/gamedata ]] || { echo "src/server/gamedata/ is missing: run tools/prepare.py" >&2; exit 1; }
# The repository keeps its own path inside.
docker run --rm --user "$(id -u):$(id -g)" -v "$root:$root" -w "$root/src/server" \
    -e PROMOD_GAMEDATA="$root/src/server/gamedata" -e PROMOD_SERVER_ROOT="$root/src/server" -e DIST="$root/dist" -e PROMOD_QEMU_USER=1 "$image" bash -c '
set -euo pipefail
arm="qemu-aarch64-static -L /usr/aarch64-linux-gnu"
g=gamedata
echo "== lobby tests (arm64)"
$arm lobby/bin/arm64/promod-lobby-tests
echo "== battle server self-test (arm64)"
$arm "$DIST/native/linux-arm64/promod-battle" --self-test --database $g/Database \
    --ship-data $g/extracted/ships --combat-data $g/extracted/combat --item-catalog $g/extracted/items/modules.txt
'
