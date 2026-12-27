#!/usr/bin/env python3
"""Download size limits in tools/update.sh, against a local stand-in master.

Each case serves update.sh a file far larger than its limit (with and without
a Content-Length) and checks that update.sh stops early: it exits non-zero,
reports the file as too large, reads only a small part of what was offered
and leaves --root as it was. Needs bash, curl, openssl, tar; no game data and
no master repo.

Run from src/server:  python3 tools/e2e_download_limits.py [path/to/update.sh]
"""
import http.server
import os
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
OFFERED = 64 * 1024 * 1024      # bytes each oversized file offers
READ_AT_MOST = 4 * 1024 * 1024  # what update.sh may take of it before it stops
CHUNK = 64 * 1024
SMALL_MANIFEST = b'{"version": "9.9.9"}\n'

failures = []


def expect(ok, what):
    print(('  ok   ' if ok else '  FAIL ') + what)
    if not ok:
        failures.append(what)


class Master(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(('127.0.0.1', 0), Handler)
        self.case = None
        self.sent = {}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.0'

    def log_message(self, *args):
        pass

    def do_GET(self):
        name = self.path.rsplit('/', 1)[-1]
        big, with_length = self.server.case
        if name != big:
            body = SMALL_MANIFEST if name == 'release.json' else b''
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_response(200)
        if with_length:
            self.send_header('Content-Length', str(OFFERED))
        self.end_headers()
        chunk = b'x' * CHUNK
        sent = 0
        try:
            while sent < OFFERED:
                self.wfile.write(chunk)
                sent += CHUNK
                self.server.sent[name] = sent
                time.sleep(0.002)  # no faster than it is read: what waits in the sockets' buffers counts as taken
        except OSError:
            pass


def run_case(script, master, big, with_length):
    master.case = (big, with_length)
    master.sent = {}
    label = f'{big}, {"with" if with_length else "without"} a length'
    print(label)
    with tempfile.TemporaryDirectory() as root:
        marker = Path(root) / 'keep.txt'
        marker.write_text('as it was\n')
        started = time.monotonic()
        try:
            done = subprocess.run(
                ['bash', str(script), '--master', f'http://127.0.0.1:{master.server_port}',
                 '--version', '9.9.9', '--root', root],
                capture_output=True, text=True, timeout=120)
            code, err = done.returncode, done.stderr
        except subprocess.TimeoutExpired:
            code, err = None, 'timed out'
        took = time.monotonic() - started
        sent = master.sent.get(big, 0)
        expect(code not in (0, None), f'{label}: update.sh exits with an error')
        # curl refuses a too-large Content-Length itself; update.sh words the rest.
        expect('more than' in err or 'Maximum file size exceeded' in err,
               f'{label}: refused as too large')
        expect(sent <= READ_AT_MOST, f'{label}: read {sent // 1024} KiB of {OFFERED // 1024} KiB offered')
        expect(took < 60, f'{label}: finished in {took:.1f} s')
        expect(sorted(p.name for p in Path(root).iterdir()) == ['keep.txt']
               and marker.read_text() == 'as it was\n', f'{label}: --root is unchanged')


def main():
    script = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else SERVER / 'tools' / 'update.sh'
    master = Master()
    threading.Thread(target=master.serve_forever, daemon=True).start()
    try:
        for big in ('release.json', 'release.json.sig'):
            for with_length in (True, False):
                run_case(script, master, big, with_length)
    finally:
        master.shutdown()
    if failures:
        print(f'download limit test FAILED ({len(failures)} failed)')
        sys.exit(1)
    print('download limit test passed')


if __name__ == '__main__':
    main()
