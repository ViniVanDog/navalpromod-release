"""tools/version_check.py: a version left behind is noticed."""
import json
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER / 'tools'))

import version_check  # noqa: E402

CLIENT = 'client/loader/LobbySession.cs'


@unittest.skipUnless((SERVER.parent / CLIENT).is_file(), "needs the client's sources")
class VersionTests(unittest.TestCase):
    def test_this_build(self):
        self.assertEqual(version_check.problems(), [])

    def tree(self, version, protocol, frozen=None):
        """This repository's own files, saying that version and protocol."""
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        src = Path(temp.name) / 'src'
        now = version_check.re.search(r'kVersion = "([^"]+)"', (SERVER / 'lobby/web.h').read_text(encoding='utf-8')).group(1)
        speaks = version_check.re.search(r'kProtocol = (\d+);', (SERVER / 'lobby/auth.h').read_text(encoding='utf-8')).group(1)
        for name, facts in version_check.PLACES.items():
            text = (version_check.SRC / name).read_text(encoding='utf-8')
            for what, pattern in facts:
                old, new = (now, version) if what == 'version' else (speaks, str(protocol))
                match = version_check.re.search(pattern, text)
                text = text[:match.start(1)] + match.group(1).replace(old, new) + text[match.end(1):]
            (src / name).resolve().parent.mkdir(parents=True, exist_ok=True)
            (src / name).parent.mkdir(parents=True, exist_ok=True)
            (src / name).write_text(text, encoding='utf-8')
        shutil.copytree(SERVER / 'tests/state', src / 'server/tests/state')
        for name, spoke in (frozen or {}).items():
            folder = src / 'server/tests/state' / name
            folder.mkdir(exist_ok=True)
            (folder / 'expect.json').write_text(json.dumps(dict(version=name, protocol=spoke)))
        return src

    def test_a_new_protocol_under_a_released_version_is_noticed(self):
        self.assertIn('needs a newer version', ' '.join(version_check.problems(self.tree('0.1.2', 5))))
        self.assertIn('needs a newer version', ' '.join(version_check.problems(self.tree('9.0.0', 8, {'9.0.0': 7}))))
        self.assertEqual(version_check.problems(self.tree('9.0.0', 7, {'9.0.0': 7})), [])  # frozen, and not released yet
        self.assertEqual(version_check.problems(self.tree('9.0.1', 8, {'9.0.0': 7})), [])

    def test_a_version_older_than_a_released_one_is_noticed(self):
        self.assertIn('older than 0.10.0', ' '.join(version_check.problems(self.tree('0.9.0', 5, {'0.10.0': 5}))))

    def test_a_place_left_behind_is_noticed(self):
        for name, facts in version_check.PLACES.items():
            for what, pattern in facts:
                with self.subTest(f'{what} in {name}'):
                    src = self.tree('9.0.0', 9)
                    text = (src / name).read_text(encoding='utf-8')
                    match = version_check.re.search(pattern, text)
                    (src / name).write_text(text[:match.start(1)] + ('8.0.0' if what == 'version' else '8') + text[match.end(1):], encoding='utf-8')
                    self.assertIn(f'the {what} differs', ' '.join(version_check.problems(src)))

    def test_every_released_version_says_what_it_spoke(self):
        self.assertNotIn(None, version_check.released(version_check.SRC).values())


if __name__ == '__main__':
    unittest.main()
