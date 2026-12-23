"""The Offline / LAN page's server, with the very server.cfg the game writes
(promod-client-tests --local-config) and started as the game starts it:

- against bots, with no password, it answers on 127.0.0.1 and on this
  computer's own address (anyone on the network may join), and takes a join
  from that address;
- with a password it refuses a wrong one;
- it never talks to a master and sets up no update check;
- one captain starts a battle against bots;
- a friend on the network who joins during it takes a bot's ship and sails it,
  with the seat's join token and not without, the teams' players kept even;
- it stops, its battle server too, when the game's process is killed.

    python3 tools/e2e_local.py

Run from server/, with the client tests built (client/tests/run.sh),
gamedata/, arenas/, lobby/bin/promod-server and native/bin/promod-battle.
"""
import http.client
import ipaddress
import json
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

import e2e_round as e2e  # noqa: E402

CLIENT = SERVER.parent / 'client/tests/bin/promod-client-tests.dll'


def own_address():
    """This machine's private network address; None without one (a public one is no LAN)."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        try:
            probe.connect(('192.0.2.1', 9))
        except OSError:
            return None
        address = probe.getsockname()[0]
    return address if ipaddress.ip_address(address).is_private and not address.startswith('127.') else None


def answers(address, port):
    try:
        connection = http.client.HTTPConnection(address, port, timeout=2)
        connection.request('GET', '/promod/info')
        return json.loads(connection.getresponse().read())
    except OSError:
        return None


def alive(pid):
    try:
        return Path(f'/proc/{pid}/stat').read_text().rsplit(')', 1)[1].split()[0] != 'Z'
    except OSError:
        return False


def children(pid):
    return [int(p.name) for p in Path('/proc').iterdir() if p.name.isdigit() and parent_of(p) == pid]


def parent_of(process):
    try:
        return int((process / 'stat').read_text().rsplit(')', 1)[1].split()[1])
    except OSError:
        return -1


class Game:
    """A stand-in for the game: a process of its own, and the server told of it."""

    def __init__(self, folder, bots, port, password):
        # As installed: server/ and local/ side by side, the path with a space.
        (folder / 'NA Promod/local').mkdir(parents=True)
        (folder / 'NA Promod/server').symlink_to(SERVER)
        folder = folder / 'NA Promod/local'
        self.folder, self.port = folder, port
        config = subprocess.run(['dotnet', str(CLIENT), '--local-config', 'bots' if bots else 'nobots', str(port), password, 'santos@coastal'],
                                capture_output=True, text=True, check=True).stdout
        (folder / 'server.cfg').write_text(config, encoding='utf-8')
        self.process = subprocess.Popen(['sleep', '300'])
        self.log = open(folder / 'log.txt', 'w')
        self.server = subprocess.Popen([str(SERVER / 'lobby/bin/promod-server'), '-c', 'server.cfg', '--parent', str(self.process.pid)],
                                       cwd=folder, stdout=self.log, stderr=subprocess.STDOUT)

    def wait(self, address):
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline and self.server.poll() is None:
            info = answers(address, self.port)
            if info:
                return info
            time.sleep(0.2)
        raise e2e.Failure('the server did not start: ' + (self.folder / 'log.txt').read_text()[-1500:])

    # The Lobby of e2e_round's Captain.
    def request(self, method, path, body=None, *, ip, token=None, timeout=10):
        # Someone on the network asks at (and from) the network address.
        host = '127.0.0.1' if ip.startswith('127.') else ip
        connection = http.client.HTTPConnection(host, self.port, timeout=timeout, source_address=(ip, 0))
        connection.request(method, path, json.dumps(body).encode() if body is not None else None,
                           {'X-Promod-Session': token} if token else {})
        response = connection.getresponse()
        value = json.loads(response.read())
        connection.close()
        return response.status, value, None

    def crash(self):
        """Kill the game; the server and its battle server must follow."""
        battle = children(self.server.pid)
        self.process.send_signal(signal.SIGKILL)
        self.process.wait()
        try:
            self.server.wait(20)
        except subprocess.TimeoutExpired:
            raise e2e.Failure('the server outlived the game')
        time.sleep(0.5)
        left = [pid for pid in battle if alive(pid)]
        if left:
            raise e2e.Failure(f'battle servers outlived the game: {left}')
        return battle

    def close(self):
        for process in (self.process, self.server):
            if process.poll() is None:
                process.kill()
                process.wait()
        self.log.close()


def check_log(folder):
    text = (folder / 'log.txt').read_text()
    if 'master' in text:
        raise e2e.Failure('it talked of a master: ' + text[-1500:])


def join_from(address, port, password=None):
    """A join sent to (and from) this computer's own network address: a friend on the network."""
    connection = http.client.HTTPConnection(address, port, timeout=5, source_address=(address, 0))
    body = {'protocol': e2e.PROTOCOL, 'name': 'Bea', 'key': 'k' * 32}
    if password is not None:
        body['password'] = password
    connection.request('POST', '/promod/join', json.dumps(body), {'Content-Type': 'application/json'})
    response = connection.getresponse()
    return response.status, response.read().decode()


