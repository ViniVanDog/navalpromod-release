"""Arena pack on an all-ocean canvas: the client needs no coast package.

    python3 tools/arena_pack.py --from <pack> --out arenas-ocean

``<pack>`` is an arena pack whose height map is a whole coast with the arenas
on it (maps.json, server/height_terrain_navigation.png, server/manifest.json,
client/promod-arenas.zip). Around every enabled arena a box of land is kept
(``boxKm`` per battle set, or the arena's own piece); everything else becomes
sea. The boxes stay where they are on the canvas, so every arena keeps its
centre and every height sample around it. Boxes that touch are merged into one
piece, and land fades to sea over the last ``--feather`` pixels of a piece.

Outputs, in ``--out``:
  server/   the ocean height map with every piece, and its manifest
  client/promod-arenas.zip  the pieces; the client starts from an all-sea
            canvas (base ``ocean``) and pastes them before every battle
  maps.json the catalogue, pointing at the new terrain package

Only arenas of the maps in data/maps.json (the repository's catalogue) are
kept; the others are left out of the new pack, its land included, and named
(--catalogue names another file, --catalogue none keeps every arena).

The check at the end pastes the client's pieces on an empty canvas and
compares it with the server's height map, and checks every start is clear
water. Needs numpy and Pillow (tools/requirements-pack.txt).
"""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
import math
from pathlib import Path
import sys
import zipfile

import numpy as np
from PIL import Image

HEIGHT = 'height_terrain_navigation.png'
FORMAT = 'NAPROMOD1'
BASE = 'ocean'
REAL_METRES_PER_PIXEL = 768     # the canvas's pixel before the world scale
DEFAULT_BOX_KM = {'line': 96, 'frigates': 80, 'coastal': 64}
# A formation's footprint around its centre (left, bottom, right, top), world
# units; as the parent's preview tool, which places the starts.
FOOTPRINT = (-650, -1300, 1050, 500)
SEA = 3                         # alpha at or below: water for every hull
CATALOGUE = Path(__file__).resolve().parents[1] / 'data' / 'maps.json'


class PackError(Exception):
    pass


class Canvas:
    def __init__(self, alpha: np.ndarray, units: float):
        self.alpha = alpha
        self.units = units
        self.height, self.width = alpha.shape

    def pixel(self, x: float, z: float) -> tuple[int, int]:
        # The listener's BattleTerrain::alpha, with the PNG row inversion and -1.
        return (int(self.width / 2 + x / self.units + .5),
                int(self.height / 2 - z / self.units + .5) - 1)

    def clear(self, x: float, z: float) -> bool:
        left, bottom, right, top = FOOTPRINT
        x0, y0 = self.pixel(x + left, z + top)
        x1, y1 = self.pixel(x + right, z + bottom)
        if x0 < 1 or y0 < 1 or x1 >= self.width - 1 or y1 >= self.height - 1:
            return False
        return bool(np.all(self.alpha[y0 - 1:y1 + 2, x0 - 1:x1 + 2] <= SEA))


def merged(boxes: list[tuple[int, int, int, int]]) -> list[tuple[int, int, int, int]]:
    """Rectangles that overlap or touch become their bounding rectangle."""
    boxes = list(boxes)
    changed = True
    while changed:
        changed = False
        for i in range(len(boxes)):
            for j in range(i + 1, len(boxes)):
                a, b = boxes[i], boxes[j]
                if a[0] <= b[2] and b[0] <= a[2] and a[1] <= b[3] and b[1] <= a[3]:
                    boxes[i] = (min(a[0], b[0]), min(a[1], b[1]), max(a[2], b[2]), max(a[3], b[3]))
                    del boxes[j]
                    changed = True
                    break
            if changed:
                break
    return sorted(boxes, key=lambda b: (b[1], b[0]))


def feather(mask: np.ndarray, edge: int) -> np.ndarray:
    """0..1 ramp: pixels within ``edge`` of the mask's outside fade to 0."""
    if edge <= 0:
        return mask.astype(np.float64)
    inside = np.pad(mask, 1)
    depth = np.zeros(inside.shape, np.int32)
    current = inside.copy()
    for _ in range(edge + 1):
        depth += current
        current = (current & np.roll(current, 1, 0) & np.roll(current, -1, 0)
                   & np.roll(current, 1, 1) & np.roll(current, -1, 1))
    # The outermost pixel (depth 1) is sea, the ``edge``-th inside full land.
    return np.clip((depth[1:-1, 1:-1] - 1) / edge, 0.0, 1.0)


