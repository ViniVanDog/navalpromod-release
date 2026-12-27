"""A whole round against a real lobby and the real battle server, end to end
over HTTP, as two players would play it:

- Ana takes team 0 and never acts in the draft (bans, pick, claim): every
  turn of hers must time out and go to the AI on its own. The first map
  (santos@frigates) has bans, so both ban rounds are covered;
- Bea takes team 1 and acts at once whenever it is her turn;
- both ready up and join the battle with the headless battle client
  (native/bin/battle-probe), each from the address she joined the lobby from:
  both spawn; Leave stays closed while Ana's ship fights; Bea strikes her
  colours and Leave opens for her; a second connection under Ana's name,
  from an address that never joined, is refused;
- the round ends with Ana's team the winner (fewer hulls lost), the
  scoreboard lists both captains, and both careers count the round (a win
  for Ana, a loss and a ship lost for Bea); the next round's draft starts;
- Ana leaves; her session is gone.

The round's ruleset changes every sailing and battle value from the shipped
one, and the battle server must be started with exactly those values.

While it is a player's turn, the time left she is shown must not sit at
00:00: a turn that shows 0 for more than two seconds and is still hers
fails, as does any phase that runs past its configured time.

    python3 tools/e2e_round.py            the C++ lobby (lobby/bin/promod-server)
    python3 tools/e2e_round.py --soak 20  20 coastal rounds back to back (both
        captains act, Bea strikes each time): every round settles, and the
        lobby's memory, open files and threads stop growing, with no battle
        server left behind

Run from server/, with gamedata/, arenas/ and native/bin/promod-battle built.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

from lobby_process import Lobby  # noqa: E402

PROTOCOL = 5
RULES = json.loads((SERVER / 'data' / 'draft_rules.json').read_text(encoding='utf-8'))
SECONDS = RULES['phaseSeconds']
INTERMISSION = 3
ROUND_MINUTES = 1
PROBE = SERVER / 'native/bin/battle-probe'
SLACK = 5  # seconds a phase may run past its configured time (polls, ticks, listener start)


# Sailing and battle values unlike the shipped ones, for run() to find in the
# battle server's command line (flag -> value as the lobby prints it).
ROUND_RULES = dict(voteSeconds=60, sailing=dict(heelScale=0.6, sailRateScale=1.3),
                   battle=dict(floodingScale=0.25, leakRepairScale=2.2, leakRepairStopped=4, cannonFlightScale=1.4, cannonDispersionScale=0.7,
                               fireChanceScale=0.3, repairUses=2))
ROUND_FLAGS = {'--nostalgia-heel-scale': '0.6', '--nostalgia-sail-rate-scale': '1.3', '--flooding-scale': '0.25',
               '--leak-repair-scale': '2.2', '--leak-repair-stopped': '4.0',
               '--cannon-flight-scale': '1.4', '--cannon-dispersion-scale': '0.7', '--fire-chance-scale': '0.3',
               '--repair-uses': '2', '--sailing-model': 'nostalgia', '--promod': None}


def test_ruleset(folder: Path, ruleset_id='e2e', base='public', sailing=None, battle=None, **format_) -> Path:
    """folder/rulesets/<id>: the shipped base ruleset with a faster clock
    (format values overridden by format_, sailing and battle values by the
    dicts given); returns folder/rulesets."""
    root = folder / 'rulesets'
    document = json.loads((SERVER / 'rulesets' / base / 'ruleset.json').read_text(encoding='utf-8'))
    document['label'] = 'E2E'
    document['format'].update(dict(intermission=INTERMISSION, voteSeconds=0, roundMinutes=ROUND_MINUTES), **format_)
    document['sailing'].update(sailing or {})
    document['battle'].update(battle or {})
    (root / ruleset_id).mkdir(parents=True, exist_ok=True)
    (root / ruleset_id / 'ruleset.json').write_text(json.dumps(document, indent=2), encoding='utf-8')
    return root


def config(folder: Path, port: int, listener: Path, maps='santos@frigates, santos@coastal', **rules) -> Path:
    path = folder / 'server.cfg'
    path.write_text(f"""[server]
