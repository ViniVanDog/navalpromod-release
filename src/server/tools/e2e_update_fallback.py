#!/usr/bin/env python3
"""Where tools/update.sh downloads the server archive from, against local
stand-ins: a plain-HTTP master and an https file host (a GitHub release).

The signed release names the file host in "downloads" (sign_release.py
--download-base). update.sh takes the archive from there, follows its
redirect, and falls back to the master's /v1/download/<name> when the host
fails or sends bytes that do not match the signed sha256. Without
"downloads", or with an address that is not plain https, the master serves
it as before. Every case must leave the new files in --root.
Needs bash, curl, openssl, tar; no game data and no master repo.

Run from src/server:  python3 tools/e2e_update_fallback.py
"""
import hashlib
import http.server
import io
import os
import platform
import shutil
import ssl
import subprocess
import sys
import tarfile
import tempfile
import threading
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER.parent / 'tools'))
import sign_release  # noqa: E402

VERSION = '9.9.9'
SYSTEM = 'linux-arm64' if platform.machine() in ('aarch64', 'arm64') else 'linux-x64'
NAME = f'promod-server-{VERSION}-{SYSTEM}.tar.gz'

failures = []


def expect(ok, what):
    print(('  ok   ' if ok else '  FAIL ') + what)
    if not ok:
        failures.append(what)


def archive() -> bytes:
    data = io.BytesIO()
    with tarfile.open(fileobj=data, mode='w:gz') as tar:
        for path, body in (('aaa/first.txt', b'first\n'), ('hello.txt', b'new server\n'), ('zzz.txt', b'last\n')):
            info = tarfile.TarInfo(f'promod-server-{VERSION}-{SYSTEM}/{path}')
            info.size = len(body)
            tar.addfile(info, io.BytesIO(body))
    return data.getvalue()


