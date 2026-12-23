#!/usr/bin/env bash
# The installer's Client.exe engine fixes (patcher/EnginePatch.cs) on a
# throwaway copy of the game's Client.exe:
#   - on: the exact bytes of the Client.exe measured and played on the main
#     project (var/jobcap/Client.signal-nospin-pbatch.exe there, 4-7 -> ~35 FPS
#     in a 25 v 25), the stock file kept beside it;
#   - on with 4 workers: those bytes, with only the two worker-cap bytes changed;
#   - again: nothing changes; off: the stock file, byte for byte;
#   - a half-patched file is finished, or put back;
#   - a Client.exe that is not the known build (one byte changed, or cut
#     short) is refused and left as it was; worker caps outside 1-128 refused.
#   NA_GAME_DIR=/path/to/Naval\ Action bash client/tests/engine.sh
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
client=$(cd "$here/.." && pwd)
: "${NA_GAME_DIR:?set NA_GAME_DIR to your Naval Action folder (it holds Client.exe)}"
export NA_GAME_DIR
STOCK=998515cd0df57ce8952e3d99884af5cd0b00118e90fe0bb07903f0e63f510a5e
FIXES=2c9355c3514565bfac5a2f8d978beee1dc05bfd835c106d95ef3dfec0c3dfdf7
WORKER_BYTES=(4844627 4844634)   # cmp/mov ebx,0x80 in CreateJobQueue
dotnet build "$client/patcher/Promod.Patcher.csproj" -c Release -o "$client/patcher/bin" -v quiet -nologo >/dev/null
patcher=(dotnet "$client/patcher/bin/promod-patcher.dll")
game=$(mktemp -d)
trap 'rm -rf "$game"' EXIT
exe=$game/Client.exe
sha() { sha256sum "$1" | cut -c1-64; }
fail() { echo "FAIL  $*" >&2; exit 1; }
ok() { echo "ok    $*"; }
stock() { rm -f "$exe" "$exe.before-engine-perf"; cp "$NA_GAME_DIR/Client.exe" "$exe"; }
engine() { "${patcher[@]}" --game "$game" "$@" >/dev/null; }
refused() {  # refused <what> <args...>: the patcher fails and the file is unchanged
    local what=$1 before; shift
    before=$(sha "$exe")
    if "${patcher[@]}" --game "$game" "$@" >/dev/null 2>&1; then fail "$what was accepted"; fi
    [[ $(sha "$exe") == "$before" ]] || fail "$what: Client.exe changed anyway"
    ok "$what refused, Client.exe untouched"
}
byte_at() { od -An -tu1 -j "$2" -N1 "$1" | tr -d ' '; }

stock
[[ $(sha "$exe") == "$STOCK" ]] || fail "the game's Client.exe is not the known Steam build (patched already? verify the files in Steam)"

# The patterns an unknown build is patched by (EnginePatch.ApplyFound) find
# the known build's two sites, and only them.
found=$("${patcher[@]}" --game "$game" --find-engine-fixes) || fail "patterns: $found"
[[ $found == $'worker cap: 0x49ec51\nstock wake loop: 0x49d65e' ]] || fail "patterns found: $found"
ok "patterns find the worker cap and the wake loop once each, where the known build has them"

engine --engine on --workers 128
[[ $(sha "$exe") == "$FIXES" ]] || fail "fixes on: not the measured Client.exe ($(sha "$exe"))"
[[ $(sha "$exe.before-engine-perf") == "$STOCK" ]] || fail "the stock Client.exe was not kept beside it"
ok "fixes on: the measured Client.exe byte for byte, stock kept"
engine --engine on --workers 128
[[ $(sha "$exe") == "$FIXES" ]] || fail "fixes on twice changed the file"
ok "fixes on twice: unchanged"

engine --engine on --workers 4
for offset in "${WORKER_BYTES[@]}"; do
    [[ $(byte_at "$exe" "$offset") == 4 ]] || fail "4 workers: byte at $offset is $(byte_at "$exe" "$offset")"
done
cp "$exe" "$game/four.exe"
engine --engine on --workers 128
changed=$(cmp -l "$game/four.exe" "$exe" | wc -l || true)  # cmp exits 1 when they differ
[[ $changed == 2 ]] || fail "4 workers differs from the fixes in $changed bytes, not the 2 worker-cap bytes"
ok "4 workers: only the two worker-cap bytes differ"

engine --engine off --workers 128
[[ $(sha "$exe") == "$STOCK" ]] || fail "fixes off: not the stock Client.exe"
ok "fixes off: the stock Client.exe byte for byte"
engine --engine off --workers 4
[[ $(sha "$exe") != "$STOCK" ]] || fail "worker cap alone had no effect"
engine --engine off --workers 128
[[ $(sha "$exe") == "$STOCK" ]] || fail "worker cap alone did not undo"
ok "worker cap alone: applied and undone"

# Half-patched (one site): finished by on, put back by off.
printf '\x90\x90' | dd of="$exe" bs=1 seek=$((0x49e762)) conv=notrunc status=none
engine --engine on --workers 128
[[ $(sha "$exe") == "$FIXES" ]] || fail "a half-patched Client.exe was not finished"
stock
printf '\x90\x90' | dd of="$exe" bs=1 seek=$((0x49e762)) conv=notrunc status=none
engine --engine off --workers 128
[[ $(sha "$exe") == "$STOCK" ]] || fail "a half-patched Client.exe was not put back"
ok "half-patched: finished by on, put back by off"

stock
printf '\x00' | dd of="$exe" bs=1 seek=$((0x1000)) conv=notrunc status=none
refused "a Client.exe with one code byte changed" --engine on --workers 128
stock
head -c 1000000 "$NA_GAME_DIR/Client.exe" > "$exe"
refused "a Client.exe cut short" --engine on --workers 128
stock
refused "0 workers" --engine on --workers 0
refused "200 workers" --engine on --workers 200
echo "engine patch test passed"
