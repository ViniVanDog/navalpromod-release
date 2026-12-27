"""tools/ship_arenas.py and the scripts that pack the arenas with it."""
import hashlib
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

import ship_arenas  # noqa: E402

PNG, OWN, GAME = 'server/height_terrain_navigation.png', bytes([9] * 12), bytes([5] * 12)
LOCAL_SERVER = SERVER.parent / 'client/installer/local-server.sh'


def sha(data):
    return hashlib.sha256(data).hexdigest()


def pack(folder: Path, change=None, own_file=True):
    """Arena 0 is cut from the game, arena 1 is the pack's own."""
    boxes = [dict(id=0, x=10, y=20, w=4, h=3), dict(id=1, x=100, y=0, w=4, h=3)]
    server = dict(profile='promod-ocean-test', land=dict(canvas=256, pieces=[
        dict(boxes[0], arena='port-1', sha256=sha(GAME)), dict(boxes[1], arena='santos@coastal', sha256=sha(OWN))]))
    client = dict(format='NAPROMOD2', profile='promod-ocean-test', pieces=[
        dict(boxes[0], arena='port-1', sha256=sha(GAME), fromX=500, fromY=600), dict(boxes[1])])
    held = {'pieces/1.alpha': OWN}
    if change:
        change(server, client, held)
    (folder / 'server/land').mkdir(parents=True)
    (folder / 'client').mkdir()
    (folder / 'maps.json').write_text('{"maps": []}')
    (folder / 'server/manifest.json').write_text(json.dumps(server))
    if own_file:
        (folder / f'server/land/{sha(OWN)}.alpha').write_bytes(OWN)
    with zipfile.ZipFile(folder / 'client/promod-arenas.zip', 'w') as archive:
        archive.writestr('manifest.json', json.dumps(client))
        for name, data in held.items():
            archive.writestr(name, data)
    return folder


def all_files(folder):
    return sorted(str(path.relative_to(folder)) for path in folder.rglob('*') if path.is_file())


class ShipArenasTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def test_a_pack_without_a_height_map_ships_with_its_own_land_only(self):
        source = pack(self.root / 'pack')
        # Left by its maker: the game's own land, which is not ours to hand out.
        (source / PNG).write_bytes(b'all of it')
        (source / f'server/land/{sha(GAME)}.alpha').write_bytes(GAME)
        self.assertEqual(ship_arenas.main([str(source), str(self.root / 'out')]), 0)
        self.assertEqual(all_files(self.root / 'out'), sorted(ship_arenas.ALWAYS + [f'server/land/{sha(OWN)}.alpha']))
        self.assertEqual(ship_arenas.files(self.root / 'out'), ship_arenas.files(source))  # whole, as unpacked by a host

    def test_a_pack_with_a_height_map_ships_as_before(self):
        source = pack(self.root / 'pack', lambda server, client, held: server.pop('land'))
        with self.assertRaisesRegex(ship_arenas.PackError, 'height_terrain_navigation.png missing'):
            ship_arenas.files(source)
        (source / PNG).write_bytes(b'png')
        self.assertEqual(ship_arenas.files(source), ship_arenas.ALWAYS + [PNG])

    def test_a_pack_that_would_not_work_is_refused(self):
        def moved(server, client, held):
            client['pieces'][0]['x'] = 11

        def other_hash(server, client, held):
            client['pieces'][0]['sha256'] = sha(OWN)

        def other_profile(server, client, held):
            client['profile'] = 'promod-ocean-older'

        def fewer(server, client, held):
            client['pieces'].pop()

        def game_land_inside(server, client, held):
            held['pieces/0.alpha'] = GAME

        def other_coast(server, client, held):
            held['pieces/1.alpha'] = bytes(12)

        cases = [(moved, 'same place'), (other_hash, 'another hash'), (other_profile, 'players get the pack'),
                 (fewer, 'same pieces'), (game_land_inside, 'cut from the game'), (other_coast, "does not hold the server's coast")]
        for change, why in cases:
            with self.subTest(change.__name__), self.assertRaisesRegex(ship_arenas.PackError, why):
                ship_arenas.files(pack(self.root / change.__name__, change))
        without = pack(self.root / 'without', own_file=False)  # no player's game could send it
        with self.assertRaisesRegex(ship_arenas.PackError, 'santos@coastal.*missing or damaged'):
            ship_arenas.files(without)
        self.assertEqual(ship_arenas.main(['--check', str(without)]), 1)
        self.assertEqual(ship_arenas.main([str(without), str(self.root / 'out')]), 1)
        self.assertFalse((self.root / 'out').exists())

    @unittest.skipUnless(LOCAL_SERVER.is_file() and shutil.which('zip'), 'needs the installer\'s sources and zip')
    def test_the_installers_local_server_is_packed_with_such_arenas(self):
        dist = self.root / 'dist'
        (dist / 'native/win-x64').mkdir(parents=True)
        for name in ('native/win-x64/promod-server.exe', 'native/win-x64/promod-battle.exe', 'gamedata.pak'):
            (dist / name).write_bytes(b'')
        out = self.root / 'local-server.zip'
        subprocess.run(['bash', str(LOCAL_SERVER), str(out)], check=True, capture_output=True,
                       env=dict(os.environ, DIST=str(dist), ARENAS=str(pack(self.root / 'pack'))))
        with zipfile.ZipFile(out) as archive:
            arenas = sorted(name[len('arenas/'):] for name in archive.namelist() if name.startswith('arenas/') and not name.endswith('/'))
        self.assertEqual(arenas, sorted(ship_arenas.ALWAYS + [f'server/land/{sha(OWN)}.alpha']))

    def test_no_release_script_names_the_packs_files_itself(self):
        for path in (LOCAL_SERVER, SERVER.parent / 'tools/release.sh', SERVER.parent / 'tools/check_release.py'):
            if path.is_file():
                text = path.read_text(encoding='utf-8')
                self.assertIn('ship_arenas', text, path.name)
                self.assertNotIn('height_terrain_navigation', text, path.name)

    def test_the_battle_tests_start_with_either_kind_of_pack(self):
        path = SERVER / 'native/tests/battle_server_setup.py'
        spec = importlib.util.spec_from_file_location('battle_server_setup', path)
        setup = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(setup)
        maps = dict(maps=[dict(enabled=True, battleProfile=dict(worldScale=.5))])
        for name, change in (('land', None), ('map', lambda server, client, held: server.pop('land'))):
            source = pack(self.root / name, change)
            (source / 'maps.json').write_text(json.dumps(maps))
            manifest = json.loads((source / 'server/manifest.json').read_text())
            manifest['legacyContract'] = dict(worldUnitsPerPixel=768)
            (source / 'server/manifest.json').write_text(json.dumps(manifest))
            flags = setup.base_flags(source)
            self.assertEqual(flags[flags.index('--units-per-pixel') + 1], '384.0')
            self.assertEqual('--heightmap' in flags, name == 'map')


if __name__ == '__main__':
    unittest.main()
