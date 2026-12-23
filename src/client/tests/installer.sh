#!/usr/bin/env bash
# The installer on a copy of the game (var/test/installer-copy: as much free
# space as the game, less where the disk clones; the Steam folder is only read):
#   1. a first install with --yes: the copy is patched, its files its own
#      (none shared with Steam's), the engine fixes on with 3 job workers,
#      update.json says automatic updates off, asked;
#   2. --update --target on that copy, with automatic updates since turned
#      on: repaired from Steam's folder (a file taken out is taken again),
#      patched again and verified, the engine fixes and worker cap kept,
#      the player's update.json untouched;
#   3. --update on a folder that is not a Promod copy fails and changes nothing;
#   4. the navalpromod:// server links: the Linux handler and its desktop
#      entry (in var/test's own XDG folders, never your own), refreshed by
#      --update, taken away by --remove-link.
#   NA_GAME_DIR=/path/to/Naval\ Action bash client/tests/installer.sh
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
client=$(cd "$here/.." && pwd)
: "${NA_GAME_DIR:?set NA_GAME_DIR to your Naval Action folder (it holds Client_Data/)}"
export NA_GAME_DIR
dotnet build "$client/loader/Promod.Client.csproj" -c Release -o "$client/loader/bin" -v quiet -nologo >/dev/null
dotnet build "$client/patcher/Promod.Patcher.csproj" -c Release -o "$client/patcher/bin" -v quiet -nologo >/dev/null
dotnet build "$client/joinlink/Promod.JoinLink.csproj" -c Release -o "$client/joinlink/bin" -v quiet -nologo >/dev/null
# A stand-in for the Offline / LAN page's server (local-server.sh packs the real one).
packed=$(mktemp -d)
mkdir -p "$packed/native/bin"
echo "server one" > "$packed/promod-server.exe"; echo "battle one" > "$packed/native/bin/promod-battle.exe"
python3 -c 'import shutil, sys; shutil.make_archive(sys.argv[1], "zip", sys.argv[2])' "$packed.server" "$packed"
dotnet build "$client/installer/Promod.Installer.csproj" -c Release -o "$client/installer/bin/test" -p:LocalServerZip="$packed.server.zip" -v quiet -nologo >/dev/null
rm -rf "$packed" "$packed.server.zip"
install=(dotnet "$client/installer/bin/test/promod-install.dll")
patcher=(dotnet "$client/patcher/bin/promod-patcher.dll")
var=$(cd "$client/../.." && pwd)/var/test
copy=$var/installer-copy
fail() { echo "FAIL  $*" >&2; exit 1; }
rm -rf "$copy" "$copy.partial" "$var/xdg"
mkdir -p "$var"
trap 'rm -rf "$copy" "$copy.partial" "$var/not-a-copy" "$var/xdg"' EXIT
# Server links register for "the current user": here, a home of the test's own.
export XDG_DATA_HOME="$var/xdg/data" XDG_CONFIG_HOME="$var/xdg/config"
# The handler says a refusal in a desktop notice: not on your desktop.
mkdir -p "$var/xdg/quiet"
printf '#!/bin/sh\nexit 0\n' > "$var/xdg/quiet/notify-send"
chmod +x "$var/xdg/quiet/notify-send"
export PATH="$var/xdg/quiet:$PATH"
cap() { od -An -tu1 -j 4844627 -N1 "$copy/Client.exe" | tr -d ' '; }

echo "== first install"
"${install[@]}" --game "$NA_GAME_DIR" --target "$copy" --yes --no-shortcut --workers 3 > "$var/installer.log" 2>&1 \
    || { cat "$var/installer.log"; fail "first install"; }