def against_bots(folder, own):
    game = Game(folder, True, 28950, '')
    try:
        info = game.wait('127.0.0.1')
        if info.get('password'):
            raise e2e.Failure('a game with no password asks for one')
        if own:
            if not answers(own, 28950):
                raise e2e.Failure(f'the game against bots does not answer on the network ({own})')
            status, reply = join_from(own, 28950)
            if status != 200:
                raise e2e.Failure(f'a player on the network was refused: {status} {reply}')
            leave = http.client.HTTPConnection(own, 28950, timeout=5, source_address=(own, 0))
            leave.request('POST', '/promod/leave', b'{}', {'X-Promod-Session': json.loads(reply)['token']})
            leave.getresponse().read()
        ana = e2e.Captain(game, 'Ana', '127.0.0.1', 0, acts=True)
        started = time.monotonic()
        while True:
            state = ana.state()
            if e2e.phase_of(state) == 'active':
                break
            if time.monotonic() - started > 400:
                raise e2e.Failure(f'no battle; phase {e2e.phase_of(state)}')
            ana.play(state, time.monotonic())
            time.sleep(0.3)
        rows = [line.split('\t') for line in (game.folder / 'state/active.roster').read_text().splitlines() if line and line[0] != '#']
        if sum(row[0] == 'bot' for row in rows) != 9:
            raise e2e.Failure('not nine bots')
        late_joiner(game, own or '127.0.0.5')
        if not game.crash():
            raise e2e.Failure('no battle server was running')
        check_log(game.folder)
        print('  against bots, open to the network: OK')
    finally:
        game.close()


def roster_rows(game):
    return [line.split('\t') for line in (game.folder / 'state/active.roster').read_text().splitlines() if line and line[0] != '#']


def aboard(battle, captain, offered):
    battle.start(captain, offered, seconds=40)
    deadline = time.monotonic() + 20
    while 'Own scene' not in battle.text(captain.name):
        if time.monotonic() > deadline:
            raise e2e.Failure(f'{captain.name} never got a ship in the battle:\n' + battle.text(captain.name)[-1500:])
        time.sleep(0.25)
    return battle.text(captain.name).split('Own scene ')[1].split()[0]


def late_joiner(game, address):
    """A friend who joins during the round takes a bot's ship, of either team, in the real battle."""
    before = roster_rows(game)
    cleo = e2e.Captain(game, 'Cleo', address, 1, acts=False)
    state = cleo.state()
    if state.get('ownSlot') is not None or state.get('inBattle'):
        raise e2e.Failure('a player who joined during the round has a ship before taking one')
    # The team buttons: closed while a round runs, as the server's own rule is.
    refused = cleo.call('seat', team=1)[0] != 200
    if not refused or any(team['canSeat'] for team in state['teams']):
        raise e2e.Failure('a team button is offered that the server refuses during a round')
    bots = [row for row in state['slots'] if row['bot'] and row['alive'] and row['team'] == 1]
    slot = bots[0]['slot']
    status, reply = cleo.call('take', slot=slot)
    offered = reply.get('battle') or {}
    if status != 200 or not reply.get('inBattle') or not offered.get('port'):
        raise e2e.Failure(f'the bot was not handed over: {status} {reply.get("error")} {offered}')
    if offered['host'] != ('127.0.0.1' if address.startswith('127.') else address):
        raise e2e.Failure(f'sent to {offered["host"]}, not the address they joined at')
    rows = roster_rows(game)
    if [row for i, row in enumerate(rows) if i != slot] != [row for i, row in enumerate(before) if i != slot] or rows[slot] == before[slot]:
        raise e2e.Failure('the roster changed elsewhere than in the bot taken')
    battle = e2e.Battle(game.folder)
    try:
        # Without the seat's join token the ship is not theirs.
        stranger = type('Stranger', (), dict(name='Stranger', ip=address))
        battle.start(stranger, {**offered, 'joinToken': None}, seconds=4)
        battle.probes['Stranger'].wait(20)
        if 'Own scene' in battle.text('Stranger'):
            raise e2e.Failure('a join without the token got the ship')
        aboard(battle, cleo, offered)
        row = next(r for r in cleo.state()['slots'] if r['slot'] == slot)
        if row['bot'] or row['name'] != 'Cleo' or not row['alive']:
            raise e2e.Failure(f'the list does not show Cleo aboard: {row}')
        status, reply = cleo.call('take', slot=bots[1]['slot'])
        if status == 200 and reply.get('ok') is not False:
            raise e2e.Failure('a second bot was handed over while the first ship sails')
        # The teams' players stay within one of each other: Ana 1, Cleo 1, Dora 2, and Eva not a third there.
        dora = e2e.Captain(game, 'Dora', '127.0.0.6', 1, acts=False)
        if dora.call('take', slot=bots[1]['slot'])[0] != 200:
            raise e2e.Failure('one more player on a team was refused')
        eva = e2e.Captain(game, 'Eva', '127.0.0.8', 0, acts=False)
        status, reply = eva.call('take', slot=bots[2]['slot'])
        if status == 200 and reply.get('ok') is not False:
            raise e2e.Failure('a third player on one team against one was let in')
    finally:
        battle.stop()
    print('  a late joiner takes a bot, in the battle: OK')


def with_password(folder, own):
    game = Game(folder, False, 28970, 'sesame ;x')
    try:
        info = game.wait(own)
        if not info.get('password'):
            raise e2e.Failure('the game lost its password')
        status, reply = join_from(own, 28970, 'wrong')
        if status == 200 or 'assword' not in reply:
            raise e2e.Failure(f'a wrong password was not refused: {status} {reply}')
        game.crash()
        check_log(game.folder)
        print('  with a password: OK')
    finally:
        game.close()


def main():
    own = own_address()
    try:
        with tempfile.TemporaryDirectory() as temp:
            against_bots(Path(temp), own)
        if own:
            with tempfile.TemporaryDirectory() as temp:
                with_password(Path(temp), own)
        else:
            print('  network joins: skipped (this machine has no private network address)')
    except e2e.Failure as failure:
        print(f'FAIL: {failure}', file=sys.stderr)
        return 1
    print('e2e local: OK')
    return 0


if __name__ == '__main__':
    sys.exit(main())
