#!/usr/bin/env bash
# The installer when Steam's Naval Action is another build, on the real game
# (var/test/builds; the Steam folder is only read). Steam's folder is stood
# in for by the game's files with the two largest data files cut short (2.7 of
# 4.6 GB, and the disk is most of the time); installer.sh copies the game
# whole. The "new build" is that with one private field renamed in
# Assembly-CSharp.dll and one byte changed in Client.exe.
#   1. an older installer's copy (data shared with Steam's folder, a format 1
#      manifest) that also holds a player's own files and a Wine prefix with
#      its link out of the copy;
#   2. the new build in Steam's folder: refused for a new copy; the copy
#      there is kept on the known build and patched again;
#   3. with --allow-unknown-build: made again from the new build, the fixes
#      found by pattern, the missing game member named;
#   4. stopped half way back to the known build: an update that only finds
#      the other build refuses, one with the known build finishes it, and the
#      copy then holds Steam's files, every one its own;
#   5. --share-files: an update keeps the choice.
#   After each: the player's files and what the link leads to are untouched.
#   NA_GAME_DIR=/path/to/Naval\ Action bash client/tests/installer-builds.sh
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
client=$(cd "$here/.." && pwd)
: "${NA_GAME_DIR:?set NA_GAME_DIR to your Naval Action folder (it holds Client_Data/)}"
export NA_GAME_DIR
bash "$client/build.sh" >/dev/null
dotnet build "$client/installer/Promod.Installer.csproj" -c Release -o "$client/installer/bin/test" -v quiet -nologo >/dev/null
install=(dotnet "$client/installer/bin/test/promod-install.dll")
patcher=(dotnet "$client/patcher/bin/promod-patcher.dll")
var=$(cd "$client/../.." && pwd)/var/test/builds
copy=$var/copy steam=$var/steam new=$var/new-build log=$var/installer.log
fail() { echo "FAIL  $* (after $SECONDS s)" >&2; [[ ! -s $log ]] || tail -20 "$log" >&2; exit 1; }
ok() { echo "ok    $* ($SECONDS s)"; }
rm -rf "$var"
mkdir -p "$var"
trap 'rm -rf "$var"' EXIT
export XDG_DATA_HOME="$var/xdg/data" XDG_CONFIG_HOME="$var/xdg/config"
run() { "${install[@]}" "$@" > "$log" 2>&1; }
said() { grep -qF -- "$1" "$log" || fail "not said: $1"; }
theirs() {   # the player's files, and what the link leads to
    [[ $(cat "$copy/backup/mine.txt" "$copy/play.sh" "$copy/NAPromod/kept.txt" "$var/outside/home/letters.txt") == $'mine\nplay\nkept\nletters' ]] \
        || fail "$1: the player's files, or files outside the copy, changed"
}

mkdir -p "$steam"
big=(Client_Data/resources.assets.resS Client_Data/resources.resource)
tar -C "$NA_GAME_DIR" "${big[@]/#/--exclude=./}" --exclude=./Client_Data/resources.assets -cf - . | tar -C "$steam" -xf -
ln "$NA_GAME_DIR/Client_Data/resources.assets" "$steam/Client_Data/" 2>/dev/null || cp -p "$NA_GAME_DIR/Client_Data/resources.assets" "$steam/Client_Data/"   # 1.6 GB, only read
for file in "${big[@]}"; do head -c 8M "$NA_GAME_DIR/$file" > "$steam/$file"; done
cp -al "$steam" "$new"   # the same files under other names, but for two of its own
rm "$new/Client.exe" "$new/Client_Data/Managed/Assembly-CSharp.dll"
python3 - "$steam" "$new" <<'PY'
import sys
steam, new = sys.argv[1:]
name = "/Client_Data/Managed/Assembly-CSharp.dll"
data = open(steam + name, "rb").read()
assert data.count(b"\0mucRoomManager\0") == 1
open(new + name, "wb").write(data.replace(b"\0mucRoomManager\0", b"\0mucRoomMANAGER\0"))
exe = bytearray(open(steam + "/Client.exe", "rb").read())
exe[0x1000] ^= 0xff
open(new + "/Client.exe", "wb").write(exe)
PY

echo "== an older installer's copy"
run --game "$steam" --target "$copy" --yes --no-shortcut --no-link --workers 3 --share-files || fail "install --share-files"
python3 - "$copy/NAPromod-copy.json" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
assert m["share"] is True and m["files"] and len(m["game"]) > 1000, (m["share"], len(m["files"]), len(m["game"]))
json.dump({"format": 1, "files": m["files"]}, open(sys.argv[1], "w"))
PY
mkdir -p "$var/outside/home" "$copy/backup" "$copy/.protonprefix/pfx/dosdevices"
echo letters > "$var/outside/home/letters.txt"
echo mine > "$copy/backup/mine.txt"; echo play > "$copy/play.sh"; echo kept > "$copy/NAPromod/kept.txt"
ln -s "$var/outside" "$copy/.protonprefix/pfx/dosdevices/z:"
ok "--share-files: data linked to Steam's, the choice and the game's files recorded"

