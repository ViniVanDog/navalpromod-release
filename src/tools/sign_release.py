"""The signed release manifest: what clients and servers update from.

    python3 src/tools/sign_release.py keygen        a new release key (once)
    python3 src/tools/sign_release.py sign [dist]   dist/release.json and .sig
    python3 src/tools/sign_release.py verify [dist] the signature and every file

`release.json` lists the release's version, protocol, game build, date,
notes and every file in SHA256SUMS with its sha256 and size. It is signed
with RSA PKCS#1 v1.5 over SHA-256 (`openssl dgst -sha256 -sign`), base64 in
`release.json.sig`: the loader checks it with its own code (UpdateChecks.cs,
no crypto library in the game's Mono), servers with `openssl`
(server/tools/update.sh).

The private key lives outside every repository, by default
~/.config/navalpromod/release-key.pem (PROMOD_RELEASE_KEY or --key to name
another; tests use throwaway keys). Back it up: losing it means a client
release with a new key, and players on the old one must update by hand.
keygen writes the public key to src/server/release-key.pub.pem and
src/client/loader/ReleaseKey.cs (built into the loader).

Notes for players come from dist/release-notes.txt, one line each (optional).
The official servers come from dist/official.json (optional):
{"servers": ["host:port", ...], "rulesetHashes": ["<ruleset hash>", ...],
 "tls": {"host:port": {"port": <its tls_port>, "pins": ["sha256/...", ...]}}}.
The loader shows a server as official only when this signed list names its
address, as players see it in the browser. "tls" (optional) gives an
official server's TLS port and the key pins its lobby logs at start; clients
then use only TLS with those keys there.
The project's master over TLS comes from dist/master.json (optional):
{"url": "https://host[:port]", "pins": ["sha256/...", ...]}. Clients that
still list the plain default master move to it, keeping the plain one only
until the https one has answered once. List a spare key's pin too, so the
master's key can be replaced without a client update.
Where the files are also published, such as a GitHub release, comes from
--download-base or PROMOD_DOWNLOAD_BASE (optional): an https:// address
ending in "/", "{version}" filled in, for example
https://github.com/OWNER/REPO/releases/download/v{version}/. The signed
"downloads" then gives each file's address there (the base and its name);
clients and servers try it first and fall back to the master's
/v1/download/<name>, checking every file against its signed sha256 and size.
Without it there is no "downloads" and the master serves everything.
"""
import argparse
import base64
import datetime
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

SRC = Path(__file__).resolve().parents[1]
PUBLIC_PEM = SRC / 'server' / 'release-key.pub.pem'  # shipped in the server archive (tools/update.sh)
KEY_CS = SRC / 'client' / 'loader' / 'ReleaseKey.cs'
DEFAULT_KEY = Path.home() / '.config' / 'navalpromod' / 'release-key.pem'
FORMAT = 1


def openssl(*args, data=None):
    done = subprocess.run(['openssl', *args], input=data, capture_output=True)
    if done.returncode:
        raise SystemExit('openssl ' + ' '.join(args[:2]) + ': ' + done.stderr.decode(errors='replace').strip())
    return done.stdout


def key_path(given):
    return Path(given or os.environ.get('PROMOD_RELEASE_KEY') or DEFAULT_KEY).expanduser()


def public_numbers(public_pem: Path) -> tuple[str, int]:
    """Modulus (hex) and exponent of a public key."""
    text = openssl('rsa', '-pubin', '-in', str(public_pem), '-noout', '-text').decode()
    exponent = int(re.search(r'Exponent: (\d+)', text).group(1))
    modulus = openssl('rsa', '-pubin', '-in', str(public_pem), '-noout', '-modulus').decode().strip().split('=', 1)[1]
    return modulus.lower(), exponent


def key_cs(public_pem: Path) -> str:
    modulus, exponent = public_numbers(public_pem)
    encoded = base64.b64encode(bytes.fromhex(modulus)).decode()
    lines = '\n'.join(f'            + "{encoded[i:i + 96]}"' for i in range(0, len(encoded), 96))
    return f'''namespace Promod.Client
{{
    // The project's release key (public part), written by
    // src/tools/sign_release.py keygen. Update manifests must be signed with
    // the matching private key (UpdateChecks.Verify).
    internal static class ReleaseKey
    {{
        public const string Modulus = ""
{lines};
        public const int Exponent = {exponent};
    }}
}}
'''


