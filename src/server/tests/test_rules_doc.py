from __future__ import annotations
import unittest

from tools import rules_doc


class RulesDocTests(unittest.TestCase):
    def test_the_docs_show_the_numbers_the_server_uses(self):
        # Fails after a rule file changes until python3 tools/rules_doc.py is run.
        self.assertEqual(rules_doc.main(['--check']), 0)

    def test_a_block_is_rewritten_with_its_indentation(self):
        data = rules_doc.load()
        text = '1. Picks:\n   <!-- rules:pick-order -->\n   stale\n   <!-- /rules:pick-order -->\nafter\n'
        out = rules_doc.render(text, data)
        self.assertNotIn('stale', out)
        self.assertIn('   ' + rules_doc.block_pick_order(*data) + '\n   <!-- /rules:pick-order -->\nafter', out)
        self.assertEqual(rules_doc.render(out, data), out)

    def test_an_unknown_block_is_refused(self):
        with self.assertRaises(SystemExit):
            rules_doc.render('<!-- rules:nope -->\n<!-- /rules:nope -->', rules_doc.load())


if __name__ == '__main__':
    unittest.main()
