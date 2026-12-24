"""Battles of other sizes than 5v5, end to end: the examples of the hosting
guide ("Bigger and smaller battles"), word for word, each on a real lobby and
the real battle server with bots, all at the same time.

For 8v8, 12v12 and 25v25:
- the lobby starts with the example; a client from before 0.1.2 is refused,
  a new one joins and its list shows the size;
- one captain drafts (or picks freely) and joins the battle, which spawns
  every ship: twice the team size in the roster and in the battle, every
  name its own, no more of a ship than allowed, each team within its BR;
- the bots fight: several of them do hull damage; the scoreboard lists all.

And with format.autoGrow on 5v5: 14 players arrive while a round runs; it ends
as it began, and the next one, on the same battle server, is 8v8 with a ship
for each of the 15.

    python3 tools/e2e_sizes.py [--minutes 2] [--keep FOLDER]

Run from server/, built as for e2e_bots.py.
"""
import argparse
import collections
import json
import os
import re
import sys
import tempfile
import threading
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

import e2e_round as e2e  # noqa: E402
from e2e_bots import roster_rows  # noqa: E402
from lobby_process import Lobby  # noqa: E402

GUIDE = SERVER.parents[1] / 'docs/hosts/Hosting a server.md'
SIZES = (8, 12, 25)


def examples():
    """{team size: the example's "sets"}, from the guide itself."""
    section = GUIDE.read_text(encoding='utf-8').split('#### Bigger and smaller battles', 1)[1]
    found = {}
    for block in re.findall(r'```json\n("sets".*?)```', section, re.S):
        sets = json.loads('{' + block + '}')['sets']
        if 'teamSize' in sets['line']:   # the others are of guns and items (e2e_local_rules.py)
            found[sets['line']['teamSize']] = sets
    if tuple(sorted(found)) != SIZES:
        raise SystemExit(f'the guide should show {SIZES}, it has {sorted(found)}')
    return found


def config(folder, port, listener, sets, minutes):
    path = e2e.config(folder, port, listener, maps='santos@line', roundMinutes=minutes, minPerTeam=1,
                      banSeconds=5, pickSeconds=5, claimSeconds=5, loadoutSeconds=30, freePickSeconds=15)
    ruleset = folder / 'rulesets/e2e/ruleset.json'
    document = json.loads(ruleset.read_text(encoding='utf-8'))
    document['sets'] = sets
    ruleset.write_text(json.dumps(document), encoding='utf-8')
    path.write_text(path.read_text(encoding='utf-8').replace('[server]\n', '[server]\nbots = fill\n', 1)
                    .replace('max_players = 4', 'max_players = 50'), encoding='utf-8')
    return path


def battle_cpu(folder):
    """CPU seconds of the battle server working in this folder, or None."""
    for entry in os.listdir('/proc'):
        if not entry.isdigit():
            continue
        try:
            command = Path(f'/proc/{entry}/cmdline').read_bytes().decode(errors='replace')
            if 'promod-battle' in command.split('\0')[0] and str(folder) in command:
                fields = Path(f'/proc/{entry}/stat').read_text().rsplit(')', 1)[1].split()
                return (int(fields[11]) + int(fields[12])) / os.sysconf('SC_CLK_TCK')
        except OSError:
            continue
    return None


def check_roster(folder, size):
    rows = roster_rows(folder)
    names = [row[4] for row in rows]
    if len(rows) != 2 * size or len(set(names)) != 2 * size:
        raise e2e.Failure(f'roster: {len(rows)} rows, {len(set(names))} names (want {2 * size})')
    if sum(row[0] == 'player' for row in rows) != 1:
        raise e2e.Failure(f'roster: one captain expected: {names}')
    return rows