echo "== a build Promod does not know"
if run --game "$new" --target "$var/refused" --yes --no-shortcut --no-link; then fail "an unknown build was installed"; fi
said "--allow-unknown-build"
[[ ! -e $var/refused && ! -e $var/refused.partial ]] || fail "a refused install left files"
run --game "$new" --target "$copy" --yes --no-shortcut --no-link --workers 3 || fail "rerun with another build in Steam's folder"
said "the copy keeps the build Promod knows"
"${patcher[@]}" --game "$copy" --verify >/dev/null || fail "the kept copy does not verify"
theirs "kept"
ok "refused for a new copy; the copy there keeps the known build"

echo "== --allow-unknown-build"
run --game "$new" --target "$copy" --yes --no-shortcut --no-link --workers 3 --allow-unknown-build || fail "--allow-unknown-build"
said "making the copy again from it"
said "Client.exe (unknown build): at most 3 job workers; one ReleaseSemaphore per signal"
said "lacks 1 game members"
said "JabberManagerClient::mucRoomManager (private)"
cmp -s "$copy/Client_Data/Managed/Assembly-CSharp.pristine.dll" "$new/Client_Data/Managed/Assembly-CSharp.dll" || fail "not the new build"
theirs "made again"
ok "made again from the new build, fixes by pattern, the missing game member named"

echo "== stopped half way"
"${install[@]}" --update --target "$copy" --game "$steam" > "$log" 2>&1 & going=$!
for _ in $(seq 600); do [[ -e $copy/NAPromod-copy.rebuilding ]] && break; kill -0 "$going" 2>/dev/null || break; sleep 0.1; done
sleep 0.1
kill -9 "$going" 2>/dev/null || true
wait "$going" 2>/dev/null || true
[[ -e $copy/NAPromod-copy.rebuilding ]] || fail "the rebuild was over before it could be stopped"
if run --update --target "$copy" --game "$new"; then fail "an update patched a half-made copy"; fi
said "an earlier run stopped while making the copy again"
run --update --target "$copy" --game "$steam" || fail "finishing the stopped rebuild"
said "finishing it"
[[ ! -e $copy/NAPromod-copy.rebuilding ]] || fail "the marker is still there"
"${patcher[@]}" --game "$copy" --verify >/dev/null || fail "the finished copy does not verify"
theirs "finished"
# Every game file but the copy's own is Steam's, byte for byte, and none is shared.
python3 - "$steam" "$copy" <<'PY' || fail "the copy is not Steam's game"
import filecmp, json, os, sys
steam, copy = sys.argv[1:]
wrong = []
for folder, _, names in os.walk(steam):
    for name in names:
        path = os.path.relpath(os.path.join(folder, name), steam)
        if name.endswith(".log") or name == "steam_appid.txt" or path == "Client.exe" or path.startswith(("Config/", "NAPromod/")) \
                or path == "Client_Data/Managed/Assembly-CSharp.dll":
            continue
        a, b = os.path.join(steam, path), os.path.join(copy, path)
        if not os.path.exists(b) or os.path.samefile(a, b) or not filecmp.cmp(a, b, shallow=False):
            wrong.append(path)
left = [os.path.join(d, f) for d, _, fs in os.walk(copy) for f in fs if f.endswith(".promod-new")]
shared = json.load(open(copy + "/NAPromod-copy.json"))["files"]
if wrong or left or shared:
    print("wrong:", wrong[:5], "left over:", left[:5], "shared:", shared[:2], file=sys.stderr)
    sys.exit(1)
PY
ok "an update without the known build refuses; the next one finishes it: Steam's files, all the copy's own"

echo "== --share-files is kept"
run --game "$steam" --target "$copy" --yes --no-shortcut --no-link --share-files || fail "rerun with --share-files"
run --update --target "$copy" || fail "--update of a copy that shares"
said "(--share-files)"
[[ "$copy/Client_Data/resources.assets" -ef "$steam/Client_Data/resources.assets" ]] || fail "an update undid --share-files"
[[ ! "$copy/Client.exe" -ef "$steam/Client.exe" ]] || fail "Client.exe is shared with Steam's"
theirs "shared"
ok "--share-files: an update keeps the choice"
echo "installer builds test passed"
