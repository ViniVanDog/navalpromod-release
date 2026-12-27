"""What a host's server lives through, against a real lobby and the real
battle server, with Ana and Bea in the battle as headless battle clients:

1. a round played out: both careers count it;
2. the battle server killed mid-battle: within seconds the lobby says why,
   stops offering the dead battle, counts nothing for the broken round,
   then drafts the next round on time, and that round runs on a new battle
   server and counts;
3. the lobby stopped mid-battle (as a service restart does, SIGTERM): its
   battle server stops with it; started again on the same state, the old
   sessions are gone (the client goes back to the browser), Ana and Bea
   join again with their keys and find their careers as they were, the
   broken round not counted, and the next round counts;
4. the lobby killed mid-battle (a crash, SIGKILL): its battle server does
   not outlive it for long, and the lobby starts again on the same state
   and ports, careers intact, the next round counts;
5. a captain who loses the lobby mid-battle (a frozen game timed out) and
   joins again: the running battle is handed to them again.

    python3 tools/e2e_recovery.py            the C++ lobby

Run from server/, with gamedata/, arenas/, native/bin/promod-battle and the
battle probe built. Linux only (/proc).
"""
import argparse
import os
import signal
import sys
import tempfile
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

from e2e_round import INTERMISSION, PROBE, SLACK, Battle, Captain, Failure, config, phase_of  # noqa: E402
from lobby_process import Lobby  # noqa: E402

DRAFTS = ('draft-bans', 'draft-picks', 'waiting')
ORPHAN_SECONDS = 5  # how long a battle server may outlive a killed lobby


def battle_pids(parent=None, folder=None):
    """Battle servers started by the lobby `parent`, or (after a crash, when
    they are orphans) the ones whose roster lives under `folder`."""
    found = []
    for entry in os.listdir('/proc'):
        if not entry.isdigit():
            continue
        try:
            stat = Path(f'/proc/{entry}/stat').read_text()
            command = Path(f'/proc/{entry}/cmdline').read_bytes().replace(b'\0', b' ').decode(errors='replace')
        except OSError:
            continue
        name, rest = stat[stat.index('(') + 1:stat.rindex(')')], stat[stat.rindex(')') + 2:].split()
        if not name.startswith('promod-battle') or rest[0] == 'Z':
            continue
        if (parent is not None and int(rest[1]) == parent) or (folder is not None and str(folder) in command):
            found.append(int(entry))
    return found


class Host:
    """One lobby, started and restarted on the same config and state."""

    def __init__(self, label, command, port, folder):
        self.label, self.command, self.port, self.folder = label, command, port, folder
        self.starts, self.lobby = 0, None
        self.start()

    def start(self):
        self.starts += 1
        logs = self.folder / f'run-{self.starts}'
        logs.mkdir()
        self.lobby = Lobby(self.label, self.command, self.port, logs)

    def captains(self):
        return (Captain(self.lobby, 'Ana', '127.0.0.2', 0, acts=True),
                Captain(self.lobby, 'Bea', '127.0.0.3', 1, acts=True))


def until(captains, wanted, what, seconds):
    """Polls (and plays the draft for) both captains until wanted(states)."""
    deadline = time.monotonic() + seconds
    while True:
        states = [captain.state() for captain in captains]
        if wanted(states):
            return states
        if time.monotonic() > deadline:
            raise Failure(f'{what} did not happen within {seconds} s; phase {phase_of(states[0])}, '
                          f'error {states[0].get("error")!r}')
        for captain, state in zip(captains, states):
            captain.play(state, time.monotonic())
        time.sleep(0.25)


def details_of(states):
    details = [state.get('battle') if state.get('inBattle') else None for state in states]
    return details if all(d and d.get('port') and d.get('host') for d in details) else None


