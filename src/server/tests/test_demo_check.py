"""tools/demo_check.py on honest demos, on damaged ones and on nonsense."""
import base64
import contextlib
import io
import json
import random
import struct
import tempfile
import unittest
import unittest.mock
import zlib
from pathlib import Path

from tests.demos import KEY, OTHER, Battle, Checked, demo_check, demo_file, ended, order


class Damaged(unittest.TestCase):
    def test_any_damage(self):
        with tempfile.TemporaryDirectory() as folder:
            good, bad = Path(folder, 'good'), Path(folder, 'bad')
            writer = demo_file.Writer(good, dict(player='Ana', battle='b', kind='server'))
            writer.add(demo_file.S_JOINED, 0, b'\1\0{"name":"Ana"}')
            for i in range(200):
                writer.add(demo_file.S_SENT, i, bytes((1, 1, 1, 0, 1, 6)) + bytes(random.Random(i).randbytes(30)))
                writer.add(demo_file.SEALS, i, b'[{"name":"Ana","id":"x","n":1,"seal":"y"}, 5, {"n":"z"}]')
            writer.close()
            raw, dice = good.read_bytes(), random.Random(3)
            for i in range(400):
                hurt = bytearray(raw[:dice.randrange(len(raw))] if i % 3 == 0 else raw)
                if hurt:
                    hurt[dice.randrange(min(len(hurt), 150 if i % 2 else len(hurt)))] = dice.randrange(256)
                bad.write_bytes(hurt)
                with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    self.assertIn(demo_check.check([str(bad), str(good)]), (0, 1, 2))

    def test_records_that_make_no_sense(self):
        """Every checksum right, the contents nonsense."""
        dice = random.Random(4)
        with tempfile.TemporaryDirectory() as folder:
            paths = [str(Path(folder, name)) for name in ('server', 'ana', 'bea')]
            for turn in range(60):
                for path, header in zip(paths, (dict(kind='server'), dict(player='Ana'), dict(player=['no', 'name']))):
                    writer = demo_file.Writer(path, dict(header, battle='b'))
                    for ms in range(60):
                        text = dice.choice((b'', b'{}', b'[]', b'\0\0', b'\1\0[]', b'\1\0{"name":7}', b'[{"n":1}]', b'[{"n":1,"id":[],"name":{}}]',
                                            dice.randbytes(dice.randrange(12))))
                        writer.add(dice.randrange(24), ms, text)
                    writer.close()
                with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    self.assertIn(demo_check.check(paths), (0, 1, 2))
                    demo_check.take('Ana', paths[0], str(Path(folder, 'out')))


class Guns(unittest.TestCase):
    def said(self, orders):
        out = io.StringIO()
        report = demo_check.Report()
        with contextlib.redirect_stdout(out):
            demo_check.check_guns('Ana', [(int(1000 * i / 20), data) for i, data in enumerate(orders)], report)
        return report.wrong, out.getvalue()

    def sweep(self, look, to, **more):
        """Guns turning at 2 degrees a second to `to`, the screen at `look`, then a shot."""
        orders = [order(i / 20, across=max(-abs(to), min(abs(to), i * 0.1 * (1 if to > 0 else -1))), look=look, **more) for i in range(200)]
        return orders + [order(10.0, across=to, look=look, shot=True, **more)]

    def test_an_honest_aim(self):
        self.assertEqual(self.said(self.sweep(12.0, 12.0))[0], 0)
        self.assertEqual(self.said(self.sweep(-12.0, -12.0))[0], 0)
        self.assertIn('(1 shots)', self.said(self.sweep(12.0, 12.0))[1])

    def test_reports_out_of_order_and_lost(self):
        orders, dice = self.sweep(12.0, 12.0), random.Random(5)
        some = [data for data in orders[:-1] if dice.random() < 0.6]
        for i in range(0, len(some) - 3, 3):
            some[i], some[i + 2] = some[i + 2], some[i]
        self.assertEqual(self.said(some + orders[-1:])[0], 0)

    def test_the_broadside_keys(self):
        orders = self.sweep(12.0, 12.0) + [order(10.1, across=0.0, look=12.0, turning=False, keys=True, shot=True), order(10.2, across=0.1, look=12.0)]
        self.assertEqual(self.said(orders)[0], 0)

    def test_no_reports_is_no_claim(self):
        self.assertEqual(self.said([b'\1\x0a' + bytes(25), b'', b'\1']), (0, ''))


