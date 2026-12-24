"""Rulesets, ready-up and the game build against the real C++ lobby
(lobby/bin/promod-server), over HTTP:

- a server.cfg with a setting that moved to the ruleset, or naming a ruleset
  that doesn't exist, stops the server at start with a message saying why;
- the shipped `match` reports itself unmodified, with the hash
  rulesets/official.json records, its format, and the game build of the
  game data (gamedata/BUILD, or else gamedata.pak's header); joins on protocol 1 or from another game build are
  refused, from the same build or with none accepted;
- a host's own `match` in [paths] rulesets is used before the shipped one,
  and /promod/info lists exactly what it changed;
- ready-up: with both teams full the draft waits until every captain is
  ready; taking a ready back, or any change of seats, clears it; once all
  are ready the draft starts; a team left short during the draft sends the
  round back to waiting, where everyone readies again;
- without ready-up, `ready` before the draft is refused and the draft starts
  as soon as both teams have a captain;
- game data without a BUILD file reports no build and checks none;
- a rule file in a ruleset's folder, or an item value naming an effect the
  item lacks, stops the server at start; values per battle set (slots,
  timers) and item values are used, listed in /promod/info, and the round's
  item values reach the players in the state.

    python3 tools/e2e_ruleset.py

Run from server/, with arenas/, lobby/bin/promod-server built and game data:
either gamedata/ with its BUILD (tools/prepare.py writes both), or a
release's gamedata.pak. With only the pack, each lobby decodes it into its
own state, as a host's server does, and the build is the pack's gameBuild.
No battle is played (the battle server is never started).
"""
import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))
sys.path.insert(0, str(SERVER))

from lobby_process import Lobby  # noqa: E402
from promod_server import datapack  # noqa: E402

BINARY = SERVER / 'lobby/bin/promod-server'
OFFICIAL = json.loads((SERVER / 'rulesets' / 'official.json').read_text(encoding='utf-8'))
PORT = 28970
ARROW = '→'
PACK = SERVER / 'gamedata.pak'
# The lobby's use_gamedata: gamedata/ with its BUILD as prepare.py writes it,
# else the release's pack, whose header names the build.
FROM_PACK = not (SERVER / 'gamedata' / 'BUILD').is_file() and PACK.is_file()


# The game files this test reads itself (main sets it): gamedata/, or the
# pack decoded once into the test's temporary folder.
GAME_FILES = SERVER / 'gamedata'


def game_build() -> str:
    if FROM_PACK:
        build = datapack.read_header(PACK)[0].get('gameBuild', '')
        return build if isinstance(build, str) else str(build)
    return (SERVER / 'gamedata' / 'BUILD').read_text(encoding='utf-8').strip()


class Failure(Exception):
    pass


def expect(condition, what):
    if not condition:
        raise Failure(what)
    print(f'ok    {what}', flush=True)


def write_config(folder: Path, port: int, ruleset: str, rulesets: Path | None = None, gamedata: Path | None = None,
                 extra: str = '', tail: str = '') -> Path:
    (folder / 'state').mkdir(parents=True, exist_ok=True)
    path = folder / 'server.cfg'
    path.write_text(f"""[server]
name = Ruleset E2E
port = {port}
bind = 127.0.0.1
ruleset = {ruleset}
max_players = 10
allow_preview = on
maps = santos@coastal
{extra}
[paths]
{f'rulesets = {rulesets}' if rulesets else ''}
gamedata = {gamedata or (folder / 'gamedata' if FROM_PACK else SERVER / 'gamedata')}
{f'datapack = {PACK}' if FROM_PACK and not gamedata else ''}
arenas = {SERVER / 'arenas'}
state = {folder / 'state'}
listener = {SERVER / 'native/bin/promod-battle'}
[master]
urls =
{tail}
""", encoding='utf-8')
    return path


def own_ruleset(root: Path, ruleset_id: str, base: str, **sections) -> Path:
    """root/<id>/ruleset.json: the shipped base with sections ({'format': {...}}) changed."""
    document = json.loads((SERVER / 'rulesets' / base / 'ruleset.json').read_text(encoding='utf-8'))
    for section, values in sections.items():
        document[section].update(values)
    (root / ruleset_id).mkdir(parents=True, exist_ok=True)
    (root / ruleset_id / 'ruleset.json').write_text(json.dumps(document, indent=2), encoding='utf-8')
    return root