def play(size, sets, lobby, folder, minutes, report):
    old = dict(protocol=e2e.PROTOCOL, name='Old', flag=0, key='e2e-old-client-key-00')
    status, reply, _ = lobby.request('POST', '/promod/join', old, ip='127.0.0.9')
    if status != 403 or reply.get('errorId') != 'battle_size_update':
        raise e2e.Failure(f'a client from before 0.1.2 should be asked to update: {status} {reply}')
    ana = e2e.Captain(lobby, 'Ana', '127.0.0.2', 0, acts=True)
    status, info, _ = lobby.request('GET', '/promod/info', ip='127.0.0.2')
    if info.get('teamSize') != size:
        raise e2e.Failure(f"the server list should show {size}: {info.get('teamSize')}")
    battle, started, result, current = e2e.Battle(folder), time.monotonic(), None, None
    first = None
    try:
        while result is None:
            now = time.monotonic()
            # Each sinking adds half the time since the one before, so a battle lasts at most twice its clock.
            if now - started > 2 * minutes * 60 + 240:
                raise e2e.Failure(f'the round never ended (in {current})')
            state = ana.state()
            current = e2e.phase_of(state)
            ana.play(state, now)
            if current == 'fitting' and 'drafted' not in report:
                for team in state['draft']['teams']:
                    picks = collections.Counter(team['picks'])
                    if sum(picks.values()) != size or max(picks.values()) > state['draft']['copiesPerShip']:
                        raise e2e.Failure(f'a wrong team: {picks}')
                    if team['br'] > state['draft']['cap']:
                        raise e2e.Failure(f"a team of {team['br']} BR, over the limit of {state['draft']['cap']}")
                if state['draft']['teams'][0]['captains'].count('Ana') != 1:
                    raise e2e.Failure(f"Ana's ship is not marked hers: {state['draft']['teams'][0]['captains']}")
                report['drafted'] = [team['br'] for team in state['draft']['teams']]
            if current == 'active':
                cpu = battle_cpu(folder)
                if cpu is not None:
                    first = first or (now, cpu)
                    if now > first[0] + 5:
                        report['cpu'] = (cpu - first[1]) / (now - first[0])
                details = state.get('battle') if state.get('inBattle') else None
                if details and details.get('port') and not battle.probes:
                    check_roster(folder, size)
                    battle.start(ana, details, seconds=int(2 * minutes * 60) + 30)
            if current == 'intermission':
                result = state.get('roundResult')
            time.sleep(0.5)
    finally:
        battle.stop()
    text = battle.text('Ana')
    if 'Own scene' not in text:
        raise e2e.Failure(f'Ana never spawned:\n{text[-1500:]}')
    rows = result.get('rows', [])
    if len(rows) != 2 * size:
        raise e2e.Failure(f'the scoreboard has {len(rows)} ships, not {2 * size}')
    shooters = sum((row.get('hullDamage') or 0) > 0 for row in rows if row.get('bot'))
    report.update(shooters=shooters, damage=sum(row.get('hullDamage') or 0 for row in rows),
                  lost=[team.get('lost') for team in result.get('teams', [])])
    if shooters < size // 4:
        raise e2e.Failure(f'only {shooters} of {2 * size - 1} bots did hull damage')


def grow(lobby, folder, report):
    """Two rounds: Ana alone, then with everyone who came meanwhile."""
    ana = e2e.Captain(lobby, 'Ana', '127.0.0.2', 0, acts=True)
    captains, ends = [ana], time.monotonic() + 240
    battle, rounds, joined = e2e.Battle(folder), [], None
    together, told = 0, {}   # captains who pick at once; each one's picks before theirs, as they saw them
    try:
        while time.monotonic() < ends:
            now = time.monotonic()
            for captain in captains:
                state = captain.state()
                if state['phase'] in ('waiting', 'intermission') and state.get('seat') is None:
                    team = next((t for t in (0, 1) if state['teams'][t]['canSeat']), None)
                    if team is not None:
                        captain.team = team
                        captain.expect_ok(captain.call('seat', team=team), 'seat')
                captain.play(state, now)
                if state['phase'] == 'draft-picks' and captain.team == 0 and rounds:   # the second round
                    together = max(together, len(state['draft']['teams'][0]['pickers']))
                    before = state['draft']['picksBefore']
                    if before is not None:   # None: they picked
                        told.setdefault(captain.name, []).append(before)
            state = ana.state()
            details = state.get('battle') if state.get('inBattle') else None
            if state['phase'] != 'active' or not details or not details.get('port') or details['campaignId'] == joined:
                time.sleep(0.3)
                continue
            joined = details['campaignId']
            rows = roster_rows(folder)
            rounds.append((len(rows), sum(row[0] == 'player' for row in rows), len(state['slots'])))
            if len(rounds) == 2:
                # The game drops out of the first battle only now, and says so.
                left = ana.call('left', seq=details['seq'] - 1)[1]
                if not left.get('inBattle') or not left.get('battle'):
                    raise e2e.Failure('leaving the last battle left the new one')
                battle.start(ana, details, seconds=20)
                while 'Own scene' not in battle.text('Ana'):
                    if battle.probes['Ana'].poll() is not None:
                        raise e2e.Failure(f"Ana never spawned in the bigger round:\n{battle.text('Ana')[-1500:]}")
                    time.sleep(0.3)
                break
            for i in range(14):
                captains.append(e2e.Captain(lobby, f'Guest{i}', f'127.0.0.{20 + i}', 0, acts=True))
            if ana.state()['teamSize'] != 5:
                raise e2e.Failure('the running round changed its size')
            ana.expect_ok(ana.call('concede'), 'concede')
    finally:
        battle.stop()
    # Rows of the roster, captains among them, ships in the battle.
    if rounds != [(10, 1, 10), (16, 15, 16)]:
        raise e2e.Failure(f'5v5 for one and then 8v8 for fifteen, not {rounds}')
    seen = [count for counts in told.values() for count in counts]
    if together != 2 or not seen or max(seen) < 1 or min(seen) != 0 or any(counts != sorted(counts, reverse=True) for counts in told.values()):
        raise e2e.Failure(f'an 8v8 team picks two at a time and counts down: {together} at a time, told {told}')
    report['grew'] = True


