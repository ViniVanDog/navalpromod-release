#!/usr/bin/env bash
# Release builds of the native server binaries, in Docker (src/tools/docker/build.Dockerfile),
# into dist/ at the top of the repository:
#   dist/native/linux-x64/promod-battle     dist/native/linux-x64/promod-server
#   dist/native/linux-arm64/promod-battle   dist/native/linux-arm64/promod-server
#   dist/native/win-x64/promod-battle.exe   dist/native/win-x64/promod-server.exe
# promod-server is the C++ lobby.
# Only server/ is read; RakNet and zlib come from server/third_party/.
# The Linux lobbies must have TLS (https:// masters, tls_port): TLS=on makes
# a build without OpenSSL fail instead of quietly leaving it out.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$(cd .. && pwd)
image=promod-build:bullseye
docker build -q -t "$image" -f tools/docker/build.Dockerfile tools/docker >/dev/null
mkdir -p "$root/dist/native/linux-x64" "$root/dist/native/linux-arm64" "$root/dist/native/win-x64"
run() {
    # The repository keeps its own path inside, so paths built into the tests match the host's.
    docker run --rm --user "$(id -u):$(id -g)" -v "$root:$root" -w "$root/src" -e DIST="$root/dist" "$image" bash -c "$1"
}
run 'TARGET=linux OUT="$DIST/native/linux-x64/promod-battle" bash server/native/build.sh'
run 'TARGET=linux-arm64 OUT="$DIST/native/linux-arm64/promod-battle" bash server/native/build.sh'
run 'TARGET=windows OUT="$DIST/native/win-x64/promod-battle.exe" bash server/native/build.sh'
run 'TARGET=linux TLS=on bash server/lobby/build.sh && cp server/lobby/bin/promod-server "$DIST/native/linux-x64/"'
run 'TARGET=linux-arm64 TLS=on bash server/lobby/build.sh && cp server/lobby/bin/arm64/promod-server "$DIST/native/linux-arm64/"'
run 'TARGET=windows bash server/lobby/build.sh && cp server/lobby/bin/promod-server.exe "$DIST/native/win-x64/"'
if grep -aFl "$root" "$root"/dist/native/{linux-x64,linux-arm64,win-x64}/promod-*; then
    echo "native release binary contains a local build path" >&2
    exit 1
fi
ls -l "$root"/dist/native/*/