name = E2E
port = {port}
bind = 127.0.0.1
ruleset = e2e
max_players = 4
allow_preview = on
maps = {maps}
[paths]
rulesets = {test_ruleset(folder, **rules)}
gamedata = {SERVER / 'gamedata'}
arenas = {SERVER / 'arenas'}
state = {folder / 'state'}
listener = {listener}
[master]
urls =
""", encoding='utf-8')
    (folder / 'state').mkdir()
    return path


class Failure(Exception):
    pass


class Captain:
    def __init__(self, lobby, name, ip, team, acts, key=None):
        self.lobby, self.name, self.ip, self.team, self.acts = lobby, name, ip, team, acts
        status, reply, _ = lobby.request('POST', '/promod/join', dict(protocol=PROTOCOL, battleSizes=True, name=name, flag=0,
                                                                      key=key or f'e2e-{name}-key-0000'),
                                         ip=ip)
        if status != 200 or not reply.get('ok'):
            raise Failure(f'{name} could not join: {status} {reply}')
        self.token = reply['token']
        self.zero_since = None
        self.call('seat', team=team)

    def call(self, action, **data):
        status, reply, _ = self.lobby.request('POST', '/promod/call', dict(action=action, **data), ip=self.ip, token=self.token)
        return status, reply

    def state(self):
        status, reply = self.call('state')
        if status != 200 or 'phase' not in reply:
            raise Failure(f'{self.name}: state failed: {status} {reply}')
        return reply

    def turn(self, state):
        """'ban', 'pick' or 'claim' while the server waits on this captain."""
        draft = state.get('draft') or {}
        for key, kind in (('youBan', 'ban'), ('youPick', 'pick'), ('youClaim', 'claim')):
            if draft.get(key):
                return kind
        return None

    def play(self, state, now):
        """Act if this captain acts; check the clock it is shown either way."""
        kind = self.turn(state)
        left = state.get('phaseSecondsLeft', 0)
        if kind and left <= 0:
            self.zero_since = self.zero_since or now
            if now - self.zero_since > 2:
                raise Failure(f'{self.name}: her {kind} turn shows 00:00 for over 2 s and is still hers')
        else:
            self.zero_since = None
        draft = state.get('draft') or {}
        if self.acts and kind == 'ban':
            # Each team from its own end, so two captains banning at once never repeat a ban.
            options = draft['banOptions']
            self.expect_ok(self.call('ban', hull=options[0] if self.team == 0 else options[-1]), 'ban')
        elif self.acts and kind == 'pick':
            self.expect_ok(self.call('pick', hull=draft['legalPicks'][0]), 'pick')
        elif self.acts and kind == 'claim':
            mine = draft['teams'][self.team]
            free = [hull for hull in mine['picks'] if hull not in mine.get('claims', {})]
            self.expect_ok(self.call('claim', hull=free[0]), 'claim')
        if state['phase'] == 'loadout' and not draft.get('choosing') and not draft.get('ready'):
            self.expect_ok(self.call('ready'), 'ready')

    def expect_ok(self, result, what):
        status, reply = result
        if status != 200 or reply.get('ok') is False:
            raise Failure(f'{self.name}: {what} refused: {status} {reply}')


def phase_of(state):
    draft = state.get('draft') or {}
    if state['phase'] == 'loadout':
        return 'claims' if draft.get('choosing') else 'fitting'
    return state['phase']


def budget(phase, ban_rounds):
    return {'draft-bans': SECONDS['bans'] * max(1, ban_rounds), 'draft-picks': SECONDS['pick'] * 5,
            'claims': SECONDS['claim'] * 5, 'fitting': SECONDS['loadout'], 'active': ROUND_MINUTES * 60 + 15,
            'loading': 15, 'intermission': INTERMISSION, 'waiting': 5}.get(phase, 30) + SLACK


def own_slot_alive(state):
    own = state.get('ownSlot')
    for row in state.get('slots') or []:
        if own is not None and row.get('slot') == own:
            return row.get('alive')
    return None


class Battle:
    """The captains' battle clients, one log each."""

    def __init__(self, folder):
        self.folder, self.probes, self.logs, self.bea_lost = folder, {}, {}, False

    @staticmethod
    def join_name(details):
        """What the loader joins the battle with: the name, then the seat's join token after U+001F."""
        token = details.get('joinToken')
        return details['name'] + ('\x1f' + token if token else '')

    def start(self, captain, details, seconds, surrender_at=None):
        log = self.folder / f'probe-{captain.name}.log'
        command = [str(PROBE), '--host', details['host'], '--port', str(details['port']),
                   '--bind', captain.ip, '--password', f"{details['instanceId']}|{details['campaignId']}",
                   '--name', self.join_name(details), '--seconds', str(seconds), '--fire-every', '0']
        if surrender_at is not None:
            command += ['--surrender-at', str(surrender_at)]
        self.logs[captain.name] = log
        self.probes[captain.name] = subprocess.Popen(command, stdout=log.open('w'), stderr=subprocess.STDOUT)

    def intruder(self, details):
        """Ana's name from an address that never joined the lobby."""
        log = self.folder / 'probe-intruder.log'
        command = [str(PROBE), '--host', details['host'], '--port', str(details['port']), '--bind', '127.0.0.9',
                   '--password', f"{details['instanceId']}|{details['campaignId']}", '--name', details['name'],
                   '--seconds', '6', '--fire-every', '0']
        self.logs['intruder'] = log
        self.probes['intruder'] = subprocess.Popen(command, stdout=log.open('w'), stderr=subprocess.STDOUT)

    def text(self, name):
        return self.logs[name].read_text(errors='replace') if name in self.logs else ''

    def stop(self):
        for probe in self.probes.values():
            if probe.poll() is None:
                probe.terminate()
            try:
                probe.wait(timeout=10)
            except subprocess.TimeoutExpired:
                probe.kill()

    def check(self, intruder=True):
        ana, bea = self.text('Ana'), self.text('Bea')
        for name, text in (('Ana', ana), ('Bea', bea)):
            if 'INFO_PLAYERS received' not in text or 'Own scene' not in text:
                raise Failure(f'{name} never spawned in the battle:\n{text[-1500:]}')
        leave = [line.split()[1] for line in ana.splitlines() if line.startswith('CP_UPDATE leave=')]
        if not leave or leave[0] != 'leave=0':
            raise Failure(f'Leave must be closed while Ana\'s ship fights: {leave[:5]}')
        after = bea.split('SHIP_START_SURRENDER sent', 1)
        if len(after) < 2 or 'CP_UPDATE leave=1' not in after[1]:
            raise Failure('Leave must open for Bea once she strikes her colours')
        if not intruder:
            return
        intruder = self.text('intruder')
        if 'INFO_PLAYERS received' in intruder or 'Own scene' in intruder:
            raise Failure(f'Ana\'s name was let in from an address that never joined:\n{intruder[-1500:]}')