def box_km(entry: dict, rules: dict) -> float:
    terrain = entry['battleProfile'].get('terrain') or {}
    if terrain.get('boxKm'):
        return float(terrain['boxKm'])
    mode = entry['modes'][0]
    return float(rules.get(mode, {}).get('boxKm', DEFAULT_BOX_KM.get(mode, 96)))


def catalogue_maps(path: Path) -> set[str]:
    """The map ids of a catalogue (data/maps.json): 'recife', not 'recife@line'."""
    return {m['id'] for m in json.loads(path.read_text(encoding='utf-8'))['maps']}


def build(source: Path, out: Path, edge: int = 6, keep: set[str] | None = None) -> Path:
    """keep: the map ids whose arenas go in the pack (None: every arena)."""
    document = json.loads((source / 'maps.json').read_text(encoding='utf-8'))
    if keep is not None:
        dropped = [m['id'] for m in document['maps'] if m['id'].split('@')[0] not in keep]
        if dropped:
            print('left out, not in the catalogue: ' + ', '.join(dropped), file=sys.stderr)
        document['maps'] = [m for m in document['maps'] if m['id'].split('@')[0] in keep]
    manifest = json.loads((source / 'server' / 'manifest.json').read_text(encoding='utf-8'))
    contract = manifest['legacyContract']
    enabled = [m for m in document['maps'] if m.get('enabled')]
    if not enabled:
        raise PackError(f'{source}: no enabled arena')
    scales = {m['battleProfile']['worldScale'] for m in enabled}
    if len(scales) != 1:
        raise PackError('every arena in a pack must share one world scale')
    scale = scales.pop()
    units = float(contract['worldUnitsPerPixel']) * scale
    with Image.open(source / 'server' / HEIGHT) as image:
        alpha = np.array(image.getchannel('A'))
    canvas = Canvas(alpha, units)
    rules = (manifest.get('promodArenas') or {}).get('rules', {}).get('modes', {})
    pieces_before = {}
    with zipfile.ZipFile(source / 'client' / 'promod-arenas.zip') as archive:
        for piece in json.loads(archive.read('manifest.json'))['pieces']:
            pieces_before[piece['id']] = (piece['x'], piece['y'], piece['x'] + piece['w'], piece['y'] + piece['h'])

    boxes = []
    for entry in enabled:
        terrain = entry['battleProfile'].get('terrain') or {}
        if terrain.get('inPlace') is False and terrain.get('piece') in pieces_before:
            boxes.append(pieces_before[terrain['piece']])
            continue
        x, z = entry['battleProfile']['terrainCentre']
        cx, cy = canvas.pixel(x, z)
        half = math.ceil(box_km(entry, rules) * 1000 / REAL_METRES_PER_PIXEL / 2)
        box = (cx - half, cy - half, cx + half + 1, cy + half + 1)
        if box[0] < 0 or box[1] < 0 or box[2] > canvas.width or box[3] > canvas.height:
            raise PackError(f"{entry['id']}: its box leaves the canvas")
        boxes.append(box)

    mask = np.zeros(alpha.shape, bool)
    for x0, y0, x1, y1 in boxes:
        mask[y0:y1, x0:x1] = True
    ocean = np.zeros(alpha.shape, np.uint8)
    pieces = []
    for x0, y0, x1, y1 in merged(boxes):
        ramp = feather(mask[y0:y1, x0:x1], edge)
        cut = np.floor(alpha[y0:y1, x0:x1] * ramp).astype(np.uint8)
        ocean[y0:y1, x0:x1] = cut
        pieces.append(dict(id=len(pieces), x=x0, y=y0, w=x1 - x0, h=y1 - y0, alpha=cut))

    rgba = np.zeros(alpha.shape + (4,), np.uint8)
    rgba[..., 3] = ocean
    digest = hashlib.sha256(rgba.tobytes()).hexdigest()
    profile = 'promod-ocean-' + digest[:12]
    (out / 'server').mkdir(parents=True, exist_ok=True)
    (out / 'client').mkdir(parents=True, exist_ok=True)
    Image.fromarray(rgba, 'RGBA').save(out / 'server' / HEIGHT, optimize=True)
    server_manifest = dict(
        schemaVersion=1, profile=profile,
        legacyContract=dict(canvasPixels=int(alpha.shape[0]), worldUnitsPerPixel=contract['worldUnitsPerPixel']),
        promodArenas=dict(base=BASE, heightSha256=digest, sourceProfile=manifest.get('profile'),
                          featherPixels=edge))
    (out / 'server' / 'manifest.json').write_text(json.dumps(server_manifest, indent=1) + '\n', encoding='utf-8')
    client = dict(format=FORMAT, profile=profile, base=BASE, canvas=int(alpha.shape[0]),
                  unitsPerPixel=units, heightSha256=digest,
                  pieces=[{k: v for k, v in p.items() if k != 'alpha'} for p in pieces])
    with zipfile.ZipFile(out / 'client' / 'promod-arenas.zip', 'w', zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('manifest.json', json.dumps(client, indent=1))
        for piece in pieces:
            archive.writestr(f"pieces/{piece['id']}.alpha", piece['alpha'].tobytes())  # rows top-down

    result = copy.deepcopy(document)
    result['arenaTerrain'] = dict(profile=profile, base=BASE, sourceProfile=manifest.get('profile'))
    for entry in result['maps']:
        if not entry.get('enabled'):
            continue
        profile_block = entry['battleProfile']
        profile_block['terrainPackage'] = profile
        x, z = profile_block['terrainCentre']
        cx, cy = canvas.pixel(x, z)
        piece = next(p['id'] for p in pieces if p['x'] <= cx < p['x'] + p['w'] and p['y'] <= cy < p['y'] + p['h'])
        terrain = dict(profile_block.get('terrain') or {})
        terrain.update(inPlace=False, piece=piece, base=BASE)
        profile_block['terrain'] = terrain
    (out / 'maps.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    check(out)
    return out


def check(folder: Path) -> dict:
    """The client's paste on an empty canvas is the server's height map, and
    every start is clear water on it."""
    manifest = json.loads((folder / 'server' / 'manifest.json').read_text(encoding='utf-8'))
    with Image.open(folder / 'server' / HEIGHT) as image:
        server = np.array(image.getchannel('A'))
    with zipfile.ZipFile(folder / 'client' / 'promod-arenas.zip') as archive:
        client = json.loads(archive.read('manifest.json'))
        if client['format'] != FORMAT or client['base'] != BASE or client['profile'] != manifest['profile']:
            raise PackError('client manifest does not match the server pack')
        pasted = np.zeros((client['canvas'], client['canvas']), np.uint8)
        for piece in client['pieces']:
            x, y, w, h = piece['x'], piece['y'], piece['w'], piece['h']
            if pasted[y:y + h, x:x + w].any():
                raise PackError(f"piece {piece['id']} overlaps another")
            pasted[y:y + h, x:x + w] = np.frombuffer(archive.read(f"pieces/{piece['id']}.alpha"),
                                                     np.uint8).reshape(h, w)
    if not np.array_equal(pasted, server):
        raise PackError('client paste differs from the server height map')
    document = json.loads((folder / 'maps.json').read_text(encoding='utf-8'))
    canvas = Canvas(server, float(client['unitsPerPixel']))
    for entry in document['maps']:
        if not entry.get('enabled'):
            continue
        if entry['battleProfile']['terrainPackage'] != manifest['profile']:
            raise PackError(f"{entry['id']}: names another terrain package")
        if not canvas.clear(*entry['battleProfile']['terrainCentre']):
            raise PackError(f"{entry['id']}: start is not clear water")
    return client


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--from', dest='source', type=Path, required=True, help='an arena pack on a whole coast')
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--feather', type=int, default=6, help='pixels over which a piece fades to sea')
    parser.add_argument('--catalogue', default=str(CATALOGUE),
                        help="keep only the arenas of this catalogue's maps ('none': every arena)")
    args = parser.parse_args()
    try:
        keep = None if args.catalogue == 'none' else catalogue_maps(Path(args.catalogue))
        folder = build(args.source, args.out, args.feather, keep)
    except (OSError, KeyError, ValueError, PackError) as error:
        parser.exit(1, f'arena pack: {error}\n')
    client = check(folder)
    size = (folder / 'client' / 'promod-arenas.zip').stat().st_size
    print(f"{client['profile']}: {len(client['pieces'])} pieces, client zip {size:,} bytes", file=sys.stderr)
    print(folder.resolve())


if __name__ == '__main__':
    main()