def into_battle(host, captains, folder, surrender):
    """Plays the draft until the battle, starts both battle clients and waits
    until both have spawned."""
    states = until(captains, lambda s: s[0]['phase'] == 'active' and details_of(s), 'the battle', 120)
    details = details_of(states)
    battle = Battle(folder)
    battle.start(captains[0], details[0], seconds=90)
    battle.start(captains[1], details[1], seconds=90, surrender_at=3 if surrender else None)
    deadline = time.monotonic() + 30
    while not all('INFO_PLAYERS received' in battle.text(c.name) for c in captains):
        if time.monotonic() > deadline:
            battle.stop()
            raise Failure('the captains never spawned in the battle:\n' + battle.text('Ana')[-1000:])
        time.sleep(0.25)
    return battle


def careers(captains):
    return [((captain.state().get('career') or {}).get('stats') or {}).get('rounds', 0) for captain in captains]


def play_out(host, captains, folder, expect_rounds):
    """A whole round, Bea striking her colours: both careers count it."""
    battle = into_battle(host, captains, folder, surrender=True)
    try:
        states = until(captains, lambda s: s[0]['phase'] != 'active', 'the round end', 60)
        result = states[0].get('roundResult')
        if not result or result.get('winner') != 0:
            raise Failure(f'Ana\'s team should win: {result}')
        until(captains, lambda s: s[0]['phase'] in DRAFTS, 'the next draft', INTERMISSION + SLACK + 5)
    finally:
        battle.stop()
    counted = careers(captains)
    if counted != [expect_rounds] * 2:
        raise Failure(f'careers should count {expect_rounds} round(s): {counted}')


def check(what, ok, detail=''):
    if not ok:
        raise Failure(f'{what}: {detail}' if detail else what)
    print(f'ok    {what}', flush=True)


def scenario(host, folder):
    ana, bea = captains = host.captains()

    # 1. A round played out.
    play_out(host, captains, folder, 1)
    check('a round played out counts in both careers', True)

    # 2. The battle server killed mid-battle.
    battle = into_battle(host, captains, folder, surrender=False)
    killed = battle_pids(parent=host.lobby.process.pid)
    check('one battle server runs the battle', len(killed) == 1, str(killed))
    os.kill(killed[0], signal.SIGKILL)
    started = time.monotonic()
    states = until(captains, lambda s: s[0]['phase'] != 'active', 'leaving the broken battle', 10)
    battle.stop()
    check(f'the broken battle ends in the lobby within {time.monotonic() - started:.1f} s', True)
    check('the players are told why', 'battle' in (states[0].get('error') or ''), repr(states[0].get('error')))
    # inBattle is the game's own report (it sends "left" when its battle
    # connection drops); the lobby must stop handing out the dead battle.
    check('the broken battle is no longer offered', not any(s.get('battle') for s in states),
          str([s.get('battle') for s in states]))
    for captain in captains:
        captain.expect_ok(captain.call('left'), 'left')
    check('the game leaving the dead battle is taken', not any(c.state().get('inBattle') for c in captains))
    check('the broken round counts for nobody', careers(captains) == [1, 1], str(careers(captains)))
    # A failed round is sailed again once with the same draft, set and map.
    until(captains, lambda s: s[0]['phase'] in DRAFTS + ('fitting', 'loading', 'active'), 'the next round',
          INTERMISSION + SLACK + 5)
    check('the next round starts on time', True)
    play_out(host, captains, folder, 2)
    check('the next round runs and counts', True)
    fresh = battle_pids(parent=host.lobby.process.pid)
    check('the killed battle server is not reused', killed[0] not in fresh, str(fresh))

    # 3. The lobby stopped mid-battle, then started again.
    battle = into_battle(host, captains, folder, surrender=False)
    running = battle_pids(parent=host.lobby.process.pid)
    host.lobby.stop()
    battle.stop()
    check('stopping the lobby stops its battle server', not [pid for pid in running if pid in battle_pids(folder=folder)],
          str(running))
    host.start()
    status, _ = ana.call('state')
    check('an old session is refused after the restart (401)', status == 401, str(status))
    ana, bea = captains = host.captains()
    check('careers kept across the restart, the broken round not counted', careers(captains) == [2, 2],
          str(careers(captains)))
    play_out(host, captains, folder, 3)
    check('a round after the restart counts', True)

    # 4. The lobby killed mid-battle (a crash), then started again.
    battle = into_battle(host, captains, folder, surrender=False)
    running = battle_pids(parent=host.lobby.process.pid)
    host.lobby.process.kill()
    host.lobby.process.wait(10)
    host.lobby.log.close()
    battle.stop()
    deadline = time.monotonic() + ORPHAN_SECONDS
    while [pid for pid in running if pid in battle_pids(folder=folder)] and time.monotonic() < deadline:
        time.sleep(0.25)
    left = [pid for pid in running if pid in battle_pids(folder=folder)]
    for pid in left:
        os.kill(pid, signal.SIGKILL)
    check(f'a crashed lobby\'s battle server ends within {ORPHAN_SECONDS} s', not left, f'still running: {left}')
    host.start()
    ana, bea = captains = host.captains()
    check('careers kept across the crash', careers(captains) == [3, 3], str(careers(captains)))
    play_out(host, captains, folder, 4)
    check('a round after the crash counts', True)

    # 5. A captain back after a freeze.
    rejoin(host, folder)