def refused_at_start(folder: Path, cfg: Path, wanted: str, what: str):
    try:
        run = subprocess.run([str(BINARY), '-c', str(cfg)], cwd=SERVER, capture_output=True, text=True, timeout=30)
    except subprocess.TimeoutExpired:
        raise Failure(f'{what}: the server started') from None
    output = run.stdout + run.stderr
    expect(run.returncode != 0 and wanted in output, f'{what}: refused at start ("{wanted}")')


class Player:
    count = 0

    def __init__(self, lobby, name, team=None, **join):
        Player.count += 1
        self.lobby, self.name, self.ip = lobby, name, f'127.0.9.{Player.count}'
        body = dict(protocol=4, name=name, flag=0, key=f'ruleset-e2e-{name.lower()}-key-000', **join)
        status, reply, _ = lobby.request('POST', '/promod/join', body, ip=self.ip)
        if status != 200:
            raise Failure(f'{name} could not join: {status} {reply}')
        self.token = reply['token']
        if team is not None:
            self.ok('seat', team=team)

    def call(self, action, **data):
        status, reply, _ = self.lobby.request('POST', '/promod/call', dict(action=action, **data), ip=self.ip,
                                              token=self.token)
        return status, reply

    def ok(self, action, **data):
        status, reply = self.call(action, **data)
        if status != 200 or not reply.get('ok'):
            raise Failure(f'{self.name} {action} {data}: {status} {reply}')
        return reply

    def state(self):
        return self.ok('state')


def join_status(lobby, **body):
    Player.count += 1
    sent = dict(dict(protocol=4, name='Probe', flag=0, key=f'ruleset-e2e-probe{Player.count:04d}-key'), **body)
    status, reply, _ = lobby.request('POST', '/promod/join', sent, ip=f'127.0.8.{Player.count}')
    return status, reply


def wait_phase(player, wanted, seconds=8):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        state = player.state()
        if state['phase'] in wanted:
            return state
        time.sleep(0.2)
    raise Failure(f'phase still {player.state()["phase"]} after {seconds} s, wanted {wanted}')


def stays_waiting(player, seconds=2.5):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        state = player.state()
        if state['phase'] != 'waiting':
            return False
        time.sleep(0.25)
    return True


def stays_drafting(player, seconds=2.5):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if player.state()['phase'] == 'waiting':
            return False
        time.sleep(0.25)
    return True


def started(label, folder, cfg, port):
    return Lobby(label, [str(BINARY), '-c', str(cfg)], port, folder)


def start_refusals(temp: Path):
    for name, extra, tail, ruleset, wanted in (
            ('min_per_team', 'min_per_team = 1', '', 'public', 'moved to the ruleset'),
            ('[battle]', '', '[battle]\ncannon_flight_scale = 1.0', 'public', 'moved to the ruleset'),
            ('too few places', 'max_players = 6', '', 'match', 'can never fill two teams'),
            ('unknown ruleset', '', '', 'nope', 'found: match, public')):
        folder = temp / f'refused-{len(name)}'
        refused_at_start(folder, write_config(folder, PORT, ruleset, extra=extra, tail=tail), wanted, name)


