"""Input checks in the Python modules the tools share, without game data
(the C++ lobby has its own in lobby/tests)."""
import unittest

from promod_server.fittings import Fittings
from promod_server.game.battle_results import parse_result
from promod_server.game.battle_roster import RosterEntry, RosterError

ANA = 'ship\tAna\t0\t0\tPandora\talive\t300\t10\t1\t200\t220\t1\t1\t1\t1\t1\t1\t1\t1.5\t1,0,2\n'
BO = 'ship\tBo\t0\t1\tPandora\tsunk\t10\t300\t0\t0\t220\t0\t0\t0\t0\t0\t0\t0\t0\t0,0,0\n'


class WildcardNameTests(unittest.TestCase):
    """the battle server reads the roster name "*" as any captain."""

    def test_the_roster_refuses_wildcard_names(self):
        for bad in ('*', 'a?'):
            with self.assertRaises(RosterError):
                RosterEntry('player', 0, 0, 'Pandora', bad).validate()
        RosterEntry('player', 0, 0, 'Pandora', 'Ana').validate()

    def test_a_second_battle_line_voids_the_result(self):
        self.assertIsNotNone(parse_result('battle\t1\t0\t612.5\n' + ANA + BO))
        self.assertIsNone(parse_result('battle\t1\t0\t612.5\n' + ANA + BO + 'battle\t1\t1\t1\n'))


class ConformTests(unittest.TestCase):
    """an extra key in a saved fitting must not reach validate()."""

    def test_conform_keeps_only_the_keys_a_fitting_has(self):
        fittings = Fittings.__new__(Fittings)  # no game data: only the slot counts matter here
        fittings.upgrade_counts = lambda ship, policy=None: [('modules', 2), ('books', 1)]
        value = fittings.conform(None, {'cannons': [], 'modules': [5, 'x'], 'books': [], 'extra': 1})
        self.assertEqual(value, {'cannons': [], 'modules': [5, 0], 'books': [0]})
        self.assertNotIn('cannons', fittings.conform(None, {'modules': []}))


if __name__ == '__main__':
    unittest.main()