def rejoin(host, folder):
    """The game enters a hand-off only once, and only one numbered above 0."""
    captains = host.captains()
    battle = into_battle(host, captains, folder, surrender=False)
    try:
        ana = captains[0]
        host.lobby.request('POST', '/promod/leave', {}, ip=ana.ip, token=ana.token)
        back = Captain(host.lobby, 'Ana', ana.ip, 0, acts=False).state()
        check('a captain who joins again finds the round running', back['phase'] == 'active', back['phase'])
        offered = back.get('battle') or {}
        check('the running battle is handed to them again, as one the game enters',
              back.get('inBattle') and offered.get('port') and offered.get('seq', 0) > 0, str(offered))

        check('they have their team back', back.get('seat') == 0, str(back.get('seat')))

        # Back from another address (a restarted router) under another nickname:
        # still their own ship. The old game is gone, without a word.
        battle.probes['Ana'].kill()
        battle.probes['Ana'].wait(10)
        moved = Captain(host.lobby, 'Anne', '127.0.0.7', 0, acts=False, key='e2e-Ana-key-0000')
        offered = moved.state().get('battle') or {}
        check('the battle still knows them by the name it began with', offered.get('name') == 'Ana', str(offered))
        moved.name = 'Moved'   # the probe's log
        deadline = time.monotonic() + 45
        while True:   # refused while the battle server still waits for the old connection
            battle.start(moved, offered, seconds=60)
            attempt = time.monotonic() + 8
            while 'Own scene' not in battle.text('Moved') and time.monotonic() < attempt:
                time.sleep(0.25)
            if 'Own scene' in battle.text('Moved') or time.monotonic() > deadline:
                break
            battle.probes['Moved'].kill()
            battle.probes['Moved'].wait(10)
        check('they are back in the battle from the new address', 'Own scene' in battle.text('Moved'),
              battle.text('Moved')[-600:])
    finally:
        battle.stop()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', type=int, default=0, help='default 28970')
    args = parser.parse_args()
    label = 'c++'
    port = args.port or 28970
    listener = (SERVER / 'native/bin/promod-battle').resolve()
    for needed in (listener, PROBE):
        if not needed.exists():
            raise SystemExit(f'{needed} is missing: this test needs the battle server and the headless battle client')
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        cfg = config(folder, port, listener, maps='santos@coastal')
        command = [str(SERVER / 'lobby/bin/promod-server'), '-c', str(cfg)]
        host = Host(label, command, port, folder)
        try:
            scenario(host, folder)
        except Failure as failure:
            print(f'FAIL ({label}): {failure}', file=sys.stderr)
            for log in sorted(folder.glob('run-*/log.txt')):
                print(f'--- {log.parent.name}\n' + log.read_text(errors='replace')[-2500:], file=sys.stderr)
            battle_log = folder / 'state' / 'battle.log'
            if battle_log.exists():
                print('--- battle.log\n' + battle_log.read_text(errors='replace')[-2000:], file=sys.stderr)
            return 1
        finally:
            if host.lobby.process.poll() is None:
                host.lobby.stop()
            for pid in battle_pids(folder=folder):
                os.kill(pid, signal.SIGKILL)
    print(f'{label}: recovery passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
