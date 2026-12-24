"""Named rulesets: loading, rule-file overrides, the hash and the changed list."""
import json
import shutil
import tempfile
import unittest
from pathlib import Path

from promod_server import paths, ruleset
from promod_server.model import PromodError


class RulesetTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.root = Path(self.folder.name) / 'rulesets'
        shutil.copytree(ruleset.ROOT, self.root)

    def tearDown(self):
        self.folder.cleanup()

    def document(self, ruleset_id):
        return json.loads((self.root / ruleset_id / 'ruleset.json').read_text())

    def save(self, ruleset_id, document):
        (self.root / ruleset_id / 'ruleset.json').write_text(json.dumps(document))

    def test_shipped_rulesets_match_official_json(self):
        self.assertEqual(ruleset.official_text(), (ruleset.ROOT / ruleset.OFFICIAL).read_text(),
                         'run python3 tools/ruleset.py --write')
        for ruleset_id in ('match', 'public'):
            loaded = ruleset.load(ruleset_id)
            self.assertFalse(loaded.modified)
            self.assertEqual(loaded.changed, [])
            self.assertEqual(loaded.files['draft_rules.json'], paths.DATA / 'draft_rules.json')

    def test_a_changed_value_is_reported(self):
        document = self.document('match')
        document['battle']['cannonFlightScale'] = 1.0
        self.save('match', document)
        loaded = ruleset.load('match', self.root)
        self.assertTrue(loaded.modified)
        self.assertEqual(loaded.changed, ['battle.cannonFlightScale 1.5→1.0'])

    def test_crlf_does_not_modify(self):
        path = self.root / 'match' / 'ruleset.json'
        path.write_bytes(path.read_bytes().replace(b'\n', b'\r\n'))
        self.assertFalse(ruleset.load('match', self.root).modified)

    def test_a_rule_file_in_the_folder_replaces_data(self):
        copy = self.root / 'match' / 'gun_families.json'
        copy.write_text((paths.DATA / 'gun_families.json').read_text() + ' ')
        loaded = ruleset.load('match', self.root)
        self.assertEqual(loaded.files['gun_families.json'], copy)
        self.assertEqual(loaded.changed, ['file gun_families.json'])

    def test_a_copied_folder_is_custom(self):
        shutil.copytree(self.root / 'match', self.root / 'mycup')
        loaded = ruleset.load('mycup', self.root)
        self.assertTrue(loaded.modified)
        self.assertEqual(loaded.changed, [])
        self.assertEqual(loaded.hash, ruleset.load('match', self.root).hash)

    def test_the_hosts_folder_is_searched_first(self):
        extra = Path(self.folder.name) / 'mine'
        shutil.copytree(self.root / 'public', extra / 'mycup')
        loaded = ruleset.load('mycup', self.root, extra=extra)
        self.assertEqual(loaded.folder, extra / 'mycup')
        self.assertIn('mycup', ruleset.available(self.root, extra))
        self.assertEqual(ruleset.load('match', self.root, extra=extra).folder, self.root / 'match')
        with self.assertRaisesRegex(PromodError, 'found: match, mycup, public'):
            ruleset.load('nope', self.root, extra=extra)

    def test_values_are_checked(self):
        for section, key, value in (('battle', 'cannonFlightScale', 6), ('battle', 'cannonDispersionScale', 0),
                                    ('format', 'minPerTeam', 26), ('format', 'minPerTeam', 2.5),
                                    ('format', 'readyUp', 1), ('sailing', 'model', 'arcade'),
                                    ('battle', 'repairUses', True)):
            document = self.document('public')
            document[section][key] = value
            self.save('public', document)
            with self.assertRaises(PromodError, msg=f'{section}.{key}={value!r}'):
                ruleset.load('public', self.root)
        for change in (lambda d: d['battle'].pop('repairUses'), lambda d: d.update(extra=1),
                       lambda d: d['format'].update(maxPerTeam=5)):
            document = self.document('public')
            change(document)
            self.save('public', document)
            with self.assertRaises(PromodError):
                ruleset.load('public', self.root)

    def test_bad_ids_are_refused(self):
        for bad in ('', 'Match', '../match', 'a' * 33):
            with self.assertRaises(PromodError):
                ruleset.load(bad, self.root)


if __name__ == '__main__':
    unittest.main()
