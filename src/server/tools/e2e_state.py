"""A host's saved state from each released version still loads, and the
host's admin commands work as typed.

Each release freezes the state a real server wrote (`--make`) into
tests/state/<version>/:
- ledger.sql: promod.sqlite3 as SQL text (careers, settled rounds, rotation);
- bans.json, as the server wrote it, plus one ban that has run out;
- expect.json: what players should see on that state: Ana's and Bea's
  careers, the first map after a restart, who is banned; and the protocol
  this version speaks (tools/version_check.py).

The check (default) starts the lobby on a copy of every frozen state:
- Ana and Bea join with their keys and find their careers as saved;
- the server picks up the rotation where it was saved;
- Cora, banned by name, is refused by her key and by her address; the
  banned address is refused; the ban that ran out lets its address in;
- the admin command as hosts type it (`promod-server admin -c server.cfg
  ...`): `bans` lists the saved bans, `unban` lets Cora back in, `ban` an
  address refuses it, `kick` ends a session, and the bans hold after a restart;
- a round played on the old state counts on top of the saved careers.

    python3 tools/e2e_state.py                  every frozen state
    python3 tools/e2e_state.py --make 0.1.0     freeze this version's state

Run from server/, with gamedata/, arenas/ and the native binaries built.
"""
import argparse
import json
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

from e2e_recovery import Host, battle_pids, play_out  # noqa: E402
from e2e_round import PROTOCOL, Captain, Failure, config  # noqa: E402

FIXTURES = SERVER / 'tests' / 'state'
MAPS = 'santos@frigates, santos@coastal'
CORA_IP, BANNED_IP, EXPIRED_IP = '127.0.0.4', '127.0.0.66', '127.0.0.67'
failures = []


def check(what, ok, detail=''):
    print(f'{"ok  " if ok else "FAIL"}  {what}' + (f': {detail}' if detail and not ok else ''), flush=True)
    if not ok:
        failures.append(what)


def join(lobby, name, ip, key=None):
    status, reply, _ = lobby.request('POST', '/promod/join',
                                     dict(protocol=PROTOCOL, name=name, flag=0, key=key or f'e2e-{name}-key-0000'), ip=ip)
    return status, reply


def career(lobby, name, ip):
    status, reply = join(lobby, name, ip)
    if status != 200 or not reply.get('ok'):
        raise Failure(f'{name} could not join: {status} {reply}')
    status, state, _ = lobby.request('POST', '/promod/call', dict(action='state'), ip=ip, token=reply['token'])
    return state.get('career') or {}, state.get('mapId')


def admin(host, cfg, *args):
    """The admin command as a host types it; its JSON reply."""
    command = (host.command[:3] + ['admin', '-c', str(cfg)] if host.command[0] == sys.executable
               else [host.command[0], 'admin', '-c', str(cfg)])
    done = subprocess.run(command + list(args), cwd=SERVER, capture_output=True, text=True, timeout=30)
    try:
        return json.loads(done.stdout)
    except ValueError:
        raise Failure(f'admin {" ".join(args)}: not JSON: {done.stdout[-500:]} {done.stderr[-500:]}') from None


def lobby_command(cfg):
    return [str(SERVER / 'lobby/bin/promod-server'), '-c', str(cfg)]


