#!/usr/bin/env python3
"""Make ``gamedata/`` from your own Naval Action install.

The server ships no game files. This copies the install's ``Database/`` and
exports what the battle and the draft read (hulls, combat tables, item
templates and their modifiers) with UnityPy, into ``gamedata/``:

    python3 -m venv .venv-extract
    .venv-extract/bin/pip install -r tools/requirements-extract.txt
    .venv-extract/bin/python tools/prepare.py --game "~/.steam/steam/steamapps/common/Naval Action"

Run it again after the game updates (it has not since 2022, and the client
patches refuse any other build). Nothing here is sent anywhere.
"""
from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys

SERVER = Path(__file__).resolve().parents[1]
EXTRACT = SERVER / 'tools' / 'extract'
# Assembly-CSharp.dll of the last Steam build, the one the client patches target.
KNOWN_ASSEMBLY = '3074d0e8030b1ac4044c4d4eb67940fdc5205739a8ca8cd922736b32b8d1bc5c'


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as handle:
        for block in iter(lambda: handle.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def check_install(game: Path) -> str:
    """Returns the sha256 of the install's (unpatched) Assembly-CSharp.dll."""
    for name in ('Client_Data/resources.assets', 'Client_Data/Managed', 'Database/DesignModel'):
        if not (game / name).exists():
            sys.exit(f'{game} does not look like a Naval Action install: {name} is missing')
    managed = game / 'Client_Data' / 'Managed'
    # A patched clone keeps the original beside it.
    assembly = next((p for p in (managed / 'Assembly-CSharp.pristine.dll', managed / 'Assembly-CSharp.dll')
                     if p.is_file()), None)
    if assembly is None or sha256(assembly) != KNOWN_ASSEMBLY:
        print(f'warning: {assembly} is not the known Steam build; the data may not match the clients', file=sys.stderr)
    return sha256(assembly) if assembly else 'unknown'


def run(script: str, *args) -> None:
    command = [sys.executable, str(EXTRACT / script), *map(str, args)]
    print('+', ' '.join(command[1:]), flush=True)
    subprocess.run(command, check=True, cwd=SERVER)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--game', type=Path, required=True, help='the Naval Action folder (holds Client_Data/)')
    parser.add_argument('--out', type=Path, default=SERVER / 'gamedata')
    args = parser.parse_args(argv)
    game, out = args.game.expanduser().resolve(), args.out.resolve()
    try:
        import UnityPy  # noqa: F401
    except ImportError:
        sys.exit('UnityPy is missing: run this with the .venv-extract Python (see the top of this file)')
    build = check_install(game)
    if (out / 'Database').exists():
        shutil.rmtree(out / 'Database')
    shutil.copytree(game / 'Database', out / 'Database')
    economy = out / 'extracted' / 'economy'
    run('extract_economy.py', '--game-root', game, '--out', economy)
    shutil.copy2(SERVER / 'data' / 'nostalgia_items.tsv', economy / 'nostalgia_items.tsv')
    run('extract_ships.py', '--game-root', game, '--out', out / 'extracted' / 'ships')
    run('extract_combat_data.py', '--game-root', game, '--out', out / 'extracted' / 'combat')
    run('extract_muzzles.py', '--game-root', game, '--out', out / 'extracted' / 'combat')
    run('extract_item_catalog.py', '--client', economy / 'item_templates.json',
        '--nostalgia', economy / 'nostalgia_items.tsv', '--out', out / 'extracted' / 'items' / 'modules.txt')
    # The game build the data came from; gamedata.pak records it.
    (out / 'BUILD').write_text(build + '\n', encoding='utf-8')
    print(f'game data ready in {out}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
