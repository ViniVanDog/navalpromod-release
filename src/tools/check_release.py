"""The release files in dist/, as a host gets them (tools/release.sh runs this
before it is done):

- every file matches SHA256SUMS;
- release.json, when there, is signed by the project's key
  (server/release-key.pub.pem), lists every file of SHA256SUMS with its
  sha256 and size, and names this version, protocol and game build;
- each server archive holds what a host needs (the server, the battle
  server for that system, gamedata.pak, the arena pack, the config example,
  LICENSE, README and NOTICE) and none of the raw game data;
- its programs are built for that system (x86-64 or Arm Linux, Windows);
- the Linux x64 server, and the Windows one under Wine when Wine is here,
  start from the unpacked folder as the hosting guide says, unpack the game
  data, report the shipped public ruleset unmodified with the hash the
  archive's official.json records and the game build gamedata.pak records,
  serve the arena pack by its hash, and take two captains through the
  draft into a battle that the archive's own battle server runs; stopping the
  server stops the battle server too.

    python3 src/tools/check_release.py [dist folder]   (default: dist/ at the top)

The test config has no master server: nothing is listed anywhere.
"""
import hashlib
import json
import os
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile
from pathlib import Path

SRC = Path(__file__).resolve().parents[1]
SERVER = SRC / 'server'
sys.path.insert(0, str(SERVER / 'tools'))
sys.path.insert(0, str(SERVER))

import ship_arenas  # noqa: E402
from e2e_round import Captain, Failure  # noqa: E402
from lobby_process import Lobby  # noqa: E402
from promod_server.datapack import read_header  # noqa: E402

NEEDED = ['LICENSE', 'README.md', 'docs/NOTICE', 'server/gamedata.pak', 'server/server.cfg.example',
          'server/arenas/maps.json', 'server/arenas/server/manifest.json',
          'server/arenas/client/promod-arenas.zip',
          'server/data/draft_rules.json', 'server/rulesets/official.json', 'server/rulesets/match/ruleset.json',
          'server/rulesets/public/ruleset.json', 'server/release-key.pub.pem', 'server/tools/update.sh']
SYSTEMS = {'linux-x64': ('', 'ELF 64-bit LSB', 'x86-64'), 'linux-arm64': ('', 'ELF 64-bit LSB', 'aarch64'),
           'win-x64': ('.exe', 'PE32+ executable', 'x86-64')}
failures = []


def check(what, ok, detail=''):
    print(f'{"ok  " if ok else "FAIL"}  {what}' + (f': {detail}' if detail and not ok else ''), flush=True)
    if not ok:
        failures.append(what)


