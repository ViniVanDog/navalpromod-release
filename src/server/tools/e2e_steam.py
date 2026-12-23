"""A server with verify_steam = on, against a stand-in for steam_bridge that
answers on cue (the real one needs Valve's library and a Steam login):

- a ticket Steam confirms: the player joins under his Steam ID;
- the same ticket again (a replay), a ticket Steam refuses, a join with no
  ticket: refused;
- a slow Steam check (3 s) does not hold up other players' polls;
- Steam answering after the server gave up: that join is refused with "try
  again", the bridge is started afresh, and the late answer is never taken
  as the next player's (a refused ticket right after stays refused);
- the bridge crashing: that join is refused with "try again", the bridge is
  started again on its own, and the next player gets in;
- the bridge failing is not the player's fault: retrying through an outage
  never locks his address out;
- the bridge is started with SteamAppId pinned to Naval Action's.

    python3 tools/e2e_steam.py            the C++ lobby

Run from server/, with gamedata/ and arenas/ in place. Linux only.
"""
import argparse
import json
import os
import stat
import sys
import tempfile
import threading
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

from e2e_round import PROTOCOL, config  # noqa: E402
from lobby_process import Lobby  # noqa: E402

APP_ID = 311310  # Naval Action, as the bridge pins SteamAppId
LATE = 25  # seconds the stand-in takes for a "late" ticket: longer than the server waits

# The stand-in bridge. The ticket's first byte picks what it does; it chatters
# on stdout like libsteam_api, and logs its starts and requests.
FAKE_BRIDGE = r'''#!/usr/bin/env python3
import os, sys, time
log = open(os.environ["FAKE_BRIDGE_LOG"], "a", buffering=1)
log.write("start SteamAppId=%s\n" % os.environ.get("SteamAppId"))
print("[S_API] SteamAPI_Init(): Loaded local 'steamclient.so' OK.", flush=True)
print("READY", flush=True)
for line in sys.stdin:
    parts = line.rstrip("\n").split("\t")
    if len(parts) != 3 or parts[0] != "VALIDATE":
        print("REJECT", flush=True)
        continue
    kind = parts[2][:2]
    log.write("request %s\n" % kind)
    print("[S_API] chatter", flush=True)
    if kind == "a1":
        print("OK", flush=True)
    elif kind == "b2":
        print("REJECT", flush=True)
    elif kind == "c3":
        time.sleep(LATE_SECONDS)
        print("OK", flush=True)
    elif kind == "d4":
        log.write("crash\n")
        sys.exit(1)
    elif kind == "e5":
        time.sleep(3)
        print("OK", flush=True)
    elif kind == "f6":
        time.sleep(3)
        print("REJECT", flush=True)
    else:
        print("REJECT", flush=True)
'''.replace('LATE_SECONDS', str(LATE))

failures = []
addresses = iter(f'127.0.{b}.{c}' for b in range(30, 90) for c in range(2, 250))


def check(what, ok, detail=''):
    print(f'{"ok  " if ok else "FAIL"}  {what}' + (f': {detail}' if detail and not ok else ''), flush=True)
    if not ok:
        failures.append(what)


def ticket(kind, n):
    # Laid out like a Steam ticket's ownership section (what the server checks
    # before asking Steam): u32 length, whose low byte is the kind the stand-in
    # bridge reads, u32 version, u64 Steam ID, u32 AppID, then n (so every
    # player's ticket differs), padding to the length, and a 128-byte signature.
    length = int(kind, 16)
    body = (length.to_bytes(4, 'little') + (4).to_bytes(4, 'little') + int(steam_id(n)).to_bytes(8, 'little')
            + (APP_ID).to_bytes(4, 'little') + n.to_bytes(4, 'little'))
    return (body + bytes(length - len(body)) + bytes(128)).hex()


def steam_id(n):
    return str(76561198000000000 + n)


def join(lobby, name, n, kind=None, ip=None):
    body = dict(protocol=PROTOCOL, name=name, flag=0, key=f'e2e-{name}-key-0000-steam')
    if kind is not None:
        body.update(steamId=steam_id(n), steamTicket=ticket(kind, n))
    started = time.monotonic()
    try:
        # Longer than the game client waits for a join (30 s, Http.cs).
        status, reply, _ = lobby.request('POST', '/promod/join', body, ip=ip or next(addresses), timeout=45)
    except OSError as error:
        return repr(error), {}, time.monotonic() - started
    return status, reply if isinstance(reply, dict) else {}, time.monotonic() - started


def starts(log):
    return [line for line in log.read_text().splitlines() if line.startswith('start')]


