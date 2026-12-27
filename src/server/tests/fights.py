"""Battles made up for the tests of tools/fair_play.py, and a stand-in for the battle server that judges them."""
import contextlib
import io
import json
import random
import struct
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

from tests.demos import KEY

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))

import demo_battle  # noqa: E402
import demo_file  # noqa: E402
import fair_play  # noqa: E402

SECRET = 'ab' * 32
SPREAD = (20.0, 30.0)
LEFT = 2  # which of the ship's parts is its left side


def described(line):
    fields = line.split('\t')
    deck = dict(deck=0, side=1, slot=13, gun='Long', guns=list(range(10)), balls=3 if fields[3] == 'Brig' else 1, structure=1, armor=1, mast=1,
                sail=1, spread=5, colors=[1],
                shots={'0': dict(reload=20, damage=50, hole=1, speed=250, boost=1, fly=0, gravity=1, penetration=[50] * 31, fade=[1] * 31)})
    return dict(scene=100, preset=fields[3], template=fields[3], speeds=[9.0] * 144, slots={'13': ['DECK_1_RIGHT', 100, 100], '6': ['ARMOR_LEFT', 4000, 4000]},
                takes={'6': 1}, decks=[deck])


class Judge(fair_play.Judge):
    """Says of a ball what its bytes say: its velocity holds where in the spread it fell, across and along."""
    rosters = []

    def run(self, lines, *arguments):
        self.rosters.append(self.items + '\n'.join(lines))
        if arguments[0] == '--describe-ships':
            return [described(line) for line in lines]
        out = []
        for line in Path(arguments[1]).read_text(encoding='utf-8').splitlines():
            if line.startswith('ball'):
                across, _, along = struct.unpack_from('<3f', bytes.fromhex(line.split()[1]), 18)
                out.append(dict(across=across, along=along, apart=0, spread=SPREAD, speed=[250, 250]))
        return out


def text(value):
    return bytes((len(value),)) + value.encode()


def ship(scene, own, template='Surprise', left=4000.0, gun='Long'):
    parts = [(13, gun, 100.0, 100.0), (5, 'ARMOR_FRONT', 4000.0, 4000.0), (6, 'ARMOR_LEFT', 4000.0, left)]
    return (bytes((1, 1)) + text('prefab') + struct.pack('<BiB7fiB', own, scene, 0, *[0.0] * 7, 0, 1) + text(template) + struct.pack('<i', len(parts))
            + b''.join(struct.pack('<qiq', i, slot, i) + text(name) + struct.pack('<fffi', base, now, base, 0) for i, (slot, name, base, now) in enumerate(parts)))


def event(kind, scene, context):
    return bytes((1, demo_battle.SHIP_EVENT)) + struct.pack('<iii', kind, scene, len(context)) + context


def hull(left, base=4000.0):
    """SHIP_DATACORE_SYNC as native/local_battle.cpp make_ship_hp_delta writes it."""
    return bytes((0, 0)) + struct.pack('<iffii', LEFT, base, left, 1, -1)


