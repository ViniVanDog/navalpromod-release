"""The C++ lobby talking to a master that answers badly, as a real process.

A local stand-in master answers the lobby's register request:
1. with a body far larger than any master answer (with and without a
   Content-Length): the lobby reads only a small part of it;
2. one byte every second for a minute: the lobby gives up on that request
   within its 10 s time for a master exchange;
3. the same, with the lobby told to stop (SIGTERM) meanwhile: it exits
   within that time too.

    python3 tools/e2e_master_client.py [path/to/promod-server]

Run from server/, with gamedata/, arenas/ and native/bin/promod-battle built.
About 1 minute.
"""
import http.server
import os
import signal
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
PORT = 28730
OFFERED = 32 * 1024 * 1024    # bytes of the large answers
READ_AT_MOST = 8 * 1024 * 1024  # what the lobby may take of them (socket buffers included)
DRIP_SECONDS = 60
EXCHANGE_SECONDS = 10         # the lobby's time for one master exchange (web.cpp)
CHUNK = 64 * 1024

failures = []


def check(what, ok, detail=''):
    print(f'{"ok  " if ok else "FAIL"}  {what}' + (f': {detail}' if detail and not ok else ''), flush=True)
    if not ok:
        failures.append(what)


class Master(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(('127.0.0.1', 0), Handler)
        self.mode = 'refuse'
        self.lock = threading.Lock()
        self.requests = []   # [mode, started, ended or None, bytes sent]
        self.arrived = threading.Condition(self.lock)


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.0'

    def log_message(self, *args):
        pass

    def do_POST(self):
        length = int(self.headers.get('Content-Length') or 0)
        self.rfile.read(length)
        server = self.server
        with server.lock:
            mode = server.mode
            record = [mode, time.monotonic(), None, 0]
            server.requests.append(record)
            server.arrived.notify_all()
        try:
            if mode == 'refuse':
                body = b'{"ok": false, "error": "not now"}'
                self.send_response(200)
                self.send_header('Content-Type', 'application/json')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            elif mode in ('large', 'large-unsized'):
                self.send_response(200)
                self.send_header('Content-Type', 'application/json')
                if mode == 'large':
                    self.send_header('Content-Length', str(OFFERED))
                self.end_headers()
                chunk = b' ' * CHUNK
                while record[3] < OFFERED:
                    self.wfile.write(chunk)
                    record[3] += CHUNK
            elif mode == 'drip':
                self.send_response(200)
                self.send_header('Content-Type', 'application/json')
                self.send_header('Content-Length', str(DRIP_SECONDS + 10))
                self.end_headers()
                self.wfile.flush()
                until = time.monotonic() + DRIP_SECONDS
                while time.monotonic() < until:
                    self.wfile.write(b' ')
                    self.wfile.flush()
                    record[3] += 1
                    time.sleep(1)
                    # A closed peer shows as readable with nothing to read.
                    self.connection.setblocking(False)
                    try:
                        if self.connection.recv(1, socket.MSG_PEEK) == b'':
                            break
                    except BlockingIOError:
                        pass
                    finally:
                        self.connection.setblocking(True)
        except OSError:
            pass
        finally:
            record[2] = time.monotonic()


def next_request(master, mode, wait=30):
    """Switch the master to mode; the first request answered in it."""
    with master.lock:
        master.mode = mode
        seen = len(master.requests)
        deadline = time.monotonic() + wait
        while True:
            fresh = [r for r in master.requests[seen:] if r[0] == mode]
            if fresh:
                return fresh[0]
            left = deadline - time.monotonic()
            if left <= 0:
                return None
            master.arrived.wait(left)


def wait_ended(record, seconds):
    deadline = time.monotonic() + seconds
    while record[2] is None and time.monotonic() < deadline:
        time.sleep(0.1)
    return record[2]


def config(folder: Path, master_port: int) -> Path:
    (folder / 'state').mkdir(parents=True)
    path = folder / 'server.cfg'
    path.write_text(f"""[server]
name = Master client E2E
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
urls = http://127.0.0.1:{master_port}
""", encoding='utf-8')
    return path


def main():
    master = Master()
    threading.Thread(target=master.serve_forever, daemon=True).start()
    os.environ['PROMOD_HEARTBEAT_SECONDS'] = '1'
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp) / 'lobby'
        lobby = Lobby('lobby', [str(BINARY), '-c', str(config(folder, master.server_port))], PORT, folder)
        try:
            check('the lobby asks the master to list it', next_request(master, 'refuse') is not None)

            for mode, label in (('large', 'a large answer with its size given'),
                                ('large-unsized', 'a large answer with no size given')):
                record = next_request(master, mode)
                ended = record and wait_ended(record, 60)
                check(f'{label}: the lobby asks', record is not None)
                if record:
                    check(f'{label}: the lobby reads at most {READ_AT_MOST // 1024} KiB',
                          ended is not None and record[3] <= READ_AT_MOST,
                          f'{record[3] // 1024} KiB of {OFFERED // 1024} KiB sent')

            record = next_request(master, 'drip')
            check('an answer one byte a second: the lobby asks', record is not None)
            if record:
                ended = wait_ended(record, EXCHANGE_SECONDS + 10)
                took = (ended or time.monotonic()) - record[1]
                check(f'an answer one byte a second: the lobby gives up within {EXCHANGE_SECONDS + 5} s',
                      ended is not None and took <= EXCHANGE_SECONDS + 5, f'still open after {took:.0f} s')
                wait_ended(record, DRIP_SECONDS + 5)

            record = next_request(master, 'drip')
            check('stop during such an answer: the lobby asks', record is not None)
            if record:
                time.sleep(2)
                lobby.process.send_signal(signal.SIGTERM)
                try:
                    lobby.process.wait(EXCHANGE_SECONDS + 5)
                    check(f'stop during such an answer: the lobby exits within {EXCHANGE_SECONDS + 5} s', True)
                except Exception:
                    check(f'stop during such an answer: the lobby exits within {EXCHANGE_SECONDS + 5} s', False,
                          'still running')
        finally:
            if lobby.process.poll() is None:
                lobby.process.kill()
                lobby.process.wait()
            lobby.log.close()
            master.mode = 'refuse'
            master.shutdown()
    if failures:
        print(f'lobby master client test FAILED ({len(failures)} failed)')
        sys.exit(1)
    print('lobby master client test passed')


if __name__ == '__main__':
    main()
