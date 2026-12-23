"""The game data pack: the files the server needs from Naval Action, encoded.

A release ships ``gamedata.pak`` so a host needs neither the game nor an
extraction step. The server decodes it once into ``state/gamedata/`` and
decodes it again only when the pack changes. A host (or a developer) can
still point ``[paths] gamedata`` at a folder made by ``tools/prepare.py``.

The encoding only keeps the values from being read casually; the server has
to decode them, so it is not protection.

Layout (little endian):

    8 bytes   magic  b'NAPMPAK' + format byte (1)
    4 bytes   header length
    header    JSON: format, gameBuild (sha256 of the Assembly-CSharp.dll the
              data came from), files, bytes and crc32 of the archive
    rest      zlib(archive) XOR a SplitMix64 keystream seeded by the crc32

    archive   per file, sorted by path: u16 path length, path (UTF-8, '/'),
              u32 size, the bytes

zlib and SplitMix64 keep it readable from C++ with the zlib the battle
listener already builds with.
"""
from __future__ import annotations

import json
import logging
import os
from pathlib import Path, PurePosixPath
import shutil
import struct
import zlib

from .model import PromodError

log = logging.getLogger(__name__)

MAGIC = b'NAPMPAK'
FORMAT = 1
STAMP = '.pack'
SEED = 0x6E61_7661_6C70_726F  # 'navalpro'
MASK = (1 << 64) - 1

# What the lobby and the battle listener read, traced over a full round
# (strace on the listener, an audit hook on the lobby). Folders read by name
# (presets, ship classes, modules, per-hull hit meshes) go in whole.
CONTENT = (
    'Database/DesignModel/GlobalVariables.xml',
    'Database/DesignModel/Presets',
    'Database/DesignModel/Ships',
    'Database/DesignModel/Modules',
    'Database/Ships',
    'extracted/ships',
    'extracted/combat',
    'extracted/economy',
    'extracted/items',
)


def keystream(seed: int, length: int) -> bytes:
    """SplitMix64 output, 8 little-endian bytes per step."""
    state, words = seed & MASK, []
    for _ in range((length + 7) // 8):
        state = (state + 0x9E3779B97F4A7C15) & MASK
        z = state
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK
        words.append(z ^ (z >> 31))
    return struct.pack(f'<{len(words)}Q', *words)[:length]


def _xor(data: bytes, seed: int) -> bytes:
    key = keystream(seed, len(data))
    return (int.from_bytes(data, 'little') ^ int.from_bytes(key, 'little')).to_bytes(len(data), 'little')


def _files(root: Path, content=CONTENT) -> list[tuple[str, Path]]:
    found = []
    for name in content:
        path = root / name
        if path.is_dir():
            found += [(f.relative_to(root).as_posix(), f) for f in path.rglob('*') if f.is_file()]
        elif path.is_file():
            found.append((name, path))
        else:
            raise PromodError(f'{path} is missing; run tools/prepare.py first')
    return sorted(set(found))


def build(gamedata: Path, out: Path, game_build: str, content=CONTENT) -> dict:
    """Pack the CONTENT of a prepare.py folder into out; returns the header."""
    archive = bytearray()
    files = _files(gamedata, content)
    for name, path in files:
        encoded, data = name.encode('utf-8'), path.read_bytes()
        archive += struct.pack('<H', len(encoded)) + encoded + struct.pack('<I', len(data)) + data
    crc = zlib.crc32(archive)
    header = dict(format=FORMAT, gameBuild=game_build, files=len(files), bytes=len(archive), crc32=crc)
    head = json.dumps(header, sort_keys=True).encode()
    payload = _xor(zlib.compress(bytes(archive), 9), SEED ^ crc)
    out.parent.mkdir(parents=True, exist_ok=True)
    temporary = out.with_name(out.name + '.tmp')
    temporary.write_bytes(MAGIC + bytes([FORMAT]) + struct.pack('<I', len(head)) + head + payload)
    os.replace(temporary, out)
    return header


def read_header(pack: Path) -> tuple[dict, int]:
    with pack.open('rb') as handle:
        start = handle.read(12)
        if len(start) < 12 or start[:7] != MAGIC:
            raise PromodError(f'{pack} is not a game data pack')
        if start[7] != FORMAT:
            raise PromodError(f'{pack}: pack format {start[7]}, this server reads {FORMAT}')
        (length,) = struct.unpack('<I', start[8:12])
        return json.loads(handle.read(length)), 12 + length


def entries(pack: Path):
    """Yield (path, bytes) for every file in the pack, after checking it."""
    header, offset = read_header(pack)
    try:
        archive = zlib.decompress(_xor(pack.read_bytes()[offset:], SEED ^ header['crc32']))
    except zlib.error:
        raise PromodError(f'{pack} is damaged') from None
    if len(archive) != header['bytes'] or zlib.crc32(archive) != header['crc32']:
        raise PromodError(f'{pack} is damaged')
    position = 0
    while position < len(archive):
        (length,) = struct.unpack_from('<H', archive, position)
        name = archive[position + 2:position + 2 + length].decode('utf-8')
        (size,) = struct.unpack_from('<I', archive, position + 2 + length)
        position += 6 + length
        parts = PurePosixPath(name).parts
        if not parts or name.startswith('/') or '..' in parts or '\\' in name or ':' in name:
            raise PromodError(f'{pack}: bad path {name!r}')
        yield name, archive[position:position + size]
        position += size


def ensure(pack: Path, dest: Path) -> Path:
    """Decode pack into dest unless dest already holds this pack; returns dest."""
    header, _ = read_header(pack)
    stamp = json.dumps(header, sort_keys=True)
    try:
        if (dest / STAMP).read_text(encoding='utf-8') == stamp:
            return dest
    except OSError:
        pass
    log.info('game data: decoding %s (game build %s) into %s', pack.name, str(header.get('gameBuild'))[:16], dest)
    temporary = dest.with_name(dest.name + '.tmp')
    shutil.rmtree(temporary, ignore_errors=True)
    try:
        for name, data in entries(pack):
            path = temporary / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        (temporary / STAMP).write_text(stamp, encoding='utf-8')
    except BaseException:
        shutil.rmtree(temporary, ignore_errors=True)
        raise
    shutil.rmtree(dest, ignore_errors=True)
    os.replace(temporary, dest)
    return dest


def main(argv=None) -> int:
    import argparse
    from . import paths
    parser = argparse.ArgumentParser(prog='python3 -m promod_server.datapack',
                                     description='Pack a tools/prepare.py folder into gamedata.pak.')
    parser.add_argument('--gamedata', type=Path, default=paths.SERVER / 'gamedata')
    parser.add_argument('--out', type=Path, default=paths.SERVER / 'gamedata.pak')
    args = parser.parse_args(argv)
    try:
        build_id = (args.gamedata / 'BUILD').read_text(encoding='utf-8').strip()
    except OSError:
        raise SystemExit(f'{args.gamedata / "BUILD"} is missing; run tools/prepare.py again') from None
    header = build(args.gamedata, args.out, build_id)
    print(f"{args.out}: {header['files']} files, {header['bytes']} bytes from game build {build_id[:16]}")
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