class Fight:
    """What one player's game got of a battle, message by message, and the demo it makes of it."""

    def __init__(self, scene=100, template='Surprise', secret=SECRET, seed=1, before=0):
        self.records, self.scene, self.template = [], scene, template
        self.luck = demo_battle.Luck('b', secret) if secret else None
        self.dice, self.ms, self.shot, self.ball = random.Random(seed), 0, before, 0
        self.get(ship(scene, True, template))
        self.get(ship(101 if scene == 100 else 100, False))

    def get(self, data, ms=None):
        self.records.append((demo_file.RECEIVED, self.ms if ms is None else ms, data))
        return self

    def sail(self, seconds):
        for _ in range(int(seconds * 5)):
            self.ms += 200
            self.get(bytes((1, demo_file.SHIP_OWN_UPDATE)) + struct.pack('<fB6f', self.ms / 1000, self.scene, 5.0 * self.ms / 1000, 0, 0, 0, 90, 0))
        return self

    def fire(self, guns=10, scene=None, moved=lambda n, spot: spot, sent=lambda n: True, pellets=None):
        """A broadside, and its balls where the round's luck has them."""
        mine, self.shot = scene in (None, self.scene), self.shot + (scene in (None, self.scene))
        mask = bytearray(16)
        for gun in range(guns):
            mask[gun // 8] |= 1 << gun % 8
        fire = bytes((1, 255, 255)) + struct.pack('<7f', self.ms / 1000, 300, 300, 40, 0, 1, 0)[:24] + bytes((0, 0, 1, 0, 0, 0)) + bytes(mask)
        self.get(event(demo_battle.FIRE, scene or self.scene, fire))
        order = [(gun, pellet) for gun in range(guns) for pellet in range(pellets or (3 if self.template == 'Brig' else 1))] if mine else []
        self.dice.shuffle(order)
        for gun, pellet in order:
            self.ball += 1
            spot = self.luck.ball(self.scene - 100, self.shot, 0, gun, pellet) if self.luck else (self.dice.random() - 0.5, self.dice.random() - 0.5)
            spot = moved(self.ball, spot)
            if sent(self.ball):
                self.get(event(demo_battle.FIRE_BULLET, self.scene, struct.pack('<fBB6f3fBiiBB', self.ms / 1000, 0, gun, 0, 0, 0, spot[0], 0, spot[1], 0, 1, 1,
                                                                             0, self.shot, self.ball, 0, 0)))
        return self

    def fight(self, broadsides=6, **how):
        for _ in range(broadsides):
            self.sail(25).fire(**how)
        return self.sail(5)

    def demo(self, folder, name='demo', key=KEY, luck='shown', secret=SECRET, over=True, rules=None, line=None, slot=None, late=0, more=None):
        """The file, sealed and signed every 15 s. luck: shown, kept back or none (an older server)."""
        path = Path(folder, name)
        writer, marks = demo_file.Writer(path, dict(player='Ana', battle='b')), []
        rules = dict(dict(id='own', label='Own', hash='x', values={}, set='line', items={}), **(rules or {}))

        def answer(ms, last=False):
            marks.append([writer.blocks, ms])
            entry = dict(name='Ana', who=1, id=writer.id, n=writer.blocks, seal=writer.seal, at=ms, file=1, marks=list(marks), **({'last': True} if last else {}))
            about = dict(rules=rules, ship=dict(slot=self.scene - 100 if slot is None else slot,
                                                line=line or f'player\t0\t2\t{self.template}\tAna'))
            if luck != 'none' and ms >= late:
                about['luck'] = dict(commit=demo_battle.commitment('b', SECRET), **(dict(secret=secret) if last and luck == 'shown' else {}))
            return key.answer([entry], at=ms, **dict(about, **(more or {})))
        told = 0
        for kind, ms, data in sorted(self.records, key=lambda record: record[1]):
            if ms - told >= 15_000:
                writer.flush()
                told = ms
                writer.add(demo_file.SEALS, ms, json.dumps(answer(ms)).encode())
            writer.add(kind, ms, data)
        writer.add(demo_file.END, self.ms, b'{"outcome":"victory"}' if over else b'{}')
        writer.flush()
        writer.sign(answer(self.ms, True))
        writer.close()
        return path


class FairPlay(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = folder.name
        patch = unittest.mock.patch.object(fair_play, 'Judge', Judge)
        patch.start()
        self.addCleanup(patch.stop)
        Judge.rosters = []

    def check(self, code, words, *paths, never=(), key=None, arguments=()):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            got = fair_play.main([*map(str, paths), *(['--key', key] if key else []), *arguments])
        said = out.getvalue()
        self.assertEqual(got, code, said)
        for word in words:
            self.assertIn(word, said)
        for word in never:
            self.assertNotIn(word, said)
        return said