grep -qx "Naval Action Promod - free software (GNU AGPL 3.0)" "$var/installer.log" || fail "no header line"
"${patcher[@]}" --game "$copy" --verify > /dev/null || fail "first install does not verify"
[[ $(cap) == 3 ]] || fail "worker cap $(cap), expected 3"
grep -q "item icons: 80$" "$var/installer.log" && [[ -s $copy/NAPromod/ui/Promod.ItemIcons.zip ]] || fail "item icons: $(grep "item icons" "$var/installer.log")"
tr -d ' \n' < "$copy/NAPromod/update.json" | grep -qx '{"auto":false,"asked":true}' || fail "update.json: $(cat "$copy/NAPromod/update.json")"
python3 - "$copy/NAPromod-copy.json" "$NA_GAME_DIR" <<'PY' || fail "NAPromod-copy.json: $(cat "$copy/NAPromod-copy.json")"
import json, os, sys
m = json.load(open(sys.argv[1]))
assert m["format"] == 2 and m["files"] == [] and os.path.samefile(m["source"], sys.argv[2]), m
PY
[[ $(cat "$copy/NAPromod/server/promod-server.exe") == "server one" && $(cat "$copy/NAPromod/server/native/bin/promod-battle.exe") == "battle one" ]] \
    || fail "no server for Offline / LAN games: $(grep -i "offline" "$var/installer.log")"
grep -q "shared with Steam's folder" "$var/installer.log" && fail "first install shared files with Steam's folder"
echo "ok    patched, files of its own, engine fixes with 3 workers, automatic updates off (asked)"
desktop="$XDG_DATA_HOME/applications/navalpromod-join.desktop"
[[ -x $copy/NAPromod/promod-join.sh ]] || fail "no link handler: $(grep -i 'server links' "$var/installer.log")"
grep -q "x-scheme-handler/navalpromod" "$desktop" || fail "no desktop entry for navalpromod://"
grep -q "x-scheme-handler/navalpromod=navalpromod-join.desktop" "$XDG_CONFIG_HOME/mimeapps.list" || fail "navalpromod:// is not the default"
sh "$copy/NAPromod/promod-join.sh" "navalpromod://203.0.113.7:27961/" 2>/dev/null || fail "the link handler refused a link"
sed -n 3p "$copy/NAPromod/join-link.txt" | grep -qx "203.0.113.7:27961" || fail "join-link.txt: $(cat "$copy/NAPromod/join-link.txt")"
if sh "$copy/NAPromod/promod-join.sh" 'navalpromod://203.0.113.7 -batchmode' 2>/dev/null; then fail "the link handler took a launch flag"; fi
rm -f "$copy/NAPromod/join-link.txt"
echo "ok    navalpromod:// links: handler, desktop entry, default handler; a link with anything but host and port is refused"

echo "== --update"
printf '{\n  "auto": true,\n  "asked": true\n}\n' > "$copy/NAPromod/update.json"
before=$(sha256sum "$copy/NAPromod/update.json")
echo "older server" > "$copy/NAPromod/server/promod-server.exe"; echo gone > "$copy/NAPromod/server/old-file"
mkdir -p "$copy/NAPromod/local/state"; echo career > "$copy/NAPromod/local/state/careers"
taken=$(cd "$copy" && find Client_Data -type f -name '*.assets' ! -path '*/Managed/*' | head -1)
rm "$copy/$taken"
"${install[@]}" --update --target "$copy" > "$var/installer.log" 2>&1 || { cat "$var/installer.log"; fail "--update"; }
grep -q "^Updated." "$var/installer.log" || fail "--update did not finish: $(cat "$var/installer.log")"
grep -q "^Repair: 1 files added." "$var/installer.log" && cmp -s "$copy/$taken" "$NA_GAME_DIR/$taken" \
    || fail "--update did not repair the copy from the manifest's Steam folder: $(grep -E 'Game:|Repair' "$var/installer.log")"
"${patcher[@]}" --game "$copy" --verify > /dev/null || fail "updated copy does not verify"
[[ $(cat "$copy/NAPromod/server/promod-server.exe") == "server one" && ! -e $copy/NAPromod/server/old-file && ! -e $copy/NAPromod/server.new ]] \
    || fail "the local server was not replaced"
[[ $(cat "$copy/NAPromod/local/state/careers") == career ]] || fail "the local games' careers were not kept"
[[ $(cap) == 3 ]] || fail "update changed the worker cap to $(cap)"
grep -q "engine fixes on" "$var/installer.log" || fail "engine fixes not kept: $(grep -i engine "$var/installer.log")"
[[ $(sha256sum "$copy/NAPromod/update.json") == "$before" ]] || fail "update.json changed"
log="$copy/NAPromod/update/install.log"
grep -q "promod-install --update" "$log" && grep -q "^Updated." "$log" && grep -q "^Exit code 0." "$log" \
    || fail "--update left no install.log record: $(cat "$log" 2>&1)"
echo "ok    repaired from Steam's folder, patched again, engine fixes and cap kept, update.json kept, install.log written"

