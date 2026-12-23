"""tools/arena_pack.py: a coast pack becomes an ocean canvas with pieces."""
import importlib.util
import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

try:
    import numpy as np
    from PIL import Image
except ImportError:  # the pack tool's own requirements (tools/requirements-pack.txt)
    np = None

TOOL = Path(__file__).resolve().parents[1] / 'tools' / 'arena_pack.py'
SCALE = .4288
UNITS = 768 * SCALE


def load_tool():
    spec = importlib.util.spec_from_file_location('arena_pack', TOOL)
    module = importlib.util.module_from_spec(spec)
    sys.modules['arena_pack'] = module
    spec.loader.exec_module(module)
    return module


def entry(name, centre, mode='coastal'):
    return dict(id=f'{name}@{mode}', name=name, enabled=True, modes=[mode],
                battleProfile=dict(scene='level1SUN_OWI_Solo', worldScale=SCALE, terrainPackage='coast',
                                   terrainCentre=list(centre), terrain=dict(inPlace=True)))


def coast_pack(folder: Path, maps, size=512):
    alpha = np.full((size, size), 200, np.uint8)       # land everywhere...
    for item in maps:
        x, z = item['battleProfile']['terrainCentre']
        cx, cy = int(size / 2 + x / UNITS + .5), int(size / 2 - z / UNITS + .5) - 1
        alpha[cy - 15:cy + 16, cx - 15:cx + 16] = 0     # ...but a bay at every start
    rgba = np.zeros((size, size, 4), np.uint8)
    rgba[..., 3] = alpha
    (folder / 'server').mkdir(parents=True)
    (folder / 'client').mkdir()
    Image.fromarray(rgba, 'RGBA').save(folder / 'server' / 'height_terrain_navigation.png')
    (folder / 'server' / 'manifest.json').write_text(json.dumps(dict(
        profile='coast', legacyContract=dict(canvasPixels=size, worldUnitsPerPixel=768))))
    with zipfile.ZipFile(folder / 'client' / 'promod-arenas.zip', 'w') as archive:
        archive.writestr('manifest.json', json.dumps(dict(format='NAPROMOD1', pieces=[])))
    (folder / 'maps.json').write_text(json.dumps(dict(maps=maps)))
    return alpha


@unittest.skipIf(np is None, 'numpy and Pillow are needed for the arena pack tool')
class ArenaPackTests(unittest.TestCase):
    def setUp(self):
        self.tool = load_tool()
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def build(self, maps):
        coast = coast_pack(self.root / 'coast', maps)
        out = self.tool.build(self.root / 'coast', self.root / 'ocean')
        with Image.open(out / 'server' / 'height_terrain_navigation.png') as image:
            ocean = np.array(image.getchannel('A'))
        with zipfile.ZipFile(out / 'client' / 'promod-arenas.zip') as archive:
            client = json.loads(archive.read('manifest.json'))
        return coast, ocean, client, json.loads((out / 'maps.json').read_text())

    def test_land_is_kept_only_around_arenas(self):
        coast, ocean, client, maps = self.build([entry('a', (0, 0))])
        self.assertEqual(len(client['pieces']), 1)
        piece = client['pieces'][0]
        x, y, w, h = piece['x'], piece['y'], piece['w'], piece['h']
        self.assertEqual((w, h), (85, 85))               # 64 km at 768 m a pixel
        outside = ocean.copy()
        outside[y:y + h, x:x + w] = 0
        self.assertFalse(outside.any(), 'land outside the piece')
        inner = (slice(y + 6, y + h - 6), slice(x + 6, x + w - 6))
        self.assertTrue(np.array_equal(ocean[inner], coast[inner]), 'heights inside the feather changed')
        self.assertEqual(ocean[y, x], 0)                  # the edge has faded to sea
        arena = maps['maps'][0]['battleProfile']
        self.assertEqual(arena['terrainCentre'], [0, 0])
        self.assertEqual(arena['terrainPackage'], client['profile'])
        self.assertEqual(arena['terrain']['piece'], 0)
        self.assertEqual(client['base'], 'ocean')
        self.assertAlmostEqual(client['unitsPerPixel'], UNITS)

    def test_touching_boxes_merge_into_one_piece(self):
        far = 120 * UNITS
        _, _, client, maps = self.build([entry('a', (0, 0)), entry('b', (30 * UNITS, 0)),
                                         entry('c', (-far, far))])
        self.assertEqual(len(client['pieces']), 2)
        pieces = {m['id']: m['battleProfile']['terrain']['piece'] for m in maps['maps']}
        self.assertEqual(pieces['a@coastal'], pieces['b@coastal'])
        self.assertNotEqual(pieces['a@coastal'], pieces['c@coastal'])

    def test_arenas_outside_the_catalogue_are_left_out(self):
        maps = [entry('a', (0, 0)), entry('far', (150 * UNITS, 150 * UNITS))]
        coast_pack(self.root / 'coast', maps)
        out = self.tool.build(self.root / 'coast', self.root / 'ocean', keep={'a'})
        kept = json.loads((out / 'maps.json').read_text(encoding='utf-8'))['maps']
        self.assertEqual([m['id'] for m in kept], ['a@coastal'])
        with zipfile.ZipFile(out / 'client' / 'promod-arenas.zip') as archive:
            pieces = json.loads(archive.read('manifest.json'))['pieces']
        self.assertEqual(len(pieces), 1)  # no land kept for the dropped arena

    def test_the_repository_catalogue_has_no_removed_arena(self):
        ids = self.tool.catalogue_maps(self.tool.CATALOGUE)
        self.assertIn('recife', ids)
        self.assertFalse(ids & {'pernambuco', 'guararapes'})

    def test_a_start_on_land_is_refused(self):
        maps = [entry('a', (0, 0))]
        coast_pack(self.root / 'coast', maps)
        path = self.root / 'coast' / 'server' / 'height_terrain_navigation.png'
        with Image.open(path) as image:
            rgba = np.array(image)
        rgba[..., 3] = 200
        Image.fromarray(rgba, 'RGBA').save(path)
        with self.assertRaises(self.tool.PackError):
            self.tool.build(self.root / 'coast', self.root / 'ocean')


if __name__ == '__main__':
    unittest.main()