def shipped_match(temp: Path):
    folder = temp / 'match'
    lobby = started('match', folder, write_config(folder, PORT, 'match'), PORT)
    try:
        status, info, _ = lobby.request('GET', '/promod/info', ip='127.0.0.1')
        rules = info['ruleset']
        expect(rules['id'] == 'match' and rules['label'] == 'Match 5v5', 'match: id and label')
        expect(rules['modified'] is False and rules['changed'] == [], 'match: unmodified')
        expect(rules['hash'] == OFFICIAL['match']['hash'], 'match: the hash official.json records')
        expect((info['minPerTeam'], info['readyUp'], info['roundMinutes'], info['sailingModel']) == (5, True, 15, 'nostalgia'),
               'match: format and sailing model in the info')
        build = game_build()
        expect(len(build) == 64 and info['gameBuild'] == build,
               'match: the game build of ' + ('gamedata.pak' if FROM_PACK else 'gamedata/BUILD'))
        expect(info['protocol'] == 4, 'protocol 4')
        for older in (1, 3):  # 3: 0.1.1
            status, reply = join_status(lobby, protocol=older)
            expect(status == 403 and reply['code'] == 'protocol' and reply.get('errorId') == 'other_protocol',
                   f'a protocol {older} client is refused and told to update')
        other = 'f' * 64 if build != 'f' * 64 else 'e' * 64
        status, reply = join_status(lobby, gameBuild=other)
        expect(status == 403 and reply['code'] == 'build' and build[:12] in reply['error'],
               'a client on another game build is refused, naming both')
        expect(join_status(lobby, gameBuild=build)[0] == 200, 'a client on the same game build joins')
        expect(join_status(lobby)[0] == 200, 'a client that sends no build joins')
    finally:
        lobby.stop()


def host_override(temp: Path):
    folder = temp / 'override'
    root = own_ruleset(folder / 'own', 'match', 'match', format=dict(minPerTeam=1),
                       battle=dict(cannonFlightScale=1.0))
    lobby = started('override', folder, write_config(folder, PORT + 1, 'match', rulesets=root), PORT + 1)
    try:
        info = lobby.request('GET', '/promod/info', ip='127.0.0.1')[1]
        rules = info['ruleset']
        expect(rules['modified'] is True and rules['hash'] != OFFICIAL['match']['hash'],
               "host's match: modified, another hash")
        expect(rules['changed'] == [f'battle.cannonFlightScale 1.5{ARROW}1.0', f'format.minPerTeam 5{ARROW}1'],
               "host's match: the changes listed")
        expect(info['minPerTeam'] == 1, "host's match: used before the shipped one")
    finally:
        lobby.stop()


def ready_up(temp: Path):
    folder = temp / 'ready'
    root = own_ruleset(folder / 'own', 'cup', 'match', format=dict(minPerTeam=2, intermission=3))
    lobby = started('ready-up', folder, write_config(folder, PORT + 2, 'cup', rulesets=root), PORT + 2)
    try:
        info = lobby.request('GET', '/promod/info', ip='127.0.0.1')[1]
        expect(info['ruleset']['modified'] is True and info['ruleset']['changed'] == [],
               "a host's own ruleset: modified, nothing to compare with")
        ana, bea = Player(lobby, 'Ana', 0), Player(lobby, 'Bea', 1)
        state = ana.state()
        expect(state['readyUp'] is True and state['lobbyReady'] == dict(ready=False, count=0, needed=2, teamsFull=False, secondsLeft=None),
               'ready-up shown; teams not full yet')
        ana.ok('ready')
        expect(ana.state()['lobbyReady']['count'] == 1, 'a ready before the teams are full counts')
        cid, dan = Player(lobby, 'Cid', 0), Player(lobby, 'Dan', 1)
        state = ana.state()['lobbyReady']
        # One player's seat moves cannot hold the draft: the others' readies stay.
        expect(state == dict(ready=True, count=1, needed=4, teamsFull=True, secondsLeft=None),
               "new captains keep the others' readies")
        for player in (ana, bea, cid):
            player.ok('ready')
        expect(stays_waiting(ana), 'three of four ready: the draft waits')
        cid.ok('ready', ready=False)
        expect(ana.state()['lobbyReady']['count'] == 2, 'a ready taken back')
        cid.ok('ready')
        dan.ok('unseat')
        state = ana.state()['lobbyReady']
        expect(state['count'] == 3 and state['teamsFull'] is False, "a captain leaving their team keeps the others' readies")
        status, reply = dan.call('ready')
        expect(status == 400 and 'choose a team' in reply.get('error', ''), 'a spectator cannot ready up')
        dan.ok('seat', team=1)
        for player in (ana, bea, cid):
            player.ok('ready')
        expect(stays_waiting(ana, 1.5), 'still waiting for the last captain')
        dan.ok('ready')
        state = wait_phase(ana, ('draft-bans', 'draft-picks'))
        expect(state['lobbyReady'] is None, 'all four ready: the draft starts')
        status, reply = ana.call('ready', ready=False)
        expect(status == 400, 'no lobby ready-up once the draft runs')
        time.sleep(5.5)  # Dan's fourth seat change: past the burst, one every 5 s (kSeatRate)
        dan.ok('unseat')
        expect(stays_drafting(ana, 1.5), 'a captain leaving during the draft: the draft goes on')
        bea.ok('unseat')
        state = wait_phase(ana, ('waiting',))
        expect(state['lobbyReady'] == dict(ready=False, count=0, needed=2, teamsFull=False, secondsLeft=None),
               'a team with nobody seated: back to waiting, readies cleared')
        bea.ok('seat', team=1)
        time.sleep(5.5)  # Dan's fifth
        dan.ok('seat', team=1)
        expect(stays_waiting(ana, 1.5), 'teams full again: the draft waits for every ready again')
    finally:
        lobby.stop()


