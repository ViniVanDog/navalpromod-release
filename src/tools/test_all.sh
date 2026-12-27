#!/usr/bin/env bash
# Every test that matters, in one go. Stops at the first failure and names
# it; each step's output is in var/test/logs/<step>.log.
#
#   bash src/tools/test_all.sh           everything
#   bash src/tools/test_all.sh --quick   rules doc, official rulesets, Python suite, C++ unit tests, client logic,
#                                        update download limits and the download fallback
#   bash src/tools/test_all.sh --arm     everything, plus the Arm builds under qemu
#   bash src/tools/test_all.sh --soak    everything, plus 20 rounds back to back (~8 min more)
#
# Needs src/server/gamedata/ (tools/prepare.py), the arena pack in
# src/server/arenas/, g++, dotnet and xz; --arm also needs Docker and
# tools/build_native.sh run first. The end-to-end tests run on the C++
# lobby. The item audit (the client's items against the lobby's and the
# battle's), certificate, patcher and installer tests run when NA_GAME_DIR
# names a Naval Action folder (Steam's, unpatched).
set -uo pipefail
src=$(cd "$(dirname "$0")/.." && pwd)
root=$(cd "$src/.." && pwd)
server=$src/server
out=$root/var/test
logs=$out/logs
quick=0 arm=0 soak=0
for argument in "$@"; do
    case "$argument" in
        --quick) quick=1 ;;
        --arm) arm=1 ;;
        --soak) soak=1 ;;
        -h|--help) sed -n 2,16p "$0"; exit 0 ;;
        *) echo "unknown option: $argument" >&2; exit 2 ;;
    esac
done
mkdir -p "$logs"
export PROMOD_GAMEDATA=$server/gamedata
[[ -d $PROMOD_GAMEDATA ]] || { echo "src/server/gamedata/ is missing: run src/server/tools/prepare.py" >&2; exit 1; }

started=$SECONDS
step() {  # name command...
    local name=$1; shift
    local log=$logs/$name.log t=$SECONDS
    printf '%-22s ' "$name"
    if (cd "$server" && "$@") >"$log" 2>&1; then
        echo "ok    $((SECONDS - t)) s"
    else
        echo "FAIL  $((SECONDS - t)) s   (var/test/logs/$name.log)"
        tail -n 25 "$log" | sed 's/^/    /'
        exit 1
    fi
}

# More steps, where this copy of the source has them.
more_tests() { :; }
# shellcheck source=/dev/null
[[ -f $root/redacted/tests.sh ]] && source "$root/redacted/tests.sh"

# Rounds played with a headless battle client, which not every copy has.
probe_step() {
    if [[ -x $server/native/bin/battle-probe ]]; then step "$@"
    else printf '%-22s skipped (no native/bin/battle-probe)\n' "$1"; fi
}

# The C++ suite.
lobby_tests() {
    lobby/bin/promod-lobby-tests | tee /dev/stderr | grep -qF '| 0 failed |' \
        || { echo "lobby tests failed" >&2; return 1; }
}

# A whole round with the real battle server (~90 s).
e2e_rounds() { python3 tools/e2e_round.py; }

# A battle server killed, the lobby stopped and the lobby killed mid-battle
# (tools/e2e_recovery.py).
e2e_recovery() { python3 tools/e2e_recovery.py; }
# verify_steam against a stand-in Steam bridge (tools/e2e_steam.py).
e2e_steam() { python3 tools/e2e_steam.py; }

# 20 coastal rounds back to back (~8 min).
soak_rounds() { python3 tools/e2e_round.py --soak 20; }

battle_self_test() {
    local g=$PROMOD_GAMEDATA
    native/bin/promod-battle --self-test --database "$g/Database" --ship-data "$g/extracted/ships" \
        --combat-data "$g/extracted/combat" --item-catalog "$g/extracted/items/modules.txt"
}

step rules-doc        python3 tools/rules_doc.py --check
step rulesets         python3 tools/ruleset.py --check
step python           python3 -m unittest discover -s tests -t .
step build-lobby      bash lobby/build.sh
step loadout-pool     lobby/bin/promod-server loadout-pool --check "$src/client/loader/official_loadouts.json"
step client-logic     bash "$src/client/tests/run.sh"
step battle-guard     bash native/tests/run.sh
more_tests quick
step download-limits  python3 tools/e2e_download_limits.py
step update-fallback  python3 tools/e2e_update_fallback.py
if (( quick )); then
    step lobby-unit   lobby_tests
    echo "quick run passed in $((SECONDS - started)) s"
    exit 0
fi
step build-battle     env WERROR=1 bash native/build.sh
step raknet-patches   bash native/tests/raknet.sh
step battle-server    bash native/tests/battle_server.sh
more_tests built
step lobby-unit       lobby_tests
step battle-self-test battle_self_test
step bot-self-test    native/bin/promod-battle --self-test-bots
step bot-sailing      bash native/tests/bot_sailing.sh
probe_step e2e-round        e2e_rounds
probe_step e2e-bots         python3 tools/e2e_bots.py
probe_step e2e-sizes        python3 tools/e2e_sizes.py
probe_step e2e-land         python3 tools/e2e_land.py
probe_step e2e-local        python3 tools/e2e_local.py
step e2e-local-rules  python3 tools/e2e_local_rules.py
probe_step recovery         e2e_recovery
step saved-state      python3 tools/e2e_state.py
step steam           e2e_steam
step ruleset-e2e     python3 tools/e2e_ruleset.py
more_tests full
step master-client    python3 tools/e2e_master_client.py
step client-session   python3 tools/client_session.py
if [[ -n ${NA_GAME_DIR:-} ]]; then
    step item-audit   python3 tools/item_audit.py
    step certificate  bash "$src/client/tests/certificate.sh"
    step patcher      bash "$src/client/tests/patcher.sh"
    step engine-patch bash "$src/client/tests/engine.sh"
    step installer    bash "$src/client/tests/installer.sh"
    step installer-builds bash "$src/client/tests/installer-builds.sh"
else
    printf '%-22s skipped (set NA_GAME_DIR to a Naval Action folder)\n' item-audit certificate patcher engine-patch installer installer-builds
fi
if (( soak )); then
    probe_step soak         soak_rounds
fi
if (( arm )); then
    step arm64        bash "$src/tools/test_arm64.sh"
fi
echo "all passed in $((SECONDS - started)) s"
