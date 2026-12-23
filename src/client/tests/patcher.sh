#!/usr/bin/env bash
# The client patcher on a throwaway copy of the game's Managed/ folder:
# patch, verify every hook (promod-patcher --verify), patch again from the
# pristine copy and verify, restore and check the shipped assembly is back
# byte for byte, and that verify then fails.
#   NA_GAME_DIR=/path/to/Naval\ Action bash client/tests/patcher.sh
# Builds the loader and the patcher first (they compile against the game).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
client=$(cd "$here/.." && pwd)
: "${NA_GAME_DIR:?set NA_GAME_DIR to your Naval Action folder (it holds Client_Data/)}"
export NA_GAME_DIR
dotnet build "$client/loader/Promod.Client.csproj" -c Release -o "$client/loader/bin" -v quiet -nologo >/dev/null
dotnet build "$client/patcher/Promod.Patcher.csproj" -c Release -o "$client/patcher/bin" -v quiet -nologo >/dev/null
patcher=(dotnet "$client/patcher/bin/promod-patcher.dll")
loader=$client/loader/bin/Promod.Client.dll
known=$(grep -o 'KnownAssemblySha256 = "[0-9a-f]*"' "$client/patcher/PromodPatcher.cs" | cut -d'"' -f2)
game=$(mktemp -d)
trap 'rm -rf "$game"' EXIT
mkdir -p "$game/Client_Data"
cp -r "$NA_GAME_DIR/Client_Data/Managed" "$game/Client_Data/"
managed=$game/Client_Data/Managed
[[ $(sha256sum "$managed/Assembly-CSharp.dll" | cut -c1-64) == "$known" ]] \
    || { echo "the game's Assembly-CSharp.dll is not the known Steam build (patched already? verify the files in Steam)" >&2; exit 1; }

echo "== patch"
"${patcher[@]}" --game "$game" --loader "$loader"
"${patcher[@]}" --game "$game" --verify
echo "== patch again (from the pristine copy)"
"${patcher[@]}" --game "$game" --loader "$loader" >/dev/null
"${patcher[@]}" --game "$game" --verify >/dev/null
echo "ok    second patch verifies"
"${patcher[@]}" --game "$game" --check-loader "$loader" | grep -q "every game member it uses is in this build" \
    || { echo "FAIL  --check-loader on the known build: $("${patcher[@]}" --game "$game" --check-loader "$loader")" >&2; exit 1; }
echo "ok    --check-loader: the known build has every game member the loader uses"
# A build that renamed a private field the loader looks up by name: the same
# bytes but for that name, so the file stays readable.
python3 - "$game/Client_Data/Managed/Assembly-CSharp.dll" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
assert data.count(b"\0mucRoomManager\0") == 1
open(sys.argv[1], "wb").write(data.replace(b"\0mucRoomManager\0", b"\0mucRoomMANAGER\0"))
PY
if "${patcher[@]}" --game "$game" --check-loader "$loader" > "$game/check.txt"; then echo "FAIL  --check-loader missed a renamed private field" >&2; exit 1; fi
grep -q "lacks 1 game members" "$game/check.txt" && grep -q "JabberManagerClient::mucRoomManager (private)" "$game/check.txt" \
    || { echo "FAIL  --check-loader on a renamed private field: $(cat "$game/check.txt")" >&2; exit 1; }
"${patcher[@]}" --game "$game" --loader "$loader" >/dev/null
echo "ok    --check-loader names a private field the build renamed"
echo "== restore"
"${patcher[@]}" --game "$game" --restore
[[ $(sha256sum "$managed/Assembly-CSharp.dll" | cut -c1-64) == "$known" ]] || { echo "FAIL  restore did not bring back the shipped assembly" >&2; exit 1; }
[[ ! -e $managed/Promod.Client.dll ]] || { echo "FAIL  restore left the loader behind" >&2; exit 1; }
echo "ok    the shipped assembly is back byte for byte, loader removed"
if "${patcher[@]}" --game "$game" --verify >/dev/null; then
    echo "FAIL  --verify passed on the unpatched game" >&2; exit 1
fi
echo "ok    --verify fails on the unpatched game"
echo "patcher test passed"