def listener_command(pid):
    """The command line of the battle server the lobby (pid) runs, or None."""
    for entry in os.listdir('/proc'):
        if not entry.isdigit():
            continue
        try:
            stat = Path(f'/proc/{entry}/stat').read_text()
            argv = Path(f'/proc/{entry}/cmdline').read_bytes().split(b'\0')
        except OSError:
            continue
        rest = stat[stat.rindex(')') + 2:].split()
        if int(rest[1]) == pid and stat[stat.index('(') + 1:stat.rindex(')')].startswith('promod-battle'):
            return [arg.decode() for arg in argv if arg]
    return None


def check_listener_flags(pid):
    """The battle server runs with the ruleset's values (ROUND_FLAGS) and the
    round's clock."""
    argv = listener_command(pid)
    if argv is None:
        raise Failure('no battle server running in the active phase')
    for flag, value in dict(ROUND_FLAGS, **{'--battle-minutes': None}).items():
        if flag not in argv:
            raise Failure(f'battle server started without {flag}: {argv}')
        if value is not None and argv[argv.index(flag) + 1] != value:
            raise Failure(f'battle server {flag} {argv[argv.index(flag) + 1]}, the ruleset says {value}')
    if float(argv[argv.index('--battle-minutes') + 1]) != ROUND_MINUTES:
        raise Failure(f'battle server --battle-minutes {argv[argv.index("--battle-minutes") + 1]}, ruleset {ROUND_MINUTES}')


