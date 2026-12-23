"""The C++ lobby's public port with many slow connections, as a real process.

1. Many addresses keep opening connections that hold an unfinished request,
   so that the lobby's 128 waiting slots keep turning over. A player whose
   request arrives a moment after connecting (a slow link, a lost packet)
   must still be answered: 10 times sending at once, 10 times 150 ms after
   connecting and 6 times 400 ms after. Run twice: connections that hold a
   half request from the start, and connections that first finish a cheap
   request and then hold the next one.
2. An address whose connections keep running out of time with a request
   unfinished is let in again only later; 127.0.0.1 (a lobby behind a local
   tunnel sees every player there) is always let in.

    python3 tools/e2e_connections.py [path/to/promod-server]

Run from server/, with gamedata/, arenas/ and native/bin/promod-battle built. Linux only
(127.x.y.z as source addresses). About 1 minute.
"""
import socket
import sys
import tempfile
import threading
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

from lobby_process import Lobby  # noqa: E402

BINARY = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else SERVER / 'lobby/bin/promod-server'

PORT = 28720
ADDRESSES = 200
PER_ADDRESS = 16
WARM_UP = 6          # seconds of slow connections before the player asks
DELAYS = ((0.0, 10), (0.15, 10), (0.4, 6))
REQUEST_SECONDS = 10  # the lobby's time for a whole request (web.cpp kRequestSeconds)

failures = []


def check(what, ok, detail=''):
    print(f'{"ok  " if ok else "FAIL"}  {what}' + (f': {detail}' if detail and not ok else ''), flush=True)
    if not ok:
        failures.append(what)


def config(folder: Path) -> Path:
    (folder / 'state').mkdir(parents=True)
    path = folder / 'server.cfg'
    path.write_text(f"""[server]
name = Connections E2E
port = {PORT}
bind = 127.0.0.1
ruleset = public
max_players = 4
allow_preview = on
maps = santos@coastal
[paths]
gamedata = {SERVER / 'gamedata'}
arenas = {SERVER / 'arenas'}
state = {folder / 'state'}
listener = {SERVER / 'native/bin/promod-battle'}
[master]
urls =
""", encoding='utf-8')
    return path


def start(temp: Path, label: str) -> Lobby:
    folder = temp / label
    return Lobby(label, [str(BINARY), '-c', str(config(folder))], PORT, folder)


def hold(first: bytes, subnet: int, until: float, opened: list):
    def worker(source):
        held = []
        while time.monotonic() < until:
            while len(held) < PER_ADDRESS and time.monotonic() < until:
                try:
                    s = socket.create_connection(('127.0.0.1', PORT), timeout=2, source_address=(source, 0))
                    if first:
                        s.sendall(first)
                        s.recv(4096)
                    s.sendall(b'GET /promod/info HTTP/1.1\r\nHost: x\r\n')
                    held.append(s)
                    opened[0] += 1
                except OSError:
                    break
            alive = []
            for s in held:
                try:
                    s.sendall(b'X-Slow: 1\r\n')
                    alive.append(s)
                except OSError:
                    s.close()
            held = alive
            time.sleep(0.2)
        for s in held:
            s.close()

    workers = [threading.Thread(target=worker, args=(f'127.{subnet}.{n // 250}.{n % 250 + 1}',), daemon=True)
               for n in range(ADDRESSES)]
    for w in workers:
        w.start()
    return workers


def ask(source, delay=0.0, timeout=10):
    """True when the lobby answered (any HTTP status)."""
    try:
        s = socket.create_connection(('127.0.0.1', PORT), timeout=timeout, source_address=(source, 0))
        if delay:
            time.sleep(delay)  # the request reaches the lobby this long after the connection
        s.sendall(b'GET /promod/info HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n')
        answer = b''
        while block := s.recv(65536):
            answer += block
        s.close()
        return answer.startswith(b'HTTP/1.1 ')
    except OSError:
        return False


def players(subnet):
    n = 0
    while True:
        n += 1
        yield f'127.{subnet}.{n // 250}.{n % 250 + 1}'


def busy_port(temp: Path, what: str, first: bytes, subnet: int, player_subnet: int):
    lobby = start(temp, f'busy-{subnet}')
    try:
        opened = [0]
        workers = hold(first, subnet, time.monotonic() + WARM_UP + 14, opened)
        time.sleep(WARM_UP)
        player = players(player_subnet)
        for delay, times in DELAYS:
            answered = sum(ask(next(player), delay) for _ in range(times))
            check(f'{what}: a player sending {int(delay * 1000)} ms after connecting is answered',
                  answered == times, f'{answered} of {times}')
        for w in workers:
            w.join()
        print(f'      ({opened[0]} slow connections opened)', flush=True)
        check(f'{what}: the lobby answers once they stop', ask(next(player)))
    finally:
        lobby.stop()


def unfinished(source, count):
    """count connections from source, each holding half a request."""
    held = []
    for _ in range(count):
        s = socket.create_connection(('127.0.0.1', PORT), timeout=5, source_address=(source, 0))
        s.sendall(b'GET /promod/info HTTP/1.1\r\nHost: x\r\n')
        held.append(s)
    return held


def run_out(temp: Path):
    lobby = start(temp, 'run-out')
    try:
        other, local = '127.0.3.1', '127.0.0.1'
        check('before: another address is answered', ask(other))
        check('before: 127.0.0.1 is answered', ask(local))
        held = unfinished(other, 3) + unfinished(local, 3)
        time.sleep(REQUEST_SECONDS + 3)  # each runs out of time unfinished
        for s in held:
            s.close()
        check('an address whose requests kept running out of time is let in only later', not ask(other, timeout=5))
        check('127.0.0.1 is still answered after the same', ask(local))
        check('a third address is still answered', ask('127.0.3.2'))
    finally:
        lobby.stop()


def main():
    with tempfile.TemporaryDirectory() as name:
        temp = Path(name)
        busy_port(temp, 'half requests from 200 addresses', b'', 2, 9)
        busy_port(temp, 'one request, then half, from 200 addresses',
                  b'GET /nothing HTTP/1.1\r\nHost: x\r\n\r\n', 3, 10)
        run_out(temp)
    print(f'lobby connection test: {len(failures)} failed' if failures else 'lobby connection test passed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