class Site(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, files, tls=None):
        super().__init__(('127.0.0.1', 0), Handler)
        self.files = files      # path -> bytes
        self.mode = 'ok'        # the file host: ok, missing, wrong, redirect
        self.served = []
        if tls:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(*tls)
            self.socket = context.wrap_socket(self.socket, server_side=True)


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.0'

    def log_message(self, *args):
        pass

    def do_GET(self):
        site = self.server
        path = self.path
        if site.mode == 'redirect' and path.startswith('/rel/'):
            self.send_response(302)
            self.send_header('Location', f'https://127.0.0.1:{site.server_port}/assets/' + path.rsplit('/', 1)[-1])
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        body = site.files.get(path.replace('/assets/', '/rel/v9.9.9/'))
        if site.mode == 'missing' or body is None:
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        if site.mode == 'wrong':
            body = b'x' * len(body)
        site.served.append(path)
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def main():
    with tempfile.TemporaryDirectory() as temp:
        temp = Path(temp)
        tree = temp / 'server'
        (tree / 'tools').mkdir(parents=True)
        shutil.copy(SERVER / 'tools' / 'update.sh', tree / 'tools' / 'update.sh')
        key = temp / 'key.pem'
        subprocess.run([sys.executable, str(SERVER.parent / 'tools' / 'sign_release.py'), 'keygen', '--key', str(key),
                        '--public', str(tree / 'release-key.pub.pem')], check=True, capture_output=True)
        cert, cert_key = temp / 'cert.pem', temp / 'cert.key'
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1', '-subj', '/CN=127.0.0.1',
                        '-addext', 'subjectAltName=IP:127.0.0.1', '-keyout', str(cert_key), '-out', str(cert)],
                       check=True, capture_output=True)
        dist = temp / 'dist'
        dist.mkdir()
        packed = archive()
        (dist / NAME).write_bytes(packed)
        (dist / 'SHA256SUMS').write_text(f'{hashlib.sha256(packed).hexdigest()}  {NAME}\n')

        host = Site({}, tls=(str(cert), str(cert_key)))
        master = Site({})
        for site in (host, master):
            threading.Thread(target=site.serve_forever, daemon=True).start()
        base = f'https://127.0.0.1:{host.server_port}/rel/v{{version}}/'
        host.files[f'/rel/v{VERSION}/{NAME}'] = packed
        master.files[f'/v1/download/{NAME}'] = packed

        def release(text):
            master.files['/v1/download/release.json'] = text.encode()
            master.files['/v1/download/release.json.sig'] = sign_release.sign_text(text, key).encode()

        def run(label, mode, want):
            host.mode, host.served, master.served = mode, [], []
            root = temp / ('root-' + label.replace(' ', '-'))
            root.mkdir()
            done = subprocess.run(['bash', str(tree / 'tools' / 'update.sh'), '--master', f'http://127.0.0.1:{master.server_port}',
                                   '--version', VERSION, '--root', str(root)],
                                  capture_output=True, text=True, timeout=120, env=dict(os.environ, CURL_CA_BUNDLE=str(cert)))
            print(label)
            expect(done.returncode == 0, f'{label}: update.sh succeeds' + ('' if done.returncode == 0 else ': ' + done.stderr.strip()[-300:]))
            expect((root / 'hello.txt').is_file() and (root / 'hello.txt').read_text() == 'new server\n', f'{label}: the new files are in place')
            from_host = any(path.endswith(NAME) for path in host.served)
            from_master = any(path.endswith(NAME) for path in master.served)
            expect((from_host, from_master) == want,
                   f'{label}: archive from {"the file host" if want[0] else "the master"} '
                   f'(host {from_host}, master {from_master})')

        signed = sign_release.manifest(dist, VERSION, 3, '', '2026-01-01T00:00:00Z', sign_release.download_base(base, VERSION))
        expect(f'"{NAME}": "https://127.0.0.1:{host.server_port}/rel/v{VERSION}/{NAME}"' in signed,
               'the signed manifest gives the archive its file-host address')
        release(signed)
        run('file host', 'ok', (True, False))
        run('file host redirects', 'redirect', (True, False))
        run('file host missing', 'missing', (False, True))
        run('file host sends other bytes', 'wrong', (True, True))
        release(sign_release.manifest(dist, VERSION, 3, '', '2026-01-01T00:00:00Z'))
        run('no downloads', 'ok', (False, True))
        release(signed.replace(f'https://127.0.0.1:{host.server_port}/rel/', f'http://127.0.0.1:{host.server_port}/rel/'))
        run('signed address not https', 'ok', (False, True))
        # A target that is a link (a host's own), wherever it falls in the
        # archive: refused before any file moves, so nothing is half updated.
        release(signed)
        host.mode = 'ok'
        root = temp / 'root-link'
        root.mkdir()
        (temp / 'elsewhere.txt').write_text('the host\'s file\n')
        (root / 'hello.txt').symlink_to(temp / 'elsewhere.txt')
        done = subprocess.run(['bash', str(tree / 'tools' / 'update.sh'), '--master', f'http://127.0.0.1:{master.server_port}',
                               '--version', VERSION, '--root', str(root)],
                              capture_output=True, text=True, timeout=120, env=dict(os.environ, CURL_CA_BUNDLE=str(cert)))
        print('a target is a link')
        expect(done.returncode != 0 and 'nothing changed' in done.stderr, 'a target is a link: refused, nothing changed')
        expect(not (root / 'aaa' / 'first.txt').exists() and not (root / 'zzz.txt').exists(),
               'a target is a link: no other file was moved')
        expect((temp / 'elsewhere.txt').read_text() == 'the host\'s file\n', 'a target is a link: the file it points to is untouched')
        for site in (host, master):
            site.shutdown()
    if failures:
        print(f'update fallback test FAILED ({len(failures)} failed)')
        sys.exit(1)
    print('update fallback test passed')


if __name__ == '__main__':
    main()