def sha256(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as file:
        for block in iter(lambda: file.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def unpack(archive, into):
    if archive.name.endswith('.zip'):
        with zipfile.ZipFile(archive) as z:
            z.extractall(into)
            for info in z.infolist():  # zip keeps no Unix modes through extractall
                mode = info.external_attr >> 16
                if mode:
                    os.chmod(into / info.filename, mode & 0o777)
    else:
        with tarfile.open(archive) as t:
            t.extractall(into, filter='tar')
    (folder,) = list(into.iterdir())
    return folder


def contents(name, folder, system):
    exe, kind, arch = SYSTEMS[system]
    missing = [path for path in NEEDED + [f'server/promod-server{exe}', f'server/native/bin/promod-battle{exe}']
               if not (folder / path).is_file()]
    check(f'{name}: holds what a host needs', not missing, f'missing {missing}')
    raw = [str(path.relative_to(folder)) for pattern in ('server/gamedata', 'server/arenas.*', 'server/state', 'var')
           for path in folder.glob(pattern)]
    check(f'{name}: no raw game data or local state', not raw, f'found {raw}')
    for program in (f'server/promod-server{exe}', f'server/native/bin/promod-battle{exe}'):
        path = folder / program
        if not path.is_file():
            continue
        described = subprocess.run(['file', '-b', str(path)], capture_output=True, text=True).stdout
        check(f'{name}: {program} built for {system}', kind in described and arch in described, described.strip())
        if not exe:
            check(f'{name}: {program} is executable', os.access(path, os.X_OK))
    arenas = folder / 'server/arenas'
    try:
        shipped, wrong = ship_arenas.files(arenas), ''
    except ship_arenas.PackError as error:
        shipped, wrong = [], str(error)
    check(f'{name}: the arena pack is whole, for players and the server', not wrong, wrong)
    if shipped:
        extra = sorted(set(str(path.relative_to(arenas)) for path in arenas.rglob('*') if path.is_file()) - set(shipped))
        check(f'{name}: no other land beside the arena pack', not extra, f'found {extra[:5]}')


def config(server_dir, port):
    text = (server_dir / 'server.cfg.example').read_text(encoding='utf-8')
    # The shipped public ruleset (one captain a side), as a release host runs it.
    replace = {'port': str(port), 'bind': '127.0.0.1', 'ruleset': 'public',
               'maps': 'santos@coastal', 'urls': '', 'name': 'Release check'}
    lines = []
    for line in text.splitlines():
        key = line.split('=', 1)[0].strip()
        lines.append(f'{key} = {replace[key]}' if '=' in line and not line.lstrip().startswith(';') and key in replace else line)
    (server_dir / 'server.cfg').write_text('\n'.join(lines) + '\n', encoding='utf-8')


def battle_processes(server_dir, exe):
    """Process ids of the archive's own battle server: named on its command
    line, started from this folder (Wine writes the path its own way)."""
    found = []
    for proc in Path('/proc').iterdir():
        if not proc.name.isdigit():
            continue
        try:
            command = (proc / 'cmdline').read_bytes().replace(b'\0', b' ').decode(errors='replace')
            cwd = os.readlink(proc / 'cwd')
        except OSError:
            continue
        if f'promod-battle{exe}' not in command:
            continue
        if str(server_dir) in command or str(server_dir).replace('/', '\\') in command or cwd.startswith(str(server_dir)):
            found.append(int(proc.name))
    return found


def run(name, folder, system, port):
    exe = SYSTEMS[system][0]
    server_dir = folder / 'server'
    config(server_dir, port)
    command = ['wine', f'promod-server{exe}', '-c', 'server.cfg'] if exe else ['./promod-server', '-c', 'server.cfg']
    try:
        lobby = Lobby(name, command, port, folder, cwd=server_dir, wait=180)
    except SystemExit as error:
        check(f'{name}: the server starts', False, f'{error}\n' + (folder / 'log.txt').read_text(errors='replace')[-2000:])
        return
    try:
        status, info, _ = lobby.request('GET', '/promod/info', ip='127.0.0.1')
        check(f'{name}: the server starts and answers', status == 200 and info.get('name') == 'Release check',
              f'{status} {info}')
        check(f'{name}: game data unpacked from gamedata.pak', (server_dir / 'state' / 'gamedata').is_dir())
        official = json.loads((server_dir / 'rulesets/official.json').read_text(encoding='utf-8'))
        rules = info.get('ruleset') or {}
        check(f'{name}: runs the shipped public ruleset, unmodified',
              rules.get('id') == 'public' and rules.get('modified') is False
              and rules.get('hash') == official['public']['hash'], str(rules))
        build = read_header(server_dir / 'gamedata.pak')[0].get('gameBuild')
        check(f'{name}: reports the game build gamedata.pak was made from',
              len(build or '') == 64 and info.get('gameBuild') == build, f'{info.get("gameBuild")} != {build}')
        expected = sha256(server_dir / 'arenas/client/promod-arenas.zip')
        status, body, _ = lobby.request('GET', '/promod/content/' + expected, ip='127.0.0.1')
        check(f'{name}: serves the arena pack by its hash', status == 200 and hashlib.sha256(body).hexdigest() == expected)
        ana = Captain(lobby, 'Ana', '127.0.0.2', 0, acts=True)
        bea = Captain(lobby, 'Bea', '127.0.0.3', 1, acts=True)
        deadline, phases, details = time.monotonic() + 240, [], None
        while time.monotonic() < deadline:
            states = [ana.state(), bea.state()]
            if not phases or phases[-1] != states[0]['phase']:
                phases.append(states[0]['phase'])
            for captain, state in zip((ana, bea), states):
                captain.play(state, time.monotonic())
            details = [s.get('battle') if s.get('inBattle') else None for s in states]
            if all(d and d.get('port') for d in details):
                break
            time.sleep(0.25)
        check(f'{name}: two captains drafted into a battle ({" -> ".join(phases)})', all(d and d.get('port') for d in details or [None]),
              f'battle details {details}')
        said = (folder / 'log.txt').read_text(errors='replace')
        wrong = [line for line in said.splitlines() if 'cannot replace' in line or 'round failed' in line]
        check(f'{name}: the server writes its files', not wrong, str(wrong[:3]))
        running = battle_processes(server_dir, exe)
        check(f'{name}: the archive\'s battle server runs the battle', bool(running))
    except Failure as error:
        check(f'{name}: a round through the draft', False, str(error))
    finally:
        lobby.stop()
    deadline = time.monotonic() + 20
    while battle_processes(server_dir, exe) and time.monotonic() < deadline:
        time.sleep(0.5)
    left = battle_processes(server_dir, exe)
    check(f'{name}: stopping the server stops the battle server', not left, f'still running: {left}')
    for pid in left:
        os.kill(pid, signal.SIGKILL)
    if failures:
        print((folder / 'log.txt').read_text(errors='replace')[-3000:], file=sys.stderr)


def signed(dist, listed):
    manifest = dist / 'release.json'
    if not manifest.exists():
        print('skip  release.json: not signed (no release key here)')
        return
    sys.path.insert(0, str(SRC / 'tools'))
    import sign_release
    text = manifest.read_text(encoding='utf-8')
    check('release.json signed by the project key',
          sign_release.verify_text(text, (dist / 'release.json.sig').read_text(), sign_release.PUBLIC_PEM))
    document = json.loads(text)
    version, protocol, build = sign_release.release_facts(dist)
    check('release.json names this release', (document['version'], document['protocol'], document['gameBuild'])
          == (version, protocol, build), str((document['version'], document['protocol'], document['gameBuild'])))
    check('release.json lists every file', {name: (entry['sha256'], entry['size']) for name, entry in document['files'].items()}
          == {name: (digest, (dist / name).stat().st_size) for name, digest in listed.items()})


def main():
    dist = Path(sys.argv[1]) if len(sys.argv) > 1 else SRC.parent / 'dist'
    sums = dist / 'SHA256SUMS'
    if not sums.is_file():
        raise SystemExit(f'{sums} is missing: run src/tools/release.sh')
    listed = {}
    for line in sums.read_text().splitlines():
        digest, file_name = line.split(None, 1)
        listed[file_name.lstrip('*')] = digest
    for file_name, digest in sorted(listed.items()):
        path = dist / file_name
        check(f'{file_name} matches SHA256SUMS', path.is_file() and sha256(path) == digest)
    signed(dist, listed)
    archives = sorted(name for name in listed if name.startswith('promod-server-'))
    check('SHA256SUMS lists a server archive for every system',
          {system for system in SYSTEMS if any(system in name for name in archives)} == set(SYSTEMS), str(archives))
    wine = shutil.which('wine') is not None
    for port, archive in zip((29800, 29850, 29900), archives):
        system = next(system for system in SYSTEMS if archive.endswith(f'{system}.tar.gz') or archive.endswith(f'{system}.zip'))
        with tempfile.TemporaryDirectory() as temp:
            folder = unpack(dist / archive, Path(temp))
            contents(archive, folder, system)
            if system == 'linux-x64' or (system == 'win-x64' and wine):
                run(archive, folder, system, port)
            else:
                print(f'skip  {archive}: not run on this machine' + (' (no Wine)' if system == 'win-x64' else ''))
    print(f'release check: {len(failures)} failed' if failures else 'release check passed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
