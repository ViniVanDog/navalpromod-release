"""An arena pack without its land, end to end: a real lobby and the real
battle server. The land is made up, so no game files are needed.

- the server starts, and a captain who joins is told both arenas' land is
  missing; with bots one captain starts a round, but none starts;
- a wrong coast is refused; the right one of the second arena is taken: that
  arena is drafted and its battle runs on the land the captain sent;
- after a restart the server still has it and asks only for the other.

    python3 tools/e2e_land.py

Run from server/, built as for e2e_bots.py.
"""
import argparse
import base64
import hashlib
import json
import sys
import tempfile
import time
import zipfile
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

import e2e_round as e2e  # noqa: E402
from lobby_process import Lobby  # noqa: E402

CANVAS, UNITS, SIDE = 8192, 200.0, 60


def coast(value):
    """Land along the west side of an arena, the rest open sea."""
    return b''.join(bytes([value] * 12 + [0] * (SIDE - 12)) for _ in range(SIDE))


def make_pack(folder, heights):
    pieces, maps = [], []
    profile = 'promod-ocean-made-up'
    for number, land in enumerate(heights):
        x, y = 1000 * (number + 1), 3000
        centre = [(x + SIDE / 2 - CANVAS / 2) * UNITS, (CANVAS / 2 - y - SIDE / 2) * UNITS]
        pieces.append(dict(id=number, x=x, y=y, w=SIDE, h=SIDE, arena=f'made-up-{number}', sha256=hashlib.sha256(land).hexdigest()))
        maps.append(dict(id=f'made-up-{number}', name=f'Made-up {number}', enabled=True, modes=['frigates'],
                         tier=dict(status='confirmed', allowedRates=[7, 6, 5, 4, 3, 2, 1]),
                         battleProfile=dict(scene='level1SUN_OWI_Solo', terrainCentre=centre, worldScale=.4288,
                                            terrainPackage=profile)))
    (folder / 'server').mkdir(parents=True)
    (folder / 'client').mkdir()
    (folder / 'maps.json').write_text(json.dumps(dict(schemaVersion=1, teamSize=5, maps=maps)), encoding='utf-8')
    (folder / 'server/manifest.json').write_text(json.dumps(dict(
        schemaVersion=1, profile=profile, land=dict(canvas=CANVAS, pieces=pieces),
        legacyContract=dict(canvasPixels=CANVAS, worldUnitsPerPixel=UNITS / .4288))), encoding='utf-8')
    with zipfile.ZipFile(folder / 'client/promod-arenas.zip', 'w') as archive:
        archive.writestr('manifest.json', json.dumps(dict(
            format='NAPROMOD2', base='ocean', profile=profile, canvas=CANVAS, unitsPerPixel=UNITS,
            pieces=[dict(p, fromX=0, fromY=0) for p in pieces])))


def need(condition, what):
    if not condition:
        raise e2e.Failure(what)


def join(lobby, name):
    status, reply, _ = lobby.request('POST', '/promod/join', dict(protocol=e2e.PROTOCOL, battleSizes=True, name=name, flag=0,
                                                                 key=f'e2e-{name}-key-0000'), ip='127.0.0.8')
    need(status == 200, f'{name} could not join: {status} {reply}')
    return reply


def send(lobby, captain, number, heights):
    status, reply, _ = lobby.request('POST', '/promod/land', dict(pieces=[
        dict(id=number, heights=base64.b64encode(heights).decode())]), ip=captain.ip, token=captain.token)
    need(status == 200, f'land not answered: {status} {reply}')
    return reply


def run(lobby, folder, heights):
    ana = e2e.Captain(lobby, 'Ana', '127.0.0.2', 0, acts=True)
    need(join(lobby, 'Bea').get('landWanted') == [0, 1], 'the join should ask for both arenas')
    time.sleep(2)
    state = ana.state()
    need(state['phase'] == 'waiting' and state.get('errorId') == 'waiting_for_land',
         f"no round without land: {state['phase']}, {state.get('error')}")
    reply = send(lobby, ana, 1, coast(200))
    need(reply['taken'] == 0 and reply['landWanted'] == [0, 1], f'another coast should be refused: {reply}')
    reply = send(lobby, ana, 1, heights[1])
    need(reply['taken'] == 1 and reply['landWanted'] == [0], f'the right coast should be taken: {reply}')
    started, battle, log = time.monotonic(), e2e.Battle(folder), folder / 'state/battle.log'
    try:
        while True:
            now = time.monotonic()
            need(now - started < 180, f"no battle after {now - started:.0f} s: {state['phase']} {state.get('error')}")
            state = ana.state()
            need(state['mapId'] == 'made-up-1' or now - started < 1, f"an arena without land was chosen: {state['mapId']}")
            ana.play(state, now)
            if e2e.phase_of(state) == 'active':
                break
            time.sleep(.3)
        text = log.read_text(encoding='utf-8', errors='replace')
        need('Terrain: battle at' in text and 'Terrain not loaded' not in text, f'the battle has no land; see {log}')
    finally:
        battle.stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--port', type=int, default=28960)
    parser.add_argument('--listener', type=Path, default=SERVER / 'native/bin/promod-battle')
    args = parser.parse_args()
    heights = [coast(40), coast(60)]
    with tempfile.TemporaryDirectory(prefix='promod-land-') as temp:
        folder = Path(temp)
        make_pack(folder / 'pack', heights)
        path = e2e.config(folder, args.port, args.listener, maps='made-up-0, made-up-1', roundMinutes=2,
                          minPerTeam=1, banSeconds=5, pickSeconds=5, claimSeconds=5, loadoutSeconds=30)
        path.write_text(path.read_text(encoding='utf-8').replace('[server]\n', '[server]\nbots = fill\n', 1)
                        .replace(f"arenas = {SERVER / 'arenas'}", f"arenas = {folder / 'pack'}"), encoding='utf-8')
        command = [str(SERVER / 'lobby/bin/promod-server'), '--config', str(path)]
        try:
            for again in (False, True):
                lobby = Lobby('lobby', command, args.port, folder)
                try:
                    if again:
                        need(join(lobby, 'Bea').get('landWanted') == [0], 'after a restart only the other arena is missing')
                    else:
                        run(lobby, folder, heights)
                finally:
                    lobby.stop()
        except (e2e.Failure, SystemExit) as error:
            print(f'FAILED: {error}\n' + (folder / 'log.txt').read_text(encoding='utf-8')[-3000:])
            return 1
    print('PASS: land sent by a player, refused when wrong, sailed on, kept over a restart')
    return 0


if __name__ == '__main__':
    sys.exit(main())