def check_result(result, ana, bea):
    if not result:
        raise Failure('no round result in the intermission')
    if result.get('winner') != 0:
        raise Failure(f"Ana's team (0) should win on fewer hulls lost: {result.get('winner')} {result.get('teams')}")
    rows = {row['name']: row for row in result.get('rows', [])}
    if not {'Ana', 'Bea'} <= set(rows):
        raise Failure(f'the scoreboard misses a captain: {sorted(rows)}')
    if rows['Ana'].get('wood') != 'broadside' or rows['Bea'].get('wood') != 'fast':
        raise Failure(f'wood builds changed on the scoreboard: {rows}')
    # Striking the last ship ends the round at once, so the lost ship shows
    # in the scoreboard (and in the live slots only if a poll caught it).
    lost = [team.get('lost') for team in result.get('teams', [])]
    if lost != [0, 1] or rows['Bea'].get('status') == rows['Ana'].get('status'):
        raise Failure(f"the scoreboard should show Bea's ship lost and Ana's not: lost {lost}, "
                      f"statuses {rows['Ana'].get('status')} / {rows['Bea'].get('status')}")
    for captain, wanted in ((ana, dict(rounds=1, wins=1)), (bea, dict(rounds=1, losses=1, shipsLost=1))):
        stats = (captain.state().get('career') or {}).get('stats') or {}
        if any(stats.get(key) != value for key, value in wanted.items()):
            raise Failure(f"{captain.name}'s career does not count the round: {stats}")


def run(lobby, folder):
    ana = Captain(lobby, 'Ana', '127.0.0.2', 0, acts=False)
    bea = Captain(lobby, 'Bea', '127.0.0.3', 1, acts=True)
    seen, current, entered = [], None, time.monotonic()
    started = time.monotonic()
    battle, result, voted = Battle(folder), None, None
    while True:
        now = time.monotonic()
        if now - started > 600:
            raise Failure(f'the round took over 10 minutes; phases {seen}')
        states = [ana.state(), bea.state()]
        phase = phase_of(states[0])
        if phase != current:
            print(f'  {now - started:6.1f} s  {phase}', flush=True)
            if current == 'intermission' and phase in ('draft-bans', 'draft-picks', 'waiting'):
                break  # the next round's draft
            seen.append(phase)
            current, entered = phase, now
        draft = states[0].get('draft') or {}
        rounds = draft.get('banRounds', 1) if phase == 'draft-bans' else 1
        if now - entered > budget(phase, rounds):
            raise Failure(f'{phase} ran {now - entered:.0f} s, over its {budget(phase, rounds)} s')
        if phase_of(states[1]) == 'fitting' and not states[1]['draft'].get('ready'):  # Bea's own state: she readies by it, below
            hull = states[1]['draft']['ownClaim']
            bea.expect_ok(bea.call('fit', preset=hull, wood='fast'), 'wood')
            opponent = ana.state()['draft']['teams'][1]
            if opponent['woods'][hull] != 'fast' or opponent['br'] != states[1]['draft']['teams'][1]['br']:
                raise Failure(f'public wood missing or BR changed: {opponent}')
        if phase == 'active' and states[0]['slots']:
            if {r['name']: r.get('wood') for r in states[0]['slots']} != {'Ana': 'broadside', 'Bea': 'fast'}:
                raise Failure('locked wood builds missing in battle')
        for captain, state in zip((ana, bea), states):
            captain.play(state, now)
        if phase == 'active' and not battle.probes:
            check_listener_flags(lobby.process.pid)
            details = [state.get('battle') if state.get('inBattle') else None for state in states]
            if all(d and d.get('port') and d.get('host') for d in details):
                battle.start(ana, details[0], seconds=ROUND_MINUTES * 60 + 20)
                battle.start(bea, details[1], seconds=ROUND_MINUTES * 60 + 20, surrender_at=3)
                battle.intruder(details[0])
                # the battle server lets in only this round's drafted captains.
                lines = (folder / 'state' / 'active.roster').read_text().splitlines()
                allowed = sorted(line.split()[1] for line in lines if line.startswith('#allow '))
                if allowed != ['127.0.0.2', '127.0.0.3']:
                    raise Failure(f"the roster's #allow list is {allowed}, not the two drafted captains")
            elif now - entered > 5:
                raise Failure(f'no battle to join: {details}')
        if phase == 'active' and battle.probes and own_slot_alive(states[1]) is False:
            battle.bea_lost = True
        if phase == 'intermission' and result is None:
            result = states[0].get('roundResult')
        # Both vote for the set just sailed, which the rotation would not pick next. The
        # vote may take a minute: it must end early (budget), with everyone's vote in.
        vote = states[0].get('vote') if phase == 'intermission' else None
        if vote and not voted:
            if (vote['on'], [choice['set'] for choice in vote['choices']][1:]) != ('set', [states[0]['mode']]):
                raise Failure(f'the vote should offer both sets, the rotation\'s next first: {vote}')
            voted = vote['choices'][1]
            for captain in (ana, bea):
                captain.expect_ok(captain.call('vote', set=voted['set']), 'vote')
        time.sleep(0.25)
    if not voted or states[0]['mode'] != voted['set']:
        raise Failure(f"both voted for {voted and voted['set']}, but {states[0]['mode']} is next")
    battle.stop()
    # One captain per team claims his hull with his pick, so no claims phase.
    for wanted in ('draft-bans', 'draft-picks', 'fitting', 'active', 'intermission'):
        if wanted not in seen:
            raise Failure(f'phase {wanted} never came; phases {seen}')
    battle.check()
    check_result(result, ana, bea)
    status, reply, _ = lobby.request('POST', '/promod/leave', {}, ip=ana.ip, token=ana.token)
    if status != 200:
        raise Failure(f'Ana could not leave: {status} {reply}')
    status, _ = ana.call('state')
    if status != 401:
        raise Failure(f'Ana\'s session still answers after leaving ({status})')
    return seen


