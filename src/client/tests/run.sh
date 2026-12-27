#!/usr/bin/env bash
# Builds and runs the client logic tests (plain .NET 8; no game needed).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
dotnet build "$here/Promod.Client.Tests.csproj" -c Release -o "$here/bin" -v quiet -nologo
# The arena pack the server ships (git-ignored; its check is skipped without it).
export PROMOD_ARENAS="${PROMOD_ARENAS:-$here/../../server/arenas}"
# The committed release key, and a release signed by sign_release.py with a
# throwaway key (openssl): the loader's own check must accept both.
export PROMOD_RELEASE_PUB="${PROMOD_RELEASE_PUB:-$here/../../server/release-key.pub.pem}"
sample=$(mktemp -d)
trap 'rm -rf "$sample"' EXIT
printf 'MZ sample installer' > "$sample/promod-install-win-x64.exe"
(cd "$sample" && sha256sum promod-install-win-x64.exe > SHA256SUMS)
printf '{"servers": ["203.0.113.7:27960", "official.example.org"], "rulesetHashes": ["abc123"]}' > "$sample/official.json"
python3 "$here/../../tools/sign_release.py" keygen --key "$sample/key.pem" --public "$sample/key.pub.pem" > /dev/null
python3 "$here/../../tools/sign_release.py" sign "$sample" --key "$sample/key.pem" --version 9.9.9 \
    --download-base "https://github.com/o/r/releases/download/v{version}/" > /dev/null
export PROMOD_SIGNED_SAMPLE="$sample"
export PROMOD_LOADER_SOURCES="$here/../loader"
# Where the arena maker cut its Caribbean arenas, and their hashes (no heights).
export PROMOD_CARIBBEAN_PIECES="$here/caribbean-pieces.json"
# Answers of a real lobby, a few of each kind (names made up), for the checks
# of what a hostile server may send. PROMOD_DAMAGED: how many damaged ones.
export PROMOD_LOBBY_ANSWERS="${PROMOD_LOBBY_ANSWERS:-$here/lobby-answers.jsonl}"
dotnet "$here/bin/promod-client-tests.dll"
# The installer's copy logic on fake game folders, and the engine fixes found
# by pattern on made-up bytes (PROMOD_CLONE_DIR: a btrfs or XFS folder, to
# check clones too).
dotnet build "$here/installer-logic/Promod.Installer.Tests.csproj" -c Release -o "$here/installer-logic/bin" -v quiet -nologo
dotnet "$here/installer-logic/bin/promod-installer-tests.dll"
