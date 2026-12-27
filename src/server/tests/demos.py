"""Demos and battles made up for the tests of tools/demo_check.py and tools/fair_play.py."""
import base64
import contextlib
import hashlib
import io
import json
import random
import struct
import sys
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))

import demo_check  # noqa: E402
import demo_file  # noqa: E402


def order(sent, side=1, across=0.0, look=0.0, camera=4, turning=True, keys=False, shot=False, unseen=False):
    """A helm message with its aim report; `look`: where the screen aims, as an angle of that side's guns."""
    flags = camera | turning << 4 | shot << 5 | keys << 6 | unseen << 7
    yaw = demo_check.wrapped(demo_check.SIDE_YAW[side] - look)
    return (bytes((1, 10)) + bytes(14) + bytes((0x81 | side << 4,)) + bytes(4) + struct.pack('<fh', sent, round(across / 90 * 16000))
            + struct.pack('<BhhhhHB', flags, 0, 0, round(yaw * 180), 0, 900, 45))


class Key:
    """A server's key, made for these tests alone: RSA of 2048 bits, which signs as lobby/demo_key.cpp does."""

    def __init__(self, seed):
        dice = random.Random(seed)
        def prime():
            while True:
                n = dice.getrandbits(1024) | 3 << 1022 | 1
                if n % 65537 != 1 and all(n % small for small in (3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37)) and pow(2, n - 1, n) == 1:
                    return n
        p, q = prime(), prime()
        self.n, self.d = p * q, pow(65537, -1, (p - 1) * (q - 1))
        self.modulus = self.n.to_bytes(256, 'big')
        self.name = demo_file.fingerprint(self.modulus)

    def sign(self, text):
        info = bytes.fromhex('3031300d060960864801650304020105000420') + hashlib.sha256((demo_file.SIGNED + text).encode()).digest()
        padded = b'\0\1' + b'\xff' * (253 - len(info)) + b'\0' + info
        signature = pow(int.from_bytes(padded, 'big'), self.d, self.n).to_bytes(256, 'big')
        return dict(text=text, signature=base64.b64encode(signature).decode(), key=base64.b64encode(self.modulus).decode())

    def answer(self, seals, battle='b', at=0, **more):
        return self.sign(json.dumps(dict(battle=battle, server='Mine', map='santos', at=at, seals=seals, **more)))


KEY, OTHER = Key(1), Key(2)


def ended(path, answer):
    """A demo's file with the server's word at its end."""
    text = json.dumps(answer).encode()
    path.write_bytes(path.read_bytes() + demo_file.END_MAGIC + struct.pack('<II', len(text), zlib.crc32(text)) + text)


class Battle:
    """Two minutes recorded by three players and, unless `server` is False, the server: a block every 5 s, everybody's seals every 15 s.
    `key`: the server signs them, and each player's last one at the end. `late`: how long after the battle's own time a player's are told."""

    def __init__(self, folder, server=True, silent=(), lied_to=None, key=None, late=(), last=True):
        dice, names = random.Random(7), ('Ana', 'Bea', 'Cid')
        self.folder, self.paths = Path(folder), {name: Path(folder, name) for name in names + ('server',)}
        writers = {name: demo_file.Writer(self.paths[name], dict(player=name, battle='b', date=f'now {name}')) for name in names}
        host = demo_file.Writer(self.paths['server'], dict(kind='server', battle='b')) if server else None
        told, marks = {}, {name: [] for name in names}
        for number, name in enumerate(names):
            if host:
                host.add(demo_file.S_JOINED, 0, struct.pack('<H', number + 1) + json.dumps(dict(name=name)).encode())
        for ms in range(0, 120_000, 100):
            message = bytes((1, 9 if ms % 2000 == 0 else 6)) + struct.pack('<f', ms / 1000) + dice.randbytes(24)
            for number, name in enumerate(names):
                mine = order(ms / 1000, across=0.0, look=float(number))
                writers[name].add(demo_file.RECEIVED, ms, message)
                writers[name].add(demo_file.SENT, ms, mine)
                if host:
                    host.add(demo_file.S_RECEIVED, ms, struct.pack('<H', number + 1) + mine)
            if host:
                host.add(demo_file.S_SENT, ms, struct.pack('<BB3H', message[1] == 9, 3, 1, 2, 3) + message)
            if ms % 5000 == 4900:
                for writer in [*writers.values()] + ([host] if host else []):
                    writer.flush()
            if ms % 15000 == 14900:
                for name, w in writers.items():
                    marks[name].append((w.blocks, ms + dict(late).get(name, 0)))
                told.update({name: dict(name=name, who=names.index(name) + 1, id=w.id, n=w.blocks, seal=w.seal, at=ms + dict(late).get(name, 0)) for name, w in writers.items() if name not in silent})
                seals = ([dict(server=True, id=host.id, n=host.blocks, seal=host.seal)] if host else []) + list(told.values())
                for name, writer in writers.items():
                    lies = [dict(s, **dict(marks=marks[name]) if s.get('name') == name else {}, **dict(seal='0' * 64) if name == lied_to and s.get('name') == name else {}) for s in seals]
                    writer.add(demo_file.SEALS, ms, json.dumps(key.answer(lies, at=ms) if key else lies).encode())
        for writer in [*writers.values()] + ([host] if host else []):
            writer.add(demo_file.END, 120_000, b'{}')
            writer.close()
        for name, writer in writers.items():
            if key and last and name not in silent:
                told[name] = dict(name=name, last=True, who=names.index(name) + 1, id=writer.id, n=writer.blocks, seal=writer.seal, at=121_000 + dict(late).get(name, 0),
                                  marks=marks[name] + [(writer.blocks, 121_000 + dict(late).get(name, 0))])
                ended(self.paths[name], key.answer([told[name]] + [seal for other, seal in told.items() if other != name], at=121_000))

    def __getitem__(self, name):
        return self.paths[name]


class Checked(unittest.TestCase):
    """The demos of a battle, checked: the exit code, and words that must or must not be said."""

    def check(self, code, words, *paths, never=(), key=None):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            got = demo_check.check([str(path) for path in paths], [key.name] if key else [])
        text = out.getvalue()
        self.assertEqual(got, code, text)
        for word in words:
            self.assertIn(word, text)
        for word in never:
            self.assertNotIn(word, text)