def ready_timeout(temp: Path):
    """one captain who never presses Ready cannot hold the draft forever."""
    folder = temp / 'timeout'
    root = own_ruleset(folder / 'own', 'cup', 'match', format=dict(minPerTeam=1, intermission=3))
    lobby = started('ready-timeout', folder, write_config(folder, PORT + 9, 'cup', rulesets=root,
                                                          extra='ready_up_timeout = 4'), PORT + 9)
    try:
        ana, bea = Player(lobby, 'Ana', 0), Player(lobby, 'Bea', 1)
        expect(stays_waiting(ana, 6.0), 'nobody ready: the draft waits past the timeout')
        expect(ana.state()['lobbyReady']['secondsLeft'] is None, 'nobody ready: no timeout running')
        ana.ok('ready')
        time.sleep(1.0)  # the lobby's next step starts the clock
        left = ana.state()['lobbyReady']['secondsLeft']
        expect(isinstance(left, (int, float)) and 0 < left <= 4, f'half the captains ready: the timeout runs ({left})')
        state = wait_phase(ana, ('draft-bans', 'draft-picks'), seconds=10)
        expect(state['lobbyReady'] is None, "the timeout starts the draft without Bea's ready")
    finally:
        lobby.stop()


def no_ready_up(temp: Path):
    folder = temp / 'public'
    root = own_ruleset(folder / 'own', 'open', 'public', format=dict(intermission=3))
    lobby = started('public', folder, write_config(folder, PORT + 3, 'open', rulesets=root), PORT + 3)
    try:
        ana = Player(lobby, 'Ana', 0)
        status, reply = ana.call('ready')
        expect(status == 400 and reply.get('error') == 'this ruleset starts rounds without a ready-up',
               'without ready-up, ready is refused')
        expect(ana.state()['lobbyReady'] is None and ana.state()['readyUp'] is False, 'no ready-up in the state')
        Player(lobby, 'Bea', 1)
        wait_phase(ana, ('draft-bans', 'draft-picks'))
        expect(True, 'one captain a side: the draft starts on its own')
    finally:
        lobby.stop()


def an_item_effect():
    """The first item of the game data with an effect, and that effect."""
    for line in (GAME_FILES / 'extracted/items/modules.txt').read_text(encoding='utf-8').splitlines():
        fields = line.split()
        if len(fields) == 6 and fields[0] == 'modifier':
            return fields[1], fields[3]
    raise Failure('modules.txt has no modifier row')