def make(version, port):
    target = FIXTURES / version
    if target.exists():
        raise SystemExit(f'{target} exists: a released state is never remade')
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        cfg = config(folder, port, (SERVER / 'native/bin/promod-battle').resolve(), maps=MAPS)
        host = Host('c++', lobby_command(cfg), port, folder)
        try:
            captains = host.captains()
            # Two rounds, so the map a restart moves on to is not the first
            # of the list (what a server that forgot its rotation would pick).
            play_out(host, captains, folder, 1)
            play_out(host, captains, folder, 2)
            if join(host.lobby, 'Cora', CORA_IP)[0] != 200:
                raise Failure('Cora could not join')
            banned = admin(host, cfg, 'ban', 'Cora', 'griefing')
            if not banned.get('ok'):
                raise Failure(f'ban Cora: {banned}')
            if not admin(host, cfg, 'ban', BANNED_IP, 'scanner', '--hours', '100000').get('ok'):
                raise Failure('ban an address')
            expect = dict(version=version, protocol=PROTOCOL, maps=MAPS, careers={}, banned=banned['banned'])
            for captain in captains:
                expect['careers'][captain.name] = career(host.lobby, captain.name, captain.ip)[0]
        finally:
            host.lobby.stop()
        state = folder / 'state'
        bans = json.loads((state / 'bans.json').read_text(encoding='utf-8'))
        bans['bans'].append(dict(ip=EXPIRED_IP, reason='ran out', until=1_000_000_000, at=999_000_000))
        (state / 'bans.json').write_text(json.dumps(bans, indent=2), encoding='utf-8')
        db = sqlite3.connect(state / 'promod.sqlite3')
        db.execute('PRAGMA wal_checkpoint(TRUNCATE)')
        dump = '\n'.join(db.iterdump()) + '\n'
        db.close()
        # The first map after a restart, as this version picks it (it comes
        # after the dump). A restart resumes the saved set and map.
        host.start()
        try:
            expect['mapAfterRestart'] = career(host.lobby, 'Ana', '127.0.0.2')[1]
        finally:
            host.lobby.stop()
        target.mkdir(parents=True)
        (target / 'ledger.sql').write_text(dump, encoding='utf-8')
        (target / 'bans.json').write_text(json.dumps(bans, indent=2) + '\n', encoding='utf-8')
        (target / 'expect.json').write_text(json.dumps(expect, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    print(f'froze {target}')


def subset(saved, now):
    """Fields saved by the old version, as the new one shows them (new
    fields may be added)."""
    if isinstance(saved, dict):
        return {key: subset(value, (now or {}).get(key)) for key, value in saved.items()}
    return now


def check_state(fixture, port):
    label = fixture.name
    expect = json.loads((fixture / 'expect.json').read_text(encoding='utf-8'))
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        cfg = config(folder, port, (SERVER / 'native/bin/promod-battle').resolve(), maps=expect['maps'])
        state = folder / 'state'
        db = sqlite3.connect(state / 'promod.sqlite3')
        db.executescript((fixture / 'ledger.sql').read_text(encoding='utf-8'))
        db.close()
        shutil.copy(fixture / 'bans.json', state / 'bans.json')
        host = Host(label, lobby_command(cfg), port, folder)
        try:
            lobby = host.lobby
            first_map = None
            for name, ip in (('Ana', '127.0.0.2'), ('Bea', '127.0.0.3')):
                shown, map_id = career(lobby, name, ip)
                first_map = first_map or map_id
                wanted = expect['careers'][name]
                check(f'{label}: {name}\'s career as saved', subset(wanted, shown) == wanted,
                      f'saved {wanted}, shown {subset(wanted, shown)}')
            check(f'{label}: the rotation goes on where it was saved', first_map == expect['mapAfterRestart'],
                  f'{first_map} (saved: {expect["mapAfterRestart"]})')
            status, reply = join(lobby, 'Cora', '127.0.0.40')
            check(f'{label}: banned Cora refused by her key', status != 200 and reply.get('code') == 'banned', f'{status} {reply}')
            status, reply = join(lobby, 'Dan', CORA_IP)
            check(f'{label}: banned Cora refused by her address', status != 200 and reply.get('code') == 'banned', f'{status} {reply}')
            status, reply = join(lobby, 'Eve', BANNED_IP)
            check(f'{label}: a banned address refused', status != 200 and reply.get('code') == 'banned', f'{status} {reply}')
            status, reply = join(lobby, 'Fay', EXPIRED_IP)
            check(f'{label}: a ban that ran out lets its address in', status == 200, f'{status} {reply}')

            listed = admin(host, cfg, 'bans')
            values = {value for entry in listed.get('bans', []) for kind, value in entry.items()
                      if kind in ('ip', 'key', 'steamId')}
            saved = {value for entry in expect['banned'] for value in entry.values()} | {BANNED_IP}
            check(f'{label}: admin bans lists the saved bans', saved <= values, f'{sorted(values)}')
            cora_key = next(entry['key'] for entry in expect['banned'] if 'key' in entry)
            removed = admin(host, cfg, 'unban', cora_key)
            removed_ip = admin(host, cfg, 'unban', CORA_IP)
            check(f'{label}: admin unban', removed.get('ok') and removed_ip.get('ok'), f'{removed} {removed_ip}')
            status, reply = join(lobby, 'Cora', CORA_IP)
            check(f'{label}: Cora joins again once unbanned', status == 200, f'{status} {reply}')
            # Restarted before the next ban: saving that would save the unban too.
            host.lobby.stop()
            host.start()
            lobby = host.lobby
            status, _ = join(lobby, 'Cora', CORA_IP)
            check(f'{label}: an unban holds after a restart', status == 200, str(status))
            banned = admin(host, cfg, 'ban', '127.0.0.77', 'test', '--hours', '1')
            status, reply = join(lobby, 'Gus', '127.0.0.77')
            check(f'{label}: admin ban refuses the address at once',
                  banned.get('ok') and status != 200 and reply.get('code') == 'banned', f'{banned} {status} {reply}')
            kicked = admin(host, cfg, 'kick', 'Cora')
            players = admin(host, cfg, 'players').get('players', [])
            check(f'{label}: admin kick ends the session', kicked.get('ok') and 'Cora' not in [p['name'] for p in players],
                  f'{kicked} {[p["name"] for p in players]}')

            host.lobby.stop()
            host.start()
            lobby = host.lobby
            status, reply = join(lobby, 'Gus', '127.0.0.77')
            check(f'{label}: a new ban holds after a restart', status != 200 and reply.get('code') == 'banned', f'{status} {reply}')
            admin(host, cfg, 'kick', 'Cora')

            captains = host.captains()
            rounds = expect['careers']['Ana']['stats']['rounds']
            play_out(host, captains, folder, rounds + 1)
            check(f'{label}: a round on the saved state counts on top of it', True)
        except Failure as failure:
            check(f'{label}: {failure}', False)
        finally:
            if host.lobby.process.poll() is None:
                host.lobby.stop()
            for pid in battle_pids(folder=folder):
                import os
                import signal
                os.kill(pid, signal.SIGKILL)
            if failures:
                for log in sorted(folder.glob('run-*/log.txt')):
                    print(f'--- {log.parent.name}\n' + log.read_text(errors='replace')[-2000:], file=sys.stderr)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--make', metavar='VERSION', help='freeze this version\'s state into tests/state/VERSION')
    parser.add_argument('--port', type=int, default=0)
    args = parser.parse_args()
    if args.make:
        make(args.make, args.port or 28960)
        return 0
    fixtures = sorted(path for path in FIXTURES.iterdir() if (path / 'expect.json').is_file()) if FIXTURES.is_dir() else []
    if not fixtures:
        raise SystemExit(f'no frozen state in {FIXTURES}: run --make <version>')
    for fixture in fixtures:
        check_state(fixture, args.port or 28960)
    print(f'state check: {len(failures)} failed' if failures else f'state check passed ({len(fixtures)} saved version(s))')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
