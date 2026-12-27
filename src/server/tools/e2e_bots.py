"""A round with bots, end to end: a real lobby with ``bots = fill`` and the
real battle server, one captain over HTTP.

- Ana joins alone (team 0) and acts in the draft: with bots one captain
  starts a round (the ruleset's minPerTeam is 5), nobody on team 1;
- the roster sails Ana in her hull and a "[BOT]" bot captain in each of the
  other nine, each with its hull's default fitting;
- Ana joins the battle with the headless battle client and lies still; the
  bots sail to each other and fight: bot hulls deal hull damage, so their
  shells land where they are aimed;
- the round ends and the scoreboard lists Ana and the nine bots; only Ana's
  career counts it, and the bots leave no career behind.

    python3 tools/e2e_bots.py

Run from server/, with gamedata/, arenas/, lobby/bin/promod-server,
native/bin/promod-battle and native/bin/battle-probe built.
"""
import argparse
import sys
import tempfile
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

import e2e_round as e2e  # noqa: E402
from lobby_process import Lobby  # noqa: E402

ROUND_MINUTES = 4  # time for the bots to close and trade broadsides


def config(folder: Path, port: int, listener: Path) -> Path:
    path = e2e.config(folder, port, listener, maps='santos@frigates', roundMinutes=ROUND_MINUTES)
    text = path.read_text(encoding='utf-8').replace('[server]\n', '[server]\nbots = fill\n', 1)
    path.write_text(text, encoding='utf-8')
    return path


def roster_rows(folder: Path):
    rows = []
    for line in (folder / 'state' / 'active.roster').read_text(encoding='utf-8').splitlines():
        if line and not line.startswith('#'):
            rows.append(line.split('\t'))
    return rows


def run(lobby, folder):
    ana = e2e.Captain(lobby, 'Ana', '127.0.0.2', 0, acts=True)
    started, current, result, probe = time.monotonic(), None, None, None
    battle = e2e.Battle(folder)
    seen = []
    try:
        while True:
            now = time.monotonic()
            if now - started > ROUND_MINUTES * 60 + 300:
                raise e2e.Failure(f'the round never ended; phases {seen}')
            state = ana.state()
            phase = e2e.phase_of(state)
            if phase != current:
                print(f'  {now - started:6.1f} s  {phase}', flush=True)
                if current == 'intermission' and phase != 'intermission':
                    break
                seen.append(phase)
                current = phase
            ana.play(state, now)
            if phase == 'active' and probe is None:
                details = state.get('battle') if state.get('inBattle') else None
                if details and details.get('port') and details.get('host'):
                    rows = roster_rows(folder)
                    captains = [row[4] for row in rows if row[0] == 'player']
                    bots = [row for row in rows if row[0] == 'bot']
                    if captains != ['Ana'] or len(bots) != 9:
                        raise e2e.Failure(f'roster: captains {captains}, {len(bots)} bots (want Ana and 9)')
                    if any(not row[4].startswith('[BOT] ') or len(row) < 14 for row in bots):
                        raise e2e.Failure(f'a bot row is unnamed or unfitted: {bots}')
                    battle.start(ana, details, seconds=ROUND_MINUTES * 60 + 30)
                    probe = battle.probes['Ana']
            if phase == 'intermission' and result is None:
                result = state.get('roundResult')
            time.sleep(0.5)
    finally:
        battle.stop()
    if 'Own scene' not in battle.text('Ana'):
        raise e2e.Failure(f"Ana never spawned:\n{battle.text('Ana')[-1500:]}")
    if not result:
        raise e2e.Failure('no round result in the intermission')
    rows = result.get('rows', [])
    bots = [row for row in rows if row.get('bot')]
    if len(bots) != 9 or [row['name'] for row in rows if not row.get('bot')] != ['Ana']:
        raise e2e.Failure(f'the scoreboard should list Ana and 9 bots: {[row.get("name") for row in rows]}')
    dealt = sum(row.get('hullDamage') or 0 for row in bots)
    shooters = sum(1 for row in bots if (row.get('hullDamage') or 0) > 0)
    print(f'  bots dealt {dealt} hull damage, {shooters} of 9 bots hit something; '
          f'lost per team {[team.get("lost") for team in result.get("teams", [])]}')
    if shooters < 3:
        raise e2e.Failure(f'only {shooters} bots dealt hull damage: {bots}')
    stats = (ana.state().get('career') or {}).get('stats') or {}
    if stats.get('rounds') != 1:
        raise e2e.Failure(f"Ana's career does not count the round: {stats}")
    return dealt


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', type=int, default=28985)
    parser.add_argument('--listener', type=Path, default=SERVER / 'native/bin/promod-battle')
    parser.add_argument('--keep', type=Path, help='copy the lobby and battle logs here')
    args = parser.parse_args()
    for needed in (args.listener, e2e.PROBE, SERVER / 'lobby/bin/promod-server'):
        if not needed.exists():
            raise SystemExit(f'{needed} is missing: build it first')
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        cfg = config(folder, args.port, args.listener.resolve())
        try:
            lobby = Lobby('c++', [str(SERVER / 'lobby/bin/promod-server'), '-c', str(cfg)], args.port, folder)
        except BaseException:
            print((folder / 'log.txt').read_text(errors='replace')[-3000:], file=sys.stderr)
            raise
        try:
            run(lobby, folder)
        except e2e.Failure as failure:
            print(f'FAIL: {failure}', file=sys.stderr)
            print((folder / 'log.txt').read_text(errors='replace')[-3000:], file=sys.stderr)
            battle_log = folder / 'state' / 'battle.log'
            if battle_log.exists():
                print(battle_log.read_text(errors='replace')[-3000:], file=sys.stderr)
            return 1
        finally:
            lobby.stop()
            if args.keep:
                args.keep.mkdir(parents=True, exist_ok=True)
                for log in [folder / 'log.txt', folder / 'state' / 'battle.log', *folder.glob('probe-*.log')]:
                    if log.exists():
                        (args.keep / log.name).write_bytes(log.read_bytes())
    print('e2e bots: OK')
    return 0


if __name__ == '__main__':
    sys.exit(main())