def grow_case(port, args, temp, reports):
    folder = Path(temp) / 'grow'
    folder.mkdir()
    report, lobby = reports.setdefault(0, {}), None
    try:
        cfg = config(folder, port, args.listener.resolve(), {}, args.minutes)
        ruleset = folder / 'rulesets/e2e/ruleset.json'
        document = json.loads(ruleset.read_text(encoding='utf-8'))
        document['format']['autoGrow'] = True
        ruleset.write_text(json.dumps(document), encoding='utf-8')
        lobby = Lobby('c++', [str(SERVER / 'lobby/bin/promod-server'), '-c', str(cfg)], port, folder)
        grow(lobby, folder, report)
    except BaseException as failure:  # noqa: BLE001: a thread; main() reports it
        report['failure'] = f'{type(failure).__name__}: {failure}'
        report['log'] = (folder / 'log.txt').read_text(errors='replace')[-2500:] if (folder / 'log.txt').exists() else ''
    finally:
        if lobby:
            lobby.stop()


def case(size, sets, port, args, temp, reports):
    folder = Path(temp) / str(size)
    folder.mkdir()
    report = reports[size] = {}
    lobby = None
    try:
        cfg = config(folder, port, args.listener.resolve(), sets, args.minutes)
        lobby = Lobby('c++', [str(SERVER / 'lobby/bin/promod-server'), '-c', str(cfg)], port, folder)
        play(size, sets, lobby, folder, args.minutes, report)
    except BaseException as failure:  # noqa: BLE001: a thread; main() reports it
        report['failure'] = f'{type(failure).__name__}: {failure}'
    finally:
        if lobby:
            lobby.stop()
        for log in (folder / 'log.txt', folder / 'state/battle.log', *folder.glob('probe-*.log')):
            if args.keep and log.exists():
                (args.keep / f'{size}-{log.name}').write_bytes(log.read_bytes())
        if 'failure' in report and (folder / 'log.txt').exists():
            report['log'] = (folder / 'log.txt').read_text(errors='replace')[-2500:]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', type=int, default=29010)
    parser.add_argument('--listener', type=Path, default=SERVER / 'native/bin/promod-battle')
    parser.add_argument('--minutes', type=float, default=2)
    parser.add_argument('--sizes', type=int, nargs='*', default=list(SIZES), help='only these team sizes')
    parser.add_argument('--grow', action='store_true', help='the growing server, with --sizes too')
    parser.add_argument('--keep', type=Path, help='copy the lobby and battle logs here')
    args = parser.parse_args()
    if args.keep:
        args.keep.mkdir(parents=True, exist_ok=True)
    reports = {}
    with tempfile.TemporaryDirectory() as temp:
        threads = [threading.Thread(target=case, args=(size, sets, args.port + 10 * i, args, temp, reports))
                   for i, (size, sets) in enumerate(sorted(examples().items())) if size in args.sizes]
        if args.grow or args.sizes == list(SIZES):
            threads.append(threading.Thread(target=grow_case, args=(args.port + 50, args, temp, reports)))
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
    failed = False
    for size, report in sorted(reports.items()):
        if 'failure' in report:
            failed = True
            print(f"FAIL {size}v{size}: {report['failure']}\n{report.get('log', '')}", file=sys.stderr)
        elif report.get('grew'):
            print('  5v5 for one captain, then 8v8 for the fifteen who are there: OK')
        else:
            print(f"  {size}v{size}: BR {report['drafted']}, {report['shooters']} bots did hull damage "
                  f"({report['damage']:.0f} in all), ships lost {report['lost']}, "
                  f"battle server {report.get('cpu', 0) * 100:.0f} % of a core")
    if not failed:
        print('e2e sizes: OK')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