def usage(pid):
    """Resident memory (KB), open files and threads of a process."""
    status = dict(line.split(':', 1) for line in Path(f'/proc/{pid}/status').read_text().splitlines() if ':' in line)
    return dict(rss=int(status['VmRSS'].split()[0]), files=len(os.listdir(f'/proc/{pid}/fd')),
                threads=int(status['Threads']))


def battle_servers(pid):
    """Battle servers the lobby has running."""
    count = 0
    for entry in os.listdir('/proc'):
        if entry.isdigit():
            try:
                stat = Path(f'/proc/{entry}/stat').read_text()
            except OSError:
                continue
            name, rest = stat[stat.index('(') + 1:stat.rindex(')')], stat[stat.rindex(')') + 2:].split()
            if int(rest[1]) == pid and name.startswith('promod-battle'):
                count += 1
    return count


def soak(lobby, folder, rounds):
    """Coastal rounds back to back; returns the usage samples, one per round."""
    ana = Captain(lobby, 'Ana', '127.0.0.2', 0, acts=True)
    bea = Captain(lobby, 'Bea', '127.0.0.3', 1, acts=True)
    samples, done, current, entered = [], 0, None, time.monotonic()
    battle, result, started = None, None, time.monotonic()
    while done < rounds:
        now = time.monotonic()
        states = [ana.state(), bea.state()]
        phase = phase_of(states[0])
        if phase != current:
            if current == 'intermission':
                battle.stop()
                battle.check(intruder=False)
                if not result or result.get('winner') != 0:
                    raise Failure(f'round {done + 1}: Ana\'s team should win: {result}')
                done += 1
                for captain, key in ((ana, 'wins'), (bea, 'losses')):
                    stats = (captain.state().get('career') or {}).get('stats') or {}
                    if stats.get('rounds') != done or stats.get(key) != done:
                        raise Failure(f'round {done}: {captain.name}\'s career {stats}')
                sample = dict(usage(lobby.process.pid), battles=battle_servers(lobby.process.pid))
                samples.append(sample)
                print(f'  round {done:3}  {now - started:6.0f} s  rss {sample["rss"] / 1024:6.1f} MB  '
                      f'files {sample["files"]:3}  threads {sample["threads"]:3}  battle servers {sample["battles"]}',
                      flush=True)
                if sample['battles'] > 1:
                    raise Failure(f'round {done}: {sample["battles"]} battle servers running')
                battle, result = None, None
            current, entered = phase, now
        if now - entered > budget(phase, 1):
            raise Failure(f'round {done + 1}: {phase} ran {now - entered:.0f} s, over its {budget(phase, 1)} s')
        for captain, state in zip((ana, bea), states):
            captain.play(state, now)
        if phase == 'active' and battle is None:
            details = [state.get('battle') if state.get('inBattle') else None for state in states]
            if all(d and d.get('port') and d.get('host') for d in details):
                battle = Battle(folder)
                battle.start(ana, details[0], seconds=ROUND_MINUTES * 60 + 20)
                battle.start(bea, details[1], seconds=ROUND_MINUTES * 60 + 20, surrender_at=3)
            elif now - entered > 5:
                raise Failure(f'round {done + 1}: no battle to join: {details}')
        if phase == 'intermission' and result is None:
            result = states[0].get('roundResult')
        time.sleep(0.25)
    return samples