def scenario(lobby, label, log):
    first = starts(log)
    check(f'{label}: the bridge started with SteamAppId pinned', first == ['start SteamAppId=311310'], str(first))

    status, reply, _ = join(lobby, 'Ana', 1, 'a1')
    check(f'{label}: a ticket Steam confirms joins under the Steam ID',
          status == 200 and reply.get('account') == f'steam:{steam_id(1)}', f'{status} {reply}')
    status, reply, _ = join(lobby, 'Ana2', 1, 'a1')
    check(f'{label}: the same ticket again is refused', status == 403 and reply.get('code') == 'steam', f'{status} {reply}')
    status, reply, _ = join(lobby, 'Bea', 2, 'b2')
    check(f'{label}: a ticket Steam refuses is refused', status == 403 and reply.get('code') == 'steam', f'{status} {reply}')
    status, reply, _ = join(lobby, 'Cid', 3)
    check(f'{label}: a join with no ticket is refused', status == 403 and reply.get('code') == 'steam', f'{status} {reply}')

    # A slow Steam check and another player's polls at the same time.
    ana_ip = next(addresses)
    status, reply, _ = join(lobby, 'Ana', 4, 'a1', ip=ana_ip)
    token = reply.get('token')
    slow = {}
    thread = threading.Thread(target=lambda: slow.update(zip(('status', 'reply', 'seconds'), join(lobby, 'Dee', 5, 'e5'))))
    thread.start()
    time.sleep(0.5)
    worst = 0.0
    while thread.is_alive():
        started = time.monotonic()
        lobby.request('POST', '/promod/call', dict(action='state'), ip=ana_ip, token=token)
        worst = max(worst, time.monotonic() - started)
        time.sleep(0.2)
    thread.join()
    check(f'{label}: a slow Steam check does not hold up other players', worst < 1, f'a poll took {worst:.1f} s')
    check(f'{label}: the slow check still lets its player in', slow.get('status') == 200, str(slow))

    # Steam answering after the server gave up on it.
    status, reply, waited = join(lobby, 'Eve', 6, 'c3')
    check(f'{label}: a check Steam answers too late is refused with "try again"',
          status == 503 and reply.get('code') == 'unavailable', f'{status} {reply} after {waited:.0f} s')
    status, reply, _ = join(lobby, 'Fay', 7, 'f6')
    check(f'{label}: the late answer is not taken for the next player (a refused ticket stays refused)',
          status == 403 and reply.get('code') == 'steam', f'{status} {reply}')
    check(f'{label}: the bridge was started afresh after it gave no answer', len(starts(log)) >= 2, str(starts(log)))

    # The bridge crashing.
    before = len(starts(log))
    status, reply, _ = join(lobby, 'Gus', 8, 'd4')
    check(f'{label}: a check the bridge crashes on is refused with "try again"',
          status == 503 and reply.get('code') == 'unavailable', f'{status} {reply}')
    status, reply, _ = join(lobby, 'Hal', 9, 'a1')
    check(f'{label}: after a crash the bridge is started again and the next player gets in',
          status == 200 and reply.get('account') == f'steam:{steam_id(9)}', f'{status} {reply}')
    check(f'{label}: the crashed bridge was started again', len(starts(log)) > before, str(starts(log)))

    # An outage is not the player's fault: more tries through it than the
    # failed-join lockout allows (10 in 5 min), paced under the join limit
    # (one every 2 s), then in.
    ip = next(addresses)
    for n in range(11):
        join(lobby, 'Ivy', 100 + n, 'd4', ip=ip)
        time.sleep(2.1)
    status, reply, _ = join(lobby, 'Ivy', 200, 'a1', ip=ip)
    check(f'{label}: retrying through an outage does not lock the address out', status == 200, f'{status} {reply}')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', type=int, default=0, help='default 28940')
    args = parser.parse_args()
    label = 'c++'
    port = args.port or 28940
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        bridge = folder / 'fake-bridge'
        bridge.write_text(FAKE_BRIDGE)
        bridge.chmod(bridge.stat().st_mode | stat.S_IXUSR)
        log = folder / 'bridge.log'
        log.write_text('')
        cfg = config(folder, port, (SERVER / 'native/bin/promod-battle').resolve(), maps='santos@coastal')
        text = cfg.read_text().replace('[server]\n', '[server]\nverify_steam = on\nmax_players = 40\n', 1)
        text = text.replace('max_players = 4\n', '')
        text = text.replace('[paths]\n', f'[paths]\nsteam_bridge = {bridge}\n', 1)
        cfg.write_text(text)
        os.environ['FAKE_BRIDGE_LOG'] = str(log)
        command = [str(SERVER / 'lobby/bin/promod-server'), '-c', str(cfg)]
        lobby = Lobby(label, command, port, folder)
        try:
            scenario(lobby, label, log)
        finally:
            lobby.stop()
            if failures:
                print((folder / 'log.txt').read_text(errors='replace')[-3000:], file=sys.stderr)
                print('--- bridge.log\n' + log.read_text()[-1500:], file=sys.stderr)
    print(f'{label}: Steam check test: {len(failures)} failed' if failures else f'{label}: Steam check test passed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