echo "== --update --wait-pid"
sleep 4 & game=$!
started=$SECONDS
"${install[@]}" --update --target "$copy" --wait-pid "$game" > "$var/installer.log" 2>&1 || { cat "$var/installer.log"; fail "--update --wait-pid"; }
(( SECONDS - started >= 3 )) || fail "--wait-pid did not wait for the game to exit"
grep -q "Waiting for the game (process $game) to close" "$var/installer.log" && grep -q "The game has closed." "$var/installer.log" \
    && grep -q "^Updated." "$var/installer.log" || fail "--wait-pid: $(cat "$var/installer.log")"
"${install[@]}" --update --target "$copy" --wait-pid "$game" > "$var/installer.log" 2>&1 || fail "--wait-pid on a closed game"
grep -q "has already closed" "$var/installer.log" || fail "--wait-pid on a closed game: $(cat "$var/installer.log")"
# Only the game is ended: a stand-in of its name, and beside it another program.
printf '#!/bin/bash\nwhile :; do sleep 1; done\n' > "$var/Client.exe"; chmod +x "$var/Client.exe"
"$var/Client.exe" & game=$!
started=$SECONDS
"${install[@]}" --update --target "$copy" --wait-pid "$game" > "$var/installer.log" 2>&1 || { kill "$game" 2>/dev/null; fail "--wait-pid on a stuck game"; }
kill -0 "$game" 2>/dev/null && { kill "$game"; fail "--wait-pid left a stuck game running"; }
grep -q "still running after a minute: ending it" "$var/installer.log" && grep -q "^Updated." "$var/installer.log" \
    || fail "--wait-pid on a stuck game: $(cat "$var/installer.log")"
(( SECONDS - started < 120 )) || fail "--wait-pid on a stuck game took $(( SECONDS - started )) s"
sleep 600 & other=$!
"${install[@]}" --update --target "$copy" --wait-pid "$other" > "$var/installer.log" 2>&1 || { kill "$other" 2>/dev/null; fail "--wait-pid on another program"; }
kill "$other" 2>/dev/null || fail "--wait-pid ended a program that is not the game"
grep -q "not the game: left running" "$var/installer.log" || fail "--wait-pid on another program: $(cat "$var/installer.log")"
rm -f "$var/Client.exe"
echo "ok    --wait-pid: waits for the game to exit, then updates; a game already gone is fine; a stuck one is ended after a minute, another program is not"

echo "== --update elsewhere"
mkdir -p "$var/not-a-copy"
if "${install[@]}" --update --target "$var/not-a-copy" > "$var/installer.log" 2>&1; then fail "--update accepted a non-copy"; fi
grep -q "is not a Promod copy" "$var/installer.log" || fail "$(cat "$var/installer.log")"
[[ -z $(ls -A "$var/not-a-copy") ]] || fail "--update wrote into a non-copy"
echo "ok    a folder that is not a Promod copy is refused"

echo "== --update --restart that fails"
# A stand-in for the game that counts its starts, in a folder no update can work on.
broken="$var/broken-copy"; rm -rf "$broken"; mkdir -p "$broken"
printf '#!/bin/bash\necho started >> "$(dirname "$0")/starts"\n' > "$broken/Client.exe"; chmod +x "$broken/Client.exe"
if "${install[@]}" --update --target "$broken" --restart > "$var/installer.log" 2>&1; then fail "a broken copy was updated"; fi
for _ in $(seq 20); do [[ -s $broken/starts ]] && break; sleep 0.2; done
sleep 1
[[ $(grep -c started "$broken/starts" 2>/dev/null) == 1 ]] || fail "the game did not start again exactly once: $(cat "$var/installer.log")"
grep -q "is not a Promod copy" "$broken/NAPromod/update/failed.txt" || fail "no note of why the update failed"
rm -rf "$broken"
echo "ok    a failed update starts the game again, once, and leaves it the reason"

echo "== --remove-link"
"${install[@]}" --remove-link --target "$copy" > "$var/installer.log" 2>&1 || { cat "$var/installer.log"; fail "--remove-link"; }
[[ ! -e $desktop && ! -e $copy/NAPromod/promod-join.sh ]] || fail "--remove-link left the handler"
echo "ok    --remove-link takes the links away from the copy"
echo "installer test passed"