def check_growth(samples):
    """Nothing may keep growing: the last rounds against the rounds after
    warm-up (the first quarter)."""
    warm = samples[len(samples) // 4:len(samples) // 2]
    last = samples[-max(1, len(samples) // 4):]
    peak = {key: max(s[key] for s in warm) for key in ('rss', 'files', 'threads')}
    worst = {key: max(s[key] for s in last) for key in ('rss', 'files', 'threads')}
    margins = dict(rss=peak['rss'] * 0.10 + 4096, files=2, threads=4)
    grown = {key: (peak[key], worst[key]) for key in margins if worst[key] > peak[key] + margins[key]}
    # A count that rises in every round of the second half leaks, whatever
    # the margin.
    second = samples[len(samples) // 2 - 1:]
    for key in ('files', 'threads'):
        if all(b[key] > a[key] for a, b in zip(second, second[1:])):
            grown[key] = (second[0][key], second[-1][key])
    if grown:
        raise Failure(f'the lobby keeps growing (after warm-up -> last rounds): {grown}')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', type=int, default=0, help='default 28990')
    parser.add_argument('--listener', type=Path, default=SERVER / 'native/bin/promod-battle',
                        help='the battle server binary (a test build, for instance)')
    parser.add_argument('--soak', type=int, default=0, metavar='ROUNDS',
                        help='ROUNDS coastal rounds back to back, checking the lobby does not grow')
    args = parser.parse_args()
    if args.soak and args.soak < 8:
        raise SystemExit('--soak needs 8 rounds or more to tell growth from warm-up')
    label = 'c++'
    port = args.port or 28990
    listener = args.listener.resolve()
    if not listener.exists():
        raise SystemExit(f'{listener} is missing: run native/build.sh')
    if not PROBE.exists():
        raise SystemExit(f'{PROBE} is missing: this test needs the headless battle client')
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        cfg = config(folder, port, listener, maps='santos@coastal' if args.soak else 'santos@frigates, santos@coastal',
                     **({} if args.soak else ROUND_RULES))
        command = [str(SERVER / 'lobby/bin/promod-server'), '-c', str(cfg)]
        lobby = Lobby(label, command, port, folder)
        try:
            if args.soak:
                samples = soak(lobby, folder, args.soak)
                check_growth(samples)
            else:
                seen = run(lobby, folder)
        except Failure as failure:
            print(f'FAIL ({label}): {failure}', file=sys.stderr)
            print((folder / 'log.txt').read_text(errors='replace')[-4000:], file=sys.stderr)
            battle_log = folder / 'state' / 'battle.log'
            if battle_log.exists():
                print(battle_log.read_text(errors='replace')[-3000:], file=sys.stderr)
            for probe in sorted(folder.glob('probe-*.log')):
                print(f'--- {probe.name}\n' + probe.read_text(errors='replace')[-1500:], file=sys.stderr)
            return 1
        finally:
            lobby.stop()
    if args.soak:
        first, last = samples[0], samples[-1]
        print(f'{label}: {args.soak} rounds passed; lobby rss {first["rss"] / 1024:.1f} -> {last["rss"] / 1024:.1f} MB, '
              f'files {first["files"]} -> {last["files"]}, threads {first["threads"]} -> {last["threads"]}')
        return 0
    print(f'{label}: a whole round passed ({" -> ".join(seen)} -> next draft)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