def keygen(args):
    key = key_path(args.key)
    if key.exists():
        raise SystemExit(f'{key} exists; move it away first (a new key needs a new client release)')
    key.parent.mkdir(parents=True, exist_ok=True)
    os.chmod(key.parent, 0o700)
    openssl('genpkey', '-algorithm', 'RSA', '-pkeyopt', 'rsa_keygen_bits:3072', '-out', str(key))
    os.chmod(key, 0o600)
    public = Path(args.public or PUBLIC_PEM)
    public.write_bytes(openssl('pkey', '-in', str(key), '-pubout'))
    if not args.public:
        KEY_CS.write_text(key_cs(public), encoding='utf-8')
    print(f'private key {key} (back it up; never commit it)\npublic key  {public}' + ('' if args.public else f'\n            {KEY_CS}'))


def release_facts(dist: Path):
    """Version and protocol from the C++ lobby; the game build from the
    release's game data pack (dist/gamedata.pak), as servers report it."""
    version = re.search(r'kVersion = "(.*)";', (SRC / 'server/lobby/web.h').read_text()).group(1)
    protocol = int(re.search(r'kProtocol = (\d+);', (SRC / 'server/lobby/auth.h').read_text()).group(1))
    build = ''
    if (dist / 'gamedata.pak').exists():
        sys.path.insert(0, str(SRC / 'server'))
        from promod_server.datapack import read_header
        build = read_header(dist / 'gamedata.pak')[0].get('gameBuild') or ''
    return version, protocol, build


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as file:
        for block in iter(lambda: file.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


DOWNLOAD_BASE = re.compile(r"https://[A-Za-z0-9.-]+(:[0-9]{1,5})?/[A-Za-z0-9._~/%+-]*/")


def download_base(given, version):
    """The checked base address for "downloads", or None when none is set."""
    base = given if given is not None else os.environ.get('PROMOD_DOWNLOAD_BASE', '')
    if not base:
        return None
    base = base.replace('{version}', version)
    if not DOWNLOAD_BASE.fullmatch(base) or '//' in base[len('https://'):] or '/../' in base or '/./' in base:
        raise SystemExit(f'download base {base!r}: needs https://host[:port]/path/ (letters, digits and ._~%+- only, ending in /)')
    return base


def manifest(dist: Path, version, protocol, game_build, published=None, base=None) -> str:
    names = [line.split(None, 1)[1].lstrip('*') for line in (dist / 'SHA256SUMS').read_text().splitlines() if line]
    notes_file = dist / 'release-notes.txt'
    notes = [line.strip() for line in notes_file.read_text(encoding='utf-8').splitlines() if line.strip()] \
        if notes_file.exists() else []
    document = dict(format=FORMAT, version=version, protocol=protocol, gameBuild=game_build,
                    published=published or datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
                    notes=notes, files={name: dict(sha256=sha256(dist / name), size=(dist / name).stat().st_size)
                                        for name in sorted(names)})
    if base:
        document['downloads'] = {name: base + name for name in sorted(names)}
    official_file = dist / 'official.json'
    if official_file.exists():
        official = json.loads(official_file.read_text(encoding='utf-8'))
        servers, hashes = official.get('servers', []), official.get('rulesetHashes', [])
        if not (isinstance(servers, list) and isinstance(hashes, list)
                and all(isinstance(item, str) and item for item in servers + hashes)):
            raise SystemExit(f'{official_file}: servers and rulesetHashes must be lists of text')
        document['official'] = dict(servers=servers, rulesetHashes=hashes)
        tls = official.get('tls', {})
        if not isinstance(tls, dict) or not all(
                isinstance(server, str) and server and isinstance(entry, dict)
                and isinstance(entry.get('port'), int) and not isinstance(entry.get('port'), bool)
                and 1 <= entry['port'] <= 65535 and valid_pins(entry.get('pins'))
                for server, entry in tls.items()):
            raise SystemExit(f'{official_file}: tls must map "host:port" to {{"port": 1-65535, "pins": ["sha256/...", ...]}}')
        if tls:
            document['official']['tls'] = {server: dict(port=entry['port'], pins=entry['pins']) for server, entry in tls.items()}
    master_file = dist / 'master.json'
    if master_file.exists():
        master = json.loads(master_file.read_text(encoding='utf-8'))
        url = master.get('url') if isinstance(master, dict) else None
        if not (isinstance(url, str) and re.fullmatch(r'https://[A-Za-z0-9.-]+(:[0-9]{1,5})?', url) and valid_pins(master.get('pins'))):
            raise SystemExit(f'{master_file}: needs {{"url": "https://host[:port]", "pins": ["sha256/...", ...]}}')
        document['master'] = dict(url=url, pins=master['pins'])
    return json.dumps(document, indent=1, ensure_ascii=False) + '\n'


def valid_pins(pins) -> bool:
    """1-4 key pins, each "sha256/" and the base64 of 32 bytes (tls.h in the lobby)."""
    if not (isinstance(pins, list) and 1 <= len(pins) <= 4):
        return False
    for pin in pins:
        if not (isinstance(pin, str) and pin.startswith('sha256/') and len(pin) == 51):
            return False
        try:
            if len(base64.b64decode(pin[7:], validate=True)) != 32:
                return False
        except ValueError:
            return False
    return True


def sign_text(text: str, key: Path) -> str:
    if not key.exists():
        raise SystemExit(f'no release key at {key} (sign_release.py keygen, or PROMOD_RELEASE_KEY)')
    return base64.b64encode(openssl('dgst', '-sha256', '-sign', str(key), data=text.encode('utf-8'))).decode() + '\n'


def verify_text(text: str, signature: str, public: Path) -> bool:
    with tempfile.TemporaryDirectory() as temp:
        sig = Path(temp) / 'sig'
        sig.write_bytes(base64.b64decode(signature))
        done = subprocess.run(['openssl', 'dgst', '-sha256', '-verify', str(public), '-signature', str(sig)],
                              input=text.encode('utf-8'), capture_output=True)
    return done.returncode == 0


def sign(args):
    dist = Path(args.dist)
    version, protocol, build = release_facts(dist)
    version = args.version or version
    text = manifest(dist, version, protocol, build, args.published, download_base(args.download_base, version))
    (dist / 'release.json').write_text(text, encoding='utf-8')
    (dist / 'release.json.sig').write_text(sign_text(text, key_path(args.key)), encoding='utf-8')
    print(dist / 'release.json')


def verify(args):
    dist = Path(args.dist)
    text = (dist / 'release.json').read_text(encoding='utf-8')
    if not verify_text(text, (dist / 'release.json.sig').read_text(), Path(args.public or PUBLIC_PEM)):
        raise SystemExit('release.json: the signature does not match the release key')
    bad = [name for name, entry in json.loads(text)['files'].items()
           if not (dist / name).is_file() or sha256(dist / name) != entry['sha256']]
    if bad:
        raise SystemExit('files that do not match release.json: ' + ', '.join(bad))
    print('release.json: signed by the release key; every file matches')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    commands = parser.add_subparsers(dest='command', required=True)
    k = commands.add_parser('keygen')
    k.add_argument('--key')
    k.add_argument('--public', help='write the public key here only (tests); default: the repository files')
    s = commands.add_parser('sign')
    s.add_argument('dist', nargs='?', default=str(SRC.parent / 'dist'))
    s.add_argument('--key')
    s.add_argument('--version', help='default: the lobby version')
    s.add_argument('--published', help='ISO time (tests); default: now')
    s.add_argument('--download-base', help='where the files are also published, e.g. '
                   'https://github.com/OWNER/REPO/releases/download/v{version}/ (default: PROMOD_DOWNLOAD_BASE; none)')
    v = commands.add_parser('verify')
    v.add_argument('dist', nargs='?', default=str(SRC.parent / 'dist'))
    v.add_argument('--public')
    args = parser.parse_args(argv)
    {'keygen': keygen, 'sign': sign, 'verify': verify}[args.command](args)


if __name__ == '__main__':
    sys.exit(main())