def values_only(temp: Path):
    item, effect = an_item_effect()
    folder = temp / 'files'
    root = own_ruleset(folder / 'own', 'cup', 'match')
    (root / 'cup' / 'class_rules.json').write_text((SERVER / 'data' / 'class_rules.json').read_text(encoding='utf-8'),
                                                   encoding='utf-8')
    refused_at_start(folder, write_config(folder, PORT + 5, 'cup', rulesets=root), "rule files can't be replaced",
                     'a rule file in the ruleset folder')
    folder = temp / 'noeffect'
    root = own_ruleset(folder / 'own', 'cup', 'match')
    document = json.loads((root / 'cup' / 'ruleset.json').read_text(encoding='utf-8'))
    document['items'] = {item: {'NOT_AN_EFFECT': 2}}
    (root / 'cup' / 'ruleset.json').write_text(json.dumps(document), encoding='utf-8')
    refused_at_start(folder, write_config(folder, PORT + 5, 'cup', rulesets=root), 'has no such effect',
                     'an item value naming an effect the item lacks')

    folder = temp / 'values'
    root = own_ruleset(folder / 'own', 'match', 'match', format=dict(minPerTeam=1, pickSeconds=25))
    document = json.loads((root / 'match' / 'ruleset.json').read_text(encoding='utf-8'))
    document['sets'] = {'coastal': {'bookSlots': 2, 'items': {item: {effect: 1.5}}}}
    document['items'] = {item: {'*': 0.5}}
    (root / 'match' / 'ruleset.json').write_text(json.dumps(document), encoding='utf-8')
    lobby = started('values', folder, write_config(folder, PORT + 5, 'match', rulesets=root), PORT + 5)
    try:
        rules = lobby.request('GET', '/promod/info', ip='127.0.0.1')[1]['ruleset']
        wanted = {f'format.pickSeconds -{ARROW}25', f'sets.coastal.bookSlots -{ARROW}2',
                  f'sets.coastal.items.{item}.{effect} -{ARROW}1.5', f'items.{item}.* -{ARROW}0.5'}
        expect(rules['modified'] is True and wanted <= set(rules['changed']),
               "values per set and item values: listed in the server's info")
        ana = Player(lobby, 'Ana', 0)
        state = ana.state()
        expect(state['itemScales'] == {item: {effect: 1.5, '*': 0.5}},
               "the round's item values in the state: the set's own over the ruleset's")
        most = 0
        for preset in state['ships']:
            time.sleep(0.5)  # a player's equipment rate: 2 a second (kKitRate)
            slots = ana.ok('equipment', preset=preset)['equipment']['slots']
            most = max(most, sum(slot['kind'] == 'books' for slot in slots))
        expect(most == 2, 'sets.coastal.bookSlots: at most 2 book slots on every coastal ship')
    finally:
        lobby.stop()


def no_build(temp: Path):
    """Game data without BUILD: the server knows no build and checks none."""
    folder = temp / 'nobuild'
    gamedata = folder / 'gamedata'
    gamedata.mkdir(parents=True)
    for entry in GAME_FILES.iterdir():
        if entry.name not in ('BUILD', '.pack'):
            (gamedata / entry.name).symlink_to(entry)
    lobby = started('no build', folder, write_config(folder, PORT + 4, 'public', gamedata=gamedata), PORT + 4)
    try:
        info = lobby.request('GET', '/promod/info', ip='127.0.0.1')[1]
        expect(info['gameBuild'] == '', 'no BUILD file: no game build reported')
        expect(join_status(lobby, gameBuild='d' * 64)[0] == 200, 'no build known: any client build joins')
    finally:
        lobby.stop()


def main():
    for needed in (BINARY, SERVER / 'arenas' / 'maps.json'):
        if not needed.exists():
            raise SystemExit(f'{needed} is missing')
    if not FROM_PACK and not (SERVER / 'gamedata' / 'BUILD').is_file():
        raise SystemExit(f"no game data: neither {SERVER / 'gamedata' / 'BUILD'} nor {PACK}")
    print('game data: ' + ('gamedata.pak (build from its header)' if FROM_PACK else 'gamedata/ with BUILD'), flush=True)
    global GAME_FILES
    with tempfile.TemporaryDirectory() as temp:
        if FROM_PACK:
            GAME_FILES = datapack.ensure(PACK, Path(temp) / 'unpacked')
        try:
            for test in (start_refusals, shipped_match, host_override, ready_up, ready_timeout, no_ready_up, values_only,
                         no_build):
                test(Path(temp))
        except Failure as failure:
            print(f'FAIL: {failure}', file=sys.stderr)
            for log in sorted(Path(temp).glob('*/log.txt')):
                print(f'--- {log.parent.name}\n' + log.read_text(errors='replace')[-2500:], file=sys.stderr)
            return 1
    print('ruleset test passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