class Unsigned(Checked):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.folder.cleanup)
        for name in ('with', 'without'):
            Path(cls.folder.name, name).mkdir()
        cls.battle = Battle(Path(cls.folder.name, 'with'))
        cls.unrecorded = Battle(Path(cls.folder.name, 'without'), server=False)

    def test_honest_demos_agree(self):
        b = self.battle
        self.check(0, ['nothing contradicts\n', 'seals kept in 3 other demos'], b['Ana'], b['Bea'], b['Cid'], b['server'])
        self.check(0, ['nothing contradicts\n'], b['Ana'], b['Bea'])

    def test_a_small_file_that_unpacks_to_gigabytes(self):
        heavy = struct.pack('<BIH', demo_file.RECEIVED, 0, 65000) + bytes(65000)
        for block in (heavy * 16, struct.pack('<BIH', demo_file.VIEW, 0, 0) * 140_000):
            pack = zlib.compressobj(9, zlib.DEFLATED, -15)
            data = pack.compress(block) + pack.flush()
            path = Path(self.folder.name, 'heavy')
            demo_file.Writer(path, dict(player='Ana', battle='b')).close()
            path.write_bytes(path.read_bytes() + (struct.pack('<IIII', len(data), len(block), zlib.crc32(data), 0) + data) * 3000)
            with unittest.mock.patch.object(demo_file, 'MOST_UNPACKED', 32 << 20):
                self.assertRaisesRegex(demo_file.Damaged, 'more than any battle', demo_file.Demo, path)

    def test_an_arena_as_large_as_the_game_takes(self):
        with tempfile.TemporaryDirectory() as folder:
            for size, right in ((5 << 20, True), ((64 << 20) + 1, False)):
                path = Path(folder, 'demo')
                demo_file.Writer(path, dict(player='Ana', battle='b'), bytes(size)).close()
                if right:
                    self.assertEqual(len(demo_file.Demo(path).arena), size)
                else:
                    self.assertRaises(demo_file.Damaged, demo_file.Demo, path)


class Signed(Checked):
    """The same battles on a server that signs: one demo alone can be checked."""
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.folder.cleanup)
        cls.battle = Battle(cls.folder.name, key=KEY)

    def test_the_lobbys_own_answer(self):
        """One made by the real lobby (server/lobby/demos.cpp), which the game's own check reads too (client/tests)."""
        said = json.loads(Path(__file__).with_name('demo_signed_answer.json').read_text(encoding='utf-8'))
        answer = demo_file.Answer(json.dumps(said).encode(), 1)
        self.assertFalse(answer.false)
        self.assertEqual(answer.key, said['fingerprint'])
        self.assertEqual(answer.battle, '0123456789abcdef01234567')
        self.assertEqual([seal[1:4] + (seal[5], seal[8], seal[9], seal[10]) for seal in answer.seals], [('Jo\u00e3o', 'a' * 16, 3, 20500, [(1, 12000), (3, 20500)], True, None), ('Bea', 'b' * 16, 1, 5000, [], False, None)])
        for name, wrong in (('text', said['text'].replace('santos', 'recife')), ('signature', said['signature'][:-8] + 'AAAAAAA='), ('signature', 'x'),
                            ('key', base64.b64encode(KEY.modulus).decode()), ('key', ''), ('key', 7)):
            self.assertTrue(demo_file.Answer(json.dumps(dict(said, **{name: wrong})).encode(), 1).false, (name, wrong))

    def test_one_demo_alone(self):
        b = self.battle
        self.check(0, ['up to 2:00 of 2:00 (signed by the server)', 'nothing contradicts, if ' + KEY.name], b['Ana'], never=['not signed'])
        self.check(0, ['nothing contradicts\n'], b['Ana'], key=KEY, never=['ask its host'])
        self.check(0, ['nothing contradicts\n'], b['Ana'], b['Bea'], b['Cid'], b['server'], key=KEY)

    def test_any_change_shows_in_one_demo_alone(self):
        b = self.battle
        raw, dice = b['Ana'].read_bytes(), random.Random(6)
        hurt = b.folder / 'hurt'
        for _ in range(60):
            bad = bytearray(raw)
            bad[dice.randrange(len(raw))] ^= 1 << dice.randrange(8)
            hurt.write_bytes(bad)
            out = io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                code = demo_check.check([str(hurt)])
            self.assertTrue(code or 'nothing vouches' in out.getvalue(), out.getvalue())

    def test_answers_of_nonsense(self):
        """Signed or not: a forger's key signs what it likes."""
        dice = random.Random(8)
        odd = [None, 7, -1, 1.5, True, '', 'Ana', [], {}, [[]], {'n': 1}, 10 ** 400, '0' * 64]
        path = Path(self.folder.name, 'odd')
        for _ in range(60):
            entry = {name: dice.choice(odd) for name in ('name', 'server', 'id', 'n', 'seal', 'at') if dice.random() < 0.9}
            texts = [json.dumps(dict(battle=dice.choice(['b', 'b'] + odd), server=dice.choice(odd), map=dice.choice(odd), seals=dice.choice([[entry], [entry], odd, 5]))),
                     json.dumps(dice.choice(odd)), '{', '[' * 5000]
            writer = demo_file.Writer(path, dict(player='Ana', battle='b'))
            writer.add(demo_file.RECEIVED, 0, bytes((1, 6)) + struct.pack('<f', 1.0))
            writer.flush()
            told = dict(battle='b', seals=[dict(entry, name='Ana', id=writer.id, n=1, seal=writer.seal)])
            for text in (dice.choice(texts), json.dumps(told)):
                writer.add(demo_file.SEALS, 1, json.dumps(OTHER.sign(text) if dice.random() < 0.7 else dict(text=text, signature=dice.choice(odd), key=dice.choice(odd))).encode())
                writer.flush()
            writer.close()
            ended(path, OTHER.sign(dice.choice(texts)))
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertIn(demo_check.check([str(path), str(self.battle['Bea'])]), (0, 1, 2))


if __name__ == '__main__':
    unittest.main()
