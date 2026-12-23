#!/usr/bin/env bash
# Build the release files into dist/ at the top of the repository (nothing is uploaded):
#   promod-server-<version>-linux-x64.tar.gz    ready to run: server/promod-server (the C++
#   promod-server-<version>-linux-arm64.tar.gz  lobby) and server/native/bin/promod-battle,
#   promod-server-<version>-win-x64.zip         prebuilt for that OS (tools/build_native.sh,
#                                               Docker), the source, gamedata.pak (encoded game
#                                               data, made from server/gamedata/) and the arena
#                                               pack server/arenas
#   promod-arenas-<profile>.tar.gz              the arena pack in server/arenas
#   promod-install-{win-x64.exe,linux-x64}  the client installers (NA_GAME_DIR)
#   release.json, release.json.sig           the signed manifest of all of these
#                                            (tools/sign_release.py; the key stays
#                                            in ~/.config/navalpromod)
# Usage: NA_GAME_DIR=".../Naval Action" src/tools/release.sh [--no-installers]
# PROMOD_DOWNLOAD_BASE (optional) is where the files will also be published,
# such as https://github.com/OWNER/REPO/releases/download/v{version}/: the
# signed manifest then lists each file's address there, which clients and
# servers try before the master (sign_release.py). Upload the files there
# under the same names.
# Paths below are relative to src/; LICENSE, README.md and docs/ (with NOTICE)
# come from the top of the repository.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
top=$(cd .. && pwd)
dist=$top/dist
mkdir -p "$dist"

version=$(sed -n 's/.*kVersion = "\(.*\)";/\1/p' server/lobby/web.h)
[ -n "$version" ] || { echo "no kVersion in server/lobby/web.h" >&2; exit 1; }
client_version=$(sed -n 's/.*public const string Text = "\(.*\)";/\1/p' client/loader/LobbySession.cs)
[ "$client_version" = "$version" ] || { echo "client Version.Text $client_version != lobby $version" >&2; exit 1; }
# What ships is what is committed: no change and no untracked file anywhere
# under src/ (the lobby build compiles every .cpp it finds, the installer is
# built from client/).
[ -z "$(git status --porcelain --untracked-files=all -- .)" ] ||
    { echo "src/ has uncommitted or untracked files:" >&2; git status --short --untracked-files=all -- . >&2; exit 1; }
# Every release freezes the state its servers write, so later versions are
# checked to load it (tools/e2e_state.py, the saved-state test).
[ -f "server/tests/state/$version/expect.json" ] || {
  echo "no frozen saved state for $version: in src/server run" >&2
  echo "  python3 tools/e2e_state.py --make $version" >&2
  echo "then commit server/tests/state/$version" >&2; exit 1; }
tools/build_native.sh
server/lobby/tests/windows.sh > "$dist/lobby-tests-windows.txt" 2>&1 || { tail -40 "$dist/lobby-tests-windows.txt" >&2; exit 1; }
(cd server && python3 -m promod_server.datapack --out "$dist/gamedata.pak")
arenas=server/arenas
profile=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["profile"])' "$arenas/server/manifest.json")
case $profile in promod-ocean-*) ;; *) echo "$arenas is not an ocean-base pack ($profile)" >&2; exit 1 ;; esac
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
made=()
for os in linux-x64 linux-arm64 win-x64; do
  name="promod-server-$version-$os"
  git -C "$top" archive --format=tar --prefix="$name/" HEAD:src server | tar -x -C "$stage"
  git -C "$top" archive --format=tar --prefix="$name/" HEAD LICENSE README.md docs | tar -x -C "$stage"
  mkdir -p "$stage/$name/server/native/bin" "$stage/$name/server/arenas/server" "$stage/$name/server/arenas/client"
  cp "$dist/gamedata.pak" "$stage/$name/server/"
  cp $arenas/maps.json "$stage/$name/server/arenas/"
  cp $arenas/server/height_terrain_navigation.png $arenas/server/manifest.json "$stage/$name/server/arenas/server/"
  cp $arenas/client/promod-arenas.zip "$stage/$name/server/arenas/client/"
  if [ $os != win-x64 ]; then
    install -m 755 "$dist/native/$os/promod-battle" "$stage/$name/server/native/bin/"
    install -m 755 "$dist/native/$os/promod-server" "$stage/$name/server/"
    tar -C "$stage" -czf "$dist/$name.tar.gz" "$name"
    made+=("$name.tar.gz")
  else
    cp "$dist/native/win-x64/promod-battle.exe" "$stage/$name/server/native/bin/"
    cp "$dist/native/win-x64/promod-server.exe" "$stage/$name/server/"
    rm -f "$dist/$name.zip"
    (cd "$stage" && zip -qr "$dist/$name.zip" "$name")
    made+=("$name.zip")
  fi
  echo "$dist/${made[-1]}"
done

tar -C "$arenas" -czf "$dist/promod-arenas-$profile.tar.gz" --transform "s,^\.,promod-arenas-$profile," \
  -C "$top/docs" ./NOTICE -C "$root/$arenas" ./maps.json ./server/height_terrain_navigation.png ./server/manifest.json ./client/promod-arenas.zip
echo "$dist/promod-arenas-$profile.tar.gz"
made+=("promod-arenas-$profile.tar.gz")

if [ "${1:-}" != --no-installers ]; then
  # No installer whose item list is not the servers' (it once showed 37 of 42
  # modules under another item's name): the audit stops the release.
  (cd server && bash lobby/build.sh >/dev/null && python3 tools/item_audit.py)
  DIST="$dist" client/installer/publish.sh
  made+=(promod-install-win-x64.exe promod-install-linux-x64)
fi
(cd "$dist" && sha256sum -- "${made[@]}" > SHA256SUMS)
echo "$dist/SHA256SUMS"
# The signed manifest clients and servers update from (release-notes.txt in
# dist/ gives its notes). Without the project's key the release is unsigned:
# a master serving it offers no update.
key=${PROMOD_RELEASE_KEY:-$HOME/.config/navalpromod/release-key.pem}
if [ -f "$key" ]; then
  python3 tools/sign_release.py sign "$dist" --key "$key"
else
  rm -f "$dist/release.json" "$dist/release.json.sig"
  echo "no release key at $key: release.json not signed (no updates will be offered)" >&2
fi
# The files as a host gets them: checksums, contents, and the Linux and
# Windows (Wine) servers started from the unpacked archive through a draft.
python3 tools/check_release.py "$dist"
