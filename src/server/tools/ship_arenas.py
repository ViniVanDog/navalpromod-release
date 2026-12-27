#!/usr/bin/env python3
"""The files of an arena pack that a release hands out, and nothing else.

    python3 tools/ship_arenas.py PACK DEST      copies them
    python3 tools/ship_arenas.py --check PACK   only says whether it can ship

A pack has its land in one of two ways (docs/devs/Arena packs.md):
- one height map, server/height_terrain_navigation.png, which ships with it;
- "land" in server/manifest.json: pieces by their place and hash. The pack's
  own pieces ship as server/land/<sha256>.alpha: no player's game has them, so
  without them the server would wait for that land for ever. Pieces cut from
  the game's Caribbean belong to the game and are never copied, nor is a
  height map left beside them by whoever made the pack.

Used by tools/release.sh and the installers' local server; check_release.py
looks at every archive with it. Needs only Python.
"""
import argparse
import hashlib
import json
import shutil
import sys
import zipfile
from pathlib import Path

HEIGHT = 'server/height_terrain_navigation.png'
ALWAYS = ['maps.json', 'server/manifest.json', 'client/promod-arenas.zip']
BOX = ('x', 'y', 'w', 'h')


class PackError(Exception):
    pass


def files(pack: Path) -> list[str]:
    """What ships, as paths in the pack; PackError when it would not work."""
    missing = [name for name in ALWAYS if not (pack / name).is_file()]
    if missing:
        raise PackError(f'{pack}: {", ".join(missing)} missing')
    manifest = json.loads((pack / 'server/manifest.json').read_text(encoding='utf-8'))
    with zipfile.ZipFile(pack / 'client/promod-arenas.zip') as archive:
        client = json.loads(archive.read('manifest.json'))
        held = {name: hashlib.sha256(archive.read(name)).hexdigest() for name in archive.namelist() if name.startswith('pieces/')}
    if client.get('profile') != manifest.get('profile'):
        raise PackError(f'{pack}: players get the pack {client.get("profile")}, the server {manifest.get("profile")}')
    if 'land' not in manifest:
        if not (pack / HEIGHT).is_file():
            raise PackError(f'{pack}: {HEIGHT} missing')
        return ALWAYS + [HEIGHT]

    pieces = {piece['id']: piece for piece in manifest['land']['pieces']}
    drawn = {piece['id']: piece for piece in client['pieces']}
    if set(pieces) != set(drawn):
        raise PackError(f'{pack}: players and the server do not have the same pieces: {sorted(set(pieces) ^ set(drawn))[:5]}')
    land = []
    for number, piece in pieces.items():
        name, own = f'{piece["arena"]} (piece {number})', held.get(f'pieces/{number}.alpha')
        if any(piece[key] != drawn[number][key] for key in BOX):
            raise PackError(f'{pack}: {name} is not in the same place for players and the server')
        if 'fromX' in drawn[number]:
            if own:
                raise PackError(f'{pack}: {name} is cut from the game, and the pack holds its heights')
            if drawn[number].get('sha256') != piece['sha256']:
                raise PackError(f'{pack}: {name} has another hash for players than for the server')
            continue
        path = f'server/land/{piece["sha256"]}.alpha'
        if own != piece['sha256']:
            raise PackError(f'{pack}: {name}: client/promod-arenas.zip does not hold the server\'s coast')
        if not (pack / path).is_file() or hashlib.sha256((pack / path).read_bytes()).hexdigest() != own:
            raise PackError(f'{pack}: {name} is the pack\'s own, and {path} is missing or damaged')
        if path not in land:
            land.append(path)
    return ALWAYS + land


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('pack', type=Path)
    parser.add_argument('dest', type=Path, nargs='?')
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args(argv)
    if args.check == (args.dest is not None):
        parser.error('give a DEST to copy to, or --check')
    try:
        shipped = files(args.pack)
    except PackError as error:
        print(error, file=sys.stderr)
        return 1
    if args.dest:
        for name in shipped:
            (args.dest / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(args.pack / name, args.dest / name)
    return 0


if __name__ == '__main__':
    sys.exit(main())
