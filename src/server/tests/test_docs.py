"""Numbers and lists in docs/devs that code or data decide."""
import json
import re
import unittest
from pathlib import Path

SRC = Path(__file__).resolve().parents[2]
DOCS = SRC.parent / 'docs/devs'
PATCHES = SRC / 'client/patcher/PromodPatches.cs'
PIECES = SRC / 'client/tests/caribbean-pieces.json'


@unittest.skipUnless(DOCS.is_dir() and PATCHES.is_file(), "needs docs/ and the client's sources")
class DocsTests(unittest.TestCase):
    def test_every_method_the_patcher_changes_is_listed(self):
        text = PATCHES.read_text(encoding='utf-8-sig')
        methods = set(re.findall(r'RequireMethod\([^;]*?"(\w+)", \d+\)', text))
        self.assertGreaterEqual(len(methods), 8)  # the pattern still finds them
        listed = (DOCS / 'Game file changes.md').read_text(encoding='utf-8').split('## A loader instead')[0]
        self.assertEqual([name for name in sorted(methods) if f'.{name}`' not in listed and f'`{name}`' not in listed], [])

    def test_the_caribbean_arenas_size(self):
        # The pieces listed for the client's test are some of the pack's.
        pieces = json.loads(PIECES.read_text(encoding='utf-8'))['pieces']
        heights = [piece['w'] * piece['h'] for piece in pieces]
        text = (DOCS / 'Arena packs.md').read_text(encoding='utf-8')
        arenas, megabytes = map(float, re.search(r'The (\d+) Caribbean arenas are about ([\d.]+) MB of land', text).groups())
        self.assertAlmostEqual(arenas * sum(heights) / len(heights) / 1e6, megabytes, delta=megabytes * .15)
        most = int(re.search(r'up to ([\d,]+)\s+heights each', text).group(1).replace(',', ''))
        self.assertGreaterEqual(most, max(heights))


if __name__ == '__main__':
    unittest.main()
